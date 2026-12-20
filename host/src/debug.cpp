// Menú de depuración interactivo (#76): F2 en el teclado; luego se maneja también con el mando. Con --play no se abre (#165).
// Separado del menú de Opciones para el jugador (menu.cpp). Lee y modifica en el hilo principal del juego (debug_tick, desde
// h_task_run) la posición y estado del jugador (WorldChrMan), los interruptores de WorldChrManDbg, los indicadores de eventos
// (SprjEventFlagMan) y los rodeos gráficos del host, protegiendo la partida real con «Congelar guardado» (savedata.cpp).
//
// Direcciones medidas en BB 1.09 (941f887a…5ae7), cruzadas con DS3 PC 1.15.2.0 (ef5e07c5…498c):
// - WorldChrMan: *0x80553e878 (0x80154d7a0 ↔ DS3 PC 0x14060adf0); PlayerIns en +0x60; cadena *(*(*(p+0x58)+8)+0x3b0) →
//   +0x20 SprjChrDataModule (vida +0xf8/+0xfc en 0x801bfb2a0; energía +0x134/+0x138 en 0x8018bdb20; máscara +0x200 en 0x801923fc0),
//   +0x68 SprjChrPhysicsModule (rotación +0x1d0, posición +0x1e0, sin muerte por caída +0x390 en 0x8018c1f10).
//   Salto de posición con Havok: ranura virtual +0x5f8 de PlayerIns (0x801925310).
// - Cámara y mapa actual (0x80154d7a0): eje Z de vista en *(*(*0x80553b148 + 0x18) + 0x10) + 0x30; mapa empaquetado en
//   *0x80553b120 + 0xa7c; cámara de caída mortal en *0x80553e878 + 0x68 (0x801920510).
// - WorldChrManDbg: *0x80553e880 y booleanos activos en .text 0x80553e888..0x80553e895 (0x801920510).
// - SprjEventFlagMan: *0x80553b100 (guarda *0x80553b0d8); SetEventFlag 0x8013cfcc0, GetEventFlag 0x8013cfd80 (#70).
#include "cg2.h"
#include "hook.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

enum : u32 {
    kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80,
    kL1 = 0x400, kR1 = 0x800, kTriangle = 0x1000, kCircle = 0x2000, kCross = 0x4000, kSquare = 0x8000
};

// Offsets sobre la base del eboot (BB 1.09, 941f887a…5ae7).
constexpr u64 kRvaEventGuard = 0x553B0D8;
constexpr u64 kRvaEventMan   = 0x553B100;
constexpr u64 kRvaFieldArea  = 0x553B120;
constexpr u64 kRvaCamRoot    = 0x553B148;
constexpr u64 kRvaWorldChr   = 0x553E878;
constexpr u64 kRvaWorldDbg   = 0x553E880;
constexpr u64 kRvaSetFlag    = 0x13CFCC0;
constexpr u64 kRvaGetFlag    = 0x13CFD80;

enum CheatId : int {
    kNoDead, kExterminate, kNoStamina, kNoGoods, kHide, kSilence,
    kAiFreeze, kNoAttack, kNoMove, kAllNoDead, kCheatCount
};
// RVA de cada interruptor u8 en WorldChrManDbg (0x801920510, BB 1.09 941f887a…5ae7).
constexpr u64 kCheatRva[kCheatCount] = {
    0x553E888,  // Player No Dead
    0x553E889,  // Player Exterminate
    0x553E88A,  // All No Stamina Consume
    0x553E88B,  // All No MP Consume (+ 0x88c flechas, 0x88d magia)
    0x553E88E,  // Player Hide
    0x553E88F,  // Player Silence
    0x553E895,  // All No Update Ai
    0x553E893,  // All No Attack
    0x553E894,  // All No Move
    0x553E890,  // All No Dead
};

using SetFlagFn = GUEST void (*)(u64 mgr, u32 flag, int state);
using GetFlagFn = GUEST u32 (*)(u64 mgr, u32 flag, int bits);
using WarpFn    = GUEST void (*)(u64 player, const float* pos4, const float* rot4, int flag);

SetFlagFn o_set_flag;
GetFlagFn o_get_flag;

struct Bookmark {
    bool used = false;
    std::string map;
    float pos[3]{};
    float yaw = 0;
};
struct FlagEvent {
    u32 id = 0;
    u8 from = 0, to = 0, now = 0;
    double when_s = 0;
};
struct Snapshot {
    bool player_ok = false, flags_ok = false;
    std::string map = "sin mapa";
    float pos[3]{};
    float yaw_deg = 0;
    i32 hp = 0, max_hp = 0, stamina = 0, max_stamina = 0;
    bool cheats[kCheatCount]{};
    int inspected_val = -1;
};

enum class CmdKind { WarpAbs, NudgeLocal, NudgeWorld, Heal, SetCheat, ToggleFlag, SetFlag };
struct Cmd {
    CmdKind kind;
    u32 id = 0;
    int val = 0;
    float v[3]{};
    float yaw = NAN;
};

std::mutex g_lock;
bool g_open = false;
int g_tab = 0, g_row = 0;
bool g_editing_digits = false;
int g_digit_cursor = 7;  // 0..7 de izquierda (10^7) a derecha (10^0)
u32 g_inspect_flag = 12100000;
bool g_capture_flags = true;
std::atomic<bool> g_capture_atomic{true};

bool g_free_fly = false;
int g_fly_speed_idx = 0;  // 0: 6 m/s, 1: 18 m/s, 2: 45 m/s
constexpr float kFlySpeeds[3] = {6.0f, 18.0f, 45.0f};
alignas(16) float g_fly_pos[4] = {0, 0, 0, 1};
bool g_fly_pos_ready = false;
u8 g_saved_fall_cam = 0;
bool g_had_fall_cam = false;
PadState g_fly_pad{};

int g_slot = 0;
constexpr int kBookmarks = 6;
std::array<Bookmark, kBookmarks> g_bookmarks;

constexpr size_t kMaxRecentFlags = 24;
std::deque<FlagEvent> g_recent_flags;
std::unordered_map<u32, std::wstring> g_flag_names;

Snapshot g_snap;
std::vector<Cmd> g_cmds;
std::wstring g_notice;
u64 g_notice_until = 0;

ID3D11Texture2D* g_rt_tex = nullptr;
ID2D1RenderTarget* g_rt = nullptr;
ID2D1SolidColorBrush* g_brush = nullptr;

void release_rt_unlocked() {
    if (g_brush) g_brush->Release(), g_brush = nullptr;
    if (g_rt) g_rt->Release(), g_rt = nullptr;
    g_rt_tex = nullptr;
}

bool valid_ptr(u64 p) { return p >= 0x10000 && p < (1ull << 44) && (p & 3) == 0; }
bool valid_byte_ptr(u64 p) { return p >= 0x10000 && p < (1ull << 44); }

void notify_unlocked(const std::wstring& msg) {
    g_notice = msg;
    g_notice_until = process_time_us() + 3500000;
}

std::wstring bookmarks_path() {
    if (!g_opt.settings.empty()) {
        size_t slash = g_opt.settings.find_last_of(L"\\/");
        if (slash != std::wstring::npos) return g_opt.settings.substr(0, slash + 1) + L"bookmarks.tsv";
    }
    return g_opt.out + L"\\bookmarks.tsv";
}

void load_bookmarks() {
    FILE* f = _wfopen(bookmarks_path().c_str(), L"rb");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        int idx = -1;
        char map[32] = "";
        float x = 0, y = 0, z = 0, yaw = 0;
        if (sscanf(line, "%d\t%31[^\t]\t%f\t%f\t%f\t%f", &idx, map, &x, &y, &z, &yaw) == 6 && idx >= 0 && idx < kBookmarks)
            g_bookmarks[size_t(idx)] = {true, map, {x, y, z}, yaw};
    }
    fclose(f);
}

void save_bookmarks() {
    FILE* f = _wfopen(bookmarks_path().c_str(), L"wb");
    if (!f) return;
    for (int i = 0; i < kBookmarks; i++) {
        const Bookmark& b = g_bookmarks[size_t(i)];
        if (b.used) fprintf(f, "%d\t%s\t%.3f\t%.3f\t%.3f\t%.4f\n", i, b.map.empty() ? "-" : b.map.c_str(), b.pos[0], b.pos[1], b.pos[2], b.yaw);
    }
    fclose(f);
}

