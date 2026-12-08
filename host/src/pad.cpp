// Mandos de verdad, traducidos a los datos de scePadReadState: XInput (Xbox y compatibles) y, por HID, DualShock 4 y DualSense
// por cable. DS3 PC solo lee XInput 1.3 y DirectInput 8 (DLUserInputManagerImpl_win32); con DirectInput, uno de Sony no vibra.
#include "common.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <xinput.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>

static void stick(int x, int y, int dead, u8* out) {  // zona muerta redonda; en PS4 la Y crece hacia abajo
    double fx = std::max<double>(x, -32767), fy = std::max<double>(y, -32767), size = std::hypot(fx, fy);
    double k = size <= dead ? 0 : std::min((size - dead) / (32767.0 - dead), 1.0) / size;
    out[0] = u8(std::lround(std::clamp(128 + fx * k * 127.5, 0.0, 255.0)));
    out[1] = u8(std::lround(std::clamp(128 - fy * k * 127.5, 0.0, 255.0)));
}

PadState pad_from_xinput(const XINPUT_GAMEPAD& g) {
    static const struct { WORD from; u32 to; } map[] = {
        {XINPUT_GAMEPAD_A, 0x4000}, {XINPUT_GAMEPAD_B, 0x2000}, {XINPUT_GAMEPAD_X, 0x8000}, {XINPUT_GAMEPAD_Y, 0x1000},
        {XINPUT_GAMEPAD_DPAD_UP, 0x10}, {XINPUT_GAMEPAD_DPAD_RIGHT, 0x20}, {XINPUT_GAMEPAD_DPAD_DOWN, 0x40}, {XINPUT_GAMEPAD_DPAD_LEFT, 0x80},
        {XINPUT_GAMEPAD_LEFT_SHOULDER, 0x400}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, 0x800}, {XINPUT_GAMEPAD_LEFT_THUMB, 0x2}, {XINPUT_GAMEPAD_RIGHT_THUMB, 0x4},
        {XINPUT_GAMEPAD_START, 0x8}, {XINPUT_GAMEPAD_BACK, 0x100000}};
    PadState p;
    for (auto& m : map)
        if (g.wButtons & m.from) p.buttons |= m.to;
    if (p.buttons & 0x100000) {  // panel táctil: Back pulsa en el centro de la mitad izquierda; Back + RB, en la derecha
        p.touches = 1, p.touch[0] = {u16(p.buttons & 0x800 ? 1440 : 480), 470, 0};
        p.buttons &= ~0x800u;
    }
    p.l2 = g.bLeftTrigger, p.r2 = g.bRightTrigger;
    if (p.l2 > 30) p.buttons |= 0x100;
    if (p.r2 > 30) p.buttons |= 0x200;
    stick(g.sThumbLX, g.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, p.sticks);
    stick(g.sThumbRX, g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, p.sticks + 2);
    return p;
}

