// Tipos y utilidades comunes del host.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <string_view>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;
using i64 = int64_t;

// El juego usa la ABI System V; Windows, la suya. Todo lo que cruza la frontera lleva GUEST.
#define GUEST __attribute__((sysv_abi))

// errno de FreeBSD (los de la PS4).
enum : int {
    G_EPERM = 1, G_ENOENT = 2, G_ESRCH = 3, G_EIO = 5, G_EBADF = 9, G_EDEADLK = 11, G_ENOMEM = 12, G_EACCES = 13,
    G_EFAULT = 14, G_EBUSY = 16, G_EEXIST = 17, G_ENOTDIR = 20, G_EISDIR = 21, G_EINVAL = 22, G_EMFILE = 24,
    G_EROFS = 30, G_EAGAIN = 35, G_ETIMEDOUT = 60, G_ENOTEMPTY = 66, G_ENOSYS = 78,
};
constexpr int sce_error(int err) { return err ? int(0x80020000u | u32(err)) : 0; }

// ---- Registro de funciones propias que sustituyen a las del sistema de la PS4.
struct HostSymbol {
    HostSymbol(const char* name, void* address);
};
#define HLE(ret, name, params)                                              \
    static GUEST ret hle_##name params;                                     \
    static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&hle_##name)); \
    static GUEST ret hle_##name params
#define HLE_ALIAS(name, other) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&hle_##other))
#define HLE_OBJECT(name, address) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(address))
void* find_host_symbol(std::string_view name);

