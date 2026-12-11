// Fase 9 (#92): registro de reescrituras y prueba diferencial. Ver rewrite.h.
#include "rewrite.h"

#include "hook.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static std::vector<Rewrite*>& all() {
    static std::vector<Rewrite*> v;  // se llena al arrancar, desde los REWRITE de cada archivo
    return v;
}
Rewrite* rewrite_register(Rewrite* r) { return all().push_back(r), r; }

static std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= s.size()) {
        size_t end = s.find(',', at);
        if (end == std::string::npos) end = s.size();
        if (end > at) out.push_back(s.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

void rw_result(Rewrite& r, bool same, const char* detail) {
    r.calls++;
    if (same) return;
    u64 n = ++r.differ;
    if (n <= 10) logf("reescritura %s: DISTINTA en la llamada %llu%s%s", r.name, (unsigned long long)r.calls.load(),
                      detail ? ": " : "", detail ? detail : "");
}

static u32 ordered(float f) {  // los floats, en un orden en el que los vecinos se llevan 1
    u32 u;
    memcpy(&u, &f, 4);
    return u & 0x80000000u ? 0x80000000u - (u & 0x7FFFFFFFu) : 0x80000000u + u;
}
bool rw_same_floats(const float* a, const float* b, size_t n, u32 ulps) {
    for (size_t i = 0; i < n; i++) {
        if (std::isnan(a[i]) || std::isnan(b[i])) {
            if (std::isnan(a[i]) != std::isnan(b[i])) return false;
            continue;
        }
        if (a[i] == b[i]) continue;  // también +0 y -0
        u32 x = ordered(a[i]), y = ordered(b[i]);
        if ((x > y ? x - y : y - x) > ulps) return false;
    }
    return true;
}

void rewrite_report() {
    for (Rewrite* r : all()) {
        u64 calls = r->calls.load();
        if (!calls && !r->orig) continue;
        u64 ot = r->orig_ticks.load(), mt = r->mine_ticks.load();
        logf("reescritura %s: %llu llamadas comparadas, %llu distintas; ciclos por llamada, original %.0f y propia %.0f", r->name,
             (unsigned long long)calls, (unsigned long long)r->differ.load(), calls ? double(ot) / calls : 0.0,
             calls ? double(mt) / calls : 0.0);
    }
}

void rewrite_install() {
    if (g_opt.rewrite.empty() && g_opt.rewrite_diff.empty()) return;
    int n = 0;
    auto find = [](const std::string& name) -> Rewrite* {
        for (Rewrite* r : all())
            if (name == r->name) return r;
        logf("reescritura %s: no existe (hay %zu)", name.c_str(), all().size());
        return nullptr;
    };
    for (const std::string& name : split(g_opt.rewrite_diff))
        if (Rewrite* r = find(name); r && !r->orig) r->orig = hook_function(r->rva, r->diff), n++, logf("reescritura %s: comparando con la original", r->name);
    for (const std::string& name : split(g_opt.rewrite))
        if (Rewrite* r = find(name); r && !r->orig) r->orig = hook_function(r->rva, r->mine), n++, logf("reescritura %s: en lugar de la original", r->name);
        else if (r) logf("reescritura %s: ya va con --rewrite-diff", r->name);
    if (!g_opt.rewrite_diff.empty() && n)
        std::thread([] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(10));
                rewrite_report();
            }
        }).detach();
}
