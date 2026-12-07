// Salida a búfer (#2). tools/shaders/hlsl.py da a cada escritura de la copia de geometría una salida propia con su
// sitio en la semántica: SOA3 = búfer 0, palabra 3; SOB0 = búfer 1, palabra 0. La declaración de D3D11 sale de ahí y no
// de la del juego, que nombra las salidas de su HLSL (SV_Position y NORMAL en el GXFlver_SOPos_SO de DS3 PC).
// Sin dependencias del host: también la usa la prueba con WARP.
#pragma once
#include <d3d11.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <vector>

// Vacía si el shader no escribe ningún búfer o la firma no cuadra; why dice por qué.
inline std::vector<D3D11_SO_DECLARATION_ENTRY> stream_out_decl(const unsigned char* d, size_t size, const char*& why) {
    struct Out { unsigned buf, word, start, count, index; const char* name; };
    std::vector<Out> outs;
    auto at = [&](size_t o) { unsigned v = 0; if (o + 4 <= size) memcpy(&v, d + o, 4); return v; };
    for (unsigned i = 0; i < at(28); i++) {
        size_t c = at(32 + 4 * i), step = !memcmp(d + c, "OSG5", 4) ? 28 : !memcmp(d + c, "OSGN", 4) ? 24 : 0;
        for (unsigned k = 0; step && k < at(c + 8); k++) {
            size_t e = c + 16 + step * k + (step == 28 ? 4 : 0);  // en OSG5, delante va el flujo
            const char* n = reinterpret_cast<const char*>(d + c + 8 + at(e));
            unsigned mask = d[e + 20];
            if ((n[0] | 32) == 's' && (n[1] | 32) == 'o' && (n[2] | 32) >= 'a' && (n[2] | 32) <= 'd' && !n[3] && mask)
                outs.push_back({unsigned((n[2] | 32) - 'a'), at(e + 4), unsigned(std::countr_zero(mask)), unsigned(std::popcount(mask)), at(e + 4), n});
        }
    }
    std::sort(outs.begin(), outs.end(), [](const Out& a, const Out& b) { return a.buf != b.buf ? a.buf < b.buf : a.word < b.word; });
    std::vector<D3D11_SO_DECLARATION_ENTRY> decl;
    unsigned buf = ~0u, pos = 0;
    for (const Out& o : outs) {
        if (o.buf != buf) buf = o.buf, pos = 0;
        if (o.word < pos || o.word - pos > 255) return why = "salidas solapadas o demasiado separadas", decltype(decl){};
        if (o.word > pos) decl.push_back({0, nullptr, 0, 0, BYTE(o.word - pos), BYTE(o.buf)});  // hueco: no se escribe
        decl.push_back({0, o.name, o.index, BYTE(o.start), BYTE(o.count), BYTE(o.buf)});
        pos = o.word + o.count;
    }
    if (decl.empty()) why = "el shader no escribe ningún búfer";
    return decl;
}
