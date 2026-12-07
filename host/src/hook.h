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
void hooks_seal();  // al acabar de poner ganchos: el código vuelve a ser de solo lectura
