// Capa de depuración (#73): arriba a la izquierda, encima de la imagen y debajo del menú. Con «FPS», los fotogramas del
// último segundo y su tiempo medio. Con «Completo», además, el tiempo de cada uno de los últimos 240 fotogramas, el peor del
// segundo, los de más de 40 ms, los dibujos por fotograma, la memoria y los recursos vivos. Las cifras las mide siempre
// telemetry.cpp; aquí solo se dibujan. Se elige en el menú (Depuración), en settings.ini (overlay) o con --overlay.
#include "cg2.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cwchar>
#include <string>
#include <vector>

namespace {
std::wstring number(double v, int decimals) {  // con coma decimal y punto en los miles, como se lee en español
    wchar_t b[48];
    swprintf(b, 48, L"%.*f", decimals, v);
    std::wstring s(b), out;
    size_t dot = s.find(L'.'), whole = dot == std::wstring::npos ? s.size() : dot;
    for (size_t i = 0; i < whole; i++) {
        if (i && (whole - i) % 3 == 0 && whole > 4) out += L'.';  // 1.603; 4 cifras sin punto, como 4321
        out += s[i];
    }
    if (dot != std::wstring::npos) out += L',' + s.substr(dot + 1);
    return out;
}
// La superficie de Direct2D sobre la imagen, de un fotograma al siguiente: crearla cada vez costaba 1,7 ms. Guarda una
// referencia a la imagen; se suelta al apagar la capa, si cambia la imagen y antes de ResizeBuffers (overlay_release).
ID3D11Texture2D* g_on;  // la imagen de g_rt; la referencia la tiene g_rt
ID2D1RenderTarget* g_rt;
ID2D1SolidColorBrush* g_brush;
}  // namespace

void overlay_release() {
    if (g_brush) g_brush->Release(), g_brush = nullptr;
    if (g_rt) g_rt->Release(), g_rt = nullptr;
    g_on = nullptr;
}

