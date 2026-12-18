// Carga de los módulos .bbm (tools/host/pack.py): mapeo, relocalizaciones, imports y traza.
#include "common.h"

#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>

namespace {

#pragma pack(push, 1)
struct Header {
    char magic[4];
    u32 nseg, nreloc, nimport, nexport, npatch, nstr, is_exec;
    u64 entry, init, fini, proc_param, tls_vaddr, tls_filesz, tls_memsz, tls_align, eh_hdr, eh_hdr_size, eh_frame,
        eh_frame_size, image_size;
};
struct FileSeg { u64 vaddr, memsz, filesz, flags, offset; };
struct FileReloc { u64 where; u32 type, import; i64 value; };
struct FileImport { u32 nid, lib, name, type; };
struct FileExport { u32 nid, type; u64 vaddr; };
#pragma pack(pop)

constexpr u32 kNone = 0xFFFFFFFF;
constexpr u64 kModuleBase = 0x800000000;  // la misma base que en Ghidra: direcciones comparables

struct Loaded {
    Module mod;
    std::vector<u8> file;
    const Header* head;
    const FileSeg* segs;
    const FileReloc* relocs;
    const FileImport* imports;
    const FileExport* exports;
    const u32* patches;
    const char* strings;
};
std::vector<Loaded*> g_modules;

struct Import {
    std::string name, lib;
    void* target;      // nullptr: sin implementar
    std::atomic<u32> calls{0};
};
std::vector<Import*> g_imports;
u8* g_thunks;            // código: 32 bytes por import
void** g_slots;          // destino actual de cada thunk
u8* g_missing_objects;   // memoria a cero para los datos que no tenemos

std::unordered_map<std::string, void*>& host_symbols() {
    static std::unordered_map<std::string, void*> table;
    return table;
}

std::vector<u8> read_file(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) fatal("no se puede abrir %s (error %lu)", narrow(path).c_str(), GetLastError());
    LARGE_INTEGER size;
    GetFileSizeEx(h, &size);
    std::vector<u8> data(size.QuadPart);
    for (u64 done = 0; done < data.size();) {
        DWORD got = 0;
        if (!ReadFile(h, data.data() + done, DWORD(std::min<u64>(data.size() - done, 1 << 24)), &got, nullptr) || !got)
            fatal("lectura incompleta de %s", narrow(path).c_str());
        done += got;
    }
    CloseHandle(h);
    return data;
}

Loaded* map_module(const std::string& name, u64& next) {
    auto* l = new Loaded;
    l->file = read_file(g_opt.modules + L"\\" + widen(name) + L".bbm");
    const u8* p = l->file.data();
    l->head = reinterpret_cast<const Header*>(p);
    const Header& h = *l->head;
    if (l->file.size() < sizeof(Header) || memcmp(h.magic, "BBM1", 4)) fatal("%s.bbm no es un módulo", name.c_str());
    p += sizeof(Header);
    l->segs = reinterpret_cast<const FileSeg*>(p); p += sizeof(FileSeg) * h.nseg;
    l->relocs = reinterpret_cast<const FileReloc*>(p); p += sizeof(FileReloc) * h.nreloc;
    l->imports = reinterpret_cast<const FileImport*>(p); p += sizeof(FileImport) * h.nimport;
    l->exports = reinterpret_cast<const FileExport*>(p); p += sizeof(FileExport) * h.nexport;
    l->patches = reinterpret_cast<const u32*>(p); p += 4 * u64(h.npatch);
    l->strings = reinterpret_cast<const char*>(p);

    Module& m = l->mod;
    m.name = name;
    m.size = (h.image_size + 0xFFFF) & ~0xFFFFull;
    m.base = static_cast<u8*>(VirtualAlloc(reinterpret_cast<void*>(next), m.size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!m.base) fatal("no se puede reservar %#llx para %s (error %lu)", next, name.c_str(), GetLastError());
    next = (next + m.size + 0x1FFFFF) & ~0x1FFFFFull;
    m.entry = h.entry; m.init = h.init; m.fini = h.fini; m.proc_param = h.proc_param;
    m.tls_vaddr = h.tls_vaddr; m.tls_filesz = h.tls_filesz; m.tls_memsz = h.tls_memsz; m.tls_align = h.tls_align;
    m.eh_hdr = h.eh_hdr; m.eh_hdr_size = h.eh_hdr_size; m.eh_frame = h.eh_frame; m.eh_frame_size = h.eh_frame_size;
    for (u32 i = 0; i < h.nseg; i++) {
        const FileSeg& s = l->segs[i];
        memcpy(m.base + s.vaddr, l->file.data() + s.offset, s.filesz);
        if (m.nsegs < 4) m.segs[m.nsegs++] = {s.vaddr, s.memsz, s.flags};
    }
    // TLS estático, variante II: cada módulo, por debajo del puntero de hilo.
    static u64 tls_end = 0;
    if (m.tls_memsz) {
        tls_end = (tls_end + m.tls_memsz + m.tls_align - 1) / m.tls_align * m.tls_align;
        m.tls_offset = tls_end;
    }
    g_modules.push_back(l);
    m.id = int(g_modules.size());
    return l;
}

void* make_thunk(u32 index) {
    // +0  jmp [slot]        +6  mov r11d, index        +12 jmp [entrada de la traza]
    u8* t = g_thunks + 32 * u64(index);
    auto rel = [&](u8* at, void* to) { i32 d = i32(static_cast<u8*>(to) - (at + 4)); memcpy(at, &d, 4); };
    t[0] = 0xFF; t[1] = 0x25; rel(t + 2, &g_slots[index]);
    t[6] = 0x41; t[7] = 0xBB; memcpy(t + 8, &index, 4);
    t[12] = 0xFF; t[13] = 0x25; rel(t + 14, &g_slots[0]);
    g_slots[index] = t + 6;
    return t;
}

}  // namespace

