// Título, menús e interfaz: Scaleform dibuja directo con Gnm, sin pasar por CoreGraphics2. Se apunta el estado que
// fija en su contexto de Gnm y, en cada dibujo, se repite en D3D11. Shaders: los 300 del eboot, traducidos
// (tools/shaders/embedded.py). Direcciones del eboot 1.09.
#include "cg2.h"
#include "hook.h"

#include <algorithm>
#include <array>
#include <map>
#include <tuple>
#include <utility>

static u64 g_hal;                // Scaleform::Render::PS4::HAL; su contexto de Gnm está en +0x2ca30
static ID3D11DeviceContext* s;   // diferido
static bool g_recorded, g_after_yebis;
static u32 g_drawn, g_lost;

struct Sharp4 { u32 w[4]; };
struct Sharp8 { u32 w[8]; };
static struct {
    u32 rt[16], depth[16];       // Gnm::RenderTarget y DepthRenderTarget
    i32 view[4] = {0, 0, g_opt.width, g_opt.height};
    u32 blend, mask = 15, stencil, depth_control, stencil_op, instances = 1;
    u64 vs, ps, indices;
    Sharp4 vb[8], cb[2][4], samplers[4];
    Sharp8 tex[4];
} g;

static bool mine(u64 gnm) { return g_hal && gnm == *PTR(u64, g_hal + 0x2CA30); }
#define GNM(name) static Fn o_##name; static GUEST u64 h_##name(ARGS)
#define LCUE(name) GNM(name)  // el primer argumento es contexto + 0x2c8
GNM(set_target) { if (mine(a0) && !u32(a1)) a2 ? void(memcpy(g.rt, PTR(void, a2), 64)) : void(memset(g.rt, 0, 64)); return o_set_target(PASS); }
GNM(set_depth_target) { if (mine(a0)) a1 ? void(memcpy(g.depth, PTR(void, a1), 64)) : void(memset(g.depth, 0, 64)); return o_set_depth_target(PASS); }
GNM(set_blend) { if (mine(a0) && !u32(a1)) g.blend = u32(a2); return o_set_blend(PASS); }
GNM(set_mask) { if (mine(a0)) g.mask = u32(a1); return o_set_mask(PASS); }
GNM(set_stencil) { if (mine(a0)) g.stencil = u32(a1); return o_set_stencil(PASS); }
GNM(set_depth_control) { if (mine(a0)) g.depth_control = u32(a1); return o_set_depth_control(PASS); }
GNM(set_stencil_op) { if (mine(a0)) g.stencil_op = u32(a1); return o_set_stencil_op(PASS); }
GNM(set_instances) { if (mine(a0)) g.instances = std::max(1u, u32(a1)); return o_set_instances(PASS); }
GNM(set_index_base) { if (mine(a0)) g.indices = a1; return o_set_index_base(PASS); }
LCUE(set_vs) { if (mine(a0 - 0x2C8)) g.vs = a1; return o_set_vs(PASS); }
LCUE(set_ps) { if (mine(a0 - 0x2C8)) g.ps = a1; return o_set_ps(PASS); }
template <class T, size_t N> static void keep(T (&to)[N], u64 first, u64 n, u64 from) {
    for (u32 i = 0; i < u32(n); i++)
        if (u32(first) + i < N) to[u32(first) + i] = PTR(T, from)[i];
        else complain("Scaleform: ranura %u fuera de sitio", u32(first) + i);
}
// Etapas de Gnm: 1 = PS, 2 = VS.
LCUE(set_constants) { if (mine(a0 - 0x2C8) && u32(a1) - 1 < 2) keep(g.cb[u32(a1) - 1], a2, a3, a4); return o_set_constants(PASS); }
LCUE(set_vertices) { if (mine(a0 - 0x2C8)) keep(g.vb, a2, a3, a4); return o_set_vertices(PASS); }
LCUE(set_textures) { if (mine(a0 - 0x2C8) && u32(a1) == 1) keep(g.tex, a2, a3, a4); return o_set_textures(PASS); }
LCUE(set_samplers) { if (mine(a0 - 0x2C8) && u32(a1) == 1) keep(g.samplers, a2, a3, a4); return o_set_samplers(PASS); }
static GUEST void (*o_set_view)(float, float, u64, i32, i32, i32, i32);
static GUEST void h_set_view(float scale, float offset, u64 gnm, i32 l, i32 t, i32 r, i32 b) {
    if (mine(gnm)) g.view[0] = l, g.view[1] = t, g.view[2] = r, g.view[3] = b;
    o_set_view(scale, offset, gnm, l, t, r, b);
}

