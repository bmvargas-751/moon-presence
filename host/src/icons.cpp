// Iconos de botones de Xbox (#64): Bloodborne 1.09 (941f887a…5ae7) guarda los 20 KG_* de PS4 en menu/common.tpf.dcx
// como texturas BC7 de 32x32 (1024 bytes, modo 13). DS3 PC (1.15.2.0, ef5e07c5…498c) usa los mismos nombres KG_* en
// menu/01_common.tpf.dcx con los iconos de Xbox. Aquí se identifican por su huella al crearse en Dev_CreateTexture2D,
// se dibujan en el host con Direct2D/DirectWrite (sin assets ni iconos de terceros) y scaleform.cpp cambia la vista en vivo.
// Dos atlas del mismo archivo traen además botones de PS4 dibujados dentro (el aviso de acción pinta su cruz desde uno):
// de esos se hace una copia con los botones de Xbox en su sitio, codificados en BC7.
#include "cg2.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <climits>
#include <cmath>
#include <mutex>
#include <utility>
#include <vector>

namespace {
enum Icon : u8 {
    kNone, kA, kB, kX, kY, kLB, kRB, kLT, kRT, kL3, kR3, kLS, kRS, kStart, kBack, kBackRB,
    kAtlasHud, kAtlasLock, kCount  // los atlas de kAtlases, en su orden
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

// Botones de PS4 dibujados dentro de dos atlas de menu/common.tpf.dcx, que no pasan por los KG_*: el aviso de acción
// («Ver notas», «Lápida…») pinta la cruz desde uno de ellos (en una marca del usuario, Scaleform no usaba ninguna textura de
// 32x32). Son los únicos 6 discos de botón entre las 1363 texturas BC7/BC1 de 256 o más que carga el viaje Sueño -> clínica.
// Se reconocen por la huella FNV-1a de su nivel 0 ya destejido (los primeros 4096 bytes y entero). Recuadro alineado a
// bloques de 4x4, centro y radio de cada botón, en píxeles del atlas, medidos por su transparencia: fuera del disco, alfa 0
// (16 como mucho en el círculo del segundo); dentro, 255.
struct Patch { u16 x, y, w, h; float cx, cy, r; u8 icon; };
struct Atlas { u32 width, height; u64 head, full; u32 count; Patch patches[3]; };
constexpr Atlas kAtlases[] = {
    {1024, 512, 0x3cb8b37f33ffd525ull, 0x8465108bac90a5c5ull, 3,  // círculo, cruz y L3, los del HUD
     {{660, 120, 28, 32, 674.0f, 136.0f, 13.0f, kB}, {692, 120, 28, 32, 707.0f, 136.0f, 13.0f, kA}, {724, 120, 28, 32, 739.0f, 136.0f, 13.0f, kL3}}},
    {1024, 1024, 0xff29fda3612fc67dull, 0x4b890b571500a994ull, 3,  // círculo, triángulo y cruz
     {{688, 0, 28, 28, 700.5f, 15.5f, 12.5f, kB}, {660, 108, 28, 28, 675.5f, 120.5f, 12.5f, kY}, {700, 108, 28, 28, 715.5f, 120.5f, 12.5f, kA}}},
};
static_assert(kAtlasHud + std::size(kAtlases) == kCount);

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
std::mutex g_lock;      // lo que se genera: g_built y g_icons
bool g_built[kCount];   // ya se intentó (sale o no, una vez)
Pair g_icons[kCount];
std::mutex g_src_lock;  // aparte de g_lock: lo coge quien crea texturas, que no debe esperar a que se generen
std::vector<u8> g_atlas_src[std::size(kAtlases)];  // nivel 0 destejido de cada atlas, al crearse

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

// BC7 modo 6: dos extremos RGBA de 7 bits más un bit p cada uno y 16 índices de 4 bits. Prueba cada par de píxeles del
// bloque como extremos y se queda con el de menor error (el color, pesado por el alfa: con alfa sin premultiplicar, el de un
// píxel casi transparente no se ve): basta para iconos pequeños de pocos colores.
constexpr int kW4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
void bc7_mode6(const u8 (*px)[4], u8* out) {
    struct End { u8 q[4], e[4], p; };
    auto quant = [](const u8* c) {
        End best{};
        u32 err = UINT_MAX;
        for (u8 p = 0; p < 2; p++) {
            End t{};
            t.p = p;
            u32 e = 0;
            for (int k = 0; k < 4; k++) {
                int v = std::min(127, (c[k] - p + 1) / 2), d;
                t.q[k] = u8(v), t.e[k] = u8(v << 1 | p), d = t.e[k] - c[k], e += u32(d * d);
            }
            if (e < err) err = e, best = t;
        }
        return best;
    };
    End ends[16];
    for (int i = 0; i < 16; i++) ends[i] = quant(px[i]);
    u32 best = UINT_MAX;
    int bi = 0, bj = 0;
    u8 idx[16]{}, cur[16]{};
    for (int i = 0; i < 16; i++)
        for (int j = i; j < 16; j++) {
            int pal[16][4];
            for (int w = 0; w < 16; w++)
                for (int k = 0; k < 4; k++) pal[w][k] = (ends[i].e[k] * (64 - kW4[w]) + ends[j].e[k] * kW4[w] + 32) >> 6;
            u32 total = 0;
            for (int n = 0; n < 16 && total < best; n++) {
                u32 m = UINT_MAX;
                for (int w = 0; w < 16; w++) {
                    u32 e = 0;
                    for (int k = 0; k < 3; k++) {
                        int d = pal[w][k] - px[n][k];
                        e += u32(d * d);
                    }
                    int da = pal[w][3] - px[n][3];
                    e = (e * (px[n][3] + 1u) >> 8) + u32(da * da) * 2;  // el color pesa según lo opaco que sea el píxel
                    if (e < m) m = e, cur[n] = u8(w);
                }
                total += m;
            }
            if (total < best) best = total, bi = i, bj = j, memcpy(idx, cur, 16);
        }
    End a = ends[bi], b = ends[bj];
    if (idx[0] >= 8) {  // el primer índice guarda 3 bits: su bit alto ha de ser 0
        std::swap(a, b);
        for (u8& v : idx) v = u8(15 - v);
    }
    u64 half[2]{};
    u32 at = 0;
    auto put = [&](u32 v, u32 n) {
        for (u32 k = 0; k < n; k++, at++) half[at >> 6] |= u64(v >> k & 1) << (at & 63);
    };
    put(1u << 6, 7);  // modo 6
    for (int k = 0; k < 4; k++) put(a.q[k], 7), put(b.q[k], 7);
    put(a.p, 1), put(b.p, 1), put(idx[0], 3);
    for (int n = 1; n < 16; n++) put(idx[n], 4);
    memcpy(out, half, 16);
}

// Dibuja con Direct2D sobre un dispositivo WARP propio, por CPU: no toca el contexto inmediato del juego ni su gráfica,
// así que no hace falta g_imm_lock y no choca con lo que el hilo de dibujo esté mandando. Se usa solo con g_lock cogido.
constexpr u32 kCanvas = 256;
struct Painter {
    bool tried = false, ok = false;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Texture2D *tex = nullptr, *stg = nullptr;
    IDXGISurface* surf = nullptr;
    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dw = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* br = nullptr;
    IDWriteTextFormat *big = nullptr, *med = nullptr, *small = nullptr;