// ---- Registro en pantalla y en run.log.
void log_open(const std::wstring& path);
void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
[[noreturn]] void fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// ---- Opciones de la línea de órdenes.
enum class Trace { First, All, Sequence };
struct Options {
    std::wstring game;      // carpeta del juego (/app0), solo lectura
    std::wstring patch;     // --patch: carpeta de la actualización; sus archivos van por delante de los del juego (#93)
    std::wstring modules;   // carpeta de los .bbm
    std::wstring user;      // carpeta donde el juego puede escribir
    std::wstring out;       // run.log y secuencias
    std::wstring dlc;       // carpeta con los .pkg de los DLC (#65); vacía: sin DLC
    Trace trace = Trace::First;
    std::string stop_at;    // termina con código 0 al llamar a esta función
    std::wstring shader_pak;  // prueba: un .pak cuyos shaders sustituyen a los de los módulos
    std::string snap_ps;    // depuración: en el volcado, las constantes de los dibujos con este PS (principio de su clave), en el momento de dibujar
    std::string dump_on;    // depuración: volcado del primer fotograma en que se dibuja con este PS (principio de su clave), pasado el segundo 45
    std::string count_ps;   // depuración: cuántos dibujos con este PS (principio de su clave) ejecuta cada fotograma; una línea cuando cambia
    std::string input;      // pulsaciones de prueba: «40:cross,45:options»
    bool keep_destroyed = false;  // prueba: no soltar lo que el juego destruye
    double dump_at = 0;         // segundo en que se guardan todos los destinos de dibujo (depuración)
    bool check = false;        // compara lo enlazado con lo que declaran los shaders (check.cpp)
    bool warp = false;         // D3D11 por software: no toca la gráfica
    bool no_draw = false;      // prepara cada dibujo, pero no lo manda
    bool all_visible = false;  // depuración: las consultas de visibilidad siempre dicen «visible»
    bool idle_targets = true;     // sin los destinos a los que el PS no escribe, como GCN (#54, #62); --all-targets los pone
    bool ring_discard = false;    // prueba del #54: descartar cada anillo la primera vez que lo escribe una lista diferida
    bool ring_cold_fix = true;    // #143: en lista diferida sin descarte previo, descartar copiando [0..to) en vez de fallar en Map
    bool query_sync = true;       // #143: no leer en g_imm una consulta diferida hasta que ExecuteCommandList la envíe
    bool fog_clear_fix = true;    // #143: tras ClearDepthStencilView no pisar la copia de profundidad de escena con vacío
    bool light_hold = true;       // #143: la luz que falta un solo fotograma, repetida con lo del anterior
    bool mip_smooth = true;       // #143: con anisótropo > 1, suavizar también muestreadores con cadena de mips por punto o sesgo > 0
    int water_bias = 16;          // rodeo del #54: unidades de profundidad que se adelanta el agua pegada al suelo (de 0 a 127; con 2 aún parpadea)
    bool no_reflect_sky = true;   // rodeo del #54: sin cielo en el reflejo plano del agua; --reflect-sky lo devuelve
    bool fog_depth = true;        // rodeo del #54: la niebla se desvanece también contra el agua; --no-fog-depth lo quita
    unsigned long long null_srvs = 0;  // depuración: estas ranuras de textura (0 a 63) se enlazan vacías, en todas las etapas
    bool counts = false;       // depuración: valor de cada contador de partículas en cada paso, a out/counts.txt
    bool twins = false;        // depuración: al cerrar, los gemelos vivos a out/twins.tsv
    bool census = false;       // depuración: cada 60 s, la memoria del host por tamaños a out/census-N.tsv
    bool lod_log = false;      // depuración: cuántos modelos cambian de nivel de detalle, en el registro cada 10 s (#143)
    bool shots = false;        // depuración: una captura entera cada 300 fotogramas, a out/shotN.bmp (a 4K, 32 MB cada una)
    bool hitches = false;      // depuración: en cada fotograma de más de 60 ms, dónde estaba el hilo que presenta
    bool record_route = false; // #112: el camino del jugador a OUT\route-rec.tsv desde el arranque (también en el menú de depuración)
    std::string cheats;        // pruebas: interruptores del menú de depuración desde el arranque, «nodead,noattack» (debug.cpp)
    int burst_shrink = 4;      // pad.sh … burst: cada fotograma, reducido a 1/N (4: 480x270)
    bool chr_watch = false;    // depuración: la memoria de los enemigos cercanos en cada fotograma, a out/chrwatch.bin (#74)
    bool chr_spy = false;      // depuración: vigía por hardware en dos campos de un lobo que anda (#74)
    std::string chr_spy_at;        // --chr-spy-at R:OFF,R:OFF: qué vigila --chr-spy (regiones de --chr-watch)
    bool chr_trace = false;    // depuración: en cada fotograma, la posición de los personajes cercanos, a out/chr.csv (#74)
    bool trace_flags = false;  // pruebas: cada indicador de evento que escribe el juego, con quién lo llama, a out/flags-seen.tsv (#70)
    std::string rewrite, rewrite_diff;  // fase 9 (#92): reescrituras que sustituyen o se comparan con la original
    bool route_ring_fix = true;  // #74: la dirección de las rutas no se queda a cero cada 30 fotogramas a 60; --route-ring-off la deja
    int flip_mode = -1;        // el modo de volcado del juego (Game.FlipMode): 2 = 60 fps (#18)
    int video_heap = 0;        // MB de más en cada montón de la GPU del juego, sobre lo que pide la resolución (pruebas, #16)
    bool profile = false;      // depuración: cada 10 ms, dónde están los hilos del juego que no esperan, a out/profile.tsv; y en los tirones, todos (profile-slow.tsv)
    bool gpu_marks = false;    // depuración: una señal de la GPU tras cada dibujo; si se cae, dice por dónde iba
    bool debug_layer = false;  // capa de depuración de D3D11, si está instalada
    bool play = false;      // para jugar: pantalla completa, en primer plano
    bool live = false;      // mando por out\pad.txt (host/pad.sh)
    bool mute = false;      // sin sonido por los altavoces
    bool wav = false;       // guarda lo que suena en out\audio.wav
    bool selftest = false;  // prueba libkernel y termina
    int seconds = 0;        // termina con un volcado de hilos tras N segundos
    int monitor = 1;        // dónde se abre la ventana: 1, el principal; 2…, los demás de izquierda a derecha
    int width = 1920, height = 1080;  // a qué tamaño dibuja el juego (--resolution, #45)
    // Ajustes del menú (#44), en settings.ini al jugar (--play) o en el de --settings. La línea de órdenes manda sobre el archivo.
    std::wstring settings;          // settings.ini; vacío: no se guarda nada
    bool yebis_bb = false;          // #93: posproceso solo con shaders de BB, sin los de DS3 PC
    std::wstring yebis_off;         // --yebis-off RVA:N,…: pruebas; ese argumento de esas funciones, a 0
    int window = 0;                 // al jugar: 0, sin bordes, a toda la pantalla; 1, en una ventana
    int anisotropy = 0;             // filtrado anisótropo: 0, el del juego (4x en el mundo); 8 o 16
    bool motion_blur = true;        // desenfoque de movimiento del posproceso
    bool aberration = true;         // aberración cromática del posproceso
    bool background_sound = true;   // con la ventana en segundo plano, suena
    int scaling = 0;                // la imagen, si la ventana no es del tamaño del juego: 0, la escala Windows; 1, el host, nítida (#44)
    int buttons = 0;                // iconos de botones (#64): 0, según el mando (auto); 1, Xbox; 2, PS4
    int overlay = 0;                // capa de depuración (#73): 0, no; 1, fps; 2, fps, tiempos de fotograma, dibujos y memoria
    bool installed = false;         // abierto desde lo instalado con Setup.exe (thd.ini): sin --game
    int detail = 1;                 // detalle a distancia (#143): por cuánto se alejan los cambios de nivel de los modelos; 1, como en PS4
    bool skip_logos = false;        // sin los logos del arranque (#142)
    bool updates = true;            // avisar de versiones nuevas (#93)
    std::string online;             // #66: servidor HTTP para el modo en línea experimental («trace» o «http://host:puerto»); vacío: sin conexión
    std::string online_name = "Cazador";  // #66: nombre local de jugador para sceNpGetOnlineId
    std::string version = THD_VERSION;  // de setup/Cargo.toml; --version-as la cambia para probar el aviso
    int next_height = 0;            // la resolución elegida en el menú, sin confirmar: al confirmarla, el juego se reinicia con ella (#77)
};
extern Options g_opt;
extern std::atomic<bool> g_live_dump, g_live_shot, g_live_burst;  // system.cpp: pide guardar la pantalla; burst, cada fotograma mientras dure la orden
void live_start();
struct PadState {  // pad.cpp: el mando, con los valores de la PS4
    u32 buttons = 0;
    u8 sticks[4] = {128, 128, 128, 128};  // izquierda x, y; derecha x, y
    u8 l2 = 0, r2 = 0;
    u8 touch = 0;  // dedo en el panel: 1 a la izquierda, 2 a la derecha
};
enum class PadKind : u8 { None, Xbox, Sony };
void pad_start();
std::string audio_report();  // audio.cpp: línea de estado
PadState pad_now();
u32 pad_seen_buttons();                // system.cpp: los botones que vio el juego en la última lectura del mando
PadKind pad_kind();
void pad_rumble(u8 large, u8 small);
void telemetry_start();                 // telemetry.cpp: out\\telemetry.csv y telemetry.txt
void telemetry_close(const char* why);  // el resumen, por última vez
bool window_focused();                 // cg2.cpp
void window_output(u32& w, u32& h, int& scaler);  // cg2.cpp: a qué tamaño se ve el juego y quién lo escala: 0, nadie; 1, Windows; 2, el host (#75)
void window_type(const wchar_t* text);  // cg2.cpp: lo manda a la ventana como teclas (WM_CHAR)
bool ime_input(UINT msg, WPARAM wp);    // ime.cpp: teclas de la ventana; true si las usa el cuadro de texto
bool ime_pad(u32& buttons);             // ime.cpp: true si el cuadro de texto está abierto; quita lo que el juego no debe ver
void savedata_exit(const char* why, const std::wstring& run = L"");  // savedata.cpp: sale cuando no hay ninguna partida montada (como mucho, 5 s) y abre esa línea de órdenes
void update_start();                   // update.cpp (#93): pregunta una vez, en un hilo, por la última versión
std::string update_version();          // la nueva que hay; vacía, ninguna
int guest_thread(GUEST void* (*entry)(void*), void* arg, const char* name);  // threads.cpp: un hilo del juego creado por el host (#66)
void online_install();  // online.cpp: ganchos del modo en línea, solo con --online (#66)
bool online_watch(const std::string& lib, const std::string& name);  // online.cpp: con --online, cada llamada de red al registro (#66)
bool update_offer();                   // antes de cargar el juego: true si hay una nueva y la ofrece Setup.exe, y entonces no se sigue (#124)
bool savedata_frozen();                // savedata.cpp: true si las escrituras van a una copia temporal en OUT (#76)
void savedata_set_frozen(bool freeze);
void savedata_auto_freeze();           // congela al tocar estado en --play, salvo que el usuario lo haya apagado
void savedata_user_toggle_freeze();
void settings_load();                  // menu.cpp: lee g_opt.settings
bool menu_pad(u32& buttons);            // menu.cpp: Back + Start (Opciones) y L3 + R3 (Depuración); true si un menú está abierto
bool menu_touch_swallowed();            // menu.cpp: Back pulsado en una combinación: el dedo tampoco llega al panel táctil
void mark_fault();                      // cg2.cpp: Back + LB, «aquí hay un fallo»: captura, últimas miniaturas y volcado en out/marks
bool menu_key(UINT msg, WPARAM wp);     // menu.cpp: F1 (Opciones) y F2 (Depuración); true si un menú usa la tecla
bool debug_open();                     // debug.cpp (#76): menú de depuración (L3 + R3 o F2)
bool debug_flying();                   // debug.cpp: vuelo libre activo con el menú cerrado
void debug_set_open(bool open);
bool debug_pad_nav(u32 down);          // false si pide cerrar el menú de depuración
void debug_pad_fly(const PadState& pad);
bool debug_key(UINT msg, WPARAM wp);
void window_place();                   // cg2.cpp: coloca la ventana según g_opt.window y g_opt.monitor
int window_monitors();                 // cg2.cpp: cuántas pantallas hay

