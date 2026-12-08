// ANDAMIO de la fase 4: hace como que la GPU termina cada envío, sin dibujar nada.
//
// Recorre los paquetes PM4 y ejecuta solo los que el motor usa para saber por dónde va la GPU:
// marcas de fin, esperas, escrituras y copias de memoria. La fase 5 sustituye CoreGraphics2 y lo quita.
// Un hilo por cola: las colas se esperan unas a otras con WAIT_REG_MEM.
#include "common.h"
#include "hook.h"
#include "video.h"

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace {

struct Work {
    std::vector<std::pair<const u32*, u32>> buffers;  // dirección y palabras
    bool flip = false;
    int index = 0;
    i64 arg = 0;
    u32* read_ptr = nullptr;  // colas de cómputo: hasta dónde ha leído
    u32 read_value = 0;
};
struct Queue {
    std::string name;
    std::mutex lock;
    std::condition_variable cv;
    std::deque<Work> work;
    u32* ring = nullptr;
    u32 ring_size = 0, offset = 0;
    u32* read_ptr = nullptr;
    std::atomic<u64> done{0};
};
struct Listener { Equeue* eq; u64 id; void* udata; };
std::mutex g_listen_lock;
std::vector<Listener> g_listeners;
std::atomic<u32> g_seen[256];  // paquetes por código, para el informe
enum Did { kLabel, kNopLabel, kWrite, kWait, kZpass, kCopy, kFill, kInterrupt, kDids };
std::atomic<u32> g_did[kDids];  // lo que se hace de verdad (--gpu-sources); kWait: esperas que no se cumplían al llegar
const char* const kDidNames[kDids] = {"marcas", "marcas de NOP", "escrituras", "esperas", "cuentas de píxeles", "copias", "rellenos", "avisos"};
std::mutex g_queues_lock;
std::vector<Queue*> g_queues;  // 0: gráfica; las demás, de cómputo por orden de alta

u64 gpu_clock() { return process_time_us() * 100; }  // 100 MHz
u64 address(u32 lo, u32 hi) { return (u64(hi & 0xFFFF) << 32) | lo; }

bool valid(u64 a) { return a >= 0x800000000 && a < 0x2000000000; }  // módulos, memoria baja y zona del juego

void interrupt() {
    std::lock_guard lock(g_listen_lock);
    if (!g_listeners.empty()) g_did[kInterrupt]++;
    for (Listener& l : g_listeners) equeue_post(l.eq, {l.id, -14, 0x20, 0, i64(l.id), l.udata});
}
void write_label(u64 at, u32 sel, u32 lo, u32 hi) {
    if (!valid(at) || !sel) return;
    g_did[kLabel]++;
    if (sel == 1) *reinterpret_cast<std::atomic<u32>*>(at) = lo;
    else *reinterpret_cast<std::atomic<u64>*>(at) = sel == 2 ? (u64(hi) << 32 | lo) : gpu_clock();
}
bool compare(u32 fn, u32 v, u32 ref) {
    switch (fn) {
        case 1: return v < ref;
        case 2: return v <= ref;
        case 3: return v == ref;
        case 4: return v != ref;
        case 5: return v >= ref;
        case 6: return v > ref;
        default: return true;
    }
}

void run(Queue& q, const u32* p, u32 n, int depth);

void packet(Queue& q, u32 op, const u32* b, u32 n, int depth) {
    g_seen[op]++;
    switch (op) {
        case 0x10:  // NOP: el motor marca así dónde va el cambio de búfer, a veces con una marca
            if (n >= 4 && (b[0] == 0x68750778 || b[0] == 0x68750781)) g_did[kNopLabel]++, write_label(address(b[1], b[2]), 1, b[3], 0);
            break;
        case 0x33: case 0x3F:  // INDIRECT_BUFFER
            if (n >= 3 && depth < 4) run(q, reinterpret_cast<const u32*>(address(b[0], b[1])), b[2] & 0xFFFFF, depth + 1);
            break;
        case 0x37: {  // WRITE_DATA
            u32 dst = (b[0] >> 8) & 0xF;
            if (n < 4 || (dst != 1 && dst != 2 && dst != 5) || !valid(address(b[1], b[2]))) break;
            auto* to = reinterpret_cast<std::atomic<u32>*>(address(b[1], b[2]));
            g_did[kWrite]++;
            for (u32 i = 3; i < n; i++) (b[0] >> 16 & 1) ? to[0] = b[i] : to[i - 3] = b[i];
            break;
        }
        case 0x3C: {  // WAIT_REG_MEM
            if (n < 6 || !(b[0] & 0x10) || !valid(address(b[1], b[2]))) break;
            auto* at = reinterpret_cast<std::atomic<u32>*>(address(b[1] & ~3u, b[2]));
            u64 start = process_time_us();
            bool told = false;
            if (!compare(b[0] & 7, at->load() & b[4], b[3])) g_did[kWait]++;
            for (int spin = 0; !compare(b[0] & 7, at->load() & b[4], b[3]); spin++) {
                if (spin < 1000) { YieldProcessor(); continue; }
                Sleep(spin < 2000 ? 0 : 1);
                if (!told && process_time_us() - start > 2000000) {
                    told = true;
                    logf("GPU: la cola %s lleva 2 s esperando %p: vale %#x, espera (%u) %#x, máscara %#x", q.name.c_str(),
                         static_cast<void*>(at), at->load(), b[0] & 7, b[3], b[4]);
                }
            }
            break;
        }
        case 0x46:  // EVENT_WRITE: cuenta de píxeles de una consulta de visibilidad; entre principio y fin crece: visible.
                    // cg2.cpp la cambia por la de D3D11 si la hay
            if (n >= 3 && ((b[0] >> 8) & 0xF) == 1 && valid(address(b[1], b[2]))) {
                static std::atomic<u64> count;
                u64 now = (count += 100000) | 1ull << 63;
                g_did[kZpass]++;
                for (int rb = 0; rb < 8; rb++) *reinterpret_cast<u64*>(address(b[1], b[2]) + 16 * rb) = now;
            }
            break;
        case 0x47:  // EVENT_WRITE_EOP
            if (n < 5) break;
            write_label(address(b[1], b[2]), b[2] >> 29, b[3], b[4]);
            if ((b[2] >> 24) & 3) interrupt();
            break;
        case 0x48:  // EVENT_WRITE_EOS
            if (n >= 4 && (b[2] >> 29) == 2) write_label(address(b[1], b[2]), 1, b[3], 0);
            break;
        case 0x49:  // RELEASE_MEM
            if (n < 6) break;
            write_label(address(b[2], b[3]), b[1] >> 29, b[4], b[5]);
            if ((b[1] >> 24) & 7) interrupt();
            break;
        case 0x50: {  // DMA_DATA
            if (n < 6) break;
            u32 src = (b[0] >> 29) & 3, dst = (b[0] >> 20) & 3, bytes = b[5] & 0x1FFFFF;
            if (dst == 1 || src == 1 || !valid(address(b[3], b[4]))) break;  // memoria interna o registros (0x3022c)
            auto* to = reinterpret_cast<u32*>(address(b[3], b[4]));
            g_did[src == 2 ? kFill : kCopy]++;
            if (src == 2) for (u32 i = 0; i < bytes / 4; i++) to[i] = b[1];
            else if (valid(address(b[1], b[2]))) memmove(to, reinterpret_cast<void*>(address(b[1], b[2])), bytes);
            break;
        }
    }
}

void run(Queue& q, const u32* p, u32 n, int depth) {
    for (u32 i = 0; i < n;) {
        u32 h = p[i], type = h >> 30;
        if (type == 2 || h == 0) { i++; continue; }
        u32 body = ((h >> 16) & 0x3FFF) + 1;
        if (type == 0) { i += 1 + body; continue; }
        if (type != 3 || i + 1 + body > n) {
            static std::atomic<int> times{0};
            if (times++ < 8) logf("GPU: paquete raro %#x en %p (cola %s, palabra %u de %u)", h, static_cast<const void*>(p + i), q.name.c_str(), i, n);
            return;
        }
        packet(q, (h >> 8) & 0xFF, p + i + 1, body, depth);
        i += 1 + body;
    }
}

void worker(Queue* q) {
    SetThreadDescription(GetCurrentThread(), widen("GPU " + q->name).c_str());
    for (;;) {
        Work w;
        {
            std::unique_lock lock(q->lock);
            q->cv.wait(lock, [&] { return !q->work.empty(); });
            w = std::move(q->work.front());
            q->work.pop_front();
        }
        for (auto& [p, n] : w.buffers) run(*q, p, n, 0);
        if (w.read_ptr) *reinterpret_cast<std::atomic<u32>*>(w.read_ptr) = w.read_value;
        if (w.flip) video_flip(w.index, w.arg);
        q->done++;
    }
}
int add_queue(const std::string& name, u32* ring, u32 size, u32* read_ptr) {
    auto* q = new Queue;
    q->name = name;
    q->ring = ring;
    q->ring_size = size;
    q->read_ptr = read_ptr;
    std::lock_guard lock(g_queues_lock);
    g_queues.push_back(q);
    std::thread(worker, q).detach();
    return int(g_queues.size()) - 1;
}
Queue& graphics() {
    static Queue* q = (add_queue("gráfica", nullptr, 0, nullptr), g_queues[0]);
    return *q;
}
void push(Queue& q, Work&& w) {
    { std::lock_guard lock(q.lock); q.work.push_back(std::move(w)); }
    q.cv.notify_one();
}
void submit(u32 count, u32* const* dcb, const u32* sizes, Work&& w) {
    for (u32 i = 0; i < count; i++) if (dcb[i] && sizes[i]) w.buffers.push_back({dcb[i], sizes[i] / 4});
    push(graphics(), std::move(w));
}

}  // namespace

