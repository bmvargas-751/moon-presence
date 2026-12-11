// --chr-trace (#74): en cada fotograma, dónde está cada personaje cercano al jugador, a OUT\chr.csv. Sirve para ver si un enemigo
// avanza en todos los fotogramas o solo en algunos. En BB 1.09 (941f887a…5ae7), el módulo de física de cada personaje
// (SprjChrPhysicsModule, posición en +0x1e0) comparte la tabla virtual del módulo del jugador, que se saca como en debug.cpp.
// Los de los demás se buscan por esa tabla en la memoria cercana, en un hilo aparte, cada 5 s.
#include "cg2.h"
#include "hook.h"

#include <windows.h>
#include <immintrin.h>
#include <tlhelp32.h>

#include <algorithm>
#include <functional>
#include <utility>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
std::mutex g_lock;
std::vector<u64> g_found;  // módulos de física con la tabla del jugador
std::atomic<bool> g_scanning;
FILE* g_file;
u64 g_frame, g_last_scan;

bool ok(u64 p) { return p >= 0x10000 && p < (1ull << 44) && (p & 7) == 0; }
u64 rd64(u64 p) {
    u64 v = 0;
    SIZE_T got = 0;
    if (!ok(p) || !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(p), &v, 8, &got)) return 0;
    return v;
}
std::mutex g_ais_lock;
std::vector<u64> g_ais;  // objetos que recibe 0x8012a85c0, para buscar el enlace con su personaje

u64 player_phys(u8* base) {
    u64 wcm = *PTR(u64, base + 0x553E878);  // WorldChrMan
    u64 pl = ok(wcm) ? *PTR(u64, wcm + 0x60) : 0;
    u64 p1 = ok(pl) ? *PTR(u64, pl + 0x58) : 0;
    u64 chr = ok(p1) ? *PTR(u64, p1 + 0x8) : 0;
    u64 bag = ok(chr) ? *PTR(u64, chr + 0x3B0) : 0;
    u64 phys = ok(bag) ? *PTR(u64, bag + 0x68) : 0;
    return ok(phys) ? phys : 0;
}

void scan(u64 around, u64 vtable) {
    std::vector<u64> out;
    std::vector<u64> buf(1 << 17);  // 1 MB
    u64 from = around > (2ull << 30) ? around - (2ull << 30) : 0x10000, to = around + (2ull << 30);
    MEMORY_BASIC_INFORMATION mi;
    for (u64 at = from; at < to && VirtualQuery(reinterpret_cast<void*>(at), &mi, sizeof mi); at = u64(mi.BaseAddress) + mi.RegionSize) {
        if (mi.State != MEM_COMMIT || !(mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) || (mi.Protect & PAGE_GUARD)) continue;
        u64 end = std::min(to, u64(mi.BaseAddress) + mi.RegionSize);
        for (u64 p = std::max(at, u64(mi.BaseAddress)); p < end; p += buf.size() * 8) {
            SIZE_T got = 0, n = std::min<u64>(buf.size() * 8, end - p);
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(p), buf.data(), n, &got)) continue;
            for (size_t i = 0; i < got / 8; i++)
                if (buf[i] == vtable) out.push_back(p + i * 8);
        }
    }
    std::lock_guard lock(g_lock);
    g_found.swap(out);
    g_scanning = false;
}
}  // namespace

