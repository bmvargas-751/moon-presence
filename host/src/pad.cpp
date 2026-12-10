// Mando de verdad por XInput (Xbox y compatibles), traducido a los datos de scePadReadState.
#include "common.h"

#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <cmath>
#include <mutex>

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
    if (p.buttons & 0x100000) {  // panel táctil: Back pulsa la mitad izquierda; Back + RB, la derecha
        p.touch = p.buttons & 0x800 ? 2 : 1;
        p.buttons &= ~0x800u;
    }
    p.l2 = g.bLeftTrigger, p.r2 = g.bRightTrigger;
    if (p.l2 > 30) p.buttons |= 0x100;
    if (p.r2 > 30) p.buttons |= 0x200;
    stick(g.sThumbLX, g.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, p.sticks);
    stick(g.sThumbRX, g.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, p.sticks + 2);
    return p;
}

static std::mutex g_pad_lock;
static PadState g_pad;
static std::atomic<PadKind> g_pad_kind{PadKind::None};
static std::atomic<u32> g_rumble;  // motor grande | pequeño << 8
PadState pad_now() {
    std::lock_guard lock(g_pad_lock);
    return g_pad;
}
PadKind pad_kind() { return g_pad_kind.load(std::memory_order_relaxed); }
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
        g_pad_kind.store(index >= 0 ? PadKind::Xbox : PadKind::None, std::memory_order_relaxed);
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
void pad_start() { CloseHandle(CreateThread(nullptr, 0, pad_thread, nullptr, 0, nullptr)); }
