// Iconos de botones de Xbox (#64): Bloodborne 1.09 (941f887a…5ae7) guarda los 20 KG_* de PS4 en menu/common.tpf.dcx
// como texturas BC7 de 32x32 (1024 bytes, modo 13). DS3 PC (1.15.2.0, ef5e07c5…498c) usa los mismos nombres KG_* en
// menu/01_common.tpf.dcx con los iconos de Xbox. Aquí se identifican por su huella al crearse en Dev_CreateTexture2D,
// se dibujan en el host con Direct2D/DirectWrite (sin assets ni iconos de terceros) y scaleform.cpp cambia la vista en vivo.
#include "cg2.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

namespace {
enum Icon : u8 {
    kNone, kA, kB, kX, kY, kLB, kRB, kLT, kRT, kL3, kR3, kLS, kRS, kStart, kBack, kBackRB, kCount
};

// Huellas FNV-1a de 64 bits de los 1024 bytes en mosaico (modo 13) de menu/common.tpf.dcx (BB 1.09, 941f887a…5ae7).
// En BB la convención interna es japonesa: KG_OK es círculo (B) y KG_Cancel es cruz (A). La cruceta (KG_L_*) se deja tal cual.
struct HashEntry { u64 hash; u8 icon; const char* name; };
constexpr HashEntry kHashes[] = {
    {0x2310f7c71b939e0bull, kA,      "KG_Cancel"},
    {0xed95e3b0221d51d1ull, kB,      "KG_OK"},
    {0x51f55dd737e72648ull, kX,      "KG_R_L"},
    {0xeb8fef4557aea451ull, kY,      "KG_R_U"},
    {0xdf0f0104031e5f67ull, kLB,     "KG_L1"},
    {0x665da1b194608b8aull, kRB,     "KG_R1"},
    {0xfadfdba7de6c76b0ull, kLT,     "KG_L2"},
    {0x73f2b5572f49f886ull, kRT,     "KG_R2"},
    {0xd210779fe3f51673ull, kL3,     "KG_L3"},
    {0xe0848ecdcdd5582dull, kR3,     "KG_R3"},
    {0xcc75c8c3bfbf5b35ull, kLS,     "KG_LS"},
    {0x03b41e07b779abf7ull, kRS,     "KG_RS"},
    {0xadd716f21d77cfdfull, kStart,  "KG_Start"},
    {0xce3869fe20faa939ull, kBack,   "KG_TP_L"},
    {0x9376eea6c514d1fbull, kBackRB, "KG_TP_R"},
};

u64 fnv64(const u8* p, size_t n) {
    u64 h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

constexpr u32 kSize = 128;
constexpr u32 kMips = 8;  // 128 -> 1

struct Pair {
    ID3D11ShaderResourceView* unorm = nullptr;
    ID3D11ShaderResourceView* srgb = nullptr;
};
std::mutex g_lock;
bool g_ready;
Pair g_icons[kCount];

void draw_face(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* fmt, const wchar_t* letter, D2D1::ColorF accent) {
    const D2D1_ELLIPSE outer{{64, 64}, 54, 54}, body{{64, 64}, 49, 49}, ring{{64, 64}, 46, 46};
    br->SetColor(D2D1::ColorF(0.03f, 0.03f, 0.04f, 0.96f)), rt->FillEllipse(outer, br);
    br->SetColor(D2D1::ColorF(0.11f, 0.12f, 0.14f, 1.0f)), rt->FillEllipse(body, br);
    br->SetColor(accent), rt->DrawEllipse(ring, br, 7.0f);
    br->SetColor(D2D1::ColorF(accent.r + (1.0f - accent.r) * 0.25f, accent.g + (1.0f - accent.g) * 0.25f, accent.b + (1.0f - accent.b) * 0.25f, 1.0f));
    rt->DrawText(letter, UINT32(wcslen(letter)), fmt, D2D1::RectF(0, 4, 128, 124), br);
}

void draw_bumper(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* fmt, const wchar_t* label) {
    const D2D1_ROUNDED_RECT outer{{8, 22, 120, 106}, 26, 26}, body{{13, 27, 115, 101}, 22, 22}, rim{{15, 29, 113, 99}, 20, 20};
    br->SetColor(D2D1::ColorF(0.03f, 0.03f, 0.04f, 0.96f)), rt->FillRoundedRectangle(outer, br);
    br->SetColor(D2D1::ColorF(0.14f, 0.15f, 0.17f, 1.0f)), rt->FillRoundedRectangle(body, br);
    br->SetColor(D2D1::ColorF(0.78f, 0.76f, 0.71f, 1.0f)), rt->DrawRoundedRectangle(rim, br, 6.0f);
    br->SetColor(D2D1::ColorF(0.95f, 0.94f, 0.90f, 1.0f));
    rt->DrawText(label, UINT32(wcslen(label)), fmt, D2D1::RectF(8, 26, 120, 102), br);
}

void draw_trigger(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* fmt, const wchar_t* label) {
    const D2D1_ROUNDED_RECT outer{{16, 10, 112, 118}, 20, 30}, body{{21, 15, 107, 113}, 16, 26}, rim{{23, 17, 105, 111}, 14, 24};
    br->SetColor(D2D1::ColorF(0.03f, 0.03f, 0.04f, 0.96f)), rt->FillRoundedRectangle(outer, br);
    br->SetColor(D2D1::ColorF(0.14f, 0.15f, 0.17f, 1.0f)), rt->FillRoundedRectangle(body, br);
    br->SetColor(D2D1::ColorF(0.78f, 0.76f, 0.71f, 1.0f)), rt->DrawRoundedRectangle(rim, br, 6.0f);
    br->SetColor(D2D1::ColorF(0.95f, 0.94f, 0.90f, 1.0f));
    rt->DrawText(label, UINT32(wcslen(label)), fmt, D2D1::RectF(16, 16, 112, 112), br);
}

void draw_stick(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* fmt, const wchar_t* label, bool click) {
    const float cy = click ? 56.0f : 64.0f, r = click ? 44.0f : 48.0f;
    br->SetColor(D2D1::ColorF(0.03f, 0.03f, 0.04f, 0.96f)), rt->FillEllipse({{64, cy}, r + 5, r + 5}, br);
    br->SetColor(D2D1::ColorF(0.13f, 0.14f, 0.16f, 1.0f)), rt->FillEllipse({{64, cy}, r, r}, br);
    br->SetColor(click ? D2D1::ColorF(0.92f, 0.80f, 0.45f, 1.0f) : D2D1::ColorF(0.76f, 0.74f, 0.69f, 1.0f));
    rt->DrawEllipse({{64, cy}, r - 3, r - 3}, br, 6.0f);
    br->SetColor(D2D1::ColorF(0.42f, 0.42f, 0.45f, 0.85f)), rt->DrawEllipse({{64, cy}, r - 12, r - 12}, br, 3.0f);
    br->SetColor(D2D1::ColorF(0.95f, 0.94f, 0.90f, 1.0f));
    rt->DrawText(label, UINT32(wcslen(label)), fmt, D2D1::RectF(0, cy - r + 4, 128, cy + r - 4), br);
    if (click) {
        // Flecha hacia abajo indicando pulsación del stick
        br->SetColor(D2D1::ColorF(0.95f, 0.83f, 0.48f, 1.0f));
        rt->DrawLine({46, 106}, {64, 120}, br, 6.5f);
        rt->DrawLine({82, 106}, {64, 120}, br, 6.5f);
    } else {
        // Marcas cardinales de movimiento
        br->SetColor(D2D1::ColorF(0.86f, 0.84f, 0.78f, 0.95f));
        rt->FillEllipse({{64, 9}, 5, 5}, br), rt->FillEllipse({{64, 119}, 5, 5}, br);
        rt->FillEllipse({{9, 64}, 5, 5}, br), rt->FillEllipse({{119, 64}, 5, 5}, br);
    }
}

void draw_start(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
    br->SetColor(D2D1::ColorF(0.03f, 0.03f, 0.04f, 0.96f)), rt->FillEllipse({{64, 64}, 52, 52}, br);
    br->SetColor(D2D1::ColorF(0.13f, 0.14f, 0.16f, 1.0f)), rt->FillEllipse({{64, 64}, 47, 47}, br);
    br->SetColor(D2D1::ColorF(0.78f, 0.76f, 0.71f, 1.0f)), rt->DrawEllipse({{64, 64}, 44, 44}, br, 6.0f);
    br->SetColor(D2D1::ColorF(0.95f, 0.94f, 0.90f, 1.0f));
    for (float y : {44.0f, 64.0f, 84.0f}) rt->FillRoundedRectangle({{36, y - 5, 92, y + 5}, 4, 4}, br);
}

void draw_view_glyph(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x, float y, float s) {
    const float w = 36 * s, h = 28 * s, st = 6.0f * s;
    br->SetColor(D2D1::ColorF(0.95f, 0.94f, 0.90f, 1.0f));
    rt->DrawRectangle({x, y, x + w, y + h}, br, st);
    br->SetColor(D2D1::ColorF(0.13f, 0.14f, 0.16f, 1.0f));
    rt->FillRectangle({x + 14 * s, y + 14 * s, x + 14 * s + w, y + 14 * s + h}, br);
    br->SetColor(D2D1::ColorF(0.95f, 0.94f, 0.90f, 1.0f));
    rt->DrawRectangle({x + 14 * s, y + 14 * s, x + 14 * s + w, y + 14 * s + h}, br, st);
}

void draw_back(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
    br->SetColor(D2D1::ColorF(0.03f, 0.03f, 0.04f, 0.96f)), rt->FillEllipse({{64, 64}, 52, 52}, br);
    br->SetColor(D2D1::ColorF(0.13f, 0.14f, 0.16f, 1.0f)), rt->FillEllipse({{64, 64}, 47, 47}, br);
    br->SetColor(D2D1::ColorF(0.78f, 0.76f, 0.71f, 1.0f)), rt->DrawEllipse({{64, 64}, 44, 44}, br, 6.0f);
    draw_view_glyph(rt, br, 38, 42, 1.0f);
}

void draw_back_rb(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* small) {
    // En pad.cpp, Back + RB pulsa la mitad derecha del panel táctil (efectos personales).
    const D2D1_ROUNDED_RECT outer{{6, 16, 122, 112}, 22, 22}, body{{11, 21, 117, 107}, 18, 18}, rim{{13, 23, 115, 105}, 16, 16};
    br->SetColor(D2D1::ColorF(0.03f, 0.03f, 0.04f, 0.96f)), rt->FillRoundedRectangle(outer, br);
    br->SetColor(D2D1::ColorF(0.13f, 0.14f, 0.16f, 1.0f)), rt->FillRoundedRectangle(body, br);
    br->SetColor(D2D1::ColorF(0.86f, 0.76f, 0.45f, 1.0f)), rt->DrawRoundedRectangle(rim, br, 5.5f);
    draw_view_glyph(rt, br, 20, 44, 0.78f);
    br->SetColor(D2D1::ColorF(0.95f, 0.85f, 0.50f, 1.0f));
    rt->DrawText(L"RB", 2, small, D2D1::RectF(56, 26, 114, 102), br);
}

void draw_icon(u8 id, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, IDWriteTextFormat* big, IDWriteTextFormat* med, IDWriteTextFormat* small) {
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    switch (id) {
    case kA:      draw_face(rt, br, big, L"A", D2D1::ColorF(0.36f, 0.82f, 0.34f)); break;
    case kB:      draw_face(rt, br, big, L"B", D2D1::ColorF(0.88f, 0.32f, 0.32f)); break;
    case kX:      draw_face(rt, br, big, L"X", D2D1::ColorF(0.32f, 0.62f, 0.92f)); break;
    case kY:      draw_face(rt, br, big, L"Y", D2D1::ColorF(0.92f, 0.74f, 0.24f)); break;
    case kLB:     draw_bumper(rt, br, med, L"LB"); break;
    case kRB:     draw_bumper(rt, br, med, L"RB"); break;
    case kLT:     draw_trigger(rt, br, med, L"LT"); break;
    case kRT:     draw_trigger(rt, br, med, L"RT"); break;
    case kL3:     draw_stick(rt, br, med, L"LS", true); break;
    case kR3:     draw_stick(rt, br, med, L"RS", true); break;
    case kLS:     draw_stick(rt, br, big, L"L", false); break;
    case kRS:     draw_stick(rt, br, big, L"R", false); break;
    case kStart:  draw_start(rt, br); break;
    case kBack:   draw_back(rt, br); break;
    case kBackRB: draw_back_rb(rt, br, small); break;
    }
    rt->EndDraw();
}

// Genera una cadena de mips desde el nivel 0 premultiplicado (BGRA8) y crea la textura inmutable con vistas UNORM y sRGB.
Pair upload_mipmapped(const u8* top, u32 pitch) {
    std::vector<std::vector<u8>> mips(kMips);
    mips[0].resize(kSize * kSize * 4);
    for (u32 y = 0; y < kSize; y++) memcpy(mips[0].data() + y * kSize * 4, top + y * pitch, kSize * 4);
    for (u32 m = 1, w = kSize / 2; m < kMips; m++, w >>= 1) {
        u32 pw = w * 2;
        const u8* src = mips[m - 1].data();
        mips[m].resize(w * w * 4);
        u8* dst = mips[m].data();
        for (u32 y = 0; y < w; y++)
            for (u32 x = 0; x < w; x++)
                for (u32 c = 0; c < 4; c++) {
                    u32 sum = src[((2 * y) * pw + 2 * x) * 4 + c] + src[((2 * y) * pw + 2 * x + 1) * 4 + c] +
                              src[((2 * y + 1) * pw + 2 * x) * 4 + c] + src[((2 * y + 1) * pw + 2 * x + 1) * 4 + c];
                    dst[(y * w + x) * 4 + c] = u8((sum + 2) / 4);
                }
    }
    // Despremultiplicar cada mip: Scaleform mezcla los KG_* con SRC_ALPHA / INV_SRC_ALPHA (alfa sin premultiplicar).
    for (auto& lvl : mips)
        for (size_t i = 0; i < lvl.size(); i += 4)
            if (u32 a = lvl[i + 3]; a > 0 && a < 255)
                for (size_t c = 0; c < 3; c++) lvl[i + c] = u8(std::min(255u, (u32(lvl[i + c]) * 255u + a / 2) / a));

    D3D11_SUBRESOURCE_DATA init[kMips]{};
    for (u32 m = 0, w = kSize; m < kMips; m++, w >>= 1) init[m] = {mips[m].data(), w * 4, w * w * 4};
    D3D11_TEXTURE2D_DESC td{kSize, kSize, kMips, 1, DXGI_FORMAT_B8G8R8A8_TYPELESS, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&td, init, &tex))) return {};
    Pair out;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, vd.Texture2D.MipLevels = kMips;
    vd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    g_dev->CreateShaderResourceView(tex, &vd, &out.unorm);
    vd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    g_dev->CreateShaderResourceView(tex, &vd, &out.srgb);
    tex->Release();
    return out;
}

