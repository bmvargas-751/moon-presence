// Panel de depuración y telemetría en tiempo real (#73, #88): arriba a la izquierda, encima de la imagen y debajo de los menús.
// Modo 1 («Solo FPS»): barra compacta con indicador de estado, FPS, tiempo medio y 1% Low.
// Modo 2 («Completo, izquierda») / Modo 3 («Completo, derecha»): ventana estructurada por secciones (Fotogramas, Sistema y memoria, Gráficos D3D11, Escena y estado)
// con gráfica de los últimos 250 fotogramas, guías de objetivo y tirón (40 ms), 1% Low, P99, CPU, hilos, RAM/PS4/VRAM,
// recursos D3D11 sin abreviaturas crípticas y mapa/coordenadas en vivo.
#include "cg2.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <string>
#include <vector>

namespace {

std::wstring number(double v, int decimals) {  // coma decimal y punto en los miles (4+ cifras: 5.266 MB, 71.839)
    if (!std::isfinite(v)) return L"0";
    const bool neg = v < 0;
    wchar_t b[48];
    swprintf(b, 48, L"%.*f", decimals, std::fabs(v));
    std::wstring s(b), out;
    bool nonzero = false;
    for (wchar_t ch : s)
        if (ch >= L'1' && ch <= L'9') { nonzero = true; break; }
    if (neg && nonzero) out += L'-';
    const size_t dot = s.find(L'.'), whole = dot == std::wstring::npos ? s.size() : dot;
    for (size_t i = 0; i < whole; i++) {
        if (i && (whole - i) % 3 == 0 && whole > 3) out += L'.';
        out += s[i];
    }
    if (dot != std::wstring::npos) out += L',' + s.substr(dot + 1);
    return out;
}

std::wstring format_session(double seconds) {
    const u64 total = seconds > 0 ? u64(seconds) : 0;
    const u64 h = total / 3600, m = (total / 60) % 60, s = total % 60;
    wchar_t b[32];
    if (h > 0) swprintf(b, 32, L"%llu:%02llu:%02llu", h, m, s);
    else swprintf(b, 32, L"%02llu:%02llu", m, s);
    return b;
}

std::wstring size_str(u32 w, u32 h) { return std::to_wstring(w) + L"×" + std::to_wstring(h); }

// La superficie de Direct2D sobre el backbuffer se reutiliza entre fotogramas (crearla cada vez costaba ~1,7 ms).
// Se libera al apagar el panel, si cambia el backbuffer y antes de ResizeBuffers (overlay_release).
ID3D11Texture2D* g_on;
ID2D1RenderTarget* g_rt;
ID2D1SolidColorBrush* g_brush;

enum class Tone { Value, Muted, Good, Warn, Bad, Accent };
struct Row {
    bool section = false;
    std::wstring label;
    std::wstring value;
    Tone tone = Tone::Value;
};

}  // namespace

FrameWindowStats overlay_frame_stats(const std::vector<float>& recent) {
    FrameWindowStats out;
    if (recent.empty()) return out;
    float buf[256];
    const size_t n = std::min<size_t>(recent.size(), std::size(buf));
    std::copy_n(recent.end() - ptrdiff_t(n), n, buf);
    std::sort(buf, buf + n);
    const size_t p99_idx = std::min<size_t>(n - 1, std::max<size_t>(size_t(std::ceil(double(n) * 0.99)), 1) - 1);
    out.p99_ms = double(buf[p99_idx]);
    const size_t tail_n = std::max<size_t>((n + 99) / 100, 1);
    double tail_sum = 0;
    for (size_t i = n - tail_n; i < n; i++) tail_sum += double(buf[i]);
    const double tail_avg = tail_sum / double(tail_n);
    out.low1_fps = tail_avg > 0.0 ? 1000.0 / tail_avg : 0.0;
    return out;
}

void overlay_release() {
    if (g_brush) g_brush->Release(), g_brush = nullptr;
    if (g_rt) g_rt->Release(), g_rt = nullptr;
    g_on = nullptr;
}

