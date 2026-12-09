// Sonido. FMOD mezcla dentro del juego y pide dos cosas al sistema:
//   - AJM, el decodificador de ATRAC9 (aquí, LibAtrac9 en un hilo propio);
//   - AudioOut, la salida (aquí, WASAPI en estéreo con otro hilo).
// Nada pesado corre en los hilos del juego: el de la salida solo tiene 16 KB de pila.
#include "common.h"
#include "../third_party/atrac9/libatrac9.h"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#define OK(name) HLE(int, name, ()) { return 0; }

// ---- Salida.
constexpr u32 QUEUE = 1024;  // muestras que puede tener pendientes un puerto (21 ms), o el doble de su bloque si es mayor (vídeos: 1024)
struct Port {
    u32 len = 0, channels = 0;
    bool is_float = false;
    std::deque<float> queue;  // estéreo
};
static std::mutex g_out_lock;
static std::condition_variable g_out_room;
static Port g_ports[32];
static std::atomic<u32> g_gaps;        // veces que a un puerto le faltaron muestras
static std::atomic<float> g_peak;

static void mix(float* out, u32 frames) {  // con g_out_lock
    memset(out, 0, frames * 8);
    for (Port& p : g_ports) {
        if (!p.len || p.queue.empty()) continue;
        u32 n = std::min<u32>(frames, u32(p.queue.size() / 2));
        if (n < frames) g_gaps++;
        for (u32 i = 0; i < n * 2; i++) out[i] += p.queue[i];
        p.queue.erase(p.queue.begin(), p.queue.begin() + n * 2);
    }
    float peak = g_peak;
    for (u32 i = 0; i < frames * 2; i++) out[i] = std::clamp(out[i], -1.f, 1.f), peak = std::max(peak, std::abs(out[i]));
    g_peak = peak;
}
static void save_wav(const float* s, u32 frames) {
    static FILE* f = _wfopen((g_opt.out + L"\\audio.wav").c_str(), L"wb");
    static u32 bytes = 0;
    if (!f) return;
    std::vector<short> v(frames * 2);
    for (u32 i = 0; i < frames * 2; i++) v[i] = short(s[i] * 32767);
    bytes += frames * 4;
    struct { char riff[4]; u32 size; char wave[8]; u32 fmt; unsigned short tag, ch; u32 rate, rate4; unsigned short align, bits; char data[4]; u32 n; } h{
        {'R', 'I', 'F', 'F'}, bytes + 36, {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}, 16, 1, 2, 48000, 192000, 4, 16, {'d', 'a', 't', 'a'}, bytes};
    fseek(f, 0, SEEK_SET), fwrite(&h, sizeof h, 1, f), fseek(f, 0, SEEK_END), fwrite(v.data(), 4, frames, f), fflush(f);
}
static void pull(float* out, u32 frames) {
    {
        std::lock_guard lock(g_out_lock);
        mix(out, frames);
    }
    g_out_room.notify_all();
    if (g_opt.wav) save_wav(out, frames);
}
static bool play_device(HANDLE ready) {  // suena hasta que el dispositivo desaparezca; false si no se pudo abrir
    IMMDeviceEnumerator* all = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    WAVEFORMATEX f{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 384000, 8, 32, 0};
    UINT32 size = 0;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all));
    if (SUCCEEDED(hr)) hr = all->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
    if (SUCCEEDED(hr)) hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | 0x80000000 | 0x08000000, 300000, 0, &f, nullptr);  // con conversión a lo que use Windows
    if (SUCCEEDED(hr)) hr = client->SetEventHandle(ready);
    if (SUCCEEDED(hr)) hr = client->GetBufferSize(&size);
    if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&render));
    if (SUCCEEDED(hr)) hr = client->Start();
    bool opened = SUCCEEDED(hr);
    static HRESULT last = S_FALSE;
    if (hr != last) logf("audio: WASAPI %s (%08lx), búfer de %u muestras", opened ? "abierto" : "no disponible", hr, size), last = hr;
    while (SUCCEEDED(hr)) {
        if (WaitForSingleObject(ready, 1000) != WAIT_OBJECT_0) break;
        UINT32 used = 0;
        BYTE* data = nullptr;
        hr = client->GetCurrentPadding(&used);
        if (SUCCEEDED(hr) && size > used && SUCCEEDED(hr = render->GetBuffer(size - used, &data))) {
            pull(reinterpret_cast<float*>(data), size - used);
            if (!g_opt.background_sound && !window_focused()) memset(data, 0, (size - used) * 8u);  // menú: sin sonido en segundo plano
            hr = render->ReleaseBuffer(size - used, 0);
        }
    }
    for (IUnknown* x : {static_cast<IUnknown*>(render), static_cast<IUnknown*>(client), static_cast<IUnknown*>(dev), static_cast<IUnknown*>(all)})
        if (x) x->Release();
    return opened;
}
static DWORD WINAPI out_thread(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    float silent[512];
    for (;;) {
        if (!g_opt.mute) play_device(ready);
        // Sin dispositivo: el mismo ritmo, marcado por el reloj. Se vuelve a intentar cada 2 s.
        u64 next = process_time_us(), end = next + 2000000;
        while (g_opt.mute || next < end) {
            pull(silent, 256);
            next += 5333;
            while (process_time_us() < next) Sleep(1);  // sleep_us es de los hilos del juego
        }
    }
}
HLE(int, sceAudioOutInit, ()) {
    static std::once_flag once;
    std::call_once(once, [] { CreateThread(nullptr, 1 << 20, out_thread, nullptr, 0, nullptr); });
    return 0;
}
OK(sceAudioOutSetVolume)
HLE(int, sceAudioOutOpen, (int, int type, int, u32 len, u32 freq, u32 param)) {
    static const u8 channels[8] = {1, 2, 8, 1, 2, 8, 8, 8};
    u32 format = param & 0xFF;
    if (format > 7 || !len || len > 4 * QUEUE) return logf("audio: puerto rechazado: %u muestras, formato %#x", len, param), int(0x80260004);
    if (freq != 48000) logf("audio: puerto a %u Hz, suena a 48000", freq);
    std::lock_guard lock(g_out_lock);
    for (int i = 0; i < 32; i++) {
        Port& p = g_ports[i];
        if (p.len) continue;
        p.len = len, p.channels = channels[format], p.is_float = format >= 3 && format != 6;
        logf("audio: puerto %d, tipo %d, %u muestras a %u Hz, formato %#x", i + 1, type, len, freq, param);
        return i + 1;
    }
    return int(0x80260005);
}
HLE(int, sceAudioOutClose, (int h)) {
    if (h < 1 || h > 32) return int(0x80260003);
    std::lock_guard lock(g_out_lock);
    g_ports[h - 1].len = 0, g_ports[h - 1].queue.clear();
    return 0;
}
HLE(int, sceAudioOutOutput, (int h, const void* data)) {  // bloquea mientras haya mucho pendiente: marca el ritmo de FMOD
    if (h < 1 || h > 32) return int(0x80260003);
    Port& p = g_ports[h - 1];
    std::unique_lock lock(g_out_lock);
    if (!p.len) return int(0x80260003);
    g_out_room.wait(lock, [&] { return !p.len || p.queue.size() / 2 + p.len <= std::max(QUEUE, 2 * p.len); });
    u32 n = p.len, c = p.channels;
    for (u32 i = 0; data && i < n; i++) {
        float v[8];
        for (u32 k = 0; k < c; k++) v[k] = p.is_float ? static_cast<const float*>(data)[i * c + k] : static_cast<const short*>(data)[i * c + k] / 32768.f;
        float l = v[0], r = c > 1 ? v[1] : v[0];
        if (c == 8) {  // izquierda, derecha, centro, graves, dos traseros y dos laterales
            float mid = .7071f * v[2] + .5f * v[3];
            l += mid + .7071f * (v[4] + v[6]), r += mid + .7071f * (v[5] + v[7]);
        }
        p.queue.push_back(l), p.queue.push_back(r);
    }
    return int(n);
}
HLE(int, sceAudioOutGetPortState, (int, u8* st)) { memset(st, 0, 32); st[0] = 1; st[2] = 2; st[4] = 127; return 0; }