// ---- Objetos de D3D11, por contenido.
template <class K, class V, class Make> static V& cached(std::map<K, V>& m, const K& k, Make make) {
    auto it = m.find(k);
    if (it == m.end()) it = m.emplace(k, make()).first;
    return it->second;
}
struct Program {
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    const std::vector<u8>* code = nullptr;
    struct Input { std::string name; u32 index; };
    std::vector<Input> inputs;  // la entrada k lee la ranura de vértices k
};
static Program& program(u64 shader, bool vertex) {  // Gnmx::VsShader / PsShader: tamaño en +0, dirección del código en +8
    static std::map<u64, Program> all;
    const u32* w = PTR(const u32, shader);
    u64 code = (w[2] | u64(w[3] & 0xFF) << 32) << 8;
    return cached(all, code, [&] {
        Program p;
        p.code = translated(code, (w[0] & 0x7FFFFF) + 64);
        if (!p.code) return complain("Scaleform: shader de %s sin traducir (%u bytes)", vertex ? "vértices" : "píxeles", w[0] & 0x7FFFFF), p;
        const u8* d = p.code->data();
        HRESULT hr = vertex ? g_dev->CreateVertexShader(d, p.code->size(), nullptr, &p.vs) : g_dev->CreatePixelShader(d, p.code->size(), nullptr, &p.ps);
        if (FAILED(hr)) complain("Scaleform: shader %08lx", hr);
        check_shader(vertex ? static_cast<IUnknown*>(p.vs) : p.ps, p.code);
        auto at = [&](u32 o) { u32 v; memcpy(&v, d + o, 4); return v; };
        for (u32 i = 0; vertex && i < at(28); i++) {
            u32 c = at(32 + 4 * i);
            if (memcmp(d + c, "ISGN", 4)) continue;
            for (u32 k = 0; k < at(c + 8); k++)
                if (u32 e = c + 16 + 24 * k; !at(e + 8)) p.inputs.push_back({reinterpret_cast<const char*>(d + c + 8 + at(e)), at(e + 4)});
        }
        return p;
    });
}
static DXGI_FORMAT vertex_format(u32 w3) {  // formato de datos y de número de un V#
    static const struct { u8 data; DXGI_FORMAT f[8]; } table[] = {  // unorm, snorm, uscaled, sscaled, uint, sint, -, float
        {1, {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_SNORM, {}, {}, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT, {}, {}}},
        {2, {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_SNORM, {}, {}, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT, {}, DXGI_FORMAT_R16_FLOAT}},
        {3, {DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_SNORM, {}, {}, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_SINT, {}, {}}},
        {4, {{}, {}, {}, {}, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT, {}, DXGI_FORMAT_R32_FLOAT}},
        {5, {DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_SNORM, {}, {}, DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R16G16_SINT, {}, DXGI_FORMAT_R16G16_FLOAT}},
        {10, {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_SNORM, {}, {}, DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_SINT, {}, {}}},
        {11, {{}, {}, {}, {}, DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32_SINT, {}, DXGI_FORMAT_R32G32_FLOAT}},
        {12, {DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_SNORM, {}, {}, DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R16G16B16A16_SINT, {}, DXGI_FORMAT_R16G16B16A16_FLOAT}},
        {13, {{}, {}, {}, {}, DXGI_FORMAT_R32G32B32_UINT, DXGI_FORMAT_R32G32B32_SINT, {}, DXGI_FORMAT_R32G32B32_FLOAT}},
        {14, {{}, {}, {}, {}, DXGI_FORMAT_R32G32B32A32_UINT, DXGI_FORMAT_R32G32B32A32_SINT, {}, DXGI_FORMAT_R32G32B32A32_FLOAT}},
    };
    u32 data = w3 >> 15 & 15, num = w3 >> 12 & 7;
    for (auto& t : table) if (t.data == data && t.f[num]) return t.f[num];
    complain("Scaleform: vértices en formato %u/%u", data, num);
    return DXGI_FORMAT_UNKNOWN;
}

