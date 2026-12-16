// Opciones del port (#44, #75, #76, #77): settings.ini y un menú pensado para el jugador encima del juego. En PS4, BB no trae
// ni salir al escritorio ni ajustes de pantalla o imagen. DS3 PC (1.15.2.0, ef5e07c5…498c) los añadió en su menú y en
// GraphicsConfig.xml (CSGraphicsConfig, 0x140ef46a0 y 0x140ef5ab0). Aquí van en el host por secciones (LB / RB):
// Back + Start o F1 abren Opciones; L3 + R3 o F2 abren el menú de Depuración (debug.cpp).
#include "cg2.h"
#include "hook.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {
enum : u32 {
    kL3 = 0x2, kR3 = 0x4, kOptions = 0x8, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80,
    kL1 = 0x400, kR1 = 0x800, kCircle = 0x2000, kCross = 0x4000, kTouch = 0x100000
};
constexpr u32 kOptChord = kTouch | kOptions;  // Back + Start: menú de Opciones
constexpr u32 kDbgChord = kL3 | kR3;          // L3 + R3 (LS + RS en Xbox): menú de Depuración (#76)
constexpr u32 kHoldMask = kOptChord | kDbgChord;
constexpr u32 kMark = kTouch | kL1;           // Back + LB: «aquí hay un fallo» (#58)

// ---- Lo que se guarda: settings.ini, «clave = valor» por línea (se mantiene compatible)
enum { kWindow, kMonitor, kFps, kAniso, kBlur, kAberration, kSound, kRes, kScale, kButtons, kOverlay, kUpdates, kDetail, kLogos, kSaved };
struct Setting { const char* key; const char* note; };
const Setting kSettings[kSaved] = {
    {"window", "0: pantalla completa sin bordes; 1: en ventana"},
    {"monitor", "1: la principal; 2…: las demás, de izquierda a derecha"},
    {"fps", "30 o 60"},
    {"anisotropy", "nitidez de superficies lejanas: 0, original (4x); 8 o 16"},
    {"motion_blur", "desenfoque al girar la cámara: 1 o 0"},
    {"aberration", "efecto de lente en los bordes: 1 o 0"},
    {"background_sound", "sonido en segundo plano: 1 o 0"},
    {"resolution", "alto de la imagen del juego, en 16:9: 1080, 1440 o 2160; en el menú, solo desde el principal, y reinicia el juego"},
    {"scaling", "ajuste al estirar la ventana: 0, estándar de Windows; 1, nítido del port"},
    {"buttons", "iconos de botones: auto (según el mando), xbox o ps4"},
    {"overlay", "panel de depuración: 0, oculto; 1, solo FPS; 2, completo (izquierda); 3, completo (derecha)"},
    {"updates", "avisar en el menú principal si hay una versión nueva: 1 o 0"},
    {"detail", "detalle a distancia: 1, original; 4 u 8, los modelos y las texturas cambian ese número de veces más lejos"},
    {"skip_logos", "sin los logos del arranque: 1 o 0"},
};
const char* const kButtonNames[3] = {"auto", "xbox", "ps4"};
int g_val[kSaved];

void from_opt() {
    g_val[kWindow] = g_opt.window, g_val[kMonitor] = g_opt.monitor, g_val[kFps] = g_opt.flip_mode == 2 ? 60 : 30;
    g_val[kAniso] = g_opt.anisotropy, g_val[kBlur] = g_opt.motion_blur, g_val[kAberration] = g_opt.aberration, g_val[kSound] = g_opt.background_sound;
    g_val[kRes] = g_opt.next_height ? g_opt.next_height : g_opt.height;
    g_val[kScale] = g_opt.scaling, g_val[kButtons] = g_opt.buttons, g_val[kOverlay] = g_opt.overlay, g_val[kUpdates] = g_opt.updates;
    g_val[kDetail] = g_opt.detail, g_val[kLogos] = g_opt.skip_logos;
}
void to_opt() {
    g_opt.window = g_val[kWindow], g_opt.monitor = g_val[kMonitor];
    g_opt.flip_mode = g_val[kFps] == 60 ? 2 : g_opt.flip_mode == 2 ? -1 : g_opt.flip_mode;
    g_opt.anisotropy = g_val[kAniso], g_opt.motion_blur = g_val[kBlur], g_opt.aberration = g_val[kAberration], g_opt.background_sound = g_val[kSound];
    g_opt.scaling = g_val[kScale], g_opt.buttons = g_val[kButtons], g_opt.overlay = g_val[kOverlay], g_opt.updates = g_val[kUpdates], g_opt.next_height = g_val[kRes];
    g_opt.detail = g_val[kDetail], g_opt.skip_logos = g_val[kLogos];
}
bool valid(int i, int v) {
    switch (i) {
    case kWindow: case kBlur: case kAberration: case kSound: case kScale: case kUpdates: case kLogos: return v == 0 || v == 1;
    case kMonitor: return v >= 1 && v <= 16;
    case kFps: return v == 30 || v == 60;
    case kAniso: return v == 0 || v == 2 || v == 4 || v == 8 || v == 16;
    case kRes: return v == 1080 || v == 1440 || v == 2160;
    case kButtons: return v >= 0 && v <= 2;
    case kOverlay: return v >= 0 && v <= 3;
    case kDetail: return v == 1 || v == 2 || v == 4 || v == 8;
    }
    return false;
}
// Lo que pide reiniciar (#77): la resolución solo se cambia en el menú principal del juego, y al confirmarla se reinicia solo.
// En partida: mientras se dibuje el mundo (posproceso de YEBIS, 0x8021d5f80 en BB 1.09, 941f887a…5ae7) y 5 s más.
bool g_restarting;
bool in_game() { u64 w = world_last_ms(); return w && GetTickCount64() - w < 5000; }
void save() {
    if (g_opt.settings.empty()) return;
    const int pending = std::exchange(g_val[kRes], g_restarting ? g_val[kRes] : g_opt.height);
    std::string text = "# Ajustes de Moon Presence. Se cambian en el lanzador o en el juego: Back + Start en el mando, o F1.\n";
    for (int i = 0; i < kSaved; i++) {
        char line[160];
        if (i == kButtons) snprintf(line, sizeof line, "%s = %s    # %s\n", kSettings[i].key, kButtonNames[g_val[i]], kSettings[i].note);
        else snprintf(line, sizeof line, "%s = %d    # %s\n", kSettings[i].key, g_val[i], kSettings[i].note);
        text += line;
    }
    std::wstring tmp = g_opt.settings + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD done = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, text.data(), DWORD(text.size()), &done, nullptr) && done == text.size();
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), g_opt.settings.c_str(), MOVEFILE_REPLACE_EXISTING)) complain("menú: no se pueden guardar los ajustes");
    g_val[kRes] = pending;
}

