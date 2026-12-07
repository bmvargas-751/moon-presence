// Bibliotecas del sistema de la PS4: respuestas coherentes con una consola sin red, un usuario
// y un mando. Lo que depende de fases posteriores (audio, partidas, vídeo, GPU) responde lo mínimo.
#include <algorithm>
#include "common.h"

// Funciones que solo tienen que decir «bien».
static GUEST int ok0() { return 0; }
#define OK(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&ok0))
// Servicios en línea: el usuario no ha iniciado sesión en PSN.
static GUEST int signed_out() { return int(0x80550006); }
#define OFFLINE(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&signed_out))

// ---- Módulos y mapa del disco
HLE(int, sceSysmoduleLoadModule, (u32 id)) { logf("módulo del sistema %#x: dado por cargado", id); return 0; }
OK(sceSysmoduleUnloadModule);
OK(sceSysmoduleIsLoaded);
HLE(int, sceDiscMapIsRequestOnHDD, (const char*, i64, u64, int*)) { return int(0x81100004); }  // no hay mapa
HLE_ALIAS(ioKMruft1ek, sceDiscMapIsRequestOnHDD);

// ---- Usuario y sistema
constexpr int kUser = 1;
OK(sceUserServiceInitialize);
OK(sceUserServiceTerminate);
HLE(int, sceUserServiceGetInitialUser, (int* id)) { *id = kUser; return 0; }
HLE(int, sceUserServiceGetLoginUserIdList, (int* ids)) { ids[0] = kUser; ids[1] = ids[2] = ids[3] = -1; return 0; }
HLE(int, sceUserServiceGetUserName, (int, char* name, u64 n)) { snprintf(name, n, "Cazador"); return 0; }
HLE(int, sceUserServiceGetEvent, (int* ev)) {
    static std::atomic<int> sent{0};
    if (sent.exchange(1)) return int(0x80960007);  // sin eventos
    ev[0] = 0;  // inicio de sesión
    ev[1] = kUser;
    return 0;
}
HLE(int, sceSystemServiceParamGetInt, (int id, int* v)) {
    switch (id) {
        case 1: *v = 1; break;     // idioma: inglés (EE. UU.)
        case 2: *v = 1; break;     // fecha: DD/MM/AAAA
        case 3: *v = 1; break;     // 24 horas
        case 1000: *v = 1; break;  // aceptar con X
        default: *v = 0;
    }
    logf("ajuste del sistema %d = %d", id, *v);
    return 0;
}
HLE(int, sceSystemServiceGetStatus, (u8* st)) { memset(st, 0, 8); st[6] = 1; return 0; }
HLE(int, sceSystemServiceReceiveEvent, (void*)) { return int(0x80A10004); }  // sin eventos
OK(sceSystemServiceHideSplashScreen);

// ---- Contenido e instalación
HLE(int, sceAppContentInitialize, (const void*, u8* boot)) { if (boot) memset(boot, 0, 40); return 0; }
HLE(int, sceAppContentAppParamGetInt, (u32 id, int* v)) { *v = id == 0 ? 3 : id == 1 ? 2 : 0; return 0; }  // param.sfo
HLE(int, sceAppContentGetAddcontInfoList, (u32, void*, u32, u32* hits)) { if (hits) *hits = 0; return 0; }
OK(scePlayGoInitialize);
OK(scePlayGoSetInstallSpeed);
HLE(int, scePlayGoOpen, (int* h, const void*)) { *h = 1; return 0; }
HLE(int, scePlayGoGetChunkId, (int, u16* ids, u32 n, u32* out)) { if (ids && n) ids[0] = 0; *out = 1; return 0; }
HLE(int, scePlayGoGetLocus, (int, const u16*, u32 n, u8* loci)) { memset(loci, 3, n); return 0; }  // todo instalado

