// CoreGraphics2 sobre D3D11, como en DS3 PC. Cada objeto que crea el juego tiene aquí un gemelo de D3D11.
// De momento los métodos originales también se llaman: Scaleform y YEBIS leen los objetos de PS4.
#include <chrono>
#include "cg2.h"
#include "rewrite.h"
#include "stream_out.h"
#include "cg2_table.h"
#include "detile.h"
#include "hook.h"
#include "video.h"

#include <d3d10.h>
#include <d3d11sdklayers.h>
#include <deque>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <bit>
#include <set>
#include <string_view>
#include <shared_mutex>
#include <unordered_set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

static u64 g_back;  // textura del juego que se enseña

// ---- Gemelos.
ID3D11Device* g_dev;
ID3D11DeviceContext* g_imm;
static IDXGISwapChain1* g_swap;
static HWND g_window;
static SharedLock g_twins_lock;
static std::unordered_map<u64, Twin*> g_twins;
static std::unordered_map<u64, u64> g_by_base;  // dirección de los datos de una textura -> recurso del juego
static std::unordered_set<Twin*> g_engine_textures;  // las texturas del motor que hay en g_twins, para texture_at

Twin* twin(u64 p) {
    if (!p) return nullptr;
    std::shared_lock lock(g_twins_lock);
    auto it = g_twins.find(p);
    return it == g_twins.end() ? nullptr : it->second;
}
static std::atomic<u32> g_generation;  // sube cuando una dirección pasa a ser otro objeto: los contextos lo vuelven a poner todo
// El motor asigna la memoria después de crear la textura: se mira en el objeto. Se busca solo entre sus texturas y con el
// candado compartido: con todos los gemelos (92.000 en el título, 1.800 texturas) y en exclusiva, un menú nuevo paraba a todos los hilos (#36).
Twin* texture_at(u64 base, u32 width, u32 height) {
    auto here = [&](Twin* t) { return t->kind == Kind::Texture && t->obj && !t->of && *reinterpret_cast<u64*>(t->guest + 0x20) == base && t->tex.Width == width && t->tex.Height == height; };
    Twin* found = nullptr;
    {
        std::shared_lock lock(g_twins_lock);
        if (auto k = g_by_base.find(base); k != g_by_base.end())
            if (auto it = g_twins.find(k->second); it != g_twins.end() && it->second && here(it->second)) return it->second;
        for (Twin* t : g_engine_textures)
            if (here(t)) {
                found = t;
                break;
            }
    }
    if (found) {
        std::unique_lock lock(g_twins_lock);
        g_by_base[base] = found->guest;
    }
    return found;
}
// El juego reutiliza la dirección: el anterior ya no existe, pero otro hilo puede estar poniéndolo aún. Se suelta más tarde.
static std::atomic<u32> g_presents;
static std::deque<std::pair<u32, Twin*>> g_retired, g_dead;  // con g_twins_lock
static std::deque<std::pair<u32, Twin*>> g_doomed;  // destruidos por el juego, aún en g_twins; con g_twins_lock
static std::deque<std::pair<u32, u64>> g_empty;  // direcciones que se han quedado sin gemelo en g_twins; con g_twins_lock
static std::unordered_set<Twin*> g_layouts;  // los formatos que hay en g_twins; con g_twins_lock
static std::deque<Twin*> g_layout_turn;  // los mismos, en el orden en que se repasan; con g_twins_lock
static std::atomic<u32> g_live;
static std::atomic<u32> g_fog_live;  // copias de la profundidad del host vivas (fog_depth): una o dos por escena, no una por carga (#16)
static std::atomic<u32> g_kinds[9], g_made[9];  // gemelos en g_twins por tipo, y los creados desde el arranque; se cambian con g_twins_lock
static ID3D11InfoQueue* g_info;
static void report_layer() {  // cada clase de aviso, las tres primeras veces
    static std::map<u32, u32> seen;
    if (!g_info) return;
    for (u64 i = 0, n = g_info->GetNumStoredMessages(); i < n; i++) {
        SIZE_T size = 0;
        g_info->GetMessage(i, nullptr, &size);
        std::vector<u8> b(size);
        auto* m = reinterpret_cast<D3D11_MESSAGE*>(b.data());
        if (size && SUCCEEDED(g_info->GetMessage(i, m, &size)) && m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING && seen[m->ID]++ < 3) logf("CAPA %u %s", u32(m->ID), m->pDescription);
    }
    g_info->ClearStoredMessages();
}
// En cada Present, con un tope por vez: tras una carga el juego destruye miles de objetos a la vez y, 600 fotogramas
// después, borrarlos todos de golpe se llevaba 40 ms de un fotograma ya jugando (#34). Se borran fuera del candado.
static void release_retired() {
    std::vector<IUnknown*> gone;
    std::vector<Twin*> freed;
    {
        std::unique_lock lock(g_twins_lock);
        u32 now = g_presents, n = 0;
        for (; !g_doomed.empty() && now - g_doomed.front().first > 60; g_doomed.pop_front()) {
            Twin* t = g_doomed.front().second;  // si la dirección ya es de otro objeto, put() lo ha retirado (se borra a los 600)
            if (auto it = g_twins.find(t->guest); it != g_twins.end() && it->second == t)
                it->second = nullptr, g_live--, g_kinds[u32(t->kind)]--, g_engine_textures.erase(t), g_layouts.erase(t), g_retired.emplace_back(now, t), g_empty.emplace_back(now, t->guest);
        }
        // La dirección sin gemelo dice que el juego la ha reutilizado (g_generation). Hace falta poco: cada contexto lo vuelve
        // a poner todo en cada FinishCommandList o ExecuteCommandList. Se borra a los 600 y, por si algún contexto lleva
        // tiempo sin pasar por ahí, sube g_generation. Antes se quedaban siempre: unas 30.000 en 5 minutos de muertes (#51).
        // De 1.000 en 1.000, cada 60 fotogramas: el candado, en exclusiva, para a los hilos que dibujan.
        static u32 swept;
        if (now - swept >= 60) {
            u32 seen = 0, erased = 0;
            swept = now;
            for (; !g_empty.empty() && now - g_empty.front().first > 600 && seen++ < 1000; g_empty.pop_front())
                if (auto it = g_twins.find(g_empty.front().second); it != g_twins.end() && !it->second) g_twins.erase(it), erased++;
            if (erased) g_generation++;
        }
        // Los formatos no tienen vtable ni pasan por un Release: el juego los devuelve a su reserva y lo primero del objeto
        // cambia (BB 1.09, 941f887a…5ae7). Se retiran los que ya no lo tienen (#50), 8 por fotograma: todos de golpe,
        // cada 300, eran un fotograma de 60 ms cada 10 s.
        for (int k = 0; k < 8 && !g_layout_turn.empty(); k++) {
            Twin* t = g_layout_turn.front();
            g_layout_turn.pop_front();
            if (!g_layouts.count(t)) continue;  // ya retirado: puede estar borrado, no se lee
            u64 first = 0;  // sin VirtualQuery: mide toda la zona, de varios GB en la memoria del juego, y tardaba ms
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(t->guest), &first, 8, &got) || got != 8 || first != t->vtable)
                g_layouts.erase(t), g_doomed.emplace_back(now, t);
            else g_layout_turn.push_back(t);
        }
        for (; !g_retired.empty() && now - g_retired.front().first > 8 && n++ < 1000; g_retired.pop_front()) {
            Twin* t = g_retired.front().second;
            if (t->obj) gone.push_back(t->obj);
            if (t->fog) gone.push_back(t->fog), g_fog_live -= t->kind == Kind::Texture;
            t->obj = t->fog = nullptr, t->kind = Kind::None, g_dead.emplace_back(now, t);
        }
        for (; !g_dead.empty() && now - g_dead.front().first > 600 && freed.size() < 1000; g_dead.pop_front()) freed.push_back(g_dead.front().second);
    }
    {
        SECTION(time, "·soltar los retirados");
        for (IUnknown* o : gone) o->Release();
    }
    SECTION(time, "·borrar los gemelos");
    for (Twin* t : freed) delete t;
}
// El juego destruye sus objetos por la ranura 0 de la vtable: se engancha la de cada clase la primera vez que aparece.
// En g_twins queda la dirección sin gemelo, para saber que se ha reutilizado.
typedef GUEST u64 (*Destroy)(u64);
static std::map<u64, Destroy> g_destroy;  // por vtable; con g_twins_lock
static u32 g_destroyed;  // con g_twins_lock
static GUEST u64 h_destroy(u64 p) {
    Destroy original;
    {
        std::unique_lock lock(g_twins_lock);
        original = g_destroy[*reinterpret_cast<u64*>(p)];
        if (auto it = g_twins.find(p); it != g_twins.end() && it->second) {
            g_destroyed++, g_doomed.emplace_back(g_presents, it->second);
        }
    }
    return original(p);
}
static void watch_destroy(u64 p) {
    static Module* m = module_by_id(1);
    u64 vtable = p ? *reinterpret_cast<u64*>(p) : 0;
    if (vtable - u64(m->base) >= m->size || *reinterpret_cast<u64*>(vtable) - u64(m->base) >= m->segs[0].memsz) return;  // sin objeto o sin vtable
    auto [it, fresh] = g_destroy.try_emplace(vtable);
    if (!fresh) return;
    DWORD old;
    Destroy* slot = reinterpret_cast<Destroy*>(vtable);
    VirtualProtect(slot, 8, PAGE_READWRITE, &old);
    it->second = std::exchange(*slot, h_destroy);
}
// YEBIS suelta sus recursos con Release, en la ranura 2 como en COM. BB 1.09 (941f887a…5ae7): 0x802a52480 (búferes),
// 0x802a4ada0 (texturas) y 0x802a489a0 (vistas); el mismo código en DS3 PS4 (0x8007af690). Si la cuenta llega a 0 y el
// objeto no lleva la marca de +0xC, el juego lo borra (ranura 12, u 11 en las vistas) o espera a que la GPU acabe con él.
// Entonces el gemelo se retira como los que destruye el motor. Antes no se retiraba nunca: unos 4.300 gemelos por muerte.
typedef GUEST u32 (*Release)(u64);
static std::map<u64, Release> g_release;  // por vtable; con g_twins_lock
static u32 g_released;  // con g_twins_lock
static GUEST u32 h_release(u64 p) {
    Release original;
    {
        std::unique_lock lock(g_twins_lock);
        original = g_release[*reinterpret_cast<u64*>(p)];
    }
    bool owned = *reinterpret_cast<u32*>(p + 0xC) == 0;  // antes de llamar: si se borra, ya no se puede leer
    u32 before = original(p);
    if (before == 1 && owned) {
        std::unique_lock lock(g_twins_lock);
        if (auto it = g_twins.find(p); it != g_twins.end() && it->second) g_released++, g_doomed.emplace_back(g_presents, it->second);
    }
    return before;
}
static void watch_release(u64 p) {  // con g_twins_lock
    static Module* m = module_by_id(1);
    u64 vtable = p ? *reinterpret_cast<u64*>(p) : 0;
    if (vtable - u64(m->base) >= m->size || reinterpret_cast<u64*>(vtable)[2] - u64(m->base) >= m->segs[0].memsz) return;  // sin objeto o sin Release
    auto [it, fresh] = g_release.try_emplace(vtable);
    if (!fresh) return;
    DWORD old;
    Release* slot = reinterpret_cast<Release*>(vtable) + 2;
    VirtualProtect(slot, 8, PAGE_READWRITE, &old);
    it->second = std::exchange(*slot, h_release);
}
// El gemelo se crea antes de tomar el candado y la lista vieja se suelta después: con él puesto en exclusiva, todos los
// hilos que dibujan esperan en twin(). Cada FinishCommandList pasa por aquí (#36).
Twin* put(u64 p, Kind kind, IUnknown* obj, bool visible) {
    static std::atomic<u64> serial;
    Twin* n = new Twin;
    n->serial = ++serial, n->kind = kind, n->obj = obj, n->guest = p, n->foreign = !visible;
    if (p) n->vtable = *reinterpret_cast<u64*>(p);
    n->born = u32(process_time_us() / 1000);
    IUnknown* old_list = nullptr;  // pesan cientos de MB y solo las usa quien las ejecuta
    {
        std::unique_lock lock(g_twins_lock);
        auto [it, fresh] = g_twins.try_emplace(p);
        Twin*& t = it->second;
        if (!fresh && visible) g_generation++;
        if (!g_opt.keep_destroyed && (kind == Kind::Buffer || kind == Kind::Texture || kind == Kind::View || kind == Kind::Query)) visible ? watch_destroy(p) : watch_release(p);
        if (!t) g_live++;
        if (t && t->kind == Kind::List) old_list = std::exchange(t->obj, nullptr);
        if (t) g_kinds[u32(t->kind)]--, g_engine_textures.erase(t), g_layouts.erase(t), g_retired.emplace_back(g_presents, t);
        t = n;
        if (kind == Kind::Texture && visible) g_engine_textures.insert(n);
        if (kind == Kind::Layout && p) g_layouts.insert(n), g_layout_turn.push_back(n);
        g_kinds[u32(kind)]++, g_made[u32(kind)]++;
    }
    if (old_list) old_list->Release();
    return n;
}
static std::mutex g_once_lock;
static HookStat g_original_stat{"·método original de CG2"};  // --hitches: lo que tarda el juego dentro de un gancho (escribe PM4, #26)
static std::map<std::string, u32> g_once;
static std::map<std::string, ID3D11Buffer*> g_ps_constants;  // --dump-at, con g_once_lock
static std::vector<std::pair<std::string, ID3D11Buffer*>> g_ps_snaps;  // --snap-ps: copias en el momento del dibujo, con g_once_lock
struct GuestSnap {  // --snap-ps: los vértices en la memoria del juego, al dibujar y al cerrar la lista
    std::string name;
    const void* ctx;
    const u8* at;
    std::vector<u8> then, later;
};
static std::vector<GuestSnap> g_guest_snaps;  // con g_once_lock
void complain(const char* fmt, ...) {
    char buf[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::lock_guard lock(g_once_lock);
    if (!g_once[buf]++) logf("D3D: %s", buf);
}
// #16: los dos montones de la GPU del juego, GFX_GraphicsPrivate (2287 MB a 1080p) y GFX_GraphicsPrivateB (886 MB), de la
// tabla 0x804736d40. Los reparte el asignador del dispositivo de CG2 (+0xDC20), que junta dos (+0x8 y +0x10); se leen sus
// cuentas como sus métodos +0x28 (tamaño) y +0x30 (libre): 0x801fc51f0/0x801fc5210 y 0x801fc4760/0x801fc4770 (BB 1.09,
// 941f887a…5ae7). Sin candado: es para el registro.
bool gpu_heaps(u64 free[2], u64 size[2]) {
    u64 g = *PTR(u64, 0x8055406C8), dev = g ? *PTR(u64, g) : 0, both = dev ? *PTR(u64, dev + 0xDC20) : 0;
    if (!both) return false;
    int n = 0;
    for (u64 sub : {*PTR(u64, both + 8), *PTR(u64, both + 0x10)}) {
        u64 vt = sub ? *PTR(u64, sub) : 0, impl = sub ? *PTR(u64, sub + 8) : 0;
        if (vt == 0x8053AEEB0 && impl) size[0] = *PTR(u64, impl + 0xD0) - *PTR(u64, impl + 0xC8), free[0] = *PTR(u64, impl + 0xE0), n++;
        else if (vt == 0x8053AEDC0 && impl) size[1] = *PTR(u64, impl + 0x30), free[1] = *PTR(u64, impl + 0x28), n++;
    }
    return n == 2;
}
static std::string gpu_heaps() {
    u64 free[2], size[2];
    if (!gpu_heaps(free, size)) return " -";
    char buf[96];
    snprintf(buf, sizeof buf, " %llu de %llu MB; B, %llu de %llu MB", (unsigned long long)(free[0] >> 20), (unsigned long long)(size[0] >> 20),
             (unsigned long long)(free[1] >> 20), (unsigned long long)(size[1] >> 20));
    return buf;
}
// #16: el juego no pudo crear un recurso (con su montón de vídeo lleno, por ejemplo). No siempre lo comprueba: la pintura
// de sangre (0x802260670) usa el destino que le falta y cae leyendo de 0. Cada fallo, al registro (los 200 primeros).
static std::atomic<u32> g_refused;
static u64 refused(const char* what, u64 r, const char* detail = "") {
    if (u32 n = ++g_refused; n <= 200) logf("CG2: el juego no crea %s%s: %llx (%u); montones de la GPU, libres:%s", what, detail, (unsigned long long)r, n, gpu_heaps().c_str());
    return r;
}
static u64 refused_size(const char* what, u64 r, u32 w, u32 h, u32 format) {
    char detail[64];
    snprintf(detail, sizeof detail, " de %ux%u, formato %u", w, h, format);
    return refused(what, r, detail);
}

// ---- Shaders traducidos (shaders.pak, de tools/shaders).
static std::map<std::string, std::vector<u8>> g_pak;
static void load_pak(const wchar_t* name, bool replace = false) {  // replace: sus shaders sustituyen a los ya cargados
    std::wstring path = replace ? name : g_opt.modules + L"\\" + name;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return logf("D3D: falta %ls", path.c_str());
    std::vector<u8> all;
    fseek(f, 0, SEEK_END);
    all.resize(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    all.resize(fread(all.data(), 1, all.size(), f));
    for (size_t at = 8; at + 16 <= all.size();) {  // «BBSP», número; y por shader: clave, tamaño, DXBC
        u32 size;
        memcpy(&size, &all[at + 12], 4);
        if (at + 16 + size > all.size()) break;
        std::string key(reinterpret_cast<char*>(&all[at]), 12);
        std::vector<u8> code(&all[at + 16], &all[at + 16] + size);
        if (replace) g_pak.insert_or_assign(key, std::move(code));
        else g_pak.emplace(key, std::move(code));
        at += 16 + size;
    }
    fclose(f);
    logf("D3D: %zu shaders con %ls", g_pak.size(), name);
}

// Depuración (--dump-at): todo lo que recibe D3D11 en dos fotogramas, a out/frame.txt.
std::atomic<bool> g_tracing;
static std::mutex g_trace_lock;
static std::string g_trace;
void trace(u64 ctx, const char* fmt, ...) {
    char buf[4096];  // las copias de --snap-ps, hasta 256 números
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    char head[24];
    snprintf(head, sizeof head, "%06llx ", ctx & 0xFFFFFF);
    std::lock_guard lock(g_trace_lock);
    g_trace += head, g_trace += buf, g_trace += '\n';
}
#define TRACE(...) (g_tracing ? trace(a0, __VA_ARGS__) : void())
std::string shown(u64 p) {  // un recurso o una vista del juego, en corto
    if (p + 1 <= 1) return "-";
    Twin* t = twin(p);
    if (t && t->kind == Kind::View) return (t->obj ? "" : "!") + shown(t->of);
    char b[64];
    if (!t) snprintf(b, sizeof b, "?%llx", p);
    else if (t->kind == Kind::Texture) snprintf(b, sizeof b, "%s%llx:f%u:%ux%u", t->obj ? "" : "!", p & 0xFFFFFFFF, t->tex.Format, t->tex.Width, t->tex.Height);
    else if (t->kind == Kind::Buffer) snprintf(b, sizeof b, "%llx:%u", p & 0xFFFFFFFF, t->buf.ByteWidth);
    else snprintf(b, sizeof b, "k%u:%llx", u32(t->kind), p & 0xFFFFFFFF);
    return b;
}
std::string code_key(const std::vector<u8>* code) {
    for (auto& [k, v] : g_pak)
        if (&v == code) {
            std::string o;
            for (char c : k) { char b[4]; snprintf(b, sizeof b, "%02x", u8(c)); o += b; }
            return o;
        }
    return "sin";
}
std::string shader_key(u64 p) {
    Twin* t = p ? twin(p) : nullptr;
    return t ? code_key(t->code) : p ? "?" : "-";
}
// --dump-on y --count-ps: los PS cuya clave empieza por la pedida. Se miran una vez al crear cada shader, no en cada dibujo.
static u8 watched_code(const std::vector<u8>* code) {
    if (!code || (g_opt.dump_on.empty() && g_opt.count_ps.empty())) return 0;
    std::string k = code_key(code);
    u32 count = 0;  // --count-ps a,b,c: cualquiera de esas claves (#143: todas las luces diferidas a la vez); en los bits 2 a 7, cuál
    for (size_t at = 0, i = 1; !count && at < g_opt.count_ps.size(); i++) {
        size_t end = std::min(g_opt.count_ps.find(',', at), g_opt.count_ps.size());
        if (end > at && k.starts_with(std::string_view(g_opt.count_ps).substr(at, end - at))) count = 2 | u32(std::min<size_t>(i, 63)) << 2;
        at = end + 1;
    }
    return u8((!g_opt.dump_on.empty() && k.starts_with(g_opt.dump_on)) | count);
}
static std::atomic<bool> g_dump_armed{true};
static std::atomic<u32> g_counted;  // --count-ps: dibujos ejecutados desde el último Present
static std::atomic<u32> g_counted_by[64];  // --count-ps con varias claves: los grabados de cada una, en orden
static std::atomic<u32> g_counted_lost;  // --count-ps: dibujos con esos PS que se saltan (sin shader), al grabarlos

// ---- Formatos.
static DXGI_FORMAT depth_base(u32 f) {
    if (f >= 19 && f <= 22) return DXGI_FORMAT_R32G8X24_TYPELESS;
    if (f >= 39 && f <= 41) return DXGI_FORMAT_R32_TYPELESS;
    if (f >= 44 && f <= 47) return DXGI_FORMAT_R24G8_TYPELESS;
    if (f >= 53 && f <= 59) return DXGI_FORMAT_R16_TYPELESS;
    return DXGI_FORMAT(f);
}
DXGI_FORMAT depth_view(DXGI_FORMAT base, bool srv) {
    switch (base) {
    case DXGI_FORMAT_R32G8X24_TYPELESS: return srv ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    case DXGI_FORMAT_R32_TYPELESS: return srv ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_D32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS: return srv ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS : DXGI_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R16_TYPELESS: return srv ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_D16_UNORM;
    default: return base;
    }
}
static DXGI_FORMAT color_base(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    default: return f;
    }
}


// ---- Creación: (dispositivo, salida, descripción, datos, asignadores…). 0 = bien.
static D3D11_BUFFER_DESC buffer_desc(const u32* d) {
    D3D11_BUFFER_DESC b{};
    b.ByteWidth = d[0], b.BindFlags = d[2];
    b.Usage = D3D11_USAGE_DEFAULT;  // los cambios llegan por UpdateSubresource, también los de Map
    if (d[4] & 0x20) b.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, b.StructureByteStride = d[5];
    else b.MiscFlags |= (d[4] & 8 ? D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS : 0) | (d[4] & 0x10 ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS : 0);
    if (b.BindFlags & 4) b.ByteWidth = (b.ByteWidth + 15) & ~15u, b.BindFlags = 4;
    return b;
}
// Se crea al usarlo por primera vez: hay decenas de miles de constantes. Un candado por búfer (repartidos en 64): con
// uno solo para todos, tras una carga los hilos que dibujan esperaban en fila a que otro creara el suyo, más de 100 ms
// entre todos en un fotograma (#34). El dispositivo de D3D11 crea desde varios hilos a la vez.
// Crear las mallas al crearlas el juego, como DS3 PC (CGDevice::CreateBuffer, 0x1419254f0), quita los tirones del primer
// dibujo tras una carga, pero caen aún en la pantalla de carga y cuesta unos 700 MB de la gráfica y otros tantos del
// proceso: mallas que el juego carga y no llega a dibujar (medido en #34).
static std::mutex g_buffer_locks[64];
ID3D11Buffer* buffer(Twin* t) {
    if (!t || t->kind != Kind::Buffer) return nullptr;
    if (t->obj) return static_cast<ID3D11Buffer*>(t->obj);
    static HookStat constants{"·búfer al usarlo: constantes"}, others{"·búfer al usarlo: otros"};
    SectionTime fresh(t->buf.BindFlags & D3D11_BIND_CONSTANT_BUFFER ? constants : others);
    std::unique_lock lock(g_buffer_locks[(u64(t) >> 4) * 0x9E3779B97F4A7C15ull >> 58], std::defer_lock);
    {
        SECTION(wait, "·búfer al usarlo: espera");
        lock.lock();
    }
    if (t->obj) return static_cast<ID3D11Buffer*>(t->obj);
    D3D11_SUBRESOURCE_DATA init{t->initial.data(), 0, 0};
    ID3D11Buffer* b = nullptr;
    if (!t->own) t->initial.resize(t->buf.ByteWidth);
    init.pSysMem = t->own ? t->own : t->initial.data();
    if (t->ring) t->buf.Usage = D3D11_USAGE_DYNAMIC, t->buf.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT hr = g_dev->CreateBuffer(&t->buf, &init, &b);
    if (FAILED(hr)) logf("D3D: búfer de %u bytes, bind %x, misc %x: error %08lx", t->buf.ByteWidth, t->buf.BindFlags, t->buf.MiscFlags, hr);
    t->initial = {};
    t->obj = b;
    return b;
}
HOOK(Dev_CreateBuffer) {
    u64 r = o_Dev_CreateBuffer(PASS);
    if (r) return refused_size("un búfer", r, *PTR(u32, a2), 1, 0);
    const u32* d = PTR(u32, a2);
    Twin* t = put(*PTR(u64, a1), Kind::Buffer, nullptr);
    t->buf = buffer_desc(d);
    if (a3) {
        // Lo inmutable (las mallas) el juego ya lo copia a su memoria: el puntero está en +0x20 del objeto (BB 1.09,
        // 941f887a…5ae7). Se lee de ahí al usarlo; copiarlo eran unos 850 MB de mallas que el juego no llega a dibujar (#49).
        const u8* src = *PTR(const u8*, a3);
        u64 own = d[1] == 1 && t->buf.ByteWidth == d[0] ? *PTR(u64, *PTR(u64, a1) + 0x20) : 0;
        if (own - 0x1000000000 < 0x1000000000 && own != u64(src) && !memcmp(reinterpret_cast<const void*>(own), src, d[0])) t->own = reinterpret_cast<const u8*>(own);
        else t->initial.assign(src, src + d[0]);
    }
    return 0;
}
// Lo que se crea sin datos trae lo que hubiera en esa memoria de la GPU; en la PS4, ceros. Se pone a 0 en el contexto
// inmediato antes de ejecutar ninguna lista que lo use: las texturas y el contador oculto de los UAV (de él salen
// argumentos indirectos).
static std::mutex g_zero_lock;
static std::vector<ID3D11UnorderedAccessView*> g_zero_views;
static std::vector<std::pair<ID3D11Texture2D*, D3D11_TEXTURE2D_DESC>> g_zero_textures;
static std::atomic<bool> g_zero_any;
static void zero_later(IUnknown* v) {
    std::lock_guard lock(g_zero_lock);
    v->AddRef(), g_zero_views.push_back(static_cast<ID3D11UnorderedAccessView*>(v)), g_zero_any = true;
}
static void zero_later(ID3D11Texture2D* t, const D3D11_TEXTURE2D_DESC& d) {
    std::lock_guard lock(g_zero_lock);
    t->AddRef(), g_zero_textures.emplace_back(t, d), g_zero_any = true;
}
// Lo que puede ser destino de dibujo se limpia en la GPU. Subir ceros eran cientos de MB de golpe: al abrir el creador,
// 64 texturas de 784x784 y 49 ms en el hilo que presenta (#38).
static bool clear_target(ID3D11Texture2D* t, const D3D11_TEXTURE2D_DESC& d) {
    if (!(d.BindFlags & D3D11_BIND_RENDER_TARGET)) return false;
    D3D11_RENDER_TARGET_VIEW_DESC v = {};
    v.Format = d.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM : d.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : d.Format;
    v.ViewDimension = d.ArraySize > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DARRAY : D3D11_RTV_DIMENSION_TEXTURE2D;
    v.Texture2DArray.ArraySize = d.ArraySize;
    static const float zero[4] = {};
    for (u32 i = 0; i < d.MipLevels; i++) {
        if (d.ArraySize > 1) v.Texture2DArray.MipSlice = i;
        else v.Texture2D.MipSlice = i;
        ID3D11RenderTargetView* rtv = nullptr;
        if (FAILED(g_dev->CreateRenderTargetView(t, &v, &rtv))) return false;
        g_imm->ClearRenderTargetView(rtv, zero);
        rtv->Release();
    }
    return true;
}
static void zero_new() {
    if (!g_zero_any.exchange(false)) return;
    SECTION(zeroing, "·poner a cero lo nuevo");
    std::lock_guard lock(g_zero_lock);
    UINT zero = 0;
    ID3D11UnorderedAccessView* none = nullptr;
    for (auto* v : g_zero_views) g_imm->CSSetUnorderedAccessViews(0, 1, &v, &zero), g_imm->CSSetUnorderedAccessViews(0, 1, &none, &zero), v->Release();
    std::vector<u8> blank;
    for (auto& [t, d] : g_zero_textures) {
        if (clear_target(t, d)) {
            t->Release();
            continue;
        }
        u32 row = d.Width * 16;
        blank.resize(std::max(blank.size(), size_t(row) * d.Height));
        for (u32 i = 0; i < d.MipLevels * d.ArraySize; i++) g_imm->UpdateSubresource(t, i, nullptr, blank.data(), row, 0);
        t->Release();
    }
    g_zero_views.clear(), g_zero_textures.clear();
}
HOOK(Dev_CreateTexture2D) {
    u64 r = (SectionTime(g_original_stat), o_Dev_CreateTexture2D(PASS));
    if (r) return refused_size("una textura", r, PTR(D3D11_TEXTURE2D_DESC, a2)->Width, PTR(D3D11_TEXTURE2D_DESC, a2)->Height, PTR(D3D11_TEXTURE2D_DESC, a2)->Format);
    u64 guest = *PTR(u64, a1);
    D3D11_TEXTURE2D_DESC d = *PTR(D3D11_TEXTURE2D_DESC, a2);
    u32 mips = d.MipLevels ? d.MipLevels : 32 - u32(__builtin_clz(std::max(d.Width, d.Height)));
    d.MipLevels = mips;
    d.Usage = D3D11_USAGE_DEFAULT, d.CPUAccessFlags = 0, d.MiscFlags &= 4, d.SampleDesc.Quality = 0;
    d.Format = d.BindFlags & 0x40 ? depth_base(d.Format) : color_base(d.Format);
    std::vector<D3D11_SUBRESOURCE_DATA> subs;
    std::vector<u8> linear;
    const auto* data = PTR(const D3D11_SUBRESOURCE_DATA, a3);
    const u8* extra = PTR(const u8, a6);
    if (data && extra && extra[1]) {
        u32 mode = *PTR(u32, guest + 0x40), total = *PTR(u32, guest + 0x2C);
        SECTION(time, "·destejer");
        if (!detile(d, mode, total, static_cast<const u8*>(data->pSysMem), linear, subs))
            complain("textura en mosaico: modo %u, formato %u, %ux%u, %u mips, %u capas, %u bytes", mode, d.Format, d.Width, d.Height, mips, d.ArraySize, total), subs.clear();
    } else if (data) {
        subs.assign(data, data + mips * d.ArraySize);
    }
    std::vector<u64> blocks;
    if (d.Width == 2 && d.Height == 2 && d.Format == DXGI_FORMAT_BC1_TYPELESS) {  // D3D11 pide múltiplos de 4: a 4x4, con cada píxel repetido
        d.Width = d.Height = 4;
        blocks.reserve(subs.size());
        for (auto& sub : subs) {
            u8 in[8], out[8];
            memcpy(in, sub.pSysMem, 8), memcpy(out, in, 4);
            for (int y = 0; y < 4; y++) {
                u8 row = in[4 + y / 2];
                out[4 + y] = u8((row & 3) * 5 | (row >> 2 & 3) * 5 << 4);
            }
            blocks.emplace_back(), memcpy(&blocks.back(), out, 8);
            sub = {&blocks.back(), 8, 8};
        }
    }
    ID3D11Texture2D* tex = nullptr;
    HRESULT hr;
    {
        SECTION(time, "·CreateTexture2D de D3D11");
        hr = g_dev->CreateTexture2D(&d, subs.empty() ? nullptr : subs.data(), &tex);
    }
    if (FAILED(hr)) complain("CreateTexture2D %ux%u formato %u bind %x: %08lx", d.Width, d.Height, d.Format, d.BindFlags, hr);
    if (tex && subs.empty() && !(d.BindFlags & D3D11_BIND_DEPTH_STENCIL) && d.SampleDesc.Count == 1) zero_later(tex, d);
    Twin* t = put(guest, Kind::Texture, tex);
    t->tex = d;
    if (data && extra && extra[1]) t->icon = icon_identify(d, *PTR(u32, guest + 0x40), *PTR(u32, guest + 0x2C), static_cast<const u8*>(data->pSysMem), subs.empty() ? nullptr : &subs[0]);
    if (u64(__builtin_return_address(0)) == 0x8026D66D7) g_back = guest;  // la crea CGSwapChain
    return 0;
}
HOOK(Dev_CreateTexture3D) {
    u64 r = o_Dev_CreateTexture3D(PASS);
    if (r) return refused_size("una textura 3D", r, PTR(D3D11_TEXTURE3D_DESC, a2)->Width, PTR(D3D11_TEXTURE3D_DESC, a2)->Height, PTR(D3D11_TEXTURE3D_DESC, a2)->Format);
    D3D11_TEXTURE3D_DESC d = *PTR(D3D11_TEXTURE3D_DESC, a2);
    d.Usage = D3D11_USAGE_DEFAULT, d.CPUAccessFlags = 0, d.MiscFlags = 0;
    ID3D11Texture3D* tex = nullptr;
    HRESULT hr = g_dev->CreateTexture3D(&d, PTR(const D3D11_SUBRESOURCE_DATA, a3), &tex);
    if (FAILED(hr)) complain("CreateTexture3D %ux%ux%u formato %u: %08lx", d.Width, d.Height, d.Depth, d.Format, hr);
    Twin* t = put(*PTR(u64, a1), Kind::Texture, tex);
    t->tex.Format = d.Format, t->tex.Width = d.Width, t->tex.Height = d.Height, t->tex.ArraySize = 0, t->tex.MipLevels = d.MipLevels;
    return 0;
}
static ID3D11Resource* resource(u64 p) {
    Twin* t = twin(p);
    if (!t) return nullptr;
    return t->kind == Kind::Buffer ? static_cast<ID3D11Resource*>(buffer(t)) : t->kind == Kind::Texture ? static_cast<ID3D11Resource*>(t->obj) : nullptr;
}
static DXGI_FORMAT view_format(Twin* t, u32 f, bool srv) {
    if (t && t->kind == Kind::Texture && t->tex.BindFlags & 0x40) return depth_view(t->tex.Format, srv);
    return DXGI_FORMAT(f);
}
template <class T> static bool counted(const T&) { return false; }
static bool counted(const D3D11_UNORDERED_ACCESS_VIEW_DESC& d) { return d.ViewDimension == D3D11_UAV_DIMENSION_BUFFER && d.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_COUNTER; }
#define VIEW(name, Desc, Iface, srv)                                                                                              \
    HOOK(Dev_Create##name) {                                                                                                      \
        u64 r = o_Dev_Create##name(PASS);                                                                                         \
        if (r) return refused(#name, r);                                                                                          \
        Desc d = *PTR(Desc, a3);                                                                                                  \
        fix_##name(d);                                                                                                            \
        d.Format = view_format(twin(a2), d.Format, srv); flags_##name(d);                                                                       \
        Iface* v = nullptr;                                                                                                       \
        ID3D11Resource* res = resource(a2);                                                                                       \
        HRESULT hr = res ? g_dev->Create##name(res, &d, &v) : E_POINTER;                                                          \
        if (FAILED(hr)) complain("Create" #name " formato %u dim %u (recurso %s): %08lx", d.Format, d.ViewDimension, res ? "sí" : "no", hr); \
        put(*PTR(u64, a1), Kind::View, v)->of = a2;                                                                                        \
        if (v && counted(d)) zero_later(v);                                                                                                \
        return 0;                                                                                                                 \
    }
template <class T> static void flags_ShaderResourceView(T&) {}
template <class T> static void flags_RenderTargetView(T&) {}
static void flags_UnorderedAccessView(D3D11_UNORDERED_ACCESS_VIEW_DESC& d) {  // los shaders traducidos mueven el contador a mano
    if (d.ViewDimension == D3D11_UAV_DIMENSION_BUFFER && d.Buffer.Flags & D3D11_BUFFER_UAV_FLAG_APPEND) d.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_COUNTER;
}
static void flags_DepthStencilView(D3D11_DEPTH_STENCIL_VIEW_DESC& d) {  // el resto de bits son de PS4
    d.Flags &= d.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT || d.Format == DXGI_FORMAT_D24_UNORM_S8_UINT ? 3 : 1;
}
static void fix_ShaderResourceView(D3D11_SHADER_RESOURCE_VIEW_DESC&) {}
static void fix_RenderTargetView(D3D11_RENDER_TARGET_VIEW_DESC&) {}
static void fix_DepthStencilView(D3D11_DEPTH_STENCIL_VIEW_DESC&) {}
static void fix_UnorderedAccessView(D3D11_UNORDERED_ACCESS_VIEW_DESC& d) {
    if (d.ViewDimension == 6) d.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
}
VIEW(ShaderResourceView, D3D11_SHADER_RESOURCE_VIEW_DESC, ID3D11ShaderResourceView, true)
VIEW(RenderTargetView, D3D11_RENDER_TARGET_VIEW_DESC, ID3D11RenderTargetView, false)
VIEW(DepthStencilView, D3D11_DEPTH_STENCIL_VIEW_DESC, ID3D11DepthStencilView, false)
VIEW(UnorderedAccessView, D3D11_UNORDERED_ACCESS_VIEW_DESC, ID3D11UnorderedAccessView, false)

// Estados. El motor los construye también en memoria suya, sin pasar por el dispositivo, y los objetos de PS4
// guardan dentro la descripción original: se leen al usarlos y se identifican por contenido.
template <class T, size_t Size, class Make> static T* state(u64 p, Make make, char salt = 0) {  // salt: lo que cambia el estado sin estar en el descriptor
    static SharedLock lock;
    static std::unordered_map<std::string, T*> cache;
    if (p + 1 <= 1) return nullptr;
    std::string key(PTR(const char, p), Size);
    key += salt;
    {
        std::shared_lock s(lock);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    T* o = make(reinterpret_cast<const u8*>(key.data()), reinterpret_cast<const u32*>(key.data()));
    std::unique_lock s(lock);
    return cache.emplace(std::move(key), o).first->second;
}
static u32 blend_factor(u32 x) { return x <= 10 ? x + 1 : x + 3; }  // faltan los dos huecos de D3D11
static ID3D11BlendState* blend_state(u64 p) {  // la descripción está en +0x24, con booleanos de un byte y enumeraciones desde 0
    return state<ID3D11BlendState, 0x128>(p, [](const u8* b, const u32* w) {
        D3D11_BLEND_DESC d{};
        d.AlphaToCoverageEnable = b[0x24], d.IndependentBlendEnable = b[0x25];
        for (int i = 0; i < 8; i++) {
            const u32* t = w + 10 + i * 8;
            D3D11_RENDER_TARGET_BLEND_DESC& o = d.RenderTarget[i];
            o = {BOOL(t[0] & 0xFF), D3D11_BLEND(blend_factor(t[1])), D3D11_BLEND(blend_factor(t[2])), D3D11_BLEND_OP(t[3] + 1), D3D11_BLEND(blend_factor(t[4])), D3D11_BLEND(blend_factor(t[5])), D3D11_BLEND_OP(t[6] + 1), UINT8(t[7] & 15)};
            if (!o.BlendEnable) o = {FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, o.RenderTargetWriteMask};
        }
        ID3D11BlendState* o = nullptr;
        HRESULT hr = g_dev->CreateBlendState(&d, &o);
        if (FAILED(hr)) complain("CreateBlendState: %08lx (%u %u %u %u %u %u)", hr, d.RenderTarget[0].SrcBlend, d.RenderTarget[0].DestBlend, d.RenderTarget[0].BlendOp, d.RenderTarget[0].SrcBlendAlpha, d.RenderTarget[0].DestBlendAlpha, d.RenderTarget[0].BlendOpAlpha);
        return o;
    });
}
static ID3D11DepthStencilState* depth_state(u64 p) {  // la descripción está en +8
    return state<ID3D11DepthStencilState, 0x38>(p, [](const u8* b, const u32* w) {
        D3D11_DEPTH_STENCIL_DESC d{};
        d.DepthEnable = b[12], d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK(w[4]), d.DepthFunc = D3D11_COMPARISON_FUNC(w[5] + 1);
        d.StencilEnable = b[13], d.StencilReadMask = b[9], d.StencilWriteMask = b[10];
        d.FrontFace = {D3D11_STENCIL_OP(w[6] + 1), D3D11_STENCIL_OP(w[7] + 1), D3D11_STENCIL_OP(w[8] + 1), D3D11_COMPARISON_FUNC(w[9] + 1)};
        d.BackFace = {D3D11_STENCIL_OP(w[10] + 1), D3D11_STENCIL_OP(w[11] + 1), D3D11_STENCIL_OP(w[12] + 1), D3D11_COMPARISON_FUNC(w[13] + 1)};
        if (!d.StencilEnable) d.FrontFace = d.BackFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS};
        if (!d.DepthEnable) d.DepthFunc = D3D11_COMPARISON_ALWAYS;
        ID3D11DepthStencilState* o = nullptr;
        HRESULT hr = g_dev->CreateDepthStencilState(&d, &o);
        if (FAILED(hr)) complain("CreateDepthStencilState: %08lx (%u %u)", hr, w[4], w[5]);
        return o;
    });
}
static ID3D11RasterizerState* raster_state(u64 p, bool nudge = false) {  // la descripción está en +8, con el desplazamiento de profundidad en float
    return state<ID3D11RasterizerState, 0x22>(p, [nudge](const u8* b, const u32* w) {
        float bias[3];
        memcpy(bias, w + 2, 12);
        D3D11_RASTERIZER_DESC d{};
        d.FillMode = w[6] ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID, d.CullMode = D3D11_CULL_MODE(w[7] + 1), d.FrontCounterClockwise = b[0x20];
        d.DepthBias = INT(bias[0]), d.DepthBiasClamp = bias[1], d.SlopeScaledDepthBias = bias[2];
        if (nudge) d.DepthBias -= g_opt.water_bias;  // rodeo del #54: el agua, hacia la cámara
        d.DepthClipEnable = b[0x21], d.ScissorEnable = b[0x15], d.MultisampleEnable = b[0x14];
        ID3D11RasterizerState* o = nullptr;
        HRESULT hr = g_dev->CreateRasterizerState(&d, &o);
        if (FAILED(hr)) complain("CreateRasterizerState %u %u: %08lx", w[6], w[7], hr);
        return o;
    }, nudge ? char(g_opt.water_bias) : 0);  // con el adelanto en la clave: el menú de depuración lo cambia en marcha
}
static ID3D11SamplerState* sampler_state(u64 p) {  // S# de GCN, y desde +0x10 los números de la descripción
    return state<ID3D11SamplerState, 0x30>(p, [](const u8*, const u32* w) {
        static const u8 address[] = {1, 2, 3, 5, 4, 5, 4, 5};  // repetir, espejo, último texel, espejo una vez, borde
        u32 mag = w[2] >> 20 & 3, min = w[2] >> 22 & 3, mip = w[2] >> 26 & 3, func = w[0] >> 12 & 7;
        bool compare = func != 0 && func != 7;
        D3D11_SAMPLER_DESC d{};
        memcpy(&d.MipLODBias, w + 4, 4), memcpy(d.BorderColor, w + 6, 16), memcpy(&d.MinLOD, w + 10, 4), memcpy(&d.MaxLOD, w + 11, 4);
        if (!mip) d.MaxLOD = d.MinLOD;
        // #143: con anisótropo activo, suavizar también muestreadores secundarios con cadena de mips (calcomanías, sangre, atrezo)
        // que en PS4 iban con MIP_POINT o sesgo LOD positivo, evitando saltos bruscos de nivel de mip con la distancia.
        bool smooth = g_opt.anisotropy > 1 && g_opt.mip_smooth && mip != 0 && d.MaxLOD > d.MinLOD && mag >= 1 && min >= 1 && !compare;
        bool aniso = mag >= 2 || min >= 2 || smooth;
        d.Filter = D3D11_FILTER((aniso ? 0x55 : (min & 1) << 4 | (mag & 1) << 2 | (mip == 2)) | (compare ? 0x80 : 0));
        d.AddressU = D3D11_TEXTURE_ADDRESS_MODE(address[w[0] & 7]), d.AddressV = D3D11_TEXTURE_ADDRESS_MODE(address[w[0] >> 3 & 7]), d.AddressW = D3D11_TEXTURE_ADDRESS_MODE(address[w[0] >> 6 & 7]);
        d.MaxAnisotropy = std::min(1u << (w[0] >> 9 & 7), 16u);
        if (g_opt.anisotropy > 1 && aniso) d.MaxAnisotropy = std::max<u32>(d.MaxAnisotropy, g_opt.anisotropy);  // el mundo pide 4x; el menú lo sube (#44, #143)
        if (smooth && d.MipLODBias > 0.0f) d.MipLODBias = 0.0f;
        d.ComparisonFunc = compare ? D3D11_COMPARISON_FUNC(func + 1) : D3D11_COMPARISON_NEVER;
        ID3D11SamplerState* o = nullptr;
        HRESULT hr = g_dev->CreateSamplerState(&d, &o);
        if (FAILED(hr)) complain("CreateSamplerState %08x %08x %08x %08x: %08lx", w[0], w[1], w[2], w[3], hr);
        return o;
    }, char((g_opt.anisotropy & 0x3F) | (g_opt.mip_smooth << 6)));
}

// Shaders: (dispositivo, salida, contenedor, tamaño).
static std::atomic<u32> g_missing;
const std::vector<u8>* translated(u64 data, u64 size) {
    const char* p = PTR(const char, data);
    for (i64 at = i64(size) - 24; at > 0; at--)
        if (p[at] == 'O' && !memcmp(p + at, "OrbShdr", 7)) {
            auto it = g_pak.find(std::string(p + at + 12, 12));
            return it == g_pak.end() ? nullptr : &it->second;
        }
    return nullptr;
}
static void note_missing(const char* stage, u64 data, u64 size) {  // cada uno, una vez: etapa, clave del contenedor y tamaño
    static std::mutex lock;
    static std::set<std::string> seen;
    const char* p = PTR(const char, data);
    std::string key = "sin cabecera";
    for (i64 at = i64(size) - 24; at > 0; at--)
        if (p[at] == 'O' && !memcmp(p + at, "OrbShdr", 7)) {
            char hex[25];
            for (int i = 0; i < 12; i++) snprintf(hex + 2 * i, 3, "%02x", u8(p[at + 12 + i]));
            key = hex;
            break;
        }
    std::lock_guard l(lock);
    if (seen.insert(std::string(stage) + key).second) logf("D3D: shader sin traducir: %s %s, %llu bytes", stage, key.c_str(), size);
}
// Muestreadores que declara From por su nombre (#20). La reflexión del contenedor (en 0x24 + la palabra de 0x10) trae,
// tras los recursos (24 bytes) y los elementos (36), un registro de 16 bytes por muestreador: ranura en +8 y nombre en +12,
// relativo a sí mismo. De los nombres, los dos del motor que se saben: el color grading los pide en s2 y s3, pero el juego
// los enlaza en s0 y s3 (0x8021d5f80, BB 1.09 941f887a…5ae7), sacados de su tabla global (+0x2D0 y +0x2D8).
static void named_samplers(Twin* t, u64 data, u64 size) {
    auto word = [&](u64 o) { return o + 4 <= size ? *PTR(const u32, data + o) : 0u; };
    u64 at = 0x24 + u64(word(0x10));
    u32 nb = word(at), ne = word(at + 8), ns = word(at + 12);
    at += 0x1C + 24ull * nb + 36ull * ne;
    for (u32 k = 0; k < ns && at + 16 <= size; k++, at += 16) {
        u32 slot = word(at + 8);
        u64 name = at + 12 + word(at + 12);
        if (slot >= 16 || name >= size) continue;
        std::string_view n(PTR(const char, data + name), strnlen(PTR(const char, data + name), size - name));
        if (n == "SS_ClampPoint") t->named[slot] = 0x2D0;
        else if (n == "SS_ClampLinear") t->named[slot] = 0x2D8;
    }
}
static ID3D11SamplerState* engine_sampler(u16 at) {
    u64 g = *PTR(u64, 0x8055406C8), table = g ? *PTR(u64, g + 0x250) : 0;
    return table ? sampler_state(*PTR(u64, table + at)) : nullptr;
}
// Destinos a los que escribe un PS: los SV_TargetN de su firma de salida (OSGN). GCN no toca un destino al que el shader
// no exporta; D3D11 lo deja sin definir y NVIDIA escribe en él (#54). Sin firma legible, todos.
static u8 written_targets(const std::vector<u8>* code) {
    if (!code || code->size() < 32 || memcmp(code->data(), "DXBC", 4)) return 0xFF;
    const u8* d = code->data();
    const size_t size = code->size();
    u32 chunks;
    memcpy(&chunks, d + 28, 4);
    for (u32 i = 0; i < chunks && 32 + 4 * (i + 1) <= size; i++) {
        u32 at, len, count;
        memcpy(&at, d + 32 + 4 * i, 4);
        if (size_t(at) + 16 > size || memcmp(d + at, "OSGN", 4)) continue;
        memcpy(&len, d + at + 4, 4), memcpy(&count, d + at + 8, 4);
        const u8* c = d + at + 8;
        u8 m = 0;
        const size_t end = std::min(size, size_t(at) + 8 + len);
        for (u32 k = 0; k < count && size_t(at) + 8 + 8 + 24 * (k + 1) <= end; k++) {
            u32 name, reg;  // en el binario, SV_Target no lleva valor de sistema: se reconoce por el nombre
            memcpy(&name, c + 8 + 24 * k, 4), memcpy(&reg, c + 8 + 24 * k + 16, 4);
            if (size_t(at) + 8 + name + 10 <= end && !_strnicmp(reinterpret_cast<const char*>(c + name), "SV_Target", 10) && reg < 8) m |= u8(1u << reg);
        }
        return m;
    }
    return 0xFF;
}
#define SHADER(name, Iface)                                                                            \
    HOOK(Dev_Create##name) {                                                                           \
        u64 r = o_Dev_Create##name(PASS);                                                              \
        if (r) return refused(#name, r);                                                               \
        Iface* s = nullptr;                                                                            \
        const std::vector<u8>* code = translated(a2, a3);                                              \
        if (!code) g_missing++, note_missing(#name, a2, a3);                                           \
        else if (HRESULT hr = g_dev->Create##name(code->data(), code->size(), nullptr, &s); FAILED(hr)) complain("Create" #name ": %08lx", hr); \
        Twin* t = put(*PTR(u64, a1), Kind::Shader, s);                                                 \
        t->code = code, check_shader(s, code), named_samplers(t, a2, a3);                              \
        t->watched = !strcmp(#name, "PixelShader") ? watched_code(code) : 0;                          \
        if (!strcmp(#name, "PixelShader")) t->targets = written_targets(code);                         \
        if (!strcmp(#name, "HullShader")) t->patch = std::clamp(*PTR(const u32, a2 + 0x58), 1u, 32u);  \
        return 0;                                                                                      \
    }
SHADER(VertexShader, ID3D11VertexShader)
SHADER(PixelShader, ID3D11PixelShader)
SHADER(ComputeShader, ID3D11ComputeShader)
SHADER(HullShader, ID3D11HullShader)
SHADER(DomainShader, ID3D11DomainShader)
SHADER(GeometryShader, ID3D11GeometryShader)
// Como en D3D11: declaración, entradas, pasos de los búferes, cuántos y el flujo que se dibuja. La declaración del juego
// no sirve aquí (stream_out.h); sí los pasos y el flujo.
HOOK(Dev_CreateGeometryShaderWithStreamOutput) {
    u64 r = o_Dev_CreateGeometryShaderWithStreamOutput(PASS);
    if (r) return refused("GeometryShaderWithStreamOutput", r);
    ID3D11GeometryShader* s = nullptr;
    const std::vector<u8>* code = translated(a2, a3);
    if (!code) g_missing++, note_missing("GeometryShader con salida a búfer", a2, a3);
    else {
        const char* why = nullptr;
        auto decl = stream_out_decl(code->data(), code->size(), why);
        HRESULT hr = decl.empty() ? E_INVALIDARG
                                  : g_dev->CreateGeometryShaderWithStreamOutput(code->data(), code->size(), decl.data(), UINT(decl.size()), PTR(const UINT, a6),
                                                                                UINT(a7), UINT(a8), nullptr, &s);
        if (FAILED(hr)) complain("CreateGeometryShaderWithStreamOutput %s: %08lx; %s", code_key(code).c_str(), hr, why ? why : "D3D11 la rechaza");
    }
    Twin* t = put(*PTR(u64, a1), Kind::Shader, s);
    t->code = code, check_shader(s, code), named_samplers(t, a2, a3);
    return 0;
}

// El juego crea sus formatos de nuevo en cada carga, iguales a los de antes (#50): el formato de D3D11 se comparte por
// contenido, y el gemelo se retira cuando el juego destruye el suyo.
static void keep_layout(u64 p, u64 elems, u32 n) {
    static std::mutex lock;
    static std::unordered_set<std::string> sigs;
    Twin* t = put(p, Kind::Layout, nullptr);
    const auto* e = PTR(const D3D11_INPUT_ELEMENT_DESC, elems);
    t->elems.assign(e, e + n);
    std::string sig;
    for (u32 i = 0; i < n; i++) {
        t->names.push_back(e[i].SemanticName);
        D3D11_INPUT_ELEMENT_DESC d = e[i];
        d.SemanticName = nullptr;
        sig.append(e[i].SemanticName).push_back(0);
        sig.append(reinterpret_cast<const char*>(&d), sizeof d);
    }
    for (u32 i = 0; i < n; i++) t->elems[i].SemanticName = t->names[i].c_str();
    std::lock_guard g(lock);
    t->sig = &*sigs.insert(std::move(sig)).first;
}
HOOK(Dev_CreateInputLayout) {
    u64 r = o_Dev_CreateInputLayout(PASS);
    if (r) return refused("InputLayout", r);
    keep_layout(*PTR(u64, a1), a2, u32(a3));
    return r;
}
HOOK(Dev_CreateInputLayout2) {
    u64 r = o_Dev_CreateInputLayout2(PASS);
    if (r) return refused("InputLayout2", r);
    // Elementos de 28 bytes con un código de semántica en vez del nombre (como D3DDECLUSAGE, pero 9 es COLOR).
    static const char* const usage[] = {"POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL", "PSIZE", "TEXCOORD", "TANGENT", "BINORMAL", "TESSFACTOR", "COLOR"};
    std::vector<D3D11_INPUT_ELEMENT_DESC> e;
    for (u32 i = 0; i < u32(a3); i++) {
        const u32* d = PTR(const u32, a2 + i * 28);
        if (d[0] >= std::size(usage)) complain("semántica de vértice %u", d[0]);
        e.push_back({usage[d[0] % std::size(usage)], d[1], DXGI_FORMAT(d[2]), d[3], d[4], D3D11_INPUT_CLASSIFICATION(d[5]), d[6]});
    }
    keep_layout(*PTR(u64, a1), u64(e.data()), u32(a3));
    return r;
}

// ---- Contextos. El estado se lee de la estructura del juego en el momento de dibujar: muchos Set* están
// incrustados en quien los llama y no pasan por la función.
struct Stage { u64 samplers[16], srvs[128], cbs[14], shader; };
struct GuestState {                // CGDeviceContextState, 1.09
    u64 layout;                    // 0x000
    u32 topology, pad0;            // 0x008
    u64 ib;                        // 0x010
    u32 ib_format, ib_offset;      // 0x018
    u64 vbs[32];                   // 0x020
    u32 strides[32], offsets[32];  // 0x120, 0x1A0
    u64 so[4];                     // 0x220
    u64 raster;                    // 0x240
    D3D11_VIEWPORT viewports[16];  // 0x248
    D3D11_RECT scissors[16];       // 0x3C8
    u64 pad1;                      // 0x4C8
    u64 blend, depth;              // 0x4D0, 0x4D8
    u64 rtvs[8], dsv;              // 0x4E0, 0x520
    u64 pad2[8];                   // 0x528
    float factor[4];               // 0x568
    u64 predicate;                 // 0x578
    u32 pad3;                      // 0x580
    u8 ref, pad4[3];               // 0x584
    u64 pad5[2];                   // 0x588
    Stage vs, hs, ds, gs, ps, cs;  // 0x598
};
static_assert(offsetof(GuestState, so) == 0x220 && offsetof(GuestState, raster) == 0x240 && offsetof(GuestState, scissors) == 0x3C8);
static_assert(offsetof(GuestState, rtvs) == 0x4E0 && offsetof(GuestState, factor) == 0x568 && offsetof(GuestState, ref) == 0x584);
static_assert(offsetof(GuestState, vs) == 0xB3 * 8 && offsetof(GuestState, vs.shader) == 0x151 * 8 && offsetof(GuestState, ps.shader) == 0x3CD * 8);

struct Mark {  // señal de la GPU tras un dibujo, para encontrar el que la cuelga
    ID3D11Query* query;
    std::string what;
};
static std::mutex g_mark_lock;
static std::vector<ID3D11Query*> g_free_marks;
static std::map<void*, std::vector<Mark>> g_list_marks;
struct Piece {  // trozo de un búfer que el juego ha escrito. La memoria es de cada contexto: dos pueden tener el mismo búfer a la vez
    Twin* t;
    const u8* data;  // principio del búfer, no del trozo
    u32 from, to;
    bool discard;    // anillo: el juego ha pedido memoria nueva
};
struct Ctx {
    ID3D11DeviceContext* d3d = nullptr;
    GuestState now{};          // lo que hay puesto en D3D11
    bool valid[2]{};           // false: volver a ponerlo todo. Dibujo y cómputo van por separado: poner uno no pone el otro
    u32 generation[2]{};
    std::vector<Piece> written; // por el juego, desde el último dibujo
    std::unordered_map<const Twin*, std::array<float, 3>> planes;  // --no-reflect-sky: el plano de recorte de cada cbSceneParam
    std::unordered_map<const Twin*, const u8*> ring_base;  // --snap-ps: dónde escribe el juego cada anillo en este contexto
    std::unordered_set<const Twin*> ring_open;  // anillos ya escritos en la lista que se graba (#54)
    std::vector<u64> fog_fresh;  // --fog-depth: texturas (serial) cuya copia del host ya está al día en esta lista, desde que se escribió profundidad (#54)
    std::vector<u64> fog_cleared;  // #143: profundidades (serial) recién limpiadas con ClearDSV y aún sin geometría opaca nueva
    std::vector<EndedQuery> queries;  // #143: consultas de visibilidad cerradas en esta lista diferida, pendientes de ExecuteCommandList
    u8 kept = 0xFF;            // destinos que dejó puestos el último dibujo (written_targets)
    bool dropped = false;      // y si quitó alguno del juego
    u32 draws = 0, skipped = 0;
    u32 counted = 0;           // --count-ps: dibujos con ese PS en la lista que se está grabando
    u64 sent = 0, lost = 0;    // lo mismo, sin volver a 0: lo miran las consultas de visibilidad
    std::vector<Mark> marks;   // depuración (--gpu-marks)
    u32 named[6]{};            // por etapa: ranuras vacías con el muestreador del motor puesto (named_samplers)
    UINT so_offsets[4]{};      // salida a búfer: los desplazamientos de la última llamada del juego, si aún no se han puesto
    bool so_fresh = false;
};
static SharedLock g_ctx_lock;
static std::map<u64, Ctx*> g_ctxs;
static Ctx* find_ctx(u64 p) {
    thread_local u64 last;
    thread_local Ctx* hit;
    if (last == p && hit) return hit;
    {
        std::shared_lock lock(g_ctx_lock);
        auto it = g_ctxs.find(p);
        if (it != g_ctxs.end()) return last = p, hit = it->second;
    }
    std::unique_lock lock(g_ctx_lock);
    Ctx*& c = g_ctxs[p];
    if (!c) {
        c = new Ctx;
        u64 type = reinterpret_cast<GUEST u64 (*)(u64, u64)>(module_by_id(1)->base + 0x216A7C0)(p, 0);
        if (u32(type) == 0) c->d3d = g_imm;
        else g_dev->CreateDeferredContext(0, &c->d3d);
        logf("D3D: contexto %llx, tipo %u", p, u32(type));
    }
    return last = p, hit = c;
}
// El contexto inmediato lo usan GXRenderThread y, al cargar, también main; D3D11 no admite dos hilos a la vez.
std::recursive_mutex g_imm_lock;
static DWORD g_render_thread;  // el que presenta; YEBIS y Scaleform también dibujan desde él
struct Use {
    Ctx* c;
    bool locked;
    explicit Use(u64 p) : c(find_ctx(p)), locked(c->d3d == g_imm) {
        if (locked) g_imm_lock.lock();
    }
    ~Use() {
        if (locked) g_imm_lock.unlock();
    }
    Use(const Use&) = delete;
};
static Ctx* ctx(u64 p) {  // con un Use vivo
    Ctx* c = find_ctx(p);
    if (c->d3d == g_imm) zero_new();
    if (c->d3d == g_imm && GetCurrentThreadId() == g_render_thread) {
        bool a = yebis_flush(), b = scaleform_flush();
        if (a || b) c->valid[0] = c->valid[1] = false;
    }
    return c;
}
ID3D11InputLayout* layout_for(Twin* l, Twin* v) {
    static SharedLock lock;
    static std::map<std::pair<const void*, const void*>, ID3D11InputLayout*> cache;
    if (!l || !v || !v->code || l->kind != Kind::Layout || !l->sig) return nullptr;
    auto key = std::make_pair(static_cast<const void*>(l->sig), static_cast<const void*>(v->code));
    {
        std::shared_lock s(lock);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    ID3D11InputLayout* o = nullptr;
    SECTION(fresh, "·formato nuevo");
    HRESULT hr = g_dev->CreateInputLayout(l->elems.data(), UINT(l->elems.size()), v->code->data(), v->code->size(), &o);
    if (FAILED(hr)) {
        std::string s;
        for (auto& e : l->elems) s += std::string(" ") + e.SemanticName + std::to_string(e.SemanticIndex) + ":" + std::to_string(e.Format);
        complain("CreateInputLayout: %08lx,%s", hr, s.c_str());
    }
    std::unique_lock s(lock);
    return cache[key] = o;
}
template <class T> static T* object(u64 p, Kind kind) {
    if (p + 1 <= 1) return nullptr;
    Twin* t = twin(p);
    if (!t) return complain("puntero sin gemelo (clase %u) en el estado", u32(kind)), nullptr;
    if (t->kind != kind) return complain("gemelo de clase %u donde se espera %u", u32(t->kind), u32(kind)), nullptr;
    return static_cast<T*>(t->obj);
}
static ID3D11Buffer* bound_buffer(u64 p) {
    object<IUnknown>(p, Kind::Buffer);  // solo comprueba la clase
    return p + 1 > 1 ? buffer(twin(p)) : nullptr;
}
// Dónde está la cámara, para las pruebas (--live): cbSceneParam de BB (864 bytes), con el plano lejano en 0, la pantalla en 16 y la
// inversa de vista en 720. La del jugador es la única con el plano lejano en 3000; las demás son sombras y sondas de luz.
static std::mutex g_camera_lock;
static std::array<float, 5> g_camera;  // x, y, z y dirección (x, z)
static void read_camera(const float* f) {
    if (f[0] != 3000 || f[4] != float(g_opt.width) || f[5] != float(g_opt.height)) return;
    std::lock_guard lock(g_camera_lock);
    g_camera = {f[183], f[187], f[191], f[182], f[190]};
}
static std::string camera_text() {
    std::lock_guard lock(g_camera_lock);
    char b[96];
    snprintf(b, sizeof b, "%.2f %.2f %.2f %.1f\n", g_camera[0], g_camera[1], g_camera[2], std::atan2(g_camera[3], g_camera[4]) * 57.29578f);
    return b;
}
static void update(Ctx* c, Twin* t, u32 sub, const D3D11_BOX* box, const void* src, u32 row, u32 slice) {
    if (!t || !src) return;
    ID3D11Resource* res = t->kind == Kind::Buffer ? static_cast<ID3D11Resource*>(buffer(t)) : static_cast<ID3D11Resource*>(t->obj);
    if (!res) return;
    if (t->kind == Kind::Buffer && t->buf.BindFlags & 4 && box && (box->left || box->right < t->buf.ByteWidth - 15)) return complain("constantes: escritura parcial %u..%u de %u", box->left, box->right, t->buf.ByteWidth);
    SECTION(time, "·UpdateSubresource de D3D11");
    c->d3d->UpdateSubresource(res, sub, t->kind == Kind::Buffer && t->buf.BindFlags & 4 ? nullptr : box, src, row, slice);
    if (g_opt.live && t->kind == Kind::Buffer && t->buf.BindFlags & 4 && t->buf.ByteWidth == 864) read_camera(static_cast<const float*>(src));
}
static std::atomic<u32> g_targets_dropped;  // #54: dibujos con algún destino del juego quitado (el PS no escribe en él)
static std::atomic<u32> g_ring_lists, g_ring_cold, g_ring_rescued, g_map3_rescued;  // #54, #143: anillos diferidos y Map(3) directos
static void flush_maps(Ctx* c) {
    for (const Piece& p : c->written) {
        if (!p.t->ring) {
            update(c, p.t, 0, nullptr, p.data, 0, 0);
            continue;
        }
        // Como DS3 en PC: descartar al empezar cada vuelta o lista, y añadir sin pisar.
        if (!g_opt.snap_ps.empty()) c->ring_base[p.t] = p.data;
        // En un contexto diferido, D3D11 exige WRITE_DISCARD antes del primer WRITE_NO_OVERWRITE de la lista; sin él devuelve
        // E_INVALIDARG y se pierde el trozo (#143). Como p.data apunta a la base de la página del anillo en el juego, descartar
        // copiando [0..p.to) conserva también los trozos anteriores [0..p.from) de esa misma vuelta.
        const bool first = c->d3d != g_imm && c->ring_open.insert(p.t).second;
        if (first) g_ring_lists++, g_ring_cold += !p.discard;
        const bool rescue = first && !p.discard && !g_opt.ring_discard && g_opt.ring_cold_fix;
        const bool discard = p.discard || rescue || (first && g_opt.ring_discard);
        const u32 copy_from = rescue ? 0u : p.from;
        if (rescue) g_ring_rescued++;
        ID3D11Buffer* b = buffer(p.t);
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr = b ? c->d3d->Map(b, 0, discard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &m) : E_FAIL;
        if (FAILED(hr)) complain("anillo de %u bytes, bind %x, descarte %d: %08lx", p.t->buf.ByteWidth, p.t->buf.BindFlags, p.discard, hr);
        else {
            if (p.to > copy_from) memcpy(static_cast<u8*>(m.pData) + copy_from, p.data + copy_from, p.to - copy_from);
            c->d3d->Unmap(b, 0);
        }
    }
    c->written.clear();
}
// Tramo [a, b) de posiciones que han cambiado.
template <class T, size_t N> static bool changed(const T (&now)[N], const T (&want)[N], bool all, u32& a, u32& b) {
    if (all) return a = 0, b = N, true;
    if (!memcmp(now, want, sizeof now)) return false;
    for (a = 0; !memcmp(&now[a], &want[a], sizeof(T)); a++) {}
    for (b = N; !memcmp(&now[b - 1], &want[b - 1], sizeof(T)); b--) {}
    return true;
}
// Ranuras que el shader lee por su nombre y el juego deja vacías: el muestreador del motor con ese nombre.
static u32 unbound_named(const Twin* t, const Stage& want) {
    u32 m = 0;
    for (u32 i = 0; t && i < 16; i++) m |= u32(t->named[i] && !want.samplers[i]) << i;
    return m;
}
#define BIND_STAGE(X, field, Iface, k)                                                                                        \
    static bool bind_##X(Ctx* c, const Stage& want, bool all, bool srvs) {                                                    \
        Stage& now = c->now.field;                                                                                            \
        Twin* t = want.shader ? twin(want.shader) : nullptr;                                                                  \
        u32 a, b, named = unbound_named(t, want), diff = named ^ c->named[k];                                                 \
        if (all || now.shader != want.shader) c->d3d->X##SetShader(object<Iface>(want.shader, Kind::Shader), nullptr, 0);     \
        if (changed(now.cbs, want.cbs, all, a, b)) {                                                                          \
            ID3D11Buffer* v[14];                                                                                              \
            for (u32 i = a; i < b; i++) v[i] = bound_buffer(want.cbs[i]);                                                     \
            c->d3d->X##SetConstantBuffers(a, b - a, v + a);                                                                   \
        }                                                                                                                     \
        if (changed(now.srvs, want.srvs, all || srvs, a, b)) {                                                                \
            ID3D11ShaderResourceView* v[128];                                                                                 \
            for (u32 i = a; i < b; i++) v[i] = object<ID3D11ShaderResourceView>(want.srvs[i], Kind::View);                    \
            if (g_opt.null_srvs) for (u32 i = a; i < std::min(b, 64u); i++) if (g_opt.null_srvs >> i & 1) v[i] = nullptr;      \
            c->d3d->X##SetShaderResources(a, b - a, v + a);                                                                   \
        }                                                                                                                     \
        bool moved = changed(now.samplers, want.samplers, all, a, b);                                                         \
        if (diff) {                                                                                                           \
            u32 lo = u32(std::countr_zero(diff)), hi = 32 - u32(std::countl_zero(diff));                                     \
            a = moved ? std::min(a, lo) : lo, b = moved ? std::max(b, hi) : hi, moved = true;                                 \
        }                                                                                                                     \
        if (moved) {                                                                                                          \
            ID3D11SamplerState* v[16];                                                                                        \
            for (u32 i = a; i < b; i++) v[i] = named >> i & 1 ? engine_sampler(t->named[i]) : sampler_state(want.samplers[i]); \
            c->d3d->X##SetSamplers(a, b - a, v + a);                                                                          \
        }                                                                                                                     \
        c->named[k] = named;                                                                                                  \
        now = want;                                                                                                           \
        return !want.shader || (t && t->obj);                                                                                 \
    }
BIND_STAGE(VS, vs, ID3D11VertexShader, 0)
BIND_STAGE(HS, hs, ID3D11HullShader, 1)
BIND_STAGE(DS, ds, ID3D11DomainShader, 2)
BIND_STAGE(GS, gs, ID3D11GeometryShader, 3)
BIND_STAGE(PS, ps, ID3D11PixelShader, 4)
BIND_STAGE(CS, cs, ID3D11ComputeShader, 5)

static bool begin(Ctx* c, bool compute) {  // ¿hay que ponerlo todo?
    flush_maps(c);
    u32 g = g_generation.load();
    bool all = !c->valid[compute] || c->generation[compute] != g;
    c->valid[compute] = true, c->generation[compute] = g;
    return all;
}
// #54, rodeo: el cielo dentro del reflejo plano. El reflejo solo dibuja las piezas que el MSB marca para él; donde
// su malla de reflejo se acaba (alcantarillas de m24_01), asoma un cielo de atardecer que PS4 no enseña.
// El pase del espejo es el que lleva plano de recorte: VC_ClipPlane, cb8[49] del VS (la vista principal, 0 0 0 0|1).
// El cielo, GXFlver_Col_Fwd y GXFlver_Col_FwdSdw_[A] (BB 1.09, 941f887a…5ae7).
static bool in_mirror(Ctx* c, const GuestState& w);
static std::atomic<u32> g_sky_dropped;  // dibujos del cielo quitados del reflejo, desde el último informe
// Sus códigos se buscan en los .pak una vez; en cada dibujo se compara solo el puntero. Sacar la clave en cada dibujo
// recorría el .pak entero: unos 11 ms de host por fotograma (#61).
static bool sky_in_mirror(Ctx* c, const GuestState& w) {
    static const std::vector<const std::vector<u8>*> sky = [] {
        std::vector<const std::vector<u8>*> v;
        for (auto& [k, code] : g_pak)
            if (k.starts_with(std::string("\x00\x07\x0c\x00\x89\x9e\xa4\xdd", 8)) || k.starts_with(std::string("\x01\x0a\x0c\x00\xdf\x50\x54\x76", 8)))
                v.push_back(&code);
        logf("D3D: rodeo del cielo en el reflejo (#54): %zu shaders", v.size());
        return v;
    }();
    const Twin* ps = w.ps.shader ? twin(w.ps.shader) : nullptr;
    return ps && std::find(sky.begin(), sky.end(), ps->code) != sky.end() && in_mirror(c, w);
}
static bool in_mirror(Ctx* c, const GuestState& w) {  // el dibujo va al reflejo plano
    const Twin* t = w.vs.cbs[8] ? twin(w.vs.cbs[8]) : nullptr;
    auto it = t ? c->planes.find(t) : c->planes.end();
    if (it == c->planes.end()) return false;
    auto [x, y, z] = it->second;
    return x != 0 || y != 0 || z != 0;
}
// #54, rodeo: el agua del suelo mojado (GXFlver_Water*, pases hacia delante y de G-buffer; BB 1.09 941f887a…5ae7) va
// pegada al suelo, sin desplazamiento de profundidad y con LESS_EQUAL. En PS4 pasa entera. Aquí, al girar la cámara
// despacio, en fotogramas sueltos falla la prueba a franjas y se apagan los destellos del sol (el parpadeo). Su VS y
// el del suelo calculan la posición igual que en GCN (mul y add con precise, como v_mac_f32) y con la misma cadena: la
// diferencia viene del rasterizador o de que las dos mallas no coinciden (sin medir). Se adelanta --water-bias unidades
// de D3D11; los pases con EQUAL no se tocan. Depende del sitio: en uno basta 1; en -234 -60 -31 de m24_01, girando, con 2 se
// apaga igual que con 0, con 4 casi nada y con 16 nunca, a 1080p y a 4K. El motor, en lo que sí va pegado (bit 8 de su tabla de
// estados, 0x8022ba920; DS3 PC 0x1401012e0, ef5e07c5…498c), usa pendiente -3, mucho más; el agua no lleva ese bit.
static std::atomic<u32> g_water_nudged;  // dibujos de agua adelantados, desde el último informe
static bool water_nudge(const GuestState& w) {
    static const std::vector<const std::vector<u8>*> water = [] {
        const char* keys =  // claves de esos PS: 8 bytes en hexadecimal, cada una seguida de un espacio
        "020d0c00c4c2121b 020d0c00e1411cec 020e0c00a481ba1c 020e0c00b71e79b2 020e0c00d705a25f 02100c004071af94 "
        "02100c00abc14e0b 02100c00bb85fbeb 02100c00c7ee8ba6 03090c000cc40658 03090c00621002e3 03090c00963785bd "
        "03090c009d819cf7 03090c00d20c08c3 03090c00f1a37d1c 030a0c001db4c352 030a0c0022736fc3 030a0c00a3fe7ed5 "
        "030a0c00cb2de568 030a0c00e7361d0c 030d0c007cbf78b9 030d0c00cba86491 030d0c00e6a032e2 030e0c0004626679 "
        "030e0c00d65bd852 03100c00bab87fc1 04090c002b7c55f1 04090c003712bbb2 04090c003758edd6 04090c005a023874 "
        "04090c0072abf0a9 04090c008a8e4942 04090c009f0b3592 04090c00ab1f2809 04090c00c48595e5 04090c00c65b2e9f "
        "04090c00d46176c5 04090c00de12bf18 04090c00e13307a2 04090c00fc9c6e1e ";
        std::vector<const std::vector<u8>*> v;
        for (const char* p = keys; *p; p++) {
            std::string bin(12, '\0');
            for (size_t i = 0; i < 8; i++, p += 2) bin[i] = char(std::stoi(std::string(p, 2), nullptr, 16));
            if (auto it = g_pak.find(bin); it != g_pak.end()) v.push_back(&it->second);
        }
        logf("D3D: rodeo del agua pegada al suelo (#54): %zu shaders", v.size());
        return v;
    }();
    const Twin* ps = w.ps.shader ? twin(w.ps.shader) : nullptr;
    if (!ps || std::find(water.begin(), water.end(), ps->code) == water.end()) return false;
    D3D11_DEPTH_STENCIL_DESC d{};
    if (auto* o = depth_state(w.depth)) o->GetDesc(&d);
    return d.DepthEnable && (d.DepthFunc == D3D11_COMPARISON_LESS || d.DepthFunc == D3D11_COMPARISON_LESS_EQUAL);
}
// #54, rodeo: la niebla del suelo (GXFfxtessellateSoftTexture y demás partículas suaves) se desvanece contra una copia de la
// profundidad que hace el juego (CopyResource), y el agua escribe profundidad después. Medido en la marca 003104 (BB 1.09,
// 941f887a…5ae7), por orden de ejecución: la copia, en la lista 30; el agua (z11), en la 40 y la 41; la niebla, de la 41 a la 47.
// La niebla se recorta contra la superficie del agua sin desvanecerse y queda una línea recta que se mueve con la cámara. En el
// vídeo de PS4 no sale. A los dibujos que leen esa copia sin escribir profundidad se les da otra del host, copiada de la
// profundidad puesta la primera vez en cada lista y tras cada dibujo que la escribe. La del juego no se toca: el agua la lee.
static std::mutex g_fog_lock;  // para crear las copias y sus vistas
static std::atomic<bool> g_have_depth_copies;
static std::atomic<u32> g_fog_refreshed, g_fog_draws, g_fog_protected;  // copias del host, dibujos que la leen y protegidos tras ClearDSV (#143)
// La copia del host sobre la que mira esta vista del juego; si no está, se crea. vt: la vista; t: su textura.
static std::pair<ID3D11Texture2D*, ID3D11ShaderResourceView*> fog_copy(Twin* vt, Twin* t) {
    std::lock_guard lock(g_fog_lock);
    if (!t->fog) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D* tex = nullptr;
        static_cast<ID3D11Texture2D*>(t->obj)->GetDesc(&d);
        if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &tex))) return complain("--fog-depth: no se crea la copia de %ux%u f%u", d.Width, d.Height, d.Format), std::pair(nullptr, nullptr);
        t->fog = tex, g_fog_live++;
        logf("D3D: copia de la profundidad para la niebla (#54), %ux%u f%u; vivas: %u", d.Width, d.Height, d.Format, g_fog_live.load());
    }
    if (vt->fog_of != t->serial) {  // nueva, o la vista del juego ya mira otra textura
        D3D11_SHADER_RESOURCE_VIEW_DESC d;
        ID3D11ShaderResourceView* srv = nullptr;
        static_cast<ID3D11ShaderResourceView*>(vt->obj)->GetDesc(&d);
        if (FAILED(g_dev->CreateShaderResourceView(static_cast<ID3D11Texture2D*>(t->fog), &d, &srv))) return complain("--fog-depth: no se crea la vista en formato %u", d.Format), std::pair(nullptr, nullptr);
        if (vt->fog) {  // otro hilo puede estar poniéndola: se suelta más tarde, como los demás
            Twin* old = new Twin;
            old->obj = vt->fog;
            std::unique_lock twins(g_twins_lock);
            g_retired.emplace_back(g_presents, old);
        }
        vt->fog = srv, vt->fog_of = t->serial;
    }
    return {static_cast<ID3D11Texture2D*>(t->fog), static_cast<ID3D11ShaderResourceView*>(vt->fog)};
}
static void fog_depth(Ctx* c, const GuestState& w) {
    D3D11_DEPTH_STENCIL_DESC d{};
    if (auto* o = depth_state(w.depth)) o->GetDesc(&d);
    Twin* dv = twin(w.dsv);
    Twin* depth = dv && dv->kind == Kind::View ? twin(dv->of) : nullptr;
    if (d.DepthEnable && d.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL) {
        c->fog_fresh.clear();
        if (depth) std::erase(c->fog_cleared, depth->serial);
        return;
    }
    if (!depth || depth->kind != Kind::Texture || !depth->obj) return;
    // #143: si ClearDSV acaba de limpiar la profundidad y aún no se ha dibujado geometría nueva, no pisar t->fog con vacío
    // (afectaba a luces diferidas y calcomanías que leen la copia de profundidad de escena justo tras un ClearDSV).
    if (g_opt.fog_clear_fix && std::find(c->fog_cleared.begin(), c->fog_cleared.end(), depth->serial) != c->fog_cleared.end()) {
        g_fog_protected++;
        return;
    }
    for (u32 i = 0; i < 16; i++) {
        Twin* vt = w.ps.srvs[i] ? twin(w.ps.srvs[i]) : nullptr;
        Twin* t = vt && vt->kind == Kind::View && vt->obj && vt->of ? twin(vt->of) : nullptr;
        if (!t || t->kind != Kind::Texture || !t->obj || t->fog_of != depth->serial) continue;
        auto [tex, srv] = fog_copy(vt, t);
        if (!srv) continue;
        if (std::find(c->fog_fresh.begin(), c->fog_fresh.end(), t->serial) == c->fog_fresh.end())
            c->d3d->CopyResource(tex, static_cast<ID3D11Resource*>(depth->obj)), c->fog_fresh.push_back(t->serial), g_fog_refreshed++;
        c->d3d->PSSetShaderResources(i, 1, &srv);
        c->now.ps.srvs[i] = ~0ull;  // el siguiente dibujo vuelve a poner la del juego
        g_fog_draws++;
    }
}
static bool ready(Ctx* c, u64 st) {  // antes de dibujar
    SECTION(time, "·preparar el dibujo");
    const GuestState& w = *PTR(const GuestState, st);
    GuestState& n = c->now;
    // Sin poner los destinos a los que el PS no escribe, como GCN, que no los toca (--all-targets los pone). En D3D11 quedan
    // sin definir y NVIDIA escribe en ellos: las partículas de agua dibujan a 960x540 con un segundo destino de 1920x1080 y
    // el anillo salía en la cuarta parte de arriba a la izquierda (#54). Quitarlos todos no cambia nada medible en el Sueño,
    // zone2 ni la clínica (#62).
    u8 keep = 0xFF;
    if (const Twin* pt = g_opt.idle_targets && w.ps.shader ? twin(w.ps.shader) : nullptr; pt && pt->targets) {
        u8 bound = 0;
        for (u32 i = 0; i < 8; i++) bound |= u8(w.rtvs[i] + 1 > 1) << i;
        if (bound & pt->targets) keep = u8(~(bound & ~pt->targets));
    }
    bool all = begin(c, false), targets = all || memcmp(n.rtvs, w.rtvs, sizeof n.rtvs + 8) || c->kept != keep;
    if (targets) {
        ID3D11RenderTargetView* v[8];
        u32 dropped = 0;
        for (u32 i = 0; i < 8; i++) {
            v[i] = keep >> i & 1 ? object<ID3D11RenderTargetView>(w.rtvs[i], Kind::View) : nullptr;
            dropped += w.rtvs[i] && !(keep >> i & 1);
        }
        c->d3d->OMSetRenderTargets(8, v, object<ID3D11DepthStencilView>(w.dsv, Kind::View));
        memcpy(n.rtvs, w.rtvs, sizeof n.rtvs + 8);
        c->kept = keep, c->dropped = dropped != 0;
    }
    if (c->dropped) g_targets_dropped++;
    u64 old_vs = n.vs.shader;
    // Al cambiar de destinos D3D11 suelta las texturas que pasan a ser destino: se vuelven a poner todas.
    if (all || targets || memcmp(&n.vs, &w.vs, sizeof(Stage))) bind_VS(c, w.vs, all, targets);
    for (auto [a, b, f] : {std::tuple(&n.hs, &w.hs, &bind_HS), std::tuple(&n.ds, &w.ds, &bind_DS), std::tuple(&n.gs, &w.gs, &bind_GS)})
        if (all || a->shader != b->shader || (b->shader && (targets || memcmp(a, b, sizeof(Stage))))) f(c, *b, all, targets);
    if (all || targets || memcmp(&n.ps, &w.ps, sizeof(Stage))) bind_PS(c, w.ps, all, targets);
    bool ok = w.vs.shader != 0;
    for (const Stage* s : {&w.vs, &w.hs, &w.ds, &w.gs, &w.ps})
        if (Twin* t = s->shader ? twin(s->shader) : nullptr; s->shader && !(t && t->obj)) ok = false;
    if (!w.hs.shader != !w.ds.shader)  // D3D11 no define qué pasa con un HS sin DS, o al revés
        complain("teselación a medias: vs %s hs %s ds %s gs %s ps %s, topología %u, vista %.0fx%.0f", shader_key(w.vs.shader).c_str(), shader_key(w.hs.shader).c_str(),
                 shader_key(w.ds.shader).c_str(), shader_key(w.gs.shader).c_str(), shader_key(w.ps.shader).c_str(), w.topology, w.viewports[0].Width, w.viewports[0].Height);
    if (all || n.layout != w.layout || old_vs != w.vs.shader) c->d3d->IASetInputLayout(w.layout ? layout_for(twin(w.layout), twin(w.vs.shader)) : nullptr), n.layout = w.layout;
    Twin* hs = w.hs.shader ? twin(w.hs.shader) : nullptr;  // con teselación, parches de los puntos que pide el HS
    u32 topology = hs ? u32(D3D11_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST) - 1 + hs->patch : w.topology;
    if (all || n.topology != topology) c->d3d->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY(topology)), n.topology = topology;
    // Salida a búfer, antes que los vértices: el búfer que se acaba de escribir suele ser el de vértices del dibujo siguiente.
    // Con lo que pidió el juego; si no, tras perder el estado, seguir donde iba (-1).
    if (all || c->so_fresh || memcmp(n.so, w.so, sizeof n.so)) {
        ID3D11Buffer* b[4];
        UINT append[4] = {~0u, ~0u, ~0u, ~0u};
        for (u32 i = 0; i < 4; i++) b[i] = bound_buffer(w.so[i]);
        c->d3d->SOSetTargets(4, b, c->so_fresh ? c->so_offsets : append), memcpy(n.so, w.so, sizeof n.so), c->so_fresh = false;
    }
    if (all || n.ib != w.ib || n.ib_format != w.ib_format || n.ib_offset != w.ib_offset) {
        ID3D11Buffer* b = bound_buffer(w.ib);
        c->d3d->IASetIndexBuffer(b, b ? DXGI_FORMAT(w.ib_format) : DXGI_FORMAT_UNKNOWN, w.ib_offset);
        n.ib = w.ib, n.ib_format = w.ib_format, n.ib_offset = w.ib_offset;
    }
    if (all || memcmp(n.vbs, w.vbs, sizeof n.vbs + sizeof n.strides + sizeof n.offsets)) {
        ID3D11Buffer* b[32];
        for (u32 i = 0; i < 32; i++) b[i] = bound_buffer(w.vbs[i]);
        c->d3d->IASetVertexBuffers(0, 32, b, w.strides, w.offsets);
        memcpy(n.vbs, w.vbs, sizeof n.vbs + sizeof n.strides + sizeof n.offsets);
    }
    const bool nudge = g_opt.water_bias && water_nudge(w);  // rodeo del #54; los bits altos distinguen el estado adelantado
    if (const u64 raster = w.raster | (nudge ? u64(g_opt.water_bias) << 48 : 0); all || n.raster != raster) c->d3d->RSSetState(raster_state(w.raster, nudge)), n.raster = raster;
    if (all || memcmp(n.viewports, w.viewports, sizeof n.viewports)) {
        u32 k = 16;
        while (k > 1 && w.viewports[k - 1].Width <= 0) k--;
        c->d3d->RSSetViewports(k, w.viewports), memcpy(n.viewports, w.viewports, sizeof n.viewports);
    }
    if (all || memcmp(n.scissors, w.scissors, sizeof n.scissors)) c->d3d->RSSetScissorRects(16, w.scissors), memcpy(n.scissors, w.scissors, sizeof n.scissors);
    if (all || n.blend != w.blend || memcmp(n.factor, w.factor, 16)) c->d3d->OMSetBlendState(blend_state(w.blend), w.factor, ~0u), n.blend = w.blend, memcpy(n.factor, w.factor, 16);
    if (all || n.depth != w.depth || n.ref != w.ref) c->d3d->OMSetDepthStencilState(depth_state(w.depth), w.ref), n.depth = w.depth, n.ref = w.ref;
    if (ok && g_opt.no_reflect_sky && sky_in_mirror(c, w)) return g_sky_dropped++, false;  // rodeo del #54: sin contar como saltado
    if (ok && nudge) g_water_nudged++;
    if (ok && g_opt.fog_depth && w.dsv && g_have_depth_copies) fog_depth(c, w);
    if (ok) g_all_draws.fetch_add(1, std::memory_order_relaxed);
    if (!ok && w.ps.shader && twin(w.ps.shader)->watched & 2) g_counted_lost++;  // --count-ps: los que llegan y no se dibujan
    if (u8 seen = ok && w.ps.shader ? twin(w.ps.shader)->watched : 0) {
        if (seen & 1 && !g_tracing && process_time_us() > 45000000 && g_dump_armed.exchange(false))
            logf("volcado: aparece el PS %s", g_opt.dump_on.c_str()), g_live_dump = true;
        if (seen & 2) c->d3d == g_imm ? void(g_counted++) : void(c->counted++), g_counted_by[seen >> 2]++;
    }
    static const bool mirror = g_opt.count_ps == "espejo";  // --count-ps espejo: los dibujos del reflejo plano, con cualquier PS
    if (ok && mirror && in_mirror(c, w)) c->d3d == g_imm ? void(g_counted++) : void(c->counted++);
    return ok ? (c->draws++, c->sent++, true) : (c->skipped++, c->lost++, false);
}
template <class T> static T* view(u64 p) { return object<T>(p, Kind::View); }
// --snap-ps: la pila del juego que llega al dibujo. El host no guarda el puntero de marco, BB sí (push rbp; mov rbp, rsp):
// se busca el primer marco del juego que encadena y se sigue la cadena. Direcciones del ejecutable (BB 1.09, 941f887a…5ae7).
static std::string guest_stack() {
    volatile u64 here = 0;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(const_cast<u64*>(&here), &mi, sizeof mi)) return "";
    u64 lo = u64(&here), hi = u64(mi.BaseAddress) + mi.RegionSize;
    auto ret = [](u64 a) {  // vuelta a código del ejecutable, justo después de una llamada
        if (a < 0x800001000 || a >= 0x8050D9000) return false;  // el segmento de código, R E: 0x800000000 + 0x50D96DC
        const u8* b = reinterpret_cast<const u8*>(a);
        return b[-5] == 0xE8 || b[-2] == 0xFF || b[-3] == 0xFF || b[-6] == 0xFF || b[-7] == 0xFF;
    };
    for (u64 p = (lo + 23) & ~7ull; p + 16 <= hi; p += 8) {
        u64 v = *reinterpret_cast<u64*>(p - 8);
        if (!ret(*reinterpret_cast<u64*>(p)) || v <= p || v + 16 > hi || !ret(*reinterpret_cast<u64*>(v + 8))) continue;
        char b[24];
        snprintf(b, sizeof b, "%llx", *reinterpret_cast<u64*>(p));
        std::string s = b;
        for (int i = 0; i < 24 && v > p && v + 16 <= hi && ret(*reinterpret_cast<u64*>(v + 8)); i++)
            snprintf(b, sizeof b, " %llx", *reinterpret_cast<u64*>(v + 8)), s += b, p = v, v = *reinterpret_cast<u64*>(v);
        return s;
    }
    return "";
}
static void trace_draw(u64 a0, u64 st, const char* what, u64 a, u64 b, u64 c) {
    const GuestState& w = *PTR(const GuestState, st);
    std::string rt, cb, sr;
    for (u64 r : w.rtvs) if (r + 1 > 1) rt += shown(r) + " ";
    for (u32 i = 0; i < 14; i++) if (w.vs.cbs[i]) cb += std::to_string(i) + "=" + shown(w.vs.cbs[i]) + " ";
    for (u32 i = 0; i < 64; i++) if (w.ps.srvs[i]) sr += std::to_string(i) + "=" + shown(w.ps.srvs[i]) + " ";
    auto snapped = [](const std::string& key) {  // --snap-ps CLAVE,CLAVE…
        for (size_t at = 0, end; at < g_opt.snap_ps.size(); at = end + 1) {
            end = std::min(g_opt.snap_ps.find(',', at), g_opt.snap_ps.size());
            if (end > at && key.compare(0, end - at, g_opt.snap_ps, at, end - at) == 0) return true;
        }
        return false;
    };
    if (!g_opt.snap_ps.empty() && snapped(shader_key(w.ps.shader))) {  // constantes y vértices tal como están al dibujar
        flush_maps(ctx(a0));  // los vértices de este dibujo, ya subidos
        std::lock_guard lock(g_once_lock);
        auto snap = [&](u64 p, const std::string& what, u32 from = 0) {  // 1 KB desde «from»
            Twin* t = p ? twin(p) : nullptr;
            ID3D11Buffer* b = t ? buffer(t) : nullptr;
            if (!b || g_ps_snaps.size() >= 4096) return;
            D3D11_BUFFER_DESC d;
            b->GetDesc(&d);
            if (from >= d.ByteWidth) return;
            D3D11_BOX box{from, 0, 0, std::min(d.ByteWidth, from + 1024), 1, 1};
            d.ByteWidth = box.right - from;
            d.Usage = D3D11_USAGE_STAGING, d.BindFlags = d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ, d.StructureByteStride = 0;
            ID3D11Buffer* copy = nullptr;
            if (FAILED(g_dev->CreateBuffer(&d, nullptr, &copy))) return;
            ctx(a0)->d3d->CopySubresourceRegion(copy, 0, 0, 0, 0, b, 0, &box);
            std::string n = std::to_string(g_ps_snaps.size());
            sr += what + "=#" + n + " ";
            g_ps_snaps.emplace_back(n + " " + (rt.empty() ? "-" : rt.substr(0, rt.find(' '))) + " " + what, copy);
        };
        sr += "| pila " + guest_stack() + " | copias ";
        for (u32 i = 0; i < 14; i++) snap(w.ps.cbs[i], "b" + std::to_string(i));
        for (u32 i = 0; i < 14; i++) snap(w.vs.cbs[i], "vsb" + std::to_string(i));
        snap(w.vbs[0], "vb", w.offsets[0]);
        Ctx* cx = ctx(a0);
        Twin* vt = w.vbs[0] ? twin(w.vbs[0]) : nullptr;
        if (auto it = vt ? cx->ring_base.find(vt) : cx->ring_base.end(); it != cx->ring_base.end() && w.offsets[0] < vt->buf.ByteWidth) {
            const u8* at = it->second + w.offsets[0];
            u32 n = std::min(1024u, vt->buf.ByteWidth - w.offsets[0]);
            g_guest_snaps.push_back({std::to_string(g_ps_snaps.size() - 1), cx, at, std::vector<u8>(at, at + n), {}});
        }
    }
    if (!w.dsv) {  // posproceso del motor: también los filtros y, al acabar, el contenido de las constantes del PS
        std::lock_guard lock(g_once_lock);
        for (u32 i = 0; i < 14; i++) if (Twin* t = twin(w.ps.cbs[i])) if (ID3D11Buffer* b = buffer(t)) g_ps_constants[shader_key(w.ps.shader) + " b" + std::to_string(i)] = b;
        for (u32 i = 0; i < 16; i++) if (w.ps.samplers[i]) if (auto* o = sampler_state(w.ps.samplers[i])) {
            D3D11_SAMPLER_DESC d;
            o->GetDesc(&d), sr += "s" + std::to_string(i) + "=" + std::to_string(d.Filter) + "/" + std::to_string(d.AddressU) + " ";
        }
    }
    D3D11_DEPTH_STENCIL_DESC dd{};
    D3D11_RASTERIZER_DESC rd{};
    D3D11_BLEND_DESC bd{};
    if (auto* o = depth_state(w.depth)) o->GetDesc(&dd);
    if (auto* o = raster_state(w.raster)) o->GetDesc(&rd);
    if (auto* o = blend_state(w.blend)) o->GetDesc(&bd);
    float bias[3] = {};  // el desplazamiento de profundidad tal como lo pide el juego
    if (w.raster + 1 > 1) memcpy(bias, PTR(const u8, w.raster) + 8, sizeof bias);
    Twin* l = w.layout ? twin(w.layout) : nullptr;
    trace(a0, "%s %llu %llu %llu | rt %s| ds %s z%d%d f%d s%d | vs %s ps %s hs %s gs %s | top %u lay %s%zu vb %s/%u+%u ib %s f%u+%u | vp %.0f,%.0f %.0fx%.0f %.9g-%.9g sc%d %ld,%ld-%ld,%ld | rs f%d c%d ccw%d clip%d b%g,%g,%g | bl %d m%x ind%d m1%x | vscb %s| pssr %s",
          what, a, b, c, rt.c_str(), shown(w.dsv).c_str(), dd.DepthEnable, dd.DepthWriteMask, dd.DepthFunc, dd.StencilEnable, shader_key(w.vs.shader).c_str(), shader_key(w.ps.shader).c_str(), shader_key(w.hs.shader).c_str(), shader_key(w.gs.shader).c_str(),
          w.topology, l && layout_for(l, twin(w.vs.shader)) ? "" : "NO", l ? l->elems.size() : 0, shown(w.vbs[0]).c_str(), w.strides[0], w.offsets[0], shown(w.ib).c_str(), w.ib_format, w.ib_offset,
          w.viewports[0].TopLeftX, w.viewports[0].TopLeftY, w.viewports[0].Width, w.viewports[0].Height, w.viewports[0].MinDepth, w.viewports[0].MaxDepth, rd.ScissorEnable, w.scissors[0].left, w.scissors[0].top, w.scissors[0].right, w.scissors[0].bottom,
          rd.FillMode, rd.CullMode, rd.FrontCounterClockwise, rd.DepthClipEnable, bias[0], bias[1], bias[2], bd.RenderTarget[0].BlendEnable, bd.RenderTarget[0].RenderTargetWriteMask, bd.IndependentBlendEnable, bd.RenderTarget[1].RenderTargetWriteMask, cb.c_str(), sr.c_str());
}
static void mark(Ctx* c, const char* name, const GuestState& w, u32 n, u32 m) {
    if (!g_opt.gpu_marks) return;
    Mark k{};
    {
        std::lock_guard lock(g_mark_lock);
        if (!g_free_marks.empty()) k.query = g_free_marks.back(), g_free_marks.pop_back();
    }
    D3D11_QUERY_DESC d{D3D11_QUERY_EVENT, 0};
    if (!k.query && FAILED(g_dev->CreateQuery(&d, &k.query))) return;
    bool cs = strstr(name, "Dispatch");
    if (name[0] == '=') k.what = name;
    else k.what = std::string(name) + " " + std::to_string(n) + " " + std::to_string(m) + (cs ? " cs " + shader_key(w.cs.shader) : " vs " + shader_key(w.vs.shader) + " ps " + shader_key(w.ps.shader) + " hs " + shader_key(w.hs.shader) + " ds " + shader_key(w.ds.shader) + " gs " + shader_key(w.gs.shader));
    c->d3d->End(k.query), c->marks.push_back(std::move(k));
}
static std::deque<Mark> g_mark_queue;  // en el orden en que se ejecutan, con g_mark_lock
static void queue_marks(Ctx* c) {
    std::lock_guard lock(g_mark_lock);
    for (auto& k : c->marks) g_mark_queue.push_back(std::move(k));
    c->marks.clear();
}
static DWORD WINAPI mark_thread(void*) {  // sigue a la GPU sin pararla; al caerse, dice por dónde iba
    std::deque<std::string> last;
    for (;;) {
        Mark* k;
        {
            std::lock_guard lock(g_mark_lock);
            k = g_mark_queue.empty() ? nullptr : &g_mark_queue.front();  // deque: la dirección no cambia al añadir al final
        }
        if (!k) { YieldProcessor(); continue; }
        BOOL done;
        HRESULT hr = g_imm->GetData(k->query, &done, 4, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr == S_FALSE) continue;
        std::lock_guard lock(g_mark_lock);
        if (hr == S_OK) {
            last.push_back(std::move(k->what));
            if (last.size() > 12) last.pop_front();
            g_free_marks.push_back(k->query), g_mark_queue.pop_front();
            continue;
        }
        logf("CUELGUE: fotograma %u, %08lx, quedan %zu marcas", u32(g_presents), hr, g_mark_queue.size());
        for (auto& w : last) logf("CUELGUE:    %s", w.c_str());
        for (size_t n = 0; n < g_mark_queue.size() && n < 12; n++) logf("CUELGUE: -> %s", g_mark_queue[n].what.c_str());
        return 0;
    }
}
#define TRACE_DRAW(name) if (g_tracing) trace_draw(a0, a1, name, u32(a2), u32(a3), u32(a4))
#define CALL(name) u64 r = (SectionTime(g_original_stat), o_##name(PASS)); Use use(a0); Ctx* c = ctx(a0); (void)c

std::atomic<u64> g_all_draws;  // dibujos mandados desde el arranque (la telemetría los cuenta por fotograma)
static bool go(Ctx* c, u32 count, u32 instances, bool indexed) {  // último paso antes de mandar un dibujo
    if (g_opt.check) check_draw(c->d3d, count, instances, indexed);
    return !g_opt.no_draw;
}
HOOK(Ctx_Draw) { CALL(Ctx_Draw); TRACE_DRAW("Draw"); if (ready(c, a1) && go(c, u32(a2), 1, false)) c->d3d->Draw(u32(a2), u32(a3)), mark(c, "Draw", *PTR(const GuestState, a1), u32(a2), 1); return r; }
HOOK(Ctx_DrawIndexed) { CALL(Ctx_DrawIndexed); TRACE_DRAW("DrawIndexed"); if (ready(c, a1) && go(c, u32(a2), 1, true)) c->d3d->DrawIndexed(u32(a2), u32(a3), i32(a4)), mark(c, "DrawIndexed", *PTR(const GuestState, a1), u32(a2), 1); return r; }
HOOK(Ctx_DrawInstanced) { CALL(Ctx_DrawInstanced); TRACE_DRAW("DrawInstanced"); if (ready(c, a1) && go(c, u32(a2), u32(a3), false)) c->d3d->DrawInstanced(u32(a2), u32(a3), u32(a4), u32(a5)), mark(c, "DrawInstanced", *PTR(const GuestState, a1), u32(a2), u32(a3)); return r; }
// Salida a búfer (#22). BB guarda aquí los desplazamientos en el contexto (+0x2920) y el que llama deja el búfer en el estado
// (+0x220); DS3 PC pasa los dos tal cual a SOSetTargets de D3D11 (0x141920c30). Se ponen en el próximo dibujo, con el estado.
HOOK(Ctx_SOSetTargets) {
    CALL(Ctx_SOSetTargets);
    const u32* offsets = PTR(const u32, a4);
    for (u32 i = 0; i < 4; i++) c->so_offsets[i] = offsets && i < u32(a2) ? offsets[i] : 0;
    c->so_fresh = true;
    static std::once_flag once;
    std::call_once(once, [&] { logf("GPU: el juego usa la salida a búfer (SOSetTargets, %u búferes)", u32(a2)); });
    return r;
}
// Dibuja lo escrito en un búfer de salida (lo reproduce una lista de órdenes, 0x8026ab7a0; en DS3 PC, 0x1419293c0).
HOOK(Ctx_DrawAuto) {
    CALL(Ctx_DrawAuto);
    TRACE_DRAW("DrawAuto");
    static std::once_flag once;
    std::call_once(once, [] { logf("GPU: el juego dibuja lo escrito en un búfer de salida (DrawAuto)"); });
    if (ready(c, a1) && go(c, 0, 1, false)) c->d3d->DrawAuto(), mark(c, "DrawAuto", *PTR(const GuestState, a1), 0, 1);
    return r;
}
HOOK(Ctx_DrawIndexedInstanced) { CALL(Ctx_DrawIndexedInstanced); TRACE_DRAW("DrawIndexedInstanced"); if (ready(c, a1) && go(c, u32(a2), u32(a3), true)) c->d3d->DrawIndexedInstanced(u32(a2), u32(a3), u32(a4), i32(a5), 0), mark(c, "DrawIndexedInstanced", *PTR(const GuestState, a1), u32(a2), u32(a3)); return r; }
// Depuración (--counts): cada contador, en el orden en que se graban las órdenes. Se copia en la GPU y se lee en el informe.
constexpr u32 kCounts = 32768;
static ID3D11Buffer* g_counts;
static std::mutex g_counts_lock;
static std::vector<std::string> g_count_notes;
static void count(Ctx* c, const std::string& what, ID3D11UnorderedAccessView* v, ID3D11Buffer* from = nullptr, u32 at = 0) {
    if (!g_opt.counts || (!v && !from)) return;
    u32 n;
    {
        std::lock_guard lock(g_counts_lock);
        D3D11_BUFFER_DESC d{kCounts * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
        if (!g_counts) g_dev->CreateBuffer(&d, nullptr, &g_counts);
        if (!g_counts || (n = u32(g_count_notes.size())) >= kCounts) return;
        g_count_notes.push_back(std::to_string(g_presents) + " " + what);
    }
    D3D11_BOX box{at, 0, 0, at + 4, 1, 1};
    if (v) c->d3d->CopyStructureCount(g_counts, n * 4, v);
    else c->d3d->CopySubresourceRegion(g_counts, 0, n * 4, 0, 0, from, 0, &box);
}
static void count_report() {
    if (!g_counts) return;
    D3D11_BUFFER_DESC d{kCounts * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    static ID3D11Buffer* seen = nullptr;
    if (!seen) g_dev->CreateBuffer(&d, nullptr, &seen);
    D3D11_MAPPED_SUBRESOURCE m;
    if (!seen || (g_imm->CopyResource(seen, g_counts), FAILED(g_imm->Map(seen, 0, D3D11_MAP_READ, 0, &m)))) return;
    if (FILE* f = _wfopen((g_opt.out + L"\\counts.txt").c_str(), L"wb")) {
        std::lock_guard lock(g_counts_lock);
        for (size_t n = 0; n < g_count_notes.size(); n++) fprintf(f, "%s = %d\n", g_count_notes[n].c_str(), static_cast<i32*>(m.pData)[n]);
        fclose(f);
    }
    g_imm->Unmap(seen, 0);
}
// Argumentos indirectos. D3D11 no deja que un búfer estructurado los dé: se copian a uno que sí. Una cuenta de
// partículas con basura serían millones de grupos y la GPU colgada: esas peticiones se dejan en 0 y se cuentan.
static ID3D11Buffer *g_args, *g_bad_args;
static ID3D11UnorderedAccessView* g_args_views[2];
static ID3D11ComputeShader* g_check_args[2];  // despacho, dibujo
static void make_args() {
    static const char code[] =
        "RWBuffer<uint> a : register(u0); RWBuffer<uint> bad : register(u1);"
        "[numthreads(1, 1, 1)] void group() { if (a[0] > 65535 || a[1] > 65535 || a[2] > 65535) { bad[0]++; bad[2] = a[0]; a[0] = 0; } }"
        "[numthreads(1, 1, 1)] void draw() { if (a[0] > 1048576 || a[1] > 1048576) { bad[1]++; bad[3] = a[1]; a[1] = 0; } }";
    auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile"));
    u32 zero[8]{};
    D3D11_SUBRESOURCE_DATA init{zero, 0, 0};
    D3D11_BUFFER_DESC d{32, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0};
    D3D11_UNORDERED_ACCESS_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_UINT, v.ViewDimension = D3D11_UAV_DIMENSION_BUFFER, v.Buffer.NumElements = 8;
    g_dev->CreateBuffer(&d, &init, &g_args), d.MiscFlags = 0, g_dev->CreateBuffer(&d, &init, &g_bad_args);
    HRESULT hr = g_dev->CreateUnorderedAccessView(g_args, &v, &g_args_views[0]), hr2 = g_dev->CreateUnorderedAccessView(g_bad_args, &v, &g_args_views[1]);
    for (u32 i = 0; i < 2; i++) {
        ID3DBlob* b = nullptr;
        if (compile && SUCCEEDED(compile(code, sizeof code - 1, "", nullptr, nullptr, i ? "draw" : "group", "cs_5_0", 0, 0, &b, nullptr))) g_dev->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_check_args[i]);
    }
    if (FAILED(hr) || FAILED(hr2) || !g_check_args[0] || !g_check_args[1]) logf("D3D: sin filtro de argumentos indirectos (%08lx %08lx)", hr, hr2);
}
static ID3D11Buffer* arguments(Ctx* c, Twin* t, u32& offset, u32 size) {
    ID3D11Buffer* b = buffer(t);
    if (!b) return b;
    D3D11_BOX box{offset, 0, 0, offset + size, 1, 1};
    c->d3d->CopySubresourceRegion(g_args, 0, 0, 0, 0, b, 0, &box);
    if (g_opt.counts) count(c, "indirecto", nullptr, b, offset);
    ID3D11UnorderedAccessView* none[2]{};
    c->d3d->CSSetShader(g_check_args[size != 12], nullptr, 0);
    c->d3d->CSSetUnorderedAccessViews(0, 2, g_args_views, nullptr);
    c->d3d->Dispatch(1, 1, 1);
    c->d3d->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    c->valid[1] = false;  // el shader de cómputo del juego se vuelve a poner
    offset = 0;
    return g_args;
}
HOOK(Ctx_DrawInstancedIndirect) {
    CALL(Ctx_DrawInstancedIndirect);
    TRACE_DRAW("DrawInstancedIndirect");
    u32 at = u32(a3);
    flush_maps(c);
    ID3D11Buffer* b = arguments(c, twin(a2), at, 16);
    if (b && ready(c, a1) && go(c, 0, 0, false)) c->d3d->DrawInstancedIndirect(b, at), mark(c, "DrawInstancedIndirect", *PTR(const GuestState, a1), 0, 0);
    return r;
}
// Dispatch y las limpiezas están incrustados en varios sitios del motor: se enganchan sus funciones internas.
static thread_local UINT t_counters[8];  // valor inicial de los contadores, o ~0
template <class Go> static void dispatch(u64 a0, u64 st, Go send) {
    Use use(a0);
    Ctx* c = ctx(a0);
    const GuestState& w = *PTR(const GuestState, st);
    bool all = begin(c, true);
    ID3D11RenderTargetView* none[8] = {};
    c->d3d->OMSetRenderTargets(8, none, nullptr);
    memset(c->now.rtvs, 0xEE, sizeof c->now.rtvs + 8);  // obliga a ponerlos en el próximo dibujo
    memset(c->now.vbs, 0xEE, sizeof c->now.vbs), c->now.ib = ~0ull;  // D3D11 los suelta si el cómputo escribe en ellos
    bool ok = bind_CS(c, w.cs, all, true) && w.cs.shader;
    const u64* uavs = reinterpret_cast<const u64*>(&w.cs + 1);
    ID3D11UnorderedAccessView* v[8];
    UINT keep[8];
    for (u32 i = 0; i < 8; i++) v[i] = view<ID3D11UnorderedAccessView>(uavs[i]), keep[i] = ~0u;
    c->d3d->CSSetUnorderedAccessViews(0, 8, v, t_counters);
    auto counts = [&](const char* when) {
        for (u32 i = 0; i < 8; i++) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
            if (v[i]) v[i]->GetDesc(&d);
            if (v[i] && counted(d)) count(c, std::string(when) + shader_key(w.cs.shader).substr(0, 16) + " u" + std::to_string(i) + " " + shown(uavs[i]) + " vista " + std::to_string(uavs[i] & 0xFFFFFF) + " inicial " + std::to_string(i32(t_counters[i])), v[i]);
        }
    };
    if (g_opt.counts) counts("antes ");
    if (g_tracing) {
        std::string in, out;
        for (u32 i = 0; i < 64; i++) if (w.cs.srvs[i]) in += std::to_string(i) + "=" + shown(w.cs.srvs[i]) + " ";
        for (u32 i = 0; i < 8; i++) if (uavs[i]) out += std::to_string(i) + "=" + shown(uavs[i]) + " ";
        trace(a0, "Dispatch cs %s lee %s| escribe %s", shader_key(w.cs.shader).c_str(), in.c_str(), out.c_str());
    }
    mark(c, "=antes del despacho", w, 0, 0);
    if (ok && g_opt.check) check_dispatch(c->d3d, 0, 0, 0);
    if (ok && g_opt.no_draw) c->draws++;
    else if (ok) send(c->d3d), c->draws++, mark(c, "Dispatch", w, 0, 0);
    else c->skipped++;
    if (g_opt.counts) counts("después ");
    ID3D11UnorderedAccessView* off[8] = {};
    c->d3d->CSSetUnorderedAccessViews(0, 8, off, keep);
}
static thread_local u64 t_dispatch_ctx, t_dispatch_state;
static Fn o_prepare_dispatch, o_gnm_dispatch;
static GUEST u64 h_prepare_dispatch(ARGS) {  // (ctx + 0x50, ctx, estado)
    t_dispatch_ctx = a1, t_dispatch_state = a2;
    // El contador solo se inicia si el UAV se ha puesto desde el último despacho (bits 36 a 43).
    u64 dirty = *PTR(const u64, a1 + 0x1FB8) >> 36;
    for (u32 i = 0; i < 8; i++) t_counters[i] = dirty >> i & 1 ? PTR(const u32, a1 + 0x1FD0)[i] : ~0u;
    return o_prepare_dispatch(PASS);
}
static Fn o_gx_dispatch_indirect;
static GUEST u64 h_gx_dispatch_indirect(ARGS) {  // (GX, búfer, desplazamiento)
    u64 r = o_gx_dispatch_indirect(PASS), c = std::exchange(t_dispatch_ctx, 0);
    if (!c) return r;
    Use use(c);
    flush_maps(ctx(c));
    u32 at = u32(a2);
    ID3D11Buffer* b = arguments(ctx(c), twin(a1), at, 12);
    if (b) dispatch(c, t_dispatch_state, [&](ID3D11DeviceContext* d) { d->DispatchIndirect(b, at); });
    else complain("DispatchIndirect sin búfer");
    return r;
}
static GUEST u64 h_gnm_dispatch(ARGS) {  // (búfer de órdenes, x, y, z); las copias internas no pasan por la preparación
    u64 r = o_gnm_dispatch(PASS), c = std::exchange(t_dispatch_ctx, 0);
    if (c && c + 0x10 == a0) dispatch(c, t_dispatch_state, [&](ID3D11DeviceContext* d) { d->Dispatch(u32(a1), u32(a2), u32(a3)); });
    return r;
}
HOOK(Ctx_DrawIndexedInstancedIndirect) {
    CALL(Ctx_DrawIndexedInstancedIndirect);
    TRACE_DRAW("DrawIndexedInstancedIndirect");
    u32 at = u32(a3);
    flush_maps(c);
    ID3D11Buffer* b = arguments(c, twin(a2), at, 20);
    if (b && ready(c, a1) && go(c, 0, 0, true)) c->d3d->DrawIndexedInstancedIndirect(b, at), mark(c, "DrawIndexedInstancedIndirect", *PTR(const GuestState, a1), 0, 0);
    return r;
}
HOOK(Ctx_ClearState) { CALL(Ctx_ClearState); return r; }
static Fn o_clear_color;
static GUEST u64 h_clear_color(ARGS) {  // (contexto, vista + 0x10, recurso + 0x18, color)
    u64 r = o_clear_color(PASS);
    const float* color = PTR(const float, a3);
    TRACE("ClearRTV %s %g %g %g %g", shown(a1 - 0x10).c_str(), color[0], color[1], color[2], color[3]);
    Use use(a0);
    if (auto* v = view<ID3D11RenderTargetView>(a1 - 0x10)) ctx(a0)->d3d->ClearRenderTargetView(v, color);
    return r;
}
static GUEST void (*o_clear_depth)(u64, u64, u64, u32, float, u32);
static GUEST void h_clear_depth(u64 a0, u64 view10, u64 res18, u32 stencil, float depth, u32 flags) {
    o_clear_depth(a0, view10, res18, stencil, depth, flags);
    TRACE("ClearDSV %s flags %u z %g s %u", shown(view10 - 0x10).c_str(), flags & 0xFF, depth, stencil);
    Use use(a0);
    Ctx* c = ctx(a0);
    if (auto* v = view<ID3D11DepthStencilView>(view10 - 0x10)) {
        c->d3d->ClearDepthStencilView(v, flags & 3, depth, u8(stencil));
        if (flags & D3D11_CLEAR_DEPTH) {
            c->fog_fresh.clear();
            if (Twin* dv = twin(view10 - 0x10); dv && dv->kind == Kind::View)
                if (Twin* dt = twin(dv->of); dt && dt->kind == Kind::Texture &&
                    std::find(c->fog_cleared.begin(), c->fog_cleared.end(), dt->serial) == c->fog_cleared.end())
                    c->fog_cleared.push_back(dt->serial);
        }
    }
}
HOOK(Ctx_CopyStructureCount) {  // destino, desplazamiento, vista
    CALL(Ctx_CopyStructureCount);
    TRACE("CopyStructureCount %s+%u <- %s", shown(a2).c_str(), u32(a3), shown(a4).c_str());
    ID3D11Buffer* b = buffer(twin(a2));
    if (auto* v = view<ID3D11UnorderedAccessView>(a4); v && b) c->d3d->CopyStructureCount(b, u32(a3), v), mark(c, ("=CopyStructureCount " + shown(a2)).c_str(), c->now, 0, 0);
    return r;
}
HOOK(Ctx_CopyResource) {
    CALL(Ctx_CopyResource);
    TRACE("CopyResource %s <- %s", shown(a2).c_str(), shown(a3).c_str());
    flush_maps(c);
    ID3D11Resource *d = resource(a2), *s = resource(a3);
    if (d && s && g_opt.check) check_copy(d, s);
    if (d && s) c->d3d->CopyResource(d, s), mark(c, ("=CopyResource " + shown(a2)).c_str(), c->now, 0, 0);
    if (Twin* dt = d && s ? twin(a2) : nullptr; dt && dt->kind == Kind::Texture) {
        std::erase(c->fog_cleared, dt->serial);
        if (Twin* st = g_opt.fog_depth ? twin(a3) : nullptr; st && st->kind == Kind::Texture && st->tex.BindFlags & D3D11_BIND_DEPTH_STENCIL)
            dt->fog_of = st->serial, g_have_depth_copies = true;  // rodeo del #54: la profundidad que lee la niebla
    }
    return r;
}
HOOK(Ctx_CopySubresourceRegion) {  // destino, sub, x, y | z, origen, sub, caja
    CALL(Ctx_CopySubresourceRegion);
    TRACE("CopyRegion %s:%u <- %s:%u", shown(a2).c_str(), u32(a3), shown(a7).c_str(), u32(a8));
    flush_maps(c);
    ID3D11Resource *d = resource(a2), *s = resource(a7);
    if (!d || !s) return r;
    u32 x = u32(a4), y = u32(a5);
    Twin *dt = twin(a2), *st = twin(a7);
    if (a9 && dt->kind == Kind::Texture && st->kind == Kind::Texture) {  // D3D11 no recorta: un rectángulo que se sale cuelga la GPU
        D3D11_BOX b = *PTR(D3D11_BOX, a9);
        auto mip = [](u32 size, u32 sub, u32 levels) { return std::max(size >> (levels ? sub % levels : 0), 1u); };
        auto clip = [](u32& from, u32& to, u32 at, u32 src, u32 dst) {
            i64 lo = std::max<i32>(i32(from), 0), hi = std::min<i64>(i32(to), src);
            if (lo != i32(from)) return false;  // el origen fuera por la izquierda movería también el destino
            hi = std::min<i64>(hi, lo + i64(dst) - i64(at));
            return from = u32(lo), to = u32(std::max(lo, hi)), hi > lo;
        };
        D3D11_BOX was = b;
        bool ok = clip(b.left, b.right, x, mip(st->tex.Width, u32(a8), st->tex.MipLevels), mip(dt->tex.Width, u32(a3), dt->tex.MipLevels)) &&
                  clip(b.top, b.bottom, y, mip(st->tex.Height, u32(a8), st->tex.MipLevels), mip(dt->tex.Height, u32(a3), dt->tex.MipLevels));
        if (!ok || memcmp(&was, &b, sizeof b)) complain("copia de textura fuera de rango, %s", ok ? "recortada" : "descartada");
        if (ok) c->d3d->CopySubresourceRegion(d, u32(a3), x, y, u32(a6), s, u32(a8), &b), mark(c, ("=CopyBox " + shown(a2)).c_str(), c->now, 0, 0);
        return r;
    }
    c->d3d->CopySubresourceRegion(d, u32(a3), x, y, u32(a6), s, u32(a8), PTR(D3D11_BOX, a9)), mark(c, ("=CopyRegion " + shown(a2)).c_str(), c->now, 0, 0);
    return r;
}
HOOK(Ctx_UpdateSubresource) {
    CALL(Ctx_UpdateSubresource);
    if (Twin* t = g_opt.no_reflect_sky && !a4 && a5 ? twin(a2) : nullptr; t && t->buf.ByteWidth == 864) {  // cbSceneParam, entero: su VC_ClipPlane (#54)
        std::array<float, 3> p;
        memcpy(p.data(), PTR(const u8, a5) + 49 * 16, sizeof p);
        c->planes[t] = p;
    }
    update(c, twin(a2), u32(a3), PTR(D3D11_BOX, a4), PTR(void, a5), u32(a6), u32(a7));
    return r;
}
HOOK(Ctx_ResolveSubresource) {
    CALL(Ctx_ResolveSubresource);
    TRACE("Resolve %s <- %s", shown(a2).c_str(), shown(a4).c_str());
    ID3D11Resource *d = resource(a2), *s = resource(a4);
    if (d && s) c->d3d->CopyResource(d, s);
    return r;
}
// Memoria dinámica. Map con descarte (3) pide sitio nuevo con 0x26D0D30; la cara y algún cuadrado lo piden ahí mismo, sin Map.
// Unmap no siempre se llama: lo escrito se sube antes del siguiente dibujo.
static thread_local bool t_ring, t_discard;  // dentro de h_ring, que ya sabe qué trozo es
static bool written(u64 ctx, u64 res, const u8* data) {
    Twin* t = twin(res);
    if (t_ring || !t || !data) return false;
    if (t->kind == Kind::Texture) return complain("textura mapeada en CPU: %s", shown(res).c_str()), false;
    if (t->kind != Kind::Buffer) return false;
    if (t->ring) return complain("anillo escrito sin su reparto"), false;
    Use use(ctx);
    for (Piece& p : use.c->written)
        if (p.t == t) return p.data = data, false;
    use.c->written.push_back({t, data, 0, t->buf.ByteWidth, false});
    return true;
}
static Fn o_rename, o_ring;
static GUEST u64 h_rename(ARGS) {  // (tabla, contexto + 0x10, salida, recurso + 0x18)
    u64 r = o_rename(PASS);
    if (!u32(r)) t_discard = true, written(a1 - 0x10, a3 - 0x18, *PTR(const u8*, a2));
    return r;
}
static GUEST u64 h_ring(ARGS) {  // (anillo, salida, contexto, tamaño): reparte un búfer grande en trozos
    Twin* t = twin(*PTR(u64, a0));
    if (t && !t->obj) t->ring = true;
    if (!t || !t->ring) return complain("anillo ya creado como búfer normal"), o_ring(PASS);
    t_ring = true, t_discard = false;
    u64 r = o_ring(PASS);
    t_ring = false;
    if (u32(r)) return r;
    u32 at = *PTR(u32, a0 + 0x14), to = std::min(at + u32(a3), t->buf.ByteWidth);
    Use use(a2);
    use.c->written.push_back({t, *PTR(const u8*, a1) - at, at, to, t_discard});
    return r;
}
HOOK(Ctx_Map) {  // recurso, sub, tipo (leer, escribir, las dos cosas, descartar, añadir), salida
    CALL(Ctx_Map);
    if (u32(r)) return r;
    if (u32(a4) == 0 || u32(a4) == 2) complain("el juego lee de la GPU: %s", shown(a2).c_str());
    if (u32(a4) >= 1 && u32(a4) <= 4) {
        bool fresh = written(a0, a2, *PTR(const u8*, a5));
        if (fresh && u32(a4) == 3) g_map3_rescued++;  // Map(WRITE_DISCARD) reutilizando búfer libre sin pasar por h_rename (#143)
    }
    return r;
}
static std::mutex g_query_lock;
HOOK(Ctx_FinishCommandList) {
    CALL(Ctx_FinishCommandList);
    TRACE("Finish -> %llx %llx r %llx", a2, a3, r);
    ID3D11CommandList* l = nullptr;
    if (c->d3d == g_imm) return complain("FinishCommandList en el contexto inmediato"), r;
    flush_maps(c);
    if (g_tracing && !g_opt.snap_ps.empty()) {  // --snap-ps: ¿escribe el juego los vértices después de mandar el dibujo?
        std::lock_guard lock(g_once_lock);
        for (GuestSnap& g : g_guest_snaps)
            if (g.ctx == c && g.later.empty()) g.later.assign(g.at, g.at + g.then.size());
    }
    HRESULT hr = c->d3d->FinishCommandList(FALSE, &l);
    if (FAILED(hr)) complain("FinishCommandList: %08lx", hr);
    c->valid[0] = c->valid[1] = false;
    c->planes.clear();  // cada lista vuelve a escribir sus constantes; así no queda ningún gemelo ya suelto
    c->ring_open.clear();
    c->fog_fresh.clear();
    c->fog_cleared.clear();
    if (!c->marks.empty()) {
        std::lock_guard lock(g_mark_lock);
        g_list_marks[l] = std::move(c->marks), c->marks.clear();
    }
    Twin* lt = put(a2, Kind::List, l, false);
    lt->counted = std::exchange(c->counted, 0);
    if (!c->queries.empty()) {
        std::lock_guard lock(g_query_lock);
        lt->queries = std::move(c->queries), c->queries.clear();
    }
    return r;
}
static void execute(Ctx* c, u64 list) {
    Twin* t = twin(list);
    if (g_tracing) trace(0, "Execute %llx %s", list, t && t->kind == Kind::List && t->obj ? "" : "NADA");
    if (t && t->kind == Kind::List && t->obj) {
        c->d3d->ExecuteCommandList(static_cast<ID3D11CommandList*>(t->obj), FALSE), c->valid[0] = c->valid[1] = false;
        if (t->counted) c->d3d == g_imm ? void(g_counted += t->counted) : void(c->counted += t->counted);
        std::vector<EndedQuery> qs;
        {
            std::lock_guard lock(g_query_lock);
            qs = t->queries;
        }
        if (!qs.empty()) {
            if (c->d3d == g_imm) {
                u32 now = g_presents.load(std::memory_order_relaxed) + 1;
                for (const EndedQuery& eq : qs)
                    if (Twin* qt = twin(eq.guest); qt && qt->serial == eq.serial) {
                        qt->ended.store(now, std::memory_order_release);
                        u64 cur = qt->submitted_gen.load(std::memory_order_relaxed);
                        while (cur < eq.gen && !qt->submitted_gen.compare_exchange_weak(cur, eq.gen, std::memory_order_release, std::memory_order_relaxed)) {}
                    }
            } else {
                c->queries.insert(c->queries.end(), qs.begin(), qs.end());
            }
        }
        std::lock_guard lock(g_mark_lock);
        if (auto it = g_list_marks.find(t->obj); it != g_list_marks.end()) {
            for (auto& k : it->second) c->marks.push_back(std::move(k));
            g_list_marks.erase(it);
        }
    }
    if (!c->marks.empty() && c->d3d == g_imm) {
        queue_marks(c);
    }
}
HOOK(Ctx_ExecuteCommandList) { CALL(Ctx_ExecuteCommandList); flush_maps(c), execute(c, a2); return r; }

// ---- Consultas de visibilidad (BB 1.09, 941f887a…). El motor dibuja la caja de cada grupo de objetos dentro de una
// (0x802285e10) y, con 10 píxeles o menos, no dibuja el grupo (0x802287920). Como en DS3 PC (CGDeviceContext::GetData,
// 0x141921a10), van a D3D11: GetData da 0 con la cuenta, o 10 si aún no está, y el motor pregunta otra vez al fotograma
// siguiente sin cambiar lo que ya decidió. Si D3D11 no puede contestar, la respuesta es «visible», como daba la cuenta
// que escribía gpu.cpp. Las demás clases se quedan con lo que lean las originales.
static constexpr u32 kOcclusion = 1;  // clase de consulta de CG2; no coincide con D3D11_QUERY a partir de la 5
static constexpr u32 kPatience = 8;   // fotogramas: después, «visible»
static constexpr u64 kVisible = 1 << 20;  // píxeles
static std::atomic<u32> g_answered, g_hidden, g_late, g_unsubmitted;
static Twin* occlusion(u64 p) {
    Twin* t = twin(p);
    return t && t->kind == Kind::Query && t->obj ? t : nullptr;
}
HOOK(Dev_CreateQuery) {  // salida, descripción (clase, opciones)
    u64 r = o_Dev_CreateQuery(PASS);
    if (u32(r)) return refused("Query", r);
    if (!a1 || !a2 || *PTR(u32, a2) != kOcclusion) return r;
    D3D11_QUERY_DESC d{D3D11_QUERY_OCCLUSION, 0};
    ID3D11Query* q = nullptr;
    if (HRESULT hr = g_dev->CreateQuery(&d, &q); FAILED(hr)) return complain("CreateQuery de visibilidad: %08lx", hr), r;
    put(*PTR(u64, a1), Kind::Query, q, true);
    return r;
}
// #143: entre que un grupo vuelve a verse y el motor se entera pasan unos fotogramas (pide, espera la respuesta y decide), y lo
// que había detrás de una esquina sale de golpe. Con el detalle a distancia subido, los grupos se dibujan aunque estén tapados:
// en el #4 se midió en un 3 a un 5 % más de dibujos. Las consultas de otros sitios (brillos) siguen contestando la cuenta.
static thread_local bool t_groups;
static Fn o_group_queries;
static GUEST u64 h_group_queries(ARGS) {
    t_groups = true;
    const u64 r = o_group_queries(PASS);
    t_groups = false;
    return r;
}
HOOK(Ctx_Begin) {  // estado, consulta
    CALL(Ctx_Begin);
    if (Twin* t = occlusion(a2)) {
        c->d3d->Begin(static_cast<ID3D11Query*>(t->obj)), t->sent = c->sent, t->lost = c->lost, t->group = t_groups;
        t->begun.store(g_presents.load(std::memory_order_relaxed) + 1, std::memory_order_release);
        t->query_gen.fetch_add(1, std::memory_order_acq_rel);
        TRACE("Begin consulta %llx", a2);
    }
    return r;
}
HOOK(Ctx_End) {
    CALL(Ctx_End);
    if (Twin* t = occlusion(a2)) {
        c->d3d->End(static_cast<ID3D11Query*>(t->obj));
        t->doubt = g_opt.no_draw || c->lost != t->lost || c->sent == t->sent;
        u64 gen = t->query_gen.load(std::memory_order_acquire);
        // #143: en un contexto diferido, Begin/End no pasan a g_imm hasta ExecuteCommandList; leer antes devolvía S_OK con la
        // cuenta vieja (a menudo 0 píxeles = tapado) y ocultaba consultas recién grabadas hasta la siguiente vuelta.
        if (c->d3d == g_imm || !g_opt.query_sync) {
            t->ended.store(g_presents.load(std::memory_order_relaxed) + 1, std::memory_order_release);
            t->submitted_gen.store(gen, std::memory_order_release);
        } else {
            c->queries.push_back({a2, t->serial, gen});
        }
        TRACE("End consulta %llx%s", a2, t->doubt ? " dudosa" : "");
    }
    return r;
}
HOOK(Ctx_GetData) {  // estado, consulta, salida, tamaño, vaciar
    u64 r = o_Ctx_GetData(PASS);
    Twin* t = occlusion(a2);
    if (!t) return r;
    auto visible = [&] {
        if (a3 && u32(a4) >= sizeof(u64)) *PTR(u64, a3) = kVisible;
        return u64(0);
    };
    if (t->doubt || g_opt.all_visible || (t->group && g_opt.detail > 1)) return visible();
    u64 qg = t->query_gen.load(std::memory_order_acquire);
    if (!qg) return visible();
    if (g_opt.query_sync && t->submitted_gen.load(std::memory_order_acquire) != qg) {
        u32 begun = t->begun.load(std::memory_order_acquire);
        if (begun && g_presents.load(std::memory_order_relaxed) + 1 - begun < kPatience) return g_unsubmitted++, 10;
        g_late++;
        return visible();
    }
    u32 ended = t->ended.load(std::memory_order_acquire);
    if (!ended) return visible();
    u64 n = 0;
    HRESULT hr;
    {
        std::lock_guard lock(g_imm_lock);
        hr = g_imm->GetData(static_cast<ID3D11Query*>(t->obj), &n, sizeof n, u8(a5) ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH);
    }
    if (hr == S_OK) {
        if (a3 && u32(a4) >= sizeof n) *PTR(u64, a3) = n;
        g_answered++, g_hidden += n <= 10;
        if (g_tracing) trace(0, "GetData consulta %llx: %llu píxeles", a2, n);
        return 0;
    }
    if (FAILED(hr)) complain("GetData de visibilidad: %08lx", hr);
    if (g_presents.load(std::memory_order_relaxed) + 1 - ended < kPatience) return 10;
    g_late++;
    return visible();
}
// ---- Gnm directo (#5, BB 1.09, 941f887a…): las 9 funciones de GX y del juego que escriben órdenes de Gnm sin pasar
// por un método de CG2, y la predicación de Gnm. Solo se cuentan: lo que dibujan ya lo cubre otro gancho.
static const struct { u64 rva; const char* name; } kDirect[] = {
    {0x1F60860, "menu_init"}, {0x1F5C1B0, "menu_frame"}, {0x1F62640, "menu_begin"}, {0x1F644E0, "menu_end"},  // HAL de Scaleform
    {0x21A2270, "dispatch"}, {0x21A2320, "dispatch_indirect"},                                               // CG2 por dentro
    {0x21D2DD0, "yebis_setup"}, {0x21D5F80, "yebis_filter"},                                                 // YEBIS
    {0x2250690, "mesh"}, {0x1077570, "gnm_predicate_on"}, {0x1077600, "gnm_predicate_off"},                 // predicación
};
static std::atomic<u32>* g_direct[std::size(kDirect)];
static u32 g_direct_last[std::size(kDirect)];
// 0x2250690 dibuja un grupo de mallas; con una consulta, en modo 3 la rodea con Begin/End y en modo 4 enciende la
// predicación con su resultado (SetPredication incrustado; en DS3 PC, CGDeviceContext::SetPredication 0x141921a70).
static std::atomic<u32> g_mesh_modes[3];  // otro, 3, 4
static GUEST void spy_mesh(u64, u64* regs) {
    const u64* p = PTR(const u64, regs[2]);
    i32 mode;
    u64 q;
    if (p[1]) mode = *PTR(const i32, p[1]), q = *PTR(const u64, p[1] + 0x1A0);
    else if ((mode = *PTR(const signed char, p[0] + 0x1A)) == 10) return;
    else q = *PTR(const u64, *PTR(const u64, p[0] + 0x68) + 0x78);
    if (q) g_mesh_modes[mode == 3 ? 1 : mode == 4 ? 2 : 0]++;
}
static void direct_install() {
    hook_spy(0x2250690, spy_mesh, 0);
    for (size_t i = 0; i < std::size(kDirect); i++) g_direct[i] = hook_count(kDirect[i].rva);
}
static void direct_report(double frames) {
    std::string line;
    char buf[96];
    for (size_t i = 0; i < std::size(kDirect); i++) {
        u32 now = g_direct[i]->load();
        if (now != g_direct_last[i]) snprintf(buf, sizeof buf, " %s:%.1f", kDirect[i].name, (now - g_direct_last[i]) / std::max(frames, 1.0)), line += buf;
        g_direct_last[i] = now;
    }
    u32 other = g_mesh_modes[0].exchange(0), query = g_mesh_modes[1].exchange(0), predicate = g_mesh_modes[2].exchange(0);
    logf("Gnm directo por fotograma:%s; mallas con consulta: %u en modo 3, %u en modo 4, %u en otro", line.empty() ? " nada" : line.c_str(), query, predicate, other);
}
HOOK(Ctx_ExecuteCommandLists) {
    CALL(Ctx_ExecuteCommandLists);
    flush_maps(c);
    for (u32 i = 0; a2 && i < u32(a3); i++) execute(c, PTR(u64, a2)[i]);
    return r;
}

// ---- Pantalla.
static std::vector<u8> bitmap(const D3D11_MAPPED_SUBRESOURCE& m, u32 width, u32 height) {
    std::vector<u8> bmp(54 + size_t(width) * height * 4);
    BITMAPFILEHEADER f{0x4D42, DWORD(bmp.size()), 0, 0, 54};
    BITMAPINFOHEADER i{40, LONG(width), -LONG(height), 1, 32, 0, 0, 0, 0, 0, 0};
    memcpy(bmp.data(), &f, 14), memcpy(bmp.data() + 14, &i, 40);
    for (u32 y = 0; y < height; y++) memcpy(&bmp[54 + size_t(y) * width * 4], static_cast<u8*>(m.pData) + size_t(y) * m.RowPitch, width * 4);
    return bmp;
}
static std::wstring out_path(const std::string& name) { return g_opt.out + L"\\" + std::wstring(name.begin(), name.end()); }
static void save_shot(ID3D11Texture2D* src, const char* name) {  // depuración: lee la GPU y escribe aquí mismo
    D3D11_TEXTURE2D_DESC d;
    src->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ, d.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &st))) return;
    g_imm->CopyResource(st, src);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_imm->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        std::vector<u8> bmp = bitmap(m, d.Width, d.Height);
        g_imm->Unmap(st, 0);
        if (FILE* o = _wfopen(out_path(std::string(name) + ".bmp").c_str(), L"wb")) fwrite(bmp.data(), 1, bmp.size(), o), fclose(o);
    }
    st->Release();
}
// Las capturas de las pruebas: la de cada orden de --live y una cada 300 fotogramas. Antes se leían y se escribían dentro
// del Present: la GPU se vaciaba y el BMP de 8 MB se escribía desde el hilo que presenta, unos 65 ms (#29). Ahora el
// Present solo copia a una textura de lectura; la lee un Present siguiente, cuando la GPU ya ha acabado, y otro hilo la
// escribe. Cada archivo se escribe con otro nombre y se renombra: aparece entero (pad.sh espera a live.bmp).
struct Shot { ID3D11Texture2D* st; std::string name, camera; };
static std::deque<Shot> g_unread;              // copiadas y sin leer, en orden; con g_imm_lock
static std::vector<ID3D11Texture2D*> g_spare;  // texturas de lectura para reutilizar; con g_imm_lock
enum class Out { Write, Recent, Marked };  // escribir; guardar entre las 10 últimas miniaturas; escribir esas miniaturas en la carpeta path
struct OutFile { std::wstring path; std::vector<u8> data; u32 shrink = 1; Out what = Out::Write; };
static std::vector<u8> shrunk(const std::vector<u8>& bmp, u32 k) {  // un BMP de 32 bits de arriba abajo, k veces más pequeño (media de k×k)
    const auto* i = reinterpret_cast<const BITMAPINFOHEADER*>(bmp.data() + 14);
    u32 w = u32(i->biWidth) / k, h = u32(-i->biHeight) / k, src_w = u32(i->biWidth);
    std::vector<u8> out(54 + size_t(w) * h * 4);
    BITMAPFILEHEADER f{0x4D42, DWORD(out.size()), 0, 0, 54};
    BITMAPINFOHEADER o{40, LONG(w), -LONG(h), 1, 32, 0, 0, 0, 0, 0, 0};
    memcpy(out.data(), &f, 14), memcpy(out.data() + 14, &o, 40);
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++)
            for (u32 c = 0; c < 4; c++) {
                u32 sum = 0;
                for (u32 dy = 0; dy < k; dy++)
                    for (u32 dx = 0; dx < k; dx++) sum += bmp[54 + (size_t(y * k + dy) * src_w + x * k + dx) * 4 + c];
                out[54 + (size_t(y) * w + x) * 4 + c] = u8(sum / (k * k));
            }
    return out;
}
static std::mutex g_files_lock;
static std::condition_variable g_files_cv;
static std::deque<OutFile> g_files;  // por escribir, en orden; con g_files_lock
static DWORD WINAPI file_writer(void*) {
    for (;;) {
        OutFile f;
        {
            std::unique_lock lock(g_files_lock);
            g_files_cv.wait(lock, [] { return !g_files.empty(); });
            f = std::move(g_files.front());
            g_files.pop_front();
        }
        if (f.shrink > 1) f.data = shrunk(f.data, f.shrink);
        static std::deque<OutFile> recent;  // las 10 últimas miniaturas (#58); solo este hilo
        if (f.what == Out::Recent) {
            recent.push_back(std::move(f));
            if (recent.size() > 10) recent.pop_front();
            continue;
        }
        auto write = [](const std::wstring& path, const std::vector<u8>& data) {
            std::wstring tmp = path + L".tmp";
            FILE* o = _wfopen(tmp.c_str(), L"wb");
            if (!o) return;
            bool ok = fwrite(data.data(), 1, data.size(), o) == data.size();
            if (fclose(o) == 0 && ok) MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        };
        if (f.what == Out::Marked) for (const OutFile& r : recent) write(f.path + L"\\" + r.path, r.data);
        else write(f.path, f.data);
    }
}
static void write_later(std::wstring path, std::vector<u8> data, u32 shrink = 1, Out what = Out::Write) {
    static bool started = (CloseHandle(CreateThread(nullptr, 0, file_writer, nullptr, 0, nullptr)), true);
    (void)started;
    std::lock_guard lock(g_files_lock);
    g_files.push_back({std::move(path), std::move(data), shrink, what});
    g_files_cv.notify_one();
}
static void shot_later(ID3D11Texture2D* src, std::string name, bool camera) {  // con g_imm_lock
    D3D11_TEXTURE2D_DESC d, s;
    src->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ, d.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    for (size_t i = 0; i < g_spare.size(); i++)
        if (g_spare[i]->GetDesc(&s), s.Width == d.Width && s.Height == d.Height && s.Format == d.Format) {
            st = g_spare[i], g_spare.erase(g_spare.begin() + ptrdiff_t(i));
            break;
        }
    if (!st && FAILED(g_dev->CreateTexture2D(&d, nullptr, &st))) return;
    g_imm->CopyResource(st, src);
    g_unread.push_back({st, std::move(name), camera ? camera_text() : ""});
}
static void read_shots() {  // con g_imm_lock, en cada Present: las copias que la GPU ya ha hecho, al hilo que escribe
    while (!g_unread.empty()) {
        Shot& k = g_unread.front();
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr = g_imm->Map(k.st, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return;  // las siguientes, tampoco: van detrás
        if (SUCCEEDED(hr)) {
            D3D11_TEXTURE2D_DESC d;
            k.st->GetDesc(&d);
            std::vector<u8> bmp = bitmap(m, d.Width, d.Height);
            g_imm->Unmap(k.st, 0);
            if (k.name.starts_with("slow")) {  // --hitches: negro o casi, pantalla de carga o fundido
                u64 sum = 0, n = 0;
                for (size_t i = 54; i + 3 < bmp.size(); i += 4 * 61) sum += bmp[i] + bmp[i + 1] + bmp[i + 2], n += 3;
                logf("tirón %s: brillo medio %llu de 255", k.name.c_str() + 5, n ? sum / n : 0);
            }
            if (!k.camera.empty()) write_later(out_path("camera.txt"), std::vector<u8>(k.camera.begin(), k.camera.end()));  // antes que la imagen
            if (k.name.starts_with("timeline")) write_later(out_path(k.name + ".bmp"), std::move(bmp), 8);  // --hitches: la tira, a 240x135
            else if (k.name.starts_with("burst")) write_later(out_path(k.name + ".bmp"), std::move(bmp), u32(std::max(1, g_opt.burst_shrink)));  // pad.sh … burst: a 480x270 (--burst-shrink)
            else if (k.name.starts_with("recent:")) write_later(widen(k.name.substr(7) + ".bmp"), std::move(bmp), 8, Out::Recent);  // #58: a 240x135
            else write_later(out_path(k.name + ".bmp"), std::move(bmp));
        } else {
            complain("captura: Map %08lx", hr);
        }
        if (g_spare.size() < 2) g_spare.push_back(k.st);
        else k.st->Release();
        g_unread.pop_front();
    }
}
// Depuración: valores de un destino flotante (máximo, media, NaN, infinitos y negativos).
static float small_float(u32 v, int mant) {
    u32 e = v >> mant & 31, m = v & ((1u << mant) - 1);
    if (e == 31) return m ? NAN : INFINITY;
    return e ? ldexpf(1 + m / float(1 << mant), int(e) - 15) : ldexpf(m / float(1 << mant), -14);
}
std::string float_stats(ID3D11Resource* res, DXGI_FORMAT f) {
    ID3D11Texture2D *tex = nullptr, *st = nullptr;
    if (FAILED(res->QueryInterface(IID_PPV_ARGS(&tex)))) return "";
    D3D11_TEXTURE2D_DESC d;
    tex->GetDesc(&d);
    tex->Release();
    d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ, d.MiscFlags = 0;
    if (d.SampleDesc.Count != 1 || FAILED(g_dev->CreateTexture2D(&d, nullptr, &st))) return "";
    g_imm->CopyResource(st, res);
    D3D11_MAPPED_SUBRESOURCE m;
    double sum = 0;
    float most = 0;
    u32 nan = 0, inf = 0, neg = 0, n = 0;
    auto add = [&](float v) { n++; if (std::isnan(v)) nan++; else if (std::isinf(v)) inf++; else { if (v < 0) neg++; most = std::max(most, v), sum += v; } };
    if (SUCCEEDED(g_imm->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        for (u32 y = 0; y < d.Height; y++)
            for (u32 x = 0; x < d.Width; x++) {
                const u8* row = static_cast<u8*>(m.pData) + size_t(y) * m.RowPitch;
                if (f == DXGI_FORMAT_R16G16B16A16_FLOAT || f == DXGI_FORMAT_R16G16B16A16_TYPELESS) for (int c = 0; c < 4; c++) { u16 h = reinterpret_cast<const u16*>(row)[x * 4 + c]; add(h & 0x8000 ? -small_float(h & 0x7FFF, 10) : small_float(h, 10)); }
                else if (f == DXGI_FORMAT_R11G11B10_FLOAT) { u32 v = reinterpret_cast<const u32*>(row)[x]; add(small_float(v & 0x7FF, 6)), add(small_float(v >> 11 & 0x7FF, 6)), add(small_float(v >> 22, 5)); }
                else if (f == DXGI_FORMAT_R32_FLOAT || f == DXGI_FORMAT_R32_TYPELESS) add(reinterpret_cast<const float*>(row)[x]);
                else if (f == DXGI_FORMAT_R32G32B32A32_FLOAT) for (int c = 0; c < 3; c++) add(reinterpret_cast<const float*>(row)[x * 4 + c]);
                else if ((f >= 27 && f <= 32) || (f >= 87 && f <= 93)) for (int c = 0; c < 4; c++) add(row[x * 4 + c] / 255.f);
                else if (f == DXGI_FORMAT_R16_FLOAT) { u16 h = reinterpret_cast<const u16*>(row)[x]; add(h & 0x8000 ? -small_float(h & 0x7FFF, 10) : small_float(h, 10)); }
            }
        g_imm->Unmap(st, 0);
    }
    st->Release();
    char b[160];
    snprintf(b, sizeof b, "máx %g media %g nan %u inf %u neg %u de %u", most, n ? sum / n : 0, nan, inf, neg, n);
    return n ? b : "";
}
// Depuración: cada destino de dibujo, reducido, a out/rt/.
static void dump_constants() {
    std::lock_guard lock(g_once_lock);
    for (auto& [name, b] : g_ps_constants) {
        D3D11_BUFFER_DESC d;
        b->GetDesc(&d);
        u32 n = std::min(d.ByteWidth, 256u);
        d.Usage = D3D11_USAGE_STAGING, d.BindFlags = d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Buffer* st = nullptr;
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(g_dev->CreateBuffer(&d, nullptr, &st))) continue;
        g_imm->CopyResource(st, b);
        std::string text;
        if (SUCCEEDED(g_imm->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            char f[32];
            for (u32 i = 0; i < n / 4; i++) snprintf(f, sizeof f, i % 4 ? " %g" : " | %g", static_cast<float*>(m.pData)[i]), text += f;
            g_imm->Unmap(st, 0);
        }
        st->Release();
        trace(0, "CONSTANTES ps %s (%u)%s", name.c_str(), d.ByteWidth, text.c_str());
    }
    g_ps_constants.clear();
    for (auto& [name, st] : g_ps_snaps) {  // --snap-ps
        D3D11_BUFFER_DESC d;
        D3D11_MAPPED_SUBRESOURCE m;
        st->GetDesc(&d);
        std::string text;
        if (SUCCEEDED(g_imm->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            char f[32];
            for (u32 i = 0; i < std::min(d.ByteWidth, 1024u) / 4; i++) snprintf(f, sizeof f, i % 4 ? " %g" : " | %g", static_cast<float*>(m.pData)[i]), text += f;
            g_imm->Unmap(st, 0);
        }
        st->Release();
        trace(0, "INSTANTE ps #%s (%u)%s", name.c_str(), d.ByteWidth, text.c_str());
    }
    g_ps_snaps.clear();
    for (GuestSnap& g : g_guest_snaps) {  // el mismo trozo en la memoria del juego: lo que valía al dibujar y al cerrar la lista
        u32 moved = 0;
        for (size_t i = 0; i + 4 <= g.later.size(); i += 4) moved += memcmp(&g.then[i], &g.later[i], 4) != 0;
        std::string text;
        char f[32];
        for (size_t i = 0; i + 4 <= g.then.size(); i += 4) {
            float v;
            memcpy(&v, &g.then[i], 4);
            snprintf(f, sizeof f, i % 16 ? " %g" : " | %g", v), text += f;
        }
        trace(0, "JUEGO vb #%s: al cerrar la lista, %s%s", g.name.c_str(), g.later.empty() ? "sin cerrar" : (std::to_string(moved) + " números distintos").c_str(), text.c_str());
    }
    g_guest_snaps.clear();
}
static void dump_targets() {
    dump_constants();
    static const char code[] =
        "Texture2D<float4> t : register(t0); SamplerState s : register(s0);"
        "float4 vs(uint i : SV_VertexID, out float2 u : U) : SV_Position { u = float2(i & 1, i >> 1) * 2; return float4(u * float2(2, -2) + float2(-1, 1), 0, 1); }"
        "float4 ps(float4 p : SV_Position, float2 u : U) : SV_Target { float4 c = t.SampleLevel(s, u, 0); return float4(saturate(abs(c.rgb)), 1); }"
        // profundidad exacta en 24 bits: R, G y B de más a menos peso
        "float4 pz(float4 p : SV_Position, float2 u : U) : SV_Target { uint v = (uint)(saturate(t.SampleLevel(s, u, 0).r) * 16777215.0 + 0.5); return float4(v >> 16, (v >> 8) & 255, v & 255, 255) / 255.0; }";
    auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile"));
    ID3DBlob *v = nullptr, *p = nullptr, *z = nullptr;
    if (!compile || FAILED(compile(code, sizeof code - 1, "", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, nullptr)) || FAILED(compile(code, sizeof code - 1, "", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, nullptr)) ||
        FAILED(compile(code, sizeof code - 1, "", nullptr, nullptr, "pz", "ps_5_0", 0, 0, &z, nullptr))) return;
    ID3D11VertexShader* vs; ID3D11PixelShader *ps, *pz; ID3D11DeviceContext* d; ID3D11SamplerState* smp;
    g_dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs);
    g_dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps);
    g_dev->CreatePixelShader(z->GetBufferPointer(), z->GetBufferSize(), nullptr, &pz);
    D3D11_SAMPLER_DESC sd{D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {}, 0, 100};
    g_dev->CreateSamplerState(&sd, &smp);
    CreateDirectoryW((g_opt.out + L"\\rt").c_str(), nullptr);
    std::wstring rt = g_opt.out + L"\\rt\\";  // los de un volcado anterior, fuera: cada volcado deja solo los suyos
    WIN32_FIND_DATAW old;
    if (HANDLE h = FindFirstFileW((rt + L"*.bmp").c_str(), &old); h != INVALID_HANDLE_VALUE) {
        do DeleteFileW((rt + old.cFileName).c_str());
        while (FindNextFileW(h, &old));
        FindClose(h);
    }
    std::vector<std::pair<u64, Twin*>> all;  // copia: dentro se vuelve a pedir el cerrojo
    {
        std::shared_lock lock(g_twins_lock);
        all.assign(g_twins.begin(), g_twins.end());
        std::erase_if(all, [](auto& e) { return !e.second; });
    }
    int n = 0;
    for (auto& [guest, t] : all) {
        if (t->kind != Kind::Texture || t->foreign || !t->obj || !(t->tex.BindFlags & 0x60) || t->tex.Width < 480 || t->tex.ArraySize != 1) continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.Format = t->tex.BindFlags & 0x40 ? depth_view(t->tex.Format, true) : t->tex.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM : t->tex.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : t->tex.Format;
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, vd.Texture2D.MipLevels = 1;
        ID3D11ShaderResourceView* srv = nullptr;
        if (FAILED(g_dev->CreateShaderResourceView(static_cast<ID3D11Resource*>(t->obj), &vd, &srv))) continue;
        char name[96];
        snprintf(name, sizeof name, "rt\\%02d_f%u_%ux%u_%llx", n++, t->tex.Format, t->tex.Width, t->tex.Height, guest);
        for (ID3D11PixelShader* use : {ps, t->tex.BindFlags & 0x40 ? pz : nullptr}) {  // las profundidades, también en 24 bits («_z»)
            if (!use) continue;
            D3D11_TEXTURE2D_DESC td{480, 270, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
            ID3D11Texture2D* out; ID3D11RenderTargetView* rtv; ID3D11CommandList* list;
            g_dev->CreateTexture2D(&td, nullptr, &out), g_dev->CreateRenderTargetView(out, nullptr, &rtv), g_dev->CreateDeferredContext(0, &d);
            D3D11_VIEWPORT vp{0, 0, 480, 270, 0, 1};
            d->OMSetRenderTargets(1, &rtv, nullptr), d->RSSetViewports(1, &vp), d->VSSetShader(vs, nullptr, 0), d->PSSetShader(use, nullptr, 0);
            d->PSSetShaderResources(0, 1, &srv), d->PSSetSamplers(0, 1, &smp), d->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST), d->Draw(3, 0);
            d->FinishCommandList(FALSE, &list), g_imm->ExecuteCommandList(list, TRUE);
            save_shot(out, use == pz ? (std::string(name) + "_z").c_str() : name);
            list->Release(), d->Release(), rtv->Release(), out->Release();
        }
        if (std::string st = float_stats(static_cast<ID3D11Resource*>(t->obj), t->tex.Format); !st.empty()) trace(0, "VALORES %s %s", shown(guest).c_str(), st.c_str());
        srv->Release();
    }
    logf("D3D: %d destinos guardados en out/rt", n);
}
// --flip-mode: el modo del flipper (SprjFlipper, singleton en 0x8055404F8 en 1.09, 941f887a…5ae7), como si viniera de la
// clave Game.FlipMode que lee al crearse (0x802034520): +0x8 y +0xc. Cada fotograma, 0x802034770 saca de él el intervalo de
// volcado y el tiempo por fotograma: el 2 es cada vblank y 1/60; sin la clave, el 4 y el 3, a 1/30 (#18).
static void apply_flip_mode() {
    static int told;
    static bool touched;
    static i32 orig[2];
    u64 flipper = *PTR(u64, module_by_id(1)->base + 0x55404F8);
    if (!flipper) return;
    i32* mode = PTR(i32, flipper + 0x8);
    if (g_opt.flip_mode < 0) {  // los del juego otra vez (el menú, de 60 a 30)
        if (touched) mode[0] = orig[0], mode[1] = orig[1], touched = false, logf("flipper: vuelven los modos del juego, %d y %d", orig[0], orig[1]);
        return;
    }
    if (mode[0] == g_opt.flip_mode && mode[1] == g_opt.flip_mode) return;
    if (!touched) orig[0] = mode[0], orig[1] = mode[1], touched = true;
    if (told++ < 5) logf("flipper: modo %d y %d; se pone el %d", mode[0], mode[1], g_opt.flip_mode);
    mode[0] = mode[1] = g_opt.flip_mode;
}
// El tiempo de cada fotograma que reciben las tareas del juego (#18). BB 1.09 se lo pasa fijo, 1/30, desde 0x802018d20
// (0x802018e36) a 0x8020512a0, en +8 del paquete. DS3 PC (ef5e07c5…498c) pasa en ese sitio (0x140ed8f1e) la media de los
// últimos fotogramas que mide su flipper (+0x268, 0x140eee02c). BB también los mide (+0x264, en 0x802034770) y no los usa.
// A 60 fps se hace como DS3 PC: la media de los 4 últimos, entre 1/60 y 1/30. A 30, nada cambia.
static Fn o_task_run;
static GUEST u64 h_task_run(ARGS) {
    if (g_opt.flip_mode == 2 && a1 && *PTR(float, a1 + 8) == 1.0f / 30) {
        static float last[4] = {1.0f / 60, 1.0f / 60, 1.0f / 60, 1.0f / 60};
        static u32 at, told;
        if (u64 flipper = *PTR(u64, module_by_id(1)->base + 0x55404F8)) last[at++ % 4] = *PTR(float, flipper + 0x264);
        float dt = std::clamp((last[0] + last[1] + last[2] + last[3]) / 4, 1.0f / 60, 1.0f / 30);
        if (told++ < 3) logf("tareas: tiempo por fotograma %.2f ms en lugar de 33,33", dt * 1000);
        *PTR(float, a1 + 8) = dt;
    }
    if (a1) {  // cuánto tiempo de juego se reparte por segundo real, a 30 y a 60
        static u32 calls; static double game; static auto t0 = std::chrono::steady_clock::now();
        game += *PTR(float, a1 + 8);
        if (++calls == 1800) {
            auto t1 = std::chrono::steady_clock::now();
            logf("tareas: %u fotogramas, %.2f s de juego en %.2f s", calls, game, std::chrono::duration<double>(t1 - t0).count());
            calls = 0, game = 0, t0 = t1;
        }
    }
    chr_trace_tick(a1 ? *PTR(float, a1 + 8) : 1.0f / 30, g_presents.load() + 1);
    debug_tick(a1 ? *PTR(float, a1 + 8) : 1.0f / 30);
    return o_task_run(PASS);
}
// #46: la cámara sigue al personaje suavizando su posición con un factor por fotograma, k (0x80143ba97), que a su vez se acerca a su objetivo
// 1/30 cada fotograma (0x80143e2b2), en 1.09 (941f887a…5ae7). DS3 PS4 (0x800bd9e3c y 0x800bdce7b, 74e0d5f3…7318) multiplica k por dt/(1/30)
// y usa dt en lugar del 1/30. A 60 se hace lo mismo: esas dos lecturas van a g_cam, que se rellena antes de cada llamada. A 30 valen lo de siempre.
typedef GUEST u64 (*CamFn)(u64, u64, u64, u64, u64, u64, float);
static CamFn o_cam;
static float* g_cam;  // k y el tiempo, junto a los puentes
static GUEST u64 h_cam(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, float dt) {  // 0x80143ac60: rdi la cámara, xmm0 el tiempo
    bool sixty = g_opt.flip_mode == 2 && dt > 0 && dt < 1.0f / 30;
    g_cam[0] = sixty ? *PTR(float, a0 + 0x198) * dt * 30 : *PTR(float, a0 + 0x198);
    g_cam[1] = sixty ? dt : 1.0f / 30;
    return o_cam(a0, a1, a2, a3, a4, a5, dt);
}
static void cam_install() {
    g_cam = static_cast<float*>(hook_data(8));
    u8* base = module_by_id(1)->base;
    auto rel = [&](u64 rva, int len, const float* to) { return i32(reinterpret_cast<const u8*>(to) - (base + rva + len)); };
    const u8 k_old[9] = {0xC4, 0xC2, 0x79, 0x18, 0x9D, 0x98, 0x01, 0x00, 0x00};  // vbroadcastss 0x198(%r13), %xmm3
    u8 k_new[9] = {0xC4, 0xE2, 0x79, 0x18, 0x1D};                                // vbroadcastss k(%rip), %xmm3
    const u8 t_old[8] = {0xC5, 0xFA, 0x10, 0x15, 0xDA, 0x7B, 0x4E, 0x03};        // vmovss 1/30(%rip), %xmm2
    u8 t_new[8] = {0xC5, 0xFA, 0x10, 0x15};
    i32 d = rel(0x143BA97, 9, &g_cam[0]);
    memcpy(k_new + 5, &d, 4);
    d = rel(0x143E2B2, 8, &g_cam[1]);
    memcpy(t_new + 4, &d, 4);
    if (!code_patch(0x143BA97, k_old, k_old, 9) || !code_patch(0x143E2B2, t_old, t_old, 8)) return logf("cámara: el código no es el esperado; sigue el del juego");
    g_cam[1] = 1.0f / 30;
    code_patch(0x143BA97, k_old, k_new, 9), code_patch(0x143E2B2, t_old, t_new, 8);
    o_cam = reinterpret_cast<CamFn>(hook_function(0x143AC60, reinterpret_cast<void*>(h_cam)));
    logf("cámara: el seguimiento usa el tiempo del fotograma");
}
// #74: los enemigos que siguen una ruta suavizan su dirección con las últimas 30 (0x801dbbd00 en BB 1.09, 941f887a…5ae7: anillo
// en +0x30, escritura en +0x24c, lectura en +0x248, N en +0x250). BB suma una ventana de N·(1/30)/dt entradas; DS3 PS4 (0x801656b80)
// no mira el dt. A 30 la ventana no pasa de 29. A 60 llega a 58: la lectura se queda quieta mientras la escritura avanza, y cada 30
// fotogramas las dos coinciden, la suma sale vacía y la dirección a cero. El punto de la ruta cae encima del enemigo, la palanca
// se queda a cero un fotograma y el grafo lanza un giro parado (602/603): el tirón de los lobos del puente. Solo en ese caso, la
// lectura avanza una casilla: se suman las 29 anteriores. A 30 no cambia nada (con la ventana por debajo de 30 sale igual).
typedef GUEST u64 (*RouteRingFn)(u64, u64, u64, u64, u64, u64, __m128, __m128, __m128, __m128, __m128, __m128, __m128, __m128);
static RouteRingFn o_route_ring;
static GUEST u64 h_route_ring(u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, __m128 x0, __m128 x1, __m128 x2, __m128 x3, __m128 x4,
                              __m128 x5, __m128 x6, __m128 x7) {
    if (g_opt.route_ring_fix) {
        int w = *PTR(const int, a0 + 0x24C), n = *PTR(const int, a0 + 0x250);
        int* r = PTR(int, a0 + 0x248);
        float dt = *PTR(const float, a1 + 8);
        if (n > 0 && dt > 0 && n * (1.0f / 30) / dt >= 30 && w >= 0 && w < 30 && *r == (w + 1) % 30) {
            static std::atomic<u32> fixed;
            *r = (w + 2) % 30;
            if (fixed++ == 0) logf("rutas: la dirección de los enemigos ya no se queda a cero cada 30 fotogramas (#74)");
        }
    }
    return o_route_ring(a0, a1, a2, a3, a4, a5, x0, x1, x2, x3, x4, x5, x6, x7);
}
static void route_ring_install() {
    o_route_ring = reinterpret_cast<RouteRingFn>(hook_function(0x1DBBD00, reinterpret_cast<void*>(h_route_ring)));
}
// Escalado de la imagen (#44). Con «Nítido» y la ventana de otro tamaño que el juego, la cadena toma el tamaño de la ventana y el host
// escala con Catmull-Rom (16 muestras) en lugar de dejárselo a Windows, que estira con un filtro bilineal. La imagen del juego, el menú y las
// capturas van antes a g_frame, del tamaño del juego. Con «De Windows», o la ventana del tamaño del juego, todo sigue como antes.
static UINT g_swap_w, g_swap_h;
static ID3D11Texture2D* g_frame;
static ID3D11ShaderResourceView* g_frame_srv;
static ID3D11VertexShader* g_scale_vs;
static ID3D11PixelShader* g_scale_ps;
static bool scale_ready() {
    static int state;  // 0 sin probar, 1 listo, -1 no se puede
    if (state) return state > 0;
    state = -1;
    static const char code[] =
        "Texture2D<float4> t : register(t0);"
        "float4 vs(uint i : SV_VertexID, out float2 u : U) : SV_Position { u = float2(i & 1, i >> 1) * 2; return float4(u * float2(2, -2) + float2(-1, 1), 0, 1); }"
        "float4 w4(float x) { float x2 = x * x, x3 = x2 * x; return float4(-0.5 * x3 + x2 - 0.5 * x, 1.5 * x3 - 2.5 * x2 + 1, -1.5 * x3 + 2 * x2 + 0.5 * x, 0.5 * x3 - 0.5 * x2); }"
        "float4 ps(float4 p : SV_Position, float2 u : U) : SV_Target {"
        "  uint w, h; t.GetDimensions(w, h); int2 n = int2(w, h) - 1;"
        "  float2 s = u * float2(w, h) - 0.5, b = floor(s), f = s - b; float4 wx = w4(f.x), wy = w4(f.y); float3 c = 0;"
        "  [unroll] for (int j = 0; j < 4; j++) { float3 r = 0;"
        "    [unroll] for (int i = 0; i < 4; i++) r += wx[i] * t.Load(int3(clamp(int2(b) + int2(i - 1, j - 1), 0, n), 0)).rgb;"
        "    c += wy[j] * r; }"
        "  return float4(saturate(c), 1); }";
    auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile"));
    ID3DBlob *v = nullptr, *p = nullptr, *err = nullptr;
    if (!compile || FAILED(compile(code, sizeof code - 1, "", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, nullptr)) ||
        FAILED(compile(code, sizeof code - 1, "", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, &err))) {
        complain("escalado: el shader no compila: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "sin d3dcompiler");
        return false;
    }
    D3D11_TEXTURE2D_DESC td{UINT(g_opt.width), UINT(g_opt.height), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    if (FAILED(g_dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &g_scale_vs)) ||
        FAILED(g_dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &g_scale_ps)) ||
        FAILED(g_dev->CreateTexture2D(&td, nullptr, &g_frame)) || FAILED(g_dev->CreateShaderResourceView(g_frame, nullptr, &g_frame_srv)))
        return complain("escalado: sin recursos"), false;
    v->Release(), p->Release();
    return state = 1, true;
}
// La cadena, del tamaño que toca. Devuelve si la imagen va escalada por el host.
static bool scale_resize() {
    if (!g_swap_w) g_swap_w = UINT(g_opt.width), g_swap_h = UINT(g_opt.height);
    RECT rc{};
    GetClientRect(g_window, &rc);
    UINT cw = UINT(rc.right - rc.left), ch = UINT(rc.bottom - rc.top);
    bool sharp = g_opt.scaling == 1 && cw >= 64 && ch >= 64 && (cw != UINT(g_opt.width) || ch != UINT(g_opt.height)) && scale_ready();
    UINT w = sharp ? cw : UINT(g_opt.width), h = sharp ? ch : UINT(g_opt.height);
    if (w != g_swap_w || h != g_swap_h) {
        overlay_release(), menu_release(), debug_release();  // ResizeBuffers falla si alguien guarda una referencia a la imagen
        HRESULT hr = g_swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        static int told;
        if (SUCCEEDED(hr)) g_swap_w = w, g_swap_h = h;
        if (told++ < 20) logf("escalado: cadena de %ux%u%s (%08lx)", w, h, sharp ? ", la escala el host" : "", hr);
    }
    return g_swap_w != UINT(g_opt.width) || g_swap_h != UINT(g_opt.height);
}
static void scale_draw(ID3D11Texture2D* back) {
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DeviceContext* d = nullptr;
    ID3D11CommandList* list = nullptr;
    if (FAILED(g_dev->CreateRenderTargetView(back, nullptr, &rtv)) || FAILED(g_dev->CreateDeferredContext(0, &d))) {
        if (rtv) rtv->Release();
        return complain("escalado: no se puede dibujar");
    }
    D3D11_VIEWPORT vp{0, 0, float(g_swap_w), float(g_swap_h), 0, 1};
    d->OMSetRenderTargets(1, &rtv, nullptr), d->RSSetViewports(1, &vp), d->VSSetShader(g_scale_vs, nullptr, 0), d->PSSetShader(g_scale_ps, nullptr, 0);
    d->PSSetShaderResources(0, 1, &g_frame_srv), d->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST), d->Draw(3, 0);
    if (SUCCEEDED(d->FinishCommandList(FALSE, &list))) g_imm->ExecuteCommandList(list, TRUE), list->Release();  // TRUE: el contexto del juego queda como estaba
    d->Release(), rtv->Release();
}
static std::atomic<bool> g_mark;
static std::string g_mark_dump;  // la carpeta de la marca que espera su volcado; solo en Present
void mark_fault() { g_mark = true; }
HOOK(Swap_Present) {
    telemetry_present_begin();
    apply_flip_mode();
    static bool dumped;
    static int frames;
    if (g_live_dump.exchange(false) || (g_opt.dump_at && !dumped && process_time_us() > u64(g_opt.dump_at * 1000000))) {
        dumped = true, g_tracing = true, frames = 0;
        std::lock_guard lock(g_trace_lock);
        g_trace.clear();
    } else if (g_tracing) {
        trace(0, "Present %u", g_presents.load() + 1);  // el número de la captura de ese fotograma (burst)
        if (++frames == 2) {
            g_tracing = false;
            dump_targets();
            std::lock_guard lock(g_trace_lock);
            if (FILE* f = _wfopen((g_opt.out + L"\\frame.txt").c_str(), L"wb")) fwrite(g_trace.data(), 1, g_trace.size(), f), fclose(f);
            if (!g_mark_dump.empty()) {  // el volcado de una marca (#58), a su carpeta
                MoveFileW(out_path("frame.txt").c_str(), out_path(g_mark_dump + "\\frame.txt").c_str());
                MoveFileW(out_path("rt").c_str(), out_path(g_mark_dump + "\\rt").c_str());
                logf("marca: volcado en %s", g_mark_dump.c_str()), g_mark_dump.clear();
            }
        }
    }
    if (!g_opt.count_ps.empty()) {  // una línea cuando cambia, con el número de Present
        static u32 last = ~0u, lines;
        u32 n = g_counted.exchange(0), lost = g_counted_lost.exchange(0);
        static const std::string what = g_opt.count_ps.find(',') == std::string::npos ? g_opt.count_ps : "(varias claves)";
        if ((n != last || lost) && lines < 20000) lines++, logf("cuenta PS %s: %u dibujos, %u saltados (Present %u)", what.c_str(), n, lost, g_presents.load());
        if (what != g_opt.count_ps) {  // varias claves: los grabados de cada una, cuando cambian
            static u32 was[64];
            std::string by;
            bool changed = false;
            for (u32 k = 1; k < 64; k++) {
                const u32 v = g_counted_by[k].exchange(0);
                changed |= v != was[k], was[k] = v;
                if (v) by += " " + std::to_string(k) + ":" + std::to_string(v);
            }
            if (changed && lines < 20000) lines++, logf("cuenta PS por clave (Present %u):%s", g_presents.load(), by.c_str());
        }
        last = n;
    }
    u64 r = o_Swap_Present(PASS);
    release_retired(), report_layer();
    g_render_thread = GetCurrentThreadId();
    std::lock_guard lock(g_imm_lock);
    yebis_flush(), scaleform_frame();
    bool scaled = scale_resize();
    ID3D11Texture2D* swap = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&swap));
    ID3D11Texture2D* back = scaled ? g_frame : swap;  // la imagen del juego, a su tamaño
    if (back) back->AddRef();
    Twin* t = twin(g_back);
    if (back && t && t->obj) g_imm->CopyResource(back, static_cast<ID3D11Resource*>(t->obj));
    if (back) ime_draw(back), overlay_draw(back), menu_draw(back), debug_draw(back);
    if (swap && scaled) scale_draw(swap);
    u32 n = ++g_presents;
    read_shots();
    if (back && g_live_shot.exchange(false)) {
        shot_later(back, "live", true);
        if (scaled && swap) shot_later(swap, "live-out", false);  // la imagen escalada, tal cual sale (#44)
    }
    if (back && g_opt.shots && n % 300 == 0) shot_later(back, "shot" + std::to_string(n / 300), false);
    static bool bursting;
    if (back && g_live_burst) {  // pad.sh … burst: cada fotograma de la orden, numerado desde el arranque
        if (!bursting) CreateDirectoryW(out_path("burst").c_str(), nullptr);  // en cada orden: la carpeta se puede borrar entre dos
        char b[32];
        snprintf(b, sizeof b, "burst\\%06u", n);
        shot_later(back, b, false);
        static u64 last;  // lo que ha durado cada fotograma, de Present a Present: para cruzarlo con las capturas
        u64 now = process_time_us();
        if (bursting) logf("ráfaga %06u: %.1f ms", n, (now - last) / 1000.0);
        last = now;
    }
    bursting = back && g_live_burst;
    // #58: con --live, una miniatura por segundo, en memoria (las 10 últimas). Back + LB (mark_fault) las guarda en
    // out/marks/HHMMSS con la captura entera, la hora y la cámara (mark.txt), y el volcado de los dos fotogramas siguientes.
    static u64 g_next_recent;
    if (back && g_opt.live && process_time_us() >= g_next_recent) {
        g_next_recent = process_time_us() / 1000000 * 1000000 + 1000000;
        char b[32];
        snprintf(b, sizeof b, "recent:%06llu", g_next_recent / 1000000 - 1);
        shot_later(back, b, false);
    }
    if (back && g_mark.exchange(false)) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char dir[32];
        snprintf(dir, sizeof dir, "marks\\%02u%02u%02u", st.wHour, st.wMinute, st.wSecond);
        CreateDirectoryW(out_path("marks").c_str(), nullptr), CreateDirectoryW(out_path(dir).c_str(), nullptr);
        char text[160];
        snprintf(text, sizeof text, "%04u-%02u-%02u %02u:%02u:%02u; segundo %.1f del juego; Present %u; cámara ", st.wYear, st.wMonth, st.wDay,
                 st.wHour, st.wMinute, st.wSecond, process_time_us() / 1e6, n);
        std::string info = text + camera_text();
        write_later(out_path(std::string(dir) + "\\mark.txt"), std::vector<u8>(info.begin(), info.end()));
        write_later(out_path(dir), {}, 1, Out::Marked);
        shot_later(back, std::string(dir) + "\\shot", false);
        if (!g_tracing && g_mark_dump.empty()) g_mark_dump = dir, g_live_dump = true;  // empieza en el Present siguiente
        logf("marca: %s, %s", dir, info.c_str());
    }
    static u64 g_next_strip;
    if (back && g_opt.hitches && process_time_us() >= g_next_strip) {  // una por segundo, en out/timeline: host/test/timeline.py
        static bool made = CreateDirectoryW(out_path("timeline").c_str(), nullptr) || true;
        (void)made;
        g_next_strip = process_time_us() / 1000000 * 1000000 + 1000000;
        shot_later(back, "timeline\\" + std::to_string(g_next_strip / 1000000 - 1), false);
    }
    if (back && g_opt.hitches && process_time_us() - telemetry_last_frame() > 60000) {
        char name[32];
        snprintf(name, sizeof name, "slow-%.1f", double(process_time_us()) / 1e6);
        shot_later(back, name, false);
    }
    if (back) back->Release();
    if (swap) swap->Release();
    HRESULT hr = g_swap->Present(0, 0);
    telemetry_frame();
    if (FAILED(hr)) complain("Present: %08lx, motivo %08lx", hr, g_dev->GetDeviceRemovedReason());
    return r;
}
bool window_focused() { return g_window && GetForegroundWindow() == g_window; }
void window_output(u32& w, u32& h, int& scaler) {
    RECT rc{};
    if (g_window) GetClientRect(g_window, &rc);
    w = u32(rc.right - rc.left), h = u32(rc.bottom - rc.top);
    if (!w || !h) w = u32(g_opt.width), h = u32(g_opt.height);
    scaler = w == u32(g_opt.width) && h == u32(g_opt.height) ? 0 : g_swap_w == w && g_swap_h == h ? 2 : 1;  // la cadena, del tamaño de la ventana: escala el host
}
void window_type(const wchar_t* text) {
    for (; g_window && *text; text++) PostMessageW(g_window, WM_CHAR, *text, 1);
}
static void place(HWND w);
static LRESULT CALLBACK window_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {  // Alt+F4 o cerrar: sin cortar una escritura de la partida (#44); la ventana sigue atendiendo mientras
        static std::atomic<bool> closing;
        if (!closing.exchange(true)) CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { return savedata_exit("ventana cerrada"), 0; }, nullptr, 0, nullptr));
        return 0;
    }
    if (msg == WM_APP) return place(w), 0;
    if ((msg == WM_CHAR || msg == WM_KEYDOWN) && ime_input(msg, wp)) return 0;
    if ((msg == WM_CHAR || msg == WM_KEYDOWN) && menu_key(msg, wp)) return 0;
    if (msg == WM_SETCURSOR && g_opt.play) return SetCursor(nullptr), TRUE;
    return DefWindowProcW(w, msg, wp, lp);
}
static RECT monitor_area(int n, bool work) {  // --monitor: 1, el principal; 2…, los demás de izquierda a derecha. Si no existe, el principal
    struct Screen { RECT full, work; bool primary; };
    std::vector<Screen> all;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT, LPARAM p) -> BOOL {
        MONITORINFO mi{sizeof mi, {}, {}, 0};
        if (GetMonitorInfoW(h, &mi)) reinterpret_cast<std::vector<Screen>*>(p)->push_back({mi.rcMonitor, mi.rcWork, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0});
        return TRUE;
    }, LPARAM(&all));
    if (all.empty()) return {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    std::stable_sort(all.begin(), all.end(), [](const Screen& a, const Screen& b) { return a.primary != b.primary ? a.primary : a.full.left < b.full.left; });
    const Screen& s = n >= 1 && size_t(n) <= all.size() ? all[size_t(n) - 1] : all[0];
    return work ? s.work : s.full;
}
int window_monitors() {
    int n = 0;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR, HDC, LPRECT, LPARAM p) -> BOOL { return ++*reinterpret_cast<int*>(p), TRUE; }, LPARAM(&n));
    return std::max(n, 1);
}
// Al jugar, sin bordes: 16:9 centrado en la pantalla (--monitor). En una ventana: 1600x900 si cabe, o 1280x720 (las pruebas, siempre).
static RECT window_rect(DWORD& style) {
    if (g_opt.play && !g_opt.window) {
        RECT m = monitor_area(g_opt.monitor, false);
        int sw = m.right - m.left, sh = m.bottom - m.top, w = std::min(sw, sh * 16 / 9), h = std::min(sh, sw * 9 / 16);
        style = WS_POPUP;
        return {m.left + (sw - w) / 2, m.top + (sh - h) / 2, m.left + (sw - w) / 2 + w, m.top + (sh - h) / 2 + h};
    }
    RECT m = monitor_area(g_opt.monitor, true);  // centrada en el área de trabajo de esa pantalla
    bool big = g_opt.play && m.right - m.left >= 1700 && m.bottom - m.top >= 1000;
    RECT rc{0, 0, big ? 1600 : 1280, big ? 900 : 720};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    int w = rc.right - rc.left, h = rc.bottom - rc.top, x = m.left + std::max(0, int(m.right - m.left - w) / 2), y = m.top + std::max(0, int(m.bottom - m.top - h) / 2);
    style = WS_OVERLAPPEDWINDOW;
    return {x, y, x + w, y + h};
}
static void place(HWND w) {  // desde el menú, en el hilo de la ventana
    DWORD style;
    RECT r = window_rect(style);
    SetWindowLongPtrW(w, GWL_STYLE, LONG_PTR(style | WS_VISIBLE));
    SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    logf("ventana: %s, %ld,%ld a %ld,%ld (pantalla %d)", style == WS_POPUP ? "sin bordes" : "con bordes", r.left, r.top, r.right, r.bottom, g_opt.monitor);
}
void window_place() { if (g_window) PostMessageW(g_window, WM_APP, 0, 0); }
// Al frente y con el mando (#106). Windows solo deja a un proceso ponerse delante si el que está delante se lo cede: abierto desde
// el acceso directo, el permiso se lo queda la consola que cierra FreeConsole; al reiniciar, el proceso anterior ya salió. Se une
// la entrada con el hilo de la ventana de delante, y si aun así no, una pulsación de Alt, que es lo que Windows pide para cederlo.
static bool bring_to_front(HWND w) {
    if (SetForegroundWindow(w) && GetForegroundWindow() == w) return true;
    HWND fg = GetForegroundWindow();
    DWORD fg_thread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, me = GetCurrentThreadId();
    bool attached = fg_thread && fg_thread != me && AttachThreadInput(me, fg_thread, TRUE);
    BringWindowToTop(w), SetForegroundWindow(w), SetFocus(w);
    if (attached) AttachThreadInput(me, fg_thread, FALSE);
    if (GetForegroundWindow() == w) return true;
    INPUT alt[2]{};
    alt[0].type = alt[1].type = INPUT_KEYBOARD;
    alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU, alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, alt, sizeof(INPUT));
    SetForegroundWindow(w);
    return GetForegroundWindow() == w;
}
static DWORD WINAPI window_thread(void* done) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = window_proc, wc.hInstance = GetModuleHandleW(nullptr), wc.lpszClassName = L"bbnative", wc.hCursor = g_opt.play ? nullptr : LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));  // negra hasta el primer cuadro, no sin fondo (#130)
    RegisterClassW(&wc);
    DWORD style;
    RECT r = window_rect(style);
    g_window = CreateWindowW(L"bbnative", L"Bloodborne", style, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (g_opt.play) {
        ShowWindow(g_window, SW_SHOW), ShowCursor(FALSE);
        logf("ventana: %s", bring_to_front(g_window) ? "al frente" : "Windows no la deja al frente; hace falta un clic");
        SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED);  // con mando, Windows cree que no hay nadie
    } else {
        ShowWindow(g_window, SW_SHOWNOACTIVATE);
    }
    if (RECT r; GetWindowRect(g_window, &r)) logf("ventana: %ld,%ld a %ld,%ld (pantalla %d)", r.left, r.top, r.right, r.bottom, g_opt.monitor);
    SetEvent(done);
    for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) TranslateMessage(&m), DispatchMessageW(&m);
    return 0;
}
static void create_device() {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CreateThread(nullptr, 0, window_thread, done, 0, nullptr);
    WaitForSingleObject(done, 5000);
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = E_FAIL;
    if (g_opt.debug_layer) {  // capa de depuración de D3D11 (característica opcional de Windows «Herramientas de gráficos»)
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_DEBUG, &level, 1, D3D11_SDK_VERSION, &g_dev, nullptr, &g_imm);
        if (SUCCEEDED(hr)) g_dev->QueryInterface(IID_PPV_ARGS(&g_info));
        if (g_info) g_info->SetMessageCountLimit(1 << 16);
        logf("D3D: capa de depuración: %08lx", hr);
    }
    if (g_opt.warp) logf("D3D: por software (WARP)");
    if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, g_opt.warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &g_dev, nullptr, &g_imm);
    if (FAILED(hr)) fatal("D3D11CreateDevice: %08lx", hr);
    IDXGIFactory2* f = nullptr;
    CreateDXGIFactory1(IID_PPV_ARGS(&f));
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = UINT(g_opt.width), d.Height = UINT(g_opt.height), d.Format = DXGI_FORMAT_B8G8R8A8_UNORM, d.SampleDesc.Count = 1, d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2, d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, d.Scaling = DXGI_SCALING_STRETCH;
    hr = f->CreateSwapChainForHwnd(g_dev, g_window, &d, nullptr, nullptr, &g_swap);
    if (FAILED(hr)) fatal("CreateSwapChainForHwnd: %08lx", hr);
    f->Release();
    D3D11_FEATURE_DATA_THREADING th{};
    g_dev->CheckFeatureSupport(D3D11_FEATURE_THREADING, &th, sizeof th);
    if (ID3D10Multithread* x = nullptr; g_opt.gpu_marks && SUCCEEDED(g_imm->QueryInterface(IID_PPV_ARGS(&x)))) x->SetMultithreadProtected(TRUE), x->Release(), CreateThread(nullptr, 0, mark_thread, nullptr, 0, nullptr);
    logf("D3D: listas de órdenes en el controlador: %s", th.DriverCommandLists ? "sí" : "no");
}