// Guarda los argumentos, llama a trace_hook(índice, registros, retorno) y salta al destino real.
extern "C" void trace_entry();
asm(R"(
    .text
    .globl trace_entry
trace_entry:
    pushq %rbp
    movq %rsp, %rbp
    subq $0xC0, %rsp
    movq %rdi, -0x08(%rbp)
    movq %rsi, -0x10(%rbp)
    movq %rdx, -0x18(%rbp)
    movq %rcx, -0x20(%rbp)
    movq %r8, -0x28(%rbp)
    movq %r9, -0x30(%rbp)
    movq %rax, -0x38(%rbp)
    movups %xmm0, -0x50(%rbp)
    movups %xmm1, -0x60(%rbp)
    movups %xmm2, -0x70(%rbp)
    movups %xmm3, -0x80(%rbp)
    movups %xmm4, -0x90(%rbp)
    movups %xmm5, -0xA0(%rbp)
    movups %xmm6, -0xB0(%rbp)
    movups %xmm7, -0xC0(%rbp)
    movl %r11d, %edi
    leaq -0x30(%rbp), %rsi
    movq 8(%rbp), %rdx
    andq $-16, %rsp
    call trace_hook
    movq %rax, %r11
    movq -0x08(%rbp), %rdi
    movq -0x10(%rbp), %rsi
    movq -0x18(%rbp), %rdx
    movq -0x20(%rbp), %rcx
    movq -0x28(%rbp), %r8
    movq -0x30(%rbp), %r9
    movq -0x38(%rbp), %rax
    movups -0x50(%rbp), %xmm0
    movups -0x60(%rbp), %xmm1
    movups -0x70(%rbp), %xmm2
    movups -0x80(%rbp), %xmm3
    movups -0x90(%rbp), %xmm4
    movups -0xA0(%rbp), %xmm5
    movups -0xB0(%rbp), %xmm6
    movups -0xC0(%rbp), %xmm7
    leave
    jmpq *%r11
)");

static GUEST u64 unimplemented() { return u32(sce_error(G_ENOSYS)); }

extern "C" __attribute__((used)) GUEST void* trace_hook(u32 index, const u64* args, u64 caller) {
    Import& imp = *g_imports[index];
    Thread* t = current_thread();
    DWORD saved = GetLastError();
    bool first = imp.calls.fetch_add(1) == 0;
    const bool net = online_watch(imp.lib, imp.name);
    if (first || net || g_opt.trace == Trace::All) {
        // args va de r9 (0) a rdi (5).
        logf("%s%-3d %s::%s(%#llx, %#llx, %#llx, %#llx) desde %s%s", first ? "" : "  ", thread_id(t), imp.lib.c_str(),
             imp.name.c_str(), args[5], args[4], args[3], args[2], describe(caller).c_str(),
             imp.target ? "" : "  <-- SIN IMPLEMENTAR");
    }
    if (g_opt.trace == Trace::Sequence) notify_sequence(t, index);
    if (!g_opt.stop_at.empty() && imp.name == g_opt.stop_at) {
        logf("== Alcanzada %s a los %llu ms", imp.name.c_str(), process_time_us() / 1000);
        write_sequences();
        TerminateProcess(GetCurrentProcess(), 0);
    }
    void* target = imp.target ? imp.target : reinterpret_cast<void*>(&unimplemented);
    if (g_opt.trace == Trace::First && !net) g_slots[index] = target;
    SetLastError(saved);
    return target;
}

