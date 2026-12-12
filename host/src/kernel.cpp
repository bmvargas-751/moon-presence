// Resto de libkernel: tiempo, proceso, módulos y señales.
#include "common.h"

struct Timespec { i64 sec, nsec; };
struct Timeval { i64 sec, usec; };

static i64 qpc_freq() { static LARGE_INTEGER f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return v; }(); return f.QuadPart; }
static i64 qpc() {
    static const i64 start = [] { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }();
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart - start;
}
static u64 scaled(u64 hz) { return u64(static_cast<unsigned __int128>(qpc()) * hz / qpc_freq()); }
u64 process_time_us() { return scaled(1000000); }

static u64 unix_100ns() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return (u64(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) - 116444736000000000ull;
}
static int do_clock(int id, Timespec* ts) {
    if (!ts) return G_EFAULT;
    if (id == 0 || id == 9 || id == 10 || id == 13) {  // CLOCK_REALTIME y variantes
        u64 t = unix_100ns();
        *ts = {i64(t / 10000000), i64(t % 10000000) * 100};
    } else {
        u64 t = scaled(1000000000);
        *ts = {i64(t / 1000000000), i64(t % 1000000000)};
    }
    return 0;
}
static int do_timeofday(Timeval* tv) {
    u64 t = unix_100ns() / 10;
    if (tv) *tv = {i64(t / 1000000), i64(t % 1000000)};
    return 0;
}

HLE(u64, sceKernelGetProcessTime, ()) { return process_time_us(); }
HLE(u64, sceKernelReadTsc, ()) { return scaled(1593844360); }  // frecuencia del TSC de la PS4
HLE(int, sceKernelClockGettime, (int id, Timespec* ts)) { return sce_error(do_clock(id, ts)); }
HLE(int, clock_gettime, (int id, Timespec* ts)) { int e = do_clock(id, ts); if (e) *thread_errno() = e; return e ? -1 : 0; }
HLE(int, sceKernelGettimeofday, (Timeval* tv)) { return do_timeofday(tv); }
HLE(int, gettimeofday, (Timeval* tv, int* tz)) { if (tz) tz[0] = tz[1] = 0; return do_timeofday(tv); }
HLE(int, sceKernelGettimezone, (int* tz)) { if (tz) tz[0] = tz[1] = 0; return 0; }
HLE(int, sceKernelUsleep, (u32 us)) { sleep_us(us); return 0; }
HLE_ALIAS(usleep, sceKernelUsleep);
HLE(u32, sleep, (u32 s)) { sleep_us(u64(s) * 1000000); return 0; }
HLE(int, nanosleep, (const Timespec* t, Timespec* rest)) {
    sleep_us(t->sec * 1000000 + (t->nsec + 999) / 1000);
    if (rest) *rest = {};
    return 0;
}

static u64 g_stack_guard = 0x5A3C96E1B7D40F00;
HLE_OBJECT(__stack_chk_guard, &g_stack_guard);
static const char* g_progname = "eboot.bin";
HLE_OBJECT(__progname, &g_progname);
HLE(void, __stack_chk_fail, ()) { fatal("== __stack_chk_fail: pila corrupta en %s", describe(u64(__builtin_return_address(0))).c_str()); }
HLE(int*, __error, ()) { return thread_errno(); }
HLE(int, getpagesize, ()) { return 0x4000; }
HLE(int, getpid, ()) { return 1001; }
HLE(void, _exit, (int code)) {
    logf("== El juego termina con código %d", code);
    telemetry_close("el juego termina");
    ExitProcess(UINT(code));
}
HLE(int, getrusage, (int, void* out)) { memset(out, 0, 144); return 0; }
HLE(int, sysctl, (const int* mib, u32 n, void* old, u64* len, const void*, u64)) {
    logf("sysctl %d.%d (n %u, %p, %llu)", n > 0 ? mib[0] : -1, n > 1 ? mib[1] : -1, n, old, len ? *len : 0);
    *thread_errno() = G_ENOENT;
    return -1;
}

HLE(void*, sceKernelGetProcParam, ()) { Module* m = module_by_id(1); return m->base + m->proc_param; }
static void* g_heap_api[16];
HLE(void, _sceKernelRtldSetApplicationHeapAPI, (void* const* api)) { memcpy(g_heap_api, api, sizeof(void*) * 10); }

struct ModuleInfoEx {
    u64 size;
    char name[256];
    i32 id;
    u32 tls_index;
    u64 tls_init;
    u32 tls_init_size, tls_size, tls_offset, tls_align;
    u64 init, fini, reserved[2], eh_hdr, eh_frame;
    u32 eh_hdr_size, eh_frame_size;
    struct { u64 addr; u32 size; i32 prot; } segs[4];
    u32 nsegs, refs;
};
static_assert(sizeof(ModuleInfoEx) == 0x1A8);
HLE(int, sceKernelGetModuleInfoFromAddr, (u64 addr, int, ModuleInfoEx* out)) {
    Module* m = module_at(addr);
    if (!m || !out) return sce_error(G_ESRCH);
    *out = {};
    out->size = sizeof *out;
    snprintf(out->name, sizeof out->name, "%s", m->name.c_str());
    out->id = m->id;
    out->tls_index = u32(m->id);
    out->tls_init = u64(m->base) + m->tls_vaddr;
    out->tls_init_size = u32(m->tls_filesz);
    out->tls_size = u32(m->tls_memsz);
    out->tls_offset = u32(m->tls_offset);
    out->tls_align = u32(m->tls_align);
    out->init = u64(m->base) + m->init;
    out->fini = u64(m->base) + m->fini;
    out->eh_hdr = u64(m->base) + m->eh_hdr;
    out->eh_hdr_size = u32(m->eh_hdr_size);
    out->eh_frame = u64(m->base) + m->eh_frame;
    out->eh_frame_size = u32(m->eh_frame_size);
    for (int i = 0; i < m->nsegs; i++) out->segs[i] = {u64(m->base) + m->segs[i].vaddr, u32(m->segs[i].memsz), i32(m->segs[i].flags)};
    out->nsegs = u32(m->nsegs);
    out->refs = 1;
    return 0;
}
HLE(int, __elf_phdr_match_addr, (void*, u64)) { return 1; }

// Señales y excepciones: el juego no depende de ellas para jugar; se anotan si las usa.
HLE(int, sigprocmask, (int, const void*, void* old)) { if (old) memset(old, 0, 16); return 0; }
HLE_ALIAS(_sigprocmask, sigprocmask);
HLE(int, sigfillset, (void* set)) { memset(set, 0xFF, 16); return 0; }
HLE(void*, signal, (int, void*)) { return nullptr; }
HLE(int, _is_signal_return, (u64)) { return 0; }
HLE(int, sceKernelDebugRaiseException, (u32 code, u64 arg)) {
    // La pila, como en on_exception: quién llamó a la libc que aborta
    volatile u64 here = 0;
    const u64* sp = const_cast<const u64*>(&here);
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(sp, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT) {
        const u64* end = reinterpret_cast<const u64*>(static_cast<u8*>(mbi.BaseAddress) + mbi.RegionSize);
        for (int shown = 0; sp < end && shown < 32; sp++)
            if (module_at(*sp)) logf("   pila %s", describe(*sp).c_str()), shown++;
    }
    fatal("== El juego lanza la excepción de depuración %#x (%#llx) desde %s", code, arg,
          describe(u64(__builtin_return_address(0))).c_str());
}
HLE_ALIAS(sceKernelDebugRaiseExceptionOnReleaseMode, sceKernelDebugRaiseException);