// ---- Depuración (--gpu-sources, #6): las funciones del eboot que escriben los paquetes que se atienden aquí, y desde
// dónde se las llama (BB 1.09, 941f887a…). Cada 10 s: paquetes por fotograma en run.log y, en out/gpu-sources.txt,
// la cuenta por función y vuelta.
namespace {
const struct { u64 rva; const char* name; } kSources[] = {
    {0x10778F0, "eop"}, {0x1077B30, "wait"}, {0x1078320, "eos"}, {0x108B0F0, "release_cs"}, {0x108B430, "wait_cs"},
    {0x1073B80, "write"}, {0x1073CE0, "write2"}, {0x1073E60, "dma"}, {0x1073F50, "dma2"}, {0x108A150, "dma_cs"}, {0x108A240, "dma_cs2"},
    {0x1075DA0, "event"}, {0x1077850, "event2"}, {0x1077660, "event_wait"}, {0x1074B50, "event3"}, {0x108A680, "event_cs"},
    {0x10784A0, "flip"}, {0x1078500, "flip_label"}, {0x108B330, "indirect"},
};
std::mutex g_sources_lock;
std::map<std::pair<u32, u64>, u64> g_sources;  // (función, vuelta como RVA) -> llamadas
u64 g_base;
u32 g_seen_last[256];
GUEST void spy_source(u64 id, u64* regs) {
    u64 back = *reinterpret_cast<const u64*>(regs[6]) - g_base;
    std::lock_guard lock(g_sources_lock);
    g_sources[{u32(id), back}]++;
}
}  // namespace
void gpu_sources_install() {
    if (!g_opt.gpu_sources) return;
    g_base = u64(module_by_id(1)->base);
    for (u32 i = 0; i < std::size(kSources); i++) hook_spy(kSources[i].rva, spy_source, i);
}
void gpu_sources_report(double frames) {
    if (!g_opt.gpu_sources) return;
    std::string line;
    char buf[48];
    for (int i = 0; i < 256; i++) {
        u32 now = g_seen[i].load();
        if (now != g_seen_last[i]) snprintf(buf, sizeof buf, " %#x:%.1f", i, (now - g_seen_last[i]) / std::max(frames, 1.0)), line += buf;
        g_seen_last[i] = now;
    }
    logf("GPU: paquetes por fotograma:%s", line.c_str());
    line.clear();
    for (int i = 0; i < kDids; i++) snprintf(buf, sizeof buf, "%s %s %.1f", i ? "," : "", kDidNames[i], g_did[i].exchange(0) / std::max(frames, 1.0)), line += buf;
    logf("GPU: hecho por fotograma:%s", line.c_str());
    FILE* f = _wfopen((g_opt.out + L"\\gpu-sources.txt").c_str(), L"wb");
    if (!f) return;
    {
        std::lock_guard lock(g_sources_lock);
        for (auto& [k, n] : g_sources) fprintf(f, "%s\t%llx\t%llu\n", kSources[k.first].name, 0x800000000ull + k.second, n);
    }
    fclose(f);
}

