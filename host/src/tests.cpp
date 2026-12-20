// bbnative --selftest: prueba las funciones de libkernel tal como las llama el juego (por nombre y con su ABI).
#include "cg2.h"
#include "rewrite.h"

#include <windows.h>
#include <xinput.h>
PadState pad_from_xinput(const XINPUT_GAMEPAD& g);  // pad.cpp

#include <cmath>
#include <vector>

template <class R = int, class... A> static R call(const char* name, A... args) {
    void* f = find_host_symbol(name);
    if (!f) fatal("no existe %s", name);
    return reinterpret_cast<GUEST R (*)(A...)>(f)(args...);
}
static int g_bad, g_total;
static void check(bool ok, const char* what) {
    g_total++;
    if (!ok) g_bad++;
    logf("%s %s", ok ? "bien:" : "MAL: ", what);
}
#define U(x) u64(x)
constexpr int E(int e) { return int(0x80020000u | u32(e)); }

struct Shared { void *mutex = nullptr, *cond = nullptr, *sema = nullptr, *rw = nullptr; std::atomic<int> count{0}, ready{0}; int plain = 0, tokens = 0; };
static Shared* g;

static u64 start(GUEST void* (*fn)(void*), void* arg = nullptr) {
    u64 t = 0;
    call("scePthreadCreate", &t, U(0), fn, arg, "prueba");
    return t;
}
static void join(u64 t) { call("scePthreadJoin", t, U(0)); }

static GUEST void* add_many(void*) {
    for (int i = 0; i < 20000; i++) call("scePthreadMutexLock", &g->mutex), g->plain++, call("scePthreadMutexUnlock", &g->mutex);
    return nullptr;
}
static GUEST void* wait_once(void*) {  // como la cola del juego: espera una vez y no vuelve a mirar
    call("scePthreadMutexLock", &g->mutex);
    g->ready++;
    call("scePthreadCondWait", &g->cond, &g->mutex);
    if (g->tokens > 0) g->tokens--, g->count++;
    else g->count += 1000;  // despertó sin aviso
    call("scePthreadMutexUnlock", &g->mutex);
    return nullptr;
}
static GUEST void* write_locked(void*) {
    for (int i = 0; i < 5000; i++) call("scePthreadRwlockWrlock", &g->rw), g->plain++, call("scePthreadRwlockUnlock", &g->rw);
    return nullptr;
}
static GUEST void* signal_later(void*) { call("sceKernelUsleep", 20000u); call("sceKernelSignalSema", g->sema, 2); return nullptr; }
static GUEST void* exit_early(void*) { call<void>("scePthreadExit", U(77)); return nullptr; }