// Informe de entrada 0x01 por USB, de 64 bytes; los datos son ya los de la PS4. DualShock 4: palancas en 1-4, botones en 5-7,
// gatillos en 8-9 y dedos desde el 35. DualSense: palancas en 1-4, gatillos en 5-6, botones en 8-10 y dedos desde el 33.
bool pad_from_sony(const u8* r, size_t n, bool dualsense, PadState& p) {
    if (n < 64 || r[0] != 0x01) return false;
    static const u32 hat[8] = {0x10, 0x10 | 0x20, 0x20, 0x40 | 0x20, 0x40, 0x40 | 0x80, 0x80, 0x10 | 0x80};  // de arriba, en el sentido del reloj
    static const u32 face[4] = {0x8000, 0x4000, 0x2000, 0x1000};                                               // cuadrado, equis, círculo, triángulo
    static const u32 rest[8] = {0x400, 0x800, 0x100, 0x200, 0, 0x8, 0x2, 0x4};                                 // L1, R1, L2, R2, share, options, L3, R3
    const u8* b = r + (dualsense ? 8 : 5);
    p = PadState{};
    memcpy(p.sticks, r + 1, 4);
    p.l2 = r[dualsense ? 5 : 8], p.r2 = r[dualsense ? 6 : 9];
    if ((b[0] & 15) < 8) p.buttons |= hat[b[0] & 15];
    for (int i = 0; i < 4; i++)
        if (b[0] >> (4 + i) & 1) p.buttons |= face[i];
    for (int i = 0; i < 8; i++)
        if (b[1] >> i & 1) p.buttons |= rest[i];
    if (b[2] & 2) p.buttons |= 0x100000;  // panel pulsado; el botón PS es de la consola
    const u8* t = r + (dualsense ? 33 : 35);
    for (int i = 0; i < 2; i++, t += 4) {
        if (t[0] & 0x80) continue;  // sin dedo
        u16 x = u16(t[1] | (t[2] & 15) << 8), y = u16(t[2] >> 4 | t[3] << 4);
        if (dualsense) y = u16(y * 943 / 1080);  // panel de 1920x1080; el juego cree tener el del DS4 (scePadGetControllerInformation)
        p.touch[p.touches++] = {x, y, u8(t[0] & 0x7F)};
    }
    return true;
}

static std::mutex g_pad_lock;
static PadState g_pad, g_sony;
static std::atomic<u32> g_rumble;  // motor grande | pequeño << 8
PadState pad_now() {  // los dos mandos a la vez: los botones de ambos y, en cada palanca, la que más se mueva
    std::lock_guard lock(g_pad_lock);
    PadState p = g_pad;
    const PadState& o = g_sony;
    auto reach = [](const u8* s) { return std::abs(s[0] - 128) + std::abs(s[1] - 128); };
    for (int i = 0; i < 4; i += 2)
        if (reach(o.sticks + i) > reach(p.sticks + i)) p.sticks[i] = o.sticks[i], p.sticks[i + 1] = o.sticks[i + 1];
    p.buttons |= o.buttons, p.l2 = std::max(p.l2, o.l2), p.r2 = std::max(p.r2, o.r2);
    if (o.touches) p.touches = o.touches, p.touch[0] = o.touch[0], p.touch[1] = o.touch[1];
    return p;
}
void pad_rumble(u8 large, u8 small) { g_rumble = large | small << 8; }

