// El posproceso (YEBIS) habla D3D11 a través de una capa sobre Gnm que va dentro del eboot, con las tablas
// virtuales de ID3D11Device e ID3D11DeviceContext más unas extensiones para envolver texturas de Gnm. Aquí cada
// llamada se repite en el D3D11 de verdad. Los shaders son los de DS3 PC.
#include "cg2.h"
#include "hook.h"
#include "yebis_table.h"

#include <algorithm>
#include <map>
#include <utility>

static ID3D11DeviceContext* y;  // diferido
static bool g_recorded;
bool yebis_flush() {
    std::lock_guard lock(g_imm_lock);
    if (!std::exchange(g_recorded, false)) return false;
    ID3D11CommandList* l = nullptr;
    HRESULT hr = y->FinishCommandList(TRUE, &l);
    if (FAILED(hr)) return complain("YEBIS: FinishCommandList %08lx", hr), false;
    g_imm->ExecuteCommandList(l, FALSE);
    l->Release();
    return true;
}

template <class T> static T* real(u64 p) {
    if (!p) return nullptr;
    Twin* t = twin(p);
    if (!t) return complain("YEBIS: objeto desconocido"), nullptr;
    return static_cast<T*>(t->obj);
}
#define MADE(x) *PTR(u64, x)
#define MAKE(name) u64 r = o_##name(PASS); if (i32(r) < 0) return r; HRESULT hr = S_OK; (void)hr
#define CHECK(what) if (FAILED(hr)) complain("YEBIS: " what " %08lx", hr)