// ---- El menú de Opciones por secciones (#76)
constexpr int kTabCount = 3;
const wchar_t* const kTabNames[kTabCount] = {L"Pantalla", L"Imagen", L"Mando y juego"};

struct Row {
    int tab;
    const wchar_t* label;
    int setting;
    std::vector<int> values;
    std::vector<std::wstring> names;
};
std::mutex g_lock;
std::vector<Row> g_all_rows;
bool g_open, g_confirm;
int g_tab, g_row;  // g_row: índice dentro de la pestaña activa
u32 g_prev, g_held, g_swallow, g_tap;
u64 g_since, g_tap_until;

ID3D11Texture2D* g_rt_tex;
ID2D1RenderTarget* g_rt;
ID2D1SolidColorBrush* g_brush;

void release_rt_unlocked() {
    if (g_brush) g_brush->Release(), g_brush = nullptr;
    if (g_rt) g_rt->Release(), g_rt = nullptr;
    g_rt_tex = nullptr;
}

enum { kPreset = kSaved, kExit, kApply, kUpdate };
struct Preset { int setting, value; };
const std::vector<Preset> kOriginal = {{kFps, 30}, {kAniso, 0}, {kBlur, 1}, {kAberration, 1}, {kRes, 1080}, {kScale, 0}, {kDetail, 1}};
const std::vector<Preset> kHigh = {{kAniso, 16}, {kScale, 1}, {kDetail, 8}};
bool matches(const std::vector<Preset>& p) { return std::all_of(p.begin(), p.end(), [](const Preset& x) { return g_val[x.setting] == x.value; }); }

void build() {
    std::vector<int> screens;
    std::vector<std::wstring> screen_names;
    int total = std::max(window_monitors(), g_val[kMonitor]);
    for (int i = 1; i <= total; i++) {
        screens.push_back(i);
        screen_names.push_back(L"Monitor " + std::to_wstring(i));
    }
    g_all_rows = {
        // Pestaña 0: Pantalla (resolución justo al lado del modo de pantalla)
        {0, L"Modo de pantalla", kWindow, {0, 1}, {L"Sin bordes", L"Ventana"}},
        {0, L"Resolución", kRes, {1080, 1440, 2160}, {L"1920×1080", L"2560×1440", L"3840×2160"}},
        {0, L"Monitor", kMonitor, screens, screen_names},
        {0, L"FPS", kFps, {30, 60}, {L"30 FPS", L"60 FPS"}},
        {0, L"Escalado", kScale, {0, 1}, {L"Estándar", L"Nítido"}},
        {0, L"Aplicar y reiniciar", kApply, {}, {}},  // solo con una resolución nueva sin aplicar
        // Pestaña 1: Imagen (nombres claros sin jerga de motor)
        {1, L"Calidad", kPreset, {0, 1}, {L"Original (PS4)", L"Alta"}},
        {1, L"Detalle a distancia", kDetail, {1, 4, 8}, {L"Original", L"Alto", L"Máximo"}},
        {1, L"Filtro anisotrópico", kAniso, {0, 8, 16}, {L"4x", L"8x", L"16x"}},
        {1, L"Desenfoque de movimiento", kBlur, {1, 0}, {L"Activado", L"Desactivado"}},
        {1, L"Aberración cromática", kAberration, {1, 0}, {L"Activada", L"Desactivada"}},
        // Pestaña 2: Mando y juego
        {2, L"Actualizar el juego", kUpdate, {}, {}},  // solo si hay una versión nueva (#93)
        {2, L"Iconos del mando", kButtons, {0, 1, 2}, {L"Automático", L"Xbox", L"PlayStation"}},
        {2, L"Sonido en segundo plano", kSound, {1, 0}, {L"Activado", L"Desactivado"}},
        {2, L"Saltar los logos del inicio", kLogos, {1, 0}, {L"Activado", L"Desactivado"}},
        {2, L"Panel de depuración", kOverlay, {0, 1, 2, 3}, {L"Oculto", L"Solo FPS", L"Completo (izquierda)", L"Completo (derecha)"}},
        {2, L"Buscar actualizaciones al iniciar", kUpdates, {1, 0}, {L"Activado", L"Desactivado"}},
        {2, L"Salir al escritorio", kExit, {}, {}},
    };
}