// ---- AJM. Indicadores y tamaños, contrastados con el códec AT9 de FMOD del eboot (0xD18C40 a 0xD1A330).
enum : u64 { GET_INFO = 1 << 11, MANY_FRAMES = 1 << 12, RESET = 1 << 13, INITIALIZE = 1 << 14, GAPLESS = 1ull << 45, STREAM = 1ull << 47 };
enum : u32 { BAD_STATE = 1, BAD_DATA = 2, BAD_PARAM = 4, PARTIAL_INPUT = 8, NO_ROOM = 16 };
struct Job {  // así se guarda en el lote del juego, que reserva 0x40 (control) o 0x50 bytes (datos)
    u32 instance, run;
    u64 flags;
    const u8* in;
    u32 in_size, out_size;
    u8* out;
    u8* side;
    u64 side_size;
};
static_assert(sizeof(Job) <= 0x40);
struct Instance {
    void* handle = Atrac9GetHandle();
    Atrac9CodecInfo info{};
    u8 config[4]{};
    bool ready = false, loop = false;
    u32 frame = 0, left = 0;             // trama dentro del grupo y bytes que le quedan al grupo
    u32 total0 = 0, total = 0;           // muestras que faltan hasta el final (0: sin límite)
    u32 skip0 = 0, skip = 0;             // muestras que se tiran al principio
    u64 decoded = 0;
    ~Instance() { Atrac9ReleaseHandle(handle); }
    void rewind() {
        Atrac9ReleaseHandle(handle), handle = Atrac9GetHandle();
        ready = !Atrac9InitDecoder(handle, config) && !Atrac9GetCodecInfo(handle, &info);
        frame = 0, left = u32(info.superframeSize), decoded = 0;
    }
};
struct Batch { u32 id; std::vector<Job> jobs; };
static std::mutex g_ajm_lock;
static std::condition_variable g_ajm_work, g_ajm_done;
static std::map<u32, std::shared_ptr<Instance>> g_instances;
static std::deque<Batch> g_batches;
static u32 g_next_instance = 1, g_next_batch = 1, g_finished;  // los lotes acaban en orden
static std::atomic<u64> g_frames, g_busy_us;
static std::atomic<u32> g_errors;