// ---- Módulos cargados (loader.cpp).
struct Module {
    std::string name;
    u8* base = nullptr;
    u64 size = 0, entry = 0, init = 0, fini = 0, proc_param = 0;
    u64 tls_vaddr = 0, tls_filesz = 0, tls_memsz = 0, tls_align = 1, tls_offset = 0;
    u64 eh_hdr = 0, eh_hdr_size = 0, eh_frame = 0, eh_frame_size = 0;
    struct Segment { u64 vaddr, memsz, flags; } segs[4] = {};
    int nsegs = 0, id = 0;
};
void load_modules();
Module* module_at(u64 address);
Module* module_by_id(int id);
int module_count();
std::string describe(u64 address);   // «eboot+0x1234»
void start_modules();                // módulos .prx: su función de inicio

// ---- Hilos (threads.cpp).
struct Thread;
extern u32 g_tls_slot;
Thread* current_thread();
const char* thread_name(const Thread* t);
int thread_id(const Thread* t);
int* thread_errno();
void run_main_thread();
void dump_threads();
std::string where_is(DWORD win_id, bool* waiting = nullptr);  // dónde está ahora un hilo: su instrucción y las vueltas al juego de su pila; y si espera
std::vector<std::pair<DWORD, std::string>> game_threads();     // los hilos del juego vivos: identificador de Windows y nombre
void profile_sweep();  // --profile: una muestra de cada hilo del juego que no espera
void profile_write();  // --profile: las muestras a out/profile.tsv
void profile_slow(u64 from, u64 to);  // --profile: un fotograma de más de 60 ms, en µs del proceso
void notify_sequence(Thread* t, u32 import);  // traza por hilo (--trace seq)
void write_sequences();