void load_flag_names() {
    const std::wstring candidates[] = {
        g_opt.out + L"\\flags.tsv",
        g_opt.modules + L"\\..\\..\\flow\\flags.tsv",
        g_opt.modules + L"\\..\\flow\\flags.tsv",
    };
    for (const std::wstring& p : candidates) {
        FILE* f = _wfopen(p.c_str(), L"rb");
        if (!f) continue;
        char line[512];
        while (fgets(line, sizeof line, f)) {
            unsigned id = 0;
            int off = 0;
            if (sscanf(line, "%u\t%n", &id, &off) == 1 && off > 0) {
                std::string desc(line + off);
                while (!desc.empty() && (desc.back() == '\n' || desc.back() == '\r')) desc.pop_back();
                if (!desc.empty()) g_flag_names.emplace(id, widen(desc));
            }
        }
        fclose(f);
        if (!g_flag_names.empty()) logf("debug: %zu nombres de indicadores leídos", g_flag_names.size());
        break;
    }
}

// Gancho de SetEventFlag (0x8013cfcc0): apunta en vivo solo las transiciones reales (0→1 o 1→0).
GUEST void h_set_flag(u64 mgr, u32 flag, int state) {
    u32 before = 0;
    bool track = g_capture_atomic.load(std::memory_order_relaxed) && o_get_flag && valid_ptr(mgr) && *PTR(u32, mgr + 0x1C) != 0;
    if (track) before = o_get_flag(mgr, flag, 1) & 1;
    o_set_flag(mgr, flag, state);
    if (!track) return;
    u32 after = state != 0 ? 1u : 0u;
    if (before == after) return;
    double t = double(process_time_us()) / 1e6;
    std::lock_guard lock(g_lock);
    // Si el mismo indicador acaba de cambiar, actualiza la entrada superior para no repetir líneas idénticas.
    if (!g_recent_flags.empty() && g_recent_flags.front().id == flag && t - g_recent_flags.front().when_s < 0.25) {
        g_recent_flags.front().to = g_recent_flags.front().now = u8(after);
        g_recent_flags.front().when_s = t;
        return;
    }
    g_recent_flags.push_front({flag, u8(before), u8(after), u8(after), t});
    if (g_recent_flags.size() > kMaxRecentFlags) g_recent_flags.pop_back();
}

struct PlayerPtrs {
    u64 wcm = 0, player = 0, phys = 0, data = 0;
    WarpFn warp = nullptr;
};

PlayerPtrs resolve_player(Module* mod) {
    PlayerPtrs o;
    if (!mod || !mod->base) return o;
    u8* base = mod->base;
    o.wcm = *PTR(u64, base + kRvaWorldChr);
    if (!valid_ptr(o.wcm)) return {};
    o.player = *PTR(u64, o.wcm + 0x60);
    if (!valid_ptr(o.player)) return o;
    u64 p1 = *PTR(u64, o.player + 0x58);
    u64 chr = valid_ptr(p1) ? *PTR(u64, p1 + 0x8) : 0;
    u64 bag = valid_ptr(chr) ? *PTR(u64, chr + 0x3B0) : 0;
    if (!valid_ptr(bag)) return {};
    u64 phys = *PTR(u64, bag + 0x68);
    u64 data = *PTR(u64, bag + 0x20);
    if (!valid_ptr(phys) || !valid_ptr(data)) return {};
    o.phys = phys, o.data = data;
    u64 vt = *PTR(u64, o.player);
    if (vt >= u64(base) && vt + 0x600 <= u64(base) + mod->size) {
        u64 fn = *PTR(u64, vt + 0x5F8);
        if (fn >= u64(base) && fn < u64(base) + mod->size) o.warp = reinterpret_cast<WarpFn>(fn);
    }
    return o;
}

void camera_basis(u8* base, u64 phys, float& fx, float& fz, float& rx, float& rz) {
    fx = 0, fz = 1;
    bool got = false;
    u64 root = *PTR(u64, base + kRvaCamRoot);
    u64 c1 = valid_ptr(root) ? *PTR(u64, root + 0x18) : 0;
    u64 c2 = valid_ptr(c1) ? *PTR(u64, c1 + 0x10) : 0;
    if (valid_ptr(c2)) {
        const float* cz = PTR(const float, c2 + 0x30);
        float vx = -cz[0], vz = -cz[2], len = std::hypot(vx, vz);
        if (len > 1e-4f && std::isfinite(len)) fx = vx / len, fz = vz / len, got = true;
    }
    if (!got && valid_ptr(phys)) {
        float yaw = *PTR(const float, phys + 0x1D4);
        if (std::isfinite(yaw)) fx = std::sin(yaw), fz = std::cos(yaw);
    }
    rx = -fz, rz = fx;  // forward × (0, 1, 0) en ejes diestros
}

void apply_cheat_byte(u8* base, int id, bool on) {
    if (!valid_ptr(*PTR(u64, base + kRvaWorldDbg))) return;
    u8 v = on ? 1 : 0;
    *PTR(u8, base + kCheatRva[id]) = v;
    if (id == kNoGoods) {  // balas + flechas + usos mágicos juntos
        *PTR(u8, base + 0x553E88C) = v;
        *PTR(u8, base + 0x553E88D) = v;
    }
}

// ---- Estructura de pestañas y filas del menú
constexpr int kTabCount = 4;
const wchar_t* const kTabNames[kTabCount] = {L"Posición", L"Jugador y mundo", L"Eventos", L"Gráficos y partida"};

enum RowId {
    // Pestaña 0: Posición
    rFly, rFlySpeed, rNudgeFwd, rNudgeY, rNudgeX, rNudgeZ, rSlot, rSlotSave, rSlotGo, rRecord,
    // Pestaña 1: Jugador y mundo
    rHeal, rNoDead, rExterm, rNoStam, rNoGoods, rHide, rSilence, rAiFreeze, rNoAtk, rNoMove, rAllNoDead,
    // Pestaña 2: Eventos
    rFlagEdit, rFlagToggle, rFlagCapture, rFlagClear, rFlagRecent0,
    // Pestaña 3: Gráficos y partida
    rSaveFreeze = 100, rOverlay, rWaterBias, rReflectSky, rFogDepth, rIdleTargets, rAllVis,
    rQuerySync, rRingColdFix, rFogClearFix, rMipSmooth, rMarkFault, rDumpFrame
};

std::vector<int> rows_for_tab(int tab, size_t recent_count) {
    switch (tab) {
    case 0: return {rFly, rFlySpeed, rNudgeFwd, rNudgeY, rNudgeX, rNudgeZ, rSlot, rSlotSave, rSlotGo, rRecord};
    case 1: return {rHeal, rNoDead, rExterm, rNoStam, rNoGoods, rHide, rSilence, rAiFreeze, rNoAtk, rNoMove, rAllNoDead};
    case 2: {
        std::vector<int> v = {rFlagEdit, rFlagToggle, rFlagCapture, rFlagClear};
        size_t show = std::min<size_t>(recent_count, 6);
        for (size_t i = 0; i < show; i++) v.push_back(rFlagRecent0 + int(i));
        return v;
    }
    case 3: return {rSaveFreeze, rOverlay, rWaterBias, rReflectSky, rFogDepth, rIdleTargets, rAllVis,
                    rQuerySync, rRingColdFix, rFogClearFix, rMipSmooth, rMarkFault, rDumpFrame};
    }
    return {};
}

void push_mutation(Cmd c) {
    savedata_auto_freeze();
    g_cmds.push_back(c);
}

void adjust_digit(int delta) {
    static constexpr u32 kPow10[8] = {10000000u, 1000000u, 100000u, 10000u, 1000u, 100u, 10u, 1u};
    u32 p = kPow10[std::clamp(g_digit_cursor, 0, 7)];
    u32 d = (g_inspect_flag / p) % 10;
    u32 nd = u32((int(d) + delta + 10) % 10);
    g_inspect_flag = g_inspect_flag - d * p + nd * p;
}

