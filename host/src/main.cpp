// Arranque del host: opciones, registro, captura de fallos y vigilancia.
#include "hook.h"
#include "video.h"

#include <algorithm>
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
    // El de la vez anterior se guarda (#110): un fallo que se va al reabrir el juego solo queda en ese registro
    std::wstring prev = path.substr(0, path.rfind(L'.')) + L".prev.log";
    // Al reiniciar desde el menú, el proceso anterior aún lo tiene abierto: con FILE_SHARE_DELETE se puede renombrar en uso
    // (el anterior acaba de escribir en run.prev.log) y crear uno nuevo; antes, el nuevo proceso se quedaba sin registro (#105).
    for (int i = 0; i < 40; i++) {
        MoveFileExW(path.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
        g_log = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (g_log != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) break;
        Sleep(50);
    }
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

// Opciones de la línea de órdenes (#57): una fila por opción. Añadir una es añadir una fila; --help las lista.
// Clase: interruptor (sin valor), entero, número, texto. Las de «antes» se leen primero, para cargar los ajustes del menú
// (settings.ini) antes que las demás: la línea de órdenes manda sobre el archivo.
enum class Arg { Flag, Int, Real, Text };
struct Option {
    const wchar_t* name;
    Arg arg;
    const char* value;  // cómo se llama el valor en la ayuda
    const char* help;
    void (*set)(const std::wstring& v);
    bool early = false;
};
static std::string ascii(const std::wstring& v) { return std::string(v.begin(), v.end()); }
static int whole(const std::wstring& v) { return _wtoi(v.c_str()); }
static void usage();
static const Option kOptions[] = {
    {L"--game", Arg::Text, "CARPETA", "carpeta del juego (/app0), solo lectura; obligatoria", [](auto& v) { g_opt.game = v; }},
    {L"--patch", Arg::Text, "CARPETA", "carpeta de la actualización volcada: sus archivos van por delante de los de --game (#93)", [](auto& v) { g_opt.patch = v; }},
    {L"--modules", Arg::Text, "CARPETA", "carpeta de los .bbm y los shaders traducidos; obligatoria", [](auto& v) { g_opt.modules = v; }},
    {L"--out", Arg::Text, "CARPETA", "run.log, capturas y volcados; obligatoria", [](auto& v) { g_opt.out = v; }},
    {L"--dlc", Arg::Text, "CARPETA", "los .pkg de los DLC (licencias de CUSA00900): el juego los ve instalados (#65)", [](auto& v) { g_opt.dlc = v; }},
    {L"--user", Arg::Text, "CARPETA", "donde el juego guarda la partida (por defecto, OUT\\user)", [](auto& v) { g_opt.user = v; }},
    {L"--play", Arg::Flag, nullptr, "para jugar: pantalla completa, sin capturas; los ajustes, en settings.ini junto al ejecutable", [](auto&) { g_opt.play = true; }, true},
    {L"--settings", Arg::Text, "RUTA", "los ajustes del menú del host (Back + Start o F1); manda sobre el de --play", [](auto& v) { g_opt.settings = v; }, true},
    {L"--resolution", Arg::Text, "ANCHOxALTO", "a qué tamaño dibuja el juego, de 640x360 a 7680x4320 (por defecto 1920x1080)", [](auto& v) {
         if (swscanf(v.c_str(), L"%dx%d", &g_opt.width, &g_opt.height) != 2 || g_opt.width < 640 || g_opt.height < 360 || g_opt.width > 7680 || g_opt.height > 4320)
             fatal("--resolution: ANCHOxALTO, por ejemplo 2560x1440");
     }},
    {L"--video-heap", Arg::Int, "MB", "memoria de más en cada montón de la GPU del juego, sobre la que pide la resolución (pruebas, #16)", [](auto& v) { g_opt.video_heap = whole(v); }},
    {L"--flip-mode", Arg::Int, "N", "modo de volcado del juego (Game.FlipMode): 2 = 60 fps; sin la opción, 4 (30 fps)", [](auto& v) { g_opt.flip_mode = whole(v); }},
    {L"--detail", Arg::Int, "N", "detalle a distancia (#143): 1, como en PS4; 2, 4 u 8, los modelos y sus texturas cambian N veces más lejos", [](auto& v) {
         g_opt.detail = whole(v) == 1 || whole(v) == 2 || whole(v) == 4 || whole(v) == 8 ? whole(v) : (fatal("--detail: 1, 2, 4 u 8"), 1);
     }},
    {L"--skip-logos", Arg::Flag, nullptr, "sin los logos del arranque (#142)", [](auto&) { g_opt.skip_logos = true; }},
    {L"--lod-log", Arg::Flag, nullptr, "cada 10 s, cuántos modelos cambian de nivel de detalle (#143)", [](auto&) { g_opt.lod_log = true; }},
    {L"--overlay", Arg::Int, "N", "panel de depuración (#73, #88): 0, no; 1, fps; 2, completo (izq.); 3, completo (der.)", [](auto& v) {
         g_opt.overlay = whole(v) >= 0 && whole(v) <= 3 ? whole(v) : (fatal("--overlay: 0, 1, 2 o 3"), 0);
     }},
    {L"--buttons", Arg::Text, "auto|xbox|ps4", "iconos de botones (#64): auto (según el mando), xbox o ps4", [](auto& v) {
         g_opt.buttons = v == L"auto" ? 0 : v == L"xbox" ? 1 : v == L"ps4" ? 2 : (fatal("--buttons: auto, xbox o ps4"), 0);
     }},
    {L"--online", Arg::Text, "URL|trace", "modo en línea experimental (#66): «trace» o «http://host:puerto» para <gameurl> y api_*", [](auto& v) { g_opt.online = narrow(v); }},
    {L"--online-name", Arg::Text, "NOMBRE", "nombre local de jugador para sceNpGetOnlineId con --online (#66)", [](auto& v) { g_opt.online_name = narrow(v); }},
    {L"--monitor", Arg::Int, "N", "dónde se abre la ventana: 1, el principal; 2…, los demás de izquierda a derecha", [](auto& v) { g_opt.monitor = whole(v); }},
    {L"--mute", Arg::Flag, nullptr, "sin sonido por los altavoces", [](auto&) { g_opt.mute = true; }},
    {L"--wav", Arg::Flag, nullptr, "guarda lo que suena en OUT\\audio.wav", [](auto&) { g_opt.wav = true; }},
    {L"--seconds", Arg::Int, "N", "a los N segundos, volcado de hilos y fin", [](auto& v) { g_opt.seconds = whole(v); }},
    {L"--input", Arg::Text, "S:BOTÓN,…", "pulsaciones de prueba, por ejemplo 5:cross,24:cross", [](auto& v) { g_opt.input = narrow(v); }},
    {L"--live", Arg::Flag, nullptr, "mando por OUT\\pad.txt (host/pad.sh)", [](auto&) { g_opt.live = true; }},
    {L"--selftest", Arg::Flag, nullptr, "prueba libkernel y el mando, y termina", [](auto&) { g_opt.selftest = true; }},
    {L"--trace", Arg::Text, "first|all|seq", "qué llamadas al sistema se apuntan (por defecto, la primera de cada una)", [](auto& v) {
         g_opt.trace = v == L"all" ? Trace::All : v == L"seq" ? Trace::Sequence : v == L"first" ? Trace::First : (fatal("--trace: first, all o seq"), Trace::First);
     }},
    {L"--stop-at", Arg::Text, "FUNCIÓN", "termina con código 0 al llamar a esta función", [](auto& v) { g_opt.stop_at = narrow(v); }},
    {L"--check", Arg::Flag, nullptr, "valida cada dibujo como la capa de depuración", [](auto&) { g_opt.check = true; }},
    {L"--warp", Arg::Flag, nullptr, "D3D11 por software: no toca la gráfica", [](auto&) { g_opt.warp = true; }},
    {L"--no-draw", Arg::Flag, nullptr, "prepara cada dibujo, pero no lo manda", [](auto&) { g_opt.no_draw = true; }},
    {L"--debug-layer", Arg::Flag, nullptr, "capa de depuración de D3D11, si está instalada", [](auto&) { g_opt.debug_layer = true; }},
    {L"--gpu-marks", Arg::Flag, nullptr, "una señal tras cada dibujo: si la GPU se cae, dice por cuál iba", [](auto&) { g_opt.gpu_marks = true; }},
    {L"--trace-flags", Arg::Flag, nullptr, "pruebas: cada indicador de evento que escribe el juego, con quién lo llama, en OUT\\flags-seen.tsv (#70)", [](auto&) { g_opt.trace_flags = true; }},
    {L"--hitches", Arg::Flag, nullptr, "los fotogramas lentos, con captura; una miniatura por segundo en OUT\\timeline", [](auto&) { g_opt.hitches = true; }},
    {L"--shots", Arg::Flag, nullptr, "una captura entera cada 300 fotogramas, a OUT\\shotN.bmp (llena el disco: a 4K, 32 MB cada una)", [](auto&) { g_opt.shots = true; }},
    {L"--profile", Arg::Flag, nullptr, "cada 10 ms, dónde está cada hilo del juego, a OUT\\profile.tsv", [](auto&) { g_opt.profile = true; }},
    {L"--census", Arg::Flag, nullptr, "cada 60 s, la memoria del host por tamaños, a OUT\\census-N.tsv", [](auto&) { g_opt.census = true; }},
    {L"--twins", Arg::Flag, nullptr, "al cerrar, los gemelos vivos a OUT\\twins.tsv", [](auto&) { g_opt.twins = true; }},
    {L"--counts", Arg::Flag, nullptr, "cada contador de partículas en cada paso, a OUT\\counts.txt", [](auto&) { g_opt.counts = true; }},
    {L"--keep-destroyed", Arg::Flag, nullptr, "no suelta lo que el juego destruye (prueba)", [](auto&) { g_opt.keep_destroyed = true; }},
    {L"--dump-at", Arg::Real, "SEGUNDOS", "a ese segundo, todo lo que recibe D3D11 en dos fotogramas: OUT\\frame.txt y OUT\\rt", [](auto& v) { g_opt.dump_at = _wtof(v.c_str()); }},
    {L"--dump-on", Arg::Text, "CLAVE", "el mismo volcado, en el primer fotograma con ese PS (pasado el segundo 45)", [](auto& v) { g_opt.dump_on = ascii(v); }},
    {L"--snap-ps", Arg::Text, "CLAVE,…", "en el volcado, constantes y vértices de cada dibujo con esos PS (separados por comas), tal como están al dibujar", [](auto& v) { g_opt.snap_ps = ascii(v); }},
    {L"--shader-pak", Arg::Text, "RUTA", "los shaders de ese .pak (de bbfxc.exe) sustituyen a los de los módulos (prueba)", [](auto& v) { g_opt.shader_pak = v; }},
    {L"--count-ps", Arg::Text, "CLAVE", "cuántos dibujos con ese PS (o esos: claves separadas por comas) ejecuta cada fotograma; una línea cuando cambia", [](auto& v) { g_opt.count_ps = ascii(v); }},
    {L"--null-srv", Arg::Text, "N,M…", "esas ranuras de textura (0 a 63), vacías en todas las etapas (prueba)", [](auto& v) {
         for (const wchar_t *e, *p = v.c_str(); *p; p = *e ? e + 1 : e)
             if (unsigned long n = wcstoul(p, const_cast<wchar_t**>(&e), 10); n < 64 && e != p) g_opt.null_srvs |= 1ull << n;
             else fatal("--null-srv: números de 0 a 63 separados por comas");
     }},
    {L"--rewrite", Arg::Text, "LISTA", "funciones del juego reescritas en C++ que sustituyen a la original (fase 9, #92)", [](auto& v) { g_opt.rewrite = narrow(v); }},
    {L"--rewrite-diff", Arg::Text, "LISTA", "llama a la reescrita y a la original con la misma entrada y apunta en el registro si difieren y cuánto tarda cada una (#92)", [](auto& v) { g_opt.rewrite_diff = narrow(v); }},
    {L"--route-ring-off", Arg::Flag, nullptr, "deja el suavizado de las rutas de los enemigos como en el original: a 60 fps se queda a cero cada 30 fotogramas (#74)", [](auto&) { g_opt.route_ring_fix = false; }},
    {L"--record-route", Arg::Flag, nullptr, "apunta el camino del jugador (mapa, posición, y cada pulsación de A/✕) en OUT\\route-rec.tsv, para tools/nav/recorded.py (#112)", [](auto&) { g_opt.record_route = true; }},
    {L"--cheats", Arg::Text, "LISTA", "interruptores del menú de depuración desde el arranque: nodead, exterminate, nostamina, nogoods, hide, silence, aifreeze, noattack, nomove, allnodead (pruebas)", [](auto& v) { g_opt.cheats = narrow(v); }},
    {L"--burst-shrink", Arg::Int, "N", "la ráfaga de pad.sh … burst, reducida a 1/N (por defecto 4, 480x270)", [](auto& v) { g_opt.burst_shrink = whole(v); }},
    {L"--chr-watch", Arg::Flag, nullptr, "en cada fotograma, la memoria de los enemigos a menos de 40 m (IA, personaje y módulos), a OUT\\chrwatch.bin; se lee con tools/chr/watch.py (depuración)", [](auto&) { g_opt.chr_watch = true; }},
    {L"--chr-spy", Arg::Flag, nullptr, "vigía por hardware sobre el primer enemigo que anda: quién escribe los campos de --chr-spy-at, con la pila, al registro (depuración)", [](auto&) { g_opt.chr_spy = true; }},
    {L"--chr-spy-at", Arg::Text, "R:OFF,R:OFF", "qué vigila --chr-spy: región R de --chr-watch (como tools/chr/watch.py) más OFF; por defecto 40:0x210,40:0xE0", [](auto& v) { g_opt.chr_spy_at = narrow(v); }},
    {L"--chr-trace", Arg::Flag, nullptr, "en cada fotograma, la posición de los personajes cercanos, a OUT\\chr.csv (depuración)", [](auto&) { g_opt.chr_trace = true; }},
    {L"--all-visible", Arg::Flag, nullptr, "las consultas de visibilidad dicen siempre «visible» (prueba)", [](auto&) { g_opt.all_visible = true; }},
    {L"--all-targets", Arg::Flag, nullptr, "pone también los destinos a los que el PS no escribe (sin la opción se quitan, como en GCN: #54, #62)", [](auto&) { g_opt.idle_targets = false; }},
    {L"--ring-discard", Arg::Flag, nullptr, "descarta cada anillo de vértices la primera vez que lo escribe una lista diferida (prueba del #54)", [](auto&) { g_opt.ring_discard = true; }},
    {L"--water-bias", Arg::Int, "N", "unidades de profundidad que se adelanta el agua pegada al suelo (rodeo del #54; 0 lo quita)", [](auto& v) { g_opt.water_bias = std::clamp(whole(v), 0, 127); }},
    {L"--reflect-sky", Arg::Flag, nullptr, "el cielo vuelve al reflejo plano del agua (sin la opción, no se dibuja: rodeo del #54)", [](auto&) { g_opt.no_reflect_sky = false; }},
    {L"--no-fog-depth", Arg::Flag, nullptr, "la niebla se desvanece contra la copia de la profundidad del juego, sin el agua, y se corta en recto sobre ella (sin la opción, rodeo del #54)", [](auto&) { g_opt.fog_depth = false; }},
    {L"--no-query-sync", Arg::Flag, nullptr, "lee las consultas de visibilidad antes de ExecuteCommandList, como antes (#143)", [](auto&) { g_opt.query_sync = false; }},
    {L"--no-ring-cold-fix", Arg::Flag, nullptr, "deja fallar el primer Map sin descarte de un anillo en listas diferidas (#143)", [](auto&) { g_opt.ring_cold_fix = false; }},
    {L"--no-light-hold", Arg::Flag, nullptr, "sin repetir la luz que falta un solo fotograma, como la antorcha al andar (#143)", [](auto&) { g_opt.light_hold = false; }},
    {L"--no-fog-clear-fix", Arg::Flag, nullptr, "permite que fog_depth copie la profundidad recién limpiada con ClearDSV (#143)", [](auto&) { g_opt.fog_clear_fix = false; }},
    {L"--no-mip-smooth", Arg::Flag, nullptr, "mantiene mip por punto y sesgo positivo en muestreadores secundarios con anisótropo (#143)", [](auto&) { g_opt.mip_smooth = false; }},
    {L"--yebis-bb", Arg::Flag, nullptr, "posproceso solo con los shaders de BB traducidos (yebis-only.pak), sin los de DS3 PC (#93)", [](auto&) { g_opt.yebis_bb = true; }},
    {L"--version-as", Arg::Text, "X.Y.Z", "pruebas: como si esta fuera esa versión, para ver el aviso de versión nueva (#93)", [](auto& v) { g_opt.version = narrow(v); }},
    {L"--yebis-off", Arg::Text, "RVA:N,…", "pruebas: pone a 0 el argumento N de esas funciones de YEBIS", [](auto& v) { g_opt.yebis_off = v; }},
    {L"--help", Arg::Flag, nullptr, "esta lista", [](auto&) { usage(); }, true},
};
static void usage() {
    std::string s = "uso: bbnative --game CARPETA --modules CARPETA --out CARPETA [opciones]\n";
    for (const Option& o : kOptions) {
        std::string head = "  " + narrow(o.name) + (o.value ? std::string(" ") + o.value : "");
        size_t width = 0;  // en caracteres, no en bytes: los valores llevan tildes
        for (char c : head) width += (c & 0xC0) != 0x80;
        s += head + std::string(width < 28 ? 28 - width : 1, ' ') + o.help + "\n";
    }
    DWORD done;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s.data(), DWORD(s.size()), &done, nullptr);
    ExitProcess(0);
}
// Una pasada por las opciones: las de «antes» o las demás. Avisa de las desconocidas y de los valores que faltan o no valen.
static void read_options(int argc, wchar_t** argv, bool early) {
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        const Option* o = nullptr;
        for (const Option& k : kOptions) if (a == k.name) o = &k;
        if (!o) fatal("opción desconocida: %s; bbnative --help las lista todas", narrow(a).c_str());
        std::wstring v;
        if (o->arg != Arg::Flag) {
            if (i + 1 >= argc) fatal("%s: falta %s", narrow(a).c_str(), o->value);
            v = argv[++i];
            wchar_t* end = nullptr;
            bool ok = o->arg == Arg::Int ? (wcstol(v.c_str(), &end, 10), end != v.c_str() && !*end)
                    : o->arg == Arg::Real ? (wcstod(v.c_str(), &end), end != v.c_str() && !*end)
                    : !v.empty();
            if (!ok) fatal("%s: «%s» no vale; se espera %s", narrow(a).c_str(), narrow(v).c_str(), o->value);
        }
        if (o->early == early) o->set(v);
    }
}

