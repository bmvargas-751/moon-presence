// Lo que comparten CoreGraphics2 (cg2.cpp) y la capa D3D11 de YEBIS (yebis.cpp).
#pragma once
#include "common.h"

#include <mutex>
#include <d3d11.h>

#include <string>
#include <vector>

// Cada objeto que crea el juego tiene un gemelo de D3D11, por dirección.
enum class Kind : u8 { None, Buffer, Texture, View, State, Shader, Layout, List, Query };
struct EndedQuery { u64 guest = 0, serial = 0, gen = 0; };
struct Twin {
    u64 serial = 0;                 // no se repite, al contrario que la dirección
    Kind kind = Kind::None;
    IUnknown* obj = nullptr;        // recurso, vista, shader o lista
    D3D11_BUFFER_DESC buf{};        // Buffer
    D3D11_TEXTURE2D_DESC tex{};     // Texture
    std::vector<u8> initial;        // Buffer: datos iniciales hasta que se use por primera vez
    const u8* own = nullptr;        // Buffer inmutable: sus datos, en la memoria del objeto del juego, en lugar de initial
    const std::vector<u8>* code = nullptr;        // Shader: DXBC
    std::vector<D3D11_INPUT_ELEMENT_DESC> elems;  // Layout
    std::vector<std::string> names;
    const std::string* sig = nullptr;  // Layout: sus elementos en bytes, uno por contenido; los iguales comparten formato de D3D11
    bool ring = false;              // Buffer: dinámico, repartido en trozos (h_ring)
    u64 guest = 0;
    u64 vtable = 0;                 // la del objeto del juego al crearlo; si cambia, el juego lo ha soltado sin pasar por la ranura 0
    u32 born = 0;                   // ms desde el arranque, al crearlo
    bool foreign = false;           // no es del motor (YEBIS, listas)
    u64 of = 0;                     // View: recurso del juego. En YEBIS, textura del motor envuelta
    u32 wanted = 0;                 // YEBIS: formato con que la envuelve
    u32 patch = 1;                  // Shader: puntos de entrada, si es un HS
    u8 targets = 0xFF;              // PixelShader: destinos a los que escribe (SV_TargetN de su firma de salida)
    u8 watched = 0;                 // Shader: su clave empieza por la de --dump-on (1) o la de --count-ps (2)
    u8 icon = 0;                    // Texture: icono de botón KG_* (icons.cpp); 0 si no lo es
    u32 counted = 0;                // List: dibujos con el PS de --count-ps
    u16 named[16]{};                // Shader: muestreador del motor que declara From en cada ranura (named_samplers)
    u64 sent = 0, lost = 0;         // Query: dibujos del contexto, mandados y no, en el Begin
    std::atomic<u32> begun{0};      // Query: fotograma del último Begin, más uno; 0, ninguno (#143)
    std::atomic<u32> ended{0};      // Query: fotograma del último envío a g_imm, más uno; 0, ninguno (#143)
    std::atomic<u64> query_gen{0};  // Query: generación del último Begin (#143)
    std::atomic<u64> submitted_gen{0};  // Query: última generación enviada con ExecuteCommandList en g_imm (#143)
    std::vector<EndedQuery> queries;    // List: consultas cerradas en esta lista diferida (#143)
    bool group = false;             // Query: la abrió el grupo de objetos que decide si se dibuja (#143)
    bool doubt = false;             // Query: algún dibujo de dentro no llegó a D3D11
    // Rodeo del #54 (fog_depth): lo que crea el host vive en el gemelo y se suelta con obj. En DS3 PC la copia de la profundidad
    // también tiene un solo dueño, el contexto de escena (+0xFD0, ef5e07c5…498c). En mapas aparte no se soltaba nunca (#16).
    IUnknown* fog = nullptr;        // Texture: copia del host de la profundidad; View: vista sobre esa copia
    std::atomic<u64> fog_of{0};     // Texture: serial de la profundidad de la que la copia el juego; View: serial de la textura que ve fog
};
extern ID3D11Device* g_dev;
extern ID3D11DeviceContext* g_imm;
Twin* twin(u64 p);
Twin* texture_at(u64 base, u32 width, u32 height);  // la textura del motor cuyos datos están en esa dirección
Twin* put(u64 p, Kind kind, IUnknown* obj, bool visible = true);
bool gpu_heaps(u64 free[2], u64 size[2]);  // lo libre y el tamaño de los montones de la GPU del juego (#16)
void complain(const char* fmt, ...);  // una vez por texto
ID3D11Buffer* buffer(Twin* t);
ID3D11InputLayout* layout_for(Twin* layout, Twin* vs);
DXGI_FORMAT depth_view(DXGI_FORMAT base, bool srv);
const std::vector<u8>* translated(u64 data, u64 size);

