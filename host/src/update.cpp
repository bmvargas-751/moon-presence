// Versiones nuevas (#93), solo en lo instalado con Setup.exe. El juego pregunta una vez al abrirse cuál es la última
// publicada y, si el jugador quiere, abre «Setup.exe --update» y se cierra: descargar, comprobar y cambiar archivos lo hace
// ese programa (setup/src/update.rs), nunca el juego.
#include "common.h"

#include <mutex>
#include <shellapi.h>
#include <winhttp.h>

namespace {
#define REPO L"/bmvargas-751/the-hunters-dream"
std::mutex g_lock;
std::string g_new;  // la versión más nueva que esta; vacía, no hay o no se sabe

struct Version {
    unsigned n[3] = {};
    bool ok = false;
    explicit Version(const std::string& s) {
        int end = 0;
        ok = sscanf(s.c_str(), "%u.%u.%u%n", &n[0], &n[1], &n[2], &end) == 3 && size_t(end) == s.size();
    }
    bool operator>(const Version& o) const { return ok && o.ok && std::lexicographical_compare(o.n, o.n + 3, n, n + 3); }
};

// github.com/…/releases/latest contesta con la dirección de la última versión: basta la cabecera, sin seguirla ni leer nada más.
std::string latest() {
    std::string out;
    HINTERNET s = WinHttpOpen(L"the-hunters-dream", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    HINTERNET c = s ? WinHttpConnect(s, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"HEAD", REPO L"/releases/latest", nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
    DWORD off = WINHTTP_DISABLE_REDIRECTS, size = 0;
    if (r && WinHttpSetTimeouts(r, 10000, 10000, 10000, 10000) && WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) &&
        WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        wchar_t to[512];
        size = sizeof to;
        if (WinHttpQueryHeaders(r, WINHTTP_QUERY_LOCATION, nullptr, to, &size, nullptr)) {
            std::string at = narrow(to);
            if (size_t tag = at.find("/releases/tag/"); tag != at.npos) out = at.substr(tag + 14);
            if (!out.empty() && out[0] == 'v') out.erase(0, 1);
        }
    } else logf("versión: no se pudo preguntar por la última (%lu)", GetLastError());
    for (HINTERNET h : {r, c, s}) if (h) WinHttpCloseHandle(h);
    return out;
}
}  // namespace

void update_start() {
    static std::atomic<bool> once;
    if (!g_opt.installed || once.exchange(true)) return;
    CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD {
        std::string last = latest();
        if (last.empty()) return 0;
        const bool is_new = Version(last) > Version(g_opt.version);
        logf("versión: %s; la última publicada, %s%s", g_opt.version.c_str(), last.c_str(), is_new ? " (nueva)" : "");
        std::lock_guard lock(g_lock);
        if (is_new) g_new = last;
        return 0;
    }, nullptr, 0, nullptr));
}

std::string update_version() {
    std::lock_guard lock(g_lock);
    return g_new;
}

void update_run() {
    wchar_t exe[MAX_PATH];
    std::wstring setup(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
    setup = setup.substr(0, setup.rfind(L'\\') + 1) + L"Setup.exe";
    if (GetFileAttributesW(setup.c_str()) == INVALID_FILE_ATTRIBUTES) {  // sin él no se puede cambiar nada: que lo baje a mano
        logf("versión: falta Setup.exe junto al juego; se abre la página de descargas");
        ShellExecuteW(nullptr, L"open", L"https://github.com" REPO L"/releases/latest", nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    static std::wstring line;
    line = L"\"" + setup + L"\" --update";
    CloseHandle(CreateThread(nullptr, 0, [](void*) -> DWORD { return savedata_exit("actualizar desde el menú", line), 0; }, nullptr, 0, nullptr));
}