    bool open() {
        if (tried) return ok;
        tried = true;
        if (g_opt.warp) {  // rodeo (#80): con el juego también sobre WARP, preparar Direct2D aquí tiraba WARP en GXRenderThread
            logf("iconos: con --warp no se prepara Direct2D; los iconos de Xbox no se dibujan (#80)");
            return false;
        }
        auto start = std::chrono::steady_clock::now();
        D3D11_TEXTURE2D_DESC rtd{kCanvas, kCanvas, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        D3D11_TEXTURE2D_DESC sd{kCanvas, kCanvas, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
        auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)) ||
            FAILED(dev->CreateTexture2D(&rtd, nullptr, &tex)) || FAILED(dev->CreateTexture2D(&sd, nullptr, &stg)) || FAILED(tex->QueryInterface(IID_PPV_ARGS(&surf))) ||
            FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d)) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw))) ||
            FAILED(d2d->CreateDxgiSurfaceRenderTarget(surf, &props, &rt)) || FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &br))) {
            complain("iconos: no se pudo preparar Direct2D sobre WARP");
            return false;
        }
        auto make_fmt = [&](float size) {
            IDWriteTextFormat* f = nullptr;
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
            if (f) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER), f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            return f;
        };
        big = make_fmt(74), med = make_fmt(54), small = make_fmt(40);
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        ok = big && med && small;
        if (!ok) complain("iconos: sin las fuentes de DirectWrite");
        else logf("iconos: Direct2D sobre WARP listo en %lld ms", (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
        return ok;
    }
    // Dibuja con draw y deja en out los píxeles BGRA premultiplicados del recuadro w x h de arriba a la izquierda.
    template <class F> bool paint(u32 w, u32 h, F&& draw, std::vector<u8>& out) {
        if (!open() || w > kCanvas || h > kCanvas) return false;
        rt->BeginDraw();
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        draw();
        if (FAILED(rt->EndDraw())) return false;
        ctx->CopyResource(stg, tex);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) return false;
        out.resize(size_t(w) * h * 4);
        for (u32 y = 0; y < h; y++) memcpy(out.data() + size_t(y) * w * 4, static_cast<const u8*>(m.pData) + size_t(y) * m.RowPitch, w * 4);
        ctx->Unmap(stg, 0);
        return true;
    }
};
Painter g_painter;

