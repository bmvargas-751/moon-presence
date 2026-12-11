// Opciones del port (#44): settings.ini y un menú propio encima del juego. En PS4, BB no trae ni salir del juego ni ajustes
// gráficos. DS3 PC (1.15.2.0, ef5e07c5…498c) los añadió en su menú y en GraphicsConfig.xml (CSGraphicsConfig, 0x140ef46a0 y
// 0x140ef5ab0). Aquí van en el host: Back + Start o F1 abren y cierran; mientras está abierto, el juego recibe el mando quieto.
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
enum : u32 { kOptions = 0x8, kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80, kCircle = 0x2000, kCross = 0x4000, kTouch = 0x100000 };
constexpr u32 kChord = kTouch | kOptions;  // Back + Start en el mando de Xbox
constexpr u32 kMark = kTouch | 0x400;      // Back + LB: «aquí hay un fallo» (#58). Mejor Back primero: LB solo ya llega al juego

// ---- Lo que se guarda: settings.ini, «clave = valor» por línea
enum { kWindow, kMonitor, kFps, kAniso, kBlur, kAberration, kSound, kRes, kScale, kButtons, kOverlay, kSaved };
struct Setting { const char* key; const char* note; };
const Setting kSettings[kSaved] = {
    {"window", "0: sin bordes, a toda la pantalla; 1: en una ventana"},
    {"monitor", "1: la principal; 2…: las demás, de izquierda a derecha"},
    {"fps", "30 o 60"},
    {"anisotropy", "filtrado anisótropo: 0, el del juego (4x); 8 o 16"},
    {"motion_blur", "desenfoque de movimiento: 1 o 0"},
    {"aberration", "aberración cromática: 1 o 0"},
    {"background_sound", "con la ventana en segundo plano, suena: 1 o 0"},
    {"resolution", "alto de la imagen del juego, en 16:9: 1080 o 1440 (2160, en pruebas); en el menú, solo desde el principal, y reinicia el juego"},
    {"scaling", "si la ventana no es del tamaño del juego: 0, la escala Windows; 1, el port, más nítida"},
    {"buttons", "iconos de botones: auto (según el mando), xbox o ps4"},
    {"overlay", "capa de depuración: 0, no; 1, fps; 2, fps, tiempos de fotograma, dibujos y memoria"},
};
const char* const kButtonNames[3] = {"auto", "xbox", "ps4"};
int g_val[kSaved];

