// Memoria de la PS4: directa (con dirección física), flexible y reservas, en páginas de 16 KB.
//
// Todo vive en una zona reservada de una vez. No hay memoria compartida entre dos direcciones:
// si el juego mapea dos veces la misma memoria física, se avisa en el registro.
#include "common.h"

#include <map>

namespace {

constexpr u64 kPage = 0x4000;
constexpr u64 kArena = 0x1000000000, kArenaSize = 0x1000000000;  // 64 GB a partir de los 64 GB
static u64 g_direct_size = 4800ull << 20;  // por medir en la consola; más a otra resolución (#48)
enum { MAP_FIXED = 0x10, MAP_NO_OVERWRITE = 0x80 };

enum class Kind { Reserved, Direct, Flexible };
struct Region { u64 end; Kind kind; int prot; u64 phys; };
struct Phys { u64 end; int type; };

SRWLOCK g_lock = SRWLOCK_INIT;
std::map<u64, Region> g_regions;  // por dirección de inicio
std::map<u64, Phys> g_phys;       // memoria directa asignada
struct Lock { Lock() { AcquireSRWLockExclusive(&g_lock); } ~Lock() { ReleaseSRWLockExclusive(&g_lock); } };

u64 up(u64 v, u64 a) { return (v + a - 1) / a * a; }

DWORD win_prot(int p) {  // 1 lectura, 2 escritura, 4 ejecución; 0x10/0x20, de la GPU
    if (p & 4) return PAGE_EXECUTE_READWRITE;
    if (p & 0x32) return PAGE_READWRITE;
    return p & 1 ? PAGE_READONLY : p ? PAGE_READWRITE : PAGE_NOACCESS;
}

void split(u64 at) {
    auto it = g_regions.upper_bound(at);
    if (it == g_regions.begin()) return;
    --it;
    if (it->first == at || it->second.end <= at) return;
    Region tail = it->second;
    if (tail.kind == Kind::Direct) tail.phys += at - it->first;
    it->second.end = at;
    g_regions[at] = tail;
}
template <class F> void each(u64 a, u64 end, F fn) {
    split(a);
    split(end);
    for (auto it = g_regions.lower_bound(a); it != g_regions.end() && it->first < end;) {
        auto cur = it++;
        fn(cur);
    }
}
void unmap(u64 a, u64 len) {
    each(a, a + len, [](auto it) {
        if (it->second.kind != Kind::Reserved)
            VirtualFree(reinterpret_cast<void*>(it->first), it->second.end - it->first, MEM_DECOMMIT);
        g_regions.erase(it);
    });
}
u64 find_free(u64 from, u64 len, u64 align) {
    u64 a = up(from, align);
    auto it = g_regions.upper_bound(a);
    if (it != g_regions.begin() && std::prev(it)->second.end > a) a = up(std::prev(it)->second.end, align);
    for (; it != g_regions.end() && it->first < a + len; ++it) a = up(std::max(a, it->second.end), align);
    return a + len <= kArena + kArenaSize ? a : 0;
}

int map(u64* addr, u64 len, int prot, int flags, u64 align, Kind kind, u64 phys) {
    if (!addr || !len || len % kPage) return G_EINVAL;
    align = std::max(align, kPage);
    u64 a = *addr;
    if (flags & MAP_FIXED) {
        if (a % kPage) return G_EINVAL;
        if (a < kArena || a + len > kArena + kArenaSize) {
            logf("AVISO: dirección fija fuera de la zona del juego: %#llx + %#llx", a, len);
            return G_ENOMEM;
        }
        if (flags & MAP_NO_OVERWRITE) {
            u64 hit = find_free(a, len, kPage);
            if (hit != a) return G_ENOMEM;
        }
        unmap(a, len);
    } else {
        a = find_free(a >= kArena && a < kArena + kArenaSize ? a : kArena, len, align);
        if (!a) return G_ENOMEM;
    }
    if (kind == Kind::Direct)
        for (auto& [start, r] : g_regions)
            if (r.kind == Kind::Direct && phys < r.phys + (r.end - start) && r.phys < phys + len) {
                logf("AVISO: memoria física %#llx mapeada dos veces (%#llx y %#llx)", phys, start, a);
                break;
            }
    if (kind != Kind::Reserved && !VirtualAlloc(reinterpret_cast<void*>(a), len, MEM_COMMIT, win_prot(prot))) {
        logf("AVISO: Windows no da %llu MB (error %lu)", len >> 20, GetLastError());
        return G_ENOMEM;
    }
    g_regions[a] = {a + len, kind, prot, phys};
    *addr = a;
    return 0;
}
int protect(u64 a, u64 len, int prot) {
    u64 end = up(a + len, kPage);
    each(a & ~(kPage - 1), end, [&](auto it) {
        DWORD old;
        if (it->second.kind != Kind::Reserved)
            VirtualProtect(reinterpret_cast<void*>(it->first), it->second.end - it->first, win_prot(prot), &old);
        it->second.prot = prot;
    });
    return 0;
}

}  // namespace

