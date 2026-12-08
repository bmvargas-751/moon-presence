// libSceGnmDriver sin GPU de PS4 (#6). El juego sigue escribiendo PM4 en sus listas, pero nadie las lee: los envíos no
// hacen nada (dejar de escribirlo es el #26). De lo que hacía la GPU de PS4, el juego solo necesita (inventario en
// docs/LOG.md, 2026-12-08):
//  - el cambio de búfer, que se pide al enviar y se hace al momento, como sceVideoOutSubmitFlip;
//  - las marcas que lee la CPU (Map, la cola de liberación de CG2, las vallas de Scaleform y YEBIS). Se escriben en
//    cuanto se graban, desde las funciones de Gnm que las ponen en la lista (BB 1.09, 941f887a…);
//  - la cuenta de píxeles de reserva de las consultas, que pone cg2.cpp.
// Las esperas de la GPU a sí misma, las escrituras y las copias de memoria no tienen lector.
#include "common.h"
#include "hook.h"
#include "video.h"

#include <mutex>
#include <vector>

namespace {

u64 gpu_clock() { return process_time_us() * 100; }  // 100 MHz
bool valid(u64 a) { return a >= 0x800000000 && a < 0x2000000000; }  // módulos, memoria baja y zona del juego

// Dato de la marca, como en el paquete: 1 = 32 bits, 2 = 64 bits, 3 o más = el reloj de la GPU; 0 = ninguna.
void label(u64 at, u32 sel, u64 value) {
    if (!sel || !valid(at)) return;
    if (sel == 1) *reinterpret_cast<std::atomic<u32>*>(at) = u32(value);
    else *reinterpret_cast<std::atomic<u64>*>(at) = sel == 2 ? value : gpu_clock();
}

// Fin de tubería (EVENT_WRITE_EOP) y RELEASE_MEM: (lista, suceso, destino, dirección, dato, valor, caché, política).
typedef GUEST void (*End)(u64, u64, u64, u64, u64, u64, u64, u64);
struct EndHook { u64 rva; u64 mask; End orig; };
EndHook g_ends[] = {
    {0x10778F0, ~7ull, nullptr},  // fin de tubería
    {0x10779C0, ~7ull, nullptr},  // ídem, con aviso
    {0x108B000, ~0ull, nullptr},  // RELEASE_MEM, con aviso
    {0x108B0F0, ~0ull, nullptr},  // RELEASE_MEM, con aviso y marca
};
template <int N> GUEST void h_end(u64 cb, u64 event, u64 dst, u64 at, u64 sel, u64 value, u64 cache, u64 policy) {
    g_ends[N].orig(cb, event, dst, at, sel, value, cache, policy);
    label(at & g_ends[N].mask & 0xFFFFFFFFFFFFull, u32(sel), value);
}
// Fin de shaders (EVENT_WRITE_EOS) con 32 bits: (lista, suceso, dirección, valor).
GUEST void (*o_eos)(u64, u64, u64, u64);
GUEST void h_eos(u64 cb, u64 event, u64 at, u64 value) { o_eos(cb, event, at, value), label(at & ~3ull, 1, value); }
// Preparar el cambio de búfer con marca (NOP 0x68750778): (lista, dirección, valor).
GUEST void (*o_flip_label)(u64, u64, u64);
GUEST void h_flip_label(u64 cb, u64 at, u64 value) { o_flip_label(cb, at, value), label(at, 1, value); }

std::mutex g_lock;
std::vector<u32*> g_read_ptrs{nullptr};  // colas de cómputo; la 0 es la gráfica

}  // namespace

void gnm_install() {
    g_ends[0].orig = reinterpret_cast<End>(hook_function(g_ends[0].rva, reinterpret_cast<void*>(&h_end<0>)));
    g_ends[1].orig = reinterpret_cast<End>(hook_function(g_ends[1].rva, reinterpret_cast<void*>(&h_end<1>)));
    g_ends[2].orig = reinterpret_cast<End>(hook_function(g_ends[2].rva, reinterpret_cast<void*>(&h_end<2>)));
    g_ends[3].orig = reinterpret_cast<End>(hook_function(g_ends[3].rva, reinterpret_cast<void*>(&h_end<3>)));
    o_eos = reinterpret_cast<decltype(o_eos)>(hook_function(0x1078320, reinterpret_cast<void*>(&h_eos)));
    o_flip_label = reinterpret_cast<decltype(o_flip_label)>(hook_function(0x1078500, reinterpret_cast<void*>(&h_flip_label)));
}