const char* import_name(u32 index) { return g_imports[index]->name.c_str(); }

HostSymbol::HostSymbol(const char* name, void* address) { host_symbols()[name] = address; }
void* find_host_symbol(std::string_view name) {
    auto it = host_symbols().find(std::string(name));
    return it == host_symbols().end() ? nullptr : it->second;
}

// NID de PS4: base64 de los 8 primeros bytes de SHA-1(nombre + sufijo), con '+' y '-'. Los .bbm del instalador
// (setup/, #93) traen solo el NID; el nombre se sabe de las funciones que implementa el host.
static std::string nid_of(const std::string& name) {
    static constexpr u8 suffix[16] = {0x51, 0x8D, 0x64, 0xA6, 0x35, 0xDE, 0xD8, 0xC1, 0xE6, 0xB0, 0x39, 0xB1, 0xC3, 0xE5, 0x52, 0x30};
    std::vector<u8> m(name.begin(), name.end());
    m.insert(m.end(), suffix, suffix + 16);
    const u64 bits = u64(m.size()) * 8;
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int i = 7; i >= 0; i--) m.push_back(u8(bits >> (i * 8)));
    u32 h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    auto rol = [](u32 x, int n) { return x << n | x >> (32 - n); };
    for (size_t at = 0; at < m.size(); at += 64) {
        u32 w[80];
        for (int i = 0; i < 16; i++) w[i] = u32(m[at + 4 * i]) << 24 | u32(m[at + 4 * i + 1]) << 16 | u32(m[at + 4 * i + 2]) << 8 | m[at + 4 * i + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            u32 f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            u32 k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6;
            u32 t = rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = rol(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    // los 8 primeros bytes, leídos como u64 little-endian y escritos big-endian: el orden queda invertido
    u8 v[8];
    for (int i = 0; i < 8; i++) v[i] = u8(h[(7 - i) / 4] >> (24 - 8 * ((7 - i) % 4)));
    static constexpr char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";
    std::string out;
    for (int i = 0; i < 8; i += 3) {
        u32 n = u32(v[i]) << 16 | (i + 1 < 8 ? u32(v[i + 1]) << 8 : 0) | (i + 2 < 8 ? v[i + 2] : 0);
        int chars = i + 2 < 8 ? 4 : i + 1 < 8 ? 3 : 2;
        for (int j = 0; j < chars; j++) out += abc[(n >> (18 - 6 * j)) & 63];
    }
    return out;
}

// El nombre de la función del host con ese NID, o "" si el host no la implementa.
static const std::string& host_name_of_nid(std::string_view nid) {
    static const auto table = [] {
        std::unordered_map<std::string, std::string> t;
        for (auto& [name, _] : host_symbols()) t.emplace(nid_of(name), name);
        return t;
    }();
    static const std::string none;
    auto it = table.find(std::string(nid));
    return it == table.end() ? none : it->second;
}

void load_modules() {
    u64 next = kModuleBase;
    for (const char* name : {"eboot", "libc", "libSceFios2"}) map_module(name, next);

    std::unordered_map<std::string_view, void*> exports;
    u32 total = 1;
    for (Loaded* l : g_modules) {
        for (u32 i = 0; i < l->head->nexport; i++)
            exports.emplace(l->strings + l->exports[i].nid, l->mod.base + l->exports[i].vaddr);
        total += l->head->nimport;
    }
    // La tabla de destinos va pegada a los thunks: los saltos son relativos.
    u64 code = (32 * u64(total) + 0xFFF) & ~0xFFFull;
    g_thunks = static_cast<u8*>(low_pages(code + 8 * u64(total)));
    g_slots = reinterpret_cast<void**>(g_thunks + code);
    g_slots[0] = reinterpret_cast<void*>(&trace_entry);
    g_missing_objects = static_cast<u8*>(low_pages(0x10000));
    g_imports.push_back(new Import{"", "", nullptr});

    u32 implemented = 0, missing = 0, internal = 0;
    for (Loaded* l : g_modules) {
        std::vector<void*> resolved(l->head->nimport);
        for (u32 i = 0; i < l->head->nimport; i++) {
            const FileImport& fi = l->imports[i];
            std::string_view nid = l->strings + fi.nid, lib = l->strings + fi.lib, name = l->strings + fi.name;
            if (name.empty()) name = host_name_of_nid(nid);
            if (name.empty()) name = nid;
            auto it = exports.find(nid);
            if (it != exports.end() && lib != "libkernel" && lib != "libScePosix") {
                resolved[i] = it->second;
                internal++;
                continue;
            }
            void* host = find_host_symbol(name);
            if (fi.type == 1) {  // dato, no función
                if (!host) logf("dato sin implementar: %.*s (memoria a cero)", int(name.size()), name.data());
                resolved[i] = host ? host : g_missing_objects;
                continue;
            }
            host ? implemented++ : missing++;
            g_imports.push_back(new Import{std::string(name), std::string(lib), host});
            resolved[i] = make_thunk(u32(g_imports.size() - 1));
        }
        u8* base = l->mod.base;
        for (u32 i = 0; i < l->head->nreloc; i++) {
            const FileReloc& r = l->relocs[i];
            u64 value;
            if (r.type == 16) value = u64(l->mod.id);  // DTPMOD64: el desplazamiento ya está al lado
            else if (r.import == kNone) value = u64(base) + r.value;
            else value = u64(resolved[r.import]) + r.value;
            memcpy(base + r.where, &value, 8);
        }
        // mov rax, fs:[0] -> mov rax, gs:[TEB.TlsSlots + 8 * ranura]
        if (g_tls_slot >= 64) fatal("ranura TLS fuera del TEB: %u", g_tls_slot);
        u32 disp = 0x1480 + 8 * g_tls_slot;
        for (u32 i = 0; i < l->head->npatch; i++) {
            u8* at = base + l->patches[i];
            at[0] = 0x65;
            memcpy(at + 5, &disp, 4);
        }
        for (int i = 0; i < l->mod.nsegs; i++) {
            DWORD old;
            if (l->mod.segs[i].flags & 1)
                VirtualProtect(base + l->mod.segs[i].vaddr, l->mod.segs[i].memsz, PAGE_EXECUTE_READ, &old);
        }
        logf("módulo %-12s %p, %llu KB, %u relocalizaciones, %u parches TLS", l->mod.name.c_str(), base,
             l->mod.size / 1024, l->head->nreloc, l->head->npatch);
    }
    DWORD old;
    VirtualProtect(g_thunks, code, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    logf("imports: %u entre módulos, %u propios, %u sin implementar", internal, implemented, missing);
}

Module* module_at(u64 a) {
    for (Loaded* l : g_modules)
        if (a >= u64(l->mod.base) && a < u64(l->mod.base) + l->mod.size) return &l->mod;
    return nullptr;
}
Module* module_by_id(int id) { return id >= 1 && id <= int(g_modules.size()) ? &g_modules[id - 1]->mod : nullptr; }
int module_count() { return int(g_modules.size()); }

std::string describe(u64 a) {
    char buf[MAX_PATH + 32];
    if (Module* m = module_at(a)) {
        snprintf(buf, sizeof buf, "%s+%#llx", m->name.c_str(), a - u64(m->base));
        return buf;
    }
    HMODULE h;
    char path[MAX_PATH];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<const char*>(a), &h) && GetModuleFileNameA(h, path, sizeof path)) {
        const char* slash = strrchr(path, '\\');
        snprintf(buf, sizeof buf, "%s+%#llx", slash ? slash + 1 : path, a - u64(h));
        return buf;
    }
    snprintf(buf, sizeof buf, "%#llx", a);
    return buf;
}

void start_modules() {
    for (size_t i = g_modules.size(); i-- > 1;) {  // primero los que no dependen de otros
        Module& m = g_modules[i]->mod;
        if (m.name == "libSceFios2") continue;
        logf("inicio de %s", m.name.c_str());
        reinterpret_cast<GUEST int (*)(u64, const void*, void*)>(m.base + m.init)(0, nullptr, nullptr);
    }
    if (Module* m = module_by_id(3)) {  // Fios2 usa libc
        logf("inicio de %s", m->name.c_str());
        reinterpret_cast<GUEST int (*)(u64, const void*, void*)>(m->base + m->init)(0, nullptr, nullptr);
    }
}