void build_all() {
    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dw = nullptr;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw)))) {
        if (d2d) d2d->Release();
        return complain("iconos: sin Direct2D");
    }
    auto make_fmt = [&](float size) {
        IDWriteTextFormat* f = nullptr;
        dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
        if (f) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER), f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        return f;
    };
    IDWriteTextFormat *big = make_fmt(74), *med = make_fmt(54), *small = make_fmt(40);
    D3D11_TEXTURE2D_DESC rtd{kSize, kSize, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_TEXTURE2D_DESC std{kSize, kSize, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    ID3D11Texture2D *tex = nullptr, *stg = nullptr;
    IDXGISurface* surf = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* br = nullptr;
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (SUCCEEDED(g_dev->CreateTexture2D(&rtd, nullptr, &tex)) && SUCCEEDED(g_dev->CreateTexture2D(&std, nullptr, &stg)) &&
        SUCCEEDED(tex->QueryInterface(IID_PPV_ARGS(&surf))) && SUCCEEDED(d2d->CreateDxgiSurfaceRenderTarget(surf, &props, &rt)) &&
        SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &br))) {
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        u32 made = 0;
        for (u8 id = 1; id < kCount; id++) {
            draw_icon(id, rt, br, big, med, small);
            std::lock_guard imm(g_imm_lock);
            g_imm->CopyResource(stg, tex);
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(g_imm->Map(stg, 0, D3D11_MAP_READ, 0, &m))) {
                g_icons[id] = upload_mipmapped(static_cast<const u8*>(m.pData), m.RowPitch);
                g_imm->Unmap(stg, 0);
                if (g_icons[id].unorm) made++;
            }
        }
        logf("iconos: %u de %u iconos de Xbox generados", made, kCount - 1);
    } else {
        complain("iconos: no se pudo crear la superficie de Direct2D");
    }
    IUnknown* objs[] = {br, rt, surf, stg, tex, small, med, big, dw, d2d};
    for (IUnknown* o : objs)
        if (o) o->Release();
}
}  // namespace