// Con g_imm_lock, en el Present, como menu_draw: Direct2D dibuja con el contexto inmediato.
void overlay_draw(ID3D11Texture2D* back) {
    const int level = g_opt.overlay;
    if (level <= 0) return overlay_release();
    static double cost_ms;  // lo que tardó la capa en el fotograma anterior, en el procesador
    u64 start = process_time_us();
    LiveStats s;
    static std::vector<float> recent;
    telemetry_live(s, recent);
    static ID2D1Factory* factory;
    static IDWriteTextFormat *big, *text;
    static bool failed;
    if (failed) return;
    if (!factory) {
        IDWriteFactory* dw = nullptr;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory)) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw))) ||
            FAILED(dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 30, L"es-es", &big)) ||
            FAILED(dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19, L"es-es", &text))) {
            if (dw) dw->Release();
            failed = true;
            return complain("capa de depuración: sin Direct2D");
        }
        for (IDWriteTextFormat* f : {big, text}) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        dw->Release();
    }
    if (back != g_on) {
        overlay_release();
        IDXGISurface* surface = nullptr;
        back->QueryInterface(IID_PPV_ARGS(&surface));
        auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        HRESULT hr = surface ? factory->CreateDxgiSurfaceRenderTarget(surface, &props, &g_rt) : E_NOINTERFACE;
        if (surface) surface->Release();
        if (FAILED(hr) || FAILED(g_rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &g_brush))) {
            overlay_release(), failed = true;
            return complain("capa de depuración: no se puede dibujar sobre la imagen (%08lx)", hr);
        }
        g_on = back;
    }
    ID2D1RenderTarget* rt = g_rt;
    ID2D1SolidColorBrush* brush = g_brush;
    auto fill = [&](float l, float t, float r, float b, D2D1::ColorF c) { brush->SetColor(c), rt->FillRectangle(D2D1::RectF(l, t, r, b), brush); };
    auto write = [&](const std::wstring& str, IDWriteTextFormat* f, float l, float t, float r, float b, D2D1::ColorF c) {
        brush->SetColor(c), rt->DrawText(str.c_str(), UINT32(str.size()), f, D2D1::RectF(l, t, r, b), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };

    const u32 want = g_opt.flip_mode == 2 ? 60 : 30;  // lo que pide el juego
    const double target = 1000.0 / want;
    const D2D1::ColorF good(0.45f, 0.85f, 0.45f), warn(0.95f, 0.8f, 0.3f), bad(0.95f, 0.35f, 0.3f), dim(0.75f, 0.74f, 0.7f), white(0.95f, 0.94f, 0.9f);
    const D2D1::ColorF fps_color = s.fps + 1 >= want ? good : s.fps * 5 >= want * 4 ? warn : bad;
    std::vector<std::wstring> lines;
    std::wstring pending;  // la resolución elegida en el menú, si aún no se usa (#75)
    if (level >= 2) {
        lines.push_back(L"el peor " + number(s.max_ms, 1) + L" ms · más de 40 ms: " + std::to_wstring(s.late));
        lines.push_back(L"dibujos por fotograma: " + number(s.draws, 0));
        lines.push_back(L"memoria: en uso " + number(s.ws_mb, 0) + L" MB · privada " + number(s.priv_mb, 0) + L" MB");
        lines.push_back(L"gráfica: " + number(s.gpu_mb, 0) + L" MB · texturas " + number(s.textures, 0));
        lines.push_back(L"búferes " + number(s.buffers, 0) + L" · shaders " + number(s.shaders, 0));
        u32 ow, oh;
        int scaler;
        window_output(ow, oh, scaler);
        auto size = [](u32 a, u32 b) { return std::to_wstring(a) + L"×" + std::to_wstring(b); };
        lines.push_back(L"imagen " + size(u32(g_opt.width), u32(g_opt.height)) +
                        (scaler ? L" → " + size(ow, oh) + (scaler == 1 ? L" (Windows)" : L" (el port)") : std::wstring()));
        lines.push_back(L"objetivo " + std::to_wstring(want) + L" fps · capa " + number(cost_ms, 2) + L" ms");
        if (g_opt.next_height && g_opt.next_height != g_opt.height) pending = L"reinicia al confirmar: " + size(u32(g_opt.next_height * 16 / 9), u32(g_opt.next_height));
    }
    constexpr float kLeft = 16, kTop = 16, kPad = 12, kHead = 44, kLine = 26, kGraphH = 80, kBar = 2;
    constexpr u32 kFrames = 240;
    const float w = level >= 2 ? kPad * 2 + kFrames * kBar : 250;
    const float h = kPad * 2 + kHead + (level >= 2 ? kGraphH + 8 + kLine * float(lines.size() + !pending.empty()) : 0);

    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Scale(float(g_opt.width) / 1920, float(g_opt.height) / 1080));  // coordenadas de 1920x1080, como el menú
    fill(kLeft, kTop, kLeft + w, kTop + h, D2D1::ColorF(0, 0, 0, 0.62f));
    float x = kLeft + kPad, y = kTop + kPad;
    write(std::to_wstring(s.fps) + L" fps", big, x, y, x + 140, y + kHead, fps_color);
    write(number(s.avg_ms, 1) + L" ms", text, x + 140, y + 4, x + 250, y + kHead, dim);
    y += kHead;
    if (level >= 2) {
        // Un palito por fotograma, de 0 a 50 ms; la raya, lo que debería durar. Verde hasta un 15 % más; rojo, de 40 ms arriba.
        const float base = y + kGraphH, scale = kGraphH / 50;
        fill(x, y, x + kFrames * kBar, base, D2D1::ColorF(1, 1, 1, 0.06f));
        float bx = x + float(kFrames - recent.size()) * kBar;
        for (float ms : recent) {
            float top = base - std::min(ms, 50.0f) * scale;
            fill(bx, top, bx + kBar, base, ms <= target * 1.15 ? good : ms <= 40 ? warn : bad);
            bx += kBar;
        }
        fill(x, base - float(target) * scale - 1, x + kFrames * kBar, base - float(target) * scale, D2D1::ColorF(1, 1, 1, 0.5f));
        y = base + 8;
        for (const std::wstring& l : lines) write(l, text, x, y, x + kFrames * kBar, y + kLine, white), y += kLine;
        if (!pending.empty()) write(pending, text, x, y, x + kFrames * kBar, y + kLine, warn);
    }
    HRESULT hr = rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) overlay_release();  // se rehace en el siguiente fotograma
    else if (FAILED(hr)) overlay_release(), failed = true, complain("capa de depuración: Direct2D %08lx", hr);
    cost_ms = double(process_time_us() - start) / 1000;
}
