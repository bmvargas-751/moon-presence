// Memoria por debajo de 1 TB para todo lo que el juego puede recibir como puntero.
#include "common.h"

#include <map>
#include <vector>

namespace {
constexpr u64 kBase = 0x900000000, kEnd = 0x1000000000;  // entre los módulos y la zona de memoria del juego
SRWLOCK g_lock = SRWLOCK_INIT;
u64 g_next = kBase;
u8 *g_pool, *g_pool_end;
std::map<size_t, std::vector<void*>>& free_lists() { static std::map<size_t, std::vector<void*>> lists; return lists; }

void* pages(size_t size) {
    size = (size + 0xFFFF) & ~size_t(0xFFFF);
    void* p = g_next + size > kEnd ? nullptr : VirtualAlloc(reinterpret_cast<void*>(g_next), size, MEM_COMMIT, PAGE_READWRITE);
    g_next += size;
    if (p) return p;
    fatal("sin memoria baja para %zu KB", size >> 10);
}
}  // namespace

void low_init() {
    if (!VirtualAlloc(reinterpret_cast<void*>(kBase), kEnd - kBase, MEM_RESERVE, PAGE_NOACCESS))
        fatal("no se puede reservar la memoria baja (error %lu)", GetLastError());
}

void* low_pages(size_t size) {
    AcquireSRWLockExclusive(&g_lock);
    void* p = pages(size);
    ReleaseSRWLockExclusive(&g_lock);
    return p;
}
void* low_alloc(size_t size) {
    size = (size + 63) & ~size_t(63);
    AcquireSRWLockExclusive(&g_lock);
    void* p;
    auto& list = free_lists()[size];
    if (!list.empty()) p = list.back(), list.pop_back();
    else {
        if (size_t(g_pool_end - g_pool) < size) {
            size_t chunk = std::max<size_t>(size, 1 << 20);
            g_pool = static_cast<u8*>(pages(chunk));
            g_pool_end = g_pool + chunk;
        }
        p = g_pool;
        g_pool += size;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return memset(p, 0, size);
}
void low_free(void* p, size_t size) {
    AcquireSRWLockExclusive(&g_lock);
    free_lists()[(size + 63) & ~size_t(63)].push_back(p);
    ReleaseSRWLockExclusive(&g_lock);
}