std::vector<int> tab_indices(int tab) {
    std::vector<int> idx;
    const bool pending = g_val[kRes] != g_opt.height && !in_game(), fresh = !update_version().empty();
    for (size_t i = 0; i < g_all_rows.size(); i++)
        if (g_all_rows[i].tab == tab && (g_all_rows[i].setting != kApply || pending) && (g_all_rows[i].setting != kUpdate || fresh)) idx.push_back(int(i));
    return idx;
}

int current(const Row& r) {
    int v = r.setting == kPreset ? (matches(kOriginal) ? 0 : matches(kHigh) ? 1 : -1) : r.setting < kSaved ? g_val[r.setting] : 0;
    for (size_t i = 0; i < r.values.size(); i++)
        if (r.values[i] == v) return int(i);
    return -1;
}

std::wstring size_text(u32 w, u32 h) { return std::to_wstring(w) + L"×" + std::to_wstring(h); }
std::wstring size_option(int h) { return std::to_wstring(h * 16 / 9) + L"x" + std::to_wstring(h); }
enum Tone { kPlain, kOn, kOff, kPending, kIdle };
struct Look { std::wstring value, tag, help; Tone tone = kPlain; };

Look look(const Row& r, int at) {
    Look o;
    o.value = r.setting == kExit ? L"" : at < 0 ? std::wstring(L"Personalizada") : r.names[size_t(at)];
    if (o.value.rfind(L"Activad", 0) == 0) o.tone = kOn;
    else if (o.value.rfind(L"Desactivad", 0) == 0 || o.value == L"Oculto") o.tone = kOff;
    u32 ow, oh;
    int scaler;
    window_output(ow, oh, scaler);
    const std::wstring now = L" Se aplica al momento.", game = size_text(u32(g_opt.width), u32(g_opt.height));
    switch (r.setting) {
    case kWindow:
        o.help = L"Sin bordes ocupa todo el monitor, sin marcos, y deja cambiar a otras ventanas al momento. En modo Ventana puedes moverla o cambiar su tamaño libremente." + now;
        break;
    case kRes:
        if (in_game())
            o.tag = L"solo en el menú principal", o.tone = kIdle,
            o.help = L"Cambiar la resolución reinicia el juego, así que solo puede modificarse desde el menú principal. Ahora dibuja a " + game + L".";
        else if (g_val[kRes] != g_opt.height)
            o.tag = L"reinicia el juego", o.tone = kPending,
            o.help = L"Puedes seguir cambiando otras opciones y reiniciar al final con «Aplicar y reiniciar», o pulsar " +
                     std::wstring(icons_use_xbox() ? L"A" : L"✕") + L" aquí. Si cierras el menú sin aplicar, se queda en " + game + L".";
        else
            o.help = L"Definición interna a la que se dibuja el juego. Al cambiarla y confirmarla desde el menú principal, el juego se reinicia solo.";
        break;
    case kApply:
        o.tone = kPending, o.value = icons_use_xbox() ? L"Pulsa A" : L"Pulsa ✕";
        o.help = L"Reinicia el juego a " + size_text(u32(g_val[kRes] * 16 / 9), u32(g_val[kRes])) + L". Lo demás ya está guardado.";
        break;
    case kUpdate:
        o.value = widen(update_version());
        if (in_game())
            o.tag = L"solo en el menú principal", o.tone = kIdle,
            o.help = L"Actualizar cierra el juego, así que solo se puede desde el menú principal.";
        else
            o.value += icons_use_xbox() ? L" · Pulsa A" : L" · Pulsa ✕", o.tone = kPending,
            o.help = L"El juego se cierra, se descarga la versión " + widen(update_version()) + L" y se vuelve a abrir solo. Tus partidas y tus ajustes no se tocan.";
        break;
    case kUpdates:
        o.help = L"Al abrir el juego, pregunta en GitHub si hay una versión nueva y te la ofrece antes de empezar. Nunca se descarga nada sin que lo pidas.";
        break;
    case kMonitor:
        o.help = L"Elige en qué pantalla se muestra el juego si tienes más de un monitor conectado." + now;
        break;
    case kFps:
        o.help = L"30 FPS mantiene el ritmo cinematográfico original de PS4. 60 FPS duplica la suavidad de cámara y combate sin acelerar el juego." + now;
        break;
    case kScale:
        if (!scaler)
            o.tag = L"ahora no hace nada", o.tone = kIdle,
            o.help = L"Solo actúa cuando la ventana y la resolución del juego tienen distinto tamaño; ahora coinciden (" + game + L").";
        else
            o.help = L"La imagen de " + game + L" se adapta a tu ventana de " + size_text(ow, oh) +
                     (scaler == 1 ? L" con el estirado estándar de Windows." : L" con el filtro nítido del port.") + now;
        break;
    case kPreset:
        o.help = L"Original deja la imagen tal como se veía en PS4. Alta sube al máximo el detalle a distancia, la nitidez del suelo lejano y el ajuste de pantalla.";
        break;
    case kDetail:
        o.help = L"En PS4, los objetos y sus texturas cambian de golpe a pocos metros. Alto lo lleva 4 veces más lejos, y Máximo, 8: se ven muchos menos saltos." + now;
        break;
    case kLogos:
        o.help = L"Al abrir el juego, va directo al título sin esperar a los logos de Sony y FromSoftware. Se nota la próxima vez que lo abras.";
        break;
    case kAniso:
        o.help = L"Evita que el pavimento, los tejados y las paredes vistas en ángulo se vean borrosos a media distancia. No reduce los FPS." + now;
        break;
    case kBlur:
        o.help = L"Difumina ligeramente el entorno al girar rápido o esquivar. Desactívalo si prefieres ver la imagen nítida mientras mueves la cámara." + now;
        break;
    case kAberration:
        o.help = L"Suave halo rojizo y azulado en los bordes de la pantalla propio del estilo visual de Yharnam. Apágalo para bordes más limpios." + now;
        break;
    case kButtons:
        if (g_val[kButtons] == 0) o.value += icons_use_xbox() ? L" · Xbox" : L" · PlayStation";
        o.help = L"Elige qué símbolos aparecen en los menús y avisos del juego. En Automático detecta tu mando al instante." + now;
        break;
    case kSound:
        o.help = L"Permite seguir oyendo la música y el ambiente del juego cuando cambias a otra ventana en Windows." + now;
        break;
    case kOverlay:
        o.help = L"Muestra los FPS o la ventana completa de depuración en tiempo real (1% Low, CPU, memoria, D3D11 y mapa), a la izquierda o a la derecha (sin tapar la vida)." + now;
        break;
    case kExit:
        o.help = L"Espera a que finalice cualquier guardado automático en marcha y cierra Bloodborne de forma segura.";
        break;
    }
    return o;
}

