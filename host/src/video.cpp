// Salida de vídeo: refresco de 59,94 Hz y cambios de búfer. Todavía sin ventana.
#include "video.h"

#include <deque>
#include <mutex>
#include <thread>
#include <vector>

static GUEST int ok0() { return 0; }
#define OK(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&ok0))

struct BufferAttribute { i32 format, tiling, aspect; u32 width, height, pitch, option, reserved0; u64 reserved1; };
static_assert(sizeof(BufferAttribute) == 40);
struct FlipStatus { u64 count, time, tsc; i64 arg; u64 submit_tsc, reserved; i32 gc_queue, pending, current; u32 reserved1; };
static_assert(sizeof(FlipStatus) == 64);
struct Listener { Equeue* eq; void* udata; };
struct Flip { int index; i64 arg; };

static std::mutex g_lock;
static std::vector<Listener> g_listeners;
static std::deque<Flip> g_ready;
static FlipStatus g_status = {0, 0, 0, -1, 0, 0, 0, 0, -1, 0};
static std::atomic<int> g_rate{0};  // 0: cada refresco; 1: cada dos; 2: cada tres

static void refresh_thread() {
    SetThreadDescription(GetCurrentThread(), L"Refresco");
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    for (u64 tick = 1, held = 0;; tick++) {
        i64 wait = i64(tick * 1001000 / 60) - i64(process_time_us());
        if (wait > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -wait * 10;
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, INFINITE);
        }
        std::lock_guard lock(g_lock);
        if (++held <= u64(g_rate) || g_ready.empty()) continue;
        held = 0;
        Flip f = g_ready.front();
        g_ready.pop_front();
        g_status.count++;
        g_status.time = process_time_us();
        g_status.arg = f.arg;
        g_status.current = f.index;
        g_status.pending--;
        i64 data = i64((g_status.time & 0xFFF) | (g_status.count & 0xF) << 12 | u64(f.arg) << 16);
        for (Listener& l : g_listeners) equeue_post(l.eq, {6, -13, 0x20, 0, data, l.udata});
    }
}

void video_flip_pending() { std::lock_guard lock(g_lock); g_status.pending++; }
void video_flip(int index, i64 arg) { std::lock_guard lock(g_lock); g_ready.push_back({index, arg}); }
u64 video_flip_count() { std::lock_guard lock(g_lock); return g_status.count; }

HLE(int, sceVideoOutOpen, (int user, int bus, int index, const void*)) {
    logf("salida de vídeo abierta: usuario %d, bus %d, índice %d", user, bus, index);
    static std::once_flag once;
    std::call_once(once, [] { std::thread(refresh_thread).detach(); });
    return 1;
}
OK(sceVideoOutClose);
HLE(int, sceVideoOutSetFlipRate, (int, int rate)) { logf("vídeo: un cambio cada %d refrescos", rate + 1); g_rate = rate; return 0; }
HLE(void, sceVideoOutSetBufferAttribute, (BufferAttribute* a, i32 format, i32 tiling, i32 aspect, u32 w, u32 h, u32 pitch)) {
    *a = {format, tiling, aspect, w, h, pitch, 0, 0, 0};
}
HLE(int, sceVideoOutRegisterBuffers, (int, int start, void* const* addr, int n, const BufferAttribute* a)) {
    logf("búferes de vídeo %d a %d: %ux%u, paso %u, formato %#x, tiling %d, primero en %p", start, start + n - 1, a->width,
         a->height, a->pitch, a->format, a->tiling, addr[0]);
    return 0;
}
HLE(int, sceVideoOutAddFlipEvent, (Equeue* eq, int, void* udata)) {
    std::lock_guard lock(g_lock);
    g_listeners.push_back({eq, udata});
    return 0;
}
HLE(int, sceVideoOutSubmitFlip, (int, int index, int, i64 arg)) { video_flip_pending(); video_flip(index, arg); return 0; }
HLE(int, sceVideoOutGetFlipStatus, (int, FlipStatus* st)) { std::lock_guard lock(g_lock); *st = g_status; return 0; }
