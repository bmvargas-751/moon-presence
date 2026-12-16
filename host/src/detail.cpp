// Detalle a distancia (#143) y logos del arranque (#142). BB 1.09, 941f887a…5ae7.
//
// Cada modelo (mapa, objeto, personaje y ropa) tiene tres niveles de detalle. 0x801d42ef0 elige el suyo en cada fotograma por la
// distancia a la cámara, con las distancias de LOD_BANK: en casi todas las filas, de 0 a 1 a 5 m y de 1 a 2 a 20 m. Cambia de
// golpe, sin transición. Además, las piezas del mapa solo piden su textura grande por debajo del nivel 2 (0x801587070): al
// alejarse la sueltan, y al volver se lee otra vez del disco. Las dos cosas se ven como saltos.
// La distancia va multiplicada por un factor de la vista (+0x1A0 de la vista de RendMan). Aquí se divide entre el ajuste mientras
// corre la actualización (0x801d41d60): con 4, los cambios pasan a 20 y 80 m.
#include "cg2.h"
#include "hook.h"

#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace {
constexpr u64 kRendMan = 0x5540298;
Fn o_update, o_level;
u64 g_base;
std::atomic<u32> g_models, g_moves[3][3];  // --lod-log: modelos mirados y cambios de nivel, de uno a otro

// Para saber qué saltos se pueden ver: los de un modelo que ya se miró en la actualización anterior. El resto acaba de aparecer.
std::mutex g_seen_lock;
std::unordered_map<u64, u32> g_seen;   // modelo → última actualización en que se miró
std::unordered_map<u64, u32> g_piece;  // pieza del mapa → su pedido de texturas
std::atomic<u32> g_updates, g_fresh, g_up, g_down;

GUEST u64 h_update(ARGS) {
    g_updates++;
    const u64 man = *reinterpret_cast<u64*>(g_base + kRendMan), view = man ? *reinterpret_cast<u64*>(man + 0x10) : 0;
    float* factor = view ? reinterpret_cast<float*>(view + 0x1A0) : nullptr;
    const float was = factor ? *factor : 0;
    const int times = g_opt.detail;
    if (!factor || times <= 1 || !std::isfinite(was)) return o_update(PASS);
    *factor = was / float(times);
    const u64 r = o_update(PASS);
    *factor = was;
    return r;
}
GUEST u64 h_level(ARGS) {
    int* level = reinterpret_cast<int*>(a0);
    const int from = *level;
    const u64 r = o_level(PASS);
    const int to = *level;
    g_models++;
    const u32 now = g_updates;
    {
        std::lock_guard lock(g_seen_lock);
        u32& last = g_seen[a0];
        const bool fresh = last + 1 != now && last != now;
        last = now;
        if (fresh && from != to) return g_fresh++, r;
    }
    if (from != to && u32(from) < 3 && u32(to) < 3) g_moves[from][to]++;
    return r;
}
// 0x801587070: cada pieza del mapa guarda en +0x188 qué texturas tiene pedidas; el bit 0, las grandes.
GUEST void spy_textures(u64, u64* regs) {
    const u32 want = *reinterpret_cast<u32*>(regs[0] + 0x188);
    std::lock_guard lock(g_seen_lock);
    auto [it, added] = g_piece.try_emplace(regs[0], want);
    if (!added && it->second != want && it->second && want) (want & 1 ? g_up : g_down)++;
    it->second = want;
}
// El título abre los logos una vez (0x80195aae0). Cada uno espera en pantalla MenuMan.LogoDisplayTime (4 s, con 1 s antes de poder
// saltarlo), que 0x801bc3a20 lee una sola vez y guarda aquí. Con 0 puesto antes, el juego los cierra según los abre.
GUEST void spy_logos(u64, u64*) {
    if (!g_opt.skip_logos) return;
    *reinterpret_cast<float*>(g_base + 0x5580F88) = 0;
    *reinterpret_cast<u8*>(g_base + 0x5580F90) = 1;  // «ya leído»
    logf("logos del arranque: sin espera (#142)");
}
}  // namespace

void detail_install() {
    g_base = u64(module_by_id(1)->base);
    o_update = reinterpret_cast<Fn>(hook_function(0x1D41D60, reinterpret_cast<void*>(h_update)));
    if (g_opt.lod_log) {
        o_level = reinterpret_cast<Fn>(hook_function(0x1D42EF0, reinterpret_cast<void*>(h_level)));
        hook_spy(0x1587070, spy_textures, 0);
    }
    hook_spy(0x195AAE0, spy_logos, 0);
}
void detail_report(double frames) {  // con la salud, cada 10 s
    if (!g_opt.lod_log) return;
    u32 m[3][3];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) m[i][k] = g_moves[i][k].exchange(0);
    logf("detalle x%d: %.0f modelos por fotograma; cambios de nivel: 0-1 %u, 1-2 %u, 2-1 %u, 1-0 %u, 0-2 %u, 2-0 %u; recién aparecidos %u; texturas grandes: pedidas %u, soltadas %u", g_opt.detail, g_models.exchange(0) / std::max(frames, 1.0),
         m[0][1], m[1][2], m[2][1], m[1][0], m[0][2], m[2][0], g_fresh.exchange(0), g_up.exchange(0), g_down.exchange(0));
}
