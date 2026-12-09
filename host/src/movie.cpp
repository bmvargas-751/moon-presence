// Vídeos: libSceAvPlayer sobre Media Foundation. Los .mp4 del juego son H.264 1080p y AAC 5.1 a 48 kHz.
// El reproductor de PS4 del juego (el mismo en DS3 PS4) recoge un fotograma NV12 por vuelta y lo dibuja con CG2;
// la subida a sus texturas está en cg2.cpp (cg2_movie_frame). El sonido lo pide su hilo «Mv_AudioPlayThread» en PCM de 16 bits.
#include "common.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

bool guest_path(const char* guest, std::wstring& out);              // files.cpp
void cg2_movie_frame(const u8* nv12, u32 pitch, u32 height);         // cg2.cpp

namespace {

using i16 = int16_t;

enum : i32 { STATE_STOP = 1, STATE_READY = 2, STATE_PLAY = 3, STATE_PAUSE = 4 };
constexpr int kError = int(0x806A0001);
constexpr u32 kSlots = 16;  // fotogramas decodificados por delante; uno más para el que tiene el juego

struct Stream {
    u32 type = 3;  // 0 vídeo, 1 audio
    DWORD mf = 0;  // índice en Media Foundation
    u32 width = 0, height = 0, channels = 0, rate = 0;  // channels: los del archivo
    bool enabled = false;
    u32 out() const { return std::min(channels, 2u); }  // al juego, estéreo: con más, abre un puerto de 8 canales (0x2822790) y el bloque no cuadra
};
// 5.1 (FL FR FC LFE SL SR) a estéreo: centro y traseros a 0,707, sin LFE, con la escala del frontal más el centro.
void downmix(const i16* in, size_t frames, u32 channels, std::vector<u8>& out) {
    out.resize(frames * 4);
    auto* o = reinterpret_cast<i16*>(out.data());
    for (size_t i = 0; i < frames; i++, in += channels) {
        float c = channels >= 6 ? 0.7071f * in[2] : 0, l = in[0] + c, r = in[1] + c;
        if (channels >= 6) l += 0.7071f * in[4], r += 0.7071f * in[5];
        if (channels >= 6) l *= 0.5858f, r *= 0.5858f;
        o[2 * i] = i16(std::clamp(l, -32768.0f, 32767.0f)), o[2 * i + 1] = i16(std::clamp(r, -32768.0f, 32767.0f));
    }
}
struct Audio {
    std::vector<u8> data;
    u64 ms;
};
struct Player {
    u64 cb_obj = 0, cb_fn = 0;
    std::wstring path;
    std::vector<Stream> streams;
    u64 duration_ms = 0;
    u32 width = 0, height = 0, pitch = 0;  // del vídeo; pitch: el ancho redondeado a 64, como lo lee el juego

    std::atomic<int> owners{1};  // el juego y, si está abierto, el hilo que decodifica: el último lo borra
    std::mutex m;
    std::condition_variable cv;
    bool opened = false, open_failed = false, started = false, paused = false, stopped = false, quit = false;
    bool loop = false, video_end = false, audio_end = false, selection_dirty = false, stop_sent = false;
    bool primed = false;  // el reloj corre desde la primera muestra decodificada, no desde Start (#41)
    std::chrono::steady_clock::time_point t0;
    u64 paused_at = 0, paused_total = 0;

    u8* pool = nullptr;  // kSlots + 1 fotogramas; fuera de la memoria del juego, así el andamio no copia de aquí
    size_t frame_bytes = 0;
    std::deque<std::pair<u32, u64>> video;  // casilla y milisegundo
    std::vector<u32> free_slots;
    u32 current = ~0u;
    std::deque<Audio> audio;
    u64 audio_ms_queued = 0;
    u32 audio_given = 0;
    Audio audio_now;
    std::thread th;

