// Bibliotecas del sistema de la PS4: respuestas coherentes con una consola sin red, un usuario
// y un mando. Lo que depende de fases posteriores (audio, partidas, GPU) responde lo mínimo.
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
// #65: los DLC de BB son licencias sin datos (tipo de contenido 0x1b): The Old Hunters ya viene en el juego con la 1.09. El juego
// (0x801fb6730, BB 1.09 941f887a…5ae7) pide la lista y marca el número de los dos últimos dígitos de cada etiqueta: 03, The Old
// Hunters; 00 y 01, los sombreros de los mensajeros. No mira el estado. Entradas de 24 bytes: la etiqueta y, en +0x14, el estado;
// 4 es «instalado», el que pide DS3 PS4 para montar los suyos (0x8017b8120, 74e0d5f3…7318).
// Las etiquetas salen del param.sfo de cada .pkg de --dlc, que va sin cifrar (entrada 0x1000).
static std::vector<std::string> dlc_labels() {
    std::vector<std::string> labels;
    if (g_opt.dlc.empty()) return labels;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_opt.dlc + L"\\*.pkg").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return logf("DLC: no hay .pkg en %ls", g_opt.dlc.c_str()), labels;
    do {
        FILE* f = _wfopen((g_opt.dlc + L"\\" + fd.cFileName).c_str(), L"rb");
        if (!f) continue;
        auto be = [](const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; };
        u8 head[0x20];
        std::vector<u8> sfo;
        if (fread(head, 1, sizeof head, f) == sizeof head && be(head) == 0x7F434E54) {  // «\x7FCNT»
            const u32 count = be(head + 0x10), table = be(head + 0x18);
            std::vector<u8> t(size_t(std::min(count, 64u)) * 32);
            if (!_fseeki64(f, table, SEEK_SET) && fread(t.data(), 1, t.size(), f) == t.size())
                for (size_t i = 0; i < t.size(); i += 32)
                    if (u32 size = be(&t[i + 0x14]); be(&t[i]) == 0x1000 && size >= 20 && size <= 0x10000) {
                        sfo.resize(size);
                        if (_fseeki64(f, be(&t[i + 0x10]), SEEK_SET) || fread(sfo.data(), 1, size, f) != size) sfo.clear();
                    }
        }
        fclose(f);
        std::string category, title_id, content_id, title;
        if (sfo.size() >= 20 && !memcmp(sfo.data(), "\0PSF", 4)) {
            u32 keys, values, n;
            memcpy(&keys, &sfo[8], 4), memcpy(&values, &sfo[12], 4), memcpy(&n, &sfo[16], 4);
            for (u32 i = 0; i < n && 20 + i * 16 + 16 <= sfo.size(); i++) {
                const u8* e = &sfo[20 + i * 16];
                u16 key;
                u32 len, at;
                memcpy(&key, e, 2), memcpy(&len, e + 4, 4), memcpy(&at, e + 12, 4);
                if (keys + key >= sfo.size() || values + at + len > sfo.size()) break;
                const std::string k(reinterpret_cast<const char*>(&sfo[keys + key]));
                std::string v(reinterpret_cast<const char*>(&sfo[values + at]), len);
                v = v.substr(0, v.find('\0'));
                if (k == "CATEGORY") category = v;
                else if (k == "TITLE_ID") title_id = v;
                else if (k == "CONTENT_ID") content_id = v;
                else if (k == "TITLE") title = v;
            }
        }
        // CONTENT_ID: UP9000-CUSA00900_00-SPEXPANSIONDLC03; la etiqueta, los 16 últimos
        if (category == "ac" && title_id == "CUSA00900" && content_id.size() == 36) {
            labels.push_back(content_id.substr(20));
            logf("DLC: %s (%s)", labels.back().c_str(), title.c_str());
        } else logf("DLC: %ls no es un DLC de CUSA00900; no se usa", fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return labels;
}
HLE(int, sceAppContentGetAddcontInfoList, (u32, u8* list, u32 room, u32* hits)) {
    static const std::vector<std::string> labels = dlc_labels();
    const u32 n = list ? std::min(room, u32(labels.size())) : u32(labels.size());
    for (u32 i = 0; list && i < n; i++) {
        u8* e = list + i * 24;
        memset(e, 0, 24);
        memcpy(e, labels[i].data(), std::min<size_t>(labels[i].size(), 16));
        e[0x14] = 4;  // instalado
    }
    if (list) logf("DLC: el juego lee la lista, %u de %u", n, room);
    if (hits) *hits = n;
    return 0;
}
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
        {"l3", 0x2}, {"r3", 0x4}, {"options", 0x8}, {"up", 0x10}, {"right", 0x20}, {"down", 0x40}, {"left", 0x80}, {"l2", 0x100}, {"r2", 0x200},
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
std::atomic<bool> g_live_dump, g_live_shot, g_live_burst;
static std::atomic<u64> g_live_pad{0x80808080};  // palancas y, encima, botones
static DWORD WINAPI live_thread(void*) {
    std::wstring path = g_opt.out + L"\\pad.txt";
    DeleteFileW(path.c_str());
    for (int last = 0;; Sleep(30)) {
        FILE* f = _wfopen(path.c_str(), L"rb");  // en binario: el texto puede llevar \r
        if (!f) continue;
        int id = 0, ms = 0;
        u32 s[4] = {}, buttons = 0;
        char text[256] = "";
        int n = fscanf(f, "%d %u %u %u %u %x %d %255[^\n]", &id, s, s + 1, s + 2, s + 3, &buttons, &ms, text);
        fclose(f);
        if (n < 7 || id == last) continue;
        last = id;
        if (g_opt.play) buttons &= 0xA8000000, s[0] = s[1] = s[2] = s[3] = 128, n = 7;  // al jugar, solo capturas, ráfagas y volcados (#58)
        if (wchar_t w[256]; n == 8 && MultiByteToWideChar(CP_UTF8, 0, text, -1, w, 256)) window_type(w);  // texto: como teclas
        const bool look = g_opt.no_draw && buttons >> 30 & 1;  // con --no-draw: dibuja solo durante esta orden
        if (look) g_opt.no_draw = false;
        const bool mid = buttons >> 29 & 1;  // la captura, a mitad de la orden: con el mando aún movido
        if (buttons >> 28 & 1) g_opt.all_visible = !g_opt.all_visible, logf("live: consultas de visibilidad %s", g_opt.all_visible ? "siempre «visible»" : "a D3D11");
        if (buttons >> 25 & 1) {  // idle: alterna entre quitar los destinos sin salida y ponerlos (#62)
            g_opt.idle_targets = !g_opt.idle_targets;
            logf("live: destinos sin salida %s", g_opt.idle_targets ? "quitados" : "puestos");
        }
        g_live_burst = buttons >> 27 & 1;  // cada fotograma de la orden, reducido, a out/burst
        const u64 sticks = (s[0] & 255) | (s[1] & 255) << 8 | (s[2] & 255) << 16 | (s[3] & 255) << 24;
        g_live_pad = u64(buttons & 0x01FFFFFF) << 32 | sticks;
        ms = std::clamp(ms, 0, 20000);
        if (buttons >> 26 & 1) {  // tap: los botones, solo los primeros 150 ms; las palancas, toda la orden (rodar)
            const int held = std::min(ms, 150);
            Sleep(held), ms -= held, g_live_pad = sticks;
        }
        if (mid) Sleep(ms / 2), g_live_shot = true, g_live_dump = buttons >> 31, ms -= ms / 2;  // con mid, también el volcado
        Sleep(ms);
        g_live_pad = 0x80808080, g_live_burst = false;
        if (buttons >> 31 && !mid) g_live_dump = true;  // volcar el siguiente fotograma
        if (!mid) g_live_shot = true;
        while (look && g_live_shot) Sleep(5);
        if (look) g_opt.no_draw = true;
    }
}
void live_start() { CloseHandle(CreateThread(nullptr, 0, live_thread, nullptr, 0, nullptr)); }
static std::atomic<u32> g_seen_buttons;  // los botones que vio el juego en la última lectura (para grabar recorridos, #112)
u32 pad_seen_buttons() { return g_seen_buttons.load(std::memory_order_relaxed); }
HLE(int, scePadReadState, (int, u8* d)) {
    memset(d, 0, 120);
    u64 live = g_live_pad;
    PadState pad = pad_now();
    if (u32(live) == 0x80808080) memcpy(d + 4, pad.sticks, 4);
    else memcpy(d + 4, &live, 4);
    d[8] = pad.l2, d[9] = pad.r2;
    if (pad.touch && !menu_touch_swallowed()) {  // un dedo, en el centro de esa mitad del panel (1920x943)
        u16 at[2] = {u16(pad.touch == 2 ? 1440 : 480), 470};
        d[0x34] = 1, memcpy(d + 0x3C, at, 4);
    }
    float one = 1.0f;
    memcpy(d + 0x18, &one, 4);
    d[0x4C] = d[0x68] = 1;
    u64 now = process_time_us();
    u32 buttons = scripted_buttons(now) | u32(live >> 32) | pad.buttons;
    PadState fly = pad;
    memcpy(fly.sticks, d + 4, 4);
    fly.buttons = buttons;
    if ((buttons & 0x100) && !fly.l2) fly.l2 = 255;
    if ((buttons & 0x200) && !fly.r2) fly.r2 = 255;
    debug_pad_fly(fly);
    if (menu_pad(buttons) || ime_pad(buttons)) memset(d + 4, 128, 4), d[8] = d[9] = 0, d[0x34] = 0;  // el menú o el cuadro de texto se quedan el mando
    else if (debug_flying()) d[4] = d[5] = 128, d[8] = d[9] = 0, buttons &= ~(0x100u | 0x200u | 0x2000u);
    memcpy(d, &buttons, 4);
    g_seen_buttons.store(buttons, std::memory_order_relaxed);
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
// Teclado en pantalla: ime.cpp

// Vídeos: movie.cpp
