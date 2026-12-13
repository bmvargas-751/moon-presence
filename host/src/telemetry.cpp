// Telemetría: cada segundo, una línea en out\telemetry.csv; el resumen, en out\telemetry.txt cada 10 s y al cerrar.
// Va siempre, también jugando (--play): para las sesiones largas y la memoria que no vuelve (#15, #16).
#include "cg2.h"

#include <psapi.h>
#include <intrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

std::string hooks_since(std::map<HookStat*, std::pair<u64, u64>>& last, double frames, size_t n);
namespace {
constexpr u32 kBuckets = 10000;  // tiempos de fotograma de 0,1 ms en 0,1 ms; el último junta lo que pasa de 1 s
std::mutex g_frame_lock;         // lo de los fotogramas
u32 g_hist[kBuckets];
u64 g_second_us, g_second_n, g_second_max, g_second_late, g_frames, g_worst, g_total_late;  // late: de más de 40 ms
u64 g_second_draws;                 // dibujos del segundo en curso
constexpr u32 kRecent = 250;        // los últimos fotogramas, en ms, para el panel de depuración (#73, #88)
float g_recent[kRecent];
u32 g_recent_n;                     // cuántos se han apuntado en total
struct Slow { u64 from, begin, end, draws, host_main, host_other; std::string hooks; };  // --hitches: fin del Present anterior, entrada en este y fin; dibujos y ciclos dentro de los ganchos del fotograma
std::vector<Slow> g_slow;               // con g_frame_lock
std::atomic<u64> g_begin, g_end;        // del Present en curso y del último
std::atomic<DWORD> g_presenter;
double g_ticks_per_us = 1;  // ciclos del procesador por microsegundo, medidos al arrancar (--hitches)

struct Sample { double t, ws, priv, gpu; };
std::mutex g_lock;  // el resto
std::vector<Sample> g_samples;
FILE* g_csv;
std::atomic<bool> g_started;
Cg2Counts g_last;
LiveStats g_live;  // el último segundo completo (#73)

double slope_per_hour(const std::vector<Sample>& s, size_t from, double Sample::*field) {  // mínimos cuadrados, MB por hora
    double n = 0, st = 0, sy = 0, stt = 0, sty = 0;
    for (size_t i = from; i < s.size(); i++) n++, st += s[i].t, sy += s[i].*field, stt += s[i].t * s[i].t, sty += s[i].t * s[i].*field;
    double d = n * stt - st * st;
    return n < 2 || d == 0 ? 0 : (n * sty - st * sy) / d * 3600;
}

void write_summary(const char* why) {  // con g_lock
    std::vector<u32> hist(kBuckets);
    u64 frames, worst;
    {
        std::lock_guard lock(g_frame_lock);
        std::copy(g_hist, g_hist + kBuckets, hist.begin());
        frames = g_frames, worst = g_worst;
    }
    u64 n = 0;
    for (u32 h : hist) n += h;
    auto below = [&](double share) {  // tiempo por debajo del cual queda esa parte de los fotogramas
        u64 want = u64(std::ceil(double(n) * share)), seen = 0;
        for (u32 i = 0; i < kBuckets; i++)
            if ((seen += hist[i]) >= want) return (i + 1) * 0.1;
        return kBuckets * 0.1;
    };
    u64 tail = std::max<u64>(n / 100, 1), took = 0;  // el 1 % peor
    double tail_ms = 0;
    for (u32 i = kBuckets; i-- > 0 && took < tail;) {
        u64 k = std::min<u64>(hist[i], tail - took);
        took += k, tail_ms += double(k) * (i + 0.5) * 0.1;
    }
    tail_ms /= double(std::max<u64>(took, 1));
    double length = g_samples.empty() ? 0 : g_samples.back().t;
    double start = length >= 600 ? 300 : length / 2;  // sin la carga del principio
    size_t from = size_t(std::lower_bound(g_samples.begin(), g_samples.end(), start, [](const Sample& s, double t) { return s.t < t; }) - g_samples.begin());
    FILE* f = _wfopen((g_opt.out + L"\\telemetry.txt").c_str(), L"wb");
    if (!f) return;
    fprintf(f, "Telemetría de la sesión: %s\n", why ? why : "en curso (se reescribe cada 10 s)");
    fprintf(f, "Duración: %.0f s; %llu fotogramas, %.1f por segundo de media\n", length, frames, length > 0 ? double(frames) / length : 0.0);
    if (n)
        fprintf(f, "Fotogramas: mediana %.1f ms; el 99 %% por debajo de %.1f ms; el 1 %% peor, %.1f ms de media (%.1f fps); el peor, %.1f ms\n",
                below(0.5), below(0.99), tail_ms, 1000 / tail_ms, worst / 1000.0);
    if (from < g_samples.size()) {
        const Sample &a = g_samples[from], &b = g_samples.back();
        fprintf(f, "Memoria, del segundo %.0f al %.0f: en uso %.0f -> %.0f MB (%+.0f MB/h); privada %.0f -> %.0f MB (%+.0f MB/h); gráfica %.0f -> %.0f MB (%+.0f MB/h)\n",
                a.t, b.t, a.ws, b.ws, slope_per_hour(g_samples, from, &Sample::ws), a.priv, b.priv, slope_per_hour(g_samples, from, &Sample::priv),
                a.gpu, b.gpu, slope_per_hour(g_samples, from, &Sample::gpu));
    }
    const Cg2Counts& c = g_last;
    fprintf(f, "Recursos vivos: %u búferes, %u texturas, %u vistas, %u estados, %u shaders, %u formatos, %u listas, %u consultas; shaders creados: %u\n",
            c.kinds[1], c.kinds[2], c.kinds[3], c.kinds[4], c.kinds[5], c.kinds[6], c.kinds[7], c.kinds[8], c.made[5]);
    fclose(f);
}

// --census: de qué está hecha la memoria del host. Los bloques ocupados de cada montón de Windows y las zonas de memoria
// comprometida fuera de la zona del juego, por tamaño (potencias de 2). Para comparar dos momentos de la misma sesión.
// Los bloques de 64 B a 16 KB se agrupan también por su primer puntero, si cae en un módulo: la tabla virtual de un objeto
// de C++ dice de quién es. Bloquea cada montón mientras lo recorre: el juego se para un momento.
void write_census(u64 second) {
    std::map<std::tuple<std::string, int, u32>, std::pair<u64, u64>> rows;  // (clase, montón o tipo, tamaño) -> (cuántos, bytes)
    auto bucket = [](u64 n) { return n ? u32(std::bit_width(n - 1)) : 0u; };
    constexpr size_t kFirst = 1 << 22;  // primeros punteros y tamaños; fuera de los montones, que se están recorriendo
    auto* first = static_cast<u64*>(VirtualAlloc(nullptr, kFirst * 16, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    size_t firsts = 0;
    std::vector<HANDLE> heap(GetProcessHeaps(0, nullptr) + 16);
    heap.resize(GetProcessHeaps(DWORD(heap.size()), heap.data()));
    for (size_t i = 0; i < heap.size(); i++) {
        u64 count[65]{}, bytes[65]{};  // sin pedir memoria mientras se recorre: el montón podría ser este
        if (!HeapLock(heap[i])) continue;
        PROCESS_HEAP_ENTRY e{};
        while (HeapWalk(heap[i], &e))
            if (e.wFlags & PROCESS_HEAP_ENTRY_BUSY) {
                count[bucket(e.cbData)]++, bytes[bucket(e.cbData)] += e.cbData;
                if (first && firsts < kFirst && e.cbData >= 64 && e.cbData <= 16384)
                    first[2 * firsts] = *static_cast<u64*>(e.lpData), first[2 * firsts + 1] = e.cbData, firsts++;
            }
        HeapUnlock(heap[i]);
        for (u32 k = 0; k < 65; k++)
            if (count[k]) rows[{"heap", int(i), k}] = {count[k], bytes[k]};
    }
    std::map<u64, std::pair<u64, u64>> by_first;
    for (size_t i = 0; i < firsts; i++) {
        auto& r = by_first[first[2 * i]];
        r.first++, r.second += first[2 * i + 1];
    }
    if (first) VirtualFree(first, 0, MEM_RELEASE);
    std::vector<std::pair<u64, u64>> images;  // los módulos de Windows cargados: inicio y fin
    HMODULE mods[1024];
    DWORD need = 0;
    EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need);
    for (DWORD i = 0; i < std::min<DWORD>(need / sizeof(HMODULE), 1024); i++)
        if (MODULEINFO mi; GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi)) images.emplace_back(u64(mi.lpBaseOfDll), u64(mi.lpBaseOfDll) + mi.SizeOfImage);
    for (auto& [q, v] : by_first) {
        bool in_module = module_at(q) || std::any_of(images.begin(), images.end(), [&](auto& im) { return q >= im.first && q < im.second; });
        auto& r = rows[{in_module ? describe(q) : "otro", -1, 0}];
        r.first += v.first, r.second += v.second;
    }
    MEMORY_BASIC_INFORMATION m;
    std::string regions = "base\tsize\tprotect\treservation\n";  // cada zona privada comprometida, para ver de quién es la que crece (#16)
    for (u64 a = 0x10000; VirtualQuery(reinterpret_cast<void*>(a), &m, sizeof m); a = u64(m.BaseAddress) + m.RegionSize) {
        u64 base = u64(m.BaseAddress);
        if (base >= 0x1000000000 && base < 0x2000000000) continue;  // la del juego (memory.cpp)
        if (m.State == MEM_COMMIT) {
            auto& r = rows[{m.Type == MEM_PRIVATE ? "private" : m.Type == MEM_MAPPED ? "mapped" : "image", int(m.Protect), bucket(m.RegionSize)}];
            r.first++, r.second += m.RegionSize;
            if (m.Type == MEM_PRIVATE && m.RegionSize >= 0x10000) {
                char line[96];
                snprintf(line, sizeof line, "%llx\t%llu\t%lx\t%llx\n", (unsigned long long)base, (unsigned long long)m.RegionSize, m.Protect, (unsigned long long)u64(m.AllocationBase));
                regions += line;
            }
        }
        if (base + m.RegionSize < base) break;
    }
    FILE* f = _wfopen((g_opt.out + L"\\census-" + std::to_wstring(second) + L".tsv").c_str(), L"wb");
    if (!f) return;
    fputs("class\tof\tlog2\tcount\tbytes\n", f);
    for (auto& [k, v] : rows) fprintf(f, "%s\t%d\t%u\t%llu\t%llu\n", std::get<0>(k).c_str(), std::get<1>(k), std::get<2>(k), v.first, v.second);
    fclose(f);
    if (FILE* z = _wfopen((g_opt.out + L"\\census-" + std::to_wstring(second) + L"-regions.tsv").c_str(), L"wb")) fputs(regions.c_str(), z), fclose(z);
}

DWORD WINAPI telemetry_thread(void*) {
    u64 last_cpu_us = 0, last_wall_us = 0;
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const u32 ncpu = std::max<u32>(si.dwNumberOfProcessors, 1);
    auto ft_us = [](const FILETIME& ft) { return ((u64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10; };

    for (u64 second = 1;; second++) {
        u64 now = process_time_us();
        if (second * 1000000 > now) Sleep(DWORD((second * 1000000 - now) / 1000));
        u64 count, sum, max, late, draws, total_frames, total_late;
        {
            std::lock_guard lock(g_frame_lock);
            count = std::exchange(g_second_n, 0), sum = std::exchange(g_second_us, 0), max = std::exchange(g_second_max, 0), late = std::exchange(g_second_late, 0);
            draws = std::exchange(g_second_draws, 0), total_frames = g_frames, total_late = g_total_late;
        }
        u64 wall_us = process_time_us();
        double cpu_pct = 0;
        if (FILETIME ct{}, et{}, kt{}, ut{}; GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
            u64 cpu_us = ft_us(kt) + ft_us(ut);
            if (last_wall_us && wall_us > last_wall_us && cpu_us >= last_cpu_us)
                cpu_pct = std::min(100.0, 100.0 * double(cpu_us - last_cpu_us) / double((wall_us - last_wall_us) * ncpu));
            last_cpu_us = cpu_us;
        }
        last_wall_us = wall_us;
        u32 nthreads = u32(game_threads().size());
        PROCESS_MEMORY_COUNTERS_EX m{};
        m.cb = sizeof m;
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
        DWORD handles = 0;
        GetProcessHandleCount(GetCurrentProcess(), &handles);
        Cg2Counts c;
        cg2_counts(c);
        double guest = double(memory_guest_bytes()) / 1048576;  // la que mapea el juego
        u64 heap_free[2]{}, heap_size[2]{};  // lo libre en los montones de la GPU del juego (#16): si se acaba, el juego no crea recursos
        gpu_heaps(heap_free, heap_size);
        std::string heaps;  // la de los montones de Windows (CRT, D3D11, controlador). Solo con --census: HeapSummary recorre cada
        if (g_opt.census) {  // montón con él bloqueado, unos 150 ms en que nadie puede pedir memoria: un tirón por segundo (#34)
            std::vector<HANDLE> heap(GetProcessHeaps(0, nullptr) + 16);
            heap.resize(GetProcessHeaps(DWORD(heap.size()), heap.data()));
            double mb = 0;
            for (HANDLE h : heap)
                if (HEAP_SUMMARY hs{sizeof hs, 0, 0, 0, 0}; HeapSummary(h, 0, &hs)) mb += double(hs.cbCommitted) / 1048576;
            heaps = std::to_string(llround(mb));
        }
        std::lock_guard lock(g_lock);
        double t = double(process_time_us()) / 1e6, ws = double(m.WorkingSetSize) / 1048576, priv = double(m.PrivateUsage) / 1048576;
        double gpu = double(c.gpu) / 1048576, gpu_shared = double(c.gpu_shared) / 1048576;
        g_samples.push_back({t, ws, priv, gpu});
        g_last = c;
        g_live = {t, total_frames, u32(count), u32(late), u32(total_late),
                  count ? sum / 1000.0 / double(count) : 0.0, max / 1000.0, count ? double(draws) / double(count) : 0.0,
                  cpu_pct, nthreads, ws, priv, guest, gpu, gpu_shared,
                  c.kinds[2], c.kinds[1], c.kinds[5], c.kinds[3], c.kinds[7]};
        fprintf(g_csv, "%llu,%llu,%.2f,%.2f,%.0f,%.0f,%.0f,%.0f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%lu,%llu,%.0f,%s,%llu,%llu,%llu,%u\n", second, count, count ? sum / 1000.0 / double(count) : 0.0,
                max / 1000.0, ws, priv, gpu, gpu_shared, c.kinds[1], c.kinds[2], c.kinds[3], c.kinds[4], c.kinds[5], c.kinds[6],
                c.kinds[7], c.kinds[8], c.made[5], handles, late, guest, heaps.c_str(), c.entries, heap_free[0] >> 20, heap_free[1] >> 20, c.fog);
        fflush(g_csv);
        if (second % 10 == 0) write_summary(nullptr);
        if (g_opt.census && second % 60 == 0) write_census(second);
        if (g_opt.hitches && second % 10 == 0) {  // lo normal, para comparar con los tirones
            static u64 last_main, last_other, last_frames;
            u64 m = g_host_ticks[0], o = g_host_ticks[1], f;
            {
                std::lock_guard frame(g_frame_lock);
                f = g_frames;
            }
            static std::map<HookStat*, std::pair<u64, u64>> hooks;
            if (f > last_frames)
                logf("host por fotograma (10 s): %.1f ms de «main» y %.1f de los demás; ms de main/demás:%s", double(m - last_main) / g_ticks_per_us / 1000 / double(f - last_frames),
                     double(o - last_other) / g_ticks_per_us / 1000 / double(f - last_frames), hooks_since(hooks, double(f - last_frames), 10).c_str());
            last_main = m, last_other = o, last_frames = f;
        }
    }
}
// --hitches: mientras un fotograma va tarde (más de 40 ms desde el último Present), dónde está el hilo que presenta,
// cada 4 ms. Si el fotograma pasa de 60 ms, una línea con los tres sitios más vistos; de 40 a 60 ms, una corta.
// También los demás hilos del juego: los que en el tirón no están esperando, y «main» siempre, con su sitio más visto.
DWORD WINAPI hitch_thread(void*) {
    std::vector<std::pair<u64, std::string>> samples;  // cuándo y dónde
    struct Busy { u64 t; std::string thread, place; };
    std::vector<Busy> busy;                            // los demás hilos, cuando no esperan
    u32 told = 0, told_short = 0;
    for (;;) {
        Sleep(4);
        u64 end = g_end;
        std::vector<Slow> slow;
        {
            std::lock_guard lock(g_frame_lock);
            slow.swap(g_slow);
        }
        for (const Slow& s : slow) {
            std::map<std::string, u32> places;
            u32 n = 0;
            for (auto& [t, w] : samples)
                if (t >= s.from && t <= s.end) places[w]++, n++;
            std::vector<std::pair<u32, std::string>> top;
            for (auto& [w, k] : places) top.emplace_back(k, w);
            std::sort(top.rbegin(), top.rend());
            std::string line;
            for (size_t i = 0; i < top.size() && i < 3; i++) line += " | " + std::to_string(top[i].first) + "× " + top[i].second;
            std::map<std::string, std::map<std::string, u32>> others;
            for (auto& b : busy)
                if (b.t >= s.from && b.t <= s.end) others[b.thread][b.place]++;
            std::string rest;
            for (auto& [thread, at] : others) {
                u32 total = 0;
                auto most = at.begin();
                std::map<std::string, u32> modules;  // dónde estaba la instrucción: el juego, el host, D3D11, el controlador…
                for (auto it = at.begin(); it != at.end(); ++it) {
                    total += it->second, most = it->second > most->second ? it : most;
                    modules[it->first.substr(0, it->first.find_first_of("+ "))] += it->second;
                }
                std::string by;
                for (auto& [m, k] : modules) by += (by.empty() ? "" : ", ") + m + " " + std::to_string(k);
                if (total >= 3) rest += " | «" + thread + "» " + std::to_string(total) + "× (" + by + "), " + std::to_string(most->second) + "× " + most->first;
            }
            if (s.end - s.from <= 60000) {  // de 40 a 60 ms: solo cuándo y dónde estaba el que presenta (#53)
                if (told_short++ < 400) logf("tirón corto: %.1f ms al %.1f s; %u muestras%s", double(s.end - s.from) / 1000, double(s.end) / 1e6, n, line.c_str());
            } else if (told++ < 400)
                logf("tirón: %.1f ms al %.1f s, %.1f dentro del Present, %llu dibujos; en el host, %.1f ms de «main» y %.1f de los demás (ms de main/demás:%s); %u muestras%s; ocupados:%s",
                     double(s.end - s.from) / 1000, double(s.end) / 1e6, double(s.end - s.begin) / 1000, s.draws, double(s.host_main) / g_ticks_per_us / 1000,
                     double(s.host_other) / g_ticks_per_us / 1000, s.hooks.c_str(), n, line.c_str(), rest.empty() ? " ninguno" : rest.c_str());
        }
        std::erase_if(samples, [&](const auto& x) { return x.first < end; });
        std::erase_if(busy, [&](const Busy& x) { return x.t < end; });
        u64 now = process_time_us();
        if (end && now - end > 40000 && g_presenter) {
            samples.emplace_back(now, where_is(g_presenter));
            for (auto& [id, name] : game_threads()) {  // «main», siempre: es a quien suele esperar el que presenta
                bool waiting = true;
                if (id == g_presenter) continue;
                std::string at = where_is(id, &waiting);
                if (!waiting || name == "main") busy.push_back({now, waiting ? name + " (espera)" : name, at});
            }
        }
    }
}
}  // namespace

std::atomic<u64> g_host_ticks[2];
std::atomic<HookStat*> g_hook_stats;
HookStat::HookStat(const char* n) : name(n), ticks{}, next(g_hook_stats.load()) {  // los de SECTION, desde cualquier hilo
    while (!g_hook_stats.compare_exchange_weak(next, this)) {}
}
static thread_local int t_depth;
static int other_than_main() {
    static thread_local int is_main = -1;
    if (is_main < 0) is_main = strcmp(thread_name(current_thread()), "main") == 0;
    return is_main ? 0 : 1;
}
HostTime::HostTime(HookStat& s) : stat(s) {
    if (g_opt.hitches && t_depth++ == 0) t0 = __rdtsc();
}
HostTime::~HostTime() {
    if (!g_opt.hitches) return;
    if (--t_depth == 0) {
        u64 d = __rdtsc() - t0;
        int i = other_than_main();
        g_host_ticks[i].fetch_add(d, std::memory_order_relaxed);
        stat.ticks[i].fetch_add(d, std::memory_order_relaxed);
    }
}
SectionTime::SectionTime(HookStat& s) : stat(s) {
    if (g_opt.hitches) t0 = __rdtsc();
}
SectionTime::~SectionTime() {
    if (g_opt.hitches) stat.ticks[other_than_main()].fetch_add(__rdtsc() - t0, std::memory_order_relaxed);
}

void telemetry_present_begin() { g_begin = process_time_us(); }
void telemetry_live(LiveStats& s, std::vector<float>& recent) {
    {
        std::lock_guard lock(g_lock);
        s = g_live;
    }
    std::lock_guard lock(g_frame_lock);
    u32 n = std::min(g_recent_n, kRecent);
    recent.resize(n);
    for (u32 i = 0; i < n; i++) recent[i] = g_recent[(g_recent_n - n + i) % kRecent];
}
u64 telemetry_last_frame() { return g_end; }

// --hitches: los ganchos que más tiempo de «main» y de los demás se han llevado desde el último Present.
static std::string hooks_of_frame() {
    static std::map<HookStat*, std::pair<u64, u64>> last;
    return hooks_since(last, 1, 7);
}
std::string hooks_since(std::map<HookStat*, std::pair<u64, u64>>& last, double frames, size_t n) {  // ms por fotograma
    std::vector<std::tuple<u64, u64, const char*>> top;
    for (HookStat* s = g_hook_stats.load(); s; s = s->next) {
        u64 a = s->ticks[0].load(std::memory_order_relaxed), b = s->ticks[1].load(std::memory_order_relaxed);
        auto& [la, lb] = last[s];
        if (a - la + b - lb > 0) top.emplace_back(a - la, b - lb, s->name);
        la = a, lb = b;
    }
    std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return std::get<0>(a) + std::get<1>(a) > std::get<0>(b) + std::get<1>(b); });  // por el total
    std::string out;
    char b[96];
    for (size_t i = 0; i < top.size() && i < n; i++)
        snprintf(b, sizeof b, "%s %s %.1f/%.1f", i ? "," : "", std::get<2>(top[i]), double(std::get<0>(top[i])) / g_ticks_per_us / 1000 / frames,
                 double(std::get<1>(top[i])) / g_ticks_per_us / 1000 / frames), out += b;
    return out;
}

