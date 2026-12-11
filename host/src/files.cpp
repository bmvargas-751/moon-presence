// Archivos: /app0 es la carpeta del juego (solo lectura); lo demás va a la carpeta de usuario.
#include "common.h"

#include <memory>
#include <mutex>
#include <vector>

bool savedata_path(int index, std::wstring& out);  // savedata.cpp

namespace {

struct File {
    HANDLE handle = INVALID_HANDLE_VALUE;
    bool dir = false;
    std::vector<WIN32_FIND_DATAW> entries;
    size_t next = 0;
    std::wstring path;
    std::mutex io;  // la posición es de todos los hilos: leer, escribir y mover van de uno en uno (#94)
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};
SRWLOCK g_lock = SRWLOCK_INIT;
// Compartidos: si un hilo cierra el archivo mientras otro lo usa, se libera cuando acaba el último (#94).
std::vector<std::shared_ptr<File>> g_files(3);  // 0, 1 y 2 son la consola

struct Stat {
    u32 dev, ino;
    u16 mode, nlink;
    u32 uid, gid, rdev;
    i64 atime[2], mtime[2], ctime[2], size, blocks;
    u32 blksize, flags, gen, spare;
    i64 birth[2];
};
static_assert(sizeof(Stat) == 120);
enum { O_WRONLY_ = 1, O_RDWR_ = 2, O_APPEND_ = 8, O_CREAT_ = 0x200, O_TRUNC_ = 0x400, O_EXCL_ = 0x800, O_DIRECTORY_ = 0x20000 };

int win_error() {
    switch (GetLastError()) {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: return G_ENOENT;
        case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: return G_EACCES;
        case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return G_EEXIST;
        case ERROR_DIR_NOT_EMPTY: return G_ENOTEMPTY;
        default: return G_EIO;
    }
}

// Ruta de la PS4 -> ruta de Windows. writable: si el juego puede escribir ahí.
bool translate(const char* guest, std::wstring& out, bool& writable) {
    std::string_view s = guest ? guest : "";
    while (s.starts_with("//")) s.remove_prefix(1);
    if (s.find("..") != s.npos || s.find(':') != s.npos || s.empty()) return false;
    writable = false;
    if (s == "/app0" || s.starts_with("/app0/")) out = g_opt.game, s.remove_prefix(5);
    else if (s[0] != '/') out = g_opt.game + L"\\";
    else if (s.starts_with("/savedata")) {
        s.remove_prefix(9);
        int index = 0;
        while (!s.empty() && isdigit(u8(s[0]))) index = index * 10 + (s[0] - '0'), s.remove_prefix(1);
        if (!savedata_path(index, out)) return false;
        writable = true;
    } else {
        static const char* roots[] = {"/temp", "/download", "/data"};
        bool known = false;
        for (const char* r : roots) known |= s.starts_with(r);
        if (!known) return false;
        out = g_opt.user;
        writable = true;
    }
    bool app = !writable && !out.empty();  // /app0: el juego
    out += widen(s);
    for (wchar_t& c : out) if (c == L'/') c = L'\\';
    while (out.size() > 3 && out.back() == L'\\') out.pop_back();
    if (app && !g_opt.patch.empty()) {  // #93: la actualización, en su carpeta, va por delante del juego
        std::wstring p = g_opt.patch + out.substr(g_opt.game.size());
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) out = std::move(p);
    }
    return true;
}

std::shared_ptr<File> get(int fd) {
    AcquireSRWLockShared(&g_lock);
    std::shared_ptr<File> f = fd >= 3 && fd < int(g_files.size()) ? g_files[fd] : nullptr;
    ReleaseSRWLockShared(&g_lock);
    return f;
}

