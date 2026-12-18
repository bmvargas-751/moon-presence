// Hilos, mutex, condiciones, rwlocks, semáforos y colas de eventos de libkernel.
#include "common.h"

#include <tlhelp32.h>

#include <algorithm>
#include <bitset>
#include <deque>
#include <map>
#include <tuple>
#include <vector>

u32 g_tls_slot;
const char* import_name(u32 index);
int run_selftest();  // tests.cpp

struct Attr : LowObject {
    u64 stack = 0x10000, affinity = 0x7F;
    int detach = 0, policy = 1, priority = 700, inherit = 4;
    void* stack_addr = nullptr;
};

// El puntero de hilo del juego (lo que en la PS4 da fs:0) apunta aquí: el primer campo es él mismo
// y las variables TLS de los módulos van justo debajo.
struct Thread {
    Thread* self;
    void* dtv;
    u8 *block, *stack;
    u64 stack_size;
    HANDLE handle;
    DWORD win_id;
    int id, err;
    Attr attr;
    GUEST void* (*entry)(void*);
    void* arg;
    void* result;
    std::atomic<int> done;
    char name[32];
    void* specific[128];
    HANDLE timer;
    u32 seq_last;
    std::vector<u32>* seq;  // lo escribe write_sequences
};

static SRWLOCK g_threads_lock = SRWLOCK_INIT;
static std::vector<Thread*> g_threads;
static std::atomic<int> g_next_id{1};

Thread* current_thread() { return static_cast<Thread*>(TlsGetValue(g_tls_slot)); }
const char* thread_name(const Thread* t) { return t ? t->name : "host"; }
int thread_id(const Thread* t) { return t ? t->id : 0; }
int* thread_errno() { return &current_thread()->err; }

static Thread* make_thread(const char* name) {
    u64 tls = 0;
    for (int i = 1; i <= module_count(); i++) tls = std::max(tls, module_by_id(i)->tls_offset);
    tls = (tls + 63) & ~63ull;
    u8* block = static_cast<u8*>(low_alloc(tls + sizeof(Thread)));
    Thread* t = new (block + tls) Thread{};
    for (int i = 1; i <= module_count(); i++) {
        Module* m = module_by_id(i);
        memcpy(reinterpret_cast<u8*>(t) - m->tls_offset, m->base + m->tls_vaddr, m->tls_filesz);
    }
    t->self = t;
    t->block = block;
    t->id = g_next_id++;
    snprintf(t->name, sizeof t->name, "%s", name && *name ? name : "sin nombre");
    AcquireSRWLockExclusive(&g_threads_lock);
    g_threads.push_back(t);
    ReleaseSRWLockExclusive(&g_threads_lock);
    return t;
}

static void enter_guest(Thread* t) {
    TlsSetValue(g_tls_slot, t);
    // Control de coma flotante de la PS4: x87 de 80 bits y MXCSR por defecto.
    u16 fpu = 0x37F;
    u32 mxcsr = 0x1F80;
    asm volatile("fldcw %0; ldmxcsr %1" : : "m"(fpu), "m"(mxcsr));
}

// Pilas propias, en memoria baja y enteras en uso: el código de la PS4 no toca las páginas en orden
// como espera Windows. La de Windows se queda sin usar y la libera él al acabar el hilo.
struct Stack { u8* base; u64 size; HANDLE owner; };
static SRWLOCK g_stacks_lock = SRWLOCK_INIT;
static std::vector<Stack> g_stacks;
constexpr u64 kGuard = 0x10000;

static u8* take_stack(u64 size, HANDLE owner) {
    HANDLE copy;
    DuplicateHandle(GetCurrentProcess(), owner, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS);
    AcquireSRWLockExclusive(&g_stacks_lock);
    Stack* s = nullptr;
    for (Stack& old : g_stacks)
        if (old.size == size && WaitForSingleObject(old.owner, 0) == WAIT_OBJECT_0) { s = &old; break; }
    if (s) CloseHandle(s->owner);
    else {
        u8* base = static_cast<u8*>(low_pages(size + kGuard));
        DWORD old;
        VirtualProtect(base, kGuard, PAGE_NOACCESS, &old);
        s = &g_stacks.emplace_back(Stack{base + kGuard, size, nullptr});
    }
    s->owner = copy;
    u8* base = s->base;
    ReleaseSRWLockExclusive(&g_stacks_lock);
    return base;
}
[[noreturn]] static void run_on_stack(u8* base, u64 size, void (*fn)(Thread*), Thread* t) {
    u8* top = base + size;
    __writegsqword(0x08, u64(top));   // TEB.StackBase
    __writegsqword(0x10, u64(base));  // TEB.StackLimit
    asm volatile("movq %0, %%rsp; subq $32, %%rsp; xorl %%ebp, %%ebp; call *%1; ud2"
                 : : "r"(top), "r"(fn), "c"(t) : "memory");
    __builtin_unreachable();
}

static std::map<u32, GUEST void (*)(void*)> g_key_dtors;
static u32 g_next_key = 1;
static SRWLOCK g_keys_lock = SRWLOCK_INIT;

[[noreturn]] static void finish_thread(void* result) {
    Thread* t = current_thread();
    for (int pass = 0; pass < 4; pass++) {
        bool again = false;
        for (u32 k = 1; k < 128; k++) {
            void* v = t->specific[k];
            AcquireSRWLockShared(&g_keys_lock);
            auto it = g_key_dtors.find(k);
            auto dtor = it == g_key_dtors.end() ? nullptr : it->second;
            ReleaseSRWLockShared(&g_keys_lock);
            if (v && dtor) t->specific[k] = nullptr, dtor(v), again = true;
        }
        if (!again) break;
    }
    t->result = result;
    if (t->timer) CloseHandle(t->timer);
    t->timer = nullptr;
    AcquireSRWLockExclusive(&g_threads_lock);
    std::erase(g_threads, t);
    ReleaseSRWLockExclusive(&g_threads_lock);
    t->done = 1;  // El bloque no se libera: el juego puede guardar el identificador.
    ExitThread(0);
}

