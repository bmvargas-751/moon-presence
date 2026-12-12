// Partidas guardadas: cada una es una carpeta en <usuario>/savedata. No toca las de ningún emulador.
// Con «Congelar guardado» (#76), clona <usuario>/savedata a <out>/savedata-frozen y redirige ahí lecturas y escrituras:
// el guardado automático del juego sigue funcionando sin errores y la partida real en disco queda intacta.
#include "common.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace {

enum : int { ERR_PARAM = int(0x809F0000), ERR_BUSY = int(0x809F0003), ERR_EXISTS = int(0x809F0007), ERR_NOT_FOUND = int(0x809F0008) };
enum { MODE_CREATE = 4 };
struct Mount { i32 user; const char* title; const char* dir; const void* fingerprint; u64 blocks; u32 mode; u8 reserved[32]; };
struct MountResult { char point[16]; u64 required; u32 unused, status; u8 reserved[28]; };
struct Search { i32 user; const char* title; const char* dir; u32 key, order; u8 reserved[32]; };
struct Param { char title[128], subtitle[128], detail[1024]; u32 user; u32 pad; i64 mtime; u8 reserved[32]; };
static_assert(sizeof(Param) == 1328);
struct Info { u64 blocks, free; u8 reserved[32]; };
struct SearchResult { u32 hits; char (*names)[32]; u32 capacity, set; Param* params; Info* infos; u8 reserved[12]; };
struct Icon { const void* data; u64 capacity, size; };

std::mutex g_lock;
std::string g_mounted[16];  // carpeta montada en /savedataN
std::atomic<bool> g_frozen{false};
bool g_auto_armed = true;

std::wstring user_root() {
    std::wstring r = g_opt.user + L"\\savedata";
    CreateDirectoryW(r.c_str(), nullptr);
    return r;
}
std::wstring frozen_root() {
    std::wstring r = g_opt.out + L"\\savedata-frozen";
    CreateDirectoryW(r.c_str(), nullptr);
    return r;
}
std::wstring root() { return g_frozen.load(std::memory_order_relaxed) ? frozen_root() : user_root(); }

void wipe_tree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) wipe_tree(p);
            else DeleteFileW(p.c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

void copy_tree(const std::wstring& src, const std::wstring& dst) {
    CreateDirectoryW(dst.c_str(), nullptr);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((src + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring sp = src + L"\\" + fd.cFileName, dp = dst + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) copy_tree(sp, dp);
        else CopyFileW(sp.c_str(), dp.c_str(), FALSE);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void freeze_unlocked(bool on) {
    if (g_frozen.load(std::memory_order_relaxed) == on) return;
    if (on) {
        std::wstring fr = g_opt.out + L"\\savedata-frozen";
        wipe_tree(fr);
        copy_tree(user_root(), fr);
    }
    g_frozen.store(on, std::memory_order_release);
}

bool safe(const char* name) {
    if (!name || !*name || strlen(name) >= 32) return false;
    for (const char* c = name; *c; c++) if (!isalnum(u8(*c)) && !strchr("_-.", *c)) return false;
    return strcmp(name, ".") && strcmp(name, "..");
}
bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool match(const char* pattern, const char* s) {  // % vale por cualquier texto y _ por un carácter
    if (!*pattern) return !*s;
    if (*pattern == '%') return match(pattern + 1, s) || (*s && match(pattern, s + 1));
    return *s && (*pattern == '_' || *pattern == *s) && match(pattern + 1, s + 1);
}
bool load(const std::wstring& path, void* buf, u64 n, i64 offset = 0) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED ov = {};
    ov.Offset = DWORD(offset);
    DWORD got = 0;
    ReadFile(h, buf, DWORD(n), &got, &ov);
    CloseHandle(h);
    return got == n;
}
bool store(const std::wstring& path, const void* buf, u64 n, i64 offset = 0) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED ov = {};
    ov.Offset = DWORD(offset);
    DWORD done = 0;
    WriteFile(h, buf, DWORD(n), &done, &ov);
    CloseHandle(h);
    return done == n;
}
int slot_of(const char* point) {
    int i = -1;
    return point && sscanf(point, "/savedata%d", &i) == 1 && i >= 0 && i < 16 && !g_mounted[i].empty() ? i : -1;
}
std::wstring meta(const std::string& dir, const wchar_t* ext) { return root() + L"\\" + widen(dir) + ext; }

}  // namespace

