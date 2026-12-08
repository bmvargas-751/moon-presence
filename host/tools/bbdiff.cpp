// bbdiff: comprueba el traductor con DS3. Ejecuta por software (WARP) el shader de DS3 PS4 traducido por hlsl.py y el que
// compiló From para PC, con las mismas constantes, texturas y vértices, y compara lo que sale. No toca la gráfica.
// Uso: bbdiff.exe <pares.tsv de tools/shaders/pairs.py> <salida.tsv> [filtro de nombre] [cuántos valores distintos enseñar]
#include <windows.h>
#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

using std::string;
typedef unsigned u32;
typedef std::vector<unsigned char> Bytes;
static const IID kReflection = {0x8d536ca1, 0x0cca, 0x4956, {0xa8, 0x37, 0x78, 0x69, 0x63, 0x75, 0x55, 0x84}};
static ID3D11Device* g_dev;
static ID3D11DeviceContext* g_ctx;
static decltype(&D3DCompile) g_compile;
static HRESULT(WINAPI* g_reflect)(LPCVOID, SIZE_T, REFIID, void**);
static const u32 SIDE = 16, VERTS = 24, INST = 2, RECORDS = 256;
static string g_why, g_note;  // g_note: lo que se compara a pesar de todo (se anota en el detalle)
#define FAIL(...) do { char b_[300]; snprintf(b_, sizeof b_, __VA_ARGS__); g_why = b_; return false; } while (0)

static bool read(const string& path, Bytes& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END), out.resize(size_t(ftell(f))), fseek(f, 0, SEEK_SET);
    size_t n = fread(out.data(), 1, out.size(), f);
    fclose(f);
    return n == out.size();
}
// ---- Valores: dependen del nombre, de la posición y de la ronda; nunca del lado.
static int g_round;
static u32 mix(const string& s, u32 k) {
    u32 h = 2166136261u ^ u32(g_round * 7919);
    for (char c : s) h = (h ^ u32((unsigned char)c)) * 16777619u;
    h ^= k * 2654435761u, h ^= h >> 15, h *= 2246822519u, h ^= h >> 13, h *= 3266489917u;
    return h ^ h >> 16;
}
static float real(const string& s, u32 k) {
    float f = float(mix(s, k) >> 8) / 16777216.0f;
    return g_round == 0 ? f : g_round == 1 ? f * 2 - 1 : f * 6 - 3;
}
static u32 whole(const string& s, u32 k) { return mix(s, k) % (g_round == 0 ? 2 : 4); }