// --chr-watch: en cada fotograma, la memoria de cada enemigo a menos de 40 m (su IA, el dueño de la IA, el personaje, su bolsa de
// módulos y cada módulo), a OUT\chrwatch.bin; la primera vez entera y luego solo lo que cambia, de 4 en 4 bytes. Se lee con
// tools/chr/watch.py. La IA es el objeto que recibe 0x8012a85c0; su personaje, +8 → +0x10 (medido en el puente).
namespace {
constexpr u32 kRegions = 4 + 32 + 5;  // + palanca de la IA, su controlador de movimiento, el gestor de rutas, su +0x20 y su +0x78
constexpr u32 kSize[4] = {0x1000, 0x1000, 0x800, 0x100};  // IA, dueño, personaje, bolsa; cada módulo, 0x400
struct WatchRegion {
    u64 base = 0;
    std::vector<u32> prev;
};
struct WatchSlot {
    WatchRegion r[kRegions];
    u64 last_frame = 0;
};
FILE* g_watch;
std::unordered_map<u64, WatchSlot> g_slots;
std::vector<u32> g_buf;
struct WatchHeader {
    u32 frame, present;
    u64 ai, base;
    u16 region, kind;  // kind 0: entera (n palabras), 1: cambios (n parejas palabra, valor), 2: fotograma (base = dt), 3: enemigo mirado
    u32 n;
};
static_assert(sizeof(WatchHeader) == 32);

void watch_region(u64 ai, WatchRegion& r, u16 region, u64 base, u32 size, u32 present) {
    if (!ok(base)) return;
    g_buf.assign(size / 4, 0);
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(base), g_buf.data(), size, &got) || got != size) return;
    WatchHeader h{u32(g_frame), present, ai, base, region, 0, size / 4};
    if (r.base != base || r.prev.size() != g_buf.size()) {
        fwrite(&h, sizeof h, 1, g_watch);
        fwrite(g_buf.data(), 4, g_buf.size(), g_watch);
        r.base = base, r.prev = g_buf;
        return;
    }
    static std::vector<u32> pairs;
    pairs.clear();
    for (u32 i = 0; i < g_buf.size(); i++)
        if (g_buf[i] != r.prev[i]) pairs.push_back(i), pairs.push_back(g_buf[i]), r.prev[i] = g_buf[i];
    if (pairs.empty()) return;
    h.kind = 1, h.n = u32(pairs.size() / 2);
    fwrite(&h, sizeof h, 1, g_watch);
    fwrite(pairs.data(), 4, pairs.size(), g_watch);
}

// Los grafos de comportamiento (#74): el objeto que recibe 0x80099a050, ranura 10 de hkbBehaviorGraph (tabla 0x80528f7e0).
namespace {
typedef GUEST u64 (*GraphFn)(u64, u64, u64, u64, u64, u64, __m128, __m128, __m128, __m128, __m128, __m128, __m128, __m128);
GraphFn o_graph;
std::atomic<u64> g_graphs[256];
GUEST u64 h_graph(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, __m128 x0, __m128 x1, __m128 x2, __m128 x3, __m128 x4, __m128 x5,
                  __m128 x6, __m128 x7) {
    for (auto& g : g_graphs) {
        u64 v = g.load(std::memory_order_relaxed);
        if (v == a0) break;
        if (!v) {
            u64 zero = 0;
            if (g.compare_exchange_strong(zero, a0) || zero == a0) break;
        }
    }
    return o_graph(a0, a1, a2, a3, a4, a5, x0, x1, x2, x3, x4, x5, x6, x7);
}
}  // namespace

// --chr-spy (#74): el seguidor de caminos (0x8012389d0). Apunta la distancia que recibe en xmm0 y si el punto que devuelve
// (+0xe0) queda encima del personaje (param_3).
typedef GUEST u64 (*FollowFn)(u64, u64, u64, u64, u64, u64, __m128, __m128, __m128, __m128, __m128, __m128, __m128, __m128);
FollowFn o_follow;
GUEST u64 h_follow(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, __m128 x0, __m128 x1, __m128 x2, __m128 x3, __m128 x4, __m128 x5,
                   __m128 x6, __m128 x7) {
    u64 r = o_follow(a0, a1, a2, a3, a4, a5, x0, x1, x2, x3, x4, x5, x6, x7);
    static std::unordered_map<u64, std::pair<u64, float>> last;  // seguidor → (fotograma, distancia)
    static std::mutex m;
    std::lock_guard lock(m);
    const float* pt = PTR(const float, a0 + 0xE0);
    const float* me = PTR(const float, a2);
    float dx = pt[0] - me[0], dz = pt[2] - me[2], d = _mm_cvtss_f32(x0);
    bool on_me = dx * dx + dz * dz < 0.01f;
    static int told;
    auto& [lf, ld] = last[a0];
    if (on_me && told++ < 20)
        logf("--chr-spy: seguidor %llx fotograma %llu: distancia %.4f (antes %.4f, fotograma %llu), estado %u, %s",
             (unsigned long long)a0, (unsigned long long)g_frame, d, ld, (unsigned long long)lf, *PTR(const u32, a0 + 0xF0),
             on_me ? "PUNTO ENCIMA" : "normal");
    lf = g_frame, ld = d;
    return r;
}

// --chr-spy: vigía por hardware (DR0 y DR1, escritura de 4 bytes) en dos campos del primer enemigo que anda (1,5 m en 2 s).
// Los campos, con --chr-spy-at R:OFF,R:OFF: región R de --chr-watch (la numeración de tools/chr/watch.py) más OFF. Cada vez
// que cambian apunta el valor, la instrucción y las direcciones del juego que hay en la pila. Cada 10 s se vuelve a armar,
// para los hilos nuevos (#94).
std::atomic<u64> g_spy_addr[2];
u32 g_spy_prev[2];
std::atomic<int> g_spy_logged;
bool g_spy_armed;

