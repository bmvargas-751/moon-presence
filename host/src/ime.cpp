// Teclado en pantalla de la PS4 (sceImeDialog): un cuadro para escribir dentro de la ventana del juego, con Direct2D.
// En DS3 PC (1.15.2.0, ef5e07c5…498c) el teclado es el de Steam (SoftwareKeyboard::detail::SoftwareKeyboardManagerImpl,
// 0x14191fb70) y el menú tiene su propio cuadro, AppMenu::TextInputDialog.
// BB 1.09 (941f887a…5ae7), clase de la tabla 0x8052e3ff0: 0x802903f80 abre (texto inicial, título y guía), 0x802903df0
// lee el estado (resultado 0: copia el texto; 1 o 2: deja el nombre que había) y 0x802903e70 cierra. La misma clase en DS3 PS4 (0x8047436f8).
#include "cg2.h"

#include <d2d1.h>
#include <dwrite.h>

#include <mutex>
#include <string>

namespace {
struct ImeParam {  // SceImeDialogParam
    i32 user, type;
    u64 languages;
    i32 enter, method;
    void* filter;
    u32 option, max;
    char16_t* text;
    float x, y;
    i32 halign, valign;
    const char16_t* placeholder;
    const char16_t* title;
};
enum { kNone = 0, kRunning = 1, kFinished = 2 };  // estado
enum { kOk = 0, kCanceled = 1, kAborted = 2 };   // resultado
constexpr u32 kCross = 0x4000, kCircle = 0x2000;

std::mutex g_lock;
int g_status = kNone, g_result = kOk;
std::u16string g_text, g_title, g_hint;
bool g_fresh;        // el texto inicial sigue seleccionado: lo primero que se escriba lo sustituye
u32 g_max;
char16_t* g_out;     // búfer del juego, de g_max + 1 letras
u32 g_last, g_hide;  // botones del mando en la última lectura; los que se pulsaron para cerrar, ocultos hasta soltarlos

std::string utf8(const std::u16string& s) {
    std::string out(s.size() * 3, '\0');
    int n = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s.data()), int(s.size()), out.data(), int(out.size()), nullptr, nullptr);
    out.resize(std::max(n, 0));
    return out;
}
std::u16string bounded(const char16_t* s, size_t max) {
    std::u16string out;
    for (; s && *s && out.size() < max; s++) out += *s;
    return out;
}
void finish(int result) {  // con g_lock
    if (result == kOk && g_out) memcpy(g_out, g_text.c_str(), (g_text.size() + 1) * 2);
    g_result = result, g_status = kFinished, g_hide = g_last;
    if (result == kOk) logf("teclado: aceptado «%s»", utf8(g_text).c_str());
    else logf("teclado: %s", result == kCanceled ? "cancelado" : "interrumpido");
}
}  // namespace

HLE(int, sceImeDialogInit, (const ImeParam* p, const void*)) {
    std::lock_guard lock(g_lock);
    g_max = p->max, g_out = p->text;
    g_text = bounded(p->text, g_max);
    g_title = bounded(p->title, 128), g_hint = bounded(p->placeholder, 128);
    logf("teclado: hasta %u letras, tipo %d, idiomas %#llx, opción %#x; título «%s», guía «%s», inicial «%s»", p->max, p->type,
         static_cast<unsigned long long>(p->languages), p->option, utf8(g_title).c_str(), utf8(g_hint).c_str(), utf8(g_text).c_str());
    if (g_text.empty()) g_text = bounded(u"Cazador", g_max);
    g_fresh = true, g_result = kOk, g_status = kRunning;
    return 0;
}
HLE(int, sceImeDialogGetStatus, ()) {
    std::lock_guard lock(g_lock);
    return g_status;
}
HLE(int, sceImeDialogGetResult, (i32* r)) {
    std::lock_guard lock(g_lock);
    r[0] = g_result;
    return 0;
}
HLE(int, sceImeDialogTerm, ()) {
    std::lock_guard lock(g_lock);
    g_status = kNone, g_out = nullptr;
    return 0;
}
HLE(int, sceImeDialogAbort, ()) {
    std::lock_guard lock(g_lock);
    if (g_status == kRunning) finish(kAborted);
    return 0;
}

// Teclado del PC (window_proc). Intro acepta, Esc cancela; las flechas, Inicio y Fin quitan la selección.
bool ime_input(UINT msg, WPARAM wp) {
    std::lock_guard lock(g_lock);
    if (g_status != kRunning) return false;
    if (msg == WM_KEYDOWN) {
        if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_HOME || wp == VK_END) g_fresh = false;
        return false;
    }
    if (msg != WM_CHAR) return false;
    char16_t c = char16_t(wp);
    if (c == u'\r') finish(kOk);
    else if (c == 0x1B) finish(kCanceled);
    else if (c == 0x08) {
        if (g_fresh) g_text.clear();
        else if (!g_text.empty()) g_text.pop_back();
        g_fresh = false;
    } else if (c >= 0x20 && c != 0x7F && (c < 0xD800 || c > 0xDFFF)) {  // sin controles ni letras fuera del plano básico
        if (g_fresh) g_text.clear(), g_fresh = false;
        if (g_text.size() < g_max) g_text += c;
    }
    return true;
}