void draw_icon(u8 id, Painter& p) {
    ID2D1RenderTarget* rt = p.rt;
    ID2D1SolidColorBrush* br = p.br;
    switch (id) {
    case kA:      draw_face(rt, br, p.big, L"A", D2D1::ColorF(0.36f, 0.82f, 0.34f)); break;
    case kB:      draw_face(rt, br, p.big, L"B", D2D1::ColorF(0.88f, 0.32f, 0.32f)); break;
    case kX:      draw_face(rt, br, p.big, L"X", D2D1::ColorF(0.32f, 0.62f, 0.92f)); break;
    case kY:      draw_face(rt, br, p.big, L"Y", D2D1::ColorF(0.92f, 0.74f, 0.24f)); break;
    case kLB:     draw_bumper(rt, br, p.med, L"LB"); break;
    case kRB:     draw_bumper(rt, br, p.med, L"RB"); break;
    case kLT:     draw_trigger(rt, br, p.med, L"LT"); break;
    case kRT:     draw_trigger(rt, br, p.med, L"RT"); break;
    case kL3:     draw_stick(rt, br, p.med, L"LS", true); break;
    case kR3:     draw_stick(rt, br, p.med, L"RS", true); break;
    case kLS:     draw_stick(rt, br, p.big, L"L", false); break;
    case kRS:     draw_stick(rt, br, p.big, L"R", false); break;
    case kStart:  draw_start(rt, br); break;
    case kBack:   draw_back(rt, br); break;
    case kBackRB: draw_back_rb(rt, br, p.small); break;
    }
}

// Los botones de los atlas son discos de 26 píxeles con el símbolo en color, como los de PS4 a los que sustituyen: aquí, la
// letra de Xbox sobre el mismo gris (L3, «LS» en el beis del original). Sin aro: en un bloque BC7 de modo 6 caben dos colores
// en línea (transparente y disco, o disco y letra), no tres; con aro salían manchas en el borde.
constexpr u8 kDisc = 40;  // gris del disco de los originales
void draw_patch(u8 id, Painter& p) {
    const wchar_t* text = nullptr;
    IDWriteTextFormat* fmt = p.big;
    D2D1::ColorF color(0, 0, 0);
    switch (id) {
    case kA:  text = L"A", color = D2D1::ColorF(0.36f, 0.82f, 0.34f); break;
    case kB:  text = L"B", color = D2D1::ColorF(0.88f, 0.32f, 0.32f); break;
    case kX:  text = L"X", color = D2D1::ColorF(0.32f, 0.62f, 0.92f); break;
    case kY:  text = L"Y", color = D2D1::ColorF(0.92f, 0.74f, 0.24f); break;
    case kL3: text = L"LS", fmt = p.med, color = D2D1::ColorF(0.75f, 0.63f, 0.44f); break;
    default:  return;
    }
    p.br->SetColor(D2D1::ColorF(kDisc / 255.0f, kDisc / 255.0f, kDisc / 255.0f, 1.0f)), p.rt->FillEllipse({{64, 64}, 54, 54}, p.br);
    p.br->SetColor(color), p.rt->DrawText(text, UINT32(wcslen(text)), fmt, D2D1::RectF(0, 4, 128, 124), p.br);
}