    u64 clock() {  // con m tomado
        if (!started || !primed) return 0;
        u64 now = u64(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        return (paused ? paused_at : now) - paused_total;
    }
    void event(i32 id) {
        if (cb_fn) reinterpret_cast<GUEST void (*)(u64, i32, i32, u64)>(cb_fn)(cb_obj, id, 0, 0);
    }
    bool finished() {  // con m tomado
        bool v = video_end || !any(0), a = audio_end || !any(1);
        return stopped || (started && v && a && video.empty() && audio.empty());
    }
    bool any(u32 type) {
        for (auto& s : streams) if (s.enabled && s.type == type) return true;
        return false;
    }
    void decode();
    void drop() {
        if (--owners) return;
        if (pool) VirtualFree(pool, 0, MEM_RELEASE);
        delete this;
    }
};

template <class T> void release(T*& p) {
    if (p) p->Release(), p = nullptr;
}

void Player::decode() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    IMFSourceReader* r = nullptr;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r);
    std::unique_lock lock(m);
    if (FAILED(hr)) {
        logf("vídeo: Media Foundation no abre el archivo: %08lx", hr);
        open_failed = true, cv.notify_all();
        return;
    }
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(r->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv))) duration_ms = pv.uhVal.QuadPart / 10000;
    PropVariantClear(&pv);
    for (DWORD i = 0;; i++) {
        IMFMediaType* t = nullptr;
        if (FAILED(r->GetNativeMediaType(i, 0, &t))) break;
        GUID major{};
        t->GetGUID(MF_MT_MAJOR_TYPE, &major);
        Stream s;
        if (major == MFMediaType_Video) {
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
            s.type = 0, s.width = w, s.height = h;
        } else if (major == MFMediaType_Audio) {
            s.type = 1, s.channels = MFGetAttributeUINT32(t, MF_MT_AUDIO_NUM_CHANNELS, 2), s.rate = MFGetAttributeUINT32(t, MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
        }
        s.mf = i;
        streams.push_back(s);
        t->Release();
        r->SetStreamSelection(i, FALSE);
    }
    // Al juego, en el orden del archivo: con el idioma 1 (inglés) pide la segunda pista de audio. El juego cuenta las de vídeo
    // y las de audio por separado. Media Foundation da los audios al revés que el archivo: medido con las 8 de sprj_opening
    // (MF 0 = la última … MF 7 = la primera, cada una igual a su pareja); con un solo audio da igual.
    std::stable_sort(streams.begin(), streams.end(), [](const Stream& a, const Stream& b) {
        return a.type != b.type ? a.type < b.type : a.type == 1 ? a.mf > b.mf : a.mf < b.mf;
    });
    std::string list;
    for (auto& s : streams) {
        list += s.type == 0 ? " vídeo " + std::to_string(s.width) + "x" + std::to_string(s.height)
              : s.type == 1 ? " audio " + std::to_string(s.channels) + "x" + std::to_string(s.rate) : std::string(" otra");
        list += " (MF " + std::to_string(s.mf) + ")";
        if (s.type == 0 && !width) width = s.width, height = s.height;
    }
    pitch = (width + 63) & ~63u, frame_bytes = size_t(pitch) * height * 3 / 2;
    if (frame_bytes) pool = static_cast<u8*>(VirtualAlloc(nullptr, frame_bytes * (kSlots + 1), MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN, PAGE_READWRITE));
    for (u32 i = 0; i <= kSlots; i++) free_slots.push_back(i);
    logf("vídeo: %zu pistas (%s ), %llu ms", streams.size(), list.c_str() + 1, duration_ms);
    opened = true, cv.notify_all();

    u32 src_h = height, src_pitch = 0;  // lo que da el decodificador: el alto puede venir redondeado a 16
    u64 offset_ms = 0;                   // en bucle, lo ya reproducido
    while (!quit) {
        cv.wait(lock, [&] { return quit || (started && !stopped); });
        if (quit) break;
        // Media Foundation crea aquí los decodificadores: tarda decenas de ms. Sin el candado, que el juego lo pide en cada
        // fotograma (GetVideoDataEx, CurrentTime) y lo esperaba al empezar el vídeo (#36). El lector solo lo usa este hilo.
        if (selection_dirty) {
            selection_dirty = false;
            std::vector<Stream> chosen = streams;
            lock.unlock();
            u64 t_start = process_time_us();
            for (Stream& st : chosen) {
                DWORD i = st.mf;
                r->SetStreamSelection(i, st.enabled);
                if (!st.enabled || st.type > 1) continue;
                IMFMediaType* t = nullptr;
                MFCreateMediaType(&t);
                t->SetGUID(MF_MT_MAJOR_TYPE, st.type ? MFMediaType_Audio : MFMediaType_Video);
                t->SetGUID(MF_MT_SUBTYPE, st.type ? MFAudioFormat_PCM : MFVideoFormat_NV12);
                if (st.type) t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                hr = r->SetCurrentMediaType(i, nullptr, t);
                if (FAILED(hr)) logf("vídeo: la pista %lu no se puede pasar a %s: %08lx", i, st.type ? "PCM" : "NV12", hr);
                t->Release();
                if (st.type == 1 && SUCCEEDED(r->GetCurrentMediaType(i, &t))) {  // lo que da de verdad el decodificador
                    st.channels = MFGetAttributeUINT32(t, MF_MT_AUDIO_NUM_CHANNELS, st.channels);
                    logf("vídeo: pista %lu en PCM, %u canales a %u Hz; al juego, %u", i, st.channels, st.rate, st.out());
                    t->Release();
                }
            }
            logf("vídeo: pistas elegidas en %.1f ms, sin el candado", (process_time_us() - t_start) / 1000.0);
            lock.lock();
            for (size_t k = 0; k < streams.size() && k < chosen.size(); k++) streams[k].channels = chosen[k].channels;
            continue;  // mientras, el juego ha podido parar o cambiar de pistas
        }
        // Manda el vídeo: el sonido va intercalado en el archivo y llega a la par. Así siempre queda una casilla libre
        if (any(0) ? video.size() >= kSlots - 1 : audio_ms_queued >= 500) {
            cv.wait_for(lock, std::chrono::milliseconds(5));
            continue;
        }
        if ((video_end || !any(0)) && (audio_end || !any(1))) {
            if (!loop) {
                cv.wait_for(lock, std::chrono::milliseconds(20));
                continue;
            }
            PROPVARIANT start;
            PropVariantInit(&start);
            start.vt = VT_I8, start.hVal.QuadPart = 0;
            r->SetCurrentPosition(GUID{}, start);
            offset_ms += duration_ms, video_end = audio_end = false;
            continue;
        }
        lock.unlock();
        DWORD index = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        hr = r->ReadSample(DWORD(MF_SOURCE_READER_ANY_STREAM), 0, &index, &flags, &ts, &sample);
        lock.lock();
        if (FAILED(hr)) {
            logf("vídeo: ReadSample %08lx", hr);
            video_end = audio_end = true;
            continue;
        }
        u32 k = 0;
        while (k < streams.size() && streams[k].mf != index) k++;
        if (k == streams.size()) { if (sample) sample->Release(); continue; }
        bool is_video = streams[k].type == 0;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) (is_video ? video_end : audio_end) = true;
        if (is_video && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED || !src_pitch)) {
            IMFMediaType* t = nullptr;
            if (SUCCEEDED(r->GetCurrentMediaType(index, &t))) {
                UINT32 w = 0, h = 0;
                MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
                src_h = h, src_pitch = MFGetAttributeUINT32(t, MF_MT_DEFAULT_STRIDE, w);
                t->Release();
            }
        }
        if (!sample) continue;
        u64 ms = u64(ts / 10000) + offset_ms;
        IMFMediaBuffer* b = nullptr;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&b))) {
            if (is_video && !free_slots.empty() && pool) {
                u32 slot = free_slots.back();
                free_slots.pop_back();
                u8* to = pool + slot * frame_bytes;
                BYTE* p = nullptr;
                LONG stride = LONG(src_pitch);
                IMF2DBuffer* b2 = nullptr;
                bool two_d = SUCCEEDED(b->QueryInterface(IID_IMF2DBuffer, reinterpret_cast<void**>(&b2))) && SUCCEEDED(b2->Lock2D(&p, &stride));
                DWORD len = 0;
                if (!two_d) b->Lock(&p, nullptr, &len);
                if (p) {
                    for (u32 y = 0; y < height; y++) memcpy(to + size_t(y) * pitch, p + size_t(y) * stride, width);
                    const u8* uv = p + size_t(stride) * src_h;
                    for (u32 y = 0; y < height / 2; y++) memcpy(to + size_t(pitch) * height + size_t(y) * pitch, uv + size_t(y) * stride, width);
                    video.emplace_back(slot, ms);
                } else {
                    free_slots.push_back(slot);
                }
                if (two_d) b2->Unlock2D(); else b->Unlock();
                release(b2);
            } else if (!is_video) {
                BYTE* p = nullptr;
                DWORD len = 0;
                const Stream& s = streams[k];
                if (s.channels && s.rate && SUCCEEDED(b->Lock(&p, nullptr, &len))) {
                    Audio a{{}, ms};
                    if (s.channels > 2) downmix(reinterpret_cast<const i16*>(p), len / (2 * s.channels), s.channels, a.data);
                    else a.data.assign(p, p + len);
                    b->Unlock();
                    audio_ms_queued += u64(a.data.size()) * 1000 / (2 * s.out() * s.rate);
                    audio.push_back(std::move(a));
                }
            }
            b->Release();
        }
        sample->Release();
        // Media Foundation tarda ~70 ms en crear los decodificadores tras Start: si el reloj ya corría, el audio quedaba
        // ese tiempo por detrás para siempre, porque el juego lo pide al ritmo al que suena (#41)
        if (!primed && (!video.empty() || !audio.empty())) primed = true, t0 = std::chrono::steady_clock::now(), logf("vídeo: el reloj arranca con la primera muestra");
        cv.notify_all();
    }
    lock.unlock();
    r->Release();
    CoUninitialize();
}