void gpu_report() {
    std::string line;
    for (int i = 0; i < 256; i++) if (g_seen[i]) line += " " + std::to_string(i) + ":" + std::to_string(g_seen[i].load());
    logf("GPU: paquetes por código:%s", line.c_str());
    std::lock_guard lock(g_queues_lock);
    for (Queue* q : g_queues) if (q->done) logf("GPU: cola %s, %llu envíos terminados", q->name.c_str(), q->done.load());
}

HLE(int, sceGnmSubmitCommandBuffers, (u32 n, u32* const* dcb, const u32* sizes, u32* const*, const u32*)) {
    submit(n, dcb, sizes, {});
    return 0;
}
HLE(int, sceGnmSubmitAndFlipCommandBuffers, (u32 n, u32* const* dcb, const u32* sizes, u32* const*, const u32*, int, int index, int, i64 arg)) {
    Work w;
    w.flip = true;
    w.index = index;
    w.arg = arg;
    video_flip_pending();
    submit(n, dcb, sizes, std::move(w));
    return 0;
}
HLE(int, sceGnmRequestFlipAndSubmitDone, (int, int index, int, i64 arg)) {
    Work w;
    w.flip = true;
    w.index = index;
    w.arg = arg;
    video_flip_pending();
    push(graphics(), std::move(w));
    return 0;
}
HLE(int, sceGnmSubmitDone, ()) { return 0; }
HLE(int, sceGnmAreSubmitsAllowed, ()) { return 1; }