// ---- Enganche.
struct Method { const char* name; std::atomic<u32>* calls; u32 last; };
static std::vector<Method> g_methods;
#define H(name) {#name, reinterpret_cast<void*>(h_##name), reinterpret_cast<void**>(&o_##name)}
static const struct { const char* id; void* fn; void** orig; } g_hooks[] = {
    H(Dev_CreateBuffer), H(Dev_CreateTexture2D), H(Dev_CreateTexture3D), H(Dev_CreateShaderResourceView), H(Dev_CreateRenderTargetView),
    H(Dev_CreateDepthStencilView), H(Dev_CreateUnorderedAccessView), 
    H(Dev_CreateVertexShader), H(Dev_CreatePixelShader), H(Dev_CreateComputeShader),
    H(Dev_CreateHullShader), H(Dev_CreateDomainShader), H(Dev_CreateGeometryShader), H(Dev_CreateGeometryShaderWithStreamOutput), H(Dev_CreateInputLayout), H(Dev_CreateInputLayout2),
    H(Ctx_SOSetTargets), H(Ctx_DrawAuto), H(Ctx_Draw), H(Ctx_DrawIndexed), H(Ctx_DrawInstanced), H(Ctx_DrawIndexedInstanced), H(Ctx_DrawInstancedIndirect), H(Ctx_DrawIndexedInstancedIndirect),
    H(Ctx_ClearState), H(Ctx_CopyStructureCount), H(Ctx_CopyResource), H(Ctx_CopySubresourceRegion),
    H(Ctx_UpdateSubresource), H(Ctx_ResolveSubresource), H(Ctx_Map), H(Ctx_FinishCommandList), H(Ctx_ExecuteCommandList),
    H(Ctx_ExecuteCommandLists), H(Swap_Present), H(Dev_CreateQuery), H(Ctx_Begin), H(Ctx_End), H(Ctx_GetData),
};