HLE(int, sceGnmSubmitCommandBuffers, (u32, u32* const*, const u32*, u32* const*, const u32*)) { return 0; }
HLE(int, sceGnmSubmitAndFlipCommandBuffers, (u32, u32* const*, const u32*, u32* const*, const u32*, int, int index, int, i64 arg)) {
    video_flip_pending(), video_flip(index, arg);
    return 0;
}
HLE(int, sceGnmRequestFlipAndSubmitDone, (int, int index, int, i64 arg)) {
    video_flip_pending(), video_flip(index, arg);
    return 0;
}
HLE(int, sceGnmSubmitDone, ()) { return 0; }
HLE(int, sceGnmAreSubmitsAllowed, ()) { return 1; }

HLE(int, sceGnmMapComputeQueue, (u32 pipe, u32 queue, u32*, u32 size, u32* read_ptr)) {
    logf("GPU: cola de cómputo %u.%u, %u palabras", pipe, queue, size);
    if (read_ptr) *read_ptr = 0;
    std::lock_guard lock(g_lock);
    g_read_ptrs.push_back(read_ptr);
    return int(g_read_ptrs.size()) - 1;
}
HLE(int, sceGnmMapComputeQueueWithPriority, (u32 a, u32 b, u32* c, u32 d, u32* e, u32)) { return hle_sceGnmMapComputeQueue(a, b, c, d, e); }
HLE(int, sceGnmUnmapComputeQueue, (u32)) { return 0; }
HLE(void, sceGnmDingDong, (u32 id, u32 next)) {  // la cola lo ha leído todo
    std::lock_guard lock(g_lock);
    if (id && id < g_read_ptrs.size() && g_read_ptrs[id]) *reinterpret_cast<std::atomic<u32>*>(g_read_ptrs[id]) = next;
    else logf("GPU: aviso a una cola que no existe: %u", id);
}

// Avisos de la GPU: nadie los pide (inventario del #6). Si alguien lo hace, se queda esperando: que conste.
HLE(int, sceGnmAddEqEvent, (Equeue*, u64 id, void*)) {
    logf("GPU: piden avisos de la GPU (id %llu) desde eboot+%#llx, y no se mandan", id, u64(__builtin_return_address(0)) - u64(module_by_id(1)->base));
    return 0;
}
HLE(int, sceGnmDeleteEqEvent, (Equeue*, u64)) { return 0; }
HLE(u64, sceGnmGetEqTimeStamp, (const KernelEvent*)) { return gpu_clock(); }
HLE(int, sceGnmGetEqEventType, (const KernelEvent* ev)) { return int(ev->data); }

// Funciones que escriben en el búfer de comandos: un NOP del tamaño que reservó el motor.
static GUEST int nop_packet(u32* cmd, u32 size) {
    if (!cmd || !size) return 0;
    memset(cmd, 0, 4ull * size);
    cmd[0] = size == 1 ? 0x80000000 : 0xC0001000 | (size - 2) << 16;
    return 0;
}
#define NOP(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&nop_packet))
NOP(sceGnmSetCsShader);
NOP(sceGnmSetEsShader);
NOP(sceGnmSetGsShader);
NOP(sceGnmSetHsShader);
NOP(sceGnmSetLsShader);
NOP(sceGnmSetPsShader);
NOP(sceGnmSetVsShader);
NOP(sceGnmUpdateGsShader);
NOP(sceGnmUpdateHsShader);
NOP(sceGnmUpdatePsShader);
NOP(sceGnmUpdateVsShader);
NOP(sceGnmInsertPopMarker);
NOP(sceGnmInsertPushMarker);
NOP(sceGnmInsertPushColorMarker);
NOP(sceGnmInsertSetMarker);
NOP(sceGnmInsertSetColorMarker);
NOP(sceGnmInsertWaitFlipDone);
// Estado inicial: ocupa 256 palabras.
static GUEST u32 init_state(u32* cmd, u32 size) { return size < 0x100 ? 0 : (nop_packet(cmd, 0x100), 0x100); }
static HostSymbol reg_draw("sceGnmDrawInitDefaultHardwareState200", reinterpret_cast<void*>(&init_state));
static HostSymbol reg_disp("sceGnmDispatchInitDefaultHardwareState", reinterpret_cast<void*>(&init_state));

static GUEST int ok0() { return 0; }
#define OK(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&ok0))
HLE(u64, sceGnmGetTheTessellationFactorRingBufferBaseAddress, ()) { return 0x1FF0000000; }  // en la zona del juego
OK(sceGnmValidateCommandBuffers);
OK(sceGnmDebugHardwareStatus);
OK(sceGnmFlushGarlic);
OK(sceGnmIsUserPaEnabled);
OK(sceGnmDriverCaptureInProgress);
OK(sceGnmSetGsRingSizes);
OK(sceGnmDisableMipStatsReport);
OK(sceRazorIsLoaded);
