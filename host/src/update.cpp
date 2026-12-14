// Versiones nuevas (#93), solo en lo instalado con Setup.exe. El juego pregunta una vez al abrirse cuál es la última
// publicada. Si hay una, la ofrece antes de cargarse («Setup.exe --offer», #124) y, si se dice que no, queda el aviso del
// menú («Setup.exe --update»). Descargar, comprobar y cambiar archivos lo hace ese programa (setup/src/update.rs), nunca el juego.
#include "common.h"

#include <mutex>
#include <shellapi.h>
#include <winhttp.h>

namespace {
#define REPO L"/bmvargas-751/moon-presence"
#define LEGACY_REPO L"/bmvargas-751/the-hunters-dream"
std::mutex g_lock;
std::string g_new;  // la versión más nueva que esta; vacía, no hay o no se sabe
HANDLE g_asking;    // el hilo que pregunta

struct Version {
    unsigned n[3] = {};
    bool ok = false;
    explicit Version(const std::string& s) {
        int end = 0;
        ok = sscanf(s.c_str(), "%u.%u.%u%n", &n[0], &n[1], &n[2], &end) == 3 && size_t(end) == s.size();
    }
    bool operator>(const Version& o) const { return ok && o.ok && std::lexicographical_compare(o.n, o.n + 3, n, n + 3); }
};

// github.com/…/releases/latest contesta con la dirección de la última versión: basta la cabecera, siguiendo si hace falta la
// redirección de cambio de nombre del repositorio (#130) hasta llegar a /releases/tag/.
std::string latest_at(HINTERNET c, std::wstring path) {
    for (int hop = 0; hop < 3; hop++) {
        HINTERNET r = c ? WinHttpOpenRequest(c, L"HEAD", path.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
        DWORD off = WINHTTP_DISABLE_REDIRECTS, size = 0;
        std::string loc;
        if (r && WinHttpSetTimeouts(r, 10000, 10000, 10000, 10000) && WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) &&
            WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
            wchar_t to[512];
            size = sizeof to;
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_LOCATION, nullptr, to, &size, nullptr)) loc = narrow(to);
        }
        if (r) WinHttpCloseHandle(r);
        if (loc.empty()) break;
        if (size_t tag = loc.find("/releases/tag/"); tag != loc.npos) {
            std::string out = loc.substr(tag + 14);
            if (!out.empty() && out[0] == 'v') out.erase(0, 1);
            return out;
        }
        const std::string prefix = "https://github.com/";
        if (loc.rfind(prefix, 0) == 0) path = widen(loc.substr(prefix.size() - 1));
        else if (loc[0] == '/') path = widen(loc);
        else break;
    }
    return {};
}

std::string latest() {
    HINTERNET s = WinHttpOpen(L"moon-presence", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    HINTERNET c = s ? WinHttpConnect(s, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    std::string out = latest_at(c, REPO L"/releases/latest");
    if (out.empty()) out = latest_at(c, LEGACY_REPO L"/releases/latest");
    if (out.empty()) logf("versión: no se pudo preguntar por la última (%lu)", GetLastError());
    for (HINTERNET h : {c, s}) if (h) WinHttpCloseHandle(h);
    return out;
}

// El Setup.exe instalado, entre comillas para una línea de órdenes; vacío, no está.
std::wstring setup() {
    wchar_t exe[MAX_PATH];
    std::wstring at(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
    at = at.substr(0, at.rfind(L'\\') + 1) + L"Setup.exe";
    return GetFileAttributesW(at.c_str()) == INVALID_FILE_ATTRIBUTES ? L"" : L"\"" + at + L"\"";
}
}  // namespace

void update_start() {
    static std::atomic<bool> once;
    if (!g_opt.installed || once.exchange(true)) return;
    g_asking = CreateThread(nullptr, 0, [](void*) -> DWORD {
        std::string last = latest();
        if (last.empty()) return 0;
        const bool is_new = Version(last) > Version(g_opt.version);
        logf("versión: %s; la última publicada, %s%s", g_opt.version.c_str(), last.c_str(), is_new ? " (nueva)" : "");
        std::lock_guard lock(g_lock);
        if (is_new) g_new = last;
        return 0;
    }, nullptr, 0, nullptr);
}

bool update_offer() {
    update_start();
    // MP_NO_OFFER (y THD_NO_OFFER por compatibilidad) la pone el lanzador al abrir el juego: ya se ha preguntado.
    if (!g_asking || GetEnvironmentVariableW(L"MP_NO_OFFER", nullptr, 0) || GetEnvironmentVariableW(L"THD_NO_OFFER", nullptr, 0)) return false;
    WaitForSingleObject(g_asking, 2500);  // GitHub contesta en unas décimas; si tarda más, se juega y queda el aviso del menú
    const std::string v = update_version();
    std::wstring line = setup();
    if (v.empty() || line.empty()) return false;
    line += L" --offer " + widen(v);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return logf("versión: no se puede abrir %s (%lu)", narrow(line).c_str(), GetLastError()), false;
    AllowSetForegroundWindow(pi.dwProcessId), CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    logf("versión: la ofrece Setup.exe; el juego no se abre todavía");
    return true;
}

std::string update_version() {
    std::lock_guard lock(g_lock);
    return g_new;
}

void update_run() {
    static std::wstring line;
    line = setup();
    if (line.empty()) {  // sin él no se puede cambiar nada: que lo baje a mano
        logf("versión: falta Setup.exe junto al juego; se abre la página de descargas");
        ShellExecuteW(nullptr, L"open", L"https://github.com" REPO L"/releases/latest", nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    line += L" --update";
    CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { return savedata_exit("actualizar desde el menú", line), 0; }, nullptr, 0, nullptr));
}