// Vídeos (movie.cpp). El reproductor de PS4 (0x28FE7C0 en 1.09, 941f887a…; en DS3 PS4, 0x800455440) pide el fotograma y lo copia a
// sus texturas de luma (+0xC0) y croma (+0xD0) con DMA de Gnm, que no llega a D3D11. Aquí se sube por su contexto de CG2,
// como DS3 PC sube los de Bink (MVBinkGraphics).
static thread_local u64 t_movie_player, t_movie_ctx;
HOOK(movie_draw) {
    t_movie_player = a0, t_movie_ctx = a1;
    u64 r = o_movie_draw(PASS);
    t_movie_player = t_movie_ctx = 0;
    return r;
}
void cg2_movie_frame(const u8* nv12, u32 pitch, u32 height) {
    if (!t_movie_player || !t_movie_ctx) return complain("vídeo: fotograma fuera del dibujo del reproductor");
    Use use(t_movie_ctx);
    Ctx* c = ctx(t_movie_ctx);
    ID3D11Resource *y = resource(*PTR(u64, t_movie_player + 0xC0)), *uv = resource(*PTR(u64, t_movie_player + 0xD0));
    if (!y || !uv) return complain("vídeo: texturas sin gemelo");
    c->d3d->UpdateSubresource(y, 0, nullptr, nv12, pitch, 0);
    c->d3d->UpdateSubresource(uv, 0, nullptr, nv12 + size_t(pitch) * height, pitch, 0);
}