static void run_job(Instance* t, const Job& j) {
    u32 result = t ? 0 : BAD_PARAM, consumed = 0, written = 0, frames = 0;
    if (t && !j.run) {
        if (j.flags & INITIALIZE && j.in_size >= 4) memcpy(t->config, j.in, 4);
        if (j.flags & (RESET | INITIALIZE)) t->total0 = t->total = t->skip0 = t->skip = 0, t->rewind();
        if (j.flags & GAPLESS && j.in_size >= 8) {
            memcpy(&t->total0, j.in, 4), t->skip0 = j.in[4] | j.in[5] << 8;
            t->total = t->total0, t->skip = t->skip0;
        }
        if (!t->ready) result |= BAD_DATA;
    } else if (t && !t->ready) {
        result |= BAD_STATE;
    } else if (t && j.in && j.out) {
        u32 bytes = u32(t->info.channels) * 2, samples = u32(t->info.frameSamples);
        bool end = false;
        std::vector<u8> tail;
        short pcm[8 * 256];
        while (!end && consumed < j.in_size) {
            u32 skip = std::min(t->skip, samples), keep = samples - skip;
            if (t->total0) keep = std::min(keep, t->total);
            if (written + keep * bytes > j.out_size) {
                if (!frames) result |= NO_ROOM;
                break;
            }
            const u8* src = j.in + consumed;
            u32 rest = j.in_size - consumed;
            if (rest < t->left) tail.assign(src, src + rest), tail.resize(t->left + 16), src = tail.data();  // el decodificador no mira dónde acaba
            int used = 0;
            if (Atrac9Decode(t->handle, src, pcm, &used)) {
                result |= BAD_DATA;
                break;
            }
            if (u32(used) > rest) {
                result |= PARTIAL_INPUT;
                break;
            }
            memcpy(j.out + written, pcm + skip * u32(t->info.channels), keep * bytes);
            written += keep * bytes, t->skip -= skip, t->decoded += keep, frames++;
            t->left -= std::min(t->left, u32(used)), consumed += u32(used);
            if (++t->frame == u32(t->info.framesInSuperframe)) consumed = std::min(consumed + t->left, j.in_size), t->frame = 0, t->left = u32(t->info.superframeSize);
            if (t->total0 && !(t->total -= keep)) end = true;
            if (!(j.flags & MANY_FRAMES)) break;
        }
        if (end && t->loop) t->rewind(), t->total = t->total0, t->skip = t->skip0;  // FMOD sabe que ha acabado porque la cuenta vuelve a 0
    }
    if (result) g_errors++;
    g_frames += frames;
    // Respuesta: resultado, cuenta, número de tramas y datos del códec, lo que se haya pedido.
    u8 side[64]{}, *p = side;
    auto add = [&](const void* v, size_t n) { memcpy(p, v, n), p += n; };
    u32 head[2] = {result, 0};
    add(head, 8);
    if (j.run && j.flags & STREAM) add(&consumed, 4), add(&written, 4), add(t ? &t->decoded : &j.side_size, 8);
    if (j.run && j.flags & MANY_FRAMES) add(&frames, 4), p += 4;
    if (j.run && j.flags & GET_INFO && t) {
        u32 info[4] = {u32(t->info.superframeSize), u32(t->info.framesInSuperframe), u32(t->info.superframeSize), u32(t->info.frameSamples)};
        add(info, 16);
    }
    if (j.side) memcpy(j.side, side, std::min<size_t>(j.side_size, sizeof side));
}
static DWORD WINAPI ajm_thread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    std::unique_lock lock(g_ajm_lock);
    for (;;) {
        g_ajm_work.wait(lock, [] { return !g_batches.empty(); });
        Batch b = std::move(g_batches.front());
        g_batches.pop_front();
        std::vector<std::shared_ptr<Instance>> who;
        for (Job& j : b.jobs) who.push_back(g_instances.contains(j.instance) ? g_instances[j.instance] : nullptr);
        lock.unlock();
        u64 start = process_time_us();
        for (size_t i = 0; i < b.jobs.size(); i++) run_job(who[i].get(), b.jobs[i]);
        g_busy_us += process_time_us() - start;
        lock.lock();
        g_finished = b.id;
        g_ajm_done.notify_all();
    }
}
HLE(int, sceAjmInitialize, (i64, u32* ctx)) {
    static std::once_flag once;
    std::call_once(once, [] { CreateThread(nullptr, 1 << 20, ajm_thread, nullptr, 0, nullptr); });
    return *ctx = 1, 0;
}
OK(sceAjmFinalize)
OK(sceAjmModuleRegister)
OK(sceAjmModuleUnregister)
OK(sceAjmBatchCancel)  // no hace falta: acaban enseguida
OK(sceAjmBatchErrorDump)
HLE(int, sceAjmInstanceCreate, (u32, u32 codec, u64 flags, u32* out)) {  // flags: versión (3 bits), canales (4), formato (3), repetir
    if (codec != 1 || flags >> 7 & 7) return logf("audio: códec %u, indicadores %llx sin hacer", codec, flags), int(0x80930003);
    std::lock_guard lock(g_ajm_lock);
    auto t = std::make_shared<Instance>();
    t->loop = flags >> 10 & 1;
    g_instances[*out = g_next_instance++] = t;
    return 0;
}
HLE(int, sceAjmInstanceDestroy, (u32, u32 id)) {
    std::lock_guard lock(g_ajm_lock);
    return g_instances.erase(id) ? 0 : int(0x80930003);
}
HLE(u8*, sceAjmBatchJobControlBufferRa, (u8* at, u32 id, u64 flags, const u8* in, u64 in_size, u8* side, u64 side_size, u64)) {
    Job j{id, 0, flags, in, u32(in_size), 0, nullptr, side, side_size};
    u8 copy[8]{};  // los parámetros están en la pila del juego; caben en el sitio de los datos de salida
    if (in) memcpy(copy, in, std::min<u64>(in_size, 8));
    memcpy(&j.out, copy, 8);
    memcpy(at, &j, sizeof j);
    return at + 0x40;
}
HLE(u8*, sceAjmBatchJobRunBufferRa, (u8* at, u32 id, u64 flags, const u8* in, u64 in_size, u8* out, u64 out_size, u8* side, u64 side_size, u64)) {
    Job j{id, 1, flags, in, u32(in_size), u32(out_size), out, side, side_size};
    memcpy(at, &j, sizeof j);
    return at + 0x50;
}
HLE(int, sceAjmBatchStartBuffer, (u32, const u8* at, u32 size, int priority, void*, u32* id)) {
    Batch b;
    for (u32 i = 0; i + 0x40 <= size;) {
        Job j;
        memcpy(&j, at + i, sizeof j);
        i += j.run ? 0x50 : 0x40;
        b.jobs.push_back(j);
    }
    for (Job& j : b.jobs)
        if (!j.run) j.in = reinterpret_cast<const u8*>(&j.out);  // b.jobs ya no se mueve
    std::unique_lock lock(g_ajm_lock);
    u32 mine = *id = b.id = g_next_batch++;
    g_batches.push_back(std::move(b));
    g_ajm_work.notify_one();
    // El lote de la mezcla (prioridad 0x28) va aparte; los demás leen de la pila de quien llama, que vuelve sin esperar.
    if (priority != 0x28) g_ajm_done.wait(lock, [&] { return i32(g_finished - mine) >= 0; });
    return 0;
}
HLE(int, sceAjmBatchWait, (u32, u32 id, u32 timeout_ms, void*)) {
    std::unique_lock lock(g_ajm_lock);
    auto done = [&] { return i32(g_finished - id) >= 0; };
    if (timeout_ms == ~0u) return g_ajm_done.wait(lock, done), 0;
    return g_ajm_done.wait_for(lock, std::chrono::milliseconds(timeout_ms), done) ? 0 : int(0x80930006);
}

std::string audio_report() {
    static u64 last;
    u64 now = process_time_us(), span = std::max<u64>(now - std::exchange(last, now), 1);
    size_t voices;
    {
        std::lock_guard lock(g_ajm_lock);
        voices = g_instances.size();
    }
    char s[200];
    snprintf(s, sizeof s, "audio: %zu decodificadores, %llu tramas, %.1f %% de un núcleo, %u errores, %u cortes, pico %.2f", voices, g_frames.exchange(0),
             100.0 * double(g_busy_us.exchange(0)) / double(span), g_errors.exchange(0), g_gaps.exchange(0), double(g_peak.exchange(0)));
    return s;
}