static void guest_body(Thread* t) {
    enter_guest(t);
    finish_thread(t->entry(t->arg));
}
static DWORD WINAPI thread_start(void* p) {
    Thread* t = static_cast<Thread*>(p);
    run_on_stack(t->stack, t->stack_size, guest_body, t);
}

static int create_thread(Thread** out, Attr* const* attr, GUEST void* (*entry)(void*), void* arg, const char* name) {
    Thread* t = make_thread(name);
    if (attr && *attr) t->attr = **attr;
    t->entry = entry;
    t->arg = arg;
    t->handle = CreateThread(nullptr, 0, thread_start, t, CREATE_SUSPENDED, &t->win_id);
    if (!t->handle) return G_EAGAIN;
    t->stack_size = ((std::max<u64>(t->attr.stack, 0x40000) + 0xFFFF) & ~0xFFFFull) + 0x40000;
    t->stack = take_stack(t->stack_size, t->handle);
    SetThreadDescription(t->handle, widen(t->name).c_str());
    logf("hilo %d «%s» creado: entrada %s, pila %llu KB, prioridad %d", t->id, t->name, describe(u64(entry)).c_str(),
         t->attr.stack / 1024, t->attr.priority);
    if (out) *out = t;
    ResumeThread(t->handle);
    return 0;
}

static void main_body(Thread* t) {
    enter_guest(t);
    if (g_opt.selftest) TerminateProcess(GetCurrentProcess(), UINT(run_selftest()));
    start_modules();
    Module* m = module_by_id(1);
    static struct { int argc, pad; const char* argv[3]; } params = {1, 0, {"eboot.bin", nullptr, nullptr}};
    logf("== Entrada del juego: %s", describe(u64(m->base + m->entry)).c_str());
    static auto at_exit = +[]() GUEST -> void {};
    reinterpret_cast<GUEST void (*)(void*, void*)>(m->base + m->entry)(&params, reinterpret_cast<void*>(at_exit));
    finish_thread(nullptr);
}

static DWORD WINAPI main_start(void* p) {
    Thread* t = static_cast<Thread*>(p);
    run_on_stack(t->stack, t->stack_size, main_body, t);
}

void run_main_thread() {
    Thread* t = make_thread("main");
    t->attr.stack = 0x200000;
    t->handle = CreateThread(nullptr, 0, main_start, t, CREATE_SUSPENDED, &t->win_id);
    t->stack_size = 0x800000;
    t->stack = take_stack(t->stack_size, t->handle);
    ResumeThread(t->handle);
    WaitForSingleObject(t->handle, INFINITE);
}

void dump_threads() {
    AcquireSRWLockShared(&g_threads_lock);
    auto threads = g_threads;
    ReleaseSRWLockShared(&g_threads_lock);
    for (Thread* t : threads) {
        if (!t->handle || SuspendThread(t->handle) == DWORD(-1)) continue;
        alignas(16) CONTEXT c = {};
        c.ContextFlags = CONTEXT_CONTROL;
        std::vector<u64> stack(2048);
        SIZE_T got = 0;
        bool ok = GetThreadContext(t->handle, &c);
        for (size_t n = stack.size() * 8; ok && n >= 64 && !got; n /= 2)
            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(c.Rsp), stack.data(), n, &got);
        ResumeThread(t->handle);
        std::string line = describe(c.Rip);
        for (u64 i = 0, shown = 0; i < got / 8 && shown < 8; i++)
            if (module_at(stack[i])) line += " < " + describe(stack[i]), shown++;
        logf("  hilo %d «%s»: %s", t->id, t->name, line.c_str());
    }
}

std::vector<std::pair<DWORD, std::string>> game_threads() {
    AcquireSRWLockShared(&g_threads_lock);
    std::vector<std::pair<DWORD, std::string>> out;
    for (Thread* t : g_threads)
        if (t->handle && !t->done) out.emplace_back(t->win_id, t->name);
    ReleaseSRWLockShared(&g_threads_lock);
    return out;
}
static bool in_wait(u64 rip) {  // en una llamada de Windows que solo espera
    static const std::vector<u64> stubs = [] {
        std::vector<u64> v;
        for (const char* n : {"NtWaitForAlertByThreadId", "NtWaitForSingleObject", "NtWaitForMultipleObjects", "NtDelayExecution", "NtRemoveIoCompletion",
                              "NtRemoveIoCompletionEx", "NtWaitForWorkViaWorkerFactory", "NtSignalAndWaitForSingleObject"})
            if (auto p = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), n)) v.push_back(u64(p));
        for (const char* n : {"NtUserMsgWaitForMultipleObjectsEx", "NtUserGetMessage", "NtUserWaitMessage"})
            if (auto p = GetProcAddress(GetModuleHandleW(L"win32u.dll"), n)) v.push_back(u64(p));
        return v;
    }();
    for (u64 s : stubs)
        if (rip - s < 0x20) return true;
    return false;
}
std::string where_is(DWORD win_id, bool* waiting) {
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, win_id);
    if (!h) return "?";
    std::string line = "?";
    if (SuspendThread(h) != DWORD(-1)) {
        alignas(16) CONTEXT c = {};
        c.ContextFlags = CONTEXT_CONTROL;
        static thread_local u64 stack[8192];  // 64 KB: entre el juego y Windows quedan los marcos del host
        SIZE_T got = 0;
        bool ok = GetThreadContext(h, &c);
        for (size_t n = sizeof stack; ok && n >= 64 && !got; n /= 2) ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(c.Rsp), stack, n, &got);
        ResumeThread(h);
        if (ok) {
            if (waiting) *waiting = in_wait(c.Rip);
            line = describe(c.Rip);
            for (u64 i = 0, shown = 0; i < got / 8 && shown < 8; i++)  // solo lo que cae en el código de un módulo del juego
                if (Module* m = module_at(stack[i]); m && stack[i] - u64(m->base) >= 0x4000 && stack[i] - u64(m->base) - m->segs[0].vaddr < m->segs[0].memsz) line += " < " + describe(stack[i]), shown++;
        }
    }
    CloseHandle(h);
    return line;
}