// #105: el desenfoque por giro de cámara de YEBIS (GetMotionBlur_CameraRotationPerspectiveParameters, 0x800c32740) cuenta los
// niveles de desenfoque con datos y se los pasa a GPUTexUtil_GetRecursiveSampleParameters (0x800bbc3e0, BB 1.09, 941f887a…5ae7),
// que aborta si son menos de 3 (cmp r12d,2 / jg en +0x2b; _Assert en +0x44). Al salir de la clínica a 1440p llegan 2 y el juego se
// cierra. Rodeo: el salto pasa a ser siempre; con 2 la cuenta (logaritmo en base 2) sigue siendo válida.
static void blur_samples_install() {
    const u8 old_jump[2] = {0x7F, 0x1D}, new_jump[2] = {0xEB, 0x1D};
    const u8 cmp[4] = {0x41, 0x83, 0xFC, 0x02};
    if (!code_patch(0xBBC40B, cmp, cmp, 4) || !code_patch(0xBBC40F, old_jump, new_jump, 2))
        return logf("desenfoque: el código no es el esperado; sigue el del juego (#105)");
    logf("desenfoque: con menos de 3 niveles ya no aborta (#105)");
}

// Medida (#105): quién fija los niveles base del desenfoque recursivo de YEBIS (0x800c20770: rdi el contexto, esi el
// número, que guarda en +0x2168c; con 1 o menos, el desenfoque usa 4).
static GUEST void spy_blur_base(u64, u64* regs) {
    static std::atomic<u64> last{~0ull};
    u64 caller = *reinterpret_cast<const u64*>(regs[6]), key = caller << 8 ^ u32(regs[1]);
    if (last.exchange(key) != key) logf("YEBIS: niveles base del desenfoque = %d, desde %s", int(regs[1]), describe(caller).c_str());
}