struct Element { string name; u32 reg, sv, type, mask, used; };
struct Bind { string name; D3D11_SHADER_INPUT_BIND_DESC d; };
struct Shader {
    Bytes code;
    ID3D11ShaderReflection* r = nullptr;
    D3D11_SHADER_DESC d{};
    std::vector<Element> in, out;
    std::vector<Bind> binds;
    std::map<string, string> names;  // ranura o semántica de PS4 -> nombre común
    ~Shader() { if (r) r->Release(); }
    string common(const string& k) const { auto i = names.find(k); return i == names.end() ? k : i->second; }
};
static string upper(string s) { for (char& c : s) c = char(toupper(c)); return s; }
static bool load(Shader& s) {
    if (FAILED(g_reflect(s.code.data(), s.code.size(), kReflection, reinterpret_cast<void**>(&s.r)))) FAIL("sin reflexión");
    s.r->GetDesc(&s.d);
    D3D11_SIGNATURE_PARAMETER_DESC p;
    auto make = [&] { return Element{s.common(upper(p.SemanticName) + std::to_string(p.SemanticIndex)), p.Register, u32(p.SystemValueType), u32(p.ComponentType), p.Mask, p.ReadWriteMask}; };
    for (u32 i = 0; i < s.d.InputParameters; i++) s.r->GetInputParameterDesc(i, &p), s.in.push_back(make());
    for (u32 i = 0; i < s.d.OutputParameters; i++) s.r->GetOutputParameterDesc(i, &p), s.out.push_back(make());
    for (u32 i = 0; i < s.d.BoundResources; i++) {
        Bind b;
        s.r->GetResourceBindingDesc(i, &b.d);
        char kind = b.d.Type == D3D_SIT_CBUFFER ? 'b' : b.d.Type == D3D_SIT_SAMPLER ? 's' : b.d.Type == D3D_SIT_TEXTURE || b.d.Type == D3D_SIT_STRUCTURED || b.d.Type == D3D_SIT_BYTEADDRESS || b.d.Type == D3D_SIT_TBUFFER ? 't' : 'u';
        b.name = s.names.empty() ? string(b.d.Name) : s.common(kind + std::to_string(b.d.BindPoint));
        s.binds.push_back(b);
    }
    return true;
}
// Rellena según los tipos que declara From. cb: con las reglas de alineación de un búfer de constantes.
static u32 fill(ID3D11ShaderReflectionType* t, const string& name, Bytes& out, u32 at, bool cb) {
    D3D11_SHADER_TYPE_DESC d;
    t->GetDesc(&d);
    u32 one = 0, n = std::max(1u, d.Elements);
    auto put = [&](u32 p, u32 v) { if (p + 4 <= out.size()) memcpy(&out[p], &v, 4); };
    for (u32 e = 0, stride = 0; e < n; e++) {
        u32 base = at + e * stride;
        if (d.Class == D3D_SVC_STRUCT) {
            one = 0;
            for (u32 m = 0; m < d.Members; m++) {
                D3D11_SHADER_TYPE_DESC md;
                ID3D11ShaderReflectionType* mt = t->GetMemberTypeByIndex(m);
                mt->GetDesc(&md);
                one = std::max(one, md.Offset + fill(mt, name + "." + t->GetMemberTypeName(m), out, base + md.Offset, cb));
            }
        } else {
            bool matrix = d.Class == D3D_SVC_MATRIX_ROWS || d.Class == D3D_SVC_MATRIX_COLUMNS;
            u32 rows = !matrix ? 1 : d.Class == D3D_SVC_MATRIX_ROWS ? d.Rows : d.Columns, cols = !matrix ? std::max(1u, d.Columns) : d.Class == D3D_SVC_MATRIX_ROWS ? d.Columns : d.Rows, pitch = cb ? 16 : cols * 4;
            one = (rows - 1) * pitch + cols * 4;
            for (u32 r = 0; r < rows; r++)
                for (u32 c = 0; c < cols; c++) {
                    u32 k = base - at + r * 16 + c, v;
                    float f = real(name, k);
                    if (d.Type == D3D_SVT_FLOAT) memcpy(&v, &f, 4);
                    else v = d.Type == D3D_SVT_BOOL ? mix(name, k) & 1 : whole(name, k);
                    put(base + r * pitch + c * 4, v);
                }
        }
        stride = cb ? (one + 15) / 16 * 16 : one;
        if (e == n - 1) return e * stride + one;
    }
    return one;
}
static void noise(Bytes& b, const string& name, bool integers) {
    for (u32 i = 0; i + 4 <= b.size(); i += 4) {
        float f = real(name, i);
        u32 v = whole(name, i);
        memcpy(&b[i], integers ? static_cast<void*>(&v) : &f, 4);
    }
}
struct Keep {  // suelta lo creado para un par
    std::vector<IUnknown*> v;
    template <class T> T* operator()(T* p) { if (p) v.push_back(p); return p; }
    ~Keep() { for (IUnknown* p : v) p->Release(); }
};
struct Made { ID3D11ShaderResourceView* srv = nullptr; ID3D11Buffer* cb = nullptr; };
static const Bind* find(const Shader& s, const string& name) {
    for (const Bind& b : s.binds) if (b.name == name) return &b;
    return nullptr;
}
static ID3D11Buffer* buffer(Keep& keep, const Bytes& data, u32 bind, u32 misc, u32 stride) {
    D3D11_BUFFER_DESC d{u32(data.size()), D3D11_USAGE_DEFAULT, bind, 0, misc, stride};
    D3D11_SUBRESOURCE_DATA s{data.data(), 0, 0};
    ID3D11Buffer* b = nullptr;
    g_dev->CreateBuffer(&d, &s, &b);
    return keep(b);
}
static Bytes records(const Shader& pc, const Bind& b, u32 stride) {
    Bytes data(stride * RECORDS);
    noise(data, b.name, false);
    ID3D11ShaderReflectionConstantBuffer* c = pc.r->GetConstantBufferByName(b.d.Name);
    D3D11_SHADER_BUFFER_DESC cd;
    if (c && SUCCEEDED(c->GetDesc(&cd)) && cd.Variables)
        for (u32 i = 0; i < RECORDS; i++) fill(c->GetVariableByIndex(0)->GetType(), b.name + std::to_string(i), data, i * stride, false);
    return data;
}
// Un tbuffer de From, con las reglas de un búfer de constantes. El mismo tamaño en los dos lados, para que leer
// fuera dé 0 en ambos; unit: el paso del búfer estructurado de PS4, que ha de caber justo.
static Bytes tbuffer(const Shader& pc, const Bind& t, u32 unit) {
    ID3D11ShaderReflectionConstantBuffer* c = pc.r->GetConstantBufferByName(t.d.Name);
    D3D11_SHADER_BUFFER_DESC cd;
    c->GetDesc(&cd);
    u32 size = (cd.Size + 15) / 16 * 16;
    while (size % unit) size += 16;
    Bytes data(size);
    noise(data, t.d.Name, false);
    for (u32 i = 0; i < cd.Variables; i++) {
        D3D11_SHADER_VARIABLE_DESC vd;
        c->GetVariableByIndex(i)->GetDesc(&vd);
        fill(c->GetVariableByIndex(i)->GetType(), vd.Name, data, vd.StartOffset, true);
    }
    return data;
}
// El tbuffer de From que guarda la variable name: en PS4 es un búfer suelto con ese nombre (VT_aForceParam).
static const Bind* holder(const Shader& pc, const string& name) {
    for (const Bind& b : pc.binds) {
        if (b.d.Type != D3D_SIT_TBUFFER) continue;
        ID3D11ShaderReflectionConstantBuffer* c = pc.r->GetConstantBufferByName(b.d.Name);
        D3D11_SHADER_BUFFER_DESC cd;
        if (!c || FAILED(c->GetDesc(&cd))) continue;
        for (u32 i = 0; i < cd.Variables; i++) {
            D3D11_SHADER_VARIABLE_DESC vd;
            if (SUCCEEDED(c->GetVariableByIndex(i)->GetDesc(&vd)) && name == vd.Name) return &b;
        }
    }
    return nullptr;
}
// Multimuestra: no se puede crear con datos, así que se dibuja un valor por muestra que depende del nombre y la ronda.
static bool multisample(Keep& keep, const Bind& b, ID3D11ShaderResourceView** out) {
    u32 n = b.d.NumSamples ? b.d.NumSamples : 4;
    char src[900];
    snprintf(src, sizeof src,
             "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1); }\n"
             "float4 ps(float4 p : SV_Position, uint s : SV_SampleIndex) : SV_Target {\n"
             " uint h = (uint(p.x) * 73856093u) ^ (uint(p.y) * 19349663u) ^ (s * 83492791u) ^ %uu;\n"
             " h ^= h >> 15; h *= 2246822519u; h ^= h >> 13; h *= 3266489917u; h ^= h >> 16;\n"
             " return float4(h & 255u, h >> 8 & 255u, h >> 16 & 255u, h >> 24) / 255.0;\n}\n", mix(b.name, 0));
    ID3DBlob *vc = nullptr, *pcode = nullptr, *err = nullptr;
    if (FAILED(g_compile(src, strlen(src), "ms", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vc, &err)) ||
        FAILED(g_compile(src, strlen(src), "ms", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &pcode, &err))) FAIL("multimuestra: %s", err ? static_cast<char*>(err->GetBufferPointer()) : "");
    keep(vc), keep(pcode);
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    g_dev->CreateVertexShader(vc->GetBufferPointer(), vc->GetBufferSize(), nullptr, &vs), keep(vs);
    g_dev->CreatePixelShader(pcode->GetBufferPointer(), pcode->GetBufferSize(), nullptr, &ps), keep(ps);
    D3D11_TEXTURE2D_DESC d{16, 16, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {n, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D* t = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &t)) || !keep(t) || FAILED(g_dev->CreateRenderTargetView(t, nullptr, &rtv))) FAIL("textura de %u muestras", n);
    keep(rtv);
    D3D11_VIEWPORT vp{0, 0, 16, 16, 0, 1};
    g_ctx->ClearState();
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST), g_ctx->VSSetShader(vs, nullptr, 0), g_ctx->PSSetShader(ps, nullptr, 0);
    g_ctx->RSSetViewports(1, &vp), g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    g_ctx->Draw(3, 0);
    g_ctx->ClearState();
    return SUCCEEDED(g_dev->CreateShaderResourceView(t, nullptr, out)) && keep(*out);
}
static bool texture(Keep& keep, const Bind& b, bool depth, ID3D11ShaderResourceView** out) {
    u32 dim = b.d.Dimension;
    if (dim == D3D_SRV_DIMENSION_TEXTURE2DMS) return multisample(keep, b, out);
    bool ints = b.d.ReturnType == D3D_RETURN_TYPE_UINT || b.d.ReturnType == D3D_RETURN_TYPE_SINT;
    DXGI_FORMAT f = b.d.ReturnType == D3D_RETURN_TYPE_UINT ? DXGI_FORMAT_R32G32B32A32_UINT : ints ? DXGI_FORMAT_R32G32B32A32_SINT : depth ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
    u32 px = depth && !ints ? 4 : 16, layers = dim == D3D_SRV_DIMENSION_TEXTURECUBE ? 6 : dim == D3D_SRV_DIMENSION_TEXTURECUBEARRAY ? 24 : dim == D3D_SRV_DIMENSION_TEXTURE2DARRAY ? 4 : 1, mips = 5;
    int saved = g_round;
    g_round = 0;  // las texturas, siempre entre 0 y 1
    std::vector<Bytes> data;
    std::vector<D3D11_SUBRESOURCE_DATA> init;
    bool volume = dim == D3D_SRV_DIMENSION_TEXTURE3D;
    if (dim == D3D_SRV_DIMENSION_BUFFER || dim == D3D_SRV_DIMENSION_BUFFEREX) {
        Bytes d(16 * RECORDS);
        noise(d, b.name, ints);
        g_round = saved;
        ID3D11Buffer* r = buffer(keep, d, D3D11_BIND_SHADER_RESOURCE, 0, 0);
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = f == DXGI_FORMAT_R32_FLOAT ? DXGI_FORMAT_R32G32B32A32_FLOAT : f, v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER, v.Buffer.NumElements = RECORDS;
        return SUCCEEDED(g_dev->CreateShaderResourceView(r, &v, out)) && keep(*out);
    }
    for (u32 l = 0; l < layers; l++)
        for (u32 m = 0; m < mips; m++) {
            u32 w = 16 >> m;
            data.emplace_back(w * w * (volume ? w : 1) * px);
            noise(data.back(), b.name + "/" + std::to_string(l) + "/" + std::to_string(m), ints);
        }
    g_round = saved;
    for (u32 l = 0; l < layers; l++)
        for (u32 m = 0; m < mips; m++) init.push_back({data[l * mips + m].data(), (16u >> m) * px, (16u >> m) * (16u >> m) * px});
    ID3D11Resource* r = nullptr;
    if (volume) {
        D3D11_TEXTURE3D_DESC d{16, 16, 16, mips, f, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        ID3D11Texture3D* t = nullptr;
        g_dev->CreateTexture3D(&d, init.data(), &t), r = t;
    } else if (dim == D3D_SRV_DIMENSION_TEXTURE2D || dim == D3D_SRV_DIMENSION_TEXTURE2DARRAY || dim == D3D_SRV_DIMENSION_TEXTURECUBE || dim == D3D_SRV_DIMENSION_TEXTURECUBEARRAY) {
        D3D11_TEXTURE2D_DESC d{16, 16, mips, layers, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, layers % 6 == 0 ? u32(D3D11_RESOURCE_MISC_TEXTURECUBE) : 0};
        ID3D11Texture2D* t = nullptr;
        g_dev->CreateTexture2D(&d, init.data(), &t), r = t;
    } else FAIL("textura de dimensión %u", dim);
    if (!keep(r)) FAIL("no se crea la textura %s", b.name.c_str());
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = f, v.ViewDimension = D3D11_SRV_DIMENSION(dim);
    if (dim == D3D_SRV_DIMENSION_TEXTURE2DARRAY) v.Texture2DArray = {0, mips, 0, layers};
    else if (dim == D3D_SRV_DIMENSION_TEXTURECUBEARRAY) v.TextureCubeArray = {0, mips, 0, layers / 6};
    else v.Texture2D = {0, mips};
    return SUCCEEDED(g_dev->CreateShaderResourceView(r, &v, out)) && keep(*out);
}
struct Set { ID3D11Buffer* cb[14]{}; ID3D11ShaderResourceView* srv[128]{}; ID3D11SamplerState* smp[16]{}; };
static bool inputs(Keep& keep, const Shader& pc, const Shader& s, std::map<string, Made>& made, Set& o) {
    static ID3D11SamplerState *plain, *cmp;
    if (!plain) {
        D3D11_SAMPLER_DESC d{D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, 0, 1, D3D11_COMPARISON_NEVER, {}, 0, 100};
        g_dev->CreateSamplerState(&d, &plain);
        d.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR, d.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        g_dev->CreateSamplerState(&d, &cmp);
    }
    bool compares = false;
    for (const Bind& b : pc.binds) compares |= b.d.Type == D3D_SIT_SAMPLER && b.d.uFlags & D3D_SIF_COMPARISON_SAMPLER;
    for (const Bind& b : s.binds) {
        if (b.d.Type == D3D_SIT_SAMPLER) { for (u32 k = 0; k < b.d.BindCount; k++) o.smp[b.d.BindPoint + k] = b.d.uFlags & D3D_SIF_COMPARISON_SAMPLER ? cmp : plain; continue; }
        bool cb = b.d.Type == D3D_SIT_CBUFFER, st = b.d.Type == D3D_SIT_STRUCTURED, tex = b.d.Type == D3D_SIT_TEXTURE, tb = b.d.Type == D3D_SIT_TBUFFER;
        if (!cb && !st && !tex && !tb) continue;
        Made& m = made[(cb ? "cb " : "t ") + b.name];
        const Bind* ref = find(pc, b.name);
        const Bind* host = ref || !st ? nullptr : holder(pc, b.name);
        if (!m.cb && !m.srv) {
            if (!ref && !host && !cb) FAIL("From no usa %s", b.name.c_str());
            if (!ref && !host) {  // constantes que From no usa: se dan igual, y se anota
                Bytes data(65536);
                noise(data, b.name, false);
                m.cb = buffer(keep, data, D3D11_BIND_CONSTANT_BUFFER, 0, 0);
                if (g_note.find(b.name) == string::npos) g_note += " From no usa " + b.name + ";";
            } else if (tb || host) {  // los mismos bytes: búfer tipado para From, estructurado para PS4
                Bytes data = tbuffer(pc, tb ? *ref : *host, st ? b.d.NumSamples : 16);
                D3D11_SHADER_RESOURCE_VIEW_DESC v{};
                v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                if (st) v.Format = DXGI_FORMAT_UNKNOWN, v.Buffer.NumElements = u32(data.size()) / b.d.NumSamples;
                else v.Format = DXGI_FORMAT_R32G32B32A32_UINT, v.Buffer.NumElements = u32(data.size()) / 16;
                ID3D11Buffer* r = buffer(keep, data, D3D11_BIND_SHADER_RESOURCE, st ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0, st ? b.d.NumSamples : 0);
                if (!r || FAILED(g_dev->CreateShaderResourceView(r, &v, &m.srv))) FAIL("no se crea %s", b.name.c_str());
                keep(m.srv);
            } else if (cb) {
                Bytes data(65536);
                noise(data, b.name, false);
                ID3D11ShaderReflectionConstantBuffer* c = pc.r->GetConstantBufferByName(ref->d.Name);
                D3D11_SHADER_BUFFER_DESC cd;
                c->GetDesc(&cd);
                for (u32 i = 0; i < cd.Variables; i++) {
                    D3D11_SHADER_VARIABLE_DESC vd;
                    c->GetVariableByIndex(i)->GetDesc(&vd);
                    fill(c->GetVariableByIndex(i)->GetType(), vd.Name, data, vd.StartOffset, true);
                }
                m.cb = buffer(keep, data, D3D11_BIND_CONSTANT_BUFFER, 0, 0);
            } else if (ref->d.Type == D3D_SIT_STRUCTURED) {
                ID3D11Buffer* r = buffer(keep, records(pc, *ref, ref->d.NumSamples), D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, ref->d.NumSamples);
                if (!r || FAILED(g_dev->CreateShaderResourceView(r, nullptr, &m.srv))) FAIL("no se crea %s", b.name.c_str());
                keep(m.srv);
            } else {
                string n = upper(b.name);
                if (!texture(keep, *ref, compares && (n.find("SHADOW") != string::npos || n.find("DEPTH") != string::npos), &m.srv)) { if (g_why.empty()) g_why = "textura " + b.name; return false; }
            }
        }
        if (cb) o.cb[b.d.BindPoint] = m.cb;
        else {
            if (ref && (ref->d.Type != b.d.Type || ref->d.Dimension != b.d.Dimension || (st && ref->d.NumSamples != b.d.NumSamples))) FAIL("TIPO distinto en %s: From %d/%d/%u, aquí %d/%d/%u", b.name.c_str(), ref->d.Type, ref->d.Dimension, ref->d.NumSamples, b.d.Type, b.d.Dimension, b.d.NumSamples);
            o.srv[b.d.BindPoint] = m.srv;
        }
    }
    return true;
}
typedef std::map<string, std::vector<float>> Result;  // salida -> valores, 4 por píxel o vértice
static Bytes fetch(Keep& keep, ID3D11Resource* src, u32 bytes_per_row, u32 rows) {
    Bytes o;
    D3D11_RESOURCE_DIMENSION dim;
    src->GetType(&dim);
    ID3D11Resource* st = nullptr;
    u32 h = 0;  // en 3D, filas por capa
    if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
        D3D11_BUFFER_DESC d;
        static_cast<ID3D11Buffer*>(src)->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ, bytes_per_row = d.ByteWidth, rows = 1;
        ID3D11Buffer* b = nullptr;
        g_dev->CreateBuffer(&d, nullptr, &b), st = b;
    } else if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE3D) {
        D3D11_TEXTURE3D_DESC d;
        static_cast<ID3D11Texture3D*>(src)->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ, rows = d.Height * d.Depth, h = d.Height;
        ID3D11Texture3D* t = nullptr;
        g_dev->CreateTexture3D(&d, nullptr, &t), st = t;
    } else {
        D3D11_TEXTURE2D_DESC d;
        static_cast<ID3D11Texture2D*>(src)->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* t = nullptr;
        g_dev->CreateTexture2D(&d, nullptr, &t), st = t;
    }
    keep(st);
    D3D11_MAPPED_SUBRESOURCE m;
    g_ctx->CopyResource(st, src);
    if (FAILED(g_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) return o;
    for (u32 r = 0; r < rows; r++) {  // en 3D, las filas de cada capa seguidas
        unsigned char* at = static_cast<unsigned char*>(m.pData) + (h ? r / h * m.DepthPitch + r % h * m.RowPitch : r * m.RowPitch);
        o.insert(o.end(), at, at + bytes_per_row);
    }
    g_ctx->Unmap(st, 0);
    return o;
}
static u32 count(u32 mask) { return u32(__builtin_popcount(mask)); }
static bool pixel(const Shader& pc, const Shader& s, std::map<string, Made>& made, Keep& keep, Result& out) {
    // Un VS a medida: mismas semánticas y registros que pide el PS, con valores por vértice.
    string src = "struct O {\n", body;
    std::vector<Element> in = s.in;
    std::stable_sort(in.begin(), in.end(), [](auto& a, auto& b) { return a.reg != b.reg ? a.reg < b.reg : a.mask < b.mask; });
    bool pos = false;
    const char* types[] = {"float", "uint", "int", "float"};
    for (size_t i = 0; i < in.size(); i++) {
        const Element& e = in[i];
        if (e.sv == D3D_NAME_IS_FRONT_FACE || e.sv == D3D_NAME_SAMPLE_INDEX || e.sv == D3D_NAME_PRIMITIVE_ID) continue;
        string v = "a" + std::to_string(i), sem;
        for (const Element& x : s.in) if (&x - &s.in[0] >= 0 && x.name == e.name) { D3D11_SIGNATURE_PARAMETER_DESC p; s.r->GetInputParameterDesc(u32(&x - &s.in[0]), &p); sem = p.SemanticName + std::to_string(p.SemanticIndex); }
        if (e.sv == D3D_NAME_POSITION) { src += " float4 pos : SV_Position;\n", pos = true; continue; }
        bool whole_type = false, clip = e.sv == D3D_NAME_CLIP_DISTANCE;
        for (const Element& x : pc.in) whole_type |= x.name == e.name && x.type != D3D_REGISTER_COMPONENT_FLOAT32;
        u32 n = count(e.mask);
        src += string(" ") + (e.type == 3 ? "" : "nointerpolation ") + types[e.type & 3] + std::to_string(n) + " " + v + " : " + sem + ";\n";
        for (u32 c = 0; c < n; c++) {
            string t;
            for (u32 k = 0; k < 3; k++) {
                char b[40];
                u32 bits = whole(e.name, c);  // el mismo entero en los tres vértices
                float f = clip ? 1 : real(e.name, whole_type ? c : c + 8 * k);
                if (!whole_type) memcpy(&bits, &f, 4);
                snprintf(b, sizeof b, "%s%uu", k ? ", " : "", bits), t += b;
            }
            body += " { uint3 t = uint3(" + t + "); o." + v + "[" + std::to_string(c) + "] = as" + types[e.type & 3] + "(t[id]); }\n";
        }
    }
    if (!pos) src += " float4 pos : SV_Position;\n";
    src += "};\nO main(uint id : SV_VertexID) {\n O o;\n" + body + " o.pos = float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0.2 + 0.25 * id, 1) * 2;\n return o;\n}\n";
    ID3DBlob *code = nullptr, *err = nullptr;
    if (FAILED(g_compile(src.data(), src.size(), "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, &err))) FAIL("VS a medida: %s", static_cast<char*>(err->GetBufferPointer()));
    keep(code);
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    g_dev->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs), keep(vs);
    if (FAILED(g_dev->CreatePixelShader(s.code.data(), s.code.size(), nullptr, &ps))) FAIL("CreatePixelShader");
    keep(ps);
    Shader made_vs;  // los registros del VS han de ser los del PS
    made_vs.code.assign(static_cast<unsigned char*>(code->GetBufferPointer()), static_cast<unsigned char*>(code->GetBufferPointer()) + code->GetBufferSize()), made_vs.names = s.names;
    if (!load(made_vs)) return false;
    for (const Element& e : in)
        for (const Element& x : made_vs.out) if (x.name == e.name && (x.reg != e.reg || x.mask != e.mask)) FAIL("registros de %s", e.name.c_str());
    Set set;
    if (!inputs(keep, pc, s, made, set)) return false;
    ID3D11Texture2D* rt[9]{};
    ID3D11RenderTargetView* rtv[8]{};
    ID3D11DepthStencilView* dsv = nullptr;
    u32 targets = 0;
    bool depth = false;
    for (const Element& e : pc.out) {
        if (e.name.rfind("SV_TARGET", 0) == 0) targets |= 1u << atoi(e.name.c_str() + 9);
        else if (e.name.rfind("SV_DEPTH", 0) == 0) depth = true;
        if (e.type != D3D_REGISTER_COMPONENT_FLOAT32) FAIL("salida entera");
    }
    const float clear[4] = {-77, -77, -77, -77};
    for (u32 i = 0; i < 9; i++) {
        if (i < 8 ? !(targets >> i & 1) : !depth) continue;
        D3D11_TEXTURE2D_DESC d{SIDE, SIDE, 1, 1, i < 8 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, u32(i < 8 ? D3D11_BIND_RENDER_TARGET : D3D11_BIND_DEPTH_STENCIL), 0, 0};
        g_dev->CreateTexture2D(&d, nullptr, &rt[i]), keep(rt[i]);
        if (i < 8) g_dev->CreateRenderTargetView(rt[i], nullptr, &rtv[i]), keep(rtv[i]), g_ctx->ClearRenderTargetView(rtv[i], clear);
        else g_dev->CreateDepthStencilView(rt[i], nullptr, &dsv), keep(dsv), g_ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 0.987f, 0);
    }
    static ID3D11RasterizerState* rs;
    static ID3D11DepthStencilState* ds;
    if (!rs) {
        D3D11_RASTERIZER_DESC r{D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, FALSE};
        D3D11_DEPTH_STENCIL_DESC z{TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_ALWAYS, FALSE, 0, 0, {}, {}};
        z.FrontFace = z.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS};
        g_dev->CreateRasterizerState(&r, &rs), g_dev->CreateDepthStencilState(&z, &ds);
    }
    D3D11_VIEWPORT vp{0, 0, float(SIDE), float(SIDE), 0, 1};
    g_ctx->ClearState();
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST), g_ctx->VSSetShader(vs, nullptr, 0), g_ctx->PSSetShader(ps, nullptr, 0);
    g_ctx->PSSetConstantBuffers(0, 14, set.cb), g_ctx->PSSetShaderResources(0, 128, set.srv), g_ctx->PSSetSamplers(0, 16, set.smp);
    g_ctx->RSSetState(rs), g_ctx->RSSetViewports(1, &vp), g_ctx->OMSetRenderTargets(8, rtv, dsv), g_ctx->OMSetDepthStencilState(ds, 0);
    g_ctx->Draw(3, 0);
    g_ctx->ClearState();
    for (u32 i = 0; i < 9; i++) {
        if (!rt[i]) continue;
        Bytes b = fetch(keep, rt[i], SIDE * (i < 8 ? 16 : 4), SIDE);
        auto& v = out[i < 8 ? "SV_TARGET" + std::to_string(i) : "SV_DEPTH0"];
        if (i < 8) v.resize(b.size() / 4), memcpy(v.data(), b.data(), b.size());
        else for (size_t k = 0; k + 4 <= b.size(); k += 4) { float f; memcpy(&f, &b[k], 4); v.insert(v.end(), {f, 0, 0, 0}); }
    }
    return true;
}
static bool vertex(const Shader& pc, const Shader& s, std::map<string, Made>& made, Keep& keep, Result& out) {
    std::vector<D3D11_INPUT_ELEMENT_DESC> layout;
    std::vector<string> sems;
    sems.reserve(64);
    Bytes data(16 * 32 * VERTS);
    u32 at = 0;
    for (u32 i = 0; i < s.d.InputParameters; i++) {
        D3D11_SIGNATURE_PARAMETER_DESC p;
        s.r->GetInputParameterDesc(i, &p);
        if (p.SystemValueType) continue;
        const Element* ref = nullptr;
        for (const Element& x : pc.in) if (x.name == s.in[i].name) ref = &x;
        if (!ref && p.ReadWriteMask && g_note.find(s.in[i].name) == string::npos) g_note += " From no lee " + s.in[i].name + ";";
        u32 type = ref ? ref->type : u32(p.ComponentType), mask = ref ? ref->mask : 15;
        for (u32 v = 0; v < VERTS; v++)
            for (u32 c = 0; c < 4; c++) {
                float f = mask >> c & 1 ? real(s.in[i].name, v * 4 + c) : c == 3;
                u32 n = mask >> c & 1 ? whole(s.in[i].name, v * 4 + c) : c == 3;
                memcpy(&data[(v * 32 + at) * 16 + c * 4], type == 3 ? static_cast<void*>(&f) : &n, 4);
            }
        sems.push_back(p.SemanticName);
        layout.push_back({sems.back().c_str(), p.SemanticIndex, type == 3 ? DXGI_FORMAT_R32G32B32A32_FLOAT : type == 1 ? DXGI_FORMAT_R32G32B32A32_UINT : DXGI_FORMAT_R32G32B32A32_SINT, 0, at++ * 16, D3D11_INPUT_PER_VERTEX_DATA, 0});
    }
    ID3D11InputLayout* il = nullptr;
    if (!layout.empty() && FAILED(g_dev->CreateInputLayout(layout.data(), u32(layout.size()), s.code.data(), s.code.size(), &il))) FAIL("CreateInputLayout");
    keep(il);
    std::vector<D3D11_SO_DECLARATION_ENTRY> so;
    std::vector<const Element*> outs;
    std::vector<string> names;
    names.reserve(64);
    u32 stride = 0;
    for (u32 i = 0; i < s.d.OutputParameters; i++) {
        D3D11_SIGNATURE_PARAMETER_DESC p;
        s.r->GetOutputParameterDesc(i, &p);
        names.push_back(p.SemanticName);
        so.push_back({0, names.back().c_str(), p.SemanticIndex, 0, BYTE(count(p.Mask)), 0});
        outs.push_back(&s.out[i]), stride += count(p.Mask) * 4;
    }
    ID3D11VertexShader* vs = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    if (FAILED(g_dev->CreateVertexShader(s.code.data(), s.code.size(), nullptr, &vs))) FAIL("CreateVertexShader");
    keep(vs);
    if (FAILED(g_dev->CreateGeometryShaderWithStreamOutput(s.code.data(), s.code.size(), so.data(), u32(so.size()), &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gs))) FAIL("salida a búfer");
    keep(gs);
    Set set;
    if (!inputs(keep, pc, s, made, set)) return false;
    Bytes zero(stride * VERTS * INST);
    ID3D11Buffer *vb = buffer(keep, data, D3D11_BIND_VERTEX_BUFFER, 0, 0), *sb = buffer(keep, zero, D3D11_BIND_STREAM_OUTPUT, 0, 0);
    u32 step = 16 * 32, off = 0;
    g_ctx->ClearState();
    g_ctx->IASetInputLayout(il), g_ctx->IASetVertexBuffers(0, 1, &vb, &step, &off), g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    g_ctx->VSSetShader(vs, nullptr, 0), g_ctx->GSSetShader(gs, nullptr, 0), g_ctx->SOSetTargets(1, &sb, &off);
    g_ctx->VSSetConstantBuffers(0, 14, set.cb), g_ctx->VSSetShaderResources(0, 128, set.srv), g_ctx->VSSetSamplers(0, 16, set.smp);
    g_ctx->DrawInstanced(VERTS, INST, 0, 0);
    g_ctx->ClearState();
    Bytes b = fetch(keep, sb, 0, 0);
    for (u32 v = 0, p = 0, clips = 0; v < VERTS * INST; v++, clips = 0)
        for (const Element* e : outs) {
            float f[4]{};
            memcpy(f, &b[p], count(e->mask) * 4), p += count(e->mask) * 4;
            if (e->sv == D3D_NAME_CLIP_DISTANCE) {  // juntas o separadas, van en orden
                for (u32 c = 0; c < count(e->mask); c++) out["recorte " + std::to_string(clips++)].push_back(f[c]);
                continue;
            }
            auto& o = out[e->name];
            o.insert(o.end(), f, f + 4);
        }
    return true;
}
static bool compute(const Shader& pc, const Shader& s, std::map<string, Made>& made, Keep& keep, Result& out) {
    Set set;
    if (!inputs(keep, pc, s, made, set)) return false;
    ID3D11ComputeShader* cs = nullptr;
    if (FAILED(g_dev->CreateComputeShader(s.code.data(), s.code.size(), nullptr, &cs))) FAIL("CreateComputeShader");
    keep(cs);
    ID3D11UnorderedAccessView* uav[8]{};
    ID3D11Resource* res[8]{};
    string names[8];
    UINT start[8];
    std::fill(start, start + 8, 100);
    u32 strides[8]{};
    for (const Bind& b : s.binds) {
        if (b.d.Type < D3D_SIT_UAV_RWTYPED || b.d.Type == D3D_SIT_STRUCTURED || b.d.Type == D3D_SIT_BYTEADDRESS) continue;
        u32 at = b.d.BindPoint;
        const Bind* ref = find(pc, b.name);
        if (!ref) FAIL("From no escribe en %s", b.name.c_str());
        D3D11_UNORDERED_ACCESS_VIEW_DESC v{};
        if (b.d.Type == D3D_SIT_UAV_RWTYPED && b.d.Dimension == D3D_SRV_DIMENSION_TEXTURE2D) {
            bool ints = ref->d.ReturnType == D3D_RETURN_TYPE_UINT || ref->d.ReturnType == D3D_RETURN_TYPE_SINT;
            D3D11_TEXTURE2D_DESC d{64, 64, 1, 1, ints ? DXGI_FORMAT_R32G32B32A32_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0};
            Bytes zero(64 * 64 * 16);
            D3D11_SUBRESOURCE_DATA init{zero.data(), 64 * 16, 0};
            ID3D11Texture2D* t = nullptr;
            g_dev->CreateTexture2D(&d, &init, &t), res[at] = keep(t);
            if (!t || FAILED(g_dev->CreateUnorderedAccessView(t, nullptr, &uav[at]))) FAIL("UAV %s", b.name.c_str());
        } else if (b.d.Type == D3D_SIT_UAV_RWTYPED && b.d.Dimension == D3D_SRV_DIMENSION_TEXTURE3D && ref->d.Dimension == D3D_SRV_DIMENSION_TEXTURE3D) {
            bool ints = ref->d.ReturnType == D3D_RETURN_TYPE_UINT || ref->d.ReturnType == D3D_RETURN_TYPE_SINT;
            D3D11_TEXTURE3D_DESC d{64, 64, 64, 1, ints ? DXGI_FORMAT_R32G32B32A32_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0};
            Bytes zero(64 * 64 * 64 * 16);
            D3D11_SUBRESOURCE_DATA init{zero.data(), 64 * 16, 64 * 64 * 16};
            ID3D11Texture3D* t = nullptr;
            g_dev->CreateTexture3D(&d, &init, &t), res[at] = keep(t);
            if (!t || FAILED(g_dev->CreateUnorderedAccessView(t, nullptr, &uav[at]))) FAIL("UAV %s", b.name.c_str());
        } else if (ref->d.Type == D3D_SIT_UAV_RWTYPED || ref->d.Type == D3D_SIT_UAV_RWBYTEADDRESS) {
            bool raw = b.d.Type == D3D_SIT_UAV_RWBYTEADDRESS;
            if (ref->d.Dimension != D3D_SRV_DIMENSION_BUFFER && !raw) FAIL("UAV %s de dimensión %d", b.name.c_str(), ref->d.Dimension);
            Bytes d(4 * RECORDS);
            noise(d, b.name, ref->d.ReturnType != D3D_RETURN_TYPE_FLOAT);
            ID3D11Buffer* r = buffer(keep, d, D3D11_BIND_UNORDERED_ACCESS, raw ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS : 0, 0);
            v.Format = raw ? DXGI_FORMAT_R32_TYPELESS : ref->d.ReturnType == D3D_RETURN_TYPE_FLOAT ? DXGI_FORMAT_R32_FLOAT : ref->d.ReturnType == D3D_RETURN_TYPE_SINT ? DXGI_FORMAT_R32_SINT : DXGI_FORMAT_R32_UINT;
            v.ViewDimension = D3D11_UAV_DIMENSION_BUFFER, v.Buffer = {0, RECORDS, raw ? 1u : 0u}, res[at] = r;
            if (!r || FAILED(g_dev->CreateUnorderedAccessView(r, &v, &uav[at]))) FAIL("UAV %s", b.name.c_str());
        } else {
            u32 st = ref->d.NumSamples;
            if (b.d.NumSamples != st) FAIL("TIPO distinto en %s: paso %u en From y %u aquí", b.name.c_str(), st, b.d.NumSamples);
            ID3D11Buffer* r = buffer(keep, records(pc, *ref, st), D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, st);
            v.Format = DXGI_FORMAT_UNKNOWN, v.ViewDimension = D3D11_UAV_DIMENSION_BUFFER, res[at] = r, strides[at] = st;
            v.Buffer = {0, RECORDS, b.d.Type == D3D_SIT_UAV_APPEND_STRUCTURED || b.d.Type == D3D_SIT_UAV_CONSUME_STRUCTURED ? 2u : 4u};
            if (!r || FAILED(g_dev->CreateUnorderedAccessView(r, &v, &uav[at]))) FAIL("UAV %s", b.name.c_str());
        }
        names[at] = b.name, keep(uav[at]);
    }
    g_ctx->ClearState();
    g_ctx->CSSetShader(cs, nullptr, 0), g_ctx->CSSetConstantBuffers(0, 14, set.cb), g_ctx->CSSetShaderResources(0, 128, set.srv), g_ctx->CSSetSamplers(0, 16, set.smp);
    g_ctx->CSSetUnorderedAccessViews(0, 8, uav, start);
    g_ctx->Dispatch(1, 1, 1);
    g_ctx->ClearState();
    Bytes zero(16);
    ID3D11Buffer* n = buffer(keep, zero, D3D11_BIND_VERTEX_BUFFER, 0, 0);
    for (u32 i = 0; i < 8; i++) {
        if (!uav[i]) continue;
        Bytes b = fetch(keep, res[i], 64 * 16, 64);
        if (strides[i]) {  // el orden de lo añadido no importa: se ordenan los registros
            std::vector<Bytes> recs;
            for (size_t k = 0; k + strides[i] <= b.size(); k += strides[i]) recs.emplace_back(b.begin() + k, b.begin() + k + strides[i]);
            std::sort(recs.begin(), recs.end(), [](const Bytes& x, const Bytes& y) {
                for (size_t k = 0; k + 4 <= x.size(); k += 4) {
                    float p, q;
                    memcpy(&p, &x[k], 4), memcpy(&q, &y[k], 4);
                    if (std::isfinite(p) && std::isfinite(q) ? std::fabs(p - q) > 1e-3f * (std::fabs(p) + std::fabs(q)) : memcmp(&p, &q, 4)) return std::isfinite(p) && std::isfinite(q) ? p < q : memcmp(&p, &q, 4) < 0;
                }
                return false;
            });
            b.clear();
            for (Bytes& r : recs) b.insert(b.end(), r.begin(), r.end());
            g_ctx->CopyStructureCount(n, 0, uav[i]);
            Bytes c = fetch(keep, n, 0, 0);
            u32 k;
            memcpy(&k, c.data(), 4), out["contador " + names[i]] = {float(k), 0, 0, 0};
        }
        auto& v = out[names[i]];
        v.resize(b.size() / 4), memcpy(v.data(), b.data(), b.size());
        for (float& f : v) { u32 k; memcpy(&k, &f, 4); if (k < 0x800000) f = float(k); }  // enteros pequeños
    }
    return true;
}
int main(int argc, char** argv) {
    if (argc < 3) return printf("uso: bbdiff <pares.tsv> <salida.tsv> [filtro]\n"), 2;
    HMODULE dll = LoadLibraryA("d3dcompiler_47.dll");
    g_compile = reinterpret_cast<decltype(g_compile)>(GetProcAddress(dll, "D3DCompile"));
    g_reflect = reinterpret_cast<decltype(g_reflect)>(GetProcAddress(dll, "D3DReflect"));
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx))) return printf("sin WARP\n"), 2;
    Bytes list;
    if (!read(argv[1], list)) return printf("no se lee %s\n", argv[1]), 2;
    FILE* log = fopen(argv[2], "wb");
    u32 good = 0, bad = 0, skipped = 0;
    string all(list.begin(), list.end());
    for (size_t at = 0; at < all.size();) {  // nombre, perfil, nuestro DXBC, el de From, correspondencias
        size_t end = all.find('\n', at);
        string line = all.substr(at, end - at), f[5];
        at = end + 1;
        size_t p = 0;
        for (string& x : f) { size_t q = line.find('\t', p); x = line.substr(p, q - p), p = q == string::npos ? line.size() : q + 1; }
        if (argc > 3 && f[0].find(argv[3]) == string::npos) continue;
        Shader ours, pc;
        g_why.clear(), g_note.clear();
        string verdict, detail;
        double worst = 0;
        bool ok = read(f[2], ours.code) && read(f[3], pc.code);
        if (!ok) g_why = "no se lee";
        for (size_t a = 0; a < f[4].size();) {
            size_t b = f[4].find(',', a), e = f[4].find('=', a);
            if (b == string::npos) b = f[4].size();
            ours.names[f[4].substr(a, e - a)] = f[4].substr(e + 1, b - e - 1), a = b + 1;
        }
        ours.names["SV_DEPTH0"] = "SV_DEPTH0";
        ok = ok && load(ours) && load(pc);
        u32 blank = 0, total = 0;
        for (g_round = 0; ok && g_round < 3; g_round++) {
            Keep keep;
            std::map<string, Made> made;
            Result a, b;
            auto run = f[1][0] == 'p' ? pixel : f[1][0] == 'v' ? vertex : f[1][0] == 'c' ? compute : nullptr;
            if (!run) { g_why = "etapa " + f[1], ok = false; break; }
            if (!(ok = run(pc, pc, made, keep, b) && run(pc, ours, made, keep, a))) break;
            if (g_dev->GetDeviceRemovedReason()) return printf("WARP perdido en %s\n", f[0].c_str()), 3;
            for (auto& [name, v] : b) {
                u32 mask = 15;
                for (const Element& e : pc.out) if (e.name == name) mask = f[1][0] == 'p' ? e.mask : (1u << count(e.mask)) - 1;
                auto it = a.find(name);
                if (it == a.end() || it->second.size() != v.size()) { detail += " falta " + name, worst = 1; continue; }
                u32 n = 0, wrong = 0, first = ~0u;
                for (u32 k = 0; k < v.size(); k++) {
                    if (!(mask >> (k & 3) & 1)) continue;
                    float x = it->second[k], y = v[k];
                    total++;
                    if (!std::isfinite(y) || std::fabs(y) > 1e15f) { blank++; continue; }
                    n++;
                    if (!(std::fabs(x - y) <= 0.01f * std::max(std::fabs(x), std::fabs(y)) + 0.003f)) { wrong++; if (first == ~0u) first = k; }
                }
                if (!wrong) continue;
                if (argc > 4)  // detalle: todos los canales de cada valor distinto
                    for (u32 k = 0, shown = 0; k + 4 <= v.size() && shown < u32(atoi(argv[4])); k += 4)
                        for (u32 c = 0; c < 4; c++)
                            if (const float x = it->second[k + c], y = v[k + c]; mask >> c & 1 && std::isfinite(y) && !(std::fabs(x - y) <= 0.01f * std::max(std::fabs(x), std::fabs(y)) + 0.003f)) {
                                printf("r%d %s[%u] From %g %g %g %g | aquí %g %g %g %g\n", g_round, name.c_str(), k / 4, v[k], v[k + 1], v[k + 2], v[k + 3], it->second[k], it->second[k + 1], it->second[k + 2], it->second[k + 3]), shown++;
                                break;
                            }
                double part = double(wrong) / n;
                char t[200];
                snprintf(t, sizeof t, " r%d %s %.0f%% [%u.%c] %g en From, %g aquí;", g_round, name.c_str(), part * 100, first / 4, "xyzw"[first & 3], v[first], it->second[first]);
                detail += t, worst = std::max(worst, part);
            }
        }
        detail = g_note + detail;
        if (!ok) verdict = "sin comparar", detail = " " + g_why, skipped++;
        else if (worst > 0.02) verdict = "distinto", bad++;
        else verdict = "igual", good++;
        fprintf(log, "%s\t%s\t%s\t%.3f\t%.2f\t%s\n", verdict.c_str(), f[1].c_str(), f[0].c_str(), worst, total ? double(blank) / total : 0, detail.c_str()), fflush(log);
        if ((good + bad + skipped) % 250 == 0) printf("%u iguales, %u distintos, %u sin comparar\n", good, bad, skipped), fflush(stdout);
    }
    fclose(log);
    printf("%u iguales, %u distintos, %u sin comparar\n", good, bad, skipped);
}