// Depuración (--dump-at).
extern std::atomic<bool> g_tracing;
void trace(u64 ctx, const char* fmt, ...);
std::string shown(u64 p);
std::string shader_key(u64 p);
std::string code_key(const std::vector<u8>* code);
void check_shader(IUnknown* s, const std::vector<u8>* code);
void check_draw(ID3D11DeviceContext* d, u32 count, u32 instances, bool indexed);
void check_dispatch(ID3D11DeviceContext* d, u32 x, u32 y, u32 z);
void check_copy(ID3D11Resource* dst, ID3D11Resource* src);
std::string float_stats(ID3D11Resource* res, DXGI_FORMAT f);

// YEBIS graba en su contexto; se ejecuta en cuanto el motor vuelve a usar el inmediato.
void yebis_install();
u64 world_last_ms();  // yebis.cpp: GetTickCount64 del último posproceso del mundo, o 0
extern std::recursive_mutex g_imm_lock;  // para usar g_imm
bool yebis_flush();
// Scaleform, igual (scaleform.cpp).
void scaleform_install();
bool scaleform_flush();
void scaleform_frame();
void scaleform_report(double frames);
// Iconos de botones de Xbox (icons.cpp, #64).
u8 icon_identify(const D3D11_TEXTURE2D_DESC& d, u32 mode, u32 total, const u8* src, const D3D11_SUBRESOURCE_DATA* level0);
bool icons_use_xbox();
ID3D11ShaderResourceView* icon_xbox_srv(u8 id, bool srgb);
// Telemetría (telemetry.cpp): lo que cuenta cg2 y el paso de cada fotograma.
struct Cg2Counts { u32 kinds[9], made[9], fog; u64 gpu, gpu_shared, entries; };  // gemelos vivos y creados por tipo (Kind); copias de la profundidad del host; memoria de la gráfica; entradas de g_twins, también sin gemelo
void cg2_counts(Cg2Counts& c);
void cg2_dump_twins();  // --twins: los gemelos vivos a out/twins.tsv
void telemetry_frame();
extern std::atomic<u64> g_all_draws;  // dibujos mandados desde el arranque
void telemetry_present_begin();  // al entrar en el Present, para --hitches
u64 telemetry_last_frame();      // cuándo acabó el Present anterior (µs del proceso)
struct LiveStats {               // telemetry.cpp, para el panel de depuración en tiempo real (#73, #88): último segundo completo
    double seconds = 0;          // desde que arrancó el proceso
    u64 total_frames = 0;        // fotogramas acumulados en la sesión
    u32 fps = 0, late = 0, total_late = 0;     // fotogramas del último segundo; tirones (>40 ms) del segundo y de toda la sesión
    double avg_ms = 0, max_ms = 0, draws = 0;  // tiempo medio y pico del segundo; dibujos por fotograma
    double cpu_pct = 0;          // uso total de CPU del proceso (0–100 % sobre todos los hilos lógicos)
    u32 threads = 0;             // hilos vivos creados por el juego
    double ws_mb = 0, priv_mb = 0, guest_mb = 0, gpu_mb = 0, gpu_shared_mb = 0;  // RAM física, comprometida, PS4 y VRAM D3D11
    u32 textures = 0, buffers = 0, shaders = 0, views = 0, lists = 0;            // recursos vivos en D3D11
};
struct FrameWindowStats {
    double p99_ms = 0;           // percentil 99 de tiempo de fotograma en la ventana reciente
    double low1_fps = 0;         // 1% Low FPS sobre la ventana reciente
};
struct DebugOverlayInfo {
    bool player_ok = false, frozen = false, flying = false;
    u32 active_cheats = 0;
    char map[24] = "";
    float pos[3]{};
    float yaw_deg = 0;
};
void telemetry_live(LiveStats& s, std::vector<float>& recent);  // recent: ms de los últimos fotogramas, del más viejo al último
FrameWindowStats overlay_frame_stats(const std::vector<float>& recent);
void overlay_draw(ID3D11Texture2D* back);  // overlay.cpp: panel de depuración en tiempo real (#73, #88)
void overlay_release();                    // suelta la imagen que guarda la capa: antes de ResizeBuffers
// El cuadro de texto del teclado en pantalla, encima de la imagen (ime.cpp).
void ime_draw(ID3D11Texture2D* back);
void menu_draw(ID3D11Texture2D* back);   // menu.cpp: el menú de opciones, encima de todo
void menu_release();                     // suelta la superficie Direct2D del menú antes de ResizeBuffers
void menu_install();
void debug_install();                    // debug.cpp (#76): menú de depuración y registro de indicadores
void chr_trace_tick(float dt, u32 present);
void chr_trace_install();           // chrtrace.cpp, --chr-trace (#74)
void debug_tick(float dt);               // en el hilo principal del juego (h_task_run): aplica saltos, vuelo e indicadores
void debug_draw(ID3D11Texture2D* back);
void debug_release();
void debug_overlay_info(DebugOverlayInfo& out);
void detail_install();               // detail.cpp: detalle a distancia (#143) y logos (#142)
void detail_report(double frames);
void flags_install();  // flags.cpp: --trace-flags (#70)