// --profile: dónde están los hilos del juego que no esperan. Por hilo e instrucción, las cuatro primeras funciones del host
// en su pila y la primera del juego: así lo de Windows, D3D11 o el controlador se apunta a quien lo pidió. La pila se copia
// con el hilo parado y se deshace sobre la copia con la información de desenrollado de Windows (la del host y la de las DLL).
// En los fotogramas de más de 60 ms, aparte, todos los hilos del proceso, también los que esperan y los de Windows y el
// controlador (out/profile-slow.tsv): a qué espera cada uno y quién trabaja mientras.
struct ProfileKey {
    std::string thread;
    u64 rip, host[4], game;
    bool waiting;
    auto operator<=>(const ProfileKey&) const = default;
};
static SRWLOCK g_profile_lock = SRWLOCK_INIT;
static std::map<ProfileKey, u32> g_profile;                  // con g_profile_lock
static std::map<std::pair<u64, ProfileKey>, u32> g_profile_slow;  // por fin del fotograma lento (ms); con g_profile_lock
static std::vector<std::pair<u64, u64>> g_slow_windows;    // fotogramas lentos por mirar; con g_profile_lock
static u32 g_slow_frames;                                  // con g_profile_lock
static u64 g_slow_us;
static void unwind(CONTEXT c, const u64* copy, u64 sp, SIZE_T got, ProfileKey& k) {  // sp: dónde empezaba la copia en el hilo
    static const u64 host_lo = u64(GetModuleHandleW(nullptr)),
                     host_hi = host_lo + reinterpret_cast<const IMAGE_NT_HEADERS*>(host_lo + reinterpret_cast<const IMAGE_DOS_HEADER*>(host_lo)->e_lfanew)->OptionalHeader.SizeOfImage;
    Module* game = module_by_id(1);
    u64 code = u64(game->base) + game->segs[0].vaddr, delta = u64(copy) - sp;
    auto inside = [&](u64 a) { return a - sp < got; };
    c.Rsp += delta;
    for (int depth = 0, hosts = 0; depth < 48; depth++) {
        if (c.Rip - code < game->segs[0].memsz) return void(k.game = c.Rip);
        if (c.Rip - host_lo < host_hi - host_lo && hosts < 4) k.host[hosts++] = c.Rip;
        if (inside(c.Rbp)) c.Rbp += delta;
        DWORD64 base = 0;
        if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) {
            void* data;
            DWORD64 frame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, nullptr);
        } else {  // sin datos de desenrollado: una hoja, o un puente de los ganchos (solo saltan)
            c.Rip = *reinterpret_cast<const u64*>(c.Rsp), c.Rsp += 8;
        }
        if (c.Rsp - u64(copy) >= got) return;
    }
}
static bool sample(HANDLE h, const std::string& name, ProfileKey& k) {
    static thread_local u64 stack[4096];
    if (SuspendThread(h) == DWORD(-1)) return false;
    alignas(16) CONTEXT c = {};
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    SIZE_T got = 0;
    bool ok = GetThreadContext(h, &c);
    for (size_t n = sizeof stack; ok && n >= 64 && !got; n /= 2) ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(c.Rsp), stack, n, &got);
    ResumeThread(h);  // antes de pedir memoria o deshacer la pila: el hilo parado puede tener un candado de Windows
    if (!ok || !got) return false;
    k = ProfileKey{name, c.Rip, {}, 0, in_wait(c.Rip)};
    unwind(c, stack, c.Rsp, got, k);
    return true;
}
struct OtherThread { DWORD id; HANDLE h; std::string name; };
static std::vector<OtherThread> g_others;  // los hilos que no son del juego; solo el hilo del perfil
static void find_others(const std::vector<Thread*>& game) {
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    std::vector<DWORD> skip{GetCurrentThreadId()}, seen;
    for (Thread* t : game) skip.push_back(t->win_id);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e = {};
    e.dwSize = sizeof e;
    for (BOOL more = Thread32First(snap, &e); more; more = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId() || std::find(skip.begin(), skip.end(), e.th32ThreadID) != skip.end()) continue;
        seen.push_back(e.th32ThreadID);
        if (std::any_of(g_others.begin(), g_others.end(), [&](auto& o) { return o.id == e.th32ThreadID; })) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, e.th32ThreadID);
        if (!h) continue;
        std::string name;
        PWSTR text = nullptr;
        if (SUCCEEDED(GetThreadDescription(h, &text)) && text && *text) {
            char b[128];
            WideCharToMultiByte(CP_UTF8, 0, text, -1, b, sizeof b, nullptr, nullptr);
            name = b;
        }
        if (text) LocalFree(text);
        u64 start = 0;  // si no tiene nombre, dónde empezó: dice de quién es (el host, D3D11, el controlador…)
        if (name.empty() && query && query(h, 9, &start, sizeof start, nullptr) >= 0) name = describe(start);
        g_others.push_back({e.th32ThreadID, h, "·" + (name.empty() ? std::to_string(e.th32ThreadID) : name)});
    }
    CloseHandle(snap);
    std::erase_if(g_others, [&](OtherThread& o) {
        bool gone = std::find(seen.begin(), seen.end(), o.id) == seen.end();
        if (gone) CloseHandle(o.h);
        return gone;
    });
}
void profile_slow(u64 from, u64 to) {
    AcquireSRWLockExclusive(&g_profile_lock);
    g_slow_windows.emplace_back(from, to);
    ReleaseSRWLockExclusive(&g_profile_lock);
}
void profile_sweep() {
    static std::deque<std::pair<u64, ProfileKey>> recent;  // los últimos 2 s, todos los hilos
    static u64 sweeps;
    in_wait(0);  // su tabla, antes de parar a nadie: pide memoria
    AcquireSRWLockShared(&g_threads_lock);
    auto threads = g_threads;
    ReleaseSRWLockShared(&g_threads_lock);
    if (sweeps++ % 100 == 0) find_others(threads);
    u64 now = process_time_us();
    std::vector<ProfileKey> busy;
    ProfileKey k;
    for (Thread* t : threads)
        if (t->handle && !t->done && sample(t->handle, t->name, k)) {
            if (!k.waiting) busy.push_back(k);
            recent.emplace_back(now, k);
        }
    for (auto& o : g_others)
        if (sample(o.h, o.name, k)) recent.emplace_back(now, k);
    while (!recent.empty() && recent.front().first + 2000000 < now) recent.pop_front();
    AcquireSRWLockExclusive(&g_profile_lock);
    for (auto& b : busy) g_profile[b]++;
    for (auto [from, to] : g_slow_windows) {
        g_slow_frames++, g_slow_us += to - from;
        for (auto& [t, key] : recent)
            if (t >= from && t <= to) g_profile_slow[{to / 1000, key}]++;
    }
    g_slow_windows.clear();
    ReleaseSRWLockExclusive(&g_profile_lock);
}
static std::string profile_row(const ProfileKey& k) {
    std::string host;
    for (u64 h : k.host)
        if (h) host += (host.empty() ? "" : " < ") + describe(h);
    return k.thread + "\t" + describe(k.rip) + "\t" + (host.empty() ? "-" : host) + "\t" + (k.game ? describe(k.game) : "-");
}
void profile_write() {
    AcquireSRWLockShared(&g_profile_lock);
    std::vector<std::pair<u32, std::string>> rows;
    for (auto& [k, n] : g_profile) rows.emplace_back(n, profile_row(k));
    std::sort(rows.rbegin(), rows.rend());
    std::string text = "hilo\tdónde\thost\tdesde el juego\tmuestras\n";
    for (auto& [n, line] : rows) text += line + "\t" + std::to_string(n) + "\n";
    char head[96];
    snprintf(head, sizeof head, "# %u fotogramas de más de 60 ms, %.0f ms en total\n", g_slow_frames, g_slow_us / 1000.0);
    std::string slow = head + std::string("tirón\thilo\tespera\tdónde\thost\tdesde el juego\tmuestras\n");
    for (auto& [at, n] : g_profile_slow) {
        auto& [ms, k] = at;
        std::string row = profile_row(k);
        row.insert(k.thread.size(), k.waiting ? "\tsí" : "\tno");
        char when[32];
        snprintf(when, sizeof when, "%.1f\t", ms / 1000.0);
        slow += when + row + "\t" + std::to_string(n) + "\n";
    }
    ReleaseSRWLockShared(&g_profile_lock);
    if (FILE* f = _wfopen((g_opt.out + L"\\profile.tsv").c_str(), L"wb")) fwrite(text.data(), 1, text.size(), f), fclose(f);
    if (FILE* f = _wfopen((g_opt.out + L"\\profile-slow.tsv").c_str(), L"wb")) fwrite(slow.data(), 1, slow.size(), f), fclose(f);
}

