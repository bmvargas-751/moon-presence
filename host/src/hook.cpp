#include "hook.h"

// Los puentes van justo detrás de los módulos: los saltos de 5 bytes llegan.
static u8 *g_code, *g_end;
static u8* g_data;

static void prepare() {
    if (g_code) return;
    Module* last = module_by_id(module_count());
    u64 at = (u64(last->base) + last->size + 0x1FFFFF) & ~0x1FFFFFull;
    g_code = static_cast<u8*>(VirtualAlloc(reinterpret_cast<void*>(at), 0x40000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!g_code) fatal("sin sitio para los ganchos cerca del eboot");
    g_end = g_code + 0x30000;
    g_data = g_end;
    DWORD old;
    Module* m = module_by_id(1);
    VirtualProtect(m->base, m->segs[0].memsz, PAGE_EXECUTE_READWRITE, &old);
}
static void room() {  // #94: que los puentes no pisen los datos, ni los datos se salgan de la reserva
    if (g_code + 256 > g_end || g_data > g_end + 0x10000) fatal("ganchos: sin sitio (puentes %zu de %d bytes, datos %zu)", size_t(g_code - (g_end - 0x30000)), 0x30000, size_t(g_data - g_end));
}
bool code_patch(u64 rva, const void* expect, const void* bytes, size_t n) {
    prepare();
    u8* at = module_by_id(1)->base + rva;
    if (memcmp(at, expect, n)) return false;
    memcpy(at, bytes, n);
    return true;
}
void* hook_data(size_t n) {
    prepare();
    g_data = reinterpret_cast<u8*>((u64(g_data) + 15) & ~15ull);
    void* p = g_data;
    g_data += n;
    room();
    return p;
}
void hooks_seal() {
    DWORD old;
    Module* m = module_by_id(1);
    VirtualProtect(m->base, m->segs[0].memsz, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
}

// Bytes de desplazamiento tras ModRM (y SIB): con SIB de base 5 y mod 0 lleva 4 aunque mod diga 0 (#94).
static int disp(int mod, int rm, u8 sib) {
    if (mod == 1) return 1;
    if (mod == 2) return 4;
    return rm == 4 && (sib & 7) == 5 ? 4 : 0;
}
// Longitud de las instrucciones que aparecen en los prólogos del eboot; 0 si no la conoce.
// rel: posición de un desplazamiento relativo de 4 bytes que hay que ajustar al copiarla, o -1.
static int length(const u8* p, int& rel) {
    rel = -1;
    if (p[0] == 0x0F && (p[1] & 0xF0) == 0x80) return rel = 2, 6;             // jcc lejano
    if (p[0] == 0xE8 || p[0] == 0xE9) return rel = 1, 5;
    if (p[0] == 0xC5 && p[2] == 0x57 && (p[3] & 0xC0) == 0xC0) return 4;    // vxorps
    if (p[0] == 0xCD) return 2;                                             // int 0x41: método sin hacer en PS4
    int rex = (p[0] & 0xF0) == 0x40 ? 1 : 0;
    const u8* q = p + rex;
    if (q[0] >= 0x50 && q[0] <= 0x5F) return rex + 1;                       // push / pop
    if (q[0] == 0xC1 && (q[1] & 0xC0) == 0xC0) return rex + 3;              // desplazar r, imm8
    if (q[0] == 0x83 && (q[1] & 0xC0) == 0xC0) return rex + 3;              // op r, imm8
    if (q[0] == 0x81 && (q[1] & 0xC0) == 0xC0) return rex + 6;              // op r, imm32
    if ((q[0] & 0xF0) == 0xB0 && q[0] >= 0xB8) return rex + (rex && (p[0] & 8) ? 9 : 5);  // mov r, imm
    if (q[0] == 0x0F && (q[1] == 0xB6 || q[1] == 0xB7) && (q[2] & 0xC0) == 0xC0) return rex + 3;  // movzx r, r
    if (q[0] == 0x89 || q[0] == 0x8B || q[0] == 0x8D || q[0] == 0x31 || q[0] == 0x33 || q[0] == 0x85 || q[0] == 0x39 || q[0] == 0x3B || q[0] == 0x88 || q[0] == 0x8A) {
        int mod = q[1] >> 6, rm = q[1] & 7;
        if (mod == 3) return rex + 2;
        if (mod == 0 && rm == 5) return rel = rex + 2, rex + 6;  // relativa a rip
        return rex + 2 + (rm == 4) + disp(mod, rm, q[2]);
    }
    if (q[0] == 0x0F && (q[1] & 0xF0) == 0x90 && (q[2] >> 6 == 3 || (q[2] & 7) != 4) && (q[2] >> 6 || (q[2] & 7) != 5))  // setcc
        return rex + 3 + (q[2] >> 6 == 1 ? 1 : q[2] >> 6 == 2 ? 4 : 0);
    if (q[0] == 0xC7 || q[0] == 0x81 || q[0] == 0x83 || q[0] == 0x80 || q[0] == 0xC6) {  // op [m], imm
        int mod = q[1] >> 6, rm = q[1] & 7, imm = q[0] == 0xC7 || q[0] == 0x81 ? 4 : 1;
        if (mod == 0 && rm == 5) return rel = rex + 2, rex + 6 + imm;
        return rex + 2 + (rm == 4) + disp(mod, rm, q[2]) + imm;
    }
    return 0;
}
static u8* jump(u8* at, const void* to) {  // jmp [rip+0]; destino
    static const u8 op[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(at, op, 6);
    memcpy(at + 6, &to, 8);
    return at + 14;
}
static void near_jump(u8* at, const u8* to) {
    i32 d = i32(to - (at + 5));
    at[0] = 0xE9;
    memcpy(at + 1, &d, 4);
}
static u8* original(u8* f) {  // copia del principio y salto al resto
    u8* t = g_code;
    if (f[0] == 0xC3) { g_code[0] = 0xC3; g_code += 16; return t; }
    if (f[0] == 0xE9) {  // ya enganchada, o un salto directo
        i32 d;
        memcpy(&d, f + 1, 4);
        g_code = t + 32;
        jump(t, f + 5 + d);
        return t;
    }
    int n = 0, w = 0, rel;  // leído y escrito
    while (n < 5) {
        if (f[n] == 0xC3 && u64(f) % 16 == 0) {  // función de menos de 5 bytes: detrás solo hay relleno hasta los 16
            t[w] = 0xC3, g_code = t + 64;
            return t;
        }
        if ((f[n] & 0xF0) == 0x70) {  // jcc corto: pasa a lejano
            i32 d = i32(f + n + 2 + static_cast<signed char>(f[n + 1]) - (t + w + 6));
            t[w] = 0x0F, t[w + 1] = u8(0x80 | (f[n] & 15));
            memcpy(t + w + 2, &d, 4);
            n += 2, w += 6;
            continue;
        }
        int l = length(f + n, rel);
        if (!l) fatal("gancho en %s: no sé copiar la instrucción %02x %02x %02x %02x", describe(u64(f)).c_str(), f[n], f[n + 1], f[n + 2], f[n + 3]);
        memcpy(t + w, f + n, l);
        if (rel >= 0) {
            i32 d;
            memcpy(&d, f + n + rel, 4);
            d += i32((f + n) - (t + w));
            memcpy(t + w + rel, &d, 4);
        }
        n += l, w += l;
    }
    g_code = t + 64;
    jump(t + w, f + n);
    return t;
}

void* hook_function(u64 rva, void* target) {
    prepare();
    room();
    u8* f = module_by_id(1)->base + rva;
    u8* orig = original(f);
    u8* bridge = g_code;
    g_code += 16;
    jump(bridge, target);
    near_jump(f, bridge);
    return orig;
}
std::atomic<u32>* hook_count(u64 rva) {
    prepare();
    room();
    u8* f = module_by_id(1)->base + rva;
    u8* orig = original(f);
    u8* counter = g_data;
    g_data += 4;
    u8* t = g_code;
    g_code += 32;
    t[0] = 0xF0; t[1] = 0xFF; t[2] = 0x05;  // lock inc dword [rip+d]
    i32 d = i32(counter - (t + 7));
    memcpy(t + 3, &d, 4);
    jump(t + 7, orig);
    near_jump(f, t);
    return reinterpret_cast<std::atomic<u32>*>(counter);
}

void hook_spy(u64 rva, Spy spy, u64 id) {
    prepare();
    room();
    u8* f = module_by_id(1)->base + rva;
    u8* orig = original(f);
    u8 *start = g_code, *t = start;
    auto put = [&](std::initializer_list<int> b) { for (int x : b) *t++ = u8(x); };
    put({0x55, 0x48, 0x89, 0xE5});                                                         // push rbp; mov rbp, rsp
    put({0x50, 0x48, 0x8D, 0x45, 0x08, 0x50});                                             // push rax; lea rax, [rbp+8]; push rax (rsp de entrada)
    put({0x41, 0x51, 0x41, 0x50, 0x51, 0x52, 0x56, 0x57});                                 // push r9, r8, rcx, rdx, rsi, rdi
    put({0x48, 0x89, 0xE6});                                                               // mov rsi, rsp
    put({0x48, 0x81, 0xEC, 0x80, 0, 0, 0, 0x48, 0x83, 0xE4, 0xF0});                        // sub rsp, 0x80; and rsp, -16
    for (int i = 0; i < 8; i++) put({0x0F, 0x29, 0x44 | i << 3, 0x24, i * 16});            // movaps [rsp+i*16], xmm_i
    put({0x48, 0xBF}); memcpy(t, &id, 8); t += 8;                                          // mov rdi, id
    put({0x48, 0xB8}); memcpy(t, &spy, 8); t += 8;                                         // mov rax, spy
    put({0xFF, 0xD0});
    for (int i = 0; i < 8; i++) put({0x0F, 0x28, 0x44 | i << 3, 0x24, i * 16});
    put({0x48, 0x8D, 0x65, 0xC0});                                                         // lea rsp, [rbp-0x40]
    put({0x5F, 0x5E, 0x5A, 0x59, 0x41, 0x58, 0x41, 0x59, 0x58, 0x58, 0x5D});               // pop rdi, rsi, rdx, rcx, r8, r9, (rsp), rax, rbp
    t = jump(t, orig);
    g_code = start + ((t - start + 15) & ~15);
    near_jump(f, start);
}