Player* get(void* h) { return static_cast<Player*>(h); }

}  // namespace

HLE(void*, sceAvPlayerInit, (const u8* init)) {
    auto* p = new Player;
    memcpy(&p->cb_obj, init + 0x50, 8), memcpy(&p->cb_fn, init + 0x58, 8);  // SceAvPlayerInitData: eventos en +0x50
    logf("vídeo: reproductor %p", static_cast<void*>(p));
    return p;
}
HLE(int, sceAvPlayerPostInit, (void*, const void*)) { return 0; }
HLE(int, sceAvPlayerAddSource, (void* h, const char* path)) {
    Player* p = get(h);
    if (!p || !path || !guest_path(path, p->path)) return kError;
    logf("vídeo: %s", path);
    p->owners++;
    p->th = std::thread([p] { p->decode(), p->drop(); });
    {
        std::unique_lock lock(p->m);
        p->cv.wait(lock, [p] { return p->opened || p->open_failed; });
        if (p->open_failed) return kError;
    }
    p->event(STATE_READY);
    return 0;
}
HLE(int, sceAvPlayerSetLooping, (void* h, bool loop)) { if (Player* p = get(h)) { std::lock_guard l(p->m); p->loop = loop; } return 0; }
HLE(int, sceAvPlayerStreamCount, (void* h)) { Player* p = get(h); return p ? int(p->streams.size()) : kError; }
HLE(int, sceAvPlayerGetStreamInfo, (void* h, u32 i, u8* info)) {
    Player* p = get(h);
    if (!p || i >= p->streams.size() || !info) return kError;
    const Stream& s = p->streams[i];
    memset(info, 0, 0x28);  // tipo; detalles en +8; duración en +0x18 y principio en +0x20, en ms
    memcpy(info, &s.type, 4);
    if (s.type == 0) {
        float aspect = 1.0f;
        memcpy(info + 8, &s.width, 4), memcpy(info + 12, &s.height, 4), memcpy(info + 16, &aspect, 4);
    } else if (s.type == 1) {
        u16 ch = u16(s.out());
        memcpy(info + 8, &ch, 2), memcpy(info + 12, &s.rate, 4);
    }
    memcpy(info + 0x18, &p->duration_ms, 8);
    return 0;
}
HLE(int, sceAvPlayerEnableStream, (void* h, u32 i)) {
    Player* p = get(h);
    if (!p || i >= p->streams.size()) return kError;
    std::lock_guard lock(p->m);
    p->streams[i].enabled = p->selection_dirty = true;
    logf("vídeo: pista %u activa", i);
    return 0;
}
HLE(int, sceAvPlayerStart, (void* h)) {
    Player* p = get(h);
    if (!p) return kError;
    {
        std::lock_guard lock(p->m);
        p->started = true, p->primed = !p->video.empty() || !p->audio.empty(), p->t0 = std::chrono::steady_clock::now();
        p->cv.notify_all();
    }
    logf("vídeo: empieza");
    p->event(STATE_PLAY);
    return 0;
}
HLE(int, sceAvPlayerPause, (void* h)) {
    Player* p = get(h);
    if (!p) return kError;
    {
        std::lock_guard lock(p->m);
        if (p->paused) return 0;
        p->paused_at = p->clock() + p->paused_total, p->paused = true;
    }
    p->event(STATE_PAUSE);
    return 0;
}
HLE(int, sceAvPlayerResume, (void* h)) {
    Player* p = get(h);
    if (!p) return kError;
    {
        std::lock_guard lock(p->m);
        if (!p->paused) return 0;
        u64 now = u64(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - p->t0).count());
        p->paused_total += now - p->paused_at, p->paused = false;
    }
    p->event(STATE_PLAY);
    return 0;
}
HLE(int, sceAvPlayerStop, (void* h)) {
    Player* p = get(h);
    if (!p) return kError;
    bool send;
    {
        std::lock_guard lock(p->m);
        p->stopped = true, send = !p->stop_sent, p->stop_sent = true;
        p->cv.notify_all();
        logf("vídeo: parado en %llu ms", p->clock());
    }
    if (send) p->event(STATE_STOP);
    return 0;
}
HLE(bool, sceAvPlayerIsActive, (void* h)) {
    Player* p = get(h);
    if (!p) return false;
    bool done, send;
    {
        std::lock_guard lock(p->m);
        done = p->opened && p->finished();
        send = done && !p->stop_sent;
        if (send) p->stop_sent = true, logf("vídeo: acaba en %llu ms", p->clock());
    }
    if (send) p->event(STATE_STOP);
    return p->opened && !done;
}
HLE(u64, sceAvPlayerCurrentTime, (void* h)) {
    Player* p = get(h);
    if (!p) return 0;
    std::lock_guard lock(p->m);
    return p->stopped ? 0 : p->clock();  // parado, sin posición: si no, el último subtítulo se queda en pantalla al saltar
}
HLE(bool, sceAvPlayerGetVideoDataEx, (void* h, u8* info)) {
    Player* p = get(h);
    if (!p || !info) return false;
    std::unique_lock lock(p->m);
    if (!p->started || p->paused || p->stopped || p->video.empty()) return false;
    u64 now = p->clock();
    if (p->video.front().second > now) return false;
    while (p->video.size() > 1 && p->video[1].second <= now) p->free_slots.push_back(p->video.front().first), p->video.pop_front();  // tarde: se saltan
    if (p->current != ~0u) p->free_slots.push_back(p->current);
    auto [slot, ms] = p->video.front();
    p->video.pop_front(), p->current = slot;
    p->cv.notify_all();
    const u8* data = p->pool + slot * p->frame_bytes;
    u32 pitch = p->pitch, height = p->height;
    // SceAvPlayerFrameInfoEx: datos, ms en +0x10; ancho, alto, aspecto en +0x18; recortes de +0x2C a +0x38; paso en +0x3C
    memset(info, 0, 0x48);
    u64 ptr = u64(data);
    float aspect = 1.0f;
    u32 rate = 30, bits = 0x0808;
    memcpy(info, &ptr, 8), memcpy(info + 0x10, &ms, 8), memcpy(info + 0x18, &p->width, 4), memcpy(info + 0x1C, &p->height, 4);
    memcpy(info + 0x20, &aspect, 4), memcpy(info + 0x28, &rate, 4), memcpy(info + 0x3C, &pitch, 4), memcpy(info + 0x40, &bits, 2);
    lock.unlock();
    cg2_movie_frame(data, pitch, height);
    return true;
}
HLE(bool, sceAvPlayerGetAudioData, (void* h, u8* info)) {
    Player* p = get(h);
    if (!p || !info) return false;
    std::unique_lock lock(p->m);
    // Lo pide su propio hilo sin pausa: se entrega a ritmo del reloj, con 100 ms de adelanto, y se espera un poco si no toca
    for (int i = 0; i < 4; i++) {
        if (!p->started || p->paused || p->stopped) return false;
        if (!p->audio.empty() && p->audio.front().ms <= p->clock() + 100) break;
        p->cv.wait_for(lock, std::chrono::milliseconds(5));
    }
    if (p->audio.empty() || p->audio.front().ms > p->clock() + 100) return false;
    p->audio_now = std::move(p->audio.front());
    p->audio.pop_front();
    if (u32 n = ++p->audio_given; n == 1 || n == 10 || n == 100 || n % 1000 == 0)  // el desfase con el reloj (#41)
        logf("vídeo: audio %u en %llu ms, con el reloj en %llu", n, p->audio_now.ms, p->clock());
    p->cv.notify_all();
    const Stream* s = nullptr;
    for (auto& st : p->streams) if (st.enabled && st.type == 1) { s = &st; break; }
    u32 ch = s ? s->out() : 2, rate = s ? s->rate : 48000, size = u32(p->audio_now.data.size());
    p->audio_ms_queued -= std::min<u64>(p->audio_ms_queued, u64(size) * 1000 / (2 * ch * rate));
    // SceAvPlayerFrameInfo: datos, ms en +0x10; canales (16 bits) en +0x18, frecuencia en +0x1C, bytes en +0x20
    memset(info, 0, 0x28);
    u64 ptr = u64(p->audio_now.data.data());
    u16 ch16 = u16(ch);
    memcpy(info, &ptr, 8), memcpy(info + 0x10, &p->audio_now.ms, 8), memcpy(info + 0x18, &ch16, 2), memcpy(info + 0x1C, &rate, 4), memcpy(info + 0x20, &size, 4);
    return true;
}
HLE(int, sceAvPlayerClose, (void* h)) {
    Player* p = get(h);
    if (!p) return kError;
    {
        std::lock_guard lock(p->m);
        p->quit = true;
        p->cv.notify_all();
    }
    // Sin esperar a que acabe el hilo (26–31 ms): el juego cierra en el hilo principal, al abrir el creador (#38). El hilo
    // borra el reproductor al acabar.
    if (p->th.joinable()) p->th.detach();
    logf("vídeo: cerrado");
    p->drop();
    return 0;
}