void activate_row(int rid, int step) {  // step: -1 izquierda, +1 derecha, 0 aceptar (A / Intro)
    switch (rid) {
    case rFly:
        savedata_auto_freeze();
        g_free_fly = !g_free_fly;
        g_fly_pos_ready = false;
        logf("debug: vuelo libre %s", g_free_fly ? "activado" : "desactivado");
        notify_unlocked(g_free_fly ? L"Vuelo libre activo: cierra con B y usa palanca izq. + L2/R2 (B acelera)" : L"Vuelo libre desactivado");
        break;
    case rFlySpeed:
        g_fly_speed_idx = (g_fly_speed_idx + (step ? step : 1) + 3) % 3;
        break;
    case rNudgeFwd: {
        float d = step < 0 ? -1.0f : step > 0 ? 5.0f : 2.0f;
        push_mutation({CmdKind::NudgeLocal, 0, 0, {0, 0, d}});
        break;
    }
    case rNudgeY: {
        float d = step < 0 ? -1.0f : step > 0 ? 5.0f : 2.0f;
        push_mutation({CmdKind::NudgeWorld, 0, 0, {0, d, 0}});
        break;
    }
    case rNudgeX: {
        float d = step < 0 ? -1.0f : step > 0 ? 1.0f : 3.0f;
        push_mutation({CmdKind::NudgeWorld, 0, 0, {d, 0, 0}});
        break;
    }
    case rNudgeZ: {
        float d = step < 0 ? -1.0f : step > 0 ? 1.0f : 3.0f;
        push_mutation({CmdKind::NudgeWorld, 0, 0, {0, 0, d}});
        break;
    }
    case rSlot:
        g_slot = (g_slot + (step ? step : 1) + kBookmarks) % kBookmarks;
        break;
    case rSlotSave:
        if (!step) {
            if (!g_snap.player_ok) { notify_unlocked(L"Todavía no hay jugador cargado en el mundo"); break; }
            g_bookmarks[size_t(g_slot)] = {true, g_snap.map, {g_snap.pos[0], g_snap.pos[1], g_snap.pos[2]}, g_snap.yaw_deg * (3.14159265f / 180.0f)};
            save_bookmarks();
            logf("debug: ranura %d guardada en %s (%.2f, %.2f, %.2f)", g_slot + 1, g_snap.map.c_str(), g_snap.pos[0], g_snap.pos[1], g_snap.pos[2]);
            notify_unlocked(L"Posición guardada en la ranura " + std::to_wstring(g_slot + 1));
        }
        break;
    case rRecord:
        if (!step) {
            g_opt.record_route = !g_opt.record_route;
            logf("debug: grabar recorrido %s", g_opt.record_route ? "activado" : "desactivado");
            notify_unlocked(g_opt.record_route ? L"Grabando el recorrido en out\\route-rec.tsv" : L"Grabación del recorrido parada");
        }
        break;
    case rSlotGo:
        if (!step) {
            const Bookmark& b = g_bookmarks[size_t(g_slot)];
            if (!b.used) { notify_unlocked(L"La ranura " + std::to_wstring(g_slot + 1) + L" está vacía"); break; }
            push_mutation({CmdKind::WarpAbs, 0, 0, {b.pos[0], b.pos[1], b.pos[2]}, b.yaw});
            notify_unlocked(L"Saltando a la ranura " + std::to_wstring(g_slot + 1));
        }
        break;

    case rHeal:
        if (!step) push_mutation({CmdKind::Heal}), notify_unlocked(L"Vida y energía restauradas al máximo");
        break;
    case rNoDead: case rExterm: case rNoStam: case rNoGoods: case rHide:
    case rSilence: case rAiFreeze: case rNoAtk: case rNoMove: case rAllNoDead: {
        int cid = rid - rNoDead;
        bool next = !g_snap.cheats[cid];
        g_snap.cheats[cid] = next;
        push_mutation({CmdKind::SetCheat, u32(cid), next ? 1 : 0});
        break;
    }

    case rFlagEdit:
        if (step < 0) g_digit_cursor = (g_digit_cursor + 7) % 8;
        else if (step > 0) g_digit_cursor = (g_digit_cursor + 1) % 8;
        else g_editing_digits = !g_editing_digits;
        break;
    case rFlagToggle:
        if (!g_snap.flags_ok) { notify_unlocked(L"Gestor de indicadores aún no disponible"); break; }
        if (step < 0) push_mutation({CmdKind::SetFlag, g_inspect_flag, 0});
        else if (step > 0) push_mutation({CmdKind::SetFlag, g_inspect_flag, 1});
        else push_mutation({CmdKind::ToggleFlag, g_inspect_flag, 0});
        break;
    case rFlagCapture:
        g_capture_flags = !g_capture_flags;
        g_capture_atomic.store(g_capture_flags, std::memory_order_relaxed);
        break;
    case rFlagClear:
        if (!step) g_recent_flags.clear(), notify_unlocked(L"Historial de cambios recientes limpiado");
        break;

    case rSaveFreeze:
        savedata_user_toggle_freeze();
        break;
    case rOverlay:
        g_opt.overlay = (g_opt.overlay + (step ? step : 1) + 4) % 4;
        break;
    case rWaterBias: {
        static const int kBias[] = {0, 2, 4, 8, 16, 32, 64};
        int at = 0;
        while (at < 6 && kBias[at] < g_opt.water_bias) at++;
        g_opt.water_bias = kBias[(at + (step ? step : 1) + 7) % 7];
        logf("debug: water_bias = %d", g_opt.water_bias);
        break;
    }
    case rReflectSky:
        g_opt.no_reflect_sky = !g_opt.no_reflect_sky;
        logf("debug: no_reflect_sky = %d", int(g_opt.no_reflect_sky));
        break;
    case rFogDepth:
        g_opt.fog_depth = !g_opt.fog_depth;
        logf("debug: fog_depth = %d", int(g_opt.fog_depth));
        break;
    case rIdleTargets:
        g_opt.idle_targets = !g_opt.idle_targets;
        logf("debug: idle_targets = %d", int(g_opt.idle_targets));
        break;
    case rAllVis:
        g_opt.all_visible = !g_opt.all_visible;
        logf("debug: all_visible = %d", int(g_opt.all_visible));
        break;
    case rQuerySync:
        g_opt.query_sync = !g_opt.query_sync;
        logf("debug: query_sync = %d", int(g_opt.query_sync));
        break;
    case rRingColdFix:
        g_opt.ring_cold_fix = !g_opt.ring_cold_fix;
        logf("debug: ring_cold_fix = %d", int(g_opt.ring_cold_fix));
        break;
    case rFogClearFix:
        g_opt.fog_clear_fix = !g_opt.fog_clear_fix;
        logf("debug: fog_clear_fix = %d", int(g_opt.fog_clear_fix));
        break;
    case rMipSmooth:
        g_opt.mip_smooth = !g_opt.mip_smooth;
        logf("debug: mip_smooth = %d", int(g_opt.mip_smooth));
        break;
    case rMarkFault:
        if (!step) {
            g_open = g_editing_digits = false;  // cierra antes para que la captura salga limpia sin el menú encima
            mark_fault();
            logf("debug: marca de fallo pedida desde el menú");
        }
        break;
    case rDumpFrame:
        if (!step) {
            g_open = g_editing_digits = false;
            g_live_dump = true;
            logf("debug: volcado de fotograma D3D11 pedido desde el menú");
        }
        break;
    default:
        if (rid >= rFlagRecent0 && rid < rFlagRecent0 + 16) {
            size_t idx = size_t(rid - rFlagRecent0);
            if (idx < g_recent_flags.size()) {
                u32 fid = g_recent_flags[idx].id;
                g_inspect_flag = fid;
                if (step < 0) push_mutation({CmdKind::SetFlag, fid, 0});
                else if (step > 0) push_mutation({CmdKind::SetFlag, fid, 1});
                else push_mutation({CmdKind::ToggleFlag, fid, 0});
            }
        }
        break;
    }
}

void switch_tab(int delta) {
    g_tab = (g_tab + delta + kTabCount) % kTabCount;
    g_row = 0, g_editing_digits = false;
}

std::wstring fmt_num(double v, int dec) {
    wchar_t b[32];
    swprintf(b, 32, L"%.*f", dec, v);
    for (wchar_t* p = b; *p; p++) if (*p == L'.') *p = L',';
    return b;
}

std::wstring flag_digits_text(u32 id, int cursor, bool editing) {
    wchar_t d[9];
    swprintf(d, 9, L"%08u", id % 100000000u);
    std::wstring out;
    for (int i = 0; i < 8; i++) {
        if (i) out += L' ';
        if (i == cursor) out += editing ? L"[" + std::wstring(1, d[i]) + L"]" : L"‹" + std::wstring(1, d[i]) + L"›";
        else out += d[i];
    }
    return out;
}

}  // namespace

void debug_install() {
    std::lock_guard lock(g_lock);
    load_bookmarks();
    load_flag_names();
    o_set_flag = reinterpret_cast<SetFlagFn>(hook_function(kRvaSetFlag, reinterpret_cast<void*>(h_set_flag)));
    Module* mod = module_by_id(1);
    if (mod && mod->base) o_get_flag = reinterpret_cast<GetFlagFn>(mod->base + kRvaGetFlag);
    logf("debug: listo (F2%s)", g_opt.play ? ", apagado con --play" : "");
}

void debug_release() {
    std::lock_guard lock(g_lock);
    release_rt_unlocked();
}

void debug_overlay_info(DebugOverlayInfo& out) {
    out = {};
    out.frozen = savedata_frozen();
    std::lock_guard lock(g_lock);
    out.flying = g_free_fly;
    out.player_ok = g_snap.player_ok;
    snprintf(out.map, sizeof out.map, "%s", g_snap.map.c_str());
    out.pos[0] = g_snap.pos[0], out.pos[1] = g_snap.pos[1], out.pos[2] = g_snap.pos[2];
    out.yaw_deg = g_snap.yaw_deg;
    for (int i = 0; i < kCheatCount; i++)
        if (g_snap.cheats[i]) out.active_cheats++;
}