// Memoria que el juego acaba de escribir, al búfer que toque.
struct Ring {
    UINT bind;
    ID3D11Buffer* b = nullptr;
    u32 size = 0, at = 0;
    u32 add(const void* src, u32 n) {
        if (!b || at + n > size) {
            if (n > size) {
                if (b) b->Release();
                size = std::max(n * 2, 4u << 20), b = nullptr;
                D3D11_BUFFER_DESC d{size, D3D11_USAGE_DYNAMIC, bind, D3D11_CPU_ACCESS_WRITE, 0, 0};
                if (FAILED(g_dev->CreateBuffer(&d, nullptr, &b))) return complain("Scaleform: búfer de %u bytes", size), size = 0;
            }
            at = 0;
        }
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(s->Map(b, 0, at && !fresh ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m))) return complain("Scaleform: Map"), 0;
        if (fresh) at = 0, fresh = false;
        memcpy(static_cast<u8*>(m.pData) + at, src, n), s->Unmap(b, 0);
        return std::exchange(at, (at + n + 255) & ~255u);
    }
    bool fresh = true;  // un contexto diferido empieza cada lista con DISCARD
};
static Ring g_vertices{D3D11_BIND_VERTEX_BUFFER}, g_indices{D3D11_BIND_INDEX_BUFFER};
static ID3D11Buffer* g_constants[2][4];