static void threads() {
    g = new Shared;
    std::vector<u64> ts;
    for (int i = 0; i < 8; i++) ts.push_back(start(add_many));
    for (u64 t : ts) join(t);
    check(g->plain == 160000, "mutex: 8 hilos suman sin perder nada");
    check(ts[0] < (1ull << 40), "el identificador de hilo cabe en 40 bits");
    check(call("scePthreadMutexLock", &g->mutex) == 0 && call("scePthreadMutexLock", &g->mutex) == E(G_EDEADLK), "mutex normal: volver a cerrarlo da EDEADLK");
    call("scePthreadMutexUnlock", &g->mutex);
    check(call("scePthreadMutexUnlock", &g->mutex) == E(G_EPERM), "mutex: soltarlo sin tenerlo da EPERM");
    void *attr, *rec = nullptr;
    call("scePthreadMutexattrInit", &attr);
    call("scePthreadMutexattrSettype", &attr, 2);
    call("scePthreadMutexInit", &rec, &attr, "");
    check(!call("scePthreadMutexLock", &rec) && !call("scePthreadMutexLock", &rec) && !call("scePthreadMutexUnlock", &rec) && !call("scePthreadMutexUnlock", &rec), "mutex recursivo");

    for (int round = 0; round < 200; round++) {
        g->ready = 0;
        ts.clear();
        for (int i = 0; i < 4; i++) ts.push_back(start(wait_once));
        while (g->ready < 4) SwitchToThread();
        for (int i = 0; i < 4; i++) {
            call("scePthreadMutexLock", &g->mutex);
            g->tokens++;
            call("scePthreadCondSignal", &g->cond);
            call("scePthreadMutexUnlock", &g->mutex);
        }
        for (u64 t : ts) join(t);
    }
    check(g->count == 800, "condición: un aviso, un hilo; nadie despierta de más (800 avisos)");
    call("scePthreadMutexLock", &g->mutex);
    u64 t0 = process_time_us();
    int err = call("scePthreadCondTimedwait", &g->cond, &g->mutex, 30000u);
    check(err == E(G_ETIMEDOUT) && process_time_us() - t0 >= 29000, "condición: el plazo vence");
    call("scePthreadMutexUnlock", &g->mutex);

    g->plain = 0;
    ts.clear();
    for (int i = 0; i < 4; i++) ts.push_back(start(write_locked));
    for (u64 t : ts) join(t);
    check(g->plain == 20000, "rwlock: 4 escritores sin pisarse");
    call("scePthreadRwlockRdlock", &g->rw);
    check(!call("scePthreadRwlockTryrdlock", &g->rw) && call("scePthreadRwlockTrywrlock", &g->rw) == E(G_EBUSY), "rwlock: varios lectores y ningún escritor");

    call("sceKernelCreateSema", &g->sema, "s", 1u, 0, 10, U(0));
    u64 t = start(signal_later);
    check(call("sceKernelPollSema", g->sema, 1) == E(G_EBUSY) && call("sceKernelWaitSema", g->sema, 2, U(0)) == 0, "semáforo: espera a tener 2");
    u32 us = 15000;
    check(call("sceKernelWaitSema", g->sema, 1, &us) == E(G_ETIMEDOUT) && us == 0, "semáforo: el plazo vence y se descuenta");
    join(t);
    void* result = nullptr;
    call("scePthreadJoin", start(exit_early), &result);
    check(U(result) == 77, "scePthreadExit devuelve su valor a quien espera");
    check(call("scePthreadSetaffinity", U(0), U(1)) == E(G_ESRCH), "hilo nulo: ESRCH");
}

static void events() {
    Equeue* eq = nullptr;
    KernelEvent ev[4];
    int n = -1;
    u32 us = 10000;
    call("sceKernelCreateEqueue", &eq, "q");
    check(call("sceKernelWaitEqueue", eq, ev, 4, &n, &us) == E(G_ETIMEDOUT) && n == 0, "cola de eventos: vacía, el plazo vence");
    equeue_post(eq, {6, -13, 0, 0, 1, nullptr});
    equeue_post(eq, {6, -13, 0, 0, 2, nullptr});
    equeue_post(eq, {7, -13, 0, 0, 3, nullptr});
    check(call("sceKernelWaitEqueue", eq, ev, 4, &n, U(0)) == 0 && n == 2 && ev[0].data == 2 && ev[1].data == 3, "cola de eventos: los repetidos se juntan");
}

static void memory() {
    u64 phys = 0, a = 0, type_start, type_end;
    int type = -1, prot = 0;
    check(!call("sceKernelAllocateDirectMemory", i64(0), i64(1) << 32, U(0x40000), U(0x10000), 3, &phys), "memoria directa: asignar");
    check(!call("sceKernelMapDirectMemory", &a, U(0x40000), 0x33, 0, phys, U(0x200000)) && a % 0x200000 == 0 && a < (1ull << 40), "memoria directa: mapear alineada y por debajo de 1 TB");
    *reinterpret_cast<u32*>(a + 0x3FFFC) = 42;
    check(!call("sceKernelGetDirectMemoryType", phys + 0x4000, &type, &type_start, &type_end) && type == 3 && type_end == phys + 0x40000, "memoria directa: tipo y límites");
    call("sceKernelMprotect", a + 0x4000, U(0x4000), 1);
    u64 s = 0, e = 0;
    check(!call("sceKernelQueryMemoryProtection", a + 0x5000, &s, &e, &prot) && prot == 1 && s == a + 0x4000 && e == a + 0x8000, "proteger una página parte la zona en tres");
    call("sceKernelMunmap", a + 0x8000, U(0x4000));
    check(call("sceKernelQueryMemoryProtection", a + 0x8000, &s, &e, &prot) == E(G_EACCES) && *reinterpret_cast<u32*>(a + 0x3FFFC) == 42, "desmapear un trozo deja el resto");
    check(!call("sceKernelReleaseDirectMemory", phys, U(0x40000)) && call("sceKernelQueryMemoryProtection", a, &s, &e, &prot) == E(G_EACCES), "soltar la memoria directa la desmapea");
    u64 r = 0, f;
    call("sceKernelReserveVirtualRange", &r, U(0x100000), 0, U(0));
    f = r + 0x10000;
    check(!call("sceKernelMapFlexibleMemory", &f, U(0x8000), 3, 0x10) && f == r + 0x10000, "memoria flexible en dirección fija dentro de una reserva");
    *reinterpret_cast<u32*>(f) = 1;
}