static std::vector<Thread*> g_traced;  // con g_threads_lock
void notify_sequence(Thread* t, u32 import) {
    if (!t || import == t->seq_last) return;  // las repeticiones seguidas cuentan una vez
    if (!t->seq) {
        t->seq = new std::vector<u32>;
        AcquireSRWLockExclusive(&g_threads_lock);
        g_traced.push_back(t);
        ReleaseSRWLockExclusive(&g_threads_lock);
    }
    t->seq_last = import;
    if (t->seq->size() < 5000000) t->seq->push_back(import);
}
void write_sequences() {
    AcquireSRWLockShared(&g_threads_lock);
    for (Thread* t : g_traced) {
        std::string text, name = t->name;
        for (char& ch : name) if (!isalnum(u8(ch))) ch = '_';
        for (size_t i = 0, n = t->seq->size(); i < n; i++) text += import_name((*t->seq)[i]), text += '\n';
        std::wstring path = g_opt.out + L"\\seq-" + widen(name) + L"-" + std::to_wstring(t->id) + L".txt";
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD done;
        WriteFile(h, text.data(), DWORD(text.size()), &done, nullptr);
        CloseHandle(h);
    }
    ReleaseSRWLockShared(&g_threads_lock);
}

// ---- Espera y despertar por dirección. us < 0: sin límite. Devuelve false si venció el plazo.
static bool wait_value(std::atomic<u32>& a, u32 seen, i64 us = -1) {
    DWORD ms = us < 0 ? INFINITE : DWORD(std::min<i64>((us + 999) / 1000, 0x7FFFFFFF));
    return WaitOnAddress(&a, &seen, 4, ms) || GetLastError() != ERROR_TIMEOUT;
}
static i64 left_us(i64 deadline) { return deadline < 0 ? -1 : std::max<i64>(0, deadline - i64(process_time_us())); }