static DWORD WINAPI pad_thread(void*) {
    HMODULE dll = LoadLibraryW(L"xinput1_4.dll");
    auto get = reinterpret_cast<decltype(&XInputGetState)>(GetProcAddress(dll, "XInputGetState"));
    auto set = reinterpret_cast<decltype(&XInputSetState)>(GetProcAddress(dll, "XInputSetState"));
    if (!get || !set) return logf("mando: no hay XInput"), 0;
    int index = -1;
    u32 sent = 0;
    for (;; Sleep(index < 0 ? 1000 : 4)) {  // preguntar por un mando que no está es lento
        XINPUT_STATE s{};
        if (index >= 0 && get(index, &s)) logf("mando: desconectado"), index = -1;
        for (int i = 0; index < 0 && i < 4; i++)
            if (!get(i, &s)) logf("mando: XInput %d", index = i), sent = 0;
        bool active = index >= 0 && window_focused();  // en segundo plano, quieto
        PadState p = active ? pad_from_xinput(s.Gamepad) : PadState{};
        {
            std::lock_guard lock(g_pad_lock);
            g_pad = p;
        }
        u32 want = active ? g_rumble.load() : 0;
        if (index >= 0 && want != sent) {
            XINPUT_VIBRATION v{WORD((want & 255) * 257), WORD((want >> 8) * 257)};
            set(index, &v), sent = want;
        }
    }
}
// ---- DualShock 4 y DualSense por HID
enum class Sony { None, DS4, DualSense };
static Sony sony_model(u16 vid, u16 pid) {
    if (vid != 0x054C) return Sony::None;
    if (pid == 0x05C4 || pid == 0x09CC || pid == 0x0BA0) return Sony::DS4;  // las dos versiones y el adaptador USB
    if (pid == 0x0CE6 || pid == 0x0DF2) return Sony::DualSense;             // y el Edge
    return Sony::None;
}
struct SonyPad { HANDLE h = INVALID_HANDLE_VALUE; Sony model = Sony::None; u32 out_len = 0; };
static SonyPad find_sony() {  // el primero por cable; por Bluetooth los informes son otros
    static bool told_bluetooth;
    GUID guid;
    HidD_GetHidGuid(&guid);
    ULONG size = 0;
    if (CM_Get_Device_Interface_List_SizeW(&size, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || size < 2) return {};
    std::wstring list(size, L'\0');
    if (CM_Get_Device_Interface_ListW(&guid, nullptr, list.data(), size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return {};
    for (const wchar_t* path = list.c_str(); *path; path += wcslen(path) + 1) {
        HANDLE q = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);  // solo para preguntar
        if (q == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a{};
        a.Size = sizeof a;
        HIDP_CAPS caps{};
        PHIDP_PREPARSED_DATA pp;
        Sony model = HidD_GetAttributes(q, &a) ? sony_model(a.VendorID, a.ProductID) : Sony::None;
        if (model != Sony::None && HidD_GetPreparsedData(q, &pp)) HidP_GetCaps(pp, &caps), HidD_FreePreparsedData(pp);
        CloseHandle(q);
        if (caps.UsagePage != 1 || caps.Usage != 5) continue;  // la colección del mando
        if (caps.InputReportByteLength != 64) {
            if (!told_bluetooth) logf("mando: %s por Bluetooth, sin soporte; por cable sí", model == Sony::DS4 ? "DualShock 4" : "DualSense"), told_bluetooth = true;
            continue;
        }
        HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return {h, model, caps.OutputReportByteLength};
    }
    return {};
}
// Vibración, con el informe de salida por USB. DualShock 4 (0x05): motores en 4 (pequeño) y 5 (grande), y la barra de luz en
// azul, el del jugador 1 en la PS4. DualSense (0x02): vibración clásica en vez de la háptica, motores en 3 y 4.
static void sony_rumble(const SonyPad& s, u32 want) {
    u8 out[128] = {};
    if (s.out_len > sizeof out) return;
    if (s.model == Sony::DS4) out[0] = 0x05, out[1] = 0x03, out[4] = u8(want >> 8), out[5] = u8(want), out[8] = 0x40;
    else out[0] = 0x02, out[1] = 0x03, out[3] = u8(want >> 8), out[4] = u8(want);
    DWORD done;
    WriteFile(s.h, out, s.out_len, &done, nullptr);
}
static DWORD WINAPI sony_thread(void*) {
    for (;; Sleep(1000)) {
        SonyPad s = find_sony();
        if (s.h == INVALID_HANDLE_VALUE) continue;
        const char* name = s.model == Sony::DS4 ? "DualShock 4" : "DualSense";
        logf("mando: %s por cable", name);
        u8 r[64];
        u32 sent = ~0u;
        for (DWORD n; ReadFile(s.h, r, sizeof r, &n, nullptr);) {
            PadState p;
            if (!pad_from_sony(r, n, s.model == Sony::DualSense, p)) continue;
            bool active = window_focused();  // en segundo plano, quieto
            {
                std::lock_guard lock(g_pad_lock);
                g_sony = active ? p : PadState{};
            }
            u32 want = active ? g_rumble.load() : 0;
            if (want != sent) sony_rumble(s, want), sent = want;
        }
        logf("mando: %s desconectado", name);
        {
            std::lock_guard lock(g_pad_lock);
            g_sony = PadState{};
        }
        CloseHandle(s.h);
    }
}

void pad_start() {
    CloseHandle(CreateThread(nullptr, 0, pad_thread, nullptr, 0, nullptr));
    CloseHandle(CreateThread(nullptr, 0, sony_thread, nullptr, 0, nullptr));
}