void telemetry_frame() {  // en cada Present, siempre desde el mismo hilo
    static u64 last, last_draws, last_host[2];
    u64 now = process_time_us(), draws = g_all_draws.load(std::memory_order_relaxed), host[2] = {g_host_ticks[0].load(), g_host_ticks[1].load()};
    std::lock_guard lock(g_frame_lock);
    g_frames++;
    if (last) {
        u64 us = now - last;
        g_hist[std::min<u64>(us / 100, kBuckets - 1)]++;
        g_second_us += us, g_second_n++, g_second_max = std::max(g_second_max, us), g_second_late += us > 40000, g_total_late += us > 40000, g_worst = std::max(g_worst, us);
        g_second_draws += draws - last_draws, g_recent[g_recent_n++ % kRecent] = float(double(us) / 1000);
        if (g_opt.profile && us > 60000) profile_slow(last, now);
        if (g_opt.hitches && us > 40000) g_slow.push_back({last, g_begin, now, draws - last_draws, host[0] - last_host[0], host[1] - last_host[1], hooks_of_frame()});
    }
    last_draws = draws, last_host[0] = host[0], last_host[1] = host[1];
    if (g_opt.hitches) hooks_of_frame();  // el punto de partida del siguiente
    last = now, g_end = now, g_presenter = GetCurrentThreadId();
}