LONG CALLBACK on_spy(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT& c = *e->ContextRecord;
    u64 dr6 = c.Dr6;
    if (!(dr6 & 3)) return EXCEPTION_CONTINUE_SEARCH;
    c.Dr6 = 0;
    u64 base = u64(module_by_id(1)->base);
    for (int i = 0; i < 2; i++) {
        if (!(dr6 & (1u << i))) continue;
        u32 v = *PTR(const u32, g_spy_addr[i].load());
        if (v == g_spy_prev[i]) continue;
        u32 old = g_spy_prev[i];
        g_spy_prev[i] = v;
        if (g_spy_logged++ > 600) continue;
        std::string st;
        char b[24];
        const u64* sp = reinterpret_cast<const u64*>(c.Rsp);
        MEMORY_BASIC_INFORMATION mbi;
        int words = 0;
        if (VirtualQuery(sp, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT)
            words = int(std::min<u64>(512, (u64(mbi.BaseAddress) + mbi.RegionSize - c.Rsp) / 8));
        for (int k = 0, shown = 0; k < words && shown < 14; k++) {
            u64 x = sp[k];
            if (module_at(x) != module_by_id(1)) continue;
            snprintf(b, sizeof b, " %llx", (unsigned long long)(x - base + 0x800000000ull)), st += b, shown++;
        }
        logf("--chr-spy: [%d] %d → %d en %llx, fotograma %llu; pila%s", i, int(old), int(v),
             (unsigned long long)(c.Rip - base + 0x800000000ull), (unsigned long long)g_frame, st.c_str());
        static int regs;
        if (regs++ < 2)
            logf("--chr-spy:   rbx %llx rbp %llx r12 %llx r13 %llx r14 %llx r15 %llx rdi %llx rsi %llx", c.Rbx, c.Rbp, c.R12, c.R13, c.R14, c.R15,
                 c.Rdi, c.Rsi);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void spy_arm_all() {
    DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    int armed = 0;
    for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        HANDLE h = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!h) continue;
        if (SuspendThread(h) != DWORD(-1)) {
            CONTEXT c{};
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(h, &c)) {
                c.Dr0 = g_spy_addr[0], c.Dr1 = g_spy_addr[1], c.Dr6 = 0;
                c.Dr7 = 0x1 | 0x4 | (1u << 16) | (3u << 18) | (1u << 20) | (3u << 22);  // L0, L1; escritura; 4 bytes
                if (SetThreadContext(h, &c)) armed++;
            }
            ResumeThread(h);
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    static bool told;
    if (!std::exchange(told, true)) logf("--chr-spy: vigía puesto en %d hilos (%llx, %llx)", armed, (unsigned long long)g_spy_addr[0].load(),
         (unsigned long long)g_spy_addr[1].load());
}

// La dirección de la región R de --chr-watch de este enemigo (0 si no la tiene).
u64 region_base(u64 ai, int r) {
    u64 owner = rd64(ai + 8), chr = rd64(owner + 0x10), bag = rd64(chr + 0x3B0);
    if (r < 4) return r == 0 ? ai : r == 1 ? owner : r == 2 ? chr : bag;
    if (r < 36) return rd64(bag + u64(r - 4) * 8);
    u64 ctrl = rd64(chr + 0x58), pad = rd64(ctrl + 0x280);
    if (!pad) pad = rd64(ctrl + 0x80);
    u64 mv = rd64(pad + 0xB0), route = rd64(mv + 0x790);
    switch (r) {
        case 36: return pad;
        case 37: return mv;
        case 38: return route;
        case 39: return rd64(route + 0x20);
        case 40: return rd64(route + 0xF8);
    }
    return 0;
}

void spy_try_arm(u64 ai, const float* p) {
    if (!g_opt.chr_spy) return;
    if (g_spy_armed) {
        if (g_frame % 600 == 0) std::thread(spy_arm_all).detach();  // los hilos nuevos
        return;
    }
    static std::unordered_map<u64, std::pair<u64, std::array<float, 3>>> seen;  // dónde estaba hace 2 s
    auto& [when, at] = seen[ai];
    if (!when || g_frame - when > 240) when = g_frame, at = {p[0], p[1], p[2]};
    float dx = p[0] - at[0], dz = p[2] - at[2];
    if (g_frame - when < 120 || dx * dx + dz * dz < 1.5f * 1.5f) return;  // anda: 1,5 m en 2 s
    std::string spec = g_opt.chr_spy_at.empty() ? "40:0x210,40:0xE0" : g_opt.chr_spy_at;  // por defecto, lo último del #74
    u64 addr[2] = {};
    int n = 0;
    for (size_t at = 0; at < spec.size() && n < 2;) {
        size_t end = spec.find(',', at);
        if (end == std::string::npos) end = spec.size();
        int r = -1;
        unsigned long long off = 0;
        if (sscanf(spec.substr(at, end - at).c_str(), "%d:%lli", &r, &off) != 2) return complain("--chr-spy-at: R:OFF,R:OFF");
        u64 base = region_base(ai, r);
        if (!base) return;  // este enemigo no tiene esa región; otro
        addr[n++] = base + off;
        at = end + 1;
    }
    if (!n) return;
    g_spy_armed = true;
    for (int i = 0; i < 2; i++) {
        g_spy_addr[i] = addr[i < n ? i : 0];
        g_spy_prev[i] = *PTR(const u32, g_spy_addr[i].load());
    }
    logf("--chr-spy: enemigo %llx; vigilo %llx (%u) y %llx (%u)", (unsigned long long)ai, (unsigned long long)addr[0], g_spy_prev[0],
         (unsigned long long)g_spy_addr[1].load(), g_spy_prev[1]);
    AddVectoredExceptionHandler(1, on_spy);
    std::thread(spy_arm_all).detach();
}

void chr_watch_frame(u8* base, u64 me, u32 present, float dt) {
    if (!g_opt.chr_watch && !g_opt.chr_spy) return;
    if (!g_watch) {
        g_watch = _wfopen((g_opt.out + L"\\chrwatch.bin").c_str(), L"wb");
        if (!g_watch) return complain("--chr-watch: no se puede escribir chrwatch.bin");
        fwrite("CHRWATCH", 8, 1, g_watch);
        logf("--chr-watch: la memoria de los enemigos a menos de 40 m, a chrwatch.bin");
    }
    (void)base;
    u32 dtb;
    memcpy(&dtb, &dt, 4);
    WatchHeader fh{u32(g_frame), present, 0, dtb, 0xFFFF, 2, 0};
    fwrite(&fh, sizeof fh, 1, g_watch);
    std::vector<u64> ais;
    {
        std::lock_guard l2(g_ais_lock);
        ais = g_ais;
    }
    const float* mp = PTR(const float, me + 0x1E0);
    for (u64 ai : ais) {
        u64 owner = rd64(ai + 8), chr = rd64(owner + 0x10), bag = rd64(chr + 0x3B0), phys = rd64(bag + 0x68);
        if (!phys || std::find(g_found.begin(), g_found.end(), phys) == g_found.end()) continue;
        const float* p = PTR(const float, phys + 0x1E0);
        float dx = p[0] - mp[0], dy = p[1] - mp[1], dz = p[2] - mp[2];
        if (!(dx * dx + dy * dy + dz * dz < 40.0f * 40.0f)) continue;
        spy_try_arm(ai, p);
        WatchSlot& w = g_slots[ai];
        WatchHeader sh{u32(g_frame), present, ai, 0, 0xFFFE, 3, 0};  // este enemigo se mira en este fotograma
        fwrite(&sh, sizeof sh, 1, g_watch);
        u64 bases[4] = {ai, owner, chr, bag};
        for (u16 i = 0; i < 4; i++) watch_region(ai, w.r[i], i, bases[i], kSize[i], present);
        for (u16 i = 0; i < 32; i++) watch_region(ai, w.r[4 + i], 4 + i, rd64(bag + i * 8), 0x400, present);
        u64 ctrl = rd64(chr + 0x58), pad = rd64(ctrl + 0x280);
        if (!pad) pad = rd64(ctrl + 0x80);
        if (pad) {
            u64 mv = rd64(pad + 0xB0), route = rd64(mv + 0x790);
            watch_region(ai, w.r[36], 36, pad, 0x200, present);
            watch_region(ai, w.r[37], 37, mv, 0x400, present);
            watch_region(ai, w.r[38], 38, route, 0x200, present);
            watch_region(ai, w.r[39], 39, rd64(route + 0x20), 0x600, present);
            watch_region(ai, w.r[40], 40, rd64(route + 0xF8), 0x300, present);
        }
        w.last_frame = g_frame;
    }
    // las variables de cada grafo de comportamiento (región 100; IA = el grafo; el nombre del grafo, en hkb.txt)
    for (auto& gg : g_graphs) {
        u64 g = gg.load(std::memory_order_relaxed);
        if (!g) break;
        u64 set = rd64(g + 0x108), vals = rd64(set + 0x10);
        u32 n = u32(rd64(set + 0x18));
        if (!vals || !n || n > 256) continue;
        WatchSlot& w = g_slots[g];
        watch_region(g, w.r[0], 100, vals, n * 4, present);
    }
    if (g_frame % 60 == 0) fflush(g_watch);
}
}  // namespace

// En el hilo principal del juego, una vez por fotograma (h_task_run, cg2.cpp), antes de las tareas.
void chr_trace_tick(float dt, u32 present) {
    if (!g_opt.chr_trace && !g_opt.chr_watch && !g_opt.chr_spy) return;
    u8* base = module_by_id(1)->base;
    u64 me = player_phys(base);
    g_frame++;
    if (!me) return;
    if (!g_file) {
        g_file = _wfopen((g_opt.out + L"\\chr.csv").c_str(), L"wb");
        if (!g_file) return complain("--chr-trace: no se puede escribir chr.csv");
        fputs("frame,present,us,dt,who,x,y,z,yaw\n", g_file);
        logf("--chr-trace: posiciones de los personajes cercanos, a chr.csv");
    }
    u64 now = process_time_us();
    if (!g_scanning && now - g_last_scan > 5000000) {
        g_scanning = true, g_last_scan = now;
        std::thread(scan, me, *PTR(u64, me)).detach();
    }
    const float* mp = PTR(const float, me + 0x1E0);
    std::lock_guard lock(g_lock);
    for (u64 m : g_found) {
        if (*PTR(u64, m) != *PTR(u64, me)) continue;
        const float* p = PTR(const float, m + 0x1E0);
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
        float dx = p[0] - mp[0], dy = p[1] - mp[1], dz = p[2] - mp[2];
        if (dx * dx + dy * dy + dz * dz > 60.0f * 60.0f) continue;
        fprintf(g_file, "%llu,%u,%llu,%.6f,%s%llx,%.4f,%.4f,%.4f,%.5f\n", (unsigned long long)g_frame, present, (unsigned long long)now, dt, m == me ? "P" : "",
                (unsigned long long)(m & 0xFFFFFFFFF), p[0], p[1], p[2], *PTR(const float, m + 0x1D4));
    }
    if (g_frame % 60 == 0) fflush(g_file);
    chr_watch_frame(base, me, present, dt);
}

// --chr-trace: también el tiempo que recibe la IA de cada personaje (0x8012a85c0, en xmm0), resumido cada 10 s (#74).
namespace {
typedef GUEST u64 (*AiFn)(u64, u64, u64, u64, u64, u64, float);
AiFn o_ai;
std::mutex g_ai_lock;
std::vector<std::pair<float, u32>> g_ai_dt;
u64 g_ai_calls, g_ai_t0;
GUEST u64 h_ai(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, float dt) {
    {
        std::lock_guard lock(g_ai_lock);
        g_ai_calls++;
        {
            std::lock_guard l2(g_ais_lock);
            if (g_ais.size() < 512 && std::find(g_ais.begin(), g_ais.end(), a0) == g_ais.end()) g_ais.push_back(a0);
        }
        auto it = std::find_if(g_ai_dt.begin(), g_ai_dt.end(), [&](auto& e) { return std::fabs(e.first - dt) < 1e-5f; });
        if (it != g_ai_dt.end()) it->second++;
        else if (g_ai_dt.size() < 8) g_ai_dt.push_back({dt, 1});
        u64 now = process_time_us();
        if (!g_ai_t0) g_ai_t0 = now;
        if (now - g_ai_t0 > 10000000) {
            std::string t;
            char b[48];
            for (auto& e : g_ai_dt) snprintf(b, sizeof b, " %.2f ms ×%u;", e.first * 1000, e.second), t += b;
            logf("--chr-trace: IA, %llu llamadas en 10 s:%s", (unsigned long long)g_ai_calls, t.c_str());
            g_ai_dt.clear(), g_ai_calls = 0, g_ai_t0 = now;
        }
    }
    return o_ai(a0, a1, a2, a3, a4, a5, dt);
}
}  // namespace

void chr_trace_install() {
    if (!g_opt.chr_trace && !g_opt.chr_watch && !g_opt.chr_spy) return;
    o_ai = reinterpret_cast<AiFn>(hook_function(0x12A85C0, reinterpret_cast<void*>(h_ai)));
    if (g_opt.chr_spy) o_graph = reinterpret_cast<GraphFn>(hook_function(0x99A050, reinterpret_cast<void*>(h_graph)));
    if (g_opt.chr_spy) o_follow = reinterpret_cast<FollowFn>(hook_function(0x12389D0, reinterpret_cast<void*>(h_follow)));
}