bool savedata_frozen() { return g_frozen.load(std::memory_order_acquire); }
void savedata_set_frozen(bool freeze) {
    std::lock_guard lock(g_lock);
    freeze_unlocked(freeze);
}
void savedata_auto_freeze() {
    if (!g_opt.play) return;
    std::lock_guard lock(g_lock);
    if (!g_frozen && g_auto_armed) {
        freeze_unlocked(true);
        logf("partidas: guardado congelado automáticamente al modificar el estado en --play");
    }
}
void savedata_user_toggle_freeze() {
    std::lock_guard lock(g_lock);
    bool next = !g_frozen;
    g_auto_armed = next;
    freeze_unlocked(next);
    logf("partidas: guardado %s por el usuario", next ? "congelado (copia en OUT)" : "activo (partida real)");
}

// Para files.cpp: «0/archivo» -> carpeta de la partida montada en /savedata0.
bool savedata_path(int index, std::wstring& out) {
    std::lock_guard lock(g_lock);
    if (index < 0 || index >= 16 || g_mounted[index].empty()) return false;
    out = root() + L"\\" + widen(g_mounted[index]);
    return true;
}

static HostSymbol reg_init("sceSaveDataInitialize", reinterpret_cast<void*>(+[]() GUEST -> int { return 0; }));
static HostSymbol reg_term("sceSaveDataTerminate", reinterpret_cast<void*>(+[]() GUEST -> int { return 0; }));

HLE(int, sceSaveDataMount, (const Mount* m, MountResult* r)) {
    if (!m || !r || !safe(m->dir)) return ERR_PARAM;
    std::lock_guard lock(g_lock);
    std::wstring path = root() + L"\\" + widen(m->dir);
    int slot = -1, err = 0;
    for (int i = 15; i >= 0; i--) {
        if (g_mounted[i].empty()) slot = i;
        else if (g_mounted[i] == m->dir) err = ERR_BUSY;
    }
    if (slot < 0) err = ERR_BUSY;
    if (!err && (m->mode & MODE_CREATE) && exists(path)) err = ERR_EXISTS;
    if (!err && !(m->mode & MODE_CREATE) && !exists(path)) err = ERR_NOT_FOUND;
    logf("partida «%s»%s: montar con modo %#x, %llu bloques = %#x", m->dir, g_frozen ? " (congelada)" : "", m->mode, m->blocks, u32(err));
    if (err) return err;
    CreateDirectoryW(path.c_str(), nullptr);
    g_mounted[slot] = m->dir;
    *r = {};
    snprintf(r->point, sizeof r->point, "/savedata%d", slot);
    r->status = m->mode & MODE_CREATE ? 1 : 0;
    return 0;
}
HLE(int, sceSaveDataUmount, (const char* point)) {
    std::lock_guard lock(g_lock);
    int i = slot_of(point);
    if (i < 0) return ERR_NOT_FOUND;
    logf("partida «%s»%s: desmontar", g_mounted[i].c_str(), g_frozen ? " (congelada)" : "");
    g_mounted[i].clear();
    return 0;
}
HLE(int, sceSaveDataDirNameSearch, (const Search* c, SearchResult* r)) {
    if (!c || !r) return ERR_PARAM;
    std::lock_guard lock(g_lock);
    std::vector<std::string> found;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root() + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::string name = narrow(fd.cFileName);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && safe(name.c_str()) && (!c->dir || match(c->dir, name.c_str())))
                found.push_back(name);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    r->hits = u32(found.size());
    r->set = r->names ? std::min<u32>(r->capacity, r->hits) : 0;
    for (u32 i = 0; i < r->set; i++) {
        snprintf(r->names[i], 32, "%s", found[i].c_str());
        if (r->params && !load(meta(found[i], L".param"), &r->params[i], sizeof(Param))) r->params[i] = {};
        if (r->infos) r->infos[i] = {1024, 512, {}};
    }
    logf("partidas: buscar «%s» = %u", c->dir ? c->dir : "", r->hits);
    return 0;
}
HLE(int, sceSaveDataSetParam, (const char* point, u32 type, const void* buf, u64 size)) {
    static const struct { u32 at, size; } fields[] = {{0, sizeof(Param)}, {0, 128}, {128, 128}, {256, 1024}, {1280, 4}, {1288, 8}};
    std::lock_guard lock(g_lock);
    int i = slot_of(point);
    if (i < 0) return ERR_NOT_FOUND;
    if (type > 5 || !buf) return ERR_PARAM;
    Param p = {};
    load(meta(g_mounted[i], L".param"), &p, sizeof p);
    memcpy(reinterpret_cast<u8*>(&p) + fields[type].at, buf, std::min<u64>(size, fields[type].size));
    return store(meta(g_mounted[i], L".param"), &p, sizeof p) ? 0 : ERR_PARAM;
}
HLE(int, sceSaveDataSaveIcon, (const char* point, const Icon* icon)) {
    std::lock_guard lock(g_lock);
    int i = slot_of(point);
    if (i < 0) return ERR_NOT_FOUND;
    if (!icon || !icon->data) return ERR_PARAM;  // #94
    return store(meta(g_mounted[i], L".png"), icon->data, icon->size) ? 0 : ERR_PARAM;
}
struct Delete { i32 user; const char* title; const char* dir; u32 unused; u8 reserved[32]; };
HLE(int, sceSaveDataDelete, (const Delete* d)) {
    if (!d || !safe(d->dir)) return ERR_PARAM;
    std::lock_guard lock(g_lock);
    std::wstring from = root() + L"\\" + widen(d->dir);
    if (!exists(from)) return ERR_NOT_FOUND;
    std::wstring to = from + L"~borrada-" + std::to_wstring(GetTickCount64());
    logf("partida «%s»: borrar (se aparta)", d->dir);
    return MoveFileW(from.c_str(), to.c_str()) ? 0 : ERR_PARAM;
}

