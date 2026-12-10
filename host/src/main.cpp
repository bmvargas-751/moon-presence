// Arranque del host: opciones, registro, captura de fallos y vigilancia.
#include "hook.h"
#include "video.h"

#include <cstdarg>
#include <mmsystem.h>
#include <psapi.h>

Options g_opt;
static HANDLE g_log = INVALID_HANDLE_VALUE;
static SRWLOCK g_log_lock = SRWLOCK_INIT;

std::wstring widen(std::string_view s) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()));
    return out;
}
std::string narrow(std::wstring_view s) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr), 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()), nullptr, nullptr);
    return out;
}

void log_open(const std::wstring& path) {
    g_log = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
}

static void log_write(const char* fmt, va_list ap) {
    char buf[2048];
    int head = snprintf(buf, 16, "%8.3f ", process_time_us() / 1e6);
    int n = vsnprintf(buf + head, sizeof buf - head - 1, fmt, ap);
    n = head + (n < 0 ? 0 : std::min(n, int(sizeof buf) - head - 2));
    if (!n || buf[n - 1] != '\n') buf[n++] = '\n';
    DWORD done;
    AcquireSRWLockExclusive(&g_log_lock);
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, buf, n, &done, nullptr);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, n, &done, nullptr);
    ReleaseSRWLockExclusive(&g_log_lock);
}
void logf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_write(fmt, ap);
    va_end(ap);
}
void fatal(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_write(fmt, ap);
    va_end(ap);
    telemetry_close("error del host");
    TerminateProcess(GetCurrentProcess(), 2);
    __builtin_unreachable();
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    const CONTEXT& c = *e->ContextRecord;
    switch (r.ExceptionCode) {
        case EXCEPTION_ACCESS_VIOLATION: case EXCEPTION_ILLEGAL_INSTRUCTION: case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO: case EXCEPTION_STACK_OVERFLOW: case EXCEPTION_BREAKPOINT:
        case EXCEPTION_DATATYPE_MISALIGNMENT: case EXCEPTION_IN_PAGE_ERROR: break;
        default: return EXCEPTION_CONTINUE_SEARCH;
    }
    static std::atomic<int> once{0};
    if (once.fetch_add(1)) Sleep(INFINITE);
    Thread* t = current_thread();
    logf("== FALLO %#lx en %s, hilo %d «%s»", r.ExceptionCode, describe(c.Rip).c_str(), thread_id(t), thread_name(t));
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        logf("   %s de %#llx", r.ExceptionInformation[0] == 8 ? "ejecución" : r.ExceptionInformation[0] ? "escritura" : "lectura",
             r.ExceptionInformation[1]);
    logf("   rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx rbp %llx rsp %llx", c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi,
         c.Rdi, c.Rbp, c.Rsp);
    logf("   r8 %llx r9 %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx", c.R8, c.R9, c.R10, c.R11, c.R12, c.R13,
         c.R14, c.R15);
    const u64* sp = reinterpret_cast<const u64*>(c.Rsp);
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(sp, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT) {
        const u64* end = reinterpret_cast<const u64*>(static_cast<u8*>(mbi.BaseAddress) + mbi.RegionSize);
        for (int shown = 0; sp < end && shown < 24; sp++)
            if (module_at(*sp)) logf("   pila %s", describe(*sp).c_str()), shown++;
    }
    telemetry_close("fallo");
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Una línea de salud cada 10 s: fotogramas, memoria, identificadores e hilos.
static void health() {
    static u64 last_time, last_flips;
    PROCESS_MEMORY_COUNTERS_EX m = {};
    m.cb = sizeof m;
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    u64 now = process_time_us(), flips = video_flip_count();
    logf("salud: %llu s, %llu fotogramas (%.1f por segundo), en uso %llu MB, reservada %llu MB, %lu identificadores", now / 1000000,
         flips, (flips - last_flips) * 1e6 / double(now - last_time), u64(m.WorkingSetSize) >> 20, u64(m.PrivateUsage) >> 20, handles);
    cg2_report(double(flips - last_flips));
    logf("%s", audio_report().c_str());
    last_time = now;
    last_flips = flips;
}

static DWORD WINAPI watchdog(void*) {
    for (int left = g_opt.seconds; left > 0; left -= 10) {
        Sleep(std::min(left, 10) * 1000);
        health();
    }
    dump_steps();
    logf("== %d s cumplidos: volcado de hilos", g_opt.seconds);
    dump_threads();
    write_sequences();
    telemetry_close("fin de --seconds");
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    low_init();
    memory_init();
    SetConsoleOutputCP(CP_UTF8);
    for (int i = 1; i < argc; i++) {  // los ajustes del menú primero: la línea de órdenes manda sobre ellos
        std::wstring a = argv[i];
        if (a == L"--settings" && i + 1 < argc) g_opt.settings = argv[i + 1];
        else if (a == L"--play" && g_opt.settings.empty()) {  // al jugar, junto al ejecutable
            wchar_t exe[MAX_PATH];
            std::wstring path(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
            g_opt.settings = path.substr(0, path.rfind(L'\\') + 1) + L"settings.ini";
        }
    }
    settings_load();
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i], v = i + 1 < argc ? argv[i + 1] : L"";
        if (a == L"--game") g_opt.game = v, i++;
        else if (a == L"--modules") g_opt.modules = v, i++;
        else if (a == L"--user") g_opt.user = v, i++;
        else if (a == L"--out") g_opt.out = v, i++;
        else if (a == L"--stop-at") g_opt.stop_at = narrow(v), i++;
        else if (a == L"--selftest") g_opt.selftest = true;
        else if (a == L"--dump-at" && i + 1 < argc) g_opt.dump_at = _wtof(argv[++i]);
        else if (a == L"--live") g_opt.live = true;
        else if (a == L"--play") g_opt.play = true;
        else if (a == L"--monitor") g_opt.monitor = _wtoi(v.c_str()), i++;
        else if (a == L"--mute") g_opt.mute = true;
        else if (a == L"--keep-destroyed") g_opt.keep_destroyed = true;
        else if (a == L"--wav") g_opt.wav = true;
        else if (a == L"--gpu-marks") g_opt.gpu_marks = true;
        else if (a == L"--check") g_opt.check = true;
        else if (a == L"--warp") g_opt.warp = true;
        else if (a == L"--no-draw") g_opt.no_draw = true;
        else if (a == L"--all-visible") g_opt.all_visible = true;
        else if (a == L"--reflect-sky") g_opt.no_reflect_sky = false;
        else if (a == L"--snap-ps" && i + 1 < argc) { std::wstring k = argv[++i]; g_opt.snap_ps.assign(k.begin(), k.end()); }
        else if (a == L"--dump-on" && i + 1 < argc) { std::wstring k = argv[++i]; g_opt.dump_on.assign(k.begin(), k.end()); }
        else if (a == L"--count-ps" && i + 1 < argc) { std::wstring k = argv[++i]; g_opt.count_ps.assign(k.begin(), k.end()); }
        else if (a == L"--null-srv" && i + 1 < argc) {  // «30,31»
            for (wchar_t *e, *p = argv[++i]; *p; p = *e ? e + 1 : e)
                if (unsigned long n = wcstoul(p, &e, 10); n < 64 && e != p) g_opt.null_srvs |= 1ull << n; else break;
        }
        else if (a == L"--counts") g_opt.counts = true;
        else if (a == L"--twins") g_opt.twins = true;
        else if (a == L"--hitches") g_opt.hitches = true;
        else if (a == L"--profile") g_opt.profile = true;
        else if (a == L"--flip-mode") g_opt.flip_mode = _wtoi(v.c_str()), i++;
        else if (a == L"--settings") i++;
        else if (a == L"--yebis-off") g_opt.yebis_off = v, i++;
        else if (a == L"--resolution") {
            if (swscanf(v.c_str(), L"%dx%d", &g_opt.width, &g_opt.height) != 2 || g_opt.width < 640 || g_opt.height < 360 || g_opt.width > 7680 || g_opt.height > 4320)
                fatal("--resolution: ANCHOxALTO, por ejemplo 2560x1440");
            i++;
        }
        else if (a == L"--census") g_opt.census = true;
        else if (a == L"--debug-layer") g_opt.debug_layer = true;
        else if (a == L"--input") g_opt.input = narrow(v), i++;
        else if (a == L"--seconds") g_opt.seconds = _wtoi(v.c_str()), i++;
        else if (a == L"--trace") g_opt.trace = v == L"all" ? Trace::All : v == L"seq" ? Trace::Sequence : Trace::First, i++;
        else fatal("opción desconocida: %s", narrow(a).c_str());
    }
    if (g_opt.game.empty() || g_opt.modules.empty() || g_opt.out.empty())
        fatal("uso: bbnative --game CARPETA --modules CARPETA --out CARPETA [--user CARPETA] [--trace first|all|seq] "
              "[--stop-at FUNCION] [--seconds N]");
    if (g_opt.user.empty()) g_opt.user = g_opt.out + L"\\user";
    CreateDirectoryW(g_opt.out.c_str(), nullptr);
    CreateDirectoryW(g_opt.user.c_str(), nullptr);
    log_open(g_opt.out + L"\\run.log");
    timeBeginPeriod(1);
    process_time_us();
    AddVectoredExceptionHandler(1, on_exception);
    g_tls_slot = TlsAlloc();
    load_modules();
    if (g_opt.width != 1920 || g_opt.height != 1080) {  // #45: el tamaño de la pantalla del juego, antes de que SprjWindow (0x801d969f0) cree el dispositivo
        i32* size = reinterpret_cast<i32*>(module_by_id(1)->base + 0x51289F8);  // 0x8051289f8 y 0x8051289fc en 1.09 (941f887a…5ae7)
        if (size[0] != 1920 || size[1] != 1080) fatal("--resolution: en 0x8051289f8 no está 1920x1080 sino %dx%d", size[0], size[1]);
        size[0] = g_opt.width, size[1] = g_opt.height;
        logf("pantalla del juego: %dx%d", g_opt.width, g_opt.height);
        // #48: los destinos que dependen de la pantalla salen del montón de vídeo del juego, de 2287 MB según su tabla (0x804736dd8 en 1.09).
        // A 1080p ocupan 402 MB y crecen con los píxeles: se agranda el montón en lo que crecen, y la memoria directa con él.
        if (u64 px = u64(g_opt.width) * u64(g_opt.height); px > 1920 * 1080) {
            u64 extra = ((px - 1920 * 1080) * 194 + 0x1FFFFF) & ~0x1FFFFFull, heap = 0x8EF00000, grown = heap + extra;
            if (!code_patch(0x4736DD8, &heap, &grown, 8)) fatal("--resolution: en 0x804736dd8 no está el montón de vídeo de 2287 MB");
            memory_direct_grow(extra);
            logf("montón de vídeo: %llu MB más", extra >> 20);
        }
    }
    if (!g_opt.selftest) cg2_install(), telemetry_start();
    if (g_opt.live) live_start();
    pad_start();
    if (g_opt.seconds) CloseHandle(CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr));
    else CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { for (;;) Sleep(10000), health(); }, nullptr, 0, nullptr));  // también al jugar (#24)
    run_main_thread();
    logf("== El hilo principal ha terminado");
    telemetry_close("fin del hilo principal");
    ExitProcess(0);
}