bool debug_open() {
    std::lock_guard lock(g_lock);
    return g_open;
}

bool debug_flying() {
    std::lock_guard lock(g_lock);
    return !g_open && g_free_fly;
}

void debug_set_open(bool open) {
    std::lock_guard lock(g_lock);
    if (open && g_opt.play) return;  // #165: el jugador no ve el menú de depuración
    if (g_open == open) return;
    g_open = open;
    if (!open) g_editing_digits = false;
    logf("debug: menú %s", open ? "abierto" : "cerrado");
}

void debug_pad_fly(const PadState& pad) {
    std::lock_guard lock(g_lock);
    g_fly_pad = pad;
}

bool debug_pad_nav(u32 down) {
    std::lock_guard lock(g_lock);
    auto rows = rows_for_tab(g_tab, g_recent_flags.size());
    if (g_row >= int(rows.size())) g_row = std::max(0, int(rows.size()) - 1);
    if (g_editing_digits) {
        if (down & (kCircle | kCross)) g_editing_digits = false;
        else if (down & kLeft) g_digit_cursor = (g_digit_cursor + 7) % 8;
        else if (down & kRight) g_digit_cursor = (g_digit_cursor + 1) % 8;
        else if (down & kUp) adjust_digit(+1);
        else if (down & kDown) adjust_digit(-1);
        else if (down & kSquare) activate_row(rFlagToggle, 0);
        return true;
    }
    if (down & kCircle) return false;  // pide cerrar el menú
    if (down & kL1) { switch_tab(-1); return true; }
    if (down & kR1) { switch_tab(+1); return true; }
    if (rows.empty()) return true;
    int n = int(rows.size()), rid = rows[size_t(g_row)];
    if (down & kUp) g_row = (g_row + n - 1) % n;
    else if (down & kDown) g_row = (g_row + 1) % n;
    else if (down & kLeft) activate_row(rid, -1);
    else if (down & kRight) activate_row(rid, +1);
    else if (down & kCross) activate_row(rid, 0);
    else if ((down & kSquare) && g_tab == 2) activate_row(rid >= rFlagRecent0 ? rid : rFlagToggle, 0);
    return true;
}