Pair views(ID3D11Texture2D* tex, DXGI_FORMAT unorm, DXGI_FORMAT srgb, u32 mips) {
    Pair out;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, vd.Texture2D.MipLevels = mips;
    vd.Format = unorm;
    g_dev->CreateShaderResourceView(tex, &vd, &out.unorm);
    vd.Format = srgb;
    g_dev->CreateShaderResourceView(tex, &vd, &out.srgb);
    tex->Release();
    return out;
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
    return views(tex, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, kMips);
}

void build_icon(u8 id) {
    std::vector<u8> px;
    if (g_painter.paint(kSize, kSize, [&] { draw_icon(id, g_painter); }, px)) g_icons[id] = upload_mipmapped(px.data(), kSize * 4);
    if (!g_icons[id].unorm && !g_opt.warp) complain("iconos: no se pudo generar el icono %u", id);
}

// Copia del atlas con los botones de Xbox en el sitio de los de PS4: cada recuadro se dibuja a kSuper x kSuper muestras
// por píxel, se promedia, se pasa a alfa sin premultiplicar en RGBA (como el resto del atlas) y se codifica en BC7.
constexpr u32 kSuper = 8;
void build_atlas(u32 a) {
    const Atlas& at = kAtlases[a];
    std::vector<u8> img;
    {
        std::lock_guard src(g_src_lock);
        img = g_atlas_src[a];
    }
    if (img.empty()) return;
    auto start = std::chrono::steady_clock::now();
    const u32 pitch = at.width / 4 * 16;
    std::vector<u8> big, rgba;
    for (u32 n = 0; n < at.count; n++) {
        const Patch& q = at.patches[n];
        const float k = q.r * kSuper / 54.0f;  // el disco de draw_face mide 54 de radio en su lienzo de 128
        auto draw = [&] {
            g_painter.rt->SetTransform(D2D1::Matrix3x2F::Translation(-64, -64) * D2D1::Matrix3x2F::Scale(k, k) *
                                       D2D1::Matrix3x2F::Translation((q.cx - q.x) * kSuper, (q.cy - q.y) * kSuper));
            draw_patch(q.icon, g_painter);
        };
        if (!g_painter.paint(q.w * kSuper, q.h * kSuper, draw, big)) return g_opt.warp ? void() : complain("iconos: no se pudo dibujar el atlas %u", a);
        rgba.assign(size_t(q.w) * q.h * 4, 0);  // RGBA, alfa sin premultiplicar
        for (u32 y = 0; y < q.h; y++)
            for (u32 x = 0; x < q.w; x++) {
                u32 sum[4]{};
                for (u32 sy = 0; sy < kSuper; sy++)
                    for (u32 sx = 0; sx < kSuper; sx++)
                        for (u32 c = 0; c < 4; c++) sum[c] += big[((size_t(y) * kSuper + sy) * q.w * kSuper + x * kSuper + sx) * 4 + c];
                u8* o = &rgba[(size_t(y) * q.w + x) * 4];
                if (!sum[3]) {  // transparente, con el color del disco: el filtrado bilineal no oscurece el borde
                    o[0] = o[1] = o[2] = kDisc;
                    continue;
                }
                for (u32 c = 0; c < 3; c++) o[2 - c] = u8(std::min(255u, (sum[c] * 255 + sum[3] / 2) / sum[3]));  // BGRA -> RGBA
                o[3] = u8((sum[3] + kSuper * kSuper / 2) / (kSuper * kSuper));
            }
        for (u32 by = 0; by < q.h / 4; by++)
            for (u32 bx = 0; bx < q.w / 4; bx++) {
                u8 px[16][4];
                for (u32 i = 0; i < 16; i++) memcpy(px[i], &rgba[((by * 4 + i / 4) * q.w + bx * 4 + i % 4) * 4], 4);
                bc7_mode6(px, &img[size_t(q.y / 4 + by) * pitch + (q.x / 4 + bx) * 16]);
            }
    }
    D3D11_TEXTURE2D_DESC td{at.width, at.height, 1, 1, DXGI_FORMAT_BC7_TYPELESS, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA init{img.data(), pitch, pitch * (at.height / 4)};
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&td, &init, &tex))) return complain("iconos: no se pudo crear la copia del atlas %ux%u", at.width, at.height);
    g_icons[kAtlasHud + a] = views(tex, DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB, 1);
    logf("iconos: atlas %ux%u con %u botones de Xbox, en %lld ms", at.width, at.height, at.count,
         (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}
}  // namespace