// Con g_imm_lock, en el Present, antes de menu_draw y debug_draw.
void overlay_draw(ID3D11Texture2D* back) {
    const int level = g_opt.overlay;
    if (level <= 0) return overlay_release();
    static double cost_ms;
    const u64 start = process_time_us();

    LiveStats s;
    static std::vector<float> recent;
    telemetry_live(s, recent);
    const FrameWindowStats fw = overlay_frame_stats(recent);

    static ID2D1Factory* factory;
    static IDWriteTextFormat *title_fmt, *sec_fmt, *label_fmt, *big_fps, *mid_mono, *val_fmt, *compact_fps, *meta_fmt;
    static bool failed;
    if (failed) return;
    if (!factory) {
        IDWriteFactory* dw = nullptr;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory)) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw))) ||
            FAILED(dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16.0f, L"es-es", &title_fmt)) ||
            FAILED(dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.5f, L"es-es", &sec_fmt)) ||
            FAILED(dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"es-es", &label_fmt)) ||
            FAILED(dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 28.0f, L"es-es", &big_fps)) ||
            FAILED(dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 22.0f, L"es-es", &compact_fps)) ||
            FAILED(dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 17.5f, L"es-es", &mid_mono)) ||
            FAILED(dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16.0f, L"es-es", &val_fmt)) ||
            FAILED(dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.5f, L"es-es", &meta_fmt))) {
            if (dw) dw->Release();
            failed = true;
            return complain("panel de depuración: sin Direct2D");
        }
        for (IDWriteTextFormat* f : {title_fmt, sec_fmt, label_fmt, big_fps, compact_fps, mid_mono, val_fmt, meta_fmt}) {
            f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        dw->Release();
    }
    if (back != g_on) {
        overlay_release();
        IDXGISurface* surface = nullptr;
        back->QueryInterface(IID_PPV_ARGS(&surface));
        auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        HRESULT hr = surface ? factory->CreateDxgiSurfaceRenderTarget(surface, &props, &g_rt) : E_NOINTERFACE;
        if (surface) surface->Release();
        if (FAILED(hr) || FAILED(g_rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &g_brush))) {
            overlay_release(), failed = true;
            return complain("panel de depuración: no se puede dibujar sobre la imagen (%08lx)", hr);
        }
        g_on = back;
    }

    ID2D1RenderTarget* rt = g_rt;
    ID2D1SolidColorBrush* brush = g_brush;
    auto fill = [&](float l, float t, float r, float b, D2D1::ColorF c) {
        brush->SetColor(c), rt->FillRectangle(D2D1::RectF(l, t, r, b), brush);
    };
    auto box = [&](float l, float t, float r, float b, D2D1::ColorF bg, D2D1::ColorF border, float stroke = 1.5f) {
        fill(l, t, r, b, bg);
        brush->SetColor(border), rt->DrawRectangle(D2D1::RectF(l, t, r, b), brush, stroke);
    };
    auto write = [&](const std::wstring& str, IDWriteTextFormat* f, DWRITE_TEXT_ALIGNMENT align, float l, float t, float r, float b, D2D1::ColorF c) {
        f->SetTextAlignment(align), brush->SetColor(c);
        rt->DrawText(str.c_str(), UINT32(str.size()), f, D2D1::RectF(l, t, r, b), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };

    const u32 want = g_opt.flip_mode == 2 ? 60 : 30;
    const double target = 1000.0 / want;
    const D2D1::ColorF panel_bg(0.04f, 0.05f, 0.07f, 0.88f);
    const D2D1::ColorF panel_border(0.38f, 0.72f, 0.84f, 0.55f);
    const D2D1::ColorF divider(0.38f, 0.72f, 0.84f, 0.24f);
    const D2D1::ColorF cyan(0.48f, 0.80f, 0.92f);
    const D2D1::ColorF label_col(0.80f, 0.84f, 0.88f);
    const D2D1::ColorF val_col(0.96f, 0.95f, 0.92f);
    const D2D1::ColorF muted(0.66f, 0.70f, 0.75f);
    const D2D1::ColorF good(0.45f, 0.88f, 0.52f);
    const D2D1::ColorF warn(0.96f, 0.76f, 0.30f);
    const D2D1::ColorF bad(0.96f, 0.38f, 0.34f);

    const D2D1::ColorF fps_color = s.fps + 1 >= want ? good : s.fps * 5 >= want * 4 ? warn : bad;
    auto color_for = [&](Tone t) {
        switch (t) {
        case Tone::Good:   return good;
        case Tone::Warn:   return warn;
        case Tone::Bad:    return bad;
        case Tone::Accent: return cyan;
        case Tone::Muted:  return muted;
        case Tone::Value:  return val_col;
        }
        return val_col;
    };

    constexpr float kMargin = 18.0f, kTop = 16.0f;

    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Scale(float(g_opt.width) / 1920.0f, float(g_opt.height) / 1080.0f));

    if (level == 1) {
        // Modo 1 («Solo FPS»): barra compacta con estado, FPS, tiempo medio y 1% Low.
        const bool has_low = !recent.empty() && fw.low1_fps > 0.0;
        const float w = has_low ? 350.0f : 238.0f, h = 44.0f, left = kMargin;
        box(left, kTop, left + w, kTop + h, panel_bg, panel_border, 1.5f);
        fill(left + 14.0f, kTop + 18.0f, left + 22.0f, kTop + 26.0f, fps_color);
        write(std::to_wstring(s.fps) + L" FPS", compact_fps, DWRITE_TEXT_ALIGNMENT_LEADING,
              left + 30.0f, kTop, left + 140.0f, kTop + h, fps_color);
        std::wstring right = number(s.avg_ms, 1) + L" ms";
        if (has_low) right += L"  ·  1% " + number(fw.low1_fps, 0);
        write(right, val_fmt, DWRITE_TEXT_ALIGNMENT_TRAILING,
              left + 130.0f, kTop, left + w - 14.0f, kTop + h, val_col);
    } else {
        // Modo 2 («Completo»): ventana de depuración y telemetría en tiempo real.
        DebugOverlayInfo dbg;
        debug_overlay_info(dbg);

        u32 ow = 0, oh = 0;
        int scaler = 0;
        window_output(ow, oh, scaler);

        std::vector<Row> rows;
        rows.reserve(16);

        const Tone hitch_tone = s.late > 0 ? Tone::Bad : s.total_late > 0 ? Tone::Warn : Tone::Good;
        rows.push_back({false, L"Pico y tirones (>40 ms)",
                        L"Máx. " + number(s.max_ms, 1) + L" ms · " + std::to_wstring(s.late) + L"/s (" + std::to_wstring(s.total_late) + L" total)",
                        hitch_tone});

        rows.push_back({true, L"Sistema y memoria", L"", Tone::Accent});
        const Tone cpu_tone = s.cpu_pct >= 85.0 ? Tone::Warn : Tone::Value;
        rows.push_back({false, L"Uso de CPU",
                        number(s.cpu_pct, 1) + L" % · " + std::to_wstring(s.threads) + L" hilos activos",
                        cpu_tone});
        rows.push_back({false, L"Memoria RAM",
                        L"Física " + number(s.ws_mb, 0) + L" MB · Privada " + number(s.priv_mb, 0) + L" MB",
                        Tone::Value});
        rows.push_back({false, L"Memoria PS4",
                        L"Mapeada " + number(s.guest_mb, 0) + L" MB",
                        Tone::Value});
        std::wstring vram;
        if (g_opt.warp && s.gpu_mb < 1.0 && s.gpu_shared_mb < 1.0) {
            vram = L"Software (WARP)";
        } else {
            vram = L"Dedicada " + number(s.gpu_mb, 0) + L" MB";
            if (s.gpu_shared_mb >= 1.0) vram += L" · Comp. " + number(s.gpu_shared_mb, 0) + L" MB";
        }
        rows.push_back({false, L"Memoria gráfica (VRAM)", std::move(vram), Tone::Value});

        rows.push_back({true, L"Gráficos (D3D11)", L"", Tone::Accent});
        rows.push_back({false, L"Llamadas de dibujo",
                        number(s.draws, 0) + L" / fotograma · " + number(s.lists, 0) + L" listas",
                        Tone::Value});
        rows.push_back({false, L"Texturas y vistas",
                        number(s.textures, 0) + L" texturas · " + number(s.views, 0) + L" vistas",
                        Tone::Value});
        rows.push_back({false, L"Búferes y shaders",
                        number(s.buffers, 0) + L" búferes · " + number(s.shaders, 0) + L" shaders",
                        Tone::Value});
        std::wstring video = size_str(u32(g_opt.width), u32(g_opt.height));
        if (scaler) video += L" → " + size_str(ow, oh) + (scaler == 1 ? L" (Windows)" : L" (Nítido)");
        else video += L" (Nativa)";
        rows.push_back({false, L"Resolución", std::move(video), Tone::Value});
        if (g_opt.next_height && g_opt.next_height != g_opt.height) {
            rows.push_back({false, L"Cambio pendiente",
                            size_str(u32(g_opt.next_height * 16 / 9), u32(g_opt.next_height)) + L" al confirmar",
                            Tone::Warn});
        }

        rows.push_back({true, L"Escena y estado", L"", Tone::Accent});
        const bool has_map = dbg.map[0] && dbg.map != std::string_view("sin mapa");
        std::wstring scene = has_map ? widen(dbg.map) : L"Menú / Cargando";
        if (dbg.player_ok) {
            scene += L" · " + number(dbg.pos[0], 1) + L", " + number(dbg.pos[1], 1) + L", " + number(dbg.pos[2], 1);
        }
        rows.push_back({false, L"Mapa y posición", std::move(scene), (has_map || dbg.player_ok) ? Tone::Value : Tone::Muted});

        std::wstring state = dbg.frozen ? L"Guardado protegido" : L"Guardado en disco";
        if (dbg.flying) state += L" · Vuelo";
        if (dbg.active_cheats > 0) state += L" · " + std::to_wstring(dbg.active_cheats) + (dbg.active_cheats == 1 ? L" truco" : L" trucos");
        const Tone state_tone = (dbg.flying || dbg.active_cheats > 0) ? (dbg.frozen ? Tone::Good : Tone::Warn) : (dbg.frozen ? Tone::Good : Tone::Muted);
        rows.push_back({false, L"Estado de partida", std::move(state), state_tone});

        constexpr float kPad = 15.0f, kTitleH = 22.0f, kHeroH = 36.0f, kGraphH = 74.0f, kBar = 2.0f;
        constexpr float kRowH = 24.0f, kSecH = 27.0f;
        constexpr u32 kFrames = 250;
        const float inner_w = kFrames * kBar;  // 500 px
        const float w = inner_w + kPad * 2.0f;  // 530 px

        float rows_h = 0;
        for (const Row& r : rows) rows_h += r.section ? kSecH : kRowH;
        const float h = kPad + kTitleH + 2.0f + kHeroH + 6.0f + kGraphH + 8.0f + rows_h + kPad;
        const float left = level == 3 ? (1920.0f - kMargin - w) : kMargin;

        box(left, kTop, left + w, kTop + h, panel_bg, panel_border, 1.5f);

        const float x0 = left + kPad, x1 = x0 + inner_w;
        float y = kTop + kPad;

        // 1. Barra superior: título y metadatos de sesión
        write(L"Depuración en tiempo real", title_fmt, DWRITE_TEXT_ALIGNMENT_LEADING, x0, y, x0 + 230.0f, y + kTitleH, cyan);
        const std::wstring meta = L"Sesión " + format_session(s.seconds) + L" · Meta " + std::to_wstring(want) + L" FPS · " + number(cost_ms, 2) + L" ms";
        write(meta, meta_fmt, DWRITE_TEXT_ALIGNMENT_TRAILING, x0 + 205.0f, y, x1, y + kTitleH, muted);
        y += kTitleH + 2.0f;

        // 2. Lectura principal: FPS, tiempo medio, 1% Low y P99
        write(std::to_wstring(s.fps) + L" FPS", big_fps, DWRITE_TEXT_ALIGNMENT_LEADING, x0, y, x0 + 135.0f, y + kHeroH, fps_color);
        write(number(s.avg_ms, 1) + L" ms", mid_mono, DWRITE_TEXT_ALIGNMENT_LEADING, x0 + 130.0f, y + 2.0f, x0 + 230.0f, y + kHeroH, val_col);
        const D2D1::ColorF low_col = fw.low1_fps + 2.0 >= want ? good : fw.low1_fps * 5.0 >= want * 3.5 ? warn : bad;
        const std::wstring stab = L"1% Low " + number(fw.low1_fps, 1) + L" FPS · P99 " + number(fw.p99_ms, 1) + L" ms";
        write(stab, val_fmt, DWRITE_TEXT_ALIGNMENT_TRAILING, x0 + 215.0f, y + 2.0f, x1, y + kHeroH, recent.empty() ? muted : low_col);
        y += kHeroH + 6.0f;

        // 3. Gráfica de tiempos de los últimos 250 fotogramas (0–50 ms), agrupando barras contiguas idénticas
        const float base = y + kGraphH, scale = kGraphH / 50.0f;
        box(x0, y, x1, base, D2D1::ColorF(0.015f, 0.02f, 0.03f, 0.78f), D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.11f), 1.0f);
        float bx = x0 + float(kFrames - std::min<size_t>(recent.size(), kFrames)) * kBar;
        const size_t start_idx = recent.size() > kFrames ? recent.size() - kFrames : 0;
        int run_band = -1;
        float run_x0 = bx, run_top = base;
        auto flush_run = [&](float end_x) {
            if (run_band < 0 || end_x <= run_x0) return;
            brush->SetColor(run_band == 0 ? good : run_band == 1 ? warn : bad);
            rt->FillRectangle(D2D1::RectF(run_x0, run_top, end_x, base), brush);
        };
        for (size_t i = start_idx; i < recent.size(); i++) {
            const float ms = recent[i];
            const int band = ms <= target * 1.15 ? 0 : ms <= 40.0f ? 1 : 2;
            const float top = base - std::clamp(ms, 0.5f, 50.0f) * scale;
            if (band != run_band || std::fabs(top - run_top) >= 0.35f) {
                flush_run(bx);
                run_band = band, run_x0 = bx, run_top = top;
            }
            bx += kBar;
        }
        flush_run(bx);

        // Guías horizontales con pastilla oscura detrás del texto para no chocar con picos altos
        const float y40 = base - 40.0f * scale;
        fill(x0, y40, x1, y40 + 1.0f, D2D1::ColorF(0.96f, 0.38f, 0.34f, 0.38f));
        fill(x0 + 4.0f, y40 - 15.0f, x0 + 50.0f, y40 - 1.0f, D2D1::ColorF(0.015f, 0.02f, 0.03f, 0.78f));
        write(L"40 ms", meta_fmt, DWRITE_TEXT_ALIGNMENT_LEADING, x0 + 7.0f, y40 - 16.0f, x0 + 60.0f, y40, D2D1::ColorF(0.96f, 0.58f, 0.52f, 0.90f));

        const float y_target = base - float(target) * scale;
        fill(x0, y_target - 0.5f, x1, y_target + 0.5f, D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.55f));
        fill(x1 - 66.0f, y_target - 16.0f, x1 - 4.0f, y_target - 2.0f, D2D1::ColorF(0.015f, 0.02f, 0.03f, 0.78f));
        write(number(target, 1) + L" ms", meta_fmt, DWRITE_TEXT_ALIGNMENT_TRAILING,
              x1 - 68.0f, y_target - 17.0f, x1 - 6.0f, y_target - 1.0f, D2D1::ColorF(0.92f, 0.94f, 0.96f, 0.90f));
        y = base + 8.0f;

        // 4. Secciones y filas clave-valor alineadas
        for (const Row& r : rows) {
            if (r.section) {
                fill(x0, y + 4.0f, x1, y + 5.0f, divider);
                write(r.label, sec_fmt, DWRITE_TEXT_ALIGNMENT_LEADING, x0, y + 6.0f, x1, y + kSecH, cyan);
                y += kSecH;
            } else {
                write(r.label, label_fmt, DWRITE_TEXT_ALIGNMENT_LEADING, x0, y, x0 + 210.0f, y + kRowH, label_col);
                write(r.value, val_fmt, DWRITE_TEXT_ALIGNMENT_TRAILING, x0 + 175.0f, y, x1, y + kRowH, color_for(r.tone));
                y += kRowH;
            }
        }
    }

    const HRESULT hr = rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) overlay_release();
    else if (FAILED(hr)) overlay_release(), failed = true, complain("panel de depuración: Direct2D %08lx", hr);
    cost_ms = double(process_time_us() - start) / 1000.0;
}