// Devuelven el resultado, o -errno.
i64 do_open(const char* path, int flags) {
    std::wstring w;
    bool writable = false, write = flags & (O_WRONLY_ | O_RDWR_ | O_CREAT_ | O_TRUNC_);
    if (!translate(path, w, writable)) return -G_ENOENT;
    if (write && !writable) return -G_EROFS;
    auto f = std::make_shared<File>();
    f->path = w;
    DWORD attr = GetFileAttributesW(w.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (write) return -G_EISDIR;
        f->dir = true;
        auto list = [&](const std::wstring& dir) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                bool dup = false;
                for (auto& e : f->entries) dup |= !_wcsicmp(e.cFileName, fd.cFileName);
                if (!dup) f->entries.push_back(fd);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };
        list(w);
        // #93: una carpeta que está en la actualización y en el juego se lista con lo de los dos
        if (!g_opt.patch.empty() && w.size() >= g_opt.patch.size() && !_wcsnicmp(w.c_str(), g_opt.patch.c_str(), g_opt.patch.size()))
            list(g_opt.game + w.substr(g_opt.patch.size()));
    } else {
        if (flags & O_DIRECTORY_) { return attr == INVALID_FILE_ATTRIBUTES ? -G_ENOENT : -G_ENOTDIR; }
        DWORD access = flags & O_RDWR_ ? GENERIC_READ | GENERIC_WRITE : flags & O_WRONLY_ ? GENERIC_WRITE : GENERIC_READ;
        if (flags & O_APPEND_) access = (access & ~GENERIC_WRITE) | FILE_APPEND_DATA;
        DWORD mode = flags & O_CREAT_ ? (flags & O_EXCL_ ? CREATE_NEW : flags & O_TRUNC_ ? CREATE_ALWAYS : OPEN_ALWAYS)
                                      : flags & O_TRUNC_ ? TRUNCATE_EXISTING : OPEN_EXISTING;
        f->handle = CreateFileW(w.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, mode, 0, nullptr);
        if (f->handle == INVALID_HANDLE_VALUE) return -win_error();
    }
    AcquireSRWLockExclusive(&g_lock);
    size_t fd = 3;
    while (fd < g_files.size() && g_files[fd]) fd++;
    if (fd == g_files.size()) g_files.push_back(nullptr);
    g_files[fd] = f;
    ReleaseSRWLockExclusive(&g_lock);
    return i64(fd);
}
i64 do_close(int fd) {
    AcquireSRWLockExclusive(&g_lock);
    std::shared_ptr<File> f;
    if (fd >= 3 && fd < int(g_files.size())) f = std::move(g_files[fd]);
    ReleaseSRWLockExclusive(&g_lock);
    return f || (fd >= 0 && fd < 3) ? 0 : -G_EBADF;  // el último que lo use lo cierra
}
i64 do_io(int fd, void* buf, u64 n, i64 offset, bool write) {  // offset < 0: en la posición actual
    if (write && (fd == 1 || fd == 2)) {
        logf("[juego] %.*s", int(std::min<u64>(n, 1500)), static_cast<const char*>(buf));
        return i64(n);
    }
    if (fd == 0) return 0;
    auto f = get(fd);
    if (!f) return -G_EBADF;
    if (f->dir) return -G_EISDIR;
    std::lock_guard lock(f->io);
    OVERLAPPED ov = {};
    LARGE_INTEGER zero = {}, pos = {};
    if (offset >= 0) {  // pread/pwrite no mueven la posición; Windows sí
        ov.Offset = DWORD(offset);
        ov.OffsetHigh = DWORD(offset >> 32);
        SetFilePointerEx(f->handle, zero, &pos, FILE_CURRENT);
    }
    DWORD done = 0, want = DWORD(std::min<u64>(n, 0x7FFFF000));
    OVERLAPPED* pov = offset >= 0 ? &ov : nullptr;
    BOOL ok = write ? WriteFile(f->handle, buf, want, &done, pov) : ReadFile(f->handle, buf, want, &done, pov);
    int err = ok || GetLastError() == ERROR_HANDLE_EOF ? 0 : win_error();
    if (offset >= 0) SetFilePointerEx(f->handle, pos, nullptr, FILE_BEGIN);
    return err ? -err : i64(done);
}
i64 do_seek(int fd, i64 off, int whence) {
    auto f = get(fd);
    if (!f || f->dir) return -G_EBADF;
    std::lock_guard lock(f->io);
    LARGE_INTEGER to, now;
    to.QuadPart = off;
    return whence < 0 || whence > 2 || !SetFilePointerEx(f->handle, to, &now, whence) ? -G_EINVAL : now.QuadPart;
}
void fill(Stat* st, DWORD attr, u64 size, const FILETIME& ft) {
    *st = {};
    bool dir = attr & FILE_ATTRIBUTE_DIRECTORY;
    st->mode = dir ? 0040777 : 0100777;
    st->nlink = 1;
    st->size = dir ? 65536 : i64(size);
    st->blocks = (st->size + 511) / 512;
    st->blksize = 65536;
    i64 sec = i64((u64(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10000000) - 11644473600ll;
    st->atime[0] = st->mtime[0] = st->ctime[0] = st->birth[0] = sec;
}
i64 do_stat(const char* path, Stat* st) {
    std::wstring w;
    bool writable;
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!translate(path, w, writable)) return -G_ENOENT;
    if (!GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &d)) return -win_error();
    fill(st, d.dwFileAttributes, u64(d.nFileSizeHigh) << 32 | d.nFileSizeLow, d.ftLastWriteTime);
    return 0;
}
i64 do_fstat(int fd, Stat* st) {
    if (fd >= 0 && fd < 3) { *st = {}; st->mode = 0020666; return 0; }
    auto f = get(fd);
    if (!f) return -G_EBADF;
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (f->dir) {
        if (!GetFileAttributesExW(f->path.c_str(), GetFileExInfoStandard, &d)) return -win_error();
        return fill(st, d.dwFileAttributes, 0, d.ftLastWriteTime), 0;
    }
    BY_HANDLE_FILE_INFORMATION i;
    if (!GetFileInformationByHandle(f->handle, &i)) return -win_error();
    return fill(st, i.dwFileAttributes, u64(i.nFileSizeHigh) << 32 | i.nFileSizeLow, i.ftLastWriteTime), 0;
}
i64 do_dirents(int fd, u8* buf, int n, i64* base) {
    auto f = get(fd);
    if (!f) return -G_EBADF;
    if (!f->dir) return -G_EINVAL;
    std::lock_guard lock(f->io);
    if (base) *base = i64(f->next);
    memset(buf, 0, n);
    int used = 0, last = -1;
    for (; f->next < f->entries.size(); f->next++) {
        const WIN32_FIND_DATAW& e = f->entries[f->next];
        std::string name = narrow(e.cFileName);
        int len = (8 + int(name.size()) + 1 + 3) & ~3;
        if (name.size() > 255) continue;
        if (used + len > n) break;
        *reinterpret_cast<u32*>(buf + used) = u32(f->next + 1);
        *reinterpret_cast<u16*>(buf + used + 4) = u16(len);
        buf[used + 6] = e.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? 4 : 8;
        buf[used + 7] = u8(name.size());
        memcpy(buf + used + 8, name.c_str(), name.size() + 1);
        last = used;
        used += len;
    }
    if (last >= 0) {  // el último registro llena el bloque de 512 bytes
        int full = std::min((used + 511) & ~511, n);
        *reinterpret_cast<u16*>(buf + last + 4) = u16(full - last);
        used = full;
    }
    return used;
}
i64 do_path(const char* path, int op, const char* other = nullptr) {  // 0 mkdir, 1 rmdir, 2 unlink, 3 rename
    std::wstring w, w2;
    bool writable, writable2 = true;
    if (!translate(path, w, writable) || (other && !translate(other, w2, writable2))) return -G_ENOENT;
    if (!writable || !writable2) return -G_EROFS;
    BOOL ok = op == 0 ? CreateDirectoryW(w.c_str(), nullptr) : op == 1 ? RemoveDirectoryW(w.c_str())
            : op == 2 ? DeleteFileW(w.c_str()) : MoveFileExW(w.c_str(), w2.c_str(), MOVEFILE_REPLACE_EXISTING);
    return ok ? 0 : -win_error();
}
i64 do_truncate(int fd, i64 size) {
    auto f = get(fd);
    if (!f || f->dir) return -G_EBADF;
    FILE_END_OF_FILE_INFO info;
    info.EndOfFile.QuadPart = size;
    return SetFileInformationByHandle(f->handle, FileEndOfFileInfo, &info, sizeof info) ? 0 : -win_error();
}