u8 icon_identify(const D3D11_TEXTURE2D_DESC& d, u32 mode, u32 total, const u8* src, const D3D11_SUBRESOURCE_DATA* level0) {
    bool bc7 = d.Format == DXGI_FORMAT_BC7_TYPELESS || d.Format == DXGI_FORMAT_BC7_UNORM || d.Format == DXGI_FORMAT_BC7_UNORM_SRGB;
    if (!bc7 || d.MipLevels != 1 || d.ArraySize != 1) return 0;
    if (src && d.Width == 32 && d.Height == 32 && mode == 13 && total == 1024) {
        u64 h = fnv64(src, 1024);
        for (const HashEntry& e : kHashes)
            if (e.hash == h) {
                static std::atomic<u32> seen;  // un bit por icono: el aviso sale una vez, cuando están todos
                u32 bit = 1u << e.icon, before = seen.fetch_or(bit);
                if (!(before & bit) && u32(std::popcount(before | bit)) == std::size(kHashes)) logf("iconos: los %zu KG_* identificados", std::size(kHashes));
                return e.icon;
            }
        return 0;
    }
    for (u32 a = 0; a < std::size(kAtlases); a++) {
        const Atlas& at = kAtlases[a];
        const u32 pitch = at.width / 4 * 16, rows = at.height / 4;
        if (!level0 || !level0->pSysMem || d.Width != at.width || d.Height != at.height || level0->SysMemPitch < pitch) continue;
        const u8* p = static_cast<const u8*>(level0->pSysMem);
        if (fnv64(p, pitch) != at.head) continue;
        std::vector<u8> copy(size_t(pitch) * rows);
        for (u32 y = 0; y < rows; y++) memcpy(copy.data() + size_t(y) * pitch, p + size_t(y) * level0->SysMemPitch, pitch);
        if (fnv64(copy.data(), copy.size()) != at.full) continue;
        std::lock_guard lock(g_src_lock);
        if (g_atlas_src[a].empty()) logf("iconos: atlas %ux%u con botones de PS4 identificado", at.width, at.height);
        g_atlas_src[a] = std::move(copy);
        return u8(kAtlasHud + a);
    }
    return 0;
}

bool icons_use_xbox() {
    if (g_opt.buttons == 1) return true;
    if (g_opt.buttons == 2) return false;
    return pad_kind() == PadKind::Xbox;
}

// Cada icono se genera la primera vez que hace falta, solo él: el hilo que lo pide espera lo justo.
ID3D11ShaderResourceView* icon_xbox_srv(u8 id, bool srgb) {
    if (!id || id >= kCount) return nullptr;
    std::lock_guard lock(g_lock);
    if (!g_built[id]) {
        g_built[id] = true;
        if (id >= kAtlasHud) build_atlas(id - kAtlasHud);
        else build_icon(id);
    }
    return srgb ? g_icons[id].srgb : g_icons[id].unorm;
}