// Candado de lectura y escritura sobre SRWLOCK, para std::shared_lock y std::unique_lock. El std::shared_mutex de libc++ es
// un mutex con dos variables de condición: cada lectura lo toma en exclusiva un momento, y con los hilos que dibujan
// leyendo miles de veces por fotograma se estorbaban: el 29 % de sus muestras, en ntdll (#36).
class SharedLock {
    SRWLOCK l = SRWLOCK_INIT;
public:
    void lock() { AcquireSRWLockExclusive(&l); }
    bool try_lock() { return TryAcquireSRWLockExclusive(&l); }
    void unlock() { ReleaseSRWLockExclusive(&l); }
    void lock_shared() { AcquireSRWLockShared(&l); }
    bool try_lock_shared() { return TryAcquireSRWLockShared(&l); }
    void unlock_shared() { ReleaseSRWLockShared(&l); }
};

// ---- Tiempo (kernel.cpp).
u64 process_time_us();
void sleep_us(u64 us);

// ---- Colas de eventos (threads.cpp), para vídeo y GPU.
struct KernelEvent {
    u64 ident;
    short filter;
    u16 flags;
    u32 fflags;
    i64 data;
    void* udata;
};
static_assert(sizeof(KernelEvent) == 32);
struct Equeue;
void equeue_post(Equeue* eq, const KernelEvent& ev);

// ---- Memoria baja (low.cpp). El juego guarda punteros en 40 bits, como permite la PS4: todo lo que
// pueda recibir (hilos, pilas, objetos del sistema, código puente) tiene que estar por debajo de 1 TB.
void low_init();                       // reservas de las dos zonas, antes que nada
void memory_init();
void memory_direct_grow(u64 extra);  // antes de arrancar el juego
u64 memory_guest_bytes();  // memoria directa y flexible que el juego tiene mapeada (y Windows, comprometida)
void* low_alloc(size_t size);          // bloques pequeños, a cero, alineados a 64
void low_free(void* p, size_t size);
void* low_pages(size_t size);          // páginas propias, reservadas y en uso
struct LowObject {
    static void* operator new(size_t n) { return low_alloc(n); }
    static void operator delete(void* p, size_t n) { low_free(p, n); }
};

std::wstring widen(std::string_view s);
std::string narrow(std::wstring_view s);