// ---- Mutex
enum { M_ERRORCHECK = 1, M_RECURSIVE = 2, M_NORMAL = 3, M_ADAPTIVE = 4 };
struct Mutex : LowObject {
    std::atomic<u32> state{0};  // 0 libre, 1 tomado, 2 tomado y con alguien esperando
    std::atomic<Thread*> owner{nullptr};
    int type = M_ERRORCHECK, count = 0;
};
struct MutexAttr : LowObject { int type = M_ERRORCHECK, protocol = 0; };

template <class T> static T* lazy(std::atomic<T*>* slot) {  // 0 y 1 son los inicializadores estáticos
    T* m = slot->load();
    if (u64(m) > 1) return m;
    T* fresh = new T;
    if constexpr (std::is_same_v<T, Mutex>) if (u64(m) == 1) fresh->type = M_ADAPTIVE;
    if (slot->compare_exchange_strong(m, fresh)) return fresh;
    delete fresh;
    return m;
}

static int mutex_init(std::atomic<Mutex*>* out, MutexAttr* const* attr) {
    if (!out) return G_EINVAL;
    Mutex* m = new Mutex;
    if (attr && *attr) m->type = (*attr)->type;
    out->store(m);
    return 0;
}
static int mutex_lock(std::atomic<Mutex*>* slot, i64 timeout = -1, bool try_only = false) {
    if (!slot) return G_EINVAL;
    Mutex* m = lazy(slot);
    Thread* me = current_thread();
    if (m->owner.load(std::memory_order_relaxed) == me) {
        if (m->type == M_RECURSIVE) return m->count++, 0;
        if (try_only) return G_EBUSY;
        if (m->type != M_NORMAL) return G_EDEADLK;
    }
    u32 free = 0;
    if (!m->state.compare_exchange_strong(free, 1)) {
        if (try_only) return G_EBUSY;
        i64 deadline = timeout < 0 ? -1 : i64(process_time_us()) + timeout;
        for (int spin = 0; spin < 200; spin++) {
            YieldProcessor();
            free = 0;
            if (m->state.compare_exchange_weak(free, 1)) goto taken;
        }
        while (m->state.exchange(2) != 0) {
            i64 left = left_us(deadline);
            if (left == 0) return G_ETIMEDOUT;
            wait_value(m->state, 2, left);
        }
    }
taken:
    m->owner = me;
    m->count = 1;
    return 0;
}
static int mutex_unlock(std::atomic<Mutex*>* slot) {
    if (!slot || u64(slot->load()) <= 1) return G_EINVAL;
    Mutex* m = slot->load();
    if (m->owner != current_thread()) return G_EPERM;
    if (--m->count > 0) return 0;
    m->owner = nullptr;
    if (m->state.exchange(0) == 2) WakeByAddressSingle(&m->state);
    return 0;
}
static int mutex_destroy(std::atomic<Mutex*>* slot) {
    if (!slot) return G_EINVAL;
    Mutex* m = slot->load();
    if (u64(m) <= 1) return 0;
    if (m->state.load()) return G_EBUSY;
    slot->store(nullptr);
    delete m;
    return 0;
}

// ---- Condiciones. El juego espera una sola vez, sin volver a mirar lo que esperaba (cola de trabajos,
// eboot+0x208bf20): un aviso despierta exactamente a un hilo, y nadie despierta sin aviso.
struct Waiter { std::atomic<u32> woken{0}; };
struct Cond : LowObject { SRWLOCK lock = SRWLOCK_INIT; std::deque<Waiter*> waiters; };
static int cond_wait(std::atomic<Cond*>* slot, std::atomic<Mutex*>* mutex, i64 timeout) {
    if (!slot || !mutex) return G_EINVAL;
    Cond* c = lazy(slot);
    Mutex* m = mutex->load();
    if (u64(m) <= 1 || m->owner != current_thread()) return G_EPERM;
    i64 deadline = timeout < 0 ? -1 : i64(process_time_us()) + timeout;
    Waiter w;
    AcquireSRWLockExclusive(&c->lock);
    c->waiters.push_back(&w);
    ReleaseSRWLockExclusive(&c->lock);
    int count = m->count, err = 0;
    m->count = 1;
    mutex_unlock(mutex);
    while (!w.woken.load()) {
        i64 left = left_us(deadline);
        if (left) { wait_value(w.woken, 0, left); continue; }
        AcquireSRWLockExclusive(&c->lock);
        if (std::erase(c->waiters, &w)) err = G_ETIMEDOUT;  // si no está, alguien lo acaba de avisar
        ReleaseSRWLockExclusive(&c->lock);
        if (err) break;
    }
    mutex_lock(mutex);
    m->count = count;
    return err;
}
static int cond_wake(std::atomic<Cond*>* slot, bool all) {
    if (!slot) return G_EINVAL;
    Cond* c = lazy(slot);
    AcquireSRWLockExclusive(&c->lock);
    while (!c->waiters.empty()) {
        Waiter* w = c->waiters.front();
        c->waiters.pop_front();
        w->woken = 1;
        WakeByAddressSingle(&w->woken);
        if (!all) break;
    }
    ReleaseSRWLockExclusive(&c->lock);
    return 0;
}
template <class T> static int destroy(std::atomic<T*>* slot) {
    if (!slot) return G_EINVAL;
    T* v = slot->exchange(nullptr);
    if (u64(v) > 1) delete v;
    return 0;
}

