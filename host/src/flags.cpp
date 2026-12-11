// --trace-flags (#70): cada indicador de evento que escribe el juego, con quién lo llama, a OUT\flags-seen.tsv. Sirve para los
// que el código calcula en marcha y no se leen a la vista en el binario; tools/flow/flow.py los junta con lo demás.
// 0x8013cfcc0 en BB 1.09 (941f887a…5ae7): (gestor, indicador, estado). Se apunta la primera vez de cada (vuelta, indicador, estado).
#include "cg2.h"
#include "hook.h"

#include <cstdio>
#include <mutex>
#include <unordered_set>

namespace {
std::mutex g_lock;
std::unordered_set<u64> g_seen;
FILE* g_file;
u64 g_base;

GUEST void spy_set(u64, u64* regs) {
    const u64 back = *reinterpret_cast<const u64*>(regs[6]);
    const u64 site = back - g_base + 0x800000000ull;  // la vuelta: flow.py busca la llamada que la precede
    const u32 flag = u32(regs[1]), state = u32(regs[2]) ? 1 : 0;
    const u64 key = (site - 0x800000000ull) << 33 ^ u64(flag) << 1 ^ state;
    std::lock_guard lock(g_lock);
    if (!g_file || !g_seen.insert(key).second) return;
    fprintf(g_file, "%#llx\t%u\t%u\n", static_cast<unsigned long long>(site), flag, state);
    fflush(g_file);
}
}  // namespace

void flags_install() {
    if (!g_opt.trace_flags) return;
    g_base = u64(module_by_id(1)->base);
    g_file = _wfopen((g_opt.out + L"\\flags-seen.tsv").c_str(), L"wb");
    if (!g_file) return complain("--trace-flags: no se puede escribir flags-seen.tsv");
    fputs("# vuelta\tindicador\testado (1 encendido, 0 apagado); BB 1.09 941f887a…5ae7\n", g_file);
    hook_spy(0x13CFCC0, spy_set, 0);
    logf("--trace-flags: los indicadores que escribe el juego, a flags-seen.tsv");
}