void drop_pending() {
    if (g_val[kRes] != g_opt.height) g_val[kRes] = g_opt.height, to_opt(), logf("menú: resolución sin confirmar; se queda en %d", g_opt.height);
}
void open() {
    from_opt();
    build();
    g_open = true, g_confirm = false;
    static bool seen;  // la primera vez con una versión nueva, directo a su fila
    if (!seen && !update_version().empty() && !in_game()) seen = true, g_tab = 2, g_row = 0;
    auto idx = tab_indices(g_tab);
    if (g_row >= int(idx.size())) g_row = 0;
    logf("menú: opciones abierto (%s)", in_game() ? "en partida" : "en el menú principal");
}
void close() {
    drop_pending(), g_open = g_confirm = false;
    logf("menú: opciones cerrado");
}
void change(int step) {
    auto idx = tab_indices(g_tab);
    if (idx.empty()) return;
    Row& r = g_all_rows[size_t(idx[size_t(g_row)])];
    if (r.setting == kExit) {
        if (step) return;
        if (!g_confirm) { g_confirm = true; return; }
        logf("menú: salir del juego");
        CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { return savedata_exit("salir desde el menú"), 0; }, nullptr, 0, nullptr));
        return;
    }
    if (r.setting == kUpdate) {
        if (step || in_game()) return;
        logf("menú: actualizar a %s", update_version().c_str());
        return update_run();
    }
    if (r.setting == kApply && step) return;
    if (r.setting == kRes || r.setting == kApply) {
        if (in_game()) return;
        if (!step && g_val[kRes] != g_opt.height) {
            g_restarting = true, save();
            logf("menú: resolución = %d; se reinicia el juego", g_val[kRes]);
            static std::wstring line;  // el mismo ejecutable y la misma línea de órdenes, sin el --resolution de un reinicio anterior (#94)
            line = GetCommandLineW();
            if (size_t at = line.rfind(L" --resolution "); at != line.npos && line.find(L' ', at + 14) == line.npos) line.resize(at);
            line += L" --resolution " + size_option(g_val[kRes]);
            CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { return savedata_exit("resolución desde el menú", line), 0; }, nullptr, 0, nullptr));
            return;
        }
    }
    int n = int(r.values.size()), at = current(r);
    at = at < 0 ? (step < 0 ? 0 : n - 1) : (at + (step ? step : 1) + n) % n;
    if (r.setting == kPreset) {
        for (const Preset& x : at ? kHigh : kOriginal)
            if (x.setting != kRes || !in_game()) g_val[x.setting] = x.value;
    } else g_val[r.setting] = r.values[size_t(at)];
    to_opt(), save();
    if (r.setting == kWindow || r.setting == kMonitor) window_place();
    if (r.setting == kUpdates && g_opt.updates) update_start();
    logf("menú: %s = %s", narrow(r.label).c_str(), narrow(r.names[size_t(at)]).c_str());
}
void switch_tab(int delta) {
    g_tab = (g_tab + delta + kTabCount) % kTabCount;
    g_row = 0, g_confirm = false;
}
void navigate(u32 down) {
    if (down & kL1) return switch_tab(-1);
    if (down & kR1) return switch_tab(1);
    auto idx = tab_indices(g_tab);
    int n = int(idx.size());
    if (!n) return;
    // La resolución elegida se queda pendiente al moverse: se aplica con «Aplicar y reiniciar» o se descarta al cerrar
    if (down & kUp) g_row = (g_row + n - 1) % n, g_confirm = false;
    else if (down & kDown) g_row = (g_row + 1) % n, g_confirm = false;
    else if (down & kLeft) change(-1);
    else if (down & kRight) change(1);
    else if (down & kCross) change(0);
}

