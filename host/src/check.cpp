// Depuración (--check): lo que haría la capa de depuración de D3D11, que este Windows no tiene. Antes de cada dibujo o
// despacho compara lo enlazado con lo que declaran los shaders. Con --warp y --no-draw no toca la gráfica.
#include "cg2.h"

#include <d3d11shader.h>
#include <d3dcompiler.h>

#include <cmath>
#include <map>
#include <shared_mutex>
#include <unordered_map>

static const IID kReflection = {0x8d536ca1, 0x0cca, 0x4956, {0xa8, 0x37, 0x78, 0x69, 0x63, 0x75, 0x55, 0x84}};
struct Element { std::string name; u32 index, reg, sv, type, mask, used; };
struct Info {
    std::string key;
    std::vector<D3D11_SHADER_INPUT_BIND_DESC> binds;
    std::vector<std::string> names;
    std::vector<Element> in, out, patch;
    D3D11_SHADER_DESC d{};
};
static std::shared_mutex g_lock;
static std::unordered_map<void*, Info> g_infos;

void check_shader(IUnknown* s, const std::vector<u8>* code) {
    if (!g_opt.check || !s || !code) return;
    static auto reflect = reinterpret_cast<HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**)>(GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DReflect"));
    ID3D11ShaderReflection* r = nullptr;
    if (!reflect || FAILED(reflect(code->data(), code->size(), kReflection, reinterpret_cast<void**>(&r)))) return complain("CHECK: sin reflexión de %s", code_key(code).c_str());
    Info o;
    o.key = code_key(code).substr(0, 16);
    r->GetDesc(&o.d);
    for (u32 i = 0; i < o.d.BoundResources; i++) {
        D3D11_SHADER_INPUT_BIND_DESC b;
        r->GetResourceBindingDesc(i, &b);
        o.binds.push_back(b), o.names.push_back(b.Name);
    }
    auto add = [](std::vector<Element>& v, const D3D11_SIGNATURE_PARAMETER_DESC& p) {
        std::string n = p.SemanticName;
        for (char& c : n) c = char(toupper(c));
        v.push_back({n, p.SemanticIndex, p.Register, u32(p.SystemValueType), u32(p.ComponentType), p.Mask, p.ReadWriteMask});
    };
    D3D11_SIGNATURE_PARAMETER_DESC p;
    for (u32 i = 0; i < o.d.InputParameters; i++) r->GetInputParameterDesc(i, &p), add(o.in, p);
    for (u32 i = 0; i < o.d.OutputParameters; i++) r->GetOutputParameterDesc(i, &p), add(o.out, p);
    for (u32 i = 0; i < o.d.PatchConstantParameters; i++) r->GetPatchConstantParameterDesc(i, &p), add(o.patch, p);
    r->Release();
    std::unique_lock lock(g_lock);
    g_infos[s] = std::move(o);
}
static const Info* info(IUnknown* s) {
    if (!s) return nullptr;
    s->Release();  // Get* suma una referencia; el shader sigue vivo en su contexto
    std::shared_lock lock(g_lock);
    auto it = g_infos.find(s);
    if (it == g_infos.end()) return complain("CHECK: shader sin registrar"), nullptr;
    return &it->second;
}
static u32 kind_of(DXGI_FORMAT f) {  // D3D_RESOURCE_RETURN_TYPE: 3 SINT, 4 UINT, 5 coma flotante o normalizado
    switch (f) {
    case 3: case 7: case 12: case 17: case 25: case 30: case 36: case 42: case 50: case 57: case 62: case 22: case 47: return 4;
    case 4: case 8: case 14: case 18: case 32: case 38: case 43: case 52: case 59: case 64: return 3;
    default: return 5;
    }
}
static D3D11_BUFFER_DESC buffer_of(ID3D11View* v) {
    ID3D11Resource* r = nullptr;
    ID3D11Buffer* b = nullptr;
    D3D11_BUFFER_DESC d{};
    v->GetResource(&r);
    if (r && SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&b)))) b->GetDesc(&d), b->Release();
    if (r) r->Release();
    return d;
}
#define SAY(fmt, ...) complain("CHECK: %s %s: " fmt, stage, s->key.c_str(), __VA_ARGS__)
static void resources(const char* stage, const Info* s, ID3D11ShaderResourceView** srv, ID3D11SamplerState** smp, ID3D11Buffer** cb, ID3D11UnorderedAccessView** uav) {
    for (size_t n = 0; n < s->binds.size(); n++) {
        const auto& b = s->binds[n];
        const char* name = s->names[n].c_str();
        u32 at = b.BindPoint;
        if (b.Type == D3D_SIT_CBUFFER) {
            if (at < 14 && !cb[at]) SAY("b%u sin búfer", at);
        } else if (b.Type == D3D_SIT_SAMPLER) {
            D3D11_SAMPLER_DESC d{};
            if (!smp[at]) { SAY("s%u sin muestreador", at); continue; }
            smp[at]->GetDesc(&d);
            if (!(b.uFlags & D3D_SIF_COMPARISON_SAMPLER) != !(d.Filter & 0x80)) SAY("s%u %s: comparación %d en el shader, filtro %x", at, name, !!(b.uFlags & D3D_SIF_COMPARISON_SAMPLER), d.Filter);
        } else if (b.Type == D3D_SIT_TEXTURE || b.Type == D3D_SIT_STRUCTURED || b.Type == D3D_SIT_BYTEADDRESS) {
            if (!srv[at]) continue;  // sin vista se leen ceros: es legal
            D3D11_SHADER_RESOURCE_VIEW_DESC d;
            srv[at]->GetDesc(&d);
            bool buf = d.ViewDimension == D3D11_SRV_DIMENSION_BUFFER || d.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX, raw = d.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX && d.BufferEx.Flags & 1;
            u32 stride = buf && d.Format == DXGI_FORMAT_UNKNOWN ? buffer_of(srv[at]).StructureByteStride : 0;
            if (b.Type == D3D_SIT_STRUCTURED) {
                if (!stride || stride != b.NumSamples) SAY("t%u %s: estructura de %u; la vista es dim %u formato %u paso %u", at, name, b.NumSamples, d.ViewDimension, d.Format, stride);
            } else if (b.Type == D3D_SIT_BYTEADDRESS) {
                if (!raw) SAY("t%u %s: pide bytes; la vista es dim %u formato %u", at, name, d.ViewDimension, d.Format);
            } else if (stride || raw || (b.Dimension == D3D_SRV_DIMENSION_BUFFER ? !buf : u32(b.Dimension) != u32(d.ViewDimension))) {
                SAY("t%u %s: dimensión %u; la vista es dim %u formato %u paso %u", at, name, b.Dimension, d.ViewDimension, d.Format, stride);
            } else if (std::min(std::max(u32(b.ReturnType), 1u), 5u) != kind_of(d.Format) && !(b.ReturnType < 3 && kind_of(d.Format) == 5)) {
                SAY("t%u %s: devuelve tipo %u; la vista tiene formato %u", at, name, b.ReturnType, d.Format);
            }
        } else if (uav && at < 8) {
            if (!uav[at]) { SAY("u%u %s sin vista", at, name); continue; }
            D3D11_UNORDERED_ACCESS_VIEW_DESC d;
            uav[at]->GetDesc(&d);
            bool buf = d.ViewDimension == D3D11_UAV_DIMENSION_BUFFER;
            u32 stride = buf && d.Format == DXGI_FORMAT_UNKNOWN ? buffer_of(uav[at]).StructureByteStride : 0, flags = buf ? d.Buffer.Flags : 0;
            u32 need = b.Type == D3D_SIT_UAV_RWBYTEADDRESS ? 1 : b.Type == D3D_SIT_UAV_APPEND_STRUCTURED || b.Type == D3D_SIT_UAV_CONSUME_STRUCTURED ? 2 : b.Type == D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER ? 4 : 0;
            bool typed = b.Type == D3D_SIT_UAV_RWTYPED;
            if ((flags & need) != need || (typed ? stride || flags & 1 : need != 1 && stride != b.NumSamples)) SAY("u%u %s: tipo %u paso %u; la vista es dim %u formato %u paso %u marcas %x", at, name, b.Type, b.NumSamples, d.ViewDimension, d.Format, stride, flags);
            // D3D_SRV_DIMENSION y D3D11_UAV_DIMENSION no numeran igual las texturas 3D
            else if (typed && (b.Dimension == D3D_SRV_DIMENSION_TEXTURE3D ? d.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE3D : u32(b.Dimension) != u32(d.ViewDimension))) SAY("u%u %s: dimensión %u; la vista es dim %u", at, name, b.Dimension, d.ViewDimension);
        }
    }
}
static void linked(const char* what, const Info* a, const std::vector<Element>& out, const Info* b, const std::vector<Element>& in) {
    for (const Element& i : in) {
        bool made = i.sv == D3D_NAME_IS_FRONT_FACE || i.sv == D3D_NAME_SAMPLE_INDEX || i.sv == D3D_NAME_PRIMITIVE_ID || i.reg == ~0u;
        if (made || !i.used) continue;
        const Element* e = nullptr;
        for (const Element& o : out) if (o.name == i.name && o.index == i.index) e = &o;
        if (!e) complain("CHECK: %s %s -> %s: falta %s%u (registro %u)", what, a->key.c_str(), b->key.c_str(), i.name.c_str(), i.index, i.reg);
        else if (e->reg != i.reg || e->type != i.type || (i.mask & ~e->mask))
            complain("CHECK: %s %s -> %s: %s%u sale por r%u tipo %u máscara %x y entra por r%u tipo %u máscara %x", what, a->key.c_str(), b->key.c_str(), i.name.c_str(), i.index, e->reg, e->type, e->mask, i.reg, i.type, i.mask);
    }
}
template <class T, size_t N> static void drop(T* (&v)[N]) { for (T* p : v) if (p) p->Release(); }
#define STAGE(X, Iface, uavs)                                                                                  \
    const Info* X = nullptr;                                                                                   \
    {                                                                                                          \
        Iface* sh = nullptr;                                                                                   \
        d->X##GetShader(&sh, nullptr, nullptr);                                                                \
        if ((X = info(sh))) {                                                                                  \
            ID3D11ShaderResourceView* srv[128];                                                                \
            ID3D11SamplerState* smp[16];                                                                       \
            ID3D11Buffer* cb[14];                                                                              \
            d->X##GetShaderResources(0, 128, srv), d->X##GetSamplers(0, 16, smp), d->X##GetConstantBuffers(0, 14, cb); \
            resources(#X, X, srv, smp, cb, uavs);                                                              \
            drop(srv), drop(smp), drop(cb);                                                                    \
        }                                                                                                      \
    }
static u32 support(DXGI_FORMAT f) {
    UINT s = 0;
    return g_dev->CheckFormatSupport(f, &s), s;
}
void check_dispatch(ID3D11DeviceContext* d, u32 x, u32 y, u32 z) {
    ID3D11UnorderedAccessView* uav[8];
    d->CSGetUnorderedAccessViews(0, 8, uav);
    STAGE(CS, ID3D11ComputeShader, uav)
    drop(uav);
    if (CS && std::max({x, y, z}) > 65535) complain("CHECK: CS %s: %u x %u x %u grupos", CS->key.c_str(), x, y, z);
}
void check_draw(ID3D11DeviceContext* d, u32 count, u32 instances, bool indexed) {
    ID3D11UnorderedAccessView** none = nullptr;
    STAGE(VS, ID3D11VertexShader, none)
    STAGE(HS, ID3D11HullShader, none)
    STAGE(DS, ID3D11DomainShader, none)
    STAGE(GS, ID3D11GeometryShader, none)
    STAGE(PS, ID3D11PixelShader, none)
    if (!VS) return complain("CHECK: dibujo sin VS");
    std::string who = VS->key + " / " + (PS ? PS->key : "-");
    if (u64(count) * std::max(instances, 1u) > 20'000'000) complain("CHECK: %s: %u vértices por %u", who.c_str(), count, instances);
    const Info* last = VS;
    D3D11_PRIMITIVE_TOPOLOGY top;
    d->IAGetPrimitiveTopology(&top);
    if (!HS != !DS) complain("CHECK: %s: teselación a medias", who.c_str());
    if (HS && DS) {
        linked("VS-HS", VS, VS->out, HS, HS->in), linked("HS-DS", HS, HS->out, DS, DS->in), linked("HS-DS const", HS, HS->patch, DS, DS->patch);
        if (u32(top) - 32 != u32(HS->d.InputPrimitive) - 7) complain("CHECK: %s: topología %u, el HS pide %u", who.c_str(), top, HS->d.InputPrimitive);
        if (HS->d.cControlPoints != DS->d.cControlPoints || HS->d.TessellatorDomain != DS->d.TessellatorDomain) complain("CHECK: %s: HS da %u puntos dominio %u; DS pide %u y %u", who.c_str(), HS->d.cControlPoints, HS->d.TessellatorDomain, DS->d.cControlPoints, DS->d.TessellatorDomain);
        last = DS;
    } else if (u32(top) >= 33) complain("CHECK: %s: topología de parches %u sin teselación", who.c_str(), top);
    if (!top) complain("CHECK: %s: sin topología", who.c_str());
    if (GS) {
        linked("->GS", last, last->out, GS, GS->in);
        u32 p = GS->d.InputPrimitive, t = u32(top), gives = DS ? (HS->d.HSOutputPrimitive == D3D_TESSELLATOR_OUTPUT_POINT ? 1 : HS->d.HSOutputPrimitive == D3D_TESSELLATOR_OUTPUT_LINE ? 2 : 3) : t == 1 ? 1 : t <= 3 ? 2 : t <= 5 ? 3 : t <= 11 ? 6 : t <= 13 ? 7 : 0;
        if (p != gives) complain("CHECK: %s: el GS %s pide primitiva %u; topología %u", who.c_str(), GS->key.c_str(), p, t);
        last = GS;
    }
    if (PS) linked("->PS", last, last->out, PS, PS->in);
    // Vértices e índices.
    ID3D11InputLayout* layout = nullptr;
    d->IAGetInputLayout(&layout);
    bool needs = false;
    for (const Element& e : VS->in) needs |= e.sv == 0 && e.used;
    if (needs && !layout) complain("CHECK: %s: sin formato de vértices", who.c_str());
    if (layout) layout->Release();
    ID3D11Buffer* vb[32];
    UINT strides[32], offsets[32];
    d->IAGetVertexBuffers(0, 32, vb, strides, offsets);
    for (u32 i = 0; i < 32; i++) {
        if (!vb[i]) continue;
        D3D11_BUFFER_DESC b;
        vb[i]->GetDesc(&b);
        if (strides[i] % 4 || offsets[i] % 4 || strides[i] > 2048 || offsets[i] > b.ByteWidth || !(b.BindFlags & D3D11_BIND_VERTEX_BUFFER)) complain("CHECK: %s: vértices %u: paso %u, desde %u de %u, bind %x", who.c_str(), i, strides[i], offsets[i], b.ByteWidth, b.BindFlags);
        vb[i]->Release();
    }
    if (indexed) {
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT f;
        UINT at;
        D3D11_BUFFER_DESC b{};
        d->IAGetIndexBuffer(&ib, &f, &at);
        if (ib) ib->GetDesc(&b), ib->Release();
        if (!ib || (f != DXGI_FORMAT_R16_UINT && f != DXGI_FORMAT_R32_UINT) || at % (f == DXGI_FORMAT_R16_UINT ? 2 : 4) || !(b.BindFlags & D3D11_BIND_INDEX_BUFFER)) complain("CHECK: %s: índices %s formato %u desde %u, bind %x", who.c_str(), ib ? "sí" : "no", f, at, b.BindFlags);
    }
    // Vistas, destinos y mezcla.
    D3D11_VIEWPORT vp[16];
    UINT n = 16;
    d->RSGetViewports(&n, vp);
    if (!n) complain("CHECK: %s: sin vista", who.c_str());
    for (u32 i = 0; i < n; i++) {
        const D3D11_VIEWPORT& v = vp[i];
        if (!(v.Width >= 0 && v.Height >= 0 && v.TopLeftX >= -32768 && v.TopLeftY >= -32768 && v.TopLeftX + v.Width <= 32767 && v.TopLeftY + v.Height <= 32767 && v.MinDepth >= 0 && v.MinDepth <= v.MaxDepth && v.MaxDepth <= 1))
            complain("CHECK: %s: vista %u de %u: %g,%g %gx%g z %g-%g", who.c_str(), i, n, v.TopLeftX, v.TopLeftY, v.Width, v.Height, v.MinDepth, v.MaxDepth);
    }
    ID3D11RenderTargetView* rt[8];
    ID3D11DepthStencilView* ds = nullptr;
    ID3D11BlendState* blend = nullptr;
    FLOAT factor[4];
    UINT mask;
    D3D11_BLEND_DESC bd{};
    d->OMGetRenderTargets(8, rt, &ds), d->OMGetBlendState(&blend, factor, &mask);
    if (blend) blend->GetDesc(&bd), blend->Release();
    std::string sizes, first;
    auto size = [&](ID3D11View* v, const char* name, u32 mip) {
        ID3D11Resource* r = nullptr;
        ID3D11Texture2D* t = nullptr;
        v->GetResource(&r);
        if (r && SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&t)))) {
            D3D11_TEXTURE2D_DESC td;
            t->GetDesc(&td), t->Release();
            std::string one = std::to_string(std::max(td.Width >> mip, 1u)) + "x" + std::to_string(std::max(td.Height >> mip, 1u)) + "m" + std::to_string(td.SampleDesc.Count);
            if (first.empty()) first = one;
            if (one != first) sizes += std::string(" ") + name + " " + one;
        }
        if (r) r->Release();
    };
    for (u32 i = 0; i < 8; i++) {
        if (!rt[i]) continue;
        D3D11_RENDER_TARGET_VIEW_DESC r;
        rt[i]->GetDesc(&r);
        size(rt[i], "destino", r.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D ? r.Texture2D.MipSlice : r.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY ? r.Texture2DArray.MipSlice : 0);
        const auto& b = bd.RenderTarget[bd.IndependentBlendEnable ? i : 0];
        if (b.BlendEnable && !(support(r.Format) & D3D11_FORMAT_SUPPORT_BLENDABLE)) complain("CHECK: %s: mezcla en el destino %u, formato %u", who.c_str(), i, r.Format);
        if (i && b.BlendEnable && b.SrcBlend >= D3D11_BLEND_SRC1_COLOR) complain("CHECK: %s: mezcla de dos fuentes con varios destinos", who.c_str());
        if (PS) for (const Element& e : PS->out)
            if (e.name == "SV_TARGET" && e.index == i && (e.type == D3D_REGISTER_COMPONENT_UINT32 ? 4u : e.type == D3D_REGISTER_COMPONENT_SINT32 ? 3u : 5u) != kind_of(r.Format)) complain("CHECK: %s: salida %u de tipo %u en formato %u", who.c_str(), i, e.type, r.Format);
        rt[i]->Release();
    }
    if (ds) {
        D3D11_DEPTH_STENCIL_VIEW_DESC r;
        ds->GetDesc(&r);
        size(ds, "profundidad", r.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D ? r.Texture2D.MipSlice : r.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY ? r.Texture2DArray.MipSlice : 0);
        ds->Release();
    }
    if (!sizes.empty()) complain("CHECK: %s: destinos de distinto tamaño: %s y%s", who.c_str(), first.c_str(), sizes.c_str());
}
void check_copy(ID3D11Resource* dst, ID3D11Resource* src) {  // CopyResource: mismo tipo, medidas y formato compatible
    D3D11_RESOURCE_DIMENSION a, b;
    dst->GetType(&a), src->GetType(&b);
    if (dst == src || a != b) return complain("CHECK: CopyResource entre tipos %u y %u", a, b);
    if (a == D3D11_RESOURCE_DIMENSION_BUFFER) {
        D3D11_BUFFER_DESC x, y;
        static_cast<ID3D11Buffer*>(dst)->GetDesc(&x), static_cast<ID3D11Buffer*>(src)->GetDesc(&y);
        if (x.ByteWidth != y.ByteWidth) complain("CHECK: CopyResource de %u bytes a %u", y.ByteWidth, x.ByteWidth);
    } else if (a == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC x, y;
        static_cast<ID3D11Texture2D*>(dst)->GetDesc(&x), static_cast<ID3D11Texture2D*>(src)->GetDesc(&y);
        if (x.Width != y.Width || x.Height != y.Height || x.MipLevels != y.MipLevels || x.ArraySize != y.ArraySize || x.SampleDesc.Count != y.SampleDesc.Count || x.Format != y.Format)
            complain("CHECK: CopyResource de %ux%u f%u mips %u capas %u a %ux%u f%u mips %u capas %u", y.Width, y.Height, y.Format, y.MipLevels, y.ArraySize, x.Width, x.Height, x.Format, x.MipLevels, x.ArraySize);
    }
}