// Mando (scePadReadState): con el cuadro abierto, ✕ acepta y ○ cancela, y el juego no ve nada.
bool ime_pad(u32& buttons) {
    std::lock_guard lock(g_lock);
    u32 down = buttons & ~g_last;
    g_last = buttons;
    if (g_status == kRunning) {
        if (down & kCross) finish(kOk);
        else if (down & kCircle) finish(kCanceled);
        buttons = 0;
        return true;
    }
    g_hide &= buttons;
    buttons &= ~g_hide;
    return false;
}

// Encima de la imagen, antes de presentarla (Swap_Present). Coordenadas del búfer de 1920x1080.
void ime_draw(ID3D11Texture2D* back) {
    std::u16string text, title, hint;
    bool fresh;
    u32 max;
    {
        std::lock_guard lock(g_lock);
        if (g_status != kRunning) return;
        text = g_text, title = g_title.empty() ? u"Nombre" : g_title, hint = g_hint, fresh = g_fresh, max = g_max;
    }
    static ID2D1Factory* factory;
    static IDWriteFactory* dw;
    static IDWriteTextFormat *big, *small;
    if (!factory) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory)) ||
            FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw))))
            return complain("teclado: sin Direct2D");
        dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 44, L"es-es", &big);
        dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 26, L"es-es", &small);
        big->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), small->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    IDXGISurface* surface = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    back->QueryInterface(IID_PPV_ARGS(&surface));
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (!surface || FAILED(factory->CreateDxgiSurfaceRenderTarget(surface, &props, &rt))) {
        if (surface) surface->Release();
        return complain("teclado: no se puede dibujar sobre la imagen");
    }
    auto wide = [](const std::u16string& s) { return reinterpret_cast<const wchar_t*>(s.c_str()); };
    ID2D1SolidColorBrush* brush;
    rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.55f), &brush);
    auto fill = [&](float l, float t, float r, float b, D2D1::ColorF c) { brush->SetColor(c), rt->FillRectangle(D2D1::RectF(l, t, r, b), brush); };
    auto frame = [&](float l, float t, float r, float b, D2D1::ColorF c) { brush->SetColor(c), rt->DrawRectangle(D2D1::RectF(l, t, r, b), brush, 2); };
    auto write = [&](const std::u16string& s, IDWriteTextFormat* f, float l, float t, float r, float b, D2D1::ColorF c) {
        brush->SetColor(c), rt->DrawText(wide(s), UINT32(s.size()), f, D2D1::RectF(l, t, r, b), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    rt->BeginDraw();
    rt->SetTransform(D2D1::Matrix3x2F::Scale(float(g_opt.width) / 1920, float(g_opt.height) / 1080));  // coordenadas de 1920x1080 (#45)
    fill(0, 0, 1920, 1080, D2D1::ColorF(0, 0, 0, 0.55f));
    fill(480, 380, 1440, 700, D2D1::ColorF(0.05f, 0.05f, 0.06f, 0.94f));
    frame(480, 380, 1440, 700, D2D1::ColorF(0.55f, 0.5f, 0.4f));
    write(title, small, 520, 405, 1400, 445, D2D1::ColorF(0.8f, 0.77f, 0.7f));
    fill(520, 460, 1400, 550, D2D1::ColorF(0, 0, 0, 0.7f));
    frame(520, 460, 1400, 550, D2D1::ColorF(0.35f, 0.33f, 0.3f));
    float width = 0;
    if (IDWriteTextLayout* layout; !text.empty() && SUCCEEDED(dw->CreateTextLayout(wide(text), UINT32(text.size()), big, 2000, 90, &layout))) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(layout->GetMetrics(&m))) width = m.widthIncludingTrailingWhitespace;
        layout->Release();
    }
    if (fresh && !text.empty()) fill(538, 474, 542 + width, 536, D2D1::ColorF(0.4f, 0.33f, 0.2f));
    if (text.empty()) write(hint, big, 540, 476, 1380, 540, D2D1::ColorF(0.45f, 0.45f, 0.45f));
    else write(text, big, 540, 476, 1380, 540, D2D1::ColorF(1, 1, 1));
    if (!fresh && GetTickCount64() / 500 % 2 == 0) fill(542 + width, 478, 545 + width, 534, D2D1::ColorF(1, 1, 1));
    std::string count = std::to_string(text.size()) + "/" + std::to_string(max);
    small->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    write(std::u16string(count.begin(), count.end()), small, 1200, 560, 1400, 595, D2D1::ColorF(0.6f, 0.6f, 0.6f));
    small->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    write(u"Intro o A: aceptar     Esc o B: cancelar     Retroceso: borrar", small, 480, 630, 1440, 670, D2D1::ColorF(0.7f, 0.7f, 0.7f));
    small->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    if (HRESULT hr = rt->EndDraw(); FAILED(hr)) complain("teclado: Direct2D %08lx", hr);
    brush->Release(), rt->Release(), surface->Release();
}