// Medida (#105): al entrar en el desenfoque por giro (0x800c32740; rdi el contexto, la columna en el 4.º argumento de pila),
// qué niveles tienen datos en esa columna: los mismos campos que recorre antes de contar.
static GUEST void spy_blur_levels(u64, u64* regs) {
    static std::atomic<u64> last{~0ull};
    u64 ctx = regs[0];
    if (!ctx) return;
    int col = *reinterpret_cast<const int*>(regs[6] + 0x20), base = *reinterpret_cast<const int*>(ctx + 0x2168c);
    u64 mask = 0;
    for (int l = 1; l <= 8; l++) {
        u64 at = ctx + 0x1a72c + u64(l + 1) * 0x58 + u64(col) * 4;
        if (*reinterpret_cast<const int*>(at)) mask |= 1ull << (l - 1);
        if (*reinterpret_cast<const int*>(at - 0x580)) mask |= 1ull << (l + 7);
    }
    u64 key = mask << 32 ^ u64(u32(col)) << 8 ^ u32(base);
    if (last.exchange(key) == key) return;
    std::string sm3, t1;
    for (int l = 0; l < 8; l++) sm3 += mask >> l & 1 ? '1' : '.', t1 += mask >> (l + 8) & 1 ? '1' : '.';
    logf("YEBIS: desenfoque por giro, columna %d, niveles base %d; con datos (niveles 1 a 8) SM3 %s, T1 %s", col, base, sm3.c_str(), t1.c_str());
}