static u64 base_of(const u32* t) { return (t[0] | u64(t[1] & 0x3F) << 32) << 8; }
static DXGI_FORMAT texture_format(const u32* t) {
    u32 data = t[1] >> 20 & 63, num = t[1] >> 26 & 15, swizzle = t[3] & 0xFFF;
    bool srgb = num == 9;
    switch (data) {
    case 1: return (swizzle >> 9 & 7) == 4 ? DXGI_FORMAT_A8_UNORM : DXGI_FORMAT_R8_UNORM;
    case 3: return DXGI_FORMAT_R8G8_UNORM;
    case 10: {
        bool bgra = (swizzle & 7) == 6;
        return bgra ? srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM : srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    case 12: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case 35: return srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
    case 36: return srgb ? DXGI_FORMAT_BC2_UNORM_SRGB : DXGI_FORMAT_BC2_UNORM;
    case 37: return srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
    case 38: return DXGI_FORMAT_BC4_UNORM;
    case 39: return DXGI_FORMAT_BC5_UNORM;
    case 41: return srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
    }
    complain("Scaleform: textura en formato %u/%u, canales %03x", data, num, swizzle);
    return DXGI_FORMAT_UNKNOWN;
}
// Destinos: los del motor (pantalla) o los que se crea Scaleform para filtros y máscaras.
struct Target {
    ID3D11Texture2D* tex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    u64 engine = 0;
};
static std::map<std::tuple<u64, u32, u32>, Target> g_targets;
static Target& target(u64 base, u32 width, u32 height, bool depth) {
    Twin* e = texture_at(base, width, height);
    Target& t = g_targets[{base | depth, width, height}];
    if (t.tex && t.engine == (e ? e->guest : 0) && (!e || e->obj == t.tex)) return t;
    for (IUnknown* o : {static_cast<IUnknown*>(t.tex), static_cast<IUnknown*>(t.rtv), static_cast<IUnknown*>(t.dsv)}) if (o) o->Release();
    t = {};
    D3D11_TEXTURE2D_DESC d{width, height, 1, 1, depth ? DXGI_FORMAT_R24G8_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, UINT(depth ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE), 0, 0};
    if (e) t.tex = static_cast<ID3D11Texture2D*>(e->obj), t.tex->AddRef(), t.engine = e->guest, d = e->tex;
    else if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &t.tex))) return complain("Scaleform: destino de %ux%u", width, height), t;
    HRESULT hr;
    if (depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC v{};
        v.Format = e ? depth_view(d.Format, false) : DXGI_FORMAT_D24_UNORM_S8_UINT, v.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        hr = g_dev->CreateDepthStencilView(t.tex, &v, &t.dsv);
    } else {
        D3D11_RENDER_TARGET_VIEW_DESC v{};
        v.Format = d.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM : d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : d.Format;
        v.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        hr = g_dev->CreateRenderTargetView(t.tex, &v, &t.rtv);
    }
    logf("Scaleform: %s %ux%u en %llx, %s, formato %u: %08lx", depth ? "profundidad" : "destino", width, height, base, e ? "del motor" : "propio", d.Format, hr);
    return t;
}
// Texturas: las del motor, un destino propio o memoria que escribe Scaleform (letras), que se sube si ha cambiado.
struct Image {
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    const void* from = nullptr;  // textura de D3D11 de la que es vista
    u64 hash = 0;
    u32 frame = 0;
    u8 icon = 0;                 // icono de botón KG_* (icons.cpp); 0 si no lo es
    bool xbox = false;           // modo de iconos con que se resolvió en este fotograma
};
static u32 g_frame;
static u64 hash_of(const u8* p, size_t n) {
    u64 h = n;
    for (size_t i = 0; i + 8 <= n; i += 8) { u64 v; memcpy(&v, p + i, 8); h = (h ^ v) * 0x9E3779B97F4A7C15; h ^= h >> 29; }
    return h;
}
static std::map<std::array<u32, 8>, Image> g_images;
// La vista de una textura del motor la mantiene viva aunque el juego ya la haya destruido: la que lleva 600 fotogramas sin
// dibujarse se suelta, y si vuelve se crea otra (#16). Lo propio (tex, las letras) se queda: rehacerlo es subirlo entero.
static void release_unused_views() {
    static u32 swept;
    if (g_frame - swept < 300) return;
    swept = g_frame;
    for (auto it = g_images.begin(); it != g_images.end();)
        if (Image& i = it->second; !i.tex && g_frame - i.frame > 600) {
            if (i.srv) i.srv->Release();
            it = g_images.erase(it);
        } else ++it;
}
static ID3D11ShaderResourceView* image(const Sharp8& t) {
    u64 base = base_of(t.w);
    if (!base) return nullptr;
    std::array<u32, 8> key;
    memcpy(key.data(), t.w, 32);
    Image& i = g_images[key];
    bool want_xbox = icons_use_xbox();
    if (i.frame == g_frame && i.xbox == want_xbox) {
        if (i.icon && want_xbox) {
            DXGI_FORMAT f = texture_format(t.w);
            bool srgb = f == DXGI_FORMAT_BC7_UNORM_SRGB || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            if (ID3D11ShaderResourceView* x = icon_xbox_srv(i.icon, srgb)) return x;
        }
        if (i.srv) return i.srv;
    }
    i.frame = g_frame;
    i.xbox = want_xbox;
    i.icon = 0;
    u32 width = (t.w[2] & 0x3FFF) + 1, height = (t.w[2] >> 14 & 0x3FFF) + 1, mips = (t.w[3] >> 16 & 15) + 1, tiling = t.w[3] >> 20 & 31;
    DXGI_FORMAT f = texture_format(t.w);
    if (!f) return nullptr;
    ID3D11Texture2D* from = nullptr;
    auto it = g_targets.find({base, width, height});
    if (it != g_targets.end()) from = it->second.tex;
    else if (!i.tex) if (Twin* e = texture_at(base, width, height)) {
        from = static_cast<ID3D11Texture2D*>(e->obj);
        if (e->icon) {
            i.icon = e->icon;
            if (want_xbox) {
                bool srgb = f == DXGI_FORMAT_BC7_UNORM_SRGB || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
                if (ID3D11ShaderResourceView* x = icon_xbox_srv(e->icon, srgb)) return x;
            }
        }
    }
    auto view = [&](ID3D11Texture2D* tex) {
        if (i.srv && i.from == tex) return;
        if (i.srv) i.srv->Release(), i.srv = nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = f, v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, v.Texture2D.MipLevels = UINT(-1);
        HRESULT hr = g_dev->CreateShaderResourceView(tex, &v, &i.srv);
        i.from = tex;
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        if (FAILED(hr)) complain("Scaleform: vista en formato %u de una textura en formato %u: %08lx", f, d.Format, hr);
    };
    if (from) return view(from), i.srv;
    // Memoria de Scaleform.
    D3D11_TEXTURE2D_DESC d{width, height, mips, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    u32 pitch = (t.w[4] >> 13 & 0x3FFF) + 1;
    bool block = f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM;
    u32 bytes = f == DXGI_FORMAT_R8_UNORM || f == DXGI_FORMAT_A8_UNORM ? 1 : f == DXGI_FORMAT_R8G8_UNORM ? 2 : 4;
    if (tiling != 8 || block || f >= DXGI_FORMAT_BC6H_TYPELESS) return complain("Scaleform: textura propia %ux%u formato %u modo %u sin leer", width, height, f, tiling), nullptr;
    const u8* src = PTR(const u8, base);
    u64 h = hash_of(src, size_t(pitch) * height * bytes);
    if (i.tex && h == i.hash) return i.srv;
    i.hash = h;
    d.MipLevels = 1;
    if (!i.tex) {
        if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &i.tex))) return complain("Scaleform: textura %ux%u formato %u", width, height, f), nullptr;
        logf("Scaleform: textura propia %ux%u en %llx, formato %u, %u niveles, paso %u", width, height, base, f, mips, pitch);
        view(i.tex);
    }
    s->UpdateSubresource(i.tex, 0, nullptr, src, pitch * bytes, 0);
    return i.srv;
}
static ID3D11SamplerState* sampler(const Sharp4& q) {
    static std::map<u64, ID3D11SamplerState*> all;
    return cached(all, (u64(q.w[2]) << 32) | (q.w[0] & 0xFFF), [&] {
        auto wrap = [](u32 c) { return c == 0 ? D3D11_TEXTURE_ADDRESS_WRAP : c == 1 ? D3D11_TEXTURE_ADDRESS_MIRROR : D3D11_TEXTURE_ADDRESS_CLAMP; };
        bool mag = q.w[2] >> 20 & 1, min = q.w[2] >> 22 & 1, mip = (q.w[2] >> 26 & 3) == 2;
        D3D11_SAMPLER_DESC d{D3D11_FILTER(min << 4 | mag << 2 | int(mip)), wrap(q.w[0] & 7), wrap(q.w[0] >> 3 & 7), wrap(q.w[0] >> 6 & 7), 0, 1, D3D11_COMPARISON_NEVER, {}, 0, (q.w[2] >> 26 & 3) ? D3D11_FLOAT32_MAX : 0};
        ID3D11SamplerState* o = nullptr;
        g_dev->CreateSamplerState(&d, &o);
        return o;
    });
}
static ID3D11BlendState* blend() {
    static std::map<u64, ID3D11BlendState*> all;
    return cached(all, u64(g.mask & 15) << 32 | g.blend, [&] {
        auto factor = [](u32 f, bool alpha) {
            static const D3D11_BLEND color[] = {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
                D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_SRC_ALPHA_SAT, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_INV_BLEND_FACTOR,
                D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA};
            D3D11_BLEND b = f < 19 ? color[f] : D3D11_BLEND_ONE;
            if (!alpha) return b;
            switch (b) {  // D3D11 no admite factores de color en el alfa
            case D3D11_BLEND_SRC_COLOR: return D3D11_BLEND_SRC_ALPHA;
            case D3D11_BLEND_INV_SRC_COLOR: return D3D11_BLEND_INV_SRC_ALPHA;
            case D3D11_BLEND_DEST_COLOR: return D3D11_BLEND_DEST_ALPHA;
            case D3D11_BLEND_INV_DEST_COLOR: return D3D11_BLEND_INV_DEST_ALPHA;
            case D3D11_BLEND_SRC1_COLOR: return D3D11_BLEND_SRC1_ALPHA;
            case D3D11_BLEND_INV_SRC1_COLOR: return D3D11_BLEND_INV_SRC1_ALPHA;
            default: return b;
            }
        };
        static const D3D11_BLEND_OP op[8] = {D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT, D3D11_BLEND_OP_MIN, D3D11_BLEND_OP_MAX, D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_ADD};
        u32 c = g.blend, a = c >> 29 & 1 ? c >> 16 : c;
        D3D11_BLEND_DESC d{};
        d.RenderTarget[0] = {BOOL(c >> 30 & 1), factor(c & 31, false), factor(c >> 8 & 31, false), op[c >> 5 & 7], factor(a & 31, true), factor(a >> 8 & 31, true), op[a >> 5 & 7], u8(g.mask & 15)};
        ID3D11BlendState* o = nullptr;
        if (HRESULT hr = g_dev->CreateBlendState(&d, &o); FAILED(hr)) complain("Scaleform: mezcla %08x: %08lx", c, hr);
        return o;
    });
}
static ID3D11DepthStencilState* depth() {
    static std::map<std::array<u32, 3>, ID3D11DepthStencilState*> all;
    return cached(all, std::array<u32, 3>{g.depth_control, g.stencil_op, g.stencil >> 8 & 0xFFFF}, [&] {
        auto op = [](u32 o) {
            static const D3D11_STENCIL_OP t[16] = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_ZERO, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR_SAT, D3D11_STENCIL_OP_DECR_SAT,
                D3D11_STENCIL_OP_INVERT, D3D11_STENCIL_OP_INCR, D3D11_STENCIL_OP_DECR, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP};
            return t[o & 15];
        };
        u32 c = g.depth_control, o = g.stencil_op;
        D3D11_DEPTH_STENCIL_DESC d{};
        d.DepthEnable = c >> 1 & 1, d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK(c >> 2 & 1), d.DepthFunc = D3D11_COMPARISON_FUNC((c >> 4 & 7) + 1);
        d.StencilEnable = c & 1, d.StencilReadMask = u8(g.stencil >> 8), d.StencilWriteMask = u8(g.stencil >> 16);
        d.FrontFace = d.BackFace = {op(o), op(o >> 8), op(o >> 4), D3D11_COMPARISON_FUNC((c >> 8 & 7) + 1)};  // fallo, fallo de z, pasa
        ID3D11DepthStencilState* r = nullptr;
        if (HRESULT hr = g_dev->CreateDepthStencilState(&d, &r); FAILED(hr)) complain("Scaleform: profundidad %08x %08x: %08lx", c, o, hr);
        return r;
    });
}