// ---- Posproceso: BB 1.09 (941f887a…5ae7) aplica cada efecto de YEBIS desde 0x8021d5f80.
Fn o_blur, o_aberration;
void count(const char* what, bool on) {
    static std::atomic<u32> calls[2];
    u32 n = ++calls[what[0] == 'a'];
    if (n == 1 || n == 10 || n == 100 || n == 1000 || n == 10000) logf("posproceso: %s, llamada %u (%s)", what, n, on ? "encendido" : "apagado");
}
GUEST u64 h_blur(ARGS) {
    count("desenfoque", g_opt.motion_blur && a1 & 0xFF);
    return o_blur(a0, g_opt.motion_blur ? a1 : 0, a2, a3, a4, a5, a6, a7, a8, a9);
}
GUEST u64 h_aberration(ARGS) {
    count("aberración", g_opt.aberration && a1 & 0xFF);
    return o_aberration(a0, g_opt.aberration ? a1 : 0, a2, a3, a4, a5, a6, a7, a8, a9);
}
struct Off { u32 rva; int arg; Fn orig; };
Off g_off[6];
template <int I> GUEST u64 h_off(ARGS) {
    u64 a[10] = {PASS};
    a[g_off[I].arg] = 0;
    static std::atomic<u32> n;
    if (++n == 100) logf("yebis-off: %x, llamada 100", g_off[I].rva);
    return g_off[I].orig(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
}
void yebis_off() {
    static void* const detours[] = {reinterpret_cast<void*>(h_off<0>), reinterpret_cast<void*>(h_off<1>), reinterpret_cast<void*>(h_off<2>),
                                    reinterpret_cast<void*>(h_off<3>), reinterpret_cast<void*>(h_off<4>), reinterpret_cast<void*>(h_off<5>)};
    std::string list = narrow(g_opt.yebis_off);
    int i = 0;
    for (const char* p = list.c_str(); *p && i < 6;) {
        unsigned rva = 0;
        int arg = 1;
        if (sscanf(p, "%x:%d", &rva, &arg) < 1 || arg < 0 || arg > 9) fatal("--yebis-off: RVA:N, por ejemplo bb37f0:1");
        g_off[i] = {rva, arg, nullptr};
        g_off[i].orig = reinterpret_cast<Fn>(hook_function(rva, detours[i]));
        logf("yebis-off: %x, argumento %d a 0", rva, arg);
        i++;
        p += strcspn(p, ",");
        if (*p) p++;
    }
}
}  // namespace

void settings_load() {
    from_opt();
    if (g_opt.settings.empty()) return;
    FILE* f = _wfopen(g_opt.settings.c_str(), L"rb");
    if (!f) return;
    g_val[kDetail] = 0;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char key[64], val[64];
        if (sscanf(line, " %63[a-z_] = %63[a-zA-Z0-9_-]", key, val) != 2) continue;
        for (int i = 0; i < kSaved; i++) {
            if (strcmp(key, kSettings[i].key)) continue;
            if (i == kButtons) {
                for (int k = 0; k < 3; k++)
                    if (!_stricmp(val, kButtonNames[k])) g_val[i] = k;
            }
            char* end = nullptr;
            long v = strtol(val, &end, 10);
            if (end && !*end && valid(i, int(v))) g_val[i] = int(v);
        }
    }
    fclose(f);
    // Un archivo de antes de esta opción (#143): quien tiene el filtro al máximo quiere también el detalle. Igual en settings.rs.
    if (!g_val[kDetail]) g_val[kDetail] = g_val[kAniso] == 16 ? 8 : 1;
    to_opt();
    g_opt.height = g_val[kRes], g_opt.width = g_val[kRes] * 16 / 9, g_opt.next_height = 0;
}