i64 sce(i64 r) { return r < 0 ? i64(sce_error(int(-r))) : r; }
i64 posix(i64 r) { if (r < 0) { *thread_errno() = int(-r); return -1; } return r; }

}  // namespace

// Para movie.cpp: Media Foundation abre el vídeo por su ruta de Windows.
bool guest_path(const char* guest, std::wstring& out) {
    bool writable = false;
    return translate(guest, out, writable);
}

HLE(int, sceKernelOpen, (const char* path, int flags, int)) {
    i64 r = do_open(path, flags);
    logf("abrir %s (flags %#x) = %lld", path ? path : "(nulo)", flags, r);
    return int(sce(r));
}
HLE(int, sceKernelClose, (int fd)) { return int(sce(do_close(fd))); }
HLE(i64, sceKernelRead, (int fd, void* b, u64 n)) { return sce(do_io(fd, b, n, -1, false)); }
HLE(i64, sceKernelWrite, (int fd, void* b, u64 n)) { return sce(do_io(fd, b, n, -1, true)); }
HLE(i64, sceKernelPread, (int fd, void* b, u64 n, i64 off)) { return sce(do_io(fd, b, n, off, false)); }
HLE(i64, sceKernelPwrite, (int fd, void* b, u64 n, i64 off)) { return sce(do_io(fd, b, n, off, true)); }
HLE(i64, _read, (int fd, void* b, u64 n)) { return posix(do_io(fd, b, n, -1, false)); }
HLE(i64, _write, (int fd, void* b, u64 n)) { return posix(do_io(fd, b, n, -1, true)); }
HLE(i64, sceKernelLseek, (int fd, i64 off, int whence)) { return sce(do_seek(fd, off, whence)); }
HLE(int, sceKernelStat, (const char* path, Stat* st)) {
    i64 r = do_stat(path, st);
    logf("stat %s = %lld", path ? path : "(nulo)", r);
    return int(sce(r));
}
HLE(int, stat, (const char* path, Stat* st)) { return int(posix(do_stat(path, st))); }
HLE(int, sceKernelFstat, (int fd, Stat* st)) { return int(sce(do_fstat(fd, st))); }
HLE(int, fstat, (int fd, Stat* st)) { return int(posix(do_fstat(fd, st))); }
HLE(int, sceKernelGetdirentries, (int fd, u8* buf, int n, i64* base)) { return int(sce(do_dirents(fd, buf, n, base))); }
HLE(int, sceKernelMkdir, (const char* p, int)) { return int(sce(do_path(p, 0))); }
HLE(int, mkdir, (const char* p, int)) { return int(posix(do_path(p, 0))); }
HLE(int, sceKernelRmdir, (const char* p)) { return int(sce(do_path(p, 1))); }
HLE(int, rmdir, (const char* p)) { return int(posix(do_path(p, 1))); }
HLE(int, sceKernelUnlink, (const char* p)) { return int(sce(do_path(p, 2))); }
HLE(int, sceKernelRename, (const char* a, const char* b)) { return int(sce(do_path(a, 3, b))); }
HLE(int, rename, (const char* a, const char* b)) { return int(posix(do_path(a, 3, b))); }
HLE(int, sceKernelFtruncate, (int fd, i64 n)) { return int(sce(do_truncate(fd, n))); }
HLE(int, sceKernelTruncate, (const char* p, i64 n)) {
    i64 fd = do_open(p, O_RDWR_);
    if (fd < 0) return int(sce(fd));
    i64 r = do_truncate(int(fd), n);
    do_close(int(fd));
    return int(sce(r));
}
HLE(int, sceKernelFsync, (int fd)) { auto f = get(fd); if (f && !f->dir) FlushFileBuffers(f->handle); return 0; }