typedef GUEST u64 (*Fn)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
#define ARGS u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7, u64 a8, u64 a9
#define PASS a0, a1, a2, a3, a4, a5, a6, a7, a8, a9
#define UNUSED (void)a0, (void)a1, (void)a2, (void)a3, (void)a4, (void)a5, (void)a6, (void)a7, (void)a8, (void)a9
// --hitches: lo que pasa dentro de los ganchos (crear recursos, destejer, mandar dibujos…), en ciclos del procesador,
// del hilo «main» del juego y de los demás. Solo cuenta el gancho más externo.
extern std::atomic<u64> g_host_ticks[2];
struct HookStat {  // uno por gancho, en una lista
    const char* name;
    std::atomic<u64> ticks[2];  // «main», los demás
    HookStat* next;
    explicit HookStat(const char* n);
};
extern std::atomic<HookStat*> g_hook_stats;
struct HostTime {
    HookStat& stat;
    u64 t0 = 0;
    explicit HostTime(HookStat& s);
    ~HostTime();
};
struct SectionTime {  // un trozo dentro de un gancho, con su nombre (empieza por «·»); se suma aparte
    HookStat& stat;
    u64 t0 = 0;
    explicit SectionTime(HookStat& s);
    ~SectionTime();
};
#define SECTION(var, text) static HookStat var##_stat{text}; SectionTime var(var##_stat)
#define HOOK(name) \
    static Fn o_##name; \
    static u64 hk_##name(ARGS); \
    static HookStat st_##name{#name}; \
    static GUEST u64 h_##name(ARGS) { HostTime ht(st_##name); return hk_##name(PASS); } \
    static u64 hk_##name(ARGS)
#define PTR(T, x) reinterpret_cast<T*>(x)
