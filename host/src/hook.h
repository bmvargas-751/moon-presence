// Ganchos sobre funciones del juego.
#pragma once
#include "common.h"
// Sustituye la función del eboot en rva por target. Devuelve cómo llamar a la original.
void* hook_function(u64 rva, void* target);
// Cuenta las llamadas y sigue con lo que haya (original o gancho).
std::atomic<u32>* hook_count(u64 rva);
// Llama a spy(id, regs) antes de seguir. regs: rdi, rsi, rdx, rcx, r8, r9; regs[6] = rsp al entrar (en [rsp] la vuelta, detrás los argumentos de pila).
typedef GUEST void (*Spy)(u64 id, u64* regs);
void hook_spy(u64 rva, Spy spy, u64 id);
// Cambia n bytes del eboot si son los esperados (antes de hooks_seal).
bool code_patch(u64 rva, const void* expect, const void* bytes, size_t n);
// Datos junto a los puentes: el código del eboot llega a ellos con un desplazamiento relativo a rip.
void* hook_data(size_t n);
void hooks_seal();  // al acabar de poner ganchos: el código vuelve a ser de solo lectura