void menu_install() {
    from_opt();
    std::lock_guard lock(g_lock);
    build();
    std::string line;
    for (int i = 0; i < kSaved; i++)
        line += std::string(" ") + kSettings[i].key + "=" + (i == kButtons ? kButtonNames[g_val[i]] : std::to_string(g_val[i]));
    logf("ajustes%s:%s", g_opt.settings.empty() ? " (sin archivo)" : "", line.c_str());
    o_blur = reinterpret_cast<Fn>(hook_function(0xBB3870, reinterpret_cast<void*>(h_blur)));
    o_aberration = reinterpret_cast<Fn>(hook_function(0xBB37A0, reinterpret_cast<void*>(h_aberration)));
    if (!g_opt.yebis_off.empty()) yebis_off();
}

void menu_release() {
    std::lock_guard lock(g_lock);
    release_rt_unlocked();
}

// Mando (scePadReadState). Retiene 100 ms los botones de combinación (Back, Start, L3 y R3) para que ni el fijado (R3) ni el
// menú de gestos se filtren al juego al pulsar los dos a la vez. Si se suelta uno solo antes del plazo, llega como toque corto.
bool menu_pad(u32& b) {
    std::lock_guard lock(g_lock);
    u64 now = process_time_us();
    u32 raw = b, down = raw & ~g_prev;
    g_prev = raw;
    g_swallow &= raw;
    if (g_open) {
        if (((raw & kOptChord) == kOptChord && (down & kOptChord)) || (down & kCircle)) close(), g_swallow = raw;
        else if ((raw & kDbgChord) == kDbgChord && (down & kDbgChord)) close(), debug_set_open(true), g_swallow = raw;
        else navigate(down);
        b = 0;
        return true;
    }
    if (debug_open()) {
        if ((raw & kDbgChord) == kDbgChord && (down & kDbgChord)) debug_set_open(false), g_swallow = raw;
        else if ((raw & kOptChord) == kOptChord && (down & kOptChord)) debug_set_open(false), open(), g_swallow = raw;
        else if (!debug_pad_nav(down)) debug_set_open(false), g_swallow = raw;
        b = 0;
        return true;
    }
    if ((raw & kOptChord) == kOptChord && (down & kOptChord)) {
        open(), g_held = g_tap = 0, g_swallow = raw, b = 0;
        return true;
    }
    if ((raw & kDbgChord) == kDbgChord && (down & kDbgChord)) {
        debug_set_open(true), g_held = g_tap = 0, g_swallow = raw, b = 0;
        return true;
    }
    if ((raw & kMark) == kMark && (down & kMark)) {
        g_held = g_tap = 0, g_swallow = raw, b = 0;
        mark_fault();
        return false;
    }
    if (down & kHoldMask) g_held |= down & kHoldMask, g_since = now;
    if (u32 gone = g_held & ~raw) g_tap |= gone, g_tap_until = now + 80000, g_held &= ~gone;
    if (g_held && now - g_since >= 100000) g_held = 0;
    if (g_tap && now >= g_tap_until) g_tap = 0;
    b = (raw & ~g_held & ~g_swallow) | g_tap;
    return false;
}

bool menu_touch_swallowed() {
    std::lock_guard lock(g_lock);
    return (g_swallow & kTouch) != 0;
}

