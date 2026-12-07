// Visor de las máquinas de pasos del motor (FD4StepTemplate): en qué paso está cada proceso.
//
// Cada clase tiene una tabla de {función, ajuste, nombre L"Clase::STEP_X"} que el juego rellena al
// arrancar. Los objetos vivos guardan un puntero a su tabla y, cerca, el número del paso.
#include "common.h"

#include <map>
#include <vector>

void memory_each_cpu_region(void (*fn)(u64 start, u64 end, void* ctx), void* ctx);  // memory.cpp

static bool wide_name(u64 p, std::string& out) {
    Module* m = module_by_id(1);
    if (p < u64(m->base) || p >= u64(m->base) + m->segs[0].memsz - 400) return false;
    out.clear();
    for (const u8* c = reinterpret_cast<const u8*>(p); c[0] >= 0x20 && c[0] < 0x7F && !c[1] && out.size() < 150; c += 2) out += char(c[0]);
    return out.find("::STEP_") != out.npos;
}

struct StepScan { std::map<u64, std::vector<std::string>> tables; int found = 0; };

static void scan_region(u64 start, u64 end, void* ctx) {
    auto& s = *static_cast<StepScan*>(ctx);
    u64 lo = s.tables.begin()->first, hi = s.tables.rbegin()->first;
    for (const u64* p = reinterpret_cast<const u64*>(start); p < reinterpret_cast<const u64*>(end); p++) {
        if (*p < lo || *p > hi) continue;
        auto it = s.tables.find(*p);
        if (it == s.tables.end() || s.found++ > 400) continue;
        // El objeto empieza justo antes de la tabla (vtable en +0); paso actual en +0x58 y siguiente en +0x5c.
        const u8* self = nullptr;
        for (int back : {8, 16})
            if (!self && u64(p) - back >= start && module_at(p[-back / 8]) == module_by_id(1)) self = reinterpret_cast<const u8*>(p) - back;
        if (!self || u64(self) + 0x60 > end) continue;
        i32 now = *reinterpret_cast<const i32*>(self + 0x58), next = *reinterpret_cast<const i32*>(self + 0x5C);
        const auto& names = it->second;
        if (now < -1 || now > int(names.size())) continue;
        logf("  paso: %-62s objeto %p, siguiente %d de %zu", now >= 0 && now < int(names.size()) ? names[now].c_str() : (names[0] + " (parado)").c_str(),
             static_cast<const void*>(self), next, names.size());
    }
}

void dump_steps() {
    Module* m = module_by_id(1);
    StepScan s;
    u64 at = u64(m->base) + m->segs[1].vaddr, end = at + m->segs[1].memsz - 24;
    std::string name, klass;
    std::vector<std::string>* table = nullptr;
    for (at = (at + 7) & ~7ull; at < end;) {
        const u64* e = reinterpret_cast<const u64*>(at);
        if (e[1] == 0 && module_at(e[0]) == m && wide_name(e[2], name)) {
            std::string k = name.substr(0, name.find("::STEP_"));
            if (!table || k != klass) table = &s.tables[at], klass = k;
            table->push_back(name);
            at += 24;
        } else {
            table = nullptr;
            at += 8;
        }
    }
    logf("tablas de pasos: %zu", s.tables.size());
    if (!s.tables.empty()) memory_each_cpu_region(scan_region, &s);
}