// Medida (#105): GPUTexUtil_GetRecursiveSampleParameters (0x800bbc3e0): edi los niveles, esi el modo; cada combinación
// nueva por debajo de lo que exige (3; con modo 1, impar; con modo 2, par y 4 o más), con quién llama.
static GUEST void spy_recursive(u64, u64* regs) {
    int n = int(regs[0]), mode = int(regs[1]);
    bool bad = n < 3 || (mode == 1 && n % 2 == 0) || (mode == 2 && (n % 2 || n < 4));
    if (!bad) return;
    static std::mutex m;
    static std::set<std::pair<u64, int>> seen;
    u64 caller = *reinterpret_cast<const u64*>(regs[6]);
    std::lock_guard lock(m);
    if (seen.insert({caller, n << 4 | mode}).second)
        logf("YEBIS: muestreo recursivo con %d niveles en modo %d, desde %s", n, mode, describe(caller).c_str());
}

void cg2_install() {
    hook_spy(0xBBC3E0, spy_recursive, 0);
    hook_spy(0xC20770, spy_blur_base, 0);
    hook_spy(0xC32740, spy_blur_levels, 0);
    blur_samples_install();
    load_pak(L"shaders.pak");
    if (g_opt.yebis_bb) load_pak(L"yebis-only.pak");  // #93: posproceso, todos traducidos de BB (yebis.py --only-bb)
    else {
        load_pak(L"yebis.pak");     // posproceso: los de DS3 PC (tools/shaders/yebis.py)
        load_pak(L"yebis-bb.pak");  // y los que cambiaron, traducidos de BB
    }
    load_pak(L"eboot.pak");     // Scaleform y sueltos del eboot (tools/shaders/embedded.py)
    if (!g_opt.shader_pak.empty()) load_pak(g_opt.shader_pak.c_str(), true);  // --shader-pak (prueba)
    create_device();
    make_args();
    size_t done = 0;
#define X(name, rva)                                                                                     \
    for (auto& h : g_hooks)                                                                              \
        if (!strcmp(h.id, #name)) *h.orig = hook_function(rva, h.fn), done++;                          \
    g_methods.push_back({#name, hook_count(rva), 0});
    CG2_METHODS(X)
#undef X
    yebis_install(), scaleform_install();
    o_clear_color = reinterpret_cast<Fn>(hook_function(0x26B4EF0, reinterpret_cast<void*>(h_clear_color)));
    o_clear_depth = reinterpret_cast<decltype(o_clear_depth)>(hook_function(0x26B5F50, reinterpret_cast<void*>(h_clear_depth)));
    o_prepare_dispatch = reinterpret_cast<Fn>(hook_function(0x26CBE50, reinterpret_cast<void*>(h_prepare_dispatch)));
    o_gx_dispatch_indirect = reinterpret_cast<Fn>(hook_function(0x21A2320, reinterpret_cast<void*>(h_gx_dispatch_indirect)));
    o_rename = reinterpret_cast<Fn>(hook_function(0x26D0D30, reinterpret_cast<void*>(h_rename)));
    o_ring = reinterpret_cast<Fn>(hook_function(0x26DB1B0, reinterpret_cast<void*>(h_ring)));
    o_gnm_dispatch = reinterpret_cast<Fn>(hook_function(0x1074C50, reinterpret_cast<void*>(h_gnm_dispatch)));
    o_movie_draw = reinterpret_cast<Fn>(hook_function(0x28FE7C0, reinterpret_cast<void*>(h_movie_draw)));
    o_task_run = reinterpret_cast<Fn>(hook_function(0x20512A0, reinterpret_cast<void*>(h_task_run)));  // #18
    cam_install();  // #46
    route_ring_install();  // #74
    chr_trace_install();  // --chr-trace (#74)
    menu_install();    // los interruptores del posproceso (#44)
    debug_install();   // menú de depuración e indicadores (#76), antes de flags_install para encadenar con hook_spy
    o_group_queries = reinterpret_cast<Fn>(hook_function(0x2285E10, reinterpret_cast<void*>(h_group_queries)));
    detail_install();  // detalle a distancia (#143) y logos del arranque (#142)
    online_install();  // sondas del modo en línea (#66), solo con --online
    flags_install();   // --trace-flags (#70)
    rewrite_install();  // --rewrite y --rewrite-diff (#92)
    direct_install();  // detrás de los demás: cuenta y sigue con el gancho que haya
    gnm_install();
    hooks_seal();
    logf("CoreGraphics2: %zu métodos, %zu sobre D3D11", g_methods.size(), done);
}
static void gpu_memory(DXGI_QUERY_VIDEO_MEMORY_INFO& local, DXGI_QUERY_VIDEO_MEMORY_INFO& shared) {  // la de este proceso
    static IDXGIAdapter3* adapter = [] {
        IDXGIDevice* d = nullptr;
        IDXGIAdapter* a = nullptr;
        IDXGIAdapter3* a3 = nullptr;
        if (SUCCEEDED(g_dev->QueryInterface(IID_PPV_ARGS(&d))) && SUCCEEDED(d->GetAdapter(&a))) a->QueryInterface(IID_PPV_ARGS(&a3));
        return a3;
    }();
    local = shared = {};
    if (adapter) adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local), adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared);
}
void cg2_counts(Cg2Counts& c) {
    for (u32 i = 0; i < 9; i++) c.kinds[i] = g_kinds[i], c.made[i] = g_made[i];
    {
        std::shared_lock lock(g_twins_lock);
        c.entries = g_twins.size();
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO local, shared;
    gpu_memory(local, shared);
    c.gpu = local.CurrentUsage, c.gpu_shared = shared.CurrentUsage, c.fog = g_fog_live;
}
void cg2_dump_twins() {  // una línea por gemelo vivo: cuándo nació, tipo, clase del juego (vtable) y descripción
    FILE* f = _wfopen((g_opt.out + L"\\twins.tsv").c_str(), L"wb");
    if (!f) return;
    fputs("serial\tborn_ms\tkind\tguest\tvtable\tsame\tsize\tformat\tbind\tusage\tof\n", f);
    std::shared_lock lock(g_twins_lock);
    for (auto& [p, t] : g_twins) {
        if (!t) continue;
        bool same = t->vtable && *reinterpret_cast<u64*>(p) == t->vtable;
        u64 size = t->kind == Kind::Buffer ? t->buf.ByteWidth : t->kind == Kind::Texture ? u64(t->tex.Width) << 32 | t->tex.Height : 0;
        u32 format = t->kind == Kind::Texture ? t->tex.Format : 0, bind = t->kind == Kind::Buffer ? t->buf.BindFlags : t->kind == Kind::Texture ? t->tex.BindFlags : 0;
        u32 usage = t->kind == Kind::Buffer ? t->buf.Usage : t->kind == Kind::Texture ? t->tex.Usage : 0;
        fprintf(f, "%llu\t%u\t%u\t%llx\t%llx\t%d\t%llx\t%u\t%x\t%u\t%llx\n", t->serial, t->born, u32(t->kind), p, t->vtable, same, size, format, bind, usage, t->of);
    }
    fclose(f);
}
// Lo que tarda cada parte, en el registro: un fotograma de 40 a 60 ms caía a la par de este informe (#53).
void cg2_report(double frames) {
    u64 t0 = process_time_us();
    logf("montones de la GPU del juego, libres:%s", gpu_heaps().c_str());
    if (g_bad_args) {
        std::lock_guard imm(g_imm_lock);  // antes que g_twins_lock, como al presentar
        count_report();
        static ID3D11Buffer* seen = [] {
            D3D11_BUFFER_DESC d{32, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
            ID3D11Buffer* o = nullptr;
            g_dev->CreateBuffer(&d, nullptr, &o);
            return o;
        }();
        // Se lee la copia del informe anterior y se pide otra. Leerla nada más copiarla dejaba el contexto inmediato
        // esperando a que la GPU acabara lo pendiente, con su candado puesto (#53).
        static bool copied = false;
        D3D11_MAPPED_SUBRESOURCE m;
        if (seen && copied && SUCCEEDED(g_imm->Map(seen, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) {
            const u32* n = static_cast<u32*>(m.pData);
            if (n[0] | n[1]) logf("D3D: argumentos indirectos con basura: %u despachos (último %08x) y %u dibujos (%08x)", n[0], n[2], n[1], n[3]);
            g_imm->Unmap(seen, 0);
        }
        if (seen) g_imm->CopyResource(seen, g_bad_args), copied = true;
    }
    u64 t1 = process_time_us();
    if (g_methods.empty()) return;
    std::string line;
    char buf[160];
    for (Method& m : g_methods) {
        u32 now = m.calls->load();
        if (now != m.last) snprintf(buf, sizeof buf, " %s:%.1f", m.name, (now - m.last) / std::max(frames, 1.0)), line += buf;
        m.last = now;
    }
    logf("CG2 por fotograma:%s", line.c_str());
    direct_report(frames);
    scaleform_report(frames);
    u32 draws = 0, skipped = 0;
    {
        std::shared_lock lock(g_ctx_lock);
        for (auto& [p, c] : g_ctxs) draws += c->draws, skipped += c->skipped, c->draws = c->skipped = 0;
    }
    u32 kinds[9]{}, gone[9]{}, destroyed, released;
    size_t retired, entries;
    std::vector<std::tuple<u64, u64, u8>> objs;  // dirección, vtable y tipo: se miran en el juego sin el candado
    u64 t2 = process_time_us(), t3, longest = 0;
    // Se recorre a trozos de 2.048 cubos, soltando el candado entre uno y otro: de una vez lo tenía 8 a 12 ms, y un
    // put() que esperaba dejaba detrás a todos los hilos que dibujan; ese fotograma iba de 41 a 45 ms (#53).
    auto changes = [] {  // lo que mueve las cuentas: si cambia durante el recorrido, no se comparan
        u64 n = 0;
        for (u32 i = 0; i < 9; i++) n = n * 1000003 + g_made[i] * 31 + g_kinds[i];
        return n;
    };
    u64 before = changes();
    size_t buckets;
    bool whole = true;
    {
        std::shared_lock lock(g_twins_lock);
        buckets = g_twins.bucket_count(), entries = g_twins.size();
        destroyed = g_destroyed, released = g_released, retired = g_retired.size();
    }
    objs.reserve(entries);
    for (size_t from = 0; from < buckets && whole; from += 2048) {
        u64 held = process_time_us();
        std::shared_lock lock(g_twins_lock);
        if (g_twins.bucket_count() != buckets) whole = false;  // ha crecido y se ha repartido de nuevo: esta vez no se cuenta
        for (size_t b = from; whole && b < std::min(buckets, from + 2048); b++)
            for (auto it = g_twins.begin(b); it != g_twins.end(b); ++it)
                if (Twin* t = it->second; t && (kinds[u32(t->kind)]++, t->vtable)) objs.emplace_back(it->first, t->vtable, u8(t->kind));
        longest = std::max(longest, process_time_us() - held);
    }
    if (whole && changes() == before)
        for (u32 i = 1; i < 9; i++)  // la cuenta de la telemetría, comprobada
            if (kinds[i] != g_kinds[i]) complain("D3D: los gemelos de tipo %u no cuadran: %u en g_twins, %u en la cuenta", i, kinds[i], g_kinds[i].load());
    t3 = process_time_us();
    for (auto [p, vtable, kind] : objs) {  // sin VirtualQuery: mide toda la zona, de varios GB en la memoria del juego, y tarda ms (#50)
        u64 first = 0;
        SIZE_T got = 0;
        gone[kind] += !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(p), &first, 8, &got) || got != 8 || first != vtable;
    }
    u64 t4 = process_time_us();
    logf("D3D: gemelos sin su objeto en el juego: %u búferes, %u texturas, %u vistas, %u formatos", gone[1], gone[2], gone[3], gone[6]);
    logf("D3D: gemelos: %u búferes, %u texturas, %u vistas, %u shaders, %u formatos; %u destruidos por el juego, %u soltados por YEBIS, %zu por soltar", kinds[1], kinds[2],
         kinds[3], kinds[5], kinds[6], destroyed, released, retired);
    DXGI_QUERY_VIDEO_MEMORY_INFO local, shared;
    gpu_memory(local, shared);
    logf("D3D: memoria de la gráfica: %llu MB de %llu; compartida, %llu MB", local.CurrentUsage >> 20, local.Budget >> 20, shared.CurrentUsage >> 20);
    logf("D3D: %.0f dibujos por fotograma, %.0f saltados; %zu gemelos; %u shaders sin traducir; dispositivo %08lx", draws / std::max(frames, 1.0),
         skipped / std::max(frames, 1.0), size_t(g_live), g_missing.load(), g_dev->GetDeviceRemovedReason());
    logf("D3D: visibilidad: %.1f respuestas por fotograma, %.1f tapadas, %.1f aún en lista, %u tardías", g_answered.exchange(0) / std::max(frames, 1.0),
         g_hidden.exchange(0) / std::max(frames, 1.0), g_unsubmitted.exchange(0) / std::max(frames, 1.0), g_late.exchange(0));
    detail_report(frames);
    if (u32 sky = g_sky_dropped.exchange(0)) logf("D3D: cielo quitado del reflejo plano (#54): %.1f dibujos por fotograma", sky / std::max(frames, 1.0));
    if (u32 lists = g_ring_lists.exchange(0))
        logf("D3D: anillos en listas diferidas (#54, #143): %.1f por fotograma, %.1f sin descartar al empezar, %.1f rescatados%s",
             lists / std::max(frames, 1.0), g_ring_cold.exchange(0) / std::max(frames, 1.0), g_ring_rescued.exchange(0) / std::max(frames, 1.0),
             g_opt.ring_discard ? " (--ring-discard: descartados)" : "");
    if (u32 m3 = g_map3_rescued.exchange(0)) logf("D3D: Map(WRITE_DISCARD) directos sin h_rename (#143): %.1f por fotograma", m3 / std::max(frames, 1.0));
    if (u32 drop = g_targets_dropped.exchange(0)) logf("D3D: destinos sin escribir quitados (#62): %.1f dibujos por fotograma", drop / std::max(frames, 1.0));
    if (u32 water = g_water_nudged.exchange(0)) logf("D3D: agua adelantada %d unidades (#54): %.1f dibujos por fotograma", g_opt.water_bias, water / std::max(frames, 1.0));
    u32 fog_d = g_fog_draws.exchange(0), fog_p = g_fog_protected.exchange(0);
    if (fog_d || fog_p)
        logf("D3D: niebla con la profundidad del agua (#54, #143): %.1f dibujos, %.1f copias y %.1f protegidos tras ClearDSV por fotograma",
             fog_d / std::max(frames, 1.0), g_fog_refreshed.exchange(0) / std::max(frames, 1.0), fog_p / std::max(frames, 1.0));
    u64 t5 = process_time_us();
    logf("D3D: informe en %.1f ms: lecturas de la GPU %.1f, cuentas %.1f, gemelos %.1f (%zu entradas; candado %.2f seguido como mucho%s), repaso %.1f, resto %.1f",
         (t5 - t0) / 1e3, (t1 - t0) / 1e3, (t2 - t1) / 1e3, (t3 - t2) / 1e3, entries, longest / 1e3, whole ? "" : ", sin terminar", (t4 - t3) / 1e3, (t5 - t4) / 1e3);
}