// ---- Rwlock: state = número de lectores, o kWriter.
constexpr u32 kWriter = 0x80000000;
struct Rwlock : LowObject { std::atomic<u32> state{0}; std::atomic<Thread*> owner{nullptr}; };
static int rw_lock(std::atomic<Rwlock*>* slot, bool write, i64 timeout = -1, bool try_only = false) {
    if (!slot) return G_EINVAL;
    Rwlock* l = lazy(slot);
    if (l->owner == current_thread()) return try_only ? G_EBUSY : G_EDEADLK;
    i64 deadline = timeout < 0 ? -1 : i64(process_time_us()) + timeout;
    for (;;) {
        u32 s = l->state.load();
        if (write ? s == 0 : s < kWriter) {
            if (!l->state.compare_exchange_weak(s, write ? kWriter : s + 1)) continue;
            if (write) l->owner = current_thread();
            return 0;
        }
        if (try_only) return G_EBUSY;
        i64 left = left_us(deadline);
        if (left == 0) return G_ETIMEDOUT;
        wait_value(l->state, s, left);
    }
}
static int rw_unlock(std::atomic<Rwlock*>* slot) {
    if (!slot || u64(slot->load()) <= 1) return G_EINVAL;
    Rwlock* l = slot->load();
    u32 s = l->state.load();
    if (s == kWriter) {
        if (l->owner != current_thread()) return G_EPERM;
        l->owner = nullptr;
        l->state = 0;
        WakeByAddressAll(&l->state);
    } else {
        if (!s) return G_EPERM;
        if (l->state.fetch_sub(1) == 1) WakeByAddressAll(&l->state);
    }
    return 0;
}

// ---- Las dos caras de cada función: scePthread* devuelve 0x8002xxxx; pthread_*, el errno.
#define BOTH(sce, posix, params, call)                                  \
    HLE(int, sce, params) { return sce_error(call); }                   \
    HLE(int, posix, params) { return call; }