void from_opt() {
    g_val[kWindow] = g_opt.window, g_val[kMonitor] = g_opt.monitor, g_val[kFps] = g_opt.flip_mode == 2 ? 60 : 30;
    g_val[kAniso] = g_opt.anisotropy, g_val[kBlur] = g_opt.motion_blur, g_val[kAberration] = g_opt.aberration, g_val[kSound] = g_opt.background_sound;
    g_val[kRes] = g_opt.height, g_val[kScale] = g_opt.scaling, g_val[kButtons] = g_opt.buttons, g_val[kOverlay] = g_opt.overlay;
}
void to_opt() {
    g_opt.window = g_val[kWindow], g_opt.monitor = g_val[kMonitor];
    g_opt.flip_mode = g_val[kFps] == 60 ? 2 : g_opt.flip_mode == 2 ? -1 : g_opt.flip_mode;  // de 60 a 30: los modos del juego
    g_opt.anisotropy = g_val[kAniso], g_opt.motion_blur = g_val[kBlur], g_opt.aberration = g_val[kAberration], g_opt.background_sound = g_val[kSound];
    g_opt.scaling = g_val[kScale], g_opt.buttons = g_val[kButtons], g_opt.overlay = g_val[kOverlay], g_opt.next_height = g_val[kRes];
}
bool valid(int i, int v) {
    switch (i) {
    case kWindow: case kBlur: case kAberration: case kSound: case kScale: return v == 0 || v == 1;
    case kMonitor: return v >= 1 && v <= 16;
    case kFps: return v == 30 || v == 60;
    case kAniso: return v == 0 || v == 2 || v == 4 || v == 8 || v == 16;
    case kRes: return v == 1080 || v == 1440 || v == 2160;
    case kButtons: case kOverlay: return v >= 0 && v <= 2;
    }
    return false;
}
// Lo que pide reiniciar (#77), hoy solo la resolución: se cambia solo en el menú principal del juego, y al confirmarlo el juego se
// cierra y se vuelve a abrir. Sin confirmar no se guarda: al salir de la fila vuelve a la que hay.
// En partida: mientras se dibuje el mundo (el posproceso de YEBIS, 0x8021d5f80 en BB 1.09, 941f887a…5ae7, en cada fotograma de
// juego) y 5 s más. Medido (#77): en el menú principal, también al volver de una partida, no se dibuja. Un espía en la carga de
// zona (0x80156fec0) tiraba WARP al entrar en la partida, así que no se usa.
bool g_restarting;
bool in_game() { u64 w = world_last_ms(); return w && GetTickCount64() - w < 5000; }
void save() {
    if (g_opt.settings.empty()) return;
    const int pending = std::exchange(g_val[kRes], g_restarting ? g_val[kRes] : g_opt.height);
    std::string text = "# Ajustes del port. Se cambian en el juego: Back + Start en el mando, o F1.\n";
    for (int i = 0; i < kSaved; i++) {
        char line[160];
        if (i == kButtons) snprintf(line, sizeof line, "%s = %s    # %s\n", kSettings[i].key, kButtonNames[g_val[i]], kSettings[i].note);
        else snprintf(line, sizeof line, "%s = %d    # %s\n", kSettings[i].key, g_val[i], kSettings[i].note);
        text += line;
    }
    std::wstring tmp = g_opt.settings + L".new";  // entero o nada
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD done = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, text.data(), DWORD(text.size()), &done, nullptr) && done == text.size();
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), g_opt.settings.c_str(), MOVEFILE_REPLACE_EXISTING)) complain("menú: no se pueden guardar los ajustes");
    g_val[kRes] = pending;
}

// ---- El menú
struct Row {
    const wchar_t* label;
    int setting;                      // kSaved o más: no se guarda (preajuste, salir)
    std::vector<int> values;          // los que puede tomar
    std::vector<std::wstring> names;  // cómo se leen
};
std::mutex g_lock;
std::vector<Row> g_rows;
bool g_open, g_confirm;
int g_row;
u32 g_prev, g_held, g_swallow, g_tap;  // mando: la lectura anterior; Back o Start retenidos; lo que no llega al juego hasta soltarlo; una pulsación corta
u64 g_since, g_tap_until;

