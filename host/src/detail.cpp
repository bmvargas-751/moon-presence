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
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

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
// Dónde sale: distancia de la cámara a la caja del modelo (centro en +0x50, medio tamaño en +0x10) y si está delante.
// La vista lleva la matriz de la cámara desde +0x50: eje de mirada en +0x70 y posición en +0x80.
void appeared(u64 model, u64 view, u32 gap) {
    const float *at = reinterpret_cast<float*>(model + 0x50), *half = reinterpret_cast<float*>(model + 0x10);
    const float *eye = reinterpret_cast<float*>(view + 0x80), *look = reinterpret_cast<float*>(view + 0x70);
    const float d[3] = {at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]};
    const float far_ = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), size = std::sqrt(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]);
    const float front = far_ > 0 ? (d[0] * look[0] + d[1] * look[1] + d[2] * look[2]) / far_ : 1;
    logf("aparece: %llx a %.1f m, radio %.1f, delante %.2f, en %.1f %.1f %.1f, tras %u", (unsigned long long)model, std::max(0.f, far_ - size), size, front, at[0], at[1], at[2], gap);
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
        const u32 last_was = last;
        const bool fresh = last + 1 != now && last != now;
        last = now;
        if (fresh) {
            appeared(a0, a1, last_was ? now - last_was : 0);
            return from != to ? g_fresh++ : 0, r;
        }
    }
    if (from != to && u32(from) < 3 && u32(to) < 3) g_moves[from][to]++;
    return r;
}
// 0x8015934d0 compara los grupos de cada pieza con los del suelo que pisa el jugador y le manda un estado (0x801587ed0): 2, se
// enseña; 1, se carga y sigue oculta, para la zona siguiente; 3, fuera. Al pisar el suelo siguiente, las de 1 salen de golpe.
std::atomic<u32> g_states[4];
GUEST void spy_state(u64, u64* regs) {
    const u32 state = u32(regs[1]);
    if (state < 4) g_states[state]++;
}
// Personajes (#143). Cada suelo tiene dos listas de grupos: los que se cargan (+0x38 de la zona) y los que se ven (+0x18). El reparto
// (0x801915320) cruza la segunda con los del personaje (+0x218) y apunta el resultado en el bit 3 de +0x1E1. Al pisar un suelo que
// carga a uno pero no lo lista como visible, desaparece de golpe aunque esté delante, y además se actualiza 1 de cada 30 fotogramas.
// Con el detalle subido, lo cargado cuenta como visible hasta kShareFar. Esa lista se escribe en cada fotograma.
Fn o_chrs;
struct ChrSeen {
    u32 state;  // estado y, en el bit 8, si se ve
    u32 at;
};
std::unordered_map<u64, ChrSeen> g_chrs;
template <class T> T& at(u64 p, u64 off) { return *reinterpret_cast<T*>(p + off); }
const float* chr_pos(u64 chr) {  // la misma cadena que sigue el juego al ordenarlos por distancia
    u64 p = chr;
    for (u64 off : {0x58, 0x8, 0x3B0, 0x68})
        if (!(p = at<u64>(p, off))) return nullptr;
    return reinterpret_cast<const float*>(p + 0x1E0);
}
// 0x8019172b0 corre dentro del reparto, justo antes de usar la lista de los que se ven; más pronto no sirve: se vuelve a escribir.
// Solo hasta kShareFar: a quien está cargado y más cerca se le suman los grupos visibles del suelo mientras dura el reparto, y
// 0x80191c7c0, que ordena el resultado y solo se usa ahí, se los quita. Sale a kShareFar y se oculta a kShareOut, para que no parpadee en el límite.
constexpr float kShareFar = 60, kShareOut = 65;
struct Shared {
    u64 chr, groups[4];
};
std::vector<Shared> g_shared;
std::unordered_set<u64> g_near;
GUEST void spy_share(u64, u64* regs) {
    const u64 man = regs[0], player = at<u64>(man, 0x60);
    const float* me = player ? chr_pos(player) : nullptr;
    g_shared.clear();
    if (!me) return;
    std::unordered_set<u64> near_;
    for (int m = 0; m < at<int>(man, 0x278); m++) {
        const u64 list = at<u64>(man, 0x280 + m * 0x18), zone = at<u64>(man, 0x290 + m * 0x18);
        if (!list || !zone) continue;
        for (int i = 0; i < at<int>(list, 0); i++) {
            const u64 chr = at<u64>(at<u64>(list, 8), i * 0x38);
            if (!chr || chr == player) continue;
            Shared was{chr, {}};
            u64 seen = 0, loaded = 0;
            for (int k = 0; k < 4; k++) {
                was.groups[k] = at<u64>(chr, 0x218 + k * 8);
                seen |= was.groups[k] & at<u64>(zone, 0x18 + k * 8), loaded |= was.groups[k] & at<u64>(zone, 0x38 + k * 8);
            }
            const float* p = loaded ? chr_pos(chr) : nullptr;
            if (!p) continue;
            const float d[3] = {p[0] - me[0], p[1] - me[1], p[2] - me[2]}, limit = g_near.count(chr) ? kShareOut : kShareFar;
            if (!(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < limit * limit)) continue;
            near_.insert(chr);
            if (seen) continue;
            g_shared.push_back(was);
            for (int k = 0; k < 4; k++) at<u64>(chr, 0x218 + k * 8) |= at<u64>(zone, 0x18 + k * 8);
        }
    }
    g_near.swap(near_);
}
GUEST void spy_unshare(u64, u64*) {
    for (const Shared& s : g_shared)
        for (int k = 0; k < 4; k++) at<u64>(s.chr, 0x218 + k * 8) = s.groups[k];
    g_shared.clear();
}
GUEST u64 h_chrs(ARGS) {
    const u64 r = o_chrs(PASS);
    static u32 ticks;
    ticks++;
    const u64 player = at<u64>(a0, 0x60);
    const float* me = player ? chr_pos(player) : nullptr;
    if (!me) return r;
    static u32 zones[0x30][8];
    for (int m = 0; m < at<int>(a0, 0x278); m++) {
        const u64 list = at<u64>(a0, 0x280 + m * 0x18), zone = at<u64>(a0, 0x290 + m * 0x18);
        if (!list || !zone) continue;
        u32* zone_was = zones[std::min(m, 0x2F)];
        if (memcmp(zone_was, reinterpret_cast<void*>(zone + 0x18), 32)) {
            memcpy(zone_was, reinterpret_cast<void*>(zone + 0x18), 32);
            char text[160];
            int n = 0;
            for (u64 off : {0x18, 0x38, 0x58, 0x78, 0x98})
                n += snprintf(text + n, sizeof text - n, " +%02llx", (unsigned long long)off), n += snprintf(text + n, sizeof text - n, " %08x.%08x.%08x", at<u32>(zone, off), at<u32>(zone, off + 4), at<u32>(zone, off + 12));
            logf("zona (mapa %d):%s en %.2f %.2f %.2f", m, text, me[0], me[1], me[2]);
        }
        for (int i = 0; i < at<int>(list, 0); i++) {
            const u64 chr = at<u64>(at<u64>(list, 8), i * 0x38);
            if (!chr || chr == player) continue;
            const u32 now = at<u32>(at<u64>(chr, 0x18), 0x14) | (at<u8>(chr, 0x1E1) & 8 ? 0x100 : 0);
            auto [it, added] = g_chrs.try_emplace(chr, ChrSeen{now, ticks});
            if (added || it->second.state == now) continue;
            const float* p = chr_pos(chr);
            const float d[3] = {p ? p[0] - me[0] : 0, p ? p[1] - me[1] : 0, p ? p[2] - me[2] : 0};
            logf("personaje %llx (mapa %d, n.º %d): %03x -> %03x, nivel %d, a %.1f m, grupos %08x %08x %08x %08x, en %.1f %.1f %.1f, tras %u", (unsigned long long)chr, m, i, it->second.state, now, at<int>(chr, 0xE4),
                 std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), at<u32>(chr, 0x218), at<u32>(chr, 0x21C), at<u32>(chr, 0x220), at<u32>(chr, 0x224), p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0, ticks - it->second.at);
            it->second = {now, ticks};
        }
    }
    return r;
}
// Efectos del mapa (#143). WorldSfxMan (0x553B178) guarda por bloque los grupos cargados (+0x18, puestos por 0x8019e8190) y los
// visibles (+0x38, puestos en cada fotograma por 0x80154a0a0). 0x8015c3290 oculta cualquier efecto cargado cuyo grupo no esté en los
// visibles del suelo actual, aunque esté delante del jugador (como la niebla del patio de la Clínica de Iosefka al cruzar la verja).
// Con el detalle subido, los efectos cargados y a menos de kShareFar siguen visibles (salen a kShareOut).
constexpr u64 kChrMan = 0x553E878;
Fn o_sfx, o_sfx_one;
u64 g_sfx_man;
const float* g_sfx_me;
std::unordered_set<u64> g_sfx_near, g_sfx_near_next;
const float* sfx_pos(u64 man, u64 sfx, int* id_out = nullptr) {
    const u32 f0 = at<u32>(sfx, 0x20), f1 = at<u32>(sfx, 0x24);
    const u32 blk = (f0 >> 20) & 0xFF, type = f1 & 0xF, idx = (f1 >> 4) & 0xFFFF;
    if (type != 2 && type != 0xD) return nullptr;
    const u64 info = man ? at<u64>(man, 8) : 0;
    if (!info || int(blk) >= at<int>(info, 0x18)) return nullptr;
    const u64 blocks = at<u64>(info, 0x20);
    const u64 msb = blocks ? at<u64>(blocks + u64(blk) * 0xA0, 0x38) : 0;
    if (!msb || int(idx) >= at<int>(msb, 0x128 + u64(type) * 0x10)) return nullptr;
    const u64 list = at<u64>(msb, 0x130 + u64(type) * 0x10);
    const u64 entry = list ? at<u64>(list, u64(idx) * 8) : 0;
    const u64 hdr = entry ? at<u64>(entry, 0x18) : 0;
    if (!hdr) return nullptr;
    if (id_out) {
        const u64 data = at<u64>(entry, 0x20);
        *id_out = data ? at<int>(data, 0) : -1;
    }
    const int pt_i = at<int>(hdr, 4);
    const u64 pts = at<u64>(msb, 0x80);
    if (!pts || pt_i < 0 || pt_i >= at<int>(pts, 4) - 1) return nullptr;
    const u64 pt = at<u64>(pts, 0x10 + u64(pt_i) * 8);
    return pt ? reinterpret_cast<const float*>(pt + 0x14) : nullptr;
}
GUEST u64 h_sfx(ARGS) {
    g_sfx_man = a0;
    const u64 chr_man = *reinterpret_cast<u64*>(g_base + kChrMan);
    const u64 player = chr_man ? at<u64>(chr_man, 0x60) : 0;
    g_sfx_me = player ? chr_pos(player) : nullptr;
    g_sfx_near_next.clear();
    const u64 r = o_sfx(PASS);
    g_sfx_near.swap(g_sfx_near_next);
    g_sfx_me = nullptr;
    return r;
}
GUEST u64 h_sfx_one(ARGS) {
    const u32 f1 = at<u32>(a0, 0x24);
    const u64 orig_draw = a2;
    if (g_opt.detail > 1 && g_sfx_me && (f1 & 0x08000000)) {
        u64 loaded = 0, seen = 0;
        for (int k = 0; k < 4; k++) {
            const u64 g = at<u64>(a0, k * 8);
            loaded |= g & at<u64>(a1, k * 8), seen |= g & at<u64>(a2, k * 8);
        }
        if (loaded) {
            if (const float* p = sfx_pos(g_sfx_man, a0)) {
                const float d[3] = {p[0] - g_sfx_me[0], p[1] - g_sfx_me[1], p[2] - g_sfx_me[2]};
                const float limit = g_sfx_near.count(a0) ? kShareOut : kShareFar;
                if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < limit * limit) {
                    g_sfx_near_next.insert(a0);
                    if (!seen) a2 = a1;
                }
            }
        }
    }
    const u32 was = (f1 >> 25) & 3;
    const u64 r = o_sfx_one(PASS);
    if (g_opt.lod_log) {
        const u32 now = (at<u32>(a0, 0x24) >> 25) & 3;
        if (was != now) {
            int sfx_id = -1;
            const float* p = sfx_pos(g_sfx_man, a0, &sfx_id);
            const float d[3] = {p && g_sfx_me ? p[0] - g_sfx_me[0] : 0, p && g_sfx_me ? p[1] - g_sfx_me[1] : 0, p && g_sfx_me ? p[2] - g_sfx_me[2] : 0};
            logf("sfx %llx (id %d): %u -> %u, a %.1f m, grupos %08x.%08x, carga %08x.%08x, ve %08x.%08x, en %.1f %.1f %.1f", (unsigned long long)a0, sfx_id, was, now,
                 std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), at<u32>(a0, 0), at<u32>(a0, 4), at<u32>(a1, 0), at<u32>(a1, 4), at<u32>(orig_draw, 0), at<u32>(orig_draw, 4), p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0);
        }
    }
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
// #143: luces que faltan un fotograma. Medido con la antorcha del personaje (tipo 0x6a, radio ~5,2 m), en la copia de la partida
// del usuario: al andar, una vez por pasada, el recorrido de la escena no la visita (ni se llama a su método 0x802249560), aunque
// el objeto es el mismo antes y después; el fotograma sale sin su luz y la sala se ve oscura. Rodeo: en 0x8022a0a30, antes de
// ordenar la lista de luces que se manda a dibujar ([rbp-0xc08], cuántas en [rbp-0xc00], 0x8022a5c0f), la que estaba en el
// fotograma anterior y ahora no (mismo tipo, a menos de 1 m en el mundo, +0x80) se repite una vez con lo que tenía. El juego
// vuelve a leer la lista y el número de la pila después, así que basta con darle una lista propia, sin escribir en su memoria.
struct alignas(16) LightCopy {
    u8 b[0xC0];  // lo que reserva 0x802249560 para cada luz puntual (0x800ea0610: tipo 0x65, o 0x6a si +0xac de la luz vale 1).
                 // Las demás (con sombra, focos…) son más grandes y llevan punteros a datos del fotograma: no se copian.
    const float* f() const { return reinterpret_cast<const float*>(b); }
    u32 type() const { return reinterpret_cast<const u32*>(b)[5]; }
};
std::atomic<u32> g_held, g_lights_seen;
GUEST void hold_lights(u64, u64* regs) {
    constexpr int kRing = 8;  // las listas se dibujan uno o dos fotogramas después: las propias duran 8
    struct Frame {
        std::vector<u64> list;
        std::vector<LightCopy> copies;
    };
    static Frame ring[kRing];
    static u32 at;
    static std::vector<LightCopy> was;
    static std::vector<bool> was_held;
    static std::mutex lock_;
    std::lock_guard hold(lock_);
    const u64 rbp = *reinterpret_cast<u64*>(regs[6] - 8);  // el del juego, guardado justo debajo del rsp de entrada
    u64*& list = *reinterpret_cast<u64**>(rbp - 0xC08);
    u32& n = *reinterpret_cast<u32*>(rbp - 0xC00);
    auto point = [](u64 p) { const u32 t = reinterpret_cast<const u32*>(p)[5]; return t == 0x65 || t == 0x6A; };
    std::vector<LightCopy> now(n);
    for (u32 i = 0; i < n; i++)
        if (point(list[i])) memcpy(now[i].b, reinterpret_cast<const void*>(list[i]), sizeof(LightCopy));
        else memset(now[i].b, 0, sizeof(LightCopy));  // tipo 0: no se empareja ni se repite
    g_lights_seen += n;
    Frame& fr = ring[at++ % kRing];
    fr.copies.clear();
    std::vector<bool> used(n);
    for (size_t k = 0; k < was.size(); k++) {
        if (was_held[k] || !was[k].type()) continue;  // solo un fotograma, y solo las puntuales
        const float* d = was[k].f();
        bool kept = false;
        for (u32 i = 0; i < n && !kept; i++) {
            const float* e = now[i].f();
            const float x = d[32] - e[32], y = d[33] - e[33], z = d[34] - e[34];
            if (!used[i] && now[i].type() == was[k].type() && x * x + y * y + z * z < 1) kept = used[i] = true;
        }
        if (!kept) fr.copies.push_back(was[k]);
    }
    std::vector<bool> held(n, false);
    if (!fr.copies.empty()) {
        fr.list.assign(list, list + n);
        for (const LightCopy& c : fr.copies) fr.list.push_back(u64(c.b)), now.push_back(c), held.push_back(true);
        g_held += u32(fr.copies.size());
        list = fr.list.data(), n = u32(fr.list.size());
    }
    was.swap(now), was_held.swap(held);
}
}  // namespace