// #93, #130: sin opciones, como lo abre el acceso directo. Las rutas salen de moon-presence.ini (o thd.ini en instalaciones
// anteriores), junto al ejecutable (game=, patch=, dlc=, una por línea, en UTF-8); módulos, registro y partidas, junto a él.
static std::wstring install_ini(const std::wstring& dir) {
    std::wstring mp = dir + L"\\moon-presence.ini";
    if (GetFileAttributesW(mp.c_str()) != INVALID_FILE_ATTRIBUTES) return mp;
    return dir + L"\\thd.ini";
}

static std::vector<std::wstring> installed_args() {
    wchar_t exe[MAX_PATH];
    std::wstring dir(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
    dir.resize(dir.rfind(L'\\'));
    // --yebis-bb: el posproceso con los shaders de BB que traduce Setup.exe (yebis-only.pak), sin nada de DS3
    std::vector<std::wstring> args = {L"bbnative", L"--play", L"--yebis-bb", L"--modules", dir + L"\\modules", L"--out", dir + L"\\out",
                                      L"--user", dir + L"\\user"};
    std::wstring ini = install_ini(dir);
    FILE* f = _wfopen(ini.c_str(), L"rb");
    if (!f) fatal("falta %ls\\moon-presence.ini: vuelve a abrir Moon Presence (Setup.exe) para instalar", dir.c_str());
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        std::string l(line);
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        size_t eq = l.find('=');
        if (eq == l.npos) continue;
        std::string key = l.substr(0, eq), value = l.substr(eq + 1);
        if (value.empty()) continue;
        if (key == "game" || key == "patch" || key == "dlc") args.push_back(L"--" + widen(key)), args.push_back(widen(value));
    }
    fclose(f);
    return args;
}