static std::wstring memory_file() { return root() + L"\\sdmemory.dat"; }
HLE(int, sceSaveDataSetupSaveDataMemory, (i32, u64 size, const void*)) {
    std::lock_guard lock(g_lock);
    logf("partidas: memoria de %llu bytes", size);
    if (!exists(memory_file())) {
        std::vector<u8> zero(size);
        store(memory_file(), zero.data(), size);
    }
    return 0;
}
HLE(int, sceSaveDataGetSaveDataMemory, (i32, void* buf, u64 n, i64 off)) {
    std::lock_guard lock(g_lock);
    return load(memory_file(), buf, n, off) ? 0 : int(0x809F0012);
}
HLE(int, sceSaveDataSetSaveDataMemory, (i32, const void* buf, u64 n, i64 off)) {
    std::lock_guard lock(g_lock);
    return store(memory_file(), buf, n, off) ? 0 : ERR_PARAM;
}

// Salir sin cortar una escritura de la partida (#44): el juego monta, escribe y desmonta en unos 30 ms, cada pocos segundos.
// Se espera a que no quede ninguna montada y se sale con el candado tomado, para que no empiece otra. Como mucho, 5 s.
void savedata_exit(const char* why, bool again) {
    for (int i = 0;; i++) {
        g_lock.lock();
        int busy = -1;
        for (int j = 0; j < 16; j++) if (!g_mounted[j].empty()) busy = j;
        if (busy < 0 || i == 500) {
            if (busy < 0) logf("salir (%s): ninguna partida montada", why);
            else logf("salir (%s): «%s» sigue montada tras 5 s; se sale igual", why, g_mounted[busy].c_str());
            telemetry_close(why);
            if (again) {  // reiniciar (#77): el mismo ejecutable, con la misma línea de órdenes y la misma carpeta
                std::wstring line = GetCommandLineW();  // sin el --resolution de un reinicio anterior (#94): solo el nuevo
                if (size_t at = line.rfind(L" --resolution "); at != line.npos && line.find(L' ', at + 14) == line.npos) line.resize(at);
                line += L" --resolution " + std::to_wstring(g_opt.next_height * 16 / 9) + L"x" + std::to_wstring(g_opt.next_height);
                STARTUPINFOW si{};
                si.cb = sizeof si;
                si.dwFlags = STARTF_USESTDHANDLES;
                si.hStdInput = GetStdHandle(STD_INPUT_HANDLE), si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE), si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
                for (HANDLE h : {si.hStdInput, si.hStdOutput, si.hStdError})
                    if (h && h != INVALID_HANDLE_VALUE) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
                PROCESS_INFORMATION pi{};  // AllowSetForegroundWindow: el foco, al nuevo (#106)
                if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi))
                    AllowSetForegroundWindow(pi.dwProcessId), CloseHandle(pi.hThread), CloseHandle(pi.hProcess), logf("reiniciar (%s): abierto de nuevo", why);
                else logf("reiniciar (%s): no se puede abrir de nuevo (%lu)", why, GetLastError());
            }
            TerminateProcess(GetCurrentProcess(), 0);
        }
        g_lock.unlock();
        Sleep(10);
    }
}