// ---- Dispositivo.
HOOK(Yd_CreateBuffer) {
    MAKE(Yd_CreateBuffer);
    D3D11_BUFFER_DESC d = *PTR(D3D11_BUFFER_DESC, a1);
    u32 size = d.ByteWidth;
    if (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER) d.ByteWidth = (size + 15) & ~15u;
    if (d.Usage == D3D11_USAGE_DYNAMIC) d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Buffer* b = nullptr;
    hr = g_dev->CreateBuffer(&d, PTR(D3D11_SUBRESOURCE_DATA, a2), &b);
    if (FAILED(hr)) complain("YEBIS: CreateBuffer %u uso %u bind %x cpu %x misc %x: %08lx", d.ByteWidth, d.Usage, d.BindFlags, d.CPUAccessFlags, d.MiscFlags, hr);
    d.ByteWidth = size;
    put(MADE(a3), Kind::Buffer, b, false)->buf = d;
    return r;
}
HOOK(Yd_CreateTexture2D) {
    MAKE(Yd_CreateTexture2D);
    D3D11_TEXTURE2D_DESC d = *PTR(D3D11_TEXTURE2D_DESC, a1);
    ID3D11Texture2D* t = nullptr;
    hr = g_dev->CreateTexture2D(&d, PTR(D3D11_SUBRESOURCE_DATA, a2), &t);
    if (FAILED(hr)) complain("YEBIS: CreateTexture2D %ux%u mips %u formato %u uso %u bind %x cpu %x misc %x: %08lx", d.Width, d.Height, d.MipLevels, d.Format, d.Usage, d.BindFlags, d.CPUAccessFlags, d.MiscFlags, hr);
    put(MADE(a3), Kind::Texture, t, false)->tex = d;
    return r;
}
// Las texturas del motor son TYPELESS: la vista necesita un formato concreto.
static DXGI_FORMAT typed(Twin* t, u32 wanted, bool srv) {
    if (t->tex.BindFlags & D3D11_BIND_DEPTH_STENCIL) return depth_view(t->tex.Format, srv);
    switch (t->tex.Format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return wanted == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return wanted == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || wanted == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    default: return wanted ? DXGI_FORMAT(wanted) : t->tex.Format;
    }
}
template <class Desc, class View, class Make> static u64 make_view(const char* what, u64 r, u64 res, u64 desc, u64 out, bool srv, Make make) {
    Twin* t = twin(res);
    View* v = nullptr;
    HRESULT hr = E_POINTER;
    if (t && t->obj) {
        Desc d{};
        if (desc) d = *PTR(Desc, desc);
        else memset(static_cast<void*>(&d), 0, sizeof d);
        bool engine = t->of != 0;  // textura del motor envuelta
        if (t->kind == Kind::Texture && (engine || desc)) {
            d.Format = engine ? typed(t, desc ? d.Format : t->wanted, srv) : d.Format;
            if (!desc) {
                if constexpr (std::is_same_v<Desc, D3D11_SHADER_RESOURCE_VIEW_DESC>) d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, d.Texture2D.MipLevels = UINT(-1);
                else if constexpr (std::is_same_v<Desc, D3D11_RENDER_TARGET_VIEW_DESC>) d.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
                else d.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            }
            hr = make(static_cast<ID3D11Resource*>(t->obj), &d, &v);
        } else {
            hr = make(static_cast<ID3D11Resource*>(t->obj), static_cast<Desc*>(nullptr), &v);
        }
        if (FAILED(hr)) complain("YEBIS: %s formato %u dim %u, textura formato %u bind %x%s: %08lx", what, d.Format, d.ViewDimension, t->tex.Format, t->tex.BindFlags, engine ? " del motor" : "", hr);
    } else {
        complain("YEBIS: %s de una textura desconocida", what);
    }
    put(out, Kind::View, v, false)->of = res;
    return r;
}
HOOK(Yd_CreateShaderResourceView) {
    MAKE(Yd_CreateShaderResourceView);
    return make_view<D3D11_SHADER_RESOURCE_VIEW_DESC, ID3D11ShaderResourceView>("CreateShaderResourceView", r, a1, a2, MADE(a3), true, [](auto* res, auto* d, auto** v) { return g_dev->CreateShaderResourceView(res, d, v); });
}
HOOK(Yd_CreateRenderTargetView) {
    MAKE(Yd_CreateRenderTargetView);
    return make_view<D3D11_RENDER_TARGET_VIEW_DESC, ID3D11RenderTargetView>("CreateRenderTargetView", r, a1, a2, MADE(a3), false, [](auto* res, auto* d, auto** v) { return g_dev->CreateRenderTargetView(res, d, v); });
}
HOOK(Yd_CreateDepthStencilView) {
    MAKE(Yd_CreateDepthStencilView);
    return make_view<D3D11_DEPTH_STENCIL_VIEW_DESC, ID3D11DepthStencilView>("CreateDepthStencilView", r, a1, a2, MADE(a3), false, [](auto* res, auto* d, auto** v) { return g_dev->CreateDepthStencilView(res, d, v); });
}
// Extensiones de PS4: envolver una textura o un destino de Gnm. Detrás hay una textura del motor en esa dirección.
static void wrap(u64 p, u64 base, u32 width, u32 height, const char* what) {
    Twin* e = texture_at(base, width, height);
    if (!e) return complain("YEBIS: %s de %ux%u en %llx sin textura del motor", what, width, height, base), void(put(p, Kind::Texture, nullptr, false));
    e->obj->AddRef();
    D3D11_TEXTURE2D_DESC d = e->tex;
    u64 guest = e->guest;
    IUnknown* obj = e->obj;
    Twin* t = put(p, Kind::Texture, obj, false);
    t->tex = d, t->of = guest;
}
HOOK(Yd_CreateBlendState1) {  // ranura 45: (T#, salida), 2D
    u64 r = o_Yd_CreateBlendState1(PASS);
    const u32* w = PTR(const u32, a1);
    if (!i32(r)) wrap(MADE(a2), (w[0] | u64(w[1] & 0x3F) << 32) << 8, (w[2] & 0x3FFF) + 1, (w[2] >> 14 & 0x3FFF) + 1, "textura 2D");
    return r;
}
HOOK(Yd_CreateRasterizerState1) {  // ranura 46: (T#, salida), 3D
    u64 r = o_Yd_CreateRasterizerState1(PASS);
    const u32* w = PTR(const u32, a1);
    if (!i32(r)) wrap(MADE(a2), (w[0] | u64(w[1] & 0x3F) << 32) << 8, (w[2] & 0x3FFF) + 1, (w[2] >> 14 & 0x3FFF) + 1, "textura 3D");
    return r;
}
HOOK(Yd_CreateDeviceContextState) {  // ranura 47: (destino de Gnm, salida textura, salida vista)
    u64 base = u64(*PTR(u32, a1)) << 8;
    u64 r = o_Yd_CreateDeviceContextState(PASS);
    const u32* size = PTR(const u32, MADE(a2) + 0x188);  // la descripción que rellena la capa: ancho y alto
    wrap(MADE(a2), base, size[0], size[1], "destino");
    make_view<D3D11_RENDER_TARGET_VIEW_DESC, ID3D11RenderTargetView>("vista del destino", 0, MADE(a2), 0, MADE(a3), false, [](auto* res, auto* d, auto** v) { return g_dev->CreateRenderTargetView(res, d, v); });
    return r;
}
HOOK(Yd_CreateInputLayout) {
    MAKE(Yd_CreateInputLayout);
    ID3D11InputLayout* l = nullptr;
    const std::vector<u8>* code = translated(a3, a4);
    if (code) hr = g_dev->CreateInputLayout(PTR(D3D11_INPUT_ELEMENT_DESC, a1), u32(a2), code->data(), code->size(), &l);
    if (!code || FAILED(hr)) {
        std::string s;
        for (u32 i = 0; i < u32(a2); i++) s += std::string(" ") + PTR(D3D11_INPUT_ELEMENT_DESC, a1)[i].SemanticName + std::to_string(PTR(D3D11_INPUT_ELEMENT_DESC, a1)[i].SemanticIndex);
        complain("YEBIS: CreateInputLayout%s%s %08lx", s.c_str(), code ? "" : " sin shader", hr);
    }
    put(MADE(a5), Kind::Layout, l, false);
    return r;
}
static std::string key_of(u64 data, u64 size) {
    const char* p = PTR(const char, data);
    for (i64 at = i64(size) - 24; at > 0; at--)
        if (!memcmp(p + at, "OrbShdr", 7)) {
            std::string o;
            for (int i = 12; i < 24; i++) { char b[4]; snprintf(b, sizeof b, "%02x", u8(p[at + i])); o += b; }
            return o;
        }
    return "?";
}
#define SHADER(name, Iface)                                                                                      \
    HOOK(Yd_Create##name) {                                                                                      \
        MAKE(Yd_Create##name);                                                                                   \
        Iface* s = nullptr;                                                                                      \
        const std::vector<u8>* code = translated(a1, a2);                                                        \
        if (!code) complain("YEBIS: " #name " %s no está en yebis.pak", key_of(a1, a2).c_str());                 \
        else hr = g_dev->Create##name(code->data(), code->size(), nullptr, &s);                                  \
        CHECK("Create" #name);                                                                                   \
        put(MADE(a4), Kind::Shader, s, false)->code = code, check_shader(s, code);                                \
        return r;                                                                                                \
    }
SHADER(VertexShader, ID3D11VertexShader)
SHADER(PixelShader, ID3D11PixelShader)
#define STATE(name, Desc, Iface)                                                                                 \
    HOOK(Yd_Create##name) {                                                                                      \
        MAKE(Yd_Create##name);                                                                                   \
        Iface* s = nullptr;                                                                                      \
        hr = g_dev->Create##name(PTR(Desc, a1), &s);                                                             \
        CHECK("Create" #name);                                                                                   \
        put(MADE(a2), Kind::State, s, false);                                                                     \
        return r;                                                                                                \
    }
STATE(BlendState, D3D11_BLEND_DESC, ID3D11BlendState)
STATE(DepthStencilState, D3D11_DEPTH_STENCIL_DESC, ID3D11DepthStencilState)
STATE(RasterizerState, D3D11_RASTERIZER_DESC, ID3D11RasterizerState)
STATE(SamplerState, D3D11_SAMPLER_DESC, ID3D11SamplerState)

// ---- Contexto.
#define CALL(name) u64 r = o_##name(PASS); g_recorded = true
template <class T> static void reals(T** out, u32 n, u64 list) {
    for (u32 i = 0; i < n; i++) out[i] = list ? real<T>(PTR(u64, list)[i]) : nullptr;
}
static bool g_vs, g_ps;
static u64 g_now_ps, g_now_vs, g_now_rt[8], g_now_srv[16];  // para la traza
HOOK(Yc_VSSetShader) { CALL(Yc_VSSetShader); auto* s = real<ID3D11VertexShader>(a1); g_vs = s, g_now_vs = a1; y->VSSetShader(s, nullptr, 0); return r; }
HOOK(Yc_PSSetShader) { CALL(Yc_PSSetShader); auto* s = real<ID3D11PixelShader>(a1); g_ps = s, g_now_ps = a1; y->PSSetShader(s, nullptr, 0); return r; }
static void note(const char* name, u32 first, u32 n, u64 list) {
    if (!strcmp(name, "PSSetShaderResources")) for (u32 i = 0; i < n && first + i < 16; i++) g_now_srv[first + i] = list ? PTR(u64, list)[i] : 0;
}
#define ARRAY(name, Iface, max) \
    HOOK(Yc_##name) { CALL(Yc_##name); Iface* v[max]; u32 n = std::min<u32>(u32(a2), max); reals(v, n, a3); y->name(u32(a1), n, v); if (g_tracing) note(#name, u32(a1), n, a3); return r; }
ARRAY(VSSetConstantBuffers, ID3D11Buffer, 14)
ARRAY(PSSetConstantBuffers, ID3D11Buffer, 14)
ARRAY(VSSetShaderResources, ID3D11ShaderResourceView, 128)
ARRAY(PSSetShaderResources, ID3D11ShaderResourceView, 128)
ARRAY(PSSetSamplers, ID3D11SamplerState, 16)
HOOK(Yc_IASetInputLayout) { CALL(Yc_IASetInputLayout); y->IASetInputLayout(real<ID3D11InputLayout>(a1)); return r; }
HOOK(Yc_IASetVertexBuffers) {
    CALL(Yc_IASetVertexBuffers);
    ID3D11Buffer* v[32];
    u32 n = std::min<u32>(u32(a2), 32);
    reals(v, n, a3);
    y->IASetVertexBuffers(u32(a1), n, v, PTR(UINT, a4), PTR(UINT, a5));
    return r;
}
HOOK(Yc_IASetIndexBuffer) { CALL(Yc_IASetIndexBuffer); y->IASetIndexBuffer(real<ID3D11Buffer>(a1), DXGI_FORMAT(a2), u32(a3)); return r; }
HOOK(Yc_IASetPrimitiveTopology) { CALL(Yc_IASetPrimitiveTopology); y->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY(a1)); return r; }
HOOK(Yc_OMSetRenderTargets) {
    CALL(Yc_OMSetRenderTargets);
    ID3D11RenderTargetView* v[8];
    u32 n = std::min<u32>(u32(a1), 8);
    reals(v, n, a2);
    y->OMSetRenderTargets(n, v, real<ID3D11DepthStencilView>(a3));
    for (u32 i = 0; i < 8; i++) g_now_rt[i] = i < n ? PTR(u64, a2)[i] : 0;
    return r;
}
HOOK(Yc_OMSetBlendState) { CALL(Yc_OMSetBlendState); y->OMSetBlendState(real<ID3D11BlendState>(a1), PTR(FLOAT, a2), u32(a3)); return r; }
HOOK(Yc_OMSetDepthStencilState) { CALL(Yc_OMSetDepthStencilState); y->OMSetDepthStencilState(real<ID3D11DepthStencilState>(a1), u32(a2)); return r; }
HOOK(Yc_RSSetState) { CALL(Yc_RSSetState); y->RSSetState(real<ID3D11RasterizerState>(a1)); return r; }
HOOK(Yc_RSSetViewports) { CALL(Yc_RSSetViewports); y->RSSetViewports(u32(a1), PTR(D3D11_VIEWPORT, a2)); return r; }
HOOK(Yc_RSSetScissorRects) { CALL(Yc_RSSetScissorRects); y->RSSetScissorRects(u32(a1), PTR(D3D11_RECT, a2)); return r; }
HOOK(Yc_ClearState) { CALL(Yc_ClearState); y->ClearState(), g_vs = g_ps = false; memset(g_now_srv, 0, sizeof g_now_srv); return r; }
HOOK(Yc_ClearRenderTargetView) {
    CALL(Yc_ClearRenderTargetView);
    if (auto* v = real<ID3D11RenderTargetView>(a1)) y->ClearRenderTargetView(v, PTR(FLOAT, a2));
    return r;
}
static GUEST void (*o_Yc_ClearDepthStencilView)(u64, u64, u32, float, u32);
static GUEST void h_Yc_ClearDepthStencilView(u64 a0, u64 a1, u32 flags, float depth, u32 stencil) {
    o_Yc_ClearDepthStencilView(a0, a1, flags, depth, stencil);
    if (auto* v = real<ID3D11DepthStencilView>(a1)) y->ClearDepthStencilView(v, flags & 3, depth, u8(stencil)), g_recorded = true;
}
HOOK(Yc_DrawIndexed) {
    CALL(Yc_DrawIndexed);
    if (g_opt.check && g_vs && g_ps) check_draw(y, u32(a1), 1, true);
    if (g_vs && g_ps) g_opt.no_draw ? void() : y->DrawIndexed(u32(a1), u32(a2), i32(a3));
    else complain("YEBIS: dibujo sin shader");
    if (g_tracing && g_vs && g_ps) {  // se ejecuta ya, para ver qué sale de cada paso
        yebis_flush();
        std::string in;
        for (u32 i = 0; i < 16; i++) if (g_now_srv[i]) in += std::to_string(i) + "=" + shown(g_now_srv[i]) + " ";
        Twin* v = twin(g_now_rt[0]);
        Twin* t = v ? twin(v->of) : nullptr;
        trace(0, "YEBIS %s vs %s ps %s lee %s-> %s", "draw", shader_key(g_now_vs).c_str(), shader_key(g_now_ps).c_str(), in.c_str(), shown(g_now_rt[0]).c_str());
        if (t && t->obj) trace(0, "   %s", float_stats(static_cast<ID3D11Resource*>(t->obj), t->tex.Format).c_str());
    }
    return r;
}
HOOK(Yc_Draw) {
    CALL(Yc_Draw);
    if (g_opt.check && g_vs && g_ps) check_draw(y, u32(a1), 1, false);
    if (g_vs && g_ps) g_opt.no_draw ? void() : y->Draw(u32(a1), u32(a2));
    return r;
}
// Map devuelve memoria de PS4; al soltarla se sube el búfer entero.
static std::map<u64, std::pair<void*, u32>> g_maps;
HOOK(Yc_Map) {  // recurso, sub, tipo, opciones, salida
    CALL(Yc_Map);
    Twin* t = twin(a1);
    if (!i32(r) && t) {
        if (t->kind == Kind::Buffer && u32(a3) >= D3D11_MAP_WRITE) g_maps[a1] = {*PTR(void*, a5), t->buf.ByteWidth};
        else complain("YEBIS: Map de tipo %u en una textura %ux%u formato %u uso %u", u32(a3), t->tex.Width, t->tex.Height, t->tex.Format, t->tex.Usage);
    }
    return r;
}
HOOK(Yc_Unmap) {
    auto it = g_maps.find(a1);
    if (it != g_maps.end()) {
        auto* b = real<ID3D11Buffer>(a1);
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr = b ? y->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m) : E_POINTER;
        if (SUCCEEDED(hr)) memcpy(m.pData, it->second.first, it->second.second), y->Unmap(b, 0);
        CHECK("Map");
        g_maps.erase(it);
    }
    CALL(Yc_Unmap);
    return r;
}
HOOK(Yc_UpdateSubresource) {
    CALL(Yc_UpdateSubresource);
    if (auto* res = real<ID3D11Resource>(a1)) y->UpdateSubresource(res, u32(a2), PTR(D3D11_BOX, a3), PTR(void, a4), u32(a5), u32(a6));
    return r;
}
HOOK(Yc_CopyResource) {
    CALL(Yc_CopyResource);
    auto *d = real<ID3D11Resource>(a1), *s = real<ID3D11Resource>(a2);
    if (d && s) y->CopyResource(d, s);
    return r;
}

// El motor entrega la escena a YEBIS con un dibujo directo a Gnm (eboot+0x21d5f80): un cuadrado con la luz HDR
// sobre el destino que YEBIS acaba de poner. Se repite igual, con sus objetos de CoreGraphics2.
static thread_local u64 t_filter, t_params;
static std::atomic<u64> g_world_ms;  // el último fotograma con el mundo: el menú lo mira para saber si se está en partida (#77)
u64 world_last_ms() { return g_world_ms; }
static GUEST void spy_filter(u64, u64* regs) { t_filter = regs[0], t_params = regs[2], g_world_ms = GetTickCount64(); }
static Fn o_gnm_draw_index;
static GUEST u64 h_gnm_draw_index(ARGS) {
    u64 r = o_gnm_draw_index(PASS);
    if (!t_params || a0 != *PTR(u64, module_by_id(1)->base + 0x56C3CB8)) return r;
    u64 common = *PTR(u64, t_filter + 0x10);
    Twin *vs = twin(*PTR(u64, *PTR(u64, common + 0xA28) + 0x10)), *ps = twin(*PTR(u64, *PTR(u64, common + 0x9C0) + 0x10));
    Twin *vb = twin(*PTR(u64, common + 0x9A0)), *layout = twin(*PTR(u64, common + 0x9A8)), *scene = twin(*PTR(u64, t_params + 0x370));
    t_params = 0;
    if (!vs || !ps || !vb || !layout || !scene || !vs->obj || !ps->obj || !scene->obj) return complain("YEBIS: no puedo entregar la escena (vs %d ps %d vb %d lay %d escena %d)", !!vs, !!ps, !!vb, !!layout, !!scene), r;
    static ID3D11RasterizerState* raster;
    static ID3D11DepthStencilState* depth;
    static ID3D11SamplerState* point;
    if (!raster) {
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID, rd.CullMode = D3D11_CULL_NONE;
        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
        D3D11_SAMPLER_DESC sd{D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, 0, 1, D3D11_COMPARISON_NEVER, {}, 0, D3D11_FLOAT32_MAX};
        g_dev->CreateRasterizerState(&rd, &raster), g_dev->CreateDepthStencilState(&dd, &depth), g_dev->CreateSamplerState(&sd, &point);
    }
    ID3D11RasterizerState* old_raster;
    ID3D11DepthStencilState* old_depth;
    ID3D11BlendState* old_blend;
    FLOAT factor[4];
    UINT mask, ref, stride = 24, offset = 0;
    y->RSGetState(&old_raster), y->OMGetDepthStencilState(&old_depth, &ref), y->OMGetBlendState(&old_blend, factor, &mask);
    ID3D11Buffer* b = buffer(vb);
    auto* srv = static_cast<ID3D11ShaderResourceView*>(scene->obj);
    ID3D11SamplerState* s[3] = {point, point, point};
    y->RSSetState(raster), y->OMSetDepthStencilState(depth, 0), y->OMSetBlendState(nullptr, nullptr, ~0u);
    y->IASetInputLayout(layout_for(layout, vs)), y->IASetVertexBuffers(0, 1, &b, &stride, &offset), y->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    y->VSSetShader(static_cast<ID3D11VertexShader*>(vs->obj), nullptr, 0), y->PSSetShader(static_cast<ID3D11PixelShader*>(ps->obj), nullptr, 0);
    y->PSSetShaderResources(0, 1, &srv), y->PSSetSamplers(0, 3, s);
    if (g_opt.check) check_draw(y, 4, 1, false);
    if (!g_opt.no_draw) y->Draw(4, 0);
    g_recorded = true;
    y->RSSetState(old_raster), y->OMSetDepthStencilState(old_depth, ref), y->OMSetBlendState(old_blend, factor, mask);
    for (IUnknown* o : {static_cast<IUnknown*>(old_raster), static_cast<IUnknown*>(old_depth), static_cast<IUnknown*>(old_blend)}) if (o) o->Release();
    if (g_tracing) trace(0, "ESCENA ps %s lee %s -> %s", shader_key(ps->guest).c_str(), shown(scene->guest).c_str(), shown(g_now_rt[0]).c_str());
    return r;
}

struct Hook { const char* id; void* fn; void** orig; };
#define H(name) {#name, reinterpret_cast<void*>(h_##name), reinterpret_cast<void**>(&o_##name)}
static const Hook g_hooks[] = {
    H(Yd_CreateBuffer), H(Yd_CreateTexture2D), H(Yd_CreateShaderResourceView), H(Yd_CreateRenderTargetView), H(Yd_CreateDepthStencilView),
    H(Yd_CreateBlendState1), H(Yd_CreateRasterizerState1), H(Yd_CreateDeviceContextState), H(Yd_CreateInputLayout), H(Yd_CreateVertexShader),
    H(Yd_CreatePixelShader), H(Yd_CreateBlendState), H(Yd_CreateDepthStencilState), H(Yd_CreateRasterizerState), H(Yd_CreateSamplerState),
    H(Yc_VSSetShader), H(Yc_PSSetShader), H(Yc_VSSetConstantBuffers), H(Yc_PSSetConstantBuffers), H(Yc_VSSetShaderResources),
    H(Yc_PSSetShaderResources), H(Yc_PSSetSamplers), H(Yc_IASetInputLayout), H(Yc_IASetVertexBuffers), H(Yc_IASetIndexBuffer),
    H(Yc_IASetPrimitiveTopology), H(Yc_OMSetRenderTargets), H(Yc_OMSetBlendState), H(Yc_OMSetDepthStencilState), H(Yc_RSSetState),
    H(Yc_RSSetViewports), H(Yc_RSSetScissorRects), H(Yc_ClearState), H(Yc_ClearRenderTargetView), H(Yc_ClearDepthStencilView),
    H(Yc_DrawIndexed), H(Yc_Draw), H(Yc_Map), H(Yc_Unmap), H(Yc_UpdateSubresource), H(Yc_CopyResource),
};
void yebis_install() {
    g_dev->CreateDeferredContext(0, &y);
    size_t done = 0;
#define X(name, rva) for (auto& h : g_hooks) if (!strcmp(h.id, "Yd_" #name)) *h.orig = hook_function(rva, h.fn), done++;
    YEBIS_DEVICE(X)
#undef X
#define X(name, rva) for (auto& h : g_hooks) if (!strcmp(h.id, "Yc_" #name)) *h.orig = hook_function(rva, h.fn), done++;
    YEBIS_CONTEXT(X)
#undef X
    hook_spy(0x21D5F80, spy_filter, 0);
    o_gnm_draw_index = reinterpret_cast<Fn>(hook_function(0x1074360, reinterpret_cast<void*>(h_gnm_draw_index)));
    logf("YEBIS: %zu métodos sobre D3D11", done);
}