void detail_install() {
    g_base = u64(module_by_id(1)->base);
    o_update = reinterpret_cast<Fn>(hook_function(0x1D41D60, reinterpret_cast<void*>(h_update)));
    if (g_opt.detail > 1) hook_spy(0x19172B0, spy_share, 0), hook_spy(0x191C7C0, spy_unshare, 0);
    if (g_opt.detail > 1 || g_opt.lod_log) {
        o_sfx = reinterpret_cast<Fn>(hook_function(0x15C5B60, reinterpret_cast<void*>(h_sfx)));
        o_sfx_one = reinterpret_cast<Fn>(hook_function(0x15C3290, reinterpret_cast<void*>(h_sfx_one)));
    }
    if (g_opt.lod_log) {
        o_chrs = reinterpret_cast<Fn>(hook_function(0x19192A0, reinterpret_cast<void*>(h_chrs)));
        o_level = reinterpret_cast<Fn>(hook_function(0x1D42EF0, reinterpret_cast<void*>(h_level)));
        hook_spy(0x1587070, spy_textures, 0);
        hook_spy(0x1587ED0, spy_state, 0);
    }
    hook_spy(0x195AAE0, spy_logos, 0);
    if (g_opt.light_hold) hook_spy(0x22A5C0F, hold_lights, 0);
}
void detail_report(double frames) {  // con la salud, cada 10 s
    if (g_opt.light_hold) {
        const u32 held = g_held.exchange(0), seen = g_lights_seen.exchange(0);
        logf("luces diferidas (#143): %.1f por fotograma; %u repetidas un fotograma", seen / std::max(frames, 1.0), held);
    }
    if (!g_opt.lod_log) return;
    u32 m[3][3];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) m[i][k] = g_moves[i][k].exchange(0);
    logf("detalle x%d: %.0f modelos por fotograma; cambios de nivel: 0-1 %u, 1-2 %u, 2-1 %u, 1-0 %u, 0-2 %u, 2-0 %u; recién aparecidos %u; texturas grandes: pedidas %u, soltadas %u", g_opt.detail, g_models.exchange(0) / std::max(frames, 1.0),
         m[0][1], m[1][2], m[2][1], m[1][0], m[0][2], m[2][0], g_fresh.exchange(0), g_up.exchange(0), g_down.exchange(0));
    logf("piezas del mapa: enseñadas %u, cargadas y ocultas %u, fuera %u", g_states[2].exchange(0), g_states[1].exchange(0), g_states[3].exchange(0));
}
