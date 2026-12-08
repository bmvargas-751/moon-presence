// bbnative --selftest: prueba las funciones de libkernel tal como las llama el juego (por nombre y con su ABI).
#include "common.h"

#include <windows.h>
#include <xinput.h>
PadState pad_from_xinput(const XINPUT_GAMEPAD& g);  // pad.cpp
bool pad_from_sony(const u8* r, size_t n, bool dualsense, PadState& p);  // pad.cpp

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
    check(touch.buttons == 0x100000 && touch.touches == 1 && touch.touch[0].x == 1440, "mando: Back + RB es el panel táctil derecho, sin atacar");

    u8 r[64] = {1, 128, 128, 128, 128, 0x08};  // DualShock 4 por USB, en reposo
    r[35] = r[39] = 0x80;
    PadState ds4;
    check(pad_from_sony(r, 64, false, ds4) && !ds4.buttons && !ds4.touches && ds4.sticks[1] == 128, "DualShock 4: en reposo");
    r[5] = 0x21, r[6] = 0x01, r[7] = 0x02, r[8] = 90;     // arriba y derecha, equis, L1, panel pulsado, algo de L2
    r[35] = 5, r[36] = 0xE8, r[37] = 0x43, r[38] = 0x1F;  // un dedo en (1000, 500)
    pad_from_sony(r, 64, false, ds4);
    check(ds4.buttons == (0x10 | 0x20 | 0x4000 | 0x400 | 0x100000) && ds4.l2 == 90 && ds4.touches == 1 && ds4.touch[0].x == 1000 &&
          ds4.touch[0].y == 500 && ds4.touch[0].id == 5, "DualShock 4: cruceta, botones, gatillo y un dedo");
    u8 s[64] = {1, 0, 255, 128, 128, 200, 0, 0, 0x84, 0x20};  // DualSense por USB: abajo, triángulo, options, L2 a 200
    s[33] = 2, s[34] = 0x7F, s[35] = 0x77, s[36] = 0x43, s[37] = 0x80;  // un dedo en (1919, 1079), de un panel de 1920x1080
    PadState ds;
    check(pad_from_sony(s, 64, true, ds) && ds.buttons == (0x40 | 0x1000 | 0x8) && ds.l2 == 200 && ds.sticks[0] == 0 && ds.sticks[1] == 255 &&
          ds.touches == 1 && ds.touch[0].x == 1919 && ds.touch[0].y == 942, "DualSense: botones, palanca, gatillo y el dedo en el panel del DS4");
    check(!pad_from_sony(s, 10, true, ds) && (s[0] = 0x31, !pad_from_sony(s, 64, true, ds)), "DualSense: otros informes, fuera");
}

int run_selftest() {
    pad();
    threads();
    events();
    memory();
    files();
    time();
    logf("%d comprobaciones, %d mal", g_total, g_bad);
    return g_bad ? 1 : 0;
}