bool menu_key(UINT msg, WPARAM wp) {
    std::lock_guard lock(g_lock);
    if (msg == WM_KEYDOWN && wp == VK_F1) {
        if (g_open) close();
        else { if (debug_open()) debug_set_open(false); open(); }
        return true;
    }
    if (msg == WM_KEYDOWN && wp == VK_F2) {
        if (debug_open()) debug_set_open(false);
        else { if (g_open) close(); debug_set_open(true); }
        return true;
    }
    if (debug_open()) return debug_key(msg, wp);
    if (!g_open || msg != WM_KEYDOWN) return false;
    if (wp == VK_ESCAPE || wp == VK_BACK) close();
    else if (wp == VK_TAB) switch_tab(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
    else if (wp == VK_PRIOR || wp == 'Q') switch_tab(-1);
    else if (wp == VK_NEXT || wp == 'E') switch_tab(1);
    else navigate(wp == VK_UP ? kUp : wp == VK_DOWN ? kDown : wp == VK_LEFT ? kLeft : wp == VK_RIGHT ? kRight : wp == VK_RETURN ? kCross : 0);
    return true;
}

// El aviso de versión nueva: en el menú principal, hasta que se empieza a jugar.
static std::wstring update_notice() {
    static bool played;
    played |= in_game();
    if (played || !g_opt.updates || debug_open()) return L"";
    std::string v = update_version();
    return v.empty() ? L"" : L"Versión " + widen(v) + L" disponible   ·   " + (icons_use_xbox() ? L"Back + Start" : L"Panel + Options") + L" o F1 para actualizar";
}

void menu_draw(ID3D11Texture2D* back) {
    struct Line { std::wstring label; Look look; bool arrows; };
    std::vector<Line> lines;
    int tab = 0, row = 0;
    bool xbox = icons_use_xbox();
    ID2D1RenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    static ID2D1Factory* factory;
    static IDWriteFactory* dw;
    static IDWriteTextFormat *title, *tab_fmt, *text, *small;
    {
        std::lock_guard lock(g_lock);
        const std::wstring notice = g_open ? L"" : update_notice();
        if (!g_open && notice.empty()) {
            release_rt_unlocked();
            return;
        }
        from_opt();  // por si el menú de depuración cambió overlay en caliente
        bool playing = in_game();
        auto idx = tab_indices(g_tab);
        if (g_row >= int(idx.size())) g_row = 0;
        for (int k : idx) {
            const Row& r = g_all_rows[size_t(k)];
            Look o = look(r, current(r));
            if (r.setting == kExit && g_confirm && int(lines.size()) == g_row) o.value = xbox ? L"Pulsa A otra vez" : L"Pulsa ✕ otra vez", o.tone = kPending;
            lines.push_back({r.label, o, r.setting != kExit && r.setting != kApply && r.setting != kUpdate && (r.setting != kRes || !playing)});
        }
        tab = g_tab, row = g_row;

        if (!factory) {
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory)) ||
                FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw))))
                return complain("menú: sin Direct2D");
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 38, L"es-es", &title);
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24, L"es-es", &tab_fmt);
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 28, L"es-es", &text);
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 22, L"es-es", &small);
            for (auto* f : {title, tab_fmt, text}) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            tab_fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (back != g_rt_tex) {
            release_rt_unlocked();
            IDXGISurface* surface = nullptr;
            back->QueryInterface(IID_PPV_ARGS(&surface));
            auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
            HRESULT hr = surface ? factory->CreateDxgiSurfaceRenderTarget(surface, &props, &g_rt) : E_NOINTERFACE;
            if (surface) surface->Release();
            if (FAILED(hr) || FAILED(g_rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &g_brush))) {
                release_rt_unlocked();
                return complain("menú: no se puede dibujar sobre la imagen");
            }
            g_rt_tex = back;
        }
        rt = g_rt, brush = g_brush;

        auto fill = [&](float l, float t, float r, float b, D2D1::ColorF c) { brush->SetColor(c), rt->FillRectangle(D2D1::RectF(l, t, r, b), brush); };
        auto write = [&](const std::wstring& s, IDWriteTextFormat* f, DWRITE_TEXT_ALIGNMENT align, float l, float t, float r, float b, D2D1::ColorF c) {
            f->SetTextAlignment(align), brush->SetColor(c);
            rt->DrawText(s.c_str(), UINT32(s.size()), f, D2D1::RectF(l, t, r, b), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        };
        auto width = [&](const std::wstring& s, IDWriteTextFormat* f) {
            IDWriteTextLayout* layout = nullptr;
            DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(dw->CreateTextLayout(s.c_str(), UINT32(s.size()), f, 2000, 100, &layout))) layout->GetMetrics(&m), layout->Release();
            return m.widthIncludingTrailingWhitespace;
        };

        auto finish = [&] {
            HRESULT hr = rt->EndDraw();
            if (hr == D2DERR_RECREATE_TARGET) release_rt_unlocked();
            else if (FAILED(hr)) release_rt_unlocked(), complain("menú: Direct2D %08lx", hr);
        };

        if (!notice.empty()) {
            const float w = width(notice, tab_fmt) + 48, l = 1920 - w - 40, t = 40, h = 52;
            rt->BeginDraw();
            rt->SetTransform(D2D1::Matrix3x2F::Scale(float(g_opt.width) / 1920, float(g_opt.height) / 1080));
            fill(l, t, l + w, t + h, D2D1::ColorF(0.05f, 0.05f, 0.06f, 0.88f));
            brush->SetColor(D2D1::ColorF(0.60f, 0.53f, 0.39f)), rt->DrawRectangle(D2D1::RectF(l, t, l + w, t + h), brush, 1.5f);
            write(notice, tab_fmt, DWRITE_TEXT_ALIGNMENT_CENTER, l, t, l + w, t + h, D2D1::ColorF(0.95f, 0.94f, 0.90f));
            return finish();
        }

        // Tarjeta de alto fijo (6 filas máximas, con «Aplicar y reiniciar») para que al cambiar de sección con LB/RB no salte la ventana.
        const float w = 1020, line_h = 56, max_rows = 7, help_h = 84;
        const float h = 166 + line_h * max_rows + 24 + help_h + 64;
        const float l = (1920 - w) / 2, t = (1080 - h) / 2;
        const D2D1::ColorF gold(0.60f, 0.53f, 0.39f), dim(0.64f, 0.61f, 0.56f), white(0.95f, 0.94f, 0.90f);
        const D2D1::ColorF on(0.48f, 0.86f, 0.50f), off(0.48f, 0.48f, 0.48f), amber(0.96f, 0.72f, 0.30f);

        rt->BeginDraw();
        rt->SetTransform(D2D1::Matrix3x2F::Scale(float(g_opt.width) / 1920, float(g_opt.height) / 1080));
        fill(0, 0, 1920, 1080, D2D1::ColorF(0, 0, 0, 0.62f));
        fill(l, t, l + w, t + h, D2D1::ColorF(0.05f, 0.05f, 0.06f, 0.96f));
        brush->SetColor(gold), rt->DrawRectangle(D2D1::RectF(l, t, l + w, t + h), brush, 2);

        title->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        write(L"Opciones", title, DWRITE_TEXT_ALIGNMENT_LEADING, l + 48, t + 20, l + 400, t + 76, D2D1::ColorF(0.86f, 0.82f, 0.74f));
        small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        write(xbox ? L"Back + Start  ·  F1" : L"Panel + Options  ·  F1", small, DWRITE_TEXT_ALIGNMENT_TRAILING, l + 400, t + 24, l + w - 48, t + 76, D2D1::ColorF(0.50f, 0.48f, 0.44f));

        // Barra de secciones con LB / RB
        const float ty = t + 86, th = 46, inner = w - 96;
        fill(l + 48, ty, l + w - 48, ty + th, D2D1::ColorF(0.10f, 0.10f, 0.12f, 0.9f));
        write(xbox ? L"‹ LB" : L"‹ L1", small, DWRITE_TEXT_ALIGNMENT_LEADING, l + 60, ty, l + 130, ty + th, gold);
        write(xbox ? L"RB ›" : L"R1 ›", small, DWRITE_TEXT_ALIGNMENT_TRAILING, l + w - 130, ty, l + w - 60, ty + th, gold);
        const float tab_area = inner - 160, tw = tab_area / kTabCount, tx0 = l + 48 + 80;
        for (int k = 0; k < kTabCount; k++) {
            float tl = tx0 + tw * float(k), tr = tl + tw;
            bool active = k == tab;
            if (active) {
                fill(tl + 6, ty + 4, tr - 6, ty + th - 4, D2D1::ColorF(0.36f, 0.30f, 0.19f, 0.65f));
                fill(tl + 12, ty + th - 4, tr - 12, ty + th - 1, gold);
            }
            write(kTabNames[k], tab_fmt, DWRITE_TEXT_ALIGNMENT_CENTER, tl, ty, tr, ty + th, active ? white : dim);
        }
        fill(l + 48, ty + th + 10, l + w - 48, ty + th + 11, D2D1::ColorF(0.55f, 0.50f, 0.40f, 0.45f));

        // Filas de la sección activa
        const float rows_top = t + 158;
        for (size_t i = 0; i < lines.size(); i++) {
            const Look& o = lines[i].look;
            float y = rows_top + line_h * float(i);
            bool sel = int(i) == row;
            if (sel) fill(l + 28, y + 3, l + w - 28, y + line_h - 3, D2D1::ColorF(0.42f, 0.35f, 0.22f, 0.55f));
            write(lines[i].label, text, DWRITE_TEXT_ALIGNMENT_LEADING, l + 48, y, l + w - 48, y + line_h, sel ? white : dim);
            if (!o.tag.empty()) {
                float x = l + 48 + width(lines[i].label, text) + 14;
                small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                write(L"· " + o.tag, small, DWRITE_TEXT_ALIGNMENT_LEADING, x, y, l + w * 0.62f, y + line_h, o.tone == kPending ? amber : off);
            }
            D2D1::ColorF color = o.tone == kOn ? on : o.tone == kOff || o.tone == kIdle ? off : o.tone == kPending ? amber : sel ? white : dim;
            std::wstring value = lines[i].arrows && sel ? L"‹  " + o.value + L"  ›" : o.value;
            write(value, text, DWRITE_TEXT_ALIGNMENT_TRAILING, l + w * 0.50f, y, l + w - 48, y + line_h, color);
        }

        // Explicación clara en lenguaje de jugador
        float hy = rows_top + line_h * max_rows + 18;
        fill(l + 48, hy - 10, l + w - 48, hy - 9, D2D1::ColorF(0.55f, 0.50f, 0.40f, 0.45f));
        if (!lines.empty()) {
            small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR), small->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            write(lines[size_t(row)].look.help, small, DWRITE_TEXT_ALIGNMENT_LEADING, l + 48, hy, l + w - 48, hy + help_h, D2D1::ColorF(0.82f, 0.80f, 0.74f));
            small->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }

        small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        write(xbox ? L"LB / RB: sección     ↑↓: elegir     ←→ / A: cambiar     B: volver al juego"
                   : L"L1 / R1: sección     ↑↓: elegir     ←→ / ✕: cambiar     ○: volver al juego",
              small, DWRITE_TEXT_ALIGNMENT_CENTER, l + 24, t + h - 54, l + w - 24, t + h - 12, D2D1::ColorF(0.56f, 0.55f, 0.52f));

        finish();
    }
}