bool debug_key(UINT msg, WPARAM wp) {
    std::lock_guard lock(g_lock);
    if (!g_open) return false;
    auto rows = rows_for_tab(g_tab, g_recent_flags.size());
    if (g_row >= int(rows.size())) g_row = std::max(0, int(rows.size()) - 1);
    int rid = rows.empty() ? -1 : rows[size_t(g_row)];

    if (msg == WM_CHAR) {
        if (g_tab == 2 && rid == rFlagEdit && wp >= '0' && wp <= '9') {
            g_inspect_flag = (g_inspect_flag * 10 + u32(wp - '0')) % 100000000u;
            return true;
        }
        return true;
    }
    if (msg != WM_KEYDOWN) return false;

    if (g_tab == 2 && rid == rFlagEdit && wp == VK_BACK) {
        g_inspect_flag /= 10;
        return true;
    }
    if (g_editing_digits) {
        if (wp == VK_ESCAPE || wp == VK_RETURN) g_editing_digits = false;
        else if (wp == VK_LEFT) g_digit_cursor = (g_digit_cursor + 7) % 8;
        else if (wp == VK_RIGHT) g_digit_cursor = (g_digit_cursor + 1) % 8;
        else if (wp == VK_UP) adjust_digit(+1);
        else if (wp == VK_DOWN) adjust_digit(-1);
        else if (wp == VK_SPACE) activate_row(rFlagToggle, 0);
        return true;
    }
    if (wp == VK_ESCAPE || wp == VK_BACK) {
        g_open = false, logf("debug: menú cerrado");
        return true;
    }
    if (wp == VK_TAB) switch_tab(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
    else if (wp == VK_PRIOR || wp == 'Q') switch_tab(-1);
    else if (wp == VK_NEXT || wp == 'E') switch_tab(+1);
    else if (!rows.empty()) {
        int n = int(rows.size());
        if (wp == VK_UP) g_row = (g_row + n - 1) % n;
        else if (wp == VK_DOWN) g_row = (g_row + 1) % n;
        else if (wp == VK_LEFT) activate_row(rid, -1);
        else if (wp == VK_RIGHT) activate_row(rid, +1);
        else if (wp == VK_RETURN || wp == VK_SPACE) activate_row(rid, 0);
    }
    return true;
}

// Corre en el hilo principal del juego (h_task_run en cg2.cpp), con el TLS del invitado puesto.
void debug_tick(float dt) {
    Module* mod = module_by_id(1);
    if (!mod || !mod->base) return;
    u8* base = mod->base;

    std::vector<Cmd> cmds;
    bool flying = false, menu_open = false;
    int fly_speed_idx = 0;
    PadState pad{};
    u32 inspect_id = 0;
    {
        std::lock_guard lock(g_lock);
        cmds.swap(g_cmds);
        flying = g_free_fly, menu_open = g_open, fly_speed_idx = g_fly_speed_idx;
        pad = g_fly_pad, inspect_id = g_inspect_flag;
    }

    if (!g_opt.cheats.empty()) {  // --cheats: los interruptores del menú, puestos desde el arranque (pruebas, #74)
        static const char* names[kCheatCount] = {"nodead", "exterminate", "nostamina", "nogoods", "hide", "silence", "aifreeze", "noattack", "nomove", "allnodead"};
        static u32 told;
        for (int i = 0; i < kCheatCount; i++)
            if (("," + g_opt.cheats + ",").find("," + std::string(names[i]) + ",") != std::string::npos && valid_ptr(*PTR(u64, base + kRvaWorldDbg)) &&
                !*PTR(u8, base + kCheatRva[i]))
                apply_cheat_byte(base, i, true), told++ < 20 ? logf("debug: --cheats %s", names[i]) : void();
    }
    PlayerPtrs p = resolve_player(mod);
    u64 ev_guard = *PTR(u64, base + kRvaEventGuard);
    u64 ev_mgr = ev_guard ? *PTR(u64, base + kRvaEventMan) : 0;
    bool ev_ok = o_get_flag && o_set_flag && valid_ptr(ev_mgr) && *PTR(u32, ev_mgr + 0x1C) != 0;

    // 0. Pruebas (#112), solo con --live: órdenes en OUT\debug-cmd.txt, una por línea («warp X Y Z [grados]», «heal»,
    // «flag N 0|1»: con los de viaje, el juego lleva a una lámpara o al Sueño), que se leen y se borran; y la posición
    // del jugador en OUT\player.txt («mapa X Y Z grados»), cada 10 fotogramas.
    static u32 frame;
    if (g_opt.live && ++frame % 10 == 0) {
        std::wstring path = g_opt.out + L"\\debug-cmd.txt";
        if (FILE* f = _wfopen(path.c_str(), L"rb")) {
            char line[256];
            while (fgets(line, sizeof line, f)) {
                float x, y, z, deg = NAN;
                unsigned id;
                int on;
                if (sscanf(line, "warp %f %f %f %f", &x, &y, &z, &deg) >= 3)
                    cmds.push_back({CmdKind::WarpAbs, 0, 0, {x, y, z}, std::isfinite(deg) ? deg * (3.14159265f / 180.0f) : NAN});
                else if (sscanf(line, "flag %u %d", &id, &on) == 2) cmds.push_back({CmdKind::SetFlag, id, on != 0});
                else if (!strncmp(line, "heal", 4)) cmds.push_back({CmdKind::Heal});
                else logf("debug: orden desconocida en debug-cmd.txt: %s", line);
            }
            fclose(f);
            _wremove(path.c_str());
        }
        if (FILE* f = _wfopen((g_opt.out + L"\\player.txt").c_str(), L"wb")) {
            fprintf(f, "%s %.2f %.2f %.2f %.1f\n", g_snap.map.empty() ? "-" : g_snap.map.c_str(), g_snap.pos[0], g_snap.pos[1], g_snap.pos[2], g_snap.yaw_deg);
            fclose(f);
        }
    }

    // Grabar recorrido (#112): una línea por metro andado o mapa nuevo, y otra por cada pulsación de A / ✕ con el menú
    // cerrado: «segundos mapa X Y Z grados [interactuar]», en OUT\route-rec.tsv (se añade; tools/nav/recorded.py la lee).
    if (g_opt.record_route && !menu_open && !g_snap.map.empty() && g_snap.map != "sin mapa") {
        static float last[3] = {1e9f, 1e9f, 1e9f};
        static std::string last_map;
        static bool was_down;
        bool down = (pad_seen_buttons() & 0x4000) != 0, press = down && !was_down;
        was_down = down;
        const float* q = g_snap.pos;
        float moved = std::hypot(q[0] - last[0], q[2] - last[2]) + std::fabs(q[1] - last[1]);
        if (moved >= 1.0f || g_snap.map != last_map || press) {
            if (FILE* f = _wfopen((g_opt.out + L"\\route-rec.tsv").c_str(), L"ab")) {
                fprintf(f, "%.2f\t%s\t%.2f\t%.2f\t%.2f\t%.1f%s\n", process_time_us() / 1e6, g_snap.map.c_str(), q[0], q[1], q[2], g_snap.yaw_deg,
                        press ? "\tinteractuar" : "");
                fclose(f);
            }
            memcpy(last, q, sizeof last), last_map = g_snap.map;
        }
    }

    // 1. Órdenes encoladas desde la interfaz
    for (const Cmd& c : cmds) {
        switch (c.kind) {
        case CmdKind::WarpAbs:
            if (p.phys && p.warp) {
                alignas(16) float pos[4] = {c.v[0], c.v[1], c.v[2], 1.0f};
                alignas(16) float rot[4];
                memcpy(rot, PTR(const void, p.phys + 0x1D0), 16);
                if (std::isfinite(c.yaw)) rot[1] = c.yaw;
                p.warp(p.player, pos, rot, 0);
                std::lock_guard lock(g_lock);
                memcpy(g_fly_pos, pos, 16), g_fly_pos_ready = true;
                logf("debug: salto a (%.2f, %.2f, %.2f)", pos[0], pos[1], pos[2]);
            }
            break;
        case CmdKind::NudgeLocal:
        case CmdKind::NudgeWorld:
            if (p.phys && p.warp) {
                alignas(16) float pos[4], rot[4];
                memcpy(pos, PTR(const void, p.phys + 0x1E0), 16);
                memcpy(rot, PTR(const void, p.phys + 0x1D0), 16);
                if (c.kind == CmdKind::NudgeLocal) {
                    float fx, fz, rx, rz;
                    camera_basis(base, p.phys, fx, fz, rx, rz);
                    pos[0] += fx * c.v[2] + rx * c.v[0];
                    pos[1] += c.v[1];
                    pos[2] += fz * c.v[2] + rz * c.v[0];
                } else {
                    pos[0] += c.v[0], pos[1] += c.v[1], pos[2] += c.v[2];
                }
                p.warp(p.player, pos, rot, 0);
                std::lock_guard lock(g_lock);
                memcpy(g_fly_pos, pos, 16), g_fly_pos_ready = true;
                logf("debug: posición movida a (%.2f, %.2f, %.2f)", pos[0], pos[1], pos[2]);
            }
            break;
        case CmdKind::Heal:
            if (p.data) {
                *PTR(i32, p.data + 0xF8) = *PTR(i32, p.data + 0xFC);
                *PTR(i32, p.data + 0x134) = *PTR(i32, p.data + 0x138);
                logf("debug: vida (%d) y energía (%d) al máximo", *PTR(i32, p.data + 0xFC), *PTR(i32, p.data + 0x138));
            }
            break;
        case CmdKind::SetCheat:
            if (c.id < kCheatCount) {
                apply_cheat_byte(base, int(c.id), c.val != 0);
                if (c.id == kNoDead && p.data) {
                    u16& mask = *PTR(u16, p.data + 0x200);
                    mask = c.val ? u16(mask | 4u) : u16(mask & ~4u);
                }
                logf("debug: interruptor %u = %d", c.id, c.val);
            }
            break;
        case CmdKind::ToggleFlag:
        case CmdKind::SetFlag:
            if (ev_ok) {
                int next = c.kind == CmdKind::SetFlag ? c.val : int((o_get_flag(ev_mgr, c.id, 1) & 1) ^ 1);
                h_set_flag(ev_mgr, c.id, next);  // pasa por h_set_flag para que quede anotado en el registro en vivo
                logf("debug: indicador %u = %d", c.id, next);
            } else {
                logf("debug: indicador %u sin cambiar: los eventos no están listos", c.id);
            }
            break;
        }
    }

    // 2. Vuelo libre continuo (noclip sobre el proxy de Havok usando la ranura virtual +0x5f8)
    if (p.phys && p.warp) {
        if (flying) {
            alignas(16) float rot[4];
            memcpy(rot, PTR(const void, p.phys + 0x1D0), 16);
            float step_dt = std::clamp(dt, 1.0f / 120.0f, 0.1f);
            float fx, fz, rx, rz;
            camera_basis(base, p.phys, fx, fz, rx, rz);
            {
                std::lock_guard lock(g_lock);
                if (!g_fly_pos_ready) {
                    memcpy(g_fly_pos, PTR(const void, p.phys + 0x1E0), 16);
                    g_fly_pos[3] = 1.0f, g_fly_pos_ready = true;
                }
                if (!g_had_fall_cam) g_saved_fall_cam = *PTR(u8, p.wcm + 0x68), g_had_fall_cam = true;
                *PTR(u8, p.phys + 0x390) = 1;  // evita muerte por caída acumulada (0x8018c1f10)
                *PTR(u8, p.wcm + 0x68) = 0;    // apaga cámara de caída mortal
                if (!menu_open) {
                    float lx = (int(pad.sticks[0]) - 128) / 127.5f;
                    float ly = (128 - int(pad.sticks[1])) / 127.5f;  // adelante = +1
                    if (std::fabs(lx) < 0.12f) lx = 0;
                    if (std::fabs(ly) < 0.12f) ly = 0;
                    float up = (float(pad.r2) - float(pad.l2)) / 255.0f;
                    if (std::fabs(up) < 0.08f) up = 0;
                    float speed = kFlySpeeds[std::clamp(fly_speed_idx, 0, 2)] * ((pad.buttons & kCircle) ? 2.5f : 1.0f);
                    g_fly_pos[0] += (fx * ly + rx * lx) * speed * step_dt;
                    g_fly_pos[1] += up * speed * step_dt;
                    g_fly_pos[2] += (fz * ly + rz * lx) * speed * step_dt;
                }
            }
            alignas(16) float target[4];
            {
                std::lock_guard lock(g_lock);
                memcpy(target, g_fly_pos, 16);
            }
            p.warp(p.player, target, rot, 0);
        } else {
            std::lock_guard lock(g_lock);
            if (g_fly_pos_ready || g_had_fall_cam) {
                *PTR(u8, p.phys + 0x390) = 0;
                if (g_had_fall_cam) *PTR(u8, p.wcm + 0x68) = g_saved_fall_cam, g_had_fall_cam = false;
                g_fly_pos_ready = false;
            }
        }
    }

    // 3. Foto del estado en vivo para que la interfaz dibuje sin tocar punteros del juego desde Present
    Snapshot s;
    if (p.phys && p.data) {
        s.player_ok = true;
        const float* pos = PTR(const float, p.phys + 0x1E0);
        s.pos[0] = pos[0], s.pos[1] = pos[1], s.pos[2] = pos[2];
        s.yaw_deg = *PTR(const float, p.phys + 0x1D4) * (180.0f / 3.14159265f);
        s.hp = *PTR(const i32, p.data + 0xF8), s.max_hp = *PTR(const i32, p.data + 0xFC);
        s.stamina = *PTR(const i32, p.data + 0x134), s.max_stamina = *PTR(const i32, p.data + 0x138);
    }
    u64 fa = *PTR(u64, base + kRvaFieldArea);
    if (valid_ptr(fa)) {
        u32 m = *PTR(const u32, fa + 0xA7C);
        if (m && m != 0xFFFFFFFFu) {
            char mb[24];
            snprintf(mb, sizeof mb, "m%02u_%02u_%02u_%02u", m >> 24 & 0xFF, m >> 16 & 0xFF, m >> 8 & 0xFF, m & 0xFF);
            s.map = mb;
        }
    }
    if (valid_ptr(*PTR(u64, base + kRvaWorldDbg))) {
        for (int i = 0; i < kCheatCount; i++)
            s.cheats[i] = valid_byte_ptr(u64(base + kCheatRva[i])) && *PTR(const u8, base + kCheatRva[i]) != 0;
    }
    s.flags_ok = ev_ok;
    if (ev_ok) s.inspected_val = int(o_get_flag(ev_mgr, inspect_id, 1) & 1);

    std::lock_guard lock(g_lock);
    if (ev_ok && g_open && g_tab == 2) {
        size_t lim = std::min<size_t>(g_recent_flags.size(), 6);
        for (size_t i = 0; i < lim; i++) g_recent_flags[i].now = u8(o_get_flag(ev_mgr, g_recent_flags[i].id, 1) & 1);
    }
    g_snap = std::move(s);
}

void debug_draw(ID3D11Texture2D* back) {
    enum Tone { tPlain, tOn, tOff, tWarn, tAccent };
    struct Line { std::wstring label, tag, value, help; Tone tone = tPlain; bool arrows = false; };

    std::vector<Line> lines;
    int tab = 0, row = 0;
    bool xbox = icons_use_xbox(), editing = false, frozen = savedata_frozen(), flying = false;
    Snapshot snap;
    std::wstring notice;

    static ID2D1Factory* factory;
    static IDWriteFactory* dw;
    static IDWriteTextFormat *title, *tab_fmt, *text, *mono, *small;

    {
        std::lock_guard lock(g_lock);
        if (!g_open) {
            release_rt_unlocked();
            return;
        }
        snap = g_snap, tab = g_tab, editing = g_editing_digits, flying = g_free_fly;
        if (g_notice_until && process_time_us() < g_notice_until) notice = g_notice;
        double now_s = double(process_time_us()) / 1e6;

        auto rids = rows_for_tab(g_tab, g_recent_flags.size());
        if (g_row >= int(rids.size())) g_row = std::max(0, int(rids.size()) - 1);
        row = g_row;

        auto flag_label = [&](u32 id) -> std::wstring {
            auto it = g_flag_names.find(id);
            if (it == g_flag_names.end()) return L"";
            return it->second.size() > 42 ? it->second.substr(0, 41) + L"…" : it->second;
        };

        for (int rid : rids) {
            Line ln;
            switch (rid) {
            case rFly:
                ln = {L"Vuelo libre (atravesar muros)", L"", g_free_fly ? L"Sí" : L"No",
                      L"Mueve al cazador libremente por el aire y a través de puertas o paredes. Con el menú cerrado: palanca izq. mueve, R2 sube, L2 baja y B acelera.",
                      g_free_fly ? tOn : tOff, true};
                break;
            case rFlySpeed: {
                static const wchar_t* const kSpd[3] = {L"Normal (6 m/s)", L"Rápida (18 m/s)", L"Muy rápida (45 m/s)"};
                ln = {L"Velocidad de vuelo", L"", kSpd[g_fly_speed_idx],
                      L"Velocidad base del vuelo libre. Mantener pulsado B / ○ mientras vuelas multiplica la velocidad por 2,5.", tPlain, true};
                break;
            }
            case rNudgeFwd:
                ln = {L"Empujar según la cámara", L"", xbox ? L"← -1 m  ·  A +2 m  ·  → +5 m" : L"← -1 m  ·  ✕ +2 m  ·  → +5 m",
                      L"Desplaza al jugador en la dirección hacia la que mira la cámara: ideal para cruzar una verja cerrada o niebla.", tAccent, false};
                break;
            case rNudgeY:
                ln = {L"Empujar altura (eje Y)", L"", xbox ? L"← -1 m  ·  A +2 m  ·  → +5 m" : L"← -1 m  ·  ✕ +2 m  ·  → +5 m",
                      L"Sube o baja la altura del jugador al instante usando el desplazamiento nativo de Havok.", tPlain, false};
                break;
            case rNudgeX:
                ln = {L"Empujar eje X", L"", xbox ? L"← -1 m  ·  A +3 m  ·  → +1 m" : L"← -1 m  ·  ✕ +3 m  ·  → +1 m",
                      L"Ajuste fino en la coordenada X del mundo.", tPlain, false};
                break;
            case rNudgeZ:
                ln = {L"Empujar eje Z", L"", xbox ? L"← -1 m  ·  A +3 m  ·  → +1 m" : L"← -1 m  ·  ✕ +3 m  ·  → +1 m",
                      L"Ajuste fino en la coordenada Z del mundo.", tPlain, false};
                break;
            case rSlot: {
                const Bookmark& b = g_bookmarks[size_t(g_slot)];
                std::wstring desc = L"Ranura " + std::to_wstring(g_slot + 1);
                if (b.used) desc += L" (" + widen(b.map) + L": " + fmt_num(b.pos[0], 1) + L", " + fmt_num(b.pos[1], 1) + L", " + fmt_num(b.pos[2], 1) + L")";
                else desc += L" (vacía)";
                ln = {L"Punto guardado", L"", desc,
                      L"6 ranuras persistentes en bookmarks.tsv para volver en un toque al punto exacto donde pruebas un shader o evento.",
                      b.used ? tPlain : tOff, true};
                break;
            }
            case rSlotSave:
                ln = {L"Guardar posición actual en la ranura", L"", xbox ? L"Pulsa A" : L"Pulsa ✕",
                      L"Guarda las coordenadas X, Y, Z, el ángulo y el mapa actual en la ranura elegida.", tAccent, false};
                break;
            case rRecord:
                ln = {L"Grabar recorrido", L"", g_opt.record_route ? L"Sí" : L"No",
                      L"Apunta por dónde vas (cada metro) y cada vez que pulsas A / ✕ en out\\route-rec.tsv, para que las pruebas repitan el camino (#112).",
                      g_opt.record_route ? tOn : tOff, true};
                break;
            case rSlotGo:
                ln = {L"Saltar a la posición de la ranura", L"", xbox ? L"Pulsa A" : L"Pulsa ✕",
                      L"Teletransporta al jugador a las coordenadas guardadas en la ranura elegida (dentro del mapa cargado).", tAccent, false};
                break;

            case rHeal:
                ln = {L"Curar vida y energía al máximo", L"",
                      snap.player_ok ? std::to_wstring(snap.hp) + L" / " + std::to_wstring(snap.max_hp) : L"—",
                      L"Rellena al instante la vida y la energía actuales en SprjChrDataModule.", tAccent, false};
                break;
            case rNoDead:
                ln = {L"Jugador inmortal (Player No Dead)", L"", snap.cheats[kNoDead] ? L"Sí" : L"No",
                      L"Impide que el cazador muera por daño o caídas (0x80553e888 y máscara +0x200).", snap.cheats[kNoDead] ? tOn : tOff, true};
                break;
            case rExterm:
                ln = {L"Matar de un golpe (Exterminate)", L"", snap.cheats[kExterminate] ? L"Sí" : L"No",
                      L"Cualquier impacto del jugador derrota al enemigo o jefe de un solo golpe (0x80553e889).", snap.cheats[kExterminate] ? tOn : tOff, true};
                break;
            case rNoStam:
                ln = {L"Energía infinita", L"", snap.cheats[kNoStamina] ? L"Sí" : L"No",
                      L"Correr, esquivar y atacar no consumen barra de energía (0x80553e88a).", snap.cheats[kNoStamina] ? tOn : tOff, true};
                break;
            case rNoGoods:
                ln = {L"Balas y consumibles sin gasto", L"", snap.cheats[kNoGoods] ? L"Sí" : L"No",
                      L"Disparar o usar herramientas de cazador no descuenta balas de mercurio (0x80553e88b..88d).", snap.cheats[kNoGoods] ? tOn : tOff, true};
                break;
            case rHide:
                ln = {L"Invisible para los enemigos", L"", snap.cheats[kHide] ? L"Sí" : L"No",
                      L"Los enemigos no detectan visualmente al jugador (Player Hide, 0x80553e88e).", snap.cheats[kHide] ? tOn : tOff, true};
                break;
            case rSilence:
                ln = {L"Pasos silenciosos", L"", snap.cheats[kSilence] ? L"Sí" : L"No",
                      L"Los enemigos no oyen pisadas ni ataques cercanos (Player Silence, 0x80553e88f).", snap.cheats[kSilence] ? tOn : tOff, true};
                break;
            case rAiFreeze:
                ln = {L"Congelar IA enemiga", L"", snap.cheats[kAiFreeze] ? L"Sí" : L"No",
                      L"Detiene la toma de decisiones de todos los enemigos (All No Update Ai, 0x80553e895).", snap.cheats[kAiFreeze] ? tOn : tOff, true};
                break;
            case rNoAtk:
                ln = {L"Enemigos sin atacar", L"", snap.cheats[kNoAttack] ? L"Sí" : L"No",
                      L"Los enemigos se mueven y siguen al jugador pero no inician ataques (0x80553e893).", snap.cheats[kNoAttack] ? tOn : tOff, true};
                break;
            case rNoMove:
                ln = {L"Enemigos clavados en el sitio", L"", snap.cheats[kNoMove] ? L"Sí" : L"No",
                      L"Impide que los enemigos se desplacen de su posición (All No Move, 0x80553e894).", snap.cheats[kNoMove] ? tOn : tOff, true};
                break;
            case rAllNoDead:
                ln = {L"Nadie muere (All No Dead)", L"", snap.cheats[kAllNoDead] ? L"Sí" : L"No",
                      L"Ni el jugador ni los enemigos pueden morir: útil para probar animaciones y efectos de combate (0x80553e890).", snap.cheats[kAllNoDead] ? tOn : tOff, true};
                break;

            case rFlagEdit: {
                std::wstring note = flag_label(g_inspect_flag);
                std::wstring st = !snap.flags_ok ? L" (sin gestor)" : snap.inspected_val == 1 ? L"  ·  ON (1)" : L"  ·  OFF (0)";
                ln = {L"Indicador", note,
                      flag_digits_text(g_inspect_flag, g_digit_cursor, g_editing_digits) + st,
                      g_editing_digits
                          ? L"Editando cifra: ↑↓ cambia el dígito marcado, ←→ mueve de cifra, X/Espacio conmuta 0↔1, A/B termina."
                          : L"Pulsa A para editar cifra a cifra con la cruceta, o escribe los números directamente con el teclado (0-9 y Retroceso).",
                      g_editing_digits ? tWarn : (snap.inspected_val == 1 ? tOn : tPlain), false};
                break;
            }
            case rFlagToggle:
                ln = {L"Cambiar estado del indicador", L"",
                      !snap.flags_ok ? L"no cargado" : (snap.inspected_val == 1 ? L"← 0 (OFF)  ·  actual: ON (1)" : L"actual: OFF (0)  ·  1 (ON) →"),
                      L"Conmuta el bit en SprjEventFlagMan (0x8013cfcc0): A alterna, ← fuerza 0 (OFF) y → fuerza 1 (ON).",
                      snap.inspected_val == 1 ? tOn : tAccent, false};
                break;
            case rFlagCapture:
                ln = {L"Monitor de eventos en vivo",
                      std::to_wstring(g_recent_flags.size()) + L" capturados",
                      g_capture_flags ? L"Capturando" : L"En pausa",
                      L"Intercepta cada cambio real 0→1 o 1→0 que ejecuta el juego mientras caminas o interactúas. Ponlo en pausa para congelar la lista.",
                      g_capture_flags ? tOn : tWarn, true};
                break;
            case rFlagClear:
                ln = {L"Limpiar lista de eventos recientes", L"", xbox ? L"Pulsa A" : L"Pulsa ✕",
                      L"Vacía la lista inferior para ver únicamente los indicadores que salten a partir de este momento.", tPlain, false};
                break;

            case rSaveFreeze:
                ln = {L"Congelar guardado de partida", L"", frozen ? L"Sí (partida protegida)" : L"No (guarda en disco)",
                      L"Redirige cualquier guardado del juego a OUT\\savedata-frozen para no alterar tu partida real. En --play se activa solo al tocar estado.",
                      frozen ? tOn : tWarn, true};
                break;
            case rOverlay: {
                static const wchar_t* const kOv[4] = {L"Oculto", L"Solo FPS", L"Completo (izquierda)", L"Completo (derecha)"};
                ln = {L"Panel de depuración en tiempo real", L"", kOv[std::clamp(g_opt.overlay, 0, 3)],
                      L"Muestra los FPS o la ventana completa con tiempos, 1% Low, CPU, memoria, D3D11 y mapa (a la derecha no tapa las barras de vida y energía).",
                      g_opt.overlay ? tOn : tOff, true};
                break;
            }
            case rWaterBias:
                ln = {L"Adelanto de agua (water_bias, #54)", L"", std::to_wstring(g_opt.water_bias),
                      L"Unidades de profundidad que se adelanta el agua pegada al suelo en caliente (0 lo desactiva).", g_opt.water_bias ? tOn : tOff, true};
                break;
            case rReflectSky:
                ln = {L"Quitar cielo en reflejo de agua (#54)", L"", g_opt.no_reflect_sky ? L"Sí" : L"No",
                      L"Oculta el cielo en el reflejo plano del agua para evitar destellos espurios.", g_opt.no_reflect_sky ? tOn : tOff, true};
                break;
            case rFogDepth:
                ln = {L"Niebla con profundidad de agua (#54)", L"", g_opt.fog_depth ? L"Sí" : L"No",
                      L"Suaviza la niebla contra la profundidad actualizada del agua para evitar cortes rectos (--fog-depth).", g_opt.fog_depth ? tOn : tWarn, true};
                break;
            case rIdleTargets:
                ln = {L"Quitar destinos sin salida (#62)", L"", g_opt.idle_targets ? L"Sí (como GCN)" : L"No (todos)",
                      L"Desenlaza en D3D11 los render targets a los que el pixel shader no escribe.", g_opt.idle_targets ? tOn : tWarn, true};
                break;
            case rAllVis:
                ln = {L"Consultas de visibilidad", L"", g_opt.all_visible ? L"Todo visible" : L"D3D11 normal",
                      L"Fuerza que todas las consultas de oclusión respondan «visible» para descartar fallos de culling.", g_opt.all_visible ? tWarn : tPlain, true};
                break;
            case rQuerySync:
                ln = {L"Sincronizar consultas diferidas (#143)", L"", g_opt.query_sync ? L"Sí" : L"No",
                      L"Espera a ExecuteCommandList antes de leer ID3D11Query en g_imm para no ocultar grupos con cuentas viejas.", g_opt.query_sync ? tOn : tWarn, true};
                break;
            case rRingColdFix:
                ln = {L"Anillos diferidos completos (#143)", L"", g_opt.ring_cold_fix ? L"Sí" : L"No",
                      L"En listas diferidas que abren un anillo sin descarte, descarta copiando [0..to) en vez de fallar con E_INVALIDARG.", g_opt.ring_cold_fix ? tOn : tWarn, true};
                break;
            case rFogClearFix:
                ln = {L"Proteger profundidad tras ClearDSV (#143)", L"", g_opt.fog_clear_fix ? L"Sí" : L"No",
                      L"Evita que luces diferidas o calcomanías pisen la copia de profundidad de escena con un DSV recién limpiado.", g_opt.fog_clear_fix ? tOn : tWarn, true};
                break;
            case rMipSmooth:
                ln = {L"Suavizado trilineal de mips (#143)", L"", g_opt.mip_smooth ? L"Sí" : L"No",
                      L"Con anisótropo activo, pasa a trilineal/anisótropo los muestreadores secundarios con mips por punto o sesgo positivo.", g_opt.mip_smooth ? tOn : tWarn, true};
                break;
            case rMarkFault:
                ln = {L"Marcar fallo ahora (OUT\\marks)", L"", xbox ? L"Pulsa A" : L"Pulsa ✕",
                      L"Cierra el menú y guarda en el siguiente fotograma captura limpia, últimas 10 miniaturas, cámara y volcado D3D11 (#58).", tAccent, false};
                break;
            case rDumpFrame:
                ln = {L"Volcar fotograma D3D11 (OUT\\rt)", L"", xbox ? L"Pulsa A" : L"Pulsa ✕",
                      L"Cierra el menú y vuelca dos fotogramas limpios con todos los destinos de dibujo y constantes.", tAccent, false};
                break;

            default:
                if (rid >= rFlagRecent0) {
                    size_t idx = size_t(rid - rFlagRecent0);
                    if (idx < g_recent_flags.size()) {
                        const FlagEvent& ev = g_recent_flags[idx];
                        double ago = std::max(0.0, now_s - ev.when_s);
                        std::wstring note = flag_label(ev.id);
                        std::wstring tag = L"hace " + fmt_num(ago, 1) + L" s" + (note.empty() ? L"" : L" · " + note);
                        std::wstring val = std::to_wstring(ev.from) + L" → " + std::to_wstring(ev.to) +
                                           (ev.now ? L"   [ON]" : L"   [OFF]");
                        ln = {L"#" + std::to_wstring(ev.id), tag, val,
                              L"Cambio capturado en vivo. Pulsa A para invertir este indicador al instante (y copiarlo arriba), ← para 0 o → para 1.",
                              ev.now ? tOn : tOff, false};
                    }
                }
                break;
            }
            lines.push_back(std::move(ln));
        }

        if (!factory) {
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory)) ||
                FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dw))))
                return complain("debug: sin Direct2D");
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 34, L"es-es", &title);
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 22, L"es-es", &tab_fmt);
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24, L"es-es", &text);
            dw->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19, L"es-es", &mono);
            dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 20, L"es-es", &small);
            for (auto* f : {title, tab_fmt, text, mono}) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (back != g_rt_tex) {
            release_rt_unlocked();
            IDXGISurface* surface = nullptr;
            back->QueryInterface(IID_PPV_ARGS(&surface));
            auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
            HRESULT hr = surface ? factory->CreateDxgiSurfaceRenderTarget(surface, &props, &g_rt) : E_NOINTERFACE;
            if (surface) surface->Release();
            if (FAILED(hr) || FAILED(g_rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &g_brush))) {
                release_rt_unlocked();
                return complain("debug: no se puede dibujar sobre la imagen");
            }
            g_rt_tex = back;
        }
        ID2D1RenderTarget* rt = g_rt;
        ID2D1SolidColorBrush* brush = g_brush;

        auto fill = [&](float l, float t, float r, float b, D2D1::ColorF c) { brush->SetColor(c), rt->FillRectangle(D2D1::RectF(l, t, r, b), brush); };
        auto write = [&](const std::wstring& s, IDWriteTextFormat* f, DWRITE_TEXT_ALIGNMENT align, float l, float t, float r, float b, D2D1::ColorF c) {
            f->SetTextAlignment(align), brush->SetColor(c);
            rt->DrawText(s.c_str(), UINT32(s.size()), f, D2D1::RectF(l, t, r, b), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        };
        auto width = [&](const std::wstring& s, IDWriteTextFormat* f) {
            IDWriteTextLayout* layout = nullptr;
            DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(dw->CreateTextLayout(s.c_str(), UINT32(s.size()), f, 2000, 100, &layout))) layout->GetMetrics(&m), layout->Release();
            return m.widthIncludingTrailingWhitespace;
        };

        const float w = 1240, line_h = 42, max_rows = 13, help_h = 68;
        const float h = 190 + line_h * max_rows + 18 + help_h + 52;
        const float l = (1920 - w) / 2, t = (1080 - h) / 2;
        const D2D1::ColorF cyan(0.38f, 0.72f, 0.84f), gold(0.62f, 0.54f, 0.38f), dim(0.65f, 0.63f, 0.59f), white(0.95f, 0.94f, 0.91f);
        const D2D1::ColorF on(0.45f, 0.88f, 0.52f), off(0.48f, 0.48f, 0.48f), warn(0.96f, 0.73f, 0.28f);

        rt->BeginDraw();
        rt->SetTransform(D2D1::Matrix3x2F::Scale(float(g_opt.width) / 1920, float(g_opt.height) / 1080));
        fill(0, 0, 1920, 1080, D2D1::ColorF(0, 0, 0, 0.58f));
        fill(l, t, l + w, t + h, D2D1::ColorF(0.04f, 0.05f, 0.07f, 0.95f));
        brush->SetColor(cyan), rt->DrawRectangle(D2D1::RectF(l, t, l + w, t + h), brush, 2);

        // Cabecera con estado en vivo (mapa, coordenadas, vida y protección de partida)
        write(L"Depuración", title, DWRITE_TEXT_ALIGNMENT_LEADING, l + 40, t + 14, l + 340, t + 60, D2D1::ColorF(0.78f, 0.88f, 0.94f));
        std::wstring badge = frozen ? L"● GUARDADO CONGELADO" : L"○ GUARDADO EN DISCO";
        if (flying) badge = L"● VUELO LIBRE   " + badge;
        small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        write(badge, small, DWRITE_TEXT_ALIGNMENT_TRAILING, l + 360, t + 16, l + w - 40, t + 58, frozen ? on : warn);

        std::wstring status = L"Mapa: " + widen(snap.map);
        if (snap.player_ok) {
            status += L"  ·  Pos: X " + fmt_num(snap.pos[0], 2) + L"  Y " + fmt_num(snap.pos[1], 2) + L"  Z " + fmt_num(snap.pos[2], 2) +
                      L" (" + fmt_num(snap.yaw_deg, 0) + L"°)" +
                      L"  ·  Vida " + std::to_wstring(snap.hp) + L"/" + std::to_wstring(snap.max_hp) +
                      L"  ·  Energía " + std::to_wstring(snap.stamina) + L"/" + std::to_wstring(snap.max_stamina);
        } else {
            status += L"   ·   Jugador: sin cargar en escena";
        }
        write(status, mono, DWRITE_TEXT_ALIGNMENT_LEADING, l + 40, t + 58, l + w - 40, t + 92, D2D1::ColorF(0.80f, 0.84f, 0.88f));

        // Pestañas (LB / RB)
        const float ty = t + 100, th = 42, inner = w - 80;
        fill(l + 40, ty, l + w - 40, ty + th, D2D1::ColorF(0.09f, 0.11f, 0.14f, 0.92f));
        write(xbox ? L"‹ LB" : L"‹ L1", small, DWRITE_TEXT_ALIGNMENT_LEADING, l + 52, ty, l + 120, ty + th, cyan);
        write(xbox ? L"RB ›" : L"R1 ›", small, DWRITE_TEXT_ALIGNMENT_TRAILING, l + w - 120, ty, l + w - 52, ty + th, cyan);
        const float tab_area = inner - 150, tw = tab_area / kTabCount, tx0 = l + 40 + 75;
        for (int k = 0; k < kTabCount; k++) {
            float tl = tx0 + tw * float(k), tr = tl + tw;
            bool active = k == tab;
            if (active) {
                fill(tl + 4, ty + 3, tr - 4, ty + th - 3, D2D1::ColorF(0.16f, 0.28f, 0.36f, 0.75f));
                fill(tl + 10, ty + th - 3, tr - 10, ty + th - 1, cyan);
            }
            write(kTabNames[k], tab_fmt, DWRITE_TEXT_ALIGNMENT_CENTER, tl, ty, tr, ty + th, active ? white : dim);
        }
        fill(l + 40, ty + th + 8, l + w - 40, ty + th + 9, D2D1::ColorF(0.38f, 0.72f, 0.84f, 0.35f));

        // Filas
        const float rows_top = t + 158;
        for (size_t i = 0; i < lines.size(); i++) {
            const Line& ln = lines[i];
            float y = rows_top + line_h * float(i);
            bool sel = int(i) == row;
            if (sel) fill(l + 24, y + 2, l + w - 24, y + line_h - 2,
                          editing && i == 0 && tab == 2 ? D2D1::ColorF(0.48f, 0.36f, 0.14f, 0.70f)
                                                        : D2D1::ColorF(0.16f, 0.28f, 0.38f, 0.62f));
            write(ln.label, text, DWRITE_TEXT_ALIGNMENT_LEADING, l + 40, y, l + w * 0.62f, y + line_h, sel ? white : dim);
            if (!ln.tag.empty()) {
                float x = l + 40 + width(ln.label, text) + 14;
                small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                write(ln.tag, small, DWRITE_TEXT_ALIGNMENT_LEADING, x, y, l + w * 0.62f, y + line_h, D2D1::ColorF(0.56f, 0.60f, 0.64f));
            }
            D2D1::ColorF vc = ln.tone == tOn ? on : ln.tone == tOff ? off : ln.tone == tWarn ? warn : ln.tone == tAccent ? cyan : (sel ? white : dim);
            std::wstring val = ln.arrows && sel ? L"‹  " + ln.value + L"  ›" : ln.value;
            IDWriteTextFormat* vf = (tab == 2 && (i == 0 || i >= 4)) ? mono : text;
            write(val, vf, DWRITE_TEXT_ALIGNMENT_TRAILING, l + w * 0.45f, y, l + w - 40, y + line_h, vc);
        }
        if (tab == 2 && lines.size() == 4) {
            float y = rows_top + line_h * 4.5f;
            small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            write(L"Aún no ha cambiado ningún indicador. Camina, abre una puerta o habla con alguien para verlos aparecer aquí en vivo.",
                  small, DWRITE_TEXT_ALIGNMENT_CENTER, l + 60, y, l + w - 60, y + line_h, off);
        }

        // Ayuda / aviso inferior
        float hy = rows_top + line_h * max_rows + 14;
        fill(l + 40, hy - 8, l + w - 40, hy - 7, D2D1::ColorF(0.38f, 0.72f, 0.84f, 0.35f));
        if (!notice.empty()) {
            small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            write(L"✓ " + notice, small, DWRITE_TEXT_ALIGNMENT_LEADING, l + 40, hy, l + w - 40, hy + help_h - 12, on);
        } else if (!lines.empty() && size_t(row) < lines.size()) {
            small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR), small->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            write(lines[size_t(row)].help, small, DWRITE_TEXT_ALIGNMENT_LEADING, l + 40, hy, l + w - 40, hy + help_h, D2D1::ColorF(0.78f, 0.82f, 0.86f));
            small->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        small->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        write(xbox ? L"F2: cerrar     LB / RB: pestaña     ↑↓: elegir     ←→ / A: aplicar     B: volver"
                   : L"F2: cerrar     L1 / R1: pestaña     ↑↓: elegir     ←→ / ✕: aplicar     ○: volver",
              small, DWRITE_TEXT_ALIGNMENT_CENTER, l + 24, t + h - 44, l + w - 24, t + h - 10, D2D1::ColorF(0.54f, 0.58f, 0.62f));

        HRESULT hr = rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) release_rt_unlocked();
        else if (FAILED(hr)) release_rt_unlocked(), complain("debug: Direct2D %08lx", hr);
    }
}