int wmain(int argc, wchar_t** argv) {
    low_init();
    memory_init();
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::wstring> installed;
    std::vector<wchar_t*> installed_argv;
    // Instalado con Moon Presence (Setup.exe): sin --game, lo que falta sale de moon-presence.ini (o thd.ini). También al
    // reiniciar desde el menú, que vuelve a abrirse con --resolution.
    bool has_game = false;
    for (int i = 1; i < argc; i++) has_game |= std::wstring(argv[i]) == L"--game";
    wchar_t self[MAX_PATH];
    std::wstring self_dir(self, GetModuleFileNameW(nullptr, self, MAX_PATH));
    self_dir.resize(self_dir.rfind(L'\\'));
    std::wstring ini = install_ini(self_dir);
    if (argc == 1 || (!has_game && GetFileAttributesW(ini.c_str()) != INVALID_FILE_ATTRIBUTES)) {
        FreeConsole();  // abierto desde el acceso directo: sin la ventana de la consola; el registro va a out\\run.log
        installed = installed_args();
        g_opt.installed = true;
        for (int i = 1; i < argc; i++) installed.push_back(argv[i]);
        for (auto& a : installed) installed_argv.push_back(a.data());
        argc = int(installed_argv.size()), argv = installed_argv.data();
    }
    read_options(argc, argv, true);
    if (g_opt.play && g_opt.settings.empty()) {  // al jugar, junto al ejecutable
        wchar_t exe[MAX_PATH];
        std::wstring path(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
        g_opt.settings = path.substr(0, path.rfind(L'\\') + 1) + L"settings.ini";
    }
    settings_load();
    read_options(argc, argv, false);
    if (g_opt.game.empty() || g_opt.modules.empty() || g_opt.out.empty())
        fatal("uso: bbnative --game CARPETA --modules CARPETA --out CARPETA [opciones]; bbnative --help las lista todas");
    if (g_opt.user.empty()) g_opt.user = g_opt.out + L"\\user";
    CreateDirectoryW(g_opt.out.c_str(), nullptr);
    CreateDirectoryW(g_opt.user.c_str(), nullptr);
    log_open(g_opt.out + L"\\run.log");
    timeBeginPeriod(1);
    process_time_us();
    AddVectoredExceptionHandler(1, on_exception);
    g_tls_slot = TlsAlloc();
    if (g_opt.updates && update_offer()) return 0;
    load_modules();
    if (g_opt.width != 1920 || g_opt.height != 1080) {  // #45: el tamaño de la pantalla del juego, antes de que SprjWindow (0x801d969f0) cree el dispositivo
        i32* size = reinterpret_cast<i32*>(module_by_id(1)->base + 0x51289F8);  // 0x8051289f8 y 0x8051289fc en 1.09 (941f887a…5ae7)
        if (size[0] != 1920 || size[1] != 1080) fatal("--resolution: en 0x8051289f8 no está 1920x1080 sino %dx%d", size[0], size[1]);
        size[0] = g_opt.width, size[1] = g_opt.height;
        logf("pantalla del juego: %dx%d", g_opt.width, g_opt.height);
        // #63: la interfaz proyecta con ese tamaño, pero Scaleform cuenta en su escenario de 1920x1080: a 1440p la mira del
        // fijado y las barras de vida salían 4/3 más lejos de la esquina. Las lecturas de las funciones de la interfaz
        // (lea r64, [rip+…]) pasan a un par propio de 1920x1080, como las constantes de DS3 PS4 (0x800e0e4f0, 74e0d5f3…7318).
        // Proyecciones: 0x8016439b0, 0x8016448f0 y 0x801644cf0; las que las usan: 0x801654d80, 0x8016b3320 y 0x801bfb2a0;
        // y 0x8015e7ce0, que abre un menú a un lado u otro de la mitad del ancho.
        static constexpr u64 ui[] = {0x15E83AF, 0x1644357, 0x1644365, 0x1644C55, 0x1644C63, 0x16452C7, 0x16452D5, 0x1654DF6,
                                     0x1655628, 0x1654E1C, 0x1655611, 0x16B3372, 0x16B3398, 0x1BFD491, 0x1BFD4D1};
        i32* stage = static_cast<i32*>(hook_data(8));
        stage[0] = 1920, stage[1] = 1080;
        u8* base = module_by_id(1)->base;
        bool fits = true;
        for (u64 at : ui) {
            i32 disp;
            memcpy(&disp, base + at + 3, 4);
            const u64 read = at + 7 + i64(disp);
            const i64 to = reinterpret_cast<u8*>(stage) + (read - 0x51289F8) - (base + at + 7);
            fits &= base[at] == 0x48 && base[at + 1] == 0x8D && (base[at + 2] & 0xC7) == 0x05 && (read == 0x51289F8 || read == 0x51289FC) && to == i32(to);
        }
        for (u64 at : ui) {
            if (!fits) break;
            i32 disp;
            memcpy(&disp, base + at + 3, 4);
            u8 now[7];
            memcpy(now, base + at, 7);
            const i32 to = i32(reinterpret_cast<u8*>(stage) + (at + 7 + i64(disp) - 0x51289F8) - (base + at + 7));
            memcpy(now + 3, &to, 4);
            code_patch(at, base + at, now, 7);
        }
        logf(fits ? "interfaz: %zu lecturas del tamaño de la pantalla, a 1920x1080 (#63)" : "interfaz: el código no es el esperado; sigue con el tamaño de la pantalla (#63, %zu lecturas)", std::size(ui));
    }
    // #48, #16: lo que depende de la pantalla sale de los dos montones de la GPU del juego, GFX_GraphicsPrivate (2287 MB) y
    // GFX_GraphicsPrivateB (886 MB), de su tabla (0x804736dd8 y 0x804736de0 en 1.09). Medido con lo libre de cada uno
    // (cg2.cpp, gpu_heaps) en el Sueño y la clínica, a 1080p y a 4K: el primero gasta unos 285 bytes más por píxel y el
    // segundo unos 16; a 1080p, peleando con la bestia de la clínica, al segundo le quedan 108 MB. Se agrandan en 360 y 48
    // por píxel por encima de 1080p (con margen), y la memoria directa con ellos. Con 194 y sin el segundo (#48), a 4K se
    // acababan al llegar a la clínica y la pintura de sangre caía (0x802260670).
    // #143: 512 MB más en cada uno, siempre, porque el detalle a distancia se cambia sin reiniciar: en una partida larga a 1440p,
    // aún con el detalle original, llegaron a quedar 307 y 37 MB.
    {
        const u64 px = u64(g_opt.width) * u64(g_opt.height), more = px > 1920 * 1080 ? px - 1920 * 1080 : 0, mb = u64(512 + std::max(g_opt.video_heap, 0)) << 20, round = 0x1FFFFF;
        const struct { u64 rva, table; u64 per_px; const char* name; } heaps[] = {{0x4736DD8, 0x8EF00000, 360, "GFX_GraphicsPrivate"}, {0x4736DE0, 0x37600000, 48, "GFX_GraphicsPrivateB"}};
        for (const auto& h : heaps) {
            u64 extra = (more * h.per_px + mb + round) & ~round, grown = h.table + extra;
            if (!code_patch(h.rva, &h.table, &grown, 8)) fatal("--resolution: en 0x80%llx no está el montón %s de %llu MB", (unsigned long long)h.rva, h.name, (unsigned long long)(h.table >> 20));
            memory_direct_grow(extra);
            logf("montón %s: %llu MB más", h.name, (unsigned long long)(extra >> 20));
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