void memory_init() {
    if (!VirtualAlloc(reinterpret_cast<void*>(kArena), kArenaSize, MEM_RESERVE, PAGE_NOACCESS))
        fatal("no se puede reservar la zona de memoria del juego (error %lu)", GetLastError());
}

void memory_direct_grow(u64 extra) { g_direct_size += extra; }
HLE(u64, sceKernelGetDirectMemorySize, ()) { return g_direct_size; }
HLE(int, sceKernelAllocateDirectMemory, (i64 from, i64 to, u64 len, u64 align, int type, u64* out)) {
    if (!out || !len || len % kPage || from < 0 || to <= from) return sce_error(G_EINVAL);
    align = std::max(align, kPage);
    Lock lock;
    u64 a = up(u64(from), align), limit = std::min(u64(to), g_direct_size);
    for (auto& [start, p] : g_phys)
        if (start < a + len && p.end > a) a = up(p.end, align);
    if (a + len > limit) return sce_error(G_EAGAIN);
    g_phys[a] = {a + len, type};
    *out = a;
    logf("memoria directa: %llu MB en %#llx, tipo %d", len >> 20, a, type);
    return 0;
}
HLE(int, sceKernelReleaseDirectMemory, (u64 start, u64 len)) {
    Lock lock;
    for (auto it = g_phys.begin(); it != g_phys.end();) {
        u64 s = it->first;
        Phys p = it->second;
        if (s >= start + len || p.end <= start) { ++it; continue; }
        it = g_phys.erase(it);
        if (s < start) g_phys[s] = {start, p.type};
        if (p.end > start + len) g_phys[start + len] = {p.end, p.type};
    }
    for (auto it = g_regions.begin(); it != g_regions.end();) {  // soltarla también la desmapea
        auto [s, r] = *it++;
        if (r.kind == Kind::Direct && r.phys < start + len && start < r.phys + (r.end - s)) {
            u64 lo = std::max(r.phys, start), hi = std::min(r.phys + (r.end - s), start + len);
            unmap(s + (lo - r.phys), hi - lo);
            it = g_regions.upper_bound(s);
        }
    }
    return 0;
}
HLE(int, sceKernelGetDirectMemoryType, (u64 start, int* type, u64* out_start, u64* out_end)) {
    Lock lock;
    for (auto& [s, p] : g_phys)
        if (start >= s && start < p.end) {
            *type = p.type; *out_start = s; *out_end = p.end;
            return 0;
        }
    return sce_error(G_ENOENT);
}
HLE(int, sceKernelMapDirectMemory, (u64* addr, u64 len, int prot, int flags, u64 phys, u64 align)) {
    Lock lock;
    u64 hint = addr ? *addr : 0;
    int err = map(addr, len, prot, flags, align, Kind::Direct, phys);
    logf("mapeo directo: pide %#llx, da %#llx, %llu KB, física %#llx, prot %#x, flags %#x%s", hint, addr ? *addr : 0,
         len >> 10, phys, prot, flags, err ? "  ERROR" : "");
    return sce_error(err);
}
HLE(int, sceKernelMapNamedFlexibleMemory, (u64* addr, u64 len, int prot, int flags, const char* name)) {
    Lock lock;
    u64 hint = addr ? *addr : 0;
    int err = map(addr, len, prot, flags, kPage, Kind::Flexible, 0);
    logf("memoria flexible «%s»: pide %#llx, da %#llx, %llu KB%s", name ? name : "", hint, addr ? *addr : 0, len >> 10,
         err ? "  ERROR" : "");
    return sce_error(err);
}
HLE(int, sceKernelMapFlexibleMemory, (u64* addr, u64 len, int prot, int flags)) {
    return hle_sceKernelMapNamedFlexibleMemory(addr, len, prot, flags, "");
}
HLE(int, sceKernelReleaseFlexibleMemory, (u64 addr, u64 len)) { Lock lock; unmap(addr, len); return 0; }
HLE(int, sceKernelReserveVirtualRange, (u64* addr, u64 len, int flags, u64 align)) {
    Lock lock;
    u64 hint = addr ? *addr : 0;
    int err = map(addr, len, 0, flags, align, Kind::Reserved, 0);
    logf("reserva: pide %#llx, da %#llx, %llu MB, flags %#x%s", hint, addr ? *addr : 0, len >> 20, flags, err ? "  ERROR" : "");
    return sce_error(err);
}
HLE(int, sceKernelMunmap, (u64 addr, u64 len)) { Lock lock; unmap(addr, len); return 0; }
HLE(int, munmap, (u64 addr, u64 len)) { Lock lock; unmap(addr, up(len, kPage)); return 0; }
HLE(i64, mmap, (u64 addr, u64 len, int prot, int flags, int fd, i64)) {
    if (!(flags & 0x1000) || fd != -1) { *thread_errno() = G_ENOSYS; return -1; }  // solo MAP_ANON
    Lock lock;
    int err = map(&addr, up(len, kPage), prot, flags, kPage, Kind::Flexible, 0);
    if (err) { *thread_errno() = err; return -1; }
    return i64(addr);
}
HLE(int, msync, (void*, u64, int)) { return 0; }
HLE(int, sceKernelMlock, (void*, u64)) { return 0; }
HLE(int, sceKernelMprotect, (u64 addr, u64 len, int prot)) { Lock lock; return sce_error(protect(addr, len, prot)); }