static void files() {
    u8 st[120], buf[16] = {};
    check(call("sceKernelOpen", "/app0/eboot.bin", 1, 0) == E(G_EROFS), "/app0 no se puede escribir");
    check(call("sceKernelOpen", "/app0/../x", 0, 0) == E(G_ENOENT) && call("sceKernelOpen", "/app0/no_existe", 0, 0) == E(G_ENOENT), "rutas que salen de /app0 o no existen: ENOENT");
    int fd = call("sceKernelOpen", "/app0/eboot.bin", 0, 0);
    check(fd >= 3 && call<i64>("sceKernelRead", fd, buf, U(4)) == 4 && !memcmp(buf, "\x4f\x15\x3d\x1d", 4), "leer el eboot");
    check(call<i64>("sceKernelPread", fd, buf, U(4), i64(0)) == 4 && call<i64>("sceKernelLseek", fd, i64(0), 1) == 4, "pread no mueve la posición");
    check(!call("sceKernelFstat", fd, st) && *reinterpret_cast<i64*>(st + 72) == call<i64>("sceKernelLseek", fd, i64(0), 2), "fstat da el tamaño");
    call("sceKernelClose", fd);
    int dir = call("sceKernelOpen", "/app0", 0x20000, 0), entries = 0, n;
    u8 ents[512];
    while ((n = call("sceKernelGetdirentries", dir, ents, 512, U(0))) > 0)
        for (int at = 0; at < n; at += *reinterpret_cast<u16*>(ents + at + 4)) entries++;
    check(n == 0 && entries >= 4, "listar una carpeta");
    call("sceKernelClose", dir);
}

static void time() {
    i64 a[2], b[2];
    call("sceKernelClockGettime", 4, a);
    u64 tsc = call<u64>("sceKernelReadTsc");
    call("sceKernelUsleep", 50000u);
    call("sceKernelClockGettime", 4, b);
    double ms = double(b[0] - a[0]) * 1e3 + double(b[1] - a[1]) / 1e6, tsc_ms = double(call<u64>("sceKernelReadTsc") - tsc) / 1593844.360;
    check(ms >= 49.9 && ms < 60 && tsc_ms >= 49.9 && tsc_ms < 60, "dormir 50 ms, medido con los dos relojes");
    u16 t[8];
    u64 tick = 0, back = 0;
    call("sceRtcSetTime_t", t, i64(1427155200));  // 2015-03-24 00:00:00 UTC
    call("sceRtcGetTick", t, &tick);
    call("sceRtcSetTick", t, &tick);
    call("sceRtcGetTick", t, &back);
    check(t[0] == 2015 && t[1] == 3 && t[2] == 24 && tick == back && call("sceRtcGetDayOfWeek", 2015, 3, 24) == 2, "fechas: ida y vuelta, y día de la semana");
}