enum { kPreset = kSaved, kExit };
// Preajustes: «Original», todo como en PS4; «Alto», lo que mejora la imagen sin cambiar el juego. La resolución no entra hasta probar 1440p con la gráfica (#45).
struct Preset { int setting, value; };
const std::vector<Preset> kOriginal = {{kFps, 30}, {kAniso, 0}, {kBlur, 1}, {kAberration, 1}, {kRes, 1080}, {kScale, 0}};
const std::vector<Preset> kHigh = {{kAniso, 16}, {kScale, 1}};
bool matches(const std::vector<Preset>& p) { return std::all_of(p.begin(), p.end(), [](const Preset& x) { return g_val[x.setting] == x.value; }); }
void build() {
    std::vector<int> screens;
    std::vector<std::wstring> screen_names;
    for (int i = 1; i <= std::max(window_monitors(), g_val[kMonitor]); i++) screens.push_back(i), screen_names.push_back(std::to_wstring(i));
    g_rows = {
        {L"Pantalla", kWindow, {0, 1}, {L"Sin bordes", L"Ventana"}},
        {L"Monitor", kMonitor, screens, screen_names},
        {L"Fotogramas por segundo", kFps, {30, 60}, {L"30", L"60"}},
        {L"Preajuste", kPreset, {0, 1}, {L"Original", L"Alto"}},
        {L"Filtrado anisótropo", kAniso, {0, 8, 16}, {L"Del juego (4x)", L"8x", L"16x"}},
        {L"Escalado de la imagen", kScale, {0, 1}, {L"De Windows", L"Nítido"}},
        {L"Desenfoque de movimiento", kBlur, {1, 0}, {L"Sí", L"No"}},
        {L"Aberración cromática", kAberration, {1, 0}, {L"Sí", L"No"}},
        {L"Sonido en segundo plano", kSound, {1, 0}, {L"Sí", L"No"}},
        {L"Iconos de botones", kButtons, {0, 1, 2}, {L"Automático", L"Xbox", L"PS4"}},
        {L"Depuración", kOverlay, {0, 1, 2}, {L"No", L"FPS", L"Completo"}},
        {L"Resolución", kRes, {1080, 1440}, {L"1920×1080", L"2560×1440"}},
        {L"Salir del juego", kExit, {}, {}},
    };
}
int current(const Row& r) {  // el índice del valor que tiene, o -1
    int v = r.setting == kPreset ? (matches(kOriginal) ? 0 : matches(kHigh) ? 1 : -1) : r.setting < kSaved ? g_val[r.setting] : 0;
    for (size_t i = 0; i < r.values.size(); i++)
        if (r.values[i] == v) return int(i);
    return -1;
}
// Lo que se ve de cada fila (#75): qué hace y cuándo se aplica, con el estado de ahora. Todo se aplica al momento salvo la
// resolución: el anisótropo entra en la clave de la caché de muestreadores (cg2.cpp) y lo demás se mira en cada uso.
std::wstring size_text(u32 w, u32 h) { return std::to_wstring(w) + L"×" + std::to_wstring(h); }
enum Tone { kPlain, kOn, kOff, kPending, kIdle };  // Sí, No, espera a confirmar (reinicia el juego), ahora no hace nada
struct Look { std::wstring value, tag, help; Tone tone = kPlain; };
Look look(const Row& r, int at) {
    Look o;
    o.value = r.setting == kExit ? L"" : at < 0 ? std::wstring(L"Personalizado") : r.names[size_t(at)];
    if (o.value == L"Sí") o.tone = kOn;
    else if (o.value == L"No") o.tone = kOff;
    u32 ow, oh;
    int scaler;
    window_output(ow, oh, scaler);
    const std::wstring now = L" Se aplica al momento.", game = size_text(u32(g_opt.width), u32(g_opt.height));
    switch (r.setting) {
    case kWindow: o.help = L"Sin bordes: el juego ocupa todo el monitor. Ventana: se puede mover y cambiar de tamaño." + now; break;
    case kMonitor: o.help = L"En qué monitor se ve el juego; el 1 es el principal." + now; break;
    case kFps: o.help = L"30, como en PS4; 60, con la misma velocidad de juego." + now; break;
    case kPreset: o.help = L"Original: todo como en PS4. Alto: filtrado 16x y escalado nítido. Personalizado: cambiado a mano."; break;
    case kAniso: o.help = L"Nitidez de las texturas vistas de lado, como el suelo a lo lejos." + now; break;
    case kScale:
        if (!scaler) o.tag = L"ahora no hace nada", o.tone = kIdle,
                     o.help = L"Solo cuenta si la ventana no es del tamaño del juego, y ahora lo es (" + game + L").";
        else o.help = L"El juego se dibuja a " + game + L" y se ve a " + size_text(ow, oh) + (scaler == 1 ? L": lo estira Windows." : L": lo escala el port.") +
                      L" Nítido, más definido." + now;
        break;
    case kBlur: o.help = L"Desenfoque al mover la cámara deprisa." + now; break;
    case kAberration: o.help = L"Bordes rojos y azules en la imagen, como en PS4." + now; break;
    case kSound: o.help = L"Si el juego suena con la ventana detrás de otra." + now; break;
    case kButtons:
        if (g_val[kButtons] == 0) o.value += icons_use_xbox() ? L" · Xbox" : L" · PS4";
        o.help = L"Automático: según el mando conectado." + now;
        break;
    case kOverlay: o.help = L"FPS: los fotogramas por segundo arriba a la izquierda. Completo: además, tiempos, dibujos y memoria." + now; break;
    case kRes:
        if (in_game()) o.tag = L"solo en el menú principal", o.tone = kIdle,
                       o.help = L"Cambiarla reinicia el juego, así que solo se cambia en el menú principal. Ahora dibuja a " + game + L".";
        else if (g_val[kRes] != g_opt.height)
            o.tag = L"reinicia el juego", o.tone = kPending,
            o.help = std::wstring(L"Pulsa ") + (icons_use_xbox() ? L"A" : L"✕") + L" y el juego se reinicia a " + size_text(u32(g_val[kRes] * 16 / 9), u32(g_val[kRes])) +
                     L". Si sales de la fila, se queda en " + game + L".";
        else o.help = L"A qué tamaño dibuja el juego. Cambiarla reinicia el juego, así que solo se cambia en el menú principal.";
        break;
    case kExit: o.help = L"Cierra el juego en cuanto no esté escribiendo la partida."; break;
    }
    return o;
}
void open() { build(), g_open = true, g_row = 0, g_confirm = false, logf("menú: abierto (%s)", in_game() ? "en partida" : "en el menú principal"); }
void drop_pending() {  // lo que pide reiniciar, sin confirmar, vuelve a lo que hay
    if (g_val[kRes] != g_opt.height) g_val[kRes] = g_opt.height, to_opt(), logf("menú: resolución sin confirmar; se queda en %d", g_opt.height);
}
void close() { drop_pending(), g_open = g_confirm = false, logf("menú: cerrado"); }
void change(int step) {
    Row& r = g_rows[size_t(g_row)];
    if (r.setting == kExit) {
        if (step) return;
        if (!g_confirm) { g_confirm = true; return; }
        logf("menú: salir del juego");
        CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { return savedata_exit("salir desde el menú"), 0; }, nullptr, 0, nullptr));
        return;
    }
    if (r.setting == kRes) {
        if (in_game()) return;
        if (!step && g_val[kRes] != g_opt.height) {
            g_restarting = true, save();
            logf("menú: resolución = %d; se reinicia el juego", g_val[kRes]);
            CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { return savedata_exit("resolución desde el menú", true), 0; }, nullptr, 0, nullptr));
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
    logf("menú: %s = %s", narrow(r.label).c_str(), narrow(r.names[size_t(at)]).c_str());
}
void navigate(u32 down) {
    int n = int(g_rows.size());
    if (down & kUp) drop_pending(), g_row = (g_row + n - 1) % n, g_confirm = false;
    else if (down & kDown) drop_pending(), g_row = (g_row + 1) % n, g_confirm = false;
    else if (down & kLeft) change(-1);
    else if (down & kRight) change(1);
    else if (down & kCross) change(0);
}

