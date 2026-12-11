// Fase 9 (#92): funciones del juego reescritas en C++, con prueba diferencial.
//
// Cada reescritura se registra con REWRITE(nombre, rva, propia, diff). Por defecto no cambia nada:
//   --rewrite a,b       la versión propia sustituye a la del juego
//   --rewrite-diff a,b  se llaman las dos con la misma entrada y se comparan; el juego sigue con lo de la original
// El envoltorio diff lo escribe cada reescritura, porque solo ella sabe qué es entrada y qué es salida: copia la entrada,
// llama a rw_orig<F>(r) y a la propia, y avisa con rw_result(r, igual, detalle). Al cerrar, y cada 10 s, sale en el registro
// cuántas llamadas, cuántas distintas y el tiempo medio de cada versión (rw_time).
#pragma once
#include "common.h"

#include <atomic>
#include <type_traits>

struct Rewrite {
    const char* name;
    u64 rva;
    void* mine;  // misma ABI que la original (GUEST)
    void* diff;  // llama a las dos y compara
    void* orig = nullptr;
    std::atomic<u64> calls{0}, differ{0}, orig_ticks{0}, mine_ticks{0};
};
Rewrite* rewrite_register(Rewrite* r);
#define REWRITE(var, name, rva, mine, diff) static Rewrite var{name, rva, reinterpret_cast<void*>(mine), reinterpret_cast<void*>(diff)}; \
    static Rewrite* var##_reg = rewrite_register(&var)

template <class F> F rw_orig(const Rewrite& r) { return reinterpret_cast<F>(r.orig); }
// Cuenta una comparación. detail solo se usa en las 10 primeras diferencias de cada reescritura.
void rw_result(Rewrite& r, bool same, const char* detail = nullptr);
// Mide lo que tarda f() y lo suma a la original o a la propia.
template <class Fn> auto rw_time(Rewrite& r, bool mine, Fn&& f) {
    u64 t0 = __builtin_ia32_rdtsc();
    if constexpr (std::is_void_v<decltype(f())>) {
        f();
        (mine ? r.mine_ticks : r.orig_ticks) += __builtin_ia32_rdtsc() - t0;
    } else {
        auto v = f();
        (mine ? r.mine_ticks : r.orig_ticks) += __builtin_ia32_rdtsc() - t0;
        return v;
    }
}
// Floats iguales a menos de ulps pasos (los NaN, iguales entre sí; +0 y -0, iguales). Con otro orden de las operaciones,
// la propia puede diferir en el último bit sin estar mal.
bool rw_same_floats(const float* a, const float* b, size_t n, u32 ulps = 0);
// Instala lo pedido con --rewrite y --rewrite-diff (antes de hooks_seal).
void rewrite_install();
void rewrite_report();