static void pad() {
    XINPUT_GAMEPAD g{};
    g.sThumbLX = 3000, g.sThumbLY = -3000;
    PadState rest = pad_from_xinput(g);
    check(!rest.buttons && rest.sticks[0] == 128 && rest.sticks[1] == 128, "mando: la palanca en reposo no se mueve");
    g.sThumbLX = 0, g.sThumbLY = 32767, g.sThumbRX = -32768, g.bRightTrigger = 255, g.wButtons = XINPUT_GAMEPAD_A;
    PadState up = pad_from_xinput(g);
    check(up.sticks[0] == 128 && up.sticks[1] <= 1 && up.sticks[2] <= 1 && up.sticks[3] == 128 && up.r2 == 255 && up.buttons == (0x4000 | 0x200), "mando: adelante, cámara a la izquierda, R2 y equis");
    g = {}, g.wButtons = XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_RIGHT_SHOULDER;
    PadState touch = pad_from_xinput(g);
    check(touch.buttons == 0x100000 && touch.touch == 2, "mando: Back + RB es el panel táctil derecho, sin atacar");

    // #157: el dedo llega con el botón del panel y con un número distinto de 0, el único que el juego cuenta
    std::string saved = g_opt.input;
    auto read = [](u8* d) { call("scePadReadState", 1, d); };
    u8 d[120];
    u8 ids[2] = {};
    for (int k = 0; k < 2; k++) {
        char at[32];
        snprintf(at, sizeof at, "%.3f:touch", process_time_us() / 1e6 - 0.002);  // ya empezada: %.3f redondea
        g_opt.input = at;
        read(d);
        bool held = !(*reinterpret_cast<u32*>(d) & 0x100000) && !d[0x34];
        Sleep(120);
        read(d);
        u16 x;
        memcpy(&x, d + 0x3C, 2);
        ids[k] = d[0x40];
        check(held && (*reinterpret_cast<u32*>(d) & 0x100000) && d[0x34] == 1 && x == 480 && d[0x40] >= 1,
              "mando: Back pulsa la mitad izquierda del panel con un dedo de número 1 a 127");
        Sleep(200);
        read(d);
        check(!(*reinterpret_cast<u32*>(d) & 0x100000) && !d[0x34], "mando: al soltar Back no queda dedo en el panel");
    }
    check(ids[0] != ids[1], "mando: cada pulsación del panel lleva un dedo nuevo");
    g_opt.input = saved;
}