// ---- Posproceso: BB 1.09 (941f887a…5ae7) aplica cada efecto de YEBIS desde 0x8021d5f80, con una función pequeña por efecto
// que recibe (contexto, encendido) y llama a CPostEffect. Con la opción apagada, se le pasa apagado.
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
// --yebis-off RVA:N,…: el argumento N de esas funciones, a 0. Para las pruebas: qué efecto de YEBIS enciende cada interruptor.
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
    to_opt();
    g_opt.height = g_val[kRes], g_opt.width = g_val[kRes] * 16 / 9;  // solo al arrancar: el juego crea sus destinos con él (#45)
}

void menu_install() {
    from_opt();  // con la línea de órdenes encima del archivo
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

// Mando (scePadReadState). Back o Start se retienen 100 ms por si llega el otro: así el juego no ve la mitad de la combinación.
// Si se suelta antes, le llega tarde como una pulsación corta.
bool menu_pad(u32& b) {
    std::lock_guard lock(g_lock);
    u64 now = process_time_us();
    u32 raw = b, down = raw & ~g_prev;
    g_prev = raw;
    g_swallow &= raw;
    if (g_open) {
        if (((raw & kChord) == kChord && down & kChord) || down & kCircle) close(), g_swallow = raw;  // lo pulsado no llega al juego hasta soltarlo
        else navigate(down);
        b = 0;
        return true;
    }
    if ((raw & kChord) == kChord && down & kChord) {
        open(), g_held = g_tap = 0, g_swallow = raw, b = 0;
        return true;
    }
    if ((raw & kMark) == kMark && down & kMark) {  // en cualquier orden: lo que siga pulsado no llega al juego hasta soltarlo
        g_held = g_tap = 0, g_swallow = raw, b = 0;
        mark_fault();
        return false;
    }
    if (down & kChord) g_held |= down & kChord, g_since = now;
    // La suelta, antes que el plazo: si llegan en la misma lectura, el toque no se pierde. Dura dos lecturas a 30 fps.
    if (u32 gone = g_held & ~raw) g_tap |= gone, g_tap_until = now + 80000, g_held &= ~gone;
    if (g_held && now - g_since >= 100000) g_held = 0;
    if (g_tap && now >= g_tap_until) g_tap = 0;
    b = (raw & ~g_held & ~g_swallow) | g_tap;
    return false;
}

bool menu_touch_swallowed() {
    std::lock_guard lock(g_lock);
    return g_swallow & kTouch;
}

bool menu_key(UINT, WPARAM wp) {
    std::lock_guard lock(g_lock);
    if (wp == VK_F1) {
        if (g_open) close();
        else open();
        return true;
    }
    if (!g_open) return false;
    if (wp == VK_ESCAPE || wp == VK_BACK) close();
    else navigate(wp == VK_UP ? kUp : wp == VK_DOWN ? kDown : wp == VK_LEFT ? kLeft : wp == VK_RIGHT ? kRight : wp == VK_RETURN ? kCross : 0);
    return true;
}

// Encima de la imagen, antes de presentarla (Swap_Present), en coordenadas del búfer de 1920x1080.
void menu_draw(ID3D11Texture2D* back) {
    struct Line { std::wstring label; Look look; bool arrows; };
    std::vector<Line> lines;
    int row;
    bool xbox = icons_use_xbox();
    {
        std::lock_guard lock(g_lock);
        if (!g_open) return;
        for (const Row& r : g_rows) {
            Look o = look(r, current(r));
            if (r.setting == kExit && g_confirm && &r == &g_rows[size_t(g_row)]) o.value = xbox ? L"Pulsa A otra vez" : L"Pulsa ✕ otra vez";
            lines.push_back({r.label, o, r.setting != kExit});
        }
        row = g_row;
    }
    static ID2D1Factory* factory;
    static IDWriteFactory* dw;
    static IDWriteTextFormat *title, *text, *small;
    if (!factory) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory)) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw))))
            return complain("menú: sin Direct2D");
        dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 40, L"es-es", &title);
        dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 30, L"es-es", &text);
        dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 23, L"es-es", &small);
        title->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), text->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    IDXGISurface* surface = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    back->QueryInterface(IID_PPV_ARGS(&surface));
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (!surface || FAILED(factory->CreateDxgiSurfaceRenderTarget(surface, &props, &rt))) {
        if (surface) surface->Release();
        return complain("menú: no se puede dibujar sobre la imagen");
    }
    ID2D1SolidColorBrush* brush;
    rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &brush);
    auto fill = [&](float l, float t, float r, float b, D2D1::ColorF c) { brush->SetColor(c), rt->FillRectangle(D2D1::RectF(l, t, r, b), brush); };
    auto write = [&](const std::wstring& s, IDWriteTextFormat* f, DWRITE_TEXT_ALIGNMENT align, float l, float t, float r, float b, D2D1::ColorF c) {
        f->SetTextAlignment(align), brush->SetColor(c);
        rt->DrawText(s.c_str(), UINT32(s.size()), f, D2D1::RectF(l, t, r, b), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    auto width = [&](const std::wstring& s, IDWriteTextFormat* f) {  // lo que ocupa un texto de una línea
        IDWriteTextLayout* layout = nullptr;
        DWRITE_TEXT_METRICS m{};
        if (SUCCEEDED(dw->CreateTextLayout(s.c_str(), UINT32(s.size()), f, 2000, 100, &layout))) layout->GetMetrics(&m), layout->Release();
        return m.widthIncludingTrailingWhitespace;
    };
    const float w = 900, line = 54, help_h = 76, h = 120 + line * float(lines.size()) + 16 + help_h + 70, l = (1920 - w) / 2, t = (1080 - h) / 2;
    const D2D1::ColorF gold(0.55f, 0.5f, 0.4f), dim(0.62f, 0.6f, 0.56f), white(0.95f, 0.94f, 0.9f);
    const D2D1::ColorF on(0.5f, 0.85f, 0.5f), off(0.45f, 0.45f, 0.45f), amber(0.95f, 0.7f, 0.3f);
    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Scale(float(g_opt.width) / 1920, float(g_opt.height) / 1080));  // coordenadas de 1920x1080 (#45)
    fill(0, 0, 1920, 1080, D2D1::ColorF(0, 0, 0, 0.6f));
    fill(l, t, l + w, t + h, D2D1::ColorF(0.05f, 0.05f, 0.06f, 0.95f));
    brush->SetColor(gold), rt->DrawRectangle(D2D1::RectF(l, t, l + w, t + h), brush, 2);
    write(L"Opciones", title, DWRITE_TEXT_ALIGNMENT_LEADING, l + 48, t + 30, l + w - 48, t + 90, D2D1::ColorF(0.8f, 0.77f, 0.7f));
    fill(l + 48, t + 98, l + w - 48, t + 100, gold);
    for (size_t i = 0; i < lines.size(); i++) {
        const Look& o = lines[i].look;
        float y = t + 120 + line * float(i);
        bool sel = int(i) == row;
        if (sel) fill(l + 24, y + 3, l + w - 24, y + line - 3, D2D1::ColorF(0.42f, 0.35f, 0.22f, 0.55f));
        write(lines[i].label, text, DWRITE_TEXT_ALIGNMENT_LEADING, l + 48, y, l + w - 48, y + line, sel ? white : dim);
        if (!o.tag.empty()) {  // al lado de la etiqueta, en pequeño
            float x = l + 48 + width(lines[i].label, text) + 16;
            small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            write(o.tag, small, DWRITE_TEXT_ALIGNMENT_LEADING, x, y, l + w / 2 + 40, y + line, o.tone == kPending ? amber : off);
        }
        D2D1::ColorF color = o.tone == kOn ? on : o.tone == kOff || o.tone == kIdle ? off : o.tone == kPending ? amber : sel ? white : dim;
        std::wstring value = lines[i].arrows && sel ? L"‹  " + o.value + L"  ›" : o.value;
        write(value, text, DWRITE_TEXT_ALIGNMENT_TRAILING, l + w / 2, y, l + w - 48, y + line, color);
    }
    float hy = t + 120 + line * float(lines.size()) + 16;  // qué hace la fila elegida y cuándo se aplica
    fill(l + 48, hy - 8, l + w - 48, hy - 7, D2D1::ColorF(0.55f, 0.5f, 0.4f, 0.5f));
    small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR), small->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    write(lines[size_t(row)].look.help, small, DWRITE_TEXT_ALIGNMENT_LEADING, l + 48, hy, l + w - 48, hy + help_h, D2D1::ColorF(0.8f, 0.78f, 0.72f));
    small->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    write(xbox ? L"Cruceta: elegir y cambiar     A: aceptar     B: cerrar" : L"Cruceta: elegir y cambiar     ✕: aceptar     ○: cerrar",
          text, DWRITE_TEXT_ALIGNMENT_CENTER, l, t + h - 62, l + w, t + h - 14, D2D1::ColorF(0.55f, 0.55f, 0.55f));
    if (HRESULT hr = rt->EndDraw(); FAILED(hr)) complain("menú: Direct2D %08lx", hr);
    brush->Release(), rt->Release(), surface->Release();
}