HLE(int, sceKernelQueryMemoryProtection, (u64 addr, u64* start, u64* end, int* prot)) {
    Lock lock;
    auto it = g_regions.upper_bound(addr);
    if (it == g_regions.begin() || (--it)->second.end <= addr) return sce_error(G_EACCES);
    if (start) *start = it->first;
    if (end) *end = it->second.end;
    if (prot) *prot = it->second.prot;
    return 0;
}
struct QueryInfo { u64 start, end, offset; int prot, type; u8 flags; char name[32]; };
static_assert(sizeof(QueryInfo) == 72);
HLE(int, sceKernelVirtualQuery, (u64 addr, int flags, QueryInfo* out, u64 size)) {
    if (!out || size != sizeof(QueryInfo)) return sce_error(G_EINVAL);
    Lock lock;
    auto it = g_regions.upper_bound(addr);
    if (it != g_regions.begin() && std::prev(it)->second.end > addr) --it;
    else if (!(flags & 1) || it == g_regions.end()) return sce_error(G_EACCES);  // 1: la siguiente
    const Region& r = it->second;
    *out = {};
    out->start = it->first;
    out->end = r.end;
    out->prot = r.prot;
    out->offset = r.kind == Kind::Direct ? r.phys : 0;
    out->flags = r.kind == Kind::Flexible ? 0x11 : r.kind == Kind::Direct ? 0x12 : 0;
    auto p = g_phys.upper_bound(r.phys);
    if (r.kind == Kind::Direct && p != g_phys.begin()) out->type = std::prev(p)->second.type;
    return 0;
}
struct BatchEntry { u64 start, phys, len; u8 prot, type; u16 pad; int op; };
static_assert(sizeof(BatchEntry) == 32);
HLE(int, sceKernelBatchMap, (BatchEntry* e, int n, int* done)) {
    Lock lock;
    int i = 0, err = 0;
    for (; i < n && !err; i++) {
        u64 a = e[i].start;
        switch (e[i].op) {
            case 0: err = map(&a, e[i].len, e[i].prot, MAP_FIXED, 0, Kind::Direct, e[i].phys); break;
            case 1: unmap(a, e[i].len); break;
            case 2: case 4: err = protect(a, e[i].len, e[i].prot); break;
            case 3: err = map(&a, e[i].len, e[i].prot, MAP_FIXED, 0, Kind::Flexible, 0); break;
            default: err = G_EINVAL;
        }
        if (err) break;
    }
    if (done) *done = i;
    return sce_error(err);
}

void memory_each_cpu_region(void (*fn)(u64, u64, void*), void* ctx) {
    Lock lock;
    for (auto& [start, r] : g_regions)
        if (r.kind != Kind::Reserved && (r.prot & 0x33) == 3) fn(start, r.end, ctx);
}
u64 memory_guest_bytes() {
    Lock lock;
    u64 n = 0;
    for (auto& [start, r] : g_regions)
        if (r.kind != Kind::Reserved) n += r.end - start;
    return n;
}