static bool prepare(u32 vertices) {
    if (!g.vs || !g.ps) return false;
    Program &v = program(g.vs, true), &p = program(g.ps, false);
    if (!v.vs || !p.ps) return false;
    if (!std::exchange(g_recorded, true)) {
        if (yebis_flush()) g_after_yebis = true;
        static bool once = false;
        if (!std::exchange(once, true)) logf("Scaleform: primer dibujo en el hilo %lu", GetCurrentThreadId());
    }
    // Vértices: todas las entradas salen de la misma zona.
    u64 low = ~0ull;
    u32 stride = 0, n = u32(v.inputs.size());
    auto address = [](const Sharp4& b) { return b.w[0] | u64(b.w[1] & 0xFFF) << 32; };
    for (u32 i = 0; i < n && i < 8; i++) low = std::min(low, address(g.vb[i])), stride = g.vb[i].w[1] >> 16 & 0x3FFF, vertices = std::max(vertices, g.vb[i].w[2]);
    static std::map<std::vector<u64>, ID3D11InputLayout*> layouts;
    std::vector<u64> key{reinterpret_cast<u64>(v.code)};
    std::vector<D3D11_INPUT_ELEMENT_DESC> e;
    for (u32 i = 0; i < n && i < 8; i++) {
        u64 off = address(g.vb[i]) - low;
        if (off >= std::max(stride, 1u)) return complain("Scaleform: vértices en zonas distintas"), false;
        key.push_back(off << 32 | (g.vb[i].w[3] >> 12 & 0x7F));
        e.push_back({v.inputs[i].name.c_str(), v.inputs[i].index, vertex_format(g.vb[i].w[3]), 0, UINT(off), D3D11_INPUT_PER_VERTEX_DATA, 0});
    }
    ID3D11InputLayout* layout = cached(layouts, key, [&] {
        ID3D11InputLayout* o = nullptr;
        if (HRESULT hr = n ? g_dev->CreateInputLayout(e.data(), UINT(e.size()), v.code->data(), v.code->size(), &o) : S_OK; FAILED(hr)) complain("Scaleform: CreateInputLayout %08lx", hr);
        return o;
    });
    if (n && (!layout || !low || !stride)) return false;
    if (n) {
        UINT at = g_vertices.add(PTR(void, low), stride * vertices);
        s->IASetVertexBuffers(0, 1, &g_vertices.b, &stride, &at);
    }
    s->IASetInputLayout(layout), s->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    s->VSSetShader(v.vs, nullptr, 0), s->PSSetShader(p.ps, nullptr, 0);
    for (u32 stage = 0; stage < 2; stage++)
        for (u32 i = 0; i < 4; i++) {
            const Sharp4& c = g.cb[stage][i];
            u64 from = address(c);
            u32 size = std::min((c.w[1] >> 16 & 0x3FFF) ? c.w[2] * (c.w[1] >> 16 & 0x3FFF) : c.w[2], 65536u);
            if (!from || !size) continue;
            ID3D11Buffer*& b = g_constants[stage][i];
            if (!b) {
                D3D11_BUFFER_DESC d{65536, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                g_dev->CreateBuffer(&d, nullptr, &b);
            }
            D3D11_MAPPED_SUBRESOURCE m;
            if (FAILED(s->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
            memcpy(m.pData, PTR(void, from), size), s->Unmap(b, 0);
            stage ? s->VSSetConstantBuffers(i, 1, &b) : s->PSSetConstantBuffers(i, 1, &b);
        }
    // Destino primero: una textura no puede ser las dos cosas.
    u32 width = g.rt[6] & 0xFFFF, height = g.rt[6] >> 16;
    u64 z = u64(g.depth[2] ? g.depth[2] : g.depth[3]) << 8;
    Target& t = target(u64(g.rt[0]) << 8, width, height, false);
    ID3D11DepthStencilView* dsv = z && (g.depth_control & 3) ? target(z, width, height, true).dsv : nullptr;
    ID3D11ShaderResourceView* srv[4] = {};
    s->PSSetShaderResources(0, 4, srv);
    s->OMSetRenderTargets(1, &t.rtv, dsv);
    ID3D11SamplerState* smp[4];
    for (u32 i = 0; i < 4; i++) srv[i] = image(g.tex[i]), smp[i] = sampler(g.samplers[0]);  // solo usa el muestreador 0
    s->PSSetShaderResources(0, 4, srv), s->PSSetSamplers(0, 4, smp);
    static ID3D11RasterizerState* raster;
    if (!raster) {
        D3D11_RASTERIZER_DESC d{};
        d.FillMode = D3D11_FILL_SOLID, d.CullMode = D3D11_CULL_NONE, d.ScissorEnable = TRUE;
        g_dev->CreateRasterizerState(&d, &raster);
    }
    D3D11_VIEWPORT vp{float(g.view[0]), float(g.view[1]), float(std::max(0, g.view[2] - g.view[0])), float(std::max(0, g.view[3] - g.view[1])), 0, 1};
    D3D11_RECT sc{std::max(0, g.view[0]), std::max(0, g.view[1]), g.view[2], g.view[3]};
    FLOAT factor[4] = {};
    s->RSSetState(raster), s->RSSetViewports(1, &vp), s->RSSetScissorRects(1, &sc);
    s->OMSetBlendState(blend(), factor, ~0u), s->OMSetDepthStencilState(depth(), g.stencil & 0xFF);
    if (g_tracing) trace(0, "SCALEFORM vs %zu ps %zu -> %llx %ux%u | vista %d,%d..%d,%d | mezcla %08x máscara %x prof %08x | tex %llx %08x", v.code->size(), p.code->size(), u64(g.rt[0]) << 8, width, height,
                         g.view[0], g.view[1], g.view[2], g.view[3], g.blend, g.mask, g.depth_control, base_of(g.tex[0].w), g.tex[0].w[2]);
    return true;
}
// Dibujos del HAL.
GNM(draw) {  // (hal, vértices)
    u64 r = o_draw(PASS);
    if (prepare(u32(a1))) g_opt.check ? check_draw(s, u32(a1), g.instances, false) : void(), g_opt.no_draw ? void() : s->DrawInstanced(u32(a1), g.instances, 0, 0), g_drawn++;
    else g_lost++;
    return r;
}
static void draw_indexed(u32 count, u32 first) {
    if (!g.indices || !prepare(0)) { g_lost++; return; }
    UINT at = g_indices.add(PTR(void, g.indices + first * 2ull), count * 2);
    s->IASetIndexBuffer(g_indices.b, DXGI_FORMAT_R16_UINT, at);
    if (g_opt.check) check_draw(s, count, g.instances, true);
    g_opt.no_draw ? void() : s->DrawIndexedInstanced(count, g.instances, 0, 0, 0), g_drawn++;
}
GNM(draw_one) { u64 r = o_draw_one(PASS); draw_indexed(u32(a1), u32(a4)); return r; }    // (hal, índices, -, -, primero)
GNM(draw_many) { u64 r = o_draw_many(PASS); draw_indexed(u32(a1), u32(a4)); return r; }  // con instancias
static GUEST void spy_init(u64, u64* regs) {
    if (g_hal && g_hal != regs[0]) complain("Scaleform: segundo HAL");
    g_hal = regs[0];
}
// Los menús (0x1f60860 al crear, 0x1f62640 en cada fotograma) dibujan con el HAL de su + 0x940 y el contexto de Gnm
// de su + 0xc08: deben ser los que se siguen aquí.
static GUEST void spy_menus(u64, u64* regs) {
    u64 hal = *PTR(u64, regs[0] + 0x940);
    if (hal && (hal != g_hal || *PTR(u64, hal + 0x2CA30) != regs[0] + 0xC08)) complain("Scaleform: los menús dibujan con otro HAL o contexto");
}

bool scaleform_flush() {
    std::lock_guard lock(g_imm_lock);
    bool dirty = std::exchange(g_after_yebis, false);
    if (!std::exchange(g_recorded, false)) return dirty;
    ID3D11CommandList* l = nullptr;
    if (HRESULT hr = s->FinishCommandList(FALSE, &l); FAILED(hr)) return complain("Scaleform: FinishCommandList %08lx", hr), dirty;
    g_vertices.fresh = g_indices.fresh = true;
    g_imm->ExecuteCommandList(l, FALSE);
    l->Release();
    return true;
}
void scaleform_frame() { scaleform_flush(), g_frame++, release_unused_views(); }
void scaleform_report(double frames) {
    logf("Scaleform: %.1f dibujos por fotograma, %.1f perdidos", std::exchange(g_drawn, 0) / std::max(frames, 1.0), std::exchange(g_lost, 0) / std::max(frames, 1.0));
}
void scaleform_install() {
    g_dev->CreateDeferredContext(0, &s);
#define X(rva, name) o_##name = reinterpret_cast<decltype(o_##name)>(hook_function(rva, reinterpret_cast<void*>(h_##name)))
    X(0x108C520, set_target), X(0x10739B0, set_depth_target), X(0x1096F60, set_view), X(0x1073090, set_blend), X(0x1072FD0, set_mask), X(0x1073190, set_stencil);
    X(0x10733A0, set_depth_control), X(0x1073400, set_stencil_op), X(0x1075370, set_instances), X(0x10752C0, set_index_base);
    X(0x109A5E0, set_vs), X(0x109A630, set_ps), X(0x109A7F0, set_constants), X(0x109A920, set_vertices), X(0x109AC90, set_textures), X(0x109AF50, set_samplers);
    X(0x33E640, draw), X(0x33E670, draw_one), X(0x33E6B0, draw_many);
#undef X
    hook_spy(0x33CEE0, spy_init, 0);
    hook_spy(0x1F62640, spy_menus, 0);
}