u8 icon_identify(const D3D11_TEXTURE2D_DESC& d, u32 mode, u32 total, const u8* src) {
    bool bc7 = d.Format == DXGI_FORMAT_BC7_TYPELESS || d.Format == DXGI_FORMAT_BC7_UNORM || d.Format == DXGI_FORMAT_BC7_UNORM_SRGB;
    if (!src || d.Width != 32 || d.Height != 32 || d.MipLevels != 1 || d.ArraySize != 1 || !bc7 || mode != 13 || total != 1024)
        return 0;
    u64 h = fnv64(src, 1024);
    for (const HashEntry& e : kHashes)
        if (e.hash == h) {
            static std::atomic<u32> seen;
            u32 n = ++seen;
            if (n == std::size(kHashes)) logf("iconos: %u de %zu KG_* identificados", n, std::size(kHashes));
            return e.icon;
        }
    return 0;
}

bool icons_use_xbox() {
    if (g_opt.buttons == 1) return true;
    if (g_opt.buttons == 2) return false;
    return pad_kind() == PadKind::Xbox;
}

ID3D11ShaderResourceView* icon_xbox_srv(u8 id, bool srgb) {
    if (!id || id >= kCount) return nullptr;
    std::lock_guard lock(g_lock);
    if (!g_ready) build_all(), g_ready = true;
    return srgb ? g_icons[id].srgb : g_icons[id].unorm;
}