static void icons() {
    D3D11_TEXTURE2D_DESC d{32, 32, 1, 1, DXGI_FORMAT_BC7_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    u8 zero[1024]{};
    check(icon_identify(d, 13, 1024, zero, nullptr) == 0, "iconos: datos a cero no coinciden con ningún KG_*");
    int saved = g_opt.buttons;
    g_opt.buttons = 1;
    bool on = icons_use_xbox();
    g_opt.buttons = 2;
    bool off = !icons_use_xbox();
    g_opt.buttons = saved;
    check(on && off, "iconos: buttons = xbox fuerza Xbox y buttons = ps4 fuerza PS4");
}

static void debug_and_save() {
    u32 b = 0x2;
    bool open1 = menu_pad(b);
    check(!open1 && b == 0 && !debug_open(), "menú: L3 solo queda retenido sin filtrarse al juego");
    b = 0x2 | 0x4;
    bool open2 = menu_pad(b);
    check(open2 && b == 0 && !debug_open(), "menú: L3 + R3 abre Opciones, no el de depuración (#165)");
    b = 0;
    menu_pad(b);
    b = 0x2000;
    bool open3 = menu_pad(b);
    b = 0;
    bool still = menu_pad(b);
    check(open3 && !still && b == 0, "menú: B cierra Opciones sin rodar en el juego");
    bool play = g_opt.play;
    g_opt.play = true;
    menu_key(WM_KEYDOWN, VK_F2);
    bool shut = !debug_open();
    debug_set_open(true);
    shut = shut && !debug_open();
    g_opt.play = false;
    menu_key(WM_KEYDOWN, VK_F2);
    bool f2 = debug_open();
    menu_key(WM_KEYDOWN, VK_F2);
    g_opt.play = play;
    check(shut && f2 && !debug_open(), "debug: con --play no se abre (#165); fuera, F2 lo abre y lo cierra");
    b = 0;
    menu_pad(b);
    b = 0x4;
    menu_pad(b);
    b = 0;
    bool open4 = menu_pad(b);
    check(!open4 && b == 0x4, "debug: un toque corto de R3 (fijado) llega al juego al soltar");
    Sleep(90);
    b = 0;
    menu_pad(b);

    struct Mount { i32 user; const char* title; const char* dir; const void* fp; u64 blocks; u32 mode; u8 rsv[32]; } m{1, "BB", "slot_test", nullptr, 64, 4, {}};
    struct MountResult { char point[16]; u64 req; u32 u, st; u8 rsv[28]; } mr{};
    std::wstring real_file = g_opt.user + L"\\savedata\\slot_test\\dato.bin";
    DeleteFileW(real_file.c_str());
    RemoveDirectoryW((g_opt.user + L"\\savedata\\slot_test").c_str());
    check(call("sceSaveDataMount", &m, &mr) == 0, "partidas: crear ranura real de prueba");
    std::string gpath = std::string(mr.point) + "/dato.bin";
    int fd = call("sceKernelOpen", gpath.c_str(), 0x601, 0);
    check(fd >= 3 && call<i64>("sceKernelWrite", fd, "REAL", U(4)) == 4, "partidas: escribir dato inicial");
    call("sceKernelClose", fd);
    call("sceSaveDataUmount", mr.point);

    savedata_set_frozen(true);
    m.mode = 2;
    check(savedata_frozen() && call("sceSaveDataMount", &m, &mr) == 0, "partidas: montar con guardado congelado");
    gpath = std::string(mr.point) + "/dato.bin";
    fd = call("sceKernelOpen", gpath.c_str(), 0x601, 0);
    check(fd >= 3 && call<i64>("sceKernelWrite", fd, "FAKE", U(4)) == 4, "partidas: escribir sobre copia congelada");
    call("sceKernelClose", fd);
    call("sceSaveDataUmount", mr.point);
    savedata_set_frozen(false);

    char verify[5] = {};
    check(call("sceSaveDataMount", &m, &mr) == 0, "partidas: volver a montar la real");
    gpath = std::string(mr.point) + "/dato.bin";
    fd = call("sceKernelOpen", gpath.c_str(), 0, 0);
    check(fd >= 3 && call<i64>("sceKernelRead", fd, verify, U(4)) == 4 && !memcmp(verify, "REAL", 4),
          "partidas: congelar guardado deja intacta la partida real en disco");
    call("sceKernelClose", fd);
    call("sceSaveDataUmount", mr.point);
    DeleteFileW(real_file.c_str());
    RemoveDirectoryW((g_opt.user + L"\\savedata\\slot_test").c_str());
}

static void overlay_stats() {
    check(overlay_frame_stats({}).p99_ms == 0 && overlay_frame_stats({}).low1_fps == 0, "panel: ventana vacía da 0 en P99 y 1% Low");
    std::vector<float> frames(99, 16.0f);
    frames.push_back(50.0f);  // 100 fotogramas: 99 a 16 ms y 1 tirón a 50 ms
    FrameWindowStats fw = overlay_frame_stats(frames);
    check(fw.p99_ms == 16.0 && fw.low1_fps > 19.9 && fw.low1_fps < 20.1, "panel: P99 = 16 ms y 1% Low = 20 FPS con 1 tirón de 50 ms en 100 fotogramas");
    DebugOverlayInfo dbg;
    debug_overlay_info(dbg);
    check(!dbg.player_ok && !dbg.flying && dbg.active_cheats == 0, "panel: estado inicial de escena limpio sin jugador cargado");
}


static void rewrites() {  // fase 9 (#92): la comparación de la prueba diferencial
    float a[4] = {1.0f, 0.0f, NAN, 3.0f}, b[4] = {1.0f, -0.0f, NAN, std::nextafter(3.0f, 4.0f)};
    check(!rw_same_floats(a, b, 4) && rw_same_floats(a, b, 4, 1), "reescrituras: +0 y -0 iguales, NaN con NaN, y 1 ULP solo con tolerancia");
    float c = -1.0f, d = std::nextafter(-1.0f, 0.0f), e = 1.0f;
    check(rw_same_floats(&c, &d, 1, 1) && !rw_same_floats(&c, &e, 1, 1000), "reescrituras: los negativos también por ULP, y el signo cuenta");
    Rewrite r{"prueba", 0, nullptr, nullptr};
    rw_result(r, true), rw_result(r, false, "detalle"), rw_result(r, true);
    int v = rw_time(r, true, [] { return 7; });
    check(r.calls == 3 && r.differ == 1 && v == 7, "reescrituras: cuenta llamadas y diferencias, y rw_time devuelve el valor");
}

static void online_hle() {  // fase 11 (#66): sin --online todo sigue desconectado; con --online trace responde HTTP y NP en 40 bits
    std::string saved_online = g_opt.online, saved_name = g_opt.online_name;
    g_opt.online.clear();
    int net_state = -1, np_state = -1;
    check(call("sceNetCtlGetState", &net_state) == 0 && net_state == 0, "online (apagado): sceNetCtlGetState sigue en 0");
    check(call("sceNetCtlGetInfo", 14, U(0)) == int(0x80412108), "online (apagado): sceNetCtlGetInfo devuelve sin conexión");
    check(call("sceNpGetState", 1, &np_state) == 0 && np_state == 1, "online (apagado): sceNpGetState sigue en sesión cerrada");
    check(call("sceNpCheckNpAvailability", 1, U(0)) == int(0x80550006), "online (apagado): sceNpCheckNpAvailability devuelve 0x80550006");

    g_opt.online = "trace";
    g_opt.online_name = "CazadorTest";
    char ip[16] = {};
    u8 online_id[20] = {};
    u64 account_id = 0;
    check(call("sceNetCtlGetState", &net_state) == 0 && net_state == 3, "online (trace): sceNetCtlGetState = 3 (IP obtenida)");
    check(call("sceNetCtlGetInfo", 14, ip) == 0 && !strcmp(ip, "127.0.0.1"), "online (trace): sceNetCtlGetInfo devuelve IP");
    check(call("sceNpGetState", 1, &np_state) == 0 && np_state == 2, "online (trace): sceNpGetState = 2 (sesión iniciada)");
    check(call("sceNpGetOnlineId", 1, online_id) == 0 && !strcmp(reinterpret_cast<char*>(online_id), "CazadorTest"), "online (trace): sceNpGetOnlineId");
    check(call("sceNpGetAccountId", 1, &account_id) == 0 && account_id != 0, "online (trace): sceNpGetAccountId persistente");

    int http = call("sceHttpInit", 1, 1, U(0x10000));
    int tmpl = call("sceHttpCreateTemplate", http, "BB/1.09", 1, 0);
    int conn = call("sceHttpCreateConnectionWithURL", tmpl, "http://status.example.invalid/info.xml", 1);
    int req = call("sceHttpCreateRequest", conn, 0, "/info.xml", U(0));
    u64 ep = 0;
    call("sceHttpCreateEpoll", http, &ep);
    call("sceHttpSetEpoll", req, ep, reinterpret_cast<void*>(0x1234));
    int sent = call("sceHttpSendRequest", req, U(0), U(0));
    int code = 0, len_res = -1;
    u64 clen = 0, hlen = 0;
    char* hdrs = nullptr;
    call("sceHttpGetStatusCode", req, &code);
    call("sceHttpGetResponseContentLength", req, &len_res, &clen);
    call("sceHttpGetAllResponseHeaders", req, &hdrs, &hlen);
    const char* ctype = nullptr;
    u64 ctype_len = 0;
    int parsed = call("sceHttpParseResponseHeader", hdrs, hlen, "content-type", &ctype, &ctype_len);
    char body[512] = {};
    int got = call("sceHttpReadData", req, body, 511);
    struct NbEv { u32 ev, det; int id; u32 pad; void* arg; } nbev{};
    int waited = call("sceHttpWaitRequest", ep, &nbev, 1, 0);
    check(sent == 0 && code == 200 && len_res == 0 && clen > 40 && got == int(clen) && strstr(body, "<gameurl0>") != nullptr,
          "online (trace): libSceHttp entrega XML con <gameurl0>");
    check(hdrs && U(hdrs) < (1ull << 40) && parsed == 0 && ctype_len > 0,
          "online (trace): sceHttpGetAllResponseHeaders en memoria de 40 bits (< 1 TB)");
    check(waited == 1 && nbev.id == req && U(nbev.arg) == 0x1234,
          "online (trace): sceHttpWaitRequest notifica petición lista en epoll");

    call("sceHttpDeleteRequest", req);
    call("sceHttpDeleteConnection", conn);
    call("sceHttpDeleteTemplate", tmpl);
    call("sceHttpDestroyEpoll", http, ep);
    call("sceHttpTerm", http);
    DeleteFileW((g_opt.user + L"\\online_id.txt").c_str());
    g_opt.online = saved_online;
    g_opt.online_name = saved_name;
}

int run_selftest() {
    pad();
    icons();
    overlay_stats();
    rewrites();
    threads();
    events();
    memory();
    files();
    debug_and_save();
    online_hle();
    time();
    logf("%d comprobaciones, %d mal", g_total, g_bad);
    return g_bad ? 1 : 0;
}