// ---- Fecha y hora: ticks de 1 µs desde el año 1
struct RtcTime { u16 year, month, day, hour, minute, second; u32 usec; };
constexpr u64 kRtcTo1601 = 50491123200000000ull, kRtcTo1970 = 62135596800000000ull;
static RtcTime rtc_split(u64 tick) {
    u64 t = (tick - kRtcTo1601) * 10;
    FILETIME ft = {DWORD(t), DWORD(t >> 32)};
    SYSTEMTIME s;
    FileTimeToSystemTime(&ft, &s);
    return {s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute, s.wSecond, u32(tick % 1000000)};
}
static u64 rtc_join(const RtcTime& r) {
    SYSTEMTIME s = {r.year, r.month, 0, r.day, r.hour, r.minute, r.second, 0};
    FILETIME ft;
    if (!SystemTimeToFileTime(&s, &ft)) return 0;
    return (u64(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10 + kRtcTo1601 + r.usec;
}
static i64 local_bias_us() {
    TIME_ZONE_INFORMATION z;
    DWORD mode = GetTimeZoneInformation(&z);
    return -i64(z.Bias + (mode == TIME_ZONE_ID_DAYLIGHT ? z.DaylightBias : z.StandardBias)) * 60000000;
}
static u64 rtc_now() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return (u64(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10 + kRtcTo1601;
}
HLE(int, sceRtcGetCurrentClockLocalTime, (RtcTime* t)) { *t = rtc_split(rtc_now() + local_bias_us()); return 0; }
HLE(int, sceRtcGetCurrentNetworkTick, (u64* t)) { *t = rtc_now(); return 0; }
HLE(int, sceRtcGetTick, (const RtcTime* t, u64* tick)) { *tick = rtc_join(*t); return 0; }
HLE(int, sceRtcSetTick, (RtcTime* t, const u64* tick)) { *t = rtc_split(*tick); return 0; }
HLE(int, sceRtcSetTime_t, (RtcTime* t, i64 sec)) { *t = rtc_split(u64(sec) * 1000000 + kRtcTo1970); return 0; }
HLE(u32, sceRtcGetTickResolution, ()) { return 1000000; }
HLE(int, sceRtcConvertUtcToLocalTime, (const u64* in, u64* out)) { *out = *in + local_bias_us(); return 0; }
HLE(int, sceRtcConvertLocalTimeToUtc, (const u64* in, u64* out)) { *out = *in - local_bias_us(); return 0; }
HLE(int, sceRtcGetDayOfWeek, (int y, int m, int d)) {
    RtcTime t = {u16(y), u16(m), u16(d), 0, 0, 0, 0};
    return int((rtc_join(t) / 86400000000ull + 1) % 7);
}

// ---- Mando: siempre conectado; lo mueven XInput (pad.cpp), --input y --live
OK(scePadInit);
OK(scePadClose);
OK(scePadResetOrientation);
OK(scePadSetAngularVelocityDeadbandState);
OK(scePadSetTiltCorrectionState);
HLE(int, scePadSetVibration, (int, const u8* v)) { return pad_rumble(v[0], v[1]), 0; }
HLE(int, scePadOpen, (int, int, int, const void*)) { return 1; }
HLE(int, scePadGetControllerInformation, (int, u8* info)) {
    memset(info, 0, 28);
    float density = 44.86f;
    u16 size[2] = {1920, 943};
    memcpy(info, &density, 4);
    memcpy(info + 4, size, 4);
    info[8] = info[9] = 2;
    info[11] = info[12] = 1;
    return 0;
}
// Pulsaciones de prueba de --input: cada una dura 0,2 s.
static u32 scripted_buttons(u64 now) {
    static const struct { const char* name; u32 bit; } names[] = {
        {"options", 0x8}, {"up", 0x10}, {"right", 0x20}, {"down", 0x40}, {"left", 0x80}, {"l2", 0x100}, {"r2", 0x200},
        {"l1", 0x400}, {"r1", 0x800}, {"triangle", 0x1000}, {"circle", 0x2000}, {"cross", 0x4000}, {"square", 0x8000}, {"touch", 0x100000}};
    u32 out = 0;
    for (const char* p = g_opt.input.c_str(); *p;) {
        char name[16] = "";
        double at = 0;
        if (sscanf(p, "%lf:%15[a-z0-9]", &at, name) == 2 && now >= u64(at * 1e6) && now < u64(at * 1e6) + 200000)
            for (auto& n : names) if (!strcmp(n.name, name)) out |= n.bit;
        p += strcspn(p, ",");
        if (*p) p++;
    }
    return out;
}
// --live: órdenes mientras se juega, para probar sin mando. out\\pad.txt lleva «número lx ly rx ry botones(hex) ms»;
// cada número nuevo se aplica esos milisegundos y al acabar se guarda la pantalla en out\\live.bmp.
std::atomic<bool> g_live_dump, g_live_shot;
static std::atomic<u64> g_live_pad{0x80808080};  // palancas y, encima, botones
static DWORD WINAPI live_thread(void*) {
    std::wstring path = g_opt.out + L"\\pad.txt";
    DeleteFileW(path.c_str());
    for (int last = 0;; Sleep(30)) {
        FILE* f = _wfopen(path.c_str(), L"r");
        if (!f) continue;
        int id = 0, ms = 0;
        u32 s[4] = {}, buttons = 0;
        int n = fscanf(f, "%d %u %u %u %u %x %d", &id, s, s + 1, s + 2, s + 3, &buttons, &ms);
        fclose(f);
        if (n != 7 || id == last) continue;
        last = id;
        const bool look = g_opt.no_draw && buttons >> 30 & 1;  // con --no-draw: dibuja solo durante esta orden
        if (look) g_opt.no_draw = false;
        g_live_pad = u64(buttons & 0x3FFFFFFF) << 32 | (s[0] & 255) | (s[1] & 255) << 8 | (s[2] & 255) << 16 | (s[3] & 255) << 24;
        Sleep(std::clamp(ms, 0, 20000));
        g_live_pad = 0x80808080;
        if (buttons >> 31) g_live_dump = true;  // volcar el siguiente fotograma
        g_live_shot = true;
        while (look && g_live_shot) Sleep(5);
        if (look) g_opt.no_draw = true;
    }
}
void live_start() { CloseHandle(CreateThread(nullptr, 0, live_thread, nullptr, 0, nullptr)); }
HLE(int, scePadReadState, (int, u8* d)) {
    memset(d, 0, 120);
    u64 live = g_live_pad;
    PadState pad = pad_now();
    if (u32(live) == 0x80808080) memcpy(d + 4, pad.sticks, 4);
    else memcpy(d + 4, &live, 4);
    d[8] = pad.l2, d[9] = pad.r2;
    if (pad.touch) {  // un dedo, en el centro de esa mitad del panel (1920x943)
        u16 at[2] = {u16(pad.touch == 2 ? 1440 : 480), 470};
        d[0x34] = 1, memcpy(d + 0x3C, at, 4);
    }
    float one = 1.0f;
    memcpy(d + 0x18, &one, 4);
    d[0x4C] = d[0x68] = 1;
    u64 now = process_time_us();
    u32 buttons = scripted_buttons(now) | u32(live >> 32) | pad.buttons;
    memcpy(d, &buttons, 4);
    memcpy(d + 0x50, &now, 8);
    return 0;
}
OK(sceMouseInit);
OK(sceMouseClose);
OK(sceMouseRead);
HLE(int, sceMouseOpen, (int, int, int, const void*)) { return int(0x80DF0007); }  // sin ratón

// ---- Audio: la salida y el decodificador están en audio.cpp
HLE(int, sceAudioInOpen, (int, u32, u32, u32, u32, u32)) { return int(0x80260109); }  // sin micrófono
OK(sceAudioInClose);
OK(sceVoiceInit);
OK(sceVoiceEnd);
OK(sceVoiceStart);
OK(sceVoiceStop);

// ---- Diálogos: se cierran solos
OK(sceCommonDialogInitialize);
#define DIALOG(prefix)                                                                          \
    static std::atomic<int> st_##prefix{0};                                                     \
    HLE(int, prefix##Initialize, ()) { st_##prefix = 1; return 0; }                             \
    HLE(int, prefix##Open, (const void*)) { logf("diálogo: " #prefix); st_##prefix = 3; return 0; } \
    HLE(int, prefix##UpdateStatus, ()) { return st_##prefix; }                                  \
    HLE(int, prefix##Terminate, ()) { st_##prefix = 0; return 0; }
DIALOG(sceMsgDialog)
DIALOG(sceSaveDataDialog)
DIALOG(sceNpCommerceDialog)
DIALOG(sceNpProfileDialog)

// ---- Trofeos
HLE(int, sceNpTrophyCreateContext, (int* ctx, int, u32, u64)) { *ctx = 1; return 0; }
HLE(int, sceNpTrophyCreateHandle, (int* h)) { *h = 1; return 0; }
OK(sceNpTrophyRegisterContext);
HLE(int, sceNpTrophyUnlockTrophy, (int, int, int id, int* platinum)) { logf("trofeo %d", id); if (platinum) *platinum = -1; return 0; }

// ---- Red y PSN: sin conexión
static int g_net_errno;
HLE(int*, sceNetErrnoLoc, ()) { return &g_net_errno; }
OK(sceNetInit);
OK(sceNetTerm);
OK(sceNetPoolDestroy);
HLE(int, sceNetPoolCreate, (const char*, int, int)) { return 1; }
HLE(u32, sceNetHtonl, (u32 v)) { return __builtin_bswap32(v); }
HLE(u16, sceNetHtons, (u16 v)) { return __builtin_bswap16(v); }
HLE_ALIAS(sceNetNtohl, sceNetHtonl);
HLE_ALIAS(sceNetNtohs, sceNetHtons);
HLE(int, sceNetCtlGetState, (int* st)) { *st = 0; return 0; }
HLE(int, sceNetCtlGetInfo, (int, void*)) { return int(0x80412108); }  // sin conexión
HLE(int, sceNetCtlGetNatInfo, (void*)) { return int(0x80412108); }
HLE(int, sceNetCtlRegisterCallback, (void*, void*, int* id)) { if (id) *id = 1; return 0; }
OK(sceNetCtlUnregisterCallback);
OK(sceNetCtlCheckCallback);
HLE(int, sceSslInit, (u64)) { return 1; }
OK(sceSslTerm);
HLE(int, sceHttpInit, (int, int, u64)) { return 1; }
OK(sceHttpTerm);
HLE(int, sceHttpCreateTemplate, (int, const char*, int, int)) { return 1; }
OK(sceHttpDeleteTemplate);
OK(sceHttpsEnableOption);
OK(sceHttpsDisableOption);
OK(sceHttpSetNonblock);
OK(sceHttpSetConnectTimeOut);
OK(sceNpSetNpTitleId);
OK(sceNpSetContentRestriction);
OK(sceNpCheckCallback);
OK(sceNpRegisterStateCallback);
OK(sceNpUnregisterStateCallback);
OK(sceNpRegisterPlusEventCallback);
OK(sceNpUnregisterPlusEventCallback);
OK(sceNpRegisterGamePresenceCallback);
HLE(int, sceNpGetState, (int, int* st)) { *st = 1; return 0; }  // sesión cerrada
OFFLINE(sceNpGetNpId);
OFFLINE(sceNpGetOnlineId);
OFFLINE(sceNpCheckNpAvailability);
OFFLINE(sceNpCheckPlus);
OFFLINE(sceNpGetParentalControlInfo);
OFFLINE(sceNpGetGamePresenceStatus);
OFFLINE(sceNpCreateAsyncRequest);
OFFLINE(sceNpScoreCreateNpTitleCtx);
OFFLINE(sceNpLookupCreateTitleCtx);
OFFLINE(sceNpAuthCreateAsyncRequest);
OFFLINE(sceNpWebApiCreateContext);
OFFLINE(sceNpMatching2CreateContext);
OFFLINE(sceNpSignalingCreateContext);
OK(sceNpMatching2Initialize);
OK(sceNpMatching2Terminate);
OK(sceNpSignalingInitialize);
OK(sceNpSignalingTerminate);
HLE(int, sceNpWebApiInitialize, (int, u64)) { return 1; }
OK(sceNpWebApiTerminate);
HLE(int, sceHttpCreateEpoll, (int, u64* h)) { *h = 1; return 0; }
OK(sceHttpDestroyEpoll);
OK(sceHttpAddRequestHeader);

// Esperas de red: nunca llega nada. Se respeta el plazo para no dar vueltas en vacío.
HLE(int, sceHttpWaitRequest, (u64, void*, int, i32 us)) { if (us) sleep_us(us < 0 ? 100000 : std::min(us, 100000)); return 0; }
OK(sceHttpAbortWaitRequest);
HLE(int, sceNetEpollCreate, (const char*, int)) { return 1; }
HLE(int, sceNetEpollWait, (int, void*, int, i32 us)) { if (us) sleep_us(us < 0 ? 100000 : std::min(us, 100000)); return 0; }
OK(sceNetEpollControl);
OK(sceNetEpollDestroy);
OK(sceNetEpollAbort);
// Teclado en pantalla: escribe un nombre fijo y se cierra.
struct ImeParam { i32 user, type; u64 languages; i32 enter, method; void* filter; u32 option, max; char16_t* text; };
static std::atomic<int> g_ime{0};
HLE(int, sceImeDialogInit, (const ImeParam* p, const void*)) {
    const char16_t name[] = u"Cazador";
    logf("teclado en pantalla: hasta %u letras", p->max);
    if (p->text && p->max) {
        u32 n = std::min<u32>(p->max, 7);
        memcpy(p->text, name, n * 2);
        p->text[n] = 0;
    }
    g_ime = 2;
    return 0;
}
HLE(int, sceImeDialogGetStatus, ()) { return g_ime; }
HLE(int, sceImeDialogGetResult, (i32* r)) { r[0] = 0; return 0; }
HLE(int, sceImeDialogTerm, ()) { g_ime = 0; return 0; }
OK(sceImeDialogAbort);

// Vídeos: sin reproductor todavía; el juego los salta.
HLE(void*, sceAvPlayerInit, (const void*)) { logf("vídeo: sin reproductor, se salta"); return nullptr; }
HLE(int, sceAvPlayerPostInit, (void*, const void*)) { return int(0x806A0001); }
OK(sceAvPlayerClose);
OK(sceAvPlayerStop);
OK(sceAvPlayerIsActive);