HLE(int, sceGnmMapComputeQueue, (u32 pipe, u32 queue, u32* ring, u32 size, u32* read_ptr)) {
    graphics();  // la 0 siempre es la gráfica
    logf("GPU: cola de cómputo %u.%u, %u palabras", pipe, queue, size);
    if (read_ptr) *read_ptr = 0;
    return add_queue("cómputo " + std::to_string(pipe) + "." + std::to_string(queue), ring, size, read_ptr);
}
HLE(int, sceGnmMapComputeQueueWithPriority, (u32 a, u32 b, u32* c, u32 d, u32* e, u32)) { return hle_sceGnmMapComputeQueue(a, b, c, d, e); }
HLE(int, sceGnmUnmapComputeQueue, (u32)) { return 0; }
HLE(void, sceGnmDingDong, (u32 id, u32 next)) {
    Queue* q;
    { std::lock_guard lock(g_queues_lock); q = id && id < g_queues.size() ? g_queues[id] : nullptr; }
    if (!q) { logf("GPU: aviso a una cola que no existe: %u", id); return; }
    Work w;
    if (next < q->offset) {
        w.buffers.push_back({q->ring + q->offset, q->ring_size - q->offset});
        if (next) w.buffers.push_back({q->ring, next});
    } else if (next > q->offset) w.buffers.push_back({q->ring + q->offset, next - q->offset});
    w.read_ptr = q->read_ptr;
    w.read_value = next;
    q->offset = next;
    push(*q, std::move(w));
}

HLE(int, sceGnmAddEqEvent, (Equeue* eq, u64 id, void* udata)) {
    logf("GPU: aviso de fin pedido desde eboot+%#llx (id %llu)", u64(__builtin_return_address(0)) - u64(module_by_id(1)->base), id);
    std::lock_guard lock(g_listen_lock);
    g_listeners.push_back({eq, id, udata});
    return 0;
}
HLE(int, sceGnmDeleteEqEvent, (Equeue* eq, u64 id)) {
    std::lock_guard lock(g_listen_lock);
    std::erase_if(g_listeners, [&](const Listener& l) { return l.eq == eq && l.id == id; });
    return 0;
}
HLE(u64, sceGnmGetEqTimeStamp, (const KernelEvent*)) { return gpu_clock(); }
HLE(int, sceGnmGetEqEventType, (const KernelEvent* ev)) { return int(ev->data); }

// Funciones que escriben en el búfer de comandos: un NOP del tamaño que reservó el motor.
static GUEST int nop_packet(u32* cmd, u32 size) {
    if (!cmd || !size) return 0;
    memset(cmd, 0, 4ull * size);
    cmd[0] = size == 1 ? 0x80000000 : 0xC0001000 | (size - 2) << 16;
    return 0;
}
#define NOP(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&nop_packet))
NOP(sceGnmSetCsShader);
NOP(sceGnmSetEsShader);
NOP(sceGnmSetGsShader);
NOP(sceGnmSetHsShader);
NOP(sceGnmSetLsShader);
NOP(sceGnmSetPsShader);
NOP(sceGnmSetVsShader);
NOP(sceGnmUpdateGsShader);
NOP(sceGnmUpdateHsShader);
NOP(sceGnmUpdatePsShader);
NOP(sceGnmUpdateVsShader);
NOP(sceGnmInsertPopMarker);
NOP(sceGnmInsertPushMarker);
NOP(sceGnmInsertPushColorMarker);
NOP(sceGnmInsertSetMarker);
NOP(sceGnmInsertSetColorMarker);
NOP(sceGnmInsertWaitFlipDone);
// Estado inicial: ocupa 256 palabras.
static GUEST u32 init_state(u32* cmd, u32 size) { return size < 0x100 ? 0 : (nop_packet(cmd, 0x100), 0x100); }
static HostSymbol reg_draw("sceGnmDrawInitDefaultHardwareState200", reinterpret_cast<void*>(&init_state));
static HostSymbol reg_disp("sceGnmDispatchInitDefaultHardwareState", reinterpret_cast<void*>(&init_state));

static GUEST int ok0() { return 0; }
#define OK(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&ok0))
HLE(u64, sceGnmGetTheTessellationFactorRingBufferBaseAddress, ()) { return 0x1FF0000000; }  // en la zona del juego
OK(sceGnmValidateCommandBuffers);
OK(sceGnmDebugHardwareStatus);
OK(sceGnmFlushGarlic);
OK(sceGnmIsUserPaEnabled);
OK(sceGnmDriverCaptureInProgress);
OK(sceGnmSetGsRingSizes);
OK(sceGnmDisableMipStatsReport);
OK(sceRazorIsLoaded);