using PMutex = std::atomic<Mutex*>*;
using PCond = std::atomic<Cond*>*;
using PRw = std::atomic<Rwlock*>*;
struct Timespec { i64 sec, nsec; };
static i64 until(const Timespec* abs) {  // plazo absoluto de CLOCK_REALTIME -> microsegundos que faltan
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    i64 now = i64((u64(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) - 116444736000000000ull) / 10;
    return std::max<i64>(0, abs->sec * 1000000 + abs->nsec / 1000 - now);
}

BOTH(scePthreadMutexLock, pthread_mutex_lock, (PMutex m), mutex_lock(m))
BOTH(scePthreadMutexTrylock, pthread_mutex_trylock, (PMutex m), mutex_lock(m, -1, true))
BOTH(scePthreadMutexUnlock, pthread_mutex_unlock, (PMutex m), mutex_unlock(m))
BOTH(scePthreadMutexDestroy, pthread_mutex_destroy, (PMutex m), mutex_destroy(m))
HLE(int, scePthreadMutexInit, (PMutex m, MutexAttr* const* a, const char*)) { return sce_error(mutex_init(m, a)); }
HLE(int, pthread_mutex_init, (PMutex m, MutexAttr* const* a)) { return mutex_init(m, a); }
HLE(int, scePthreadMutexTimedlock, (PMutex m, u32 us)) { return sce_error(mutex_lock(m, us)); }
static int mattr_set(MutexAttr** a, int type) { return type < 1 || type > 4 ? G_EINVAL : ((*a)->type = type, 0); }
BOTH(scePthreadMutexattrInit, pthread_mutexattr_init, (MutexAttr** a), (*a = new MutexAttr, 0))
BOTH(scePthreadMutexattrDestroy, pthread_mutexattr_destroy, (MutexAttr** a), (delete *a, *a = nullptr, 0))
BOTH(scePthreadMutexattrSettype, pthread_mutexattr_settype, (MutexAttr** a, int type), mattr_set(a, type))
HLE(int, scePthreadMutexattrSetprotocol, (MutexAttr** a, int p)) { (*a)->protocol = p; return 0; }

HLE(int, scePthreadCondInit, (PCond c, void*, const char*)) { c->store(new Cond); return 0; }
HLE(int, pthread_cond_init, (PCond c, void*)) { c->store(new Cond); return 0; }
BOTH(scePthreadCondDestroy, pthread_cond_destroy, (PCond c), destroy(c))
BOTH(scePthreadCondSignal, pthread_cond_signal, (PCond c), cond_wake(c, false))
BOTH(scePthreadCondBroadcast, pthread_cond_broadcast, (PCond c), cond_wake(c, true))
BOTH(scePthreadCondWait, pthread_cond_wait, (PCond c, PMutex m), cond_wait(c, m, -1))
HLE(int, scePthreadCondTimedwait, (PCond c, PMutex m, u32 us)) { return sce_error(cond_wait(c, m, us)); }
HLE(int, pthread_cond_timedwait, (PCond c, PMutex m, const Timespec* abs)) { return cond_wait(c, m, until(abs)); }

HLE(int, scePthreadRwlockInit, (PRw l, void*, const char*)) { l->store(new Rwlock); return 0; }
HLE(int, scePthreadRwlockDestroy, (PRw l)) { return sce_error(destroy(l)); }
HLE(int, scePthreadRwlockRdlock, (PRw l)) { return sce_error(rw_lock(l, false)); }
HLE(int, scePthreadRwlockWrlock, (PRw l)) { return sce_error(rw_lock(l, true)); }
HLE(int, scePthreadRwlockTryrdlock, (PRw l)) { return sce_error(rw_lock(l, false, -1, true)); }
HLE(int, scePthreadRwlockTrywrlock, (PRw l)) { return sce_error(rw_lock(l, true, -1, true)); }
HLE(int, scePthreadRwlockTimedrdlock, (PRw l, u32 us)) { return sce_error(rw_lock(l, false, us)); }
HLE(int, scePthreadRwlockTimedwrlock, (PRw l, u32 us)) { return sce_error(rw_lock(l, true, us)); }
HLE(int, scePthreadRwlockUnlock, (PRw l)) { return sce_error(rw_unlock(l)); }

// ---- Atributos y ciclo de vida de los hilos
struct SchedParam { int priority; };
BOTH(scePthreadAttrInit, pthread_attr_init, (Attr** a), (*a = new Attr, 0))
BOTH(scePthreadAttrDestroy, pthread_attr_destroy, (Attr** a), (delete *a, *a = nullptr, 0))
BOTH(scePthreadAttrSetstacksize, pthread_attr_setstacksize, (Attr** a, u64 n), (n < 0x4000 ? G_EINVAL : ((*a)->stack = n, 0)))
BOTH(scePthreadAttrSetdetachstate, pthread_attr_setdetachstate, (Attr** a, int d), ((*a)->detach = d, 0))
BOTH(scePthreadAttrSetschedparam, pthread_attr_setschedparam, (Attr** a, const SchedParam* p), ((*a)->priority = p->priority, 0))
HLE(int, scePthreadAttrSetschedpolicy, (Attr** a, int p)) { (*a)->policy = p; return 0; }
HLE(int, scePthreadAttrSetinheritsched, (Attr** a, int p)) { (*a)->inherit = p; return 0; }
HLE(int, scePthreadAttrSetaffinity, (Attr** a, u64 mask)) { (*a)->affinity = mask; return 0; }
HLE(int, scePthreadAttrGetaffinity, (Attr* const* a, u64* mask)) { *mask = (*a)->affinity; return 0; }
HLE(int, scePthreadAttrGet, (Thread* t, Attr** a)) { **a = t->attr; return 0; }

int guest_thread(GUEST void* (*entry)(void*), void* arg, const char* name) { return create_thread(nullptr, nullptr, entry, arg, name); }

HLE(int, scePthreadCreate, (Thread** out, Attr* const* a, GUEST void* (*fn)(void*), void* arg, const char* name)) {
    return sce_error(create_thread(out, a, fn, arg, name));
}
HLE(int, pthread_create, (Thread** out, Attr* const* a, GUEST void* (*fn)(void*), void* arg)) {
    return create_thread(out, a, fn, arg, "posix");
}
HLE(int, pthread_create_name_np, (Thread** out, Attr* const* a, GUEST void* (*fn)(void*), void* arg, const char* name)) {
    return create_thread(out, a, fn, arg, name);
}
static int join(Thread* t, void** result) {
    if (!t) return G_ESRCH;
    if (t == current_thread()) return G_EDEADLK;
    if (!t->handle) return G_EINVAL;
    WaitForSingleObject(t->handle, INFINITE);
    if (result) *result = t->result;
    CloseHandle(t->handle);
    t->handle = nullptr;
    return 0;
}
BOTH(scePthreadJoin, pthread_join, (Thread* t, void** r), join(t, r))
HLE(int, scePthreadDetach, (Thread* t)) { if (!t) return sce_error(G_ESRCH); t->attr.detach = 1; return 0; }
HLE(void, scePthreadExit, (void* r)) { finish_thread(r); }
HLE_ALIAS(pthread_exit, scePthreadExit);
HLE(Thread*, scePthreadSelf, ()) { return current_thread(); }
HLE_ALIAS(pthread_self, scePthreadSelf);
HLE(int, scePthreadEqual, (Thread* a, Thread* b)) { return a == b; }
HLE(int, scePthreadRename, (Thread* t, const char* name)) {
    snprintf(t->name, sizeof t->name, "%s", name ? name : "");
    if (t->handle) SetThreadDescription(t->handle, widen(t->name).c_str());
    return 0;
}
HLE(int, scePthreadGetprio, (Thread* t, int* p)) { if (!t) return sce_error(G_ESRCH); *p = t->attr.priority; return 0; }
HLE(int, scePthreadSetprio, (Thread* t, int p)) { if (!t) return sce_error(G_ESRCH); t->attr.priority = p; return 0; }
HLE(int, scePthreadGetaffinity, (Thread* t, u64* m)) { if (!t) return sce_error(G_ESRCH); *m = t->attr.affinity; return 0; }
HLE(int, scePthreadSetaffinity, (Thread* t, u64 m)) { if (!t) return sce_error(G_ESRCH); t->attr.affinity = m; return 0; }
HLE(void, scePthreadYield, ()) { SwitchToThread(); }
HLE(int, sched_yield, ()) { SwitchToThread(); return 0; }

struct Once { std::atomic<u32> state; u32 pad; void* mutex; };  // 0 sin hacer, 1 hecho, 2 en curso
HLE(int, scePthreadOnce, (Once* once, GUEST void (*fn)())) {
    for (;;) {
        u32 s = 0;
        if (once->state.compare_exchange_strong(s, 2)) {
            fn();
            once->state = 1;
            WakeByAddressAll(&once->state);
            return 0;
        }
        if (s == 1) return 0;
        wait_value(once->state, s);
    }
}
HLE(int, scePthreadKeyCreate, (u32* key, GUEST void (*dtor)(void*))) {
    AcquireSRWLockExclusive(&g_keys_lock);
    *key = g_next_key < 128 ? g_next_key++ : 0;
    if (*key) g_key_dtors[*key] = dtor;
    ReleaseSRWLockExclusive(&g_keys_lock);
    return *key ? 0 : sce_error(G_EAGAIN);
}
HLE(int, scePthreadKeyDelete, (u32 key)) {
    AcquireSRWLockExclusive(&g_keys_lock);
    g_key_dtors.erase(key);
    ReleaseSRWLockExclusive(&g_keys_lock);
    return 0;
}
HLE(void*, scePthreadGetspecific, (u32 key)) { return key < 128 ? current_thread()->specific[key] : nullptr; }
HLE(int, scePthreadSetspecific, (u32 key, void* v)) {
    if (!key || key >= 128) return sce_error(G_EINVAL);
    current_thread()->specific[key] = v;
    return 0;
}
HLE(void, __pthread_cxa_finalize, (void*)) {}

HLE(void*, __tls_get_addr, (const u64* index)) {
    Module* m = module_by_id(int(index[0]));
    if (!m) fatal("__tls_get_addr: módulo %llu", index[0]);
    return reinterpret_cast<u8*>(current_thread()) - m->tls_offset + index[1];
}

void sleep_us(u64 us) {
    Thread* t = current_thread();
    if (!us) { SwitchToThread(); return; }
    if (!t->timer) t->timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -i64(us) * 10;
    SetWaitableTimer(t->timer, &due, 0, nullptr, nullptr, FALSE);
    WaitForSingleObject(t->timer, INFINITE);
}

// ---- Semáforos
struct Sema : LowObject { SRWLOCK lock = SRWLOCK_INIT; CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT; int count, max; };
HLE(int, sceKernelCreateSema, (Sema** out, const char*, u32, int init, int max, void*)) {
    if (!out || init < 0 || max <= 0 || init > max) return sce_error(G_EINVAL);
    *out = new Sema;
    (*out)->count = init;
    (*out)->max = max;
    return 0;
}
HLE(int, sceKernelDeleteSema, (Sema* s)) { delete s; return 0; }
HLE(int, sceKernelSignalSema, (Sema* s, int n)) {
    AcquireSRWLockExclusive(&s->lock);
    bool ok = n > 0 && s->count + n <= s->max;
    if (ok) s->count += n;
    ReleaseSRWLockExclusive(&s->lock);
    if (ok) WakeAllConditionVariable(&s->cv);
    return ok ? 0 : sce_error(G_EINVAL);
}
static int sema_wait(Sema* s, int need, i64 timeout) {
    i64 deadline = timeout < 0 ? -1 : i64(process_time_us()) + timeout;
    AcquireSRWLockExclusive(&s->lock);
    while (s->count < need) {
        i64 left = left_us(deadline);
        if (left == 0) { ReleaseSRWLockExclusive(&s->lock); return G_ETIMEDOUT; }
        SleepConditionVariableSRW(&s->cv, &s->lock, left < 0 ? INFINITE : DWORD((left + 999) / 1000), 0);
    }
    s->count -= need;
    ReleaseSRWLockExclusive(&s->lock);
    return 0;
}
HLE(int, sceKernelPollSema, (Sema* s, int need)) { return sema_wait(s, need, 0) ? sce_error(G_EBUSY) : 0; }
HLE(int, sceKernelWaitSema, (Sema* s, int need, u32* us)) {
    u64 start = process_time_us();
    int err = sema_wait(s, need, us ? i64(*us) : -1);
    if (us) *us = u32(std::max<i64>(0, i64(*us) - i64(process_time_us() - start)));
    return sce_error(err);
}

// ---- Colas de eventos
struct Equeue : LowObject { SRWLOCK lock = SRWLOCK_INIT; CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT; std::deque<KernelEvent> events; };
void equeue_post(Equeue* eq, const KernelEvent& ev) {
    AcquireSRWLockExclusive(&eq->lock);
    bool merged = false;  // como en kqueue: un mismo evento pendiente no se duplica
    for (KernelEvent& e : eq->events)
        if (e.ident == ev.ident && e.filter == ev.filter) e = ev, merged = true;
    if (!merged) eq->events.push_back(ev);
    ReleaseSRWLockExclusive(&eq->lock);
    WakeAllConditionVariable(&eq->cv);
}
HLE(int, sceKernelCreateEqueue, (Equeue** out, const char* name)) {
    *out = new Equeue;
    logf("cola de eventos «%s» = %p", name ? name : "", static_cast<void*>(*out));
    return 0;
}
HLE(int, sceKernelDeleteEqueue, (Equeue* eq)) { delete eq; return 0; }
HLE(int, sceKernelWaitEqueue, (Equeue* eq, KernelEvent* ev, int num, int* out, const u32* us)) {
    if (!eq || !ev || num < 1) return sce_error(G_EINVAL);
    i64 deadline = us ? i64(process_time_us()) + *us : -1;
    AcquireSRWLockExclusive(&eq->lock);
    while (eq->events.empty()) {
        i64 left = left_us(deadline);
        if (left == 0) break;
        SleepConditionVariableSRW(&eq->cv, &eq->lock, left < 0 ? INFINITE : DWORD((left + 999) / 1000), 0);
    }
    int n = 0;
    for (; n < num && !eq->events.empty(); n++) ev[n] = eq->events.front(), eq->events.pop_front();
    ReleaseSRWLockExclusive(&eq->lock);
    if (out) *out = n;
    return n ? 0 : sce_error(G_ETIMEDOUT);
}