static DWORD WINAPI profile_thread(void*) {  // --profile: cada 10 ms; el archivo, cada 30 s y al cerrar
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    for (u64 n = 1;; n++) {
        Sleep(10);
        profile_sweep();
        if (n % 3000 == 0) profile_write();
    }
}
void telemetry_start() {
    g_csv = _wfopen((g_opt.out + L"\\telemetry.csv").c_str(), L"wb");
    if (!g_csv) return logf("telemetría: no se puede escribir telemetry.csv");
    fputs("t_s,frames,frame_ms_avg,frame_ms_max,ws_mb,private_mb,gpu_mb,gpu_shared_mb,buffers,textures,views,states,shaders,layouts,lists,queries,"
          "shaders_created,handles,frames_over_40ms,guest_mb,heaps_mb,twin_entries,gfx_free_mb,gfx_b_free_mb,fog_copies\n", g_csv);
    g_started = true;
    CloseHandle(CreateThread(nullptr, 0, telemetry_thread, nullptr, 0, nullptr));
    if (g_opt.hitches) {
        u64 t0 = process_time_us(), c0 = __rdtsc();
        Sleep(50);
        g_ticks_per_us = double(__rdtsc() - c0) / double(process_time_us() - t0);
        CloseHandle(CreateThread(nullptr, 0, hitch_thread, nullptr, 0, nullptr));
    }
    if (g_opt.profile) CloseHandle(CreateThread(nullptr, 0, profile_thread, nullptr, 0, nullptr));
}

// Al cerrar: el resumen por última vez. Desde un fallo, el candado puede tenerlo otro hilo; se espera poco.
void telemetry_close(const char* why) {
    if (!g_started) return;
    if (g_opt.profile) profile_write();
    if (g_opt.twins) cg2_dump_twins();
    for (int i = 0; i < 20; i++) {
        if (std::unique_lock lock(g_lock, std::try_to_lock); lock.owns_lock()) return write_summary(why);
        Sleep(50);
    }
}
