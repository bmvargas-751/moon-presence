// Red, PSN y cliente HTTP del juego (#66).
//
// Sin --online (por defecto), mantiene exactamente las respuestas de consola sin conexión para no
// alterar el arranque ni la partida offline. Con --online («trace» o «http://host:puerto»), activa
// estado de red/NP con identidad local persistente en <user>\online_id.txt y puentea las 24+ funciones
// de libSceHttp hacia WinHTTP (o en memoria en modo «trace»), registrando el tráfico en out\online.log.
// Cualquier puntero devuelto al invitado (cabeceras HTTP) sale de low_alloc (< 1 TB, 40 bits).
#include "common.h"

#include <objbase.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

static GUEST int ok0() { return 0; }
#define OK(name) static HostSymbol reg_##name(#name, reinterpret_cast<void*>(&ok0))

constexpr int kErrSignedOut = int(0x80550006);
constexpr int kErrNetNotConnected = int(0x80412108);
constexpr int kErrHttpBadParam = int(0x80431072);
constexpr int kErrHttpNotFound = int(0x80431025);

bool online_active() { return !g_opt.online.empty(); }
bool online_trace_only() { return g_opt.online == "trace"; }

// ---- Registro dedicado en out\online.log
std::mutex g_olog_lock;
void online_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void online_log(const char* fmt, ...) {
    if (!online_active() || g_opt.out.empty()) return;
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof msg - 2, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    n = std::min<int>(n, sizeof msg - 2);
    if (!n || msg[n - 1] != '\n') msg[n++] = '\n';
    msg[n] = '\0';

    std::lock_guard lock(g_olog_lock);
    FILE* f = _wfopen((g_opt.out + L"\\online.log").c_str(), L"ab");
    if (!f) return;
    fprintf(f, "%8.3f %s", process_time_us() / 1e6, msg);
    fclose(f);
}

// ---- Identidad local persistente en <user>\online_id.txt (sin cuenta externa ni contraseña)
struct LocalIdentity {
    u64 account_id = 0;
    std::string token;
    std::string name;
    bool loaded = false;
};
std::mutex g_id_lock;
LocalIdentity g_identity;

u64 splitmix64(u64& x) {
    u64 z = (x += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

const LocalIdentity& ensure_identity() {
    std::lock_guard lock(g_id_lock);
    if (g_identity.loaded) {
        g_identity.name = g_opt.online_name.empty() ? "Cazador" : g_opt.online_name;
        return g_identity;
    }
    std::wstring path = g_opt.user.empty() ? L"" : (g_opt.user + L"\\online_id.txt");
    if (!path.empty()) {
        if (FILE* f = _wfopen(path.c_str(), L"rb")) {
            char line[256];
            while (fgets(line, sizeof line, f)) {
                char k[64], v[160];
                if (sscanf(line, " %63[a-z_] = %159[^\r\n]", k, v) == 2) {
                    if (!strcmp(k, "account_id")) g_identity.account_id = strtoull(v, nullptr, 16);
                    else if (!strcmp(k, "token")) g_identity.token = v;
                    else if (!strcmp(k, "name") && g_opt.online_name == "Cazador") g_identity.name = v;
                }
            }
            fclose(f);
        }
    }
    if (!g_identity.account_id || g_identity.token.size() < 32) {
        GUID g1{}, g2{};
        CoCreateGuid(&g1);
        CoCreateGuid(&g2);
        u64 seed = 0;
        memcpy(&seed, &g1, 8);
        seed ^= process_time_us() ^ (u64(GetCurrentProcessId()) << 32);
        if (!g_identity.account_id) g_identity.account_id = (splitmix64(seed) & 0x0FFFFFFFFFFFFFFFull) | 0x1000000000000000ull;
        u64 t0 = 0, t1 = 0, t2 = 0, t3 = 0;
        memcpy(&t0, reinterpret_cast<const u8*>(&g1) + 8, 8);
        memcpy(&t1, &g2, 8);
        memcpy(&t2, reinterpret_cast<const u8*>(&g2) + 8, 8);
        t3 = splitmix64(seed);
        char hex[65];
        snprintf(hex, sizeof hex, "%016llx%016llx%016llx%016llx",
                 (unsigned long long)(t0 ^ splitmix64(seed)), (unsigned long long)(t1 ^ splitmix64(seed)),
                 (unsigned long long)(t2 ^ splitmix64(seed)), (unsigned long long)t3);
        g_identity.token = hex;
        if (!path.empty()) {
            if (FILE* f = _wfopen(path.c_str(), L"wb")) {
                std::string nm = g_opt.online_name.empty() ? "Cazador" : g_opt.online_name;
                fprintf(f, "account_id = %016llx\ntoken = %s\nname = %s\n",
                        (unsigned long long)g_identity.account_id, g_identity.token.c_str(), nm.c_str());
                fclose(f);
            }
        }
    }
    if (g_identity.name.empty()) g_identity.name = g_opt.online_name.empty() ? "Cazador" : g_opt.online_name;
    g_identity.loaded = true;
    online_log("NP: identidad local lista: id=%016llx nombre=%s", (unsigned long long)g_identity.account_id, g_identity.name.c_str());
    return g_identity;
}

// Estructuras públicas de PS4 NP (x86_64)
struct SceNpOnlineId {
    char data[16];
    char term;
    char dummy[3];
};
static_assert(sizeof(SceNpOnlineId) == 20);

struct SceNpId {
    SceNpOnlineId handle;
    u8 opt[8];
    u8 reserved[8];
};
static_assert(sizeof(SceNpId) == 36);

void fill_online_id(SceNpOnlineId* out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    const LocalIdentity& id = ensure_identity();
    memcpy(out->data, id.name.data(), std::min<size_t>(id.name.size(), 16));
    out->term = '\0';
}

// ---- Utilidades de URL y cabeceras HTTP
struct ParsedUrl {
    bool https = false;
    std::string host;
    u16 port = 80;
    std::string path = "/";
    bool ok = false;
};

bool eq_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

ParsedUrl parse_url(std::string_view raw) {
    ParsedUrl u;
    size_t scheme_end = raw.find("://");
    std::string_view rest = raw;
    if (scheme_end != std::string_view::npos) {
        std::string_view sc = raw.substr(0, scheme_end);
        u.https = eq_ci(sc, "https");
        u.port = u.https ? 443 : 80;
        rest = raw.substr(scheme_end + 3);
    }
    size_t slash = rest.find('/');
    std::string_view authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
    u.path = slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));
    if (authority.empty()) return u;
    size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos && authority.find(']') == std::string_view::npos) {
        u.host = std::string(authority.substr(0, colon));
        int p = atoi(std::string(authority.substr(colon + 1)).c_str());
        if (p > 0 && p <= 65535) u.port = u16(p);
    } else {
        u.host = std::string(authority);
    }
    u.ok = !u.host.empty();
    return u;
}

const char* method_name(int m) {
    static const char* const kNames[] = {"GET", "POST", "HEAD", "OPTIONS", "PUT", "DELETE", "TRACE", "CONNECT"};
    return (m >= 0 && m < int(std::size(kNames))) ? kNames[m] : "POST";
}

using HeaderList = std::vector<std::pair<std::string, std::string>>;

void set_header(HeaderList& list, std::string_view name, std::string_view val, u32 mode) {
    if (mode == 0) {  // SCE_HTTP_HEADER_OVERWRITE
        for (auto& [k, v] : list)
            if (eq_ci(k, name)) {
                v = std::string(val);
                return;
            }
    }
    list.emplace_back(std::string(name), std::string(val));
}

void remove_header(HeaderList& list, std::string_view name) {
    std::erase_if(list, [&](const auto& kv) { return eq_ci(kv.first, name); });
}

std::string hex_preview(const void* data, u64 size) {
    if (!data || !size) return "(vacío)";
    const u8* b = static_cast<const u8*>(data);
    size_t lim = std::min<size_t>(size_t(size), 96);
    bool printable = true;
    for (size_t i = 0; i < lim; i++)
        if (b[i] < 0x09 || (b[i] > 0x0D && b[i] < 0x20) || b[i] >= 0x7F) { printable = false; break; }
    std::string out;
    if (printable) {
        out.assign(reinterpret_cast<const char*>(b), lim);
        for (char& c : out) if (c == '\r' || c == '\n') c = ' ';
        if (size > lim) out += "…";
        return "\"" + out + "\"";
    }
    char buf[8];
    for (size_t i = 0; i < std::min<size_t>(lim, 48); i++) {
        snprintf(buf, sizeof buf, "%s%02x", i ? " " : "", b[i]);
        out += buf;
    }
    if (size > 48) out += " …";
    return out;
}

// ---- Estado de libSceHttp
struct SceHttpNBEvent {
    u32 events;
    u32 event_detail;
    int id;
    u32 pad;
    void* user_arg;
};
static_assert(sizeof(SceHttpNBEvent) == 24);

struct HttpTemplate {
    std::string user_agent = "MoonPresence-BB/1.09";
    HeaderList headers;
    bool nonblock = false;
    bool auto_redirect = true;
    u32 resolve_timeout_us = 10'000'000;
    u32 connect_timeout_us = 10'000'000;
    u32 send_timeout_us = 15'000'000;
    u32 recv_timeout_us = 15'000'000;
};

struct HttpConn {
    int tmpl_id = 0;
    HttpTemplate cfg;
    bool https = false;
    std::string host;
    u16 port = 80;
    std::string base_path;
};

struct HttpReq {
    int conn_id = 0;
    HttpConn conn;
    std::string method = "GET";
    std::string orig_url;
    std::string path = "/";
    u64 declared_len = 0;
    u64 epoll_eh = 0;
    void* epoll_arg = nullptr;
    bool aborted = false;
    bool sent = false;
    int status_code = 0;
    std::string resp_headers;
    std::vector<u8> resp_body;
    size_t read_pos = 0;
    char* low_hdr_buf = nullptr;
    size_t low_hdr_cap = 0;

    void free_low() {
        if (low_hdr_buf) {
            low_free(low_hdr_buf, low_hdr_cap);
            low_hdr_buf = nullptr;
            low_hdr_cap = 0;
        }
    }
    ~HttpReq() { free_low(); }
};

struct HttpEpoll {
    std::deque<SceHttpNBEvent> ready;
    bool aborted = false;
};

std::mutex g_http_lock;
std::condition_variable g_http_cv;
int g_http_next_id = 100;
u64 g_epoll_next_id = 1;
std::map<int, HttpTemplate> g_templates;
std::map<int, HttpConn> g_conns;
std::map<int, HttpReq> g_reqs;
std::map<u64, HttpEpoll> g_epolls;

void push_epoll_ready_locked(int req_id, const HttpReq& r, u32 ev_bits = 1u | 2u) {
    if (!r.epoll_eh) return;
    auto it = g_epolls.find(r.epoll_eh);
    if (it == g_epolls.end()) return;
    for (auto& e : it->second.ready)
        if (e.id == req_id) {
            e.events |= ev_bits;
            g_http_cv.notify_all();
            return;
        }
    it->second.ready.push_back({ev_bits, 0, req_id, 0, r.epoll_arg});
    g_http_cv.notify_all();
}

std::string build_orig_url(const HttpConn& c, std::string_view path_or_url) {
    if (path_or_url.find("://") != std::string_view::npos) return std::string(path_or_url);
    std::string scheme = c.https ? "https://" : "http://";
    bool default_port = (c.https && c.port == 443) || (!c.https && c.port == 80);
    std::string port = default_port ? "" : (":" + std::to_string(c.port));
    std::string p;
    if (!c.base_path.empty() && c.base_path != "/") {
        p = c.base_path;
        if (!p.empty() && p.back() == '/' && !path_or_url.empty() && path_or_url.front() == '/') p.pop_back();
    }
    if (path_or_url.empty()) p += "/";
    else if (path_or_url.front() != '/' && (p.empty() || p.back() != '/')) p += "/" + std::string(path_or_url);
    else p += std::string(path_or_url);
    return scheme + c.host + port + p;
}

std::string base64(const std::string& in) {
    static const char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        const u32 n = u32(u8(in[i])) << 16 | (i + 1 < in.size() ? u32(u8(in[i + 1])) << 8 : 0) | (i + 2 < in.size() ? u32(u8(in[i + 2])) : 0);
        out += kAlpha[n >> 18 & 63];
        out += kAlpha[n >> 12 & 63];
        out += i + 1 < in.size() ? kAlpha[n >> 6 & 63] : '=';
        out += i + 2 < in.size() ? kAlpha[n & 63] : '=';
    }
    return out;
}

void fill_trace_response(const std::string& method, const std::string& orig_url, const void*, u64, int& status, std::string& hdrs, std::vector<u8>& body) {
    status = 200;
    std::string payload;
    const bool ss_info = orig_url.size() >= 7 && orig_url.compare(orig_url.size() - 7, 7, "ss.info") == 0;
    if (ss_info) {
        // ss.info como lo lee BB 1.09 (0x801eb65e0, `941f887a…5ae7`), en base64: <ss>0</ss> es «servidor abierto» y deja
        // SprjNetworkClientMan+0x18 listo para la entrada; <gameurlN> lleva las 37 direcciones de la tabla 0x805350dd0.
        // N lo elige el juego: van los bloques 0 a 15. Igual que status_xml() de tools/online/mock_server.py.
        static const char* const kApis[] = {"Login", "ServerTimeGet", "SyncCharaId", "NoticeNormalGet", "NoticeEmergencyGet", "UserAgreementGet", "BloodMessCreate", "BloodMessGetList", "BloodMessEvaluate", "BloodMessGetEvaluate", "BloodMessRemove", "BloodMessSearchAdd", "ChannelUpload", "ChannelShare", "ChannelSearch", "ChannelWordSearch", "ChannelGetDetailsInfo", "ChannelGetInfo", "ChannelRandomJoin", "ChannelAddMaterial", "ChannelAddMaterialCompleteNotify", "MessengerShellUpload", "MultiPlayNetError", "UserPropertiesMoveCount", "UserPropertiesMoveCountCheck", "SummonDataCreate", "SummonDataGetList", "SummonDataRemove", "SummonDataSummon", "ChairMessGetList", "ChairMessRespawnPointNotice", "TombMessCreate", "TombMessGetList", "DeathVisionGet", "TombMessRemove", "WanderingGhostCreate", "WanderingGhostGet"};
        payload = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<info>\n  <ss>0</ss>\n";
        for (int n = 0; n < 16; ++n) {
            payload += "  <gameurl" + std::to_string(n) + ">";
            for (const char* a : kApis) payload += std::string("<api_") + a + ">http://bb-trace.local/bb</api_" + a + ">";  // el juego añade la ruta
            payload += "</gameurl" + std::to_string(n) + ">\n";
        }
        payload += "</info>\n";
        payload = base64(payload);  // el juego decodifica el cuerpo de ss.info en base64 antes de leerlo (medido)
        hdrs = "HTTP/1.1 200 OK\r\nContent-Type: text/xml; charset=utf-8\r\nContent-Length: " +
               std::to_string(payload.size()) + "\r\nConnection: keep-alive\r\n\r\n";
    } else {
        // Sin servidor: el login con lo que lee BB 1.09 (0x801e7c1d0) y el resto en blanco. ResKind 0 = bien (0x801e7f240).
        if (orig_url.find("/basic_utils/login") != std::string::npos)
            payload = "{\"ResKind\":0,\"UserId\":1,\"UserStatus\":0,\"LanguageId\":1,\"SessionId\":\"trace\",\"ServerVersion\":0}";
        else if (orig_url.find("/basic_utils/sync_chara_id") != std::string::npos)
            payload = "{\"ResKind\":0,\"PublishCharacterIdList\":[{\"PublishCharaId\":1}]}";
        else if (orig_url.find("_notice") != std::string::npos)
            payload = "{\"ResKind\":0,\"NoticeList\":[]}";
        else  // sin datos: todas las listas que leen las respuestas, vacías (las claves que sobran no molestan)
            payload = "{\"ResKind\":0,\"BloodMessEvaluationList\":[],\"LostBloodMessIdList\":[],\"ChairMessList\":[],\"ChairMessCount\":0,"
                      "\"WanderingGhostList\":[],\"ChannelInfoList\":[],\"LostChannelIdList\":[],\"ChannelList\":[],\"TombMessList\":[],"
                      "\"NoticeList\":[]}";
        hdrs = "HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: " + std::to_string(payload.size()) +
               "\r\nConnection: keep-alive\r\n\r\n";
    }
    (void)method;
    body.assign(payload.begin(), payload.end());
}

bool perform_winhttp(const HttpReq& req_snap, const void* post_data, u64 post_size, int& out_status, std::string& out_hdrs, std::vector<u8>& out_body) {
    ParsedUrl target = parse_url(g_opt.online);
    ParsedUrl orig = parse_url(req_snap.orig_url);
    if (!target.ok) return false;

    std::string path = target.path;
    if (path == "/") path.clear();
    else if (!path.empty() && path.back() == '/') path.pop_back();
    std::string req_path = orig.ok ? orig.path : req_snap.path;
    if (req_path.empty() || req_path.front() != '/') path += "/";
    path += req_path;

    std::wstring ua = widen(req_snap.conn.cfg.user_agent.empty() ? "MoonPresence-BB/1.09" : req_snap.conn.cfg.user_agent);
    HINTERNET s = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;

    int res_ms = int(std::clamp<u32>(req_snap.conn.cfg.resolve_timeout_us / 1000, 1000, 30000));
    int con_ms = int(std::clamp<u32>(req_snap.conn.cfg.connect_timeout_us / 1000, 1000, 30000));
    int snd_ms = int(std::clamp<u32>(req_snap.conn.cfg.send_timeout_us / 1000, 1000, 30000));
    int rcv_ms = int(std::clamp<u32>(req_snap.conn.cfg.recv_timeout_us / 1000, 1000, 30000));
    WinHttpSetTimeouts(s, res_ms, con_ms, snd_ms, rcv_ms);

    std::wstring whost = widen(target.host);
    HINTERNET c = WinHttpConnect(s, whost.c_str(), target.port, 0);
    DWORD flags = target.https ? WINHTTP_FLAG_SECURE : 0;
    std::wstring wmethod = widen(req_snap.method);
    std::wstring wpath = widen(path);
    HINTERNET r = c ? WinHttpOpenRequest(c, wmethod.c_str(), wpath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags) : nullptr;
    if (!r) {
        if (c) WinHttpCloseHandle(c);
        WinHttpCloseHandle(s);
        return false;
    }
    if (!req_snap.conn.cfg.auto_redirect) {
        DWORD off = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    }

    const LocalIdentity& id = ensure_identity();
    char acc_hex[24];
    snprintf(acc_hex, sizeof acc_hex, "%016llx", (unsigned long long)id.account_id);
    std::string raw_hdrs;
    for (const auto& [k, v] : req_snap.conn.cfg.headers) {
        if (eq_ci(k, "Host") || eq_ci(k, "Content-Length")) continue;
        raw_hdrs += k + ": " + v + "\r\n";
    }
    raw_hdrs += "X-BB-Original-URL: " + req_snap.orig_url + "\r\n";
    raw_hdrs += std::string("X-BB-Account-Id: ") + acc_hex + "\r\n";
    raw_hdrs += "X-BB-Online-Name: " + id.name + "\r\n";
    std::wstring whdrs = widen(raw_hdrs);

    DWORD total_len = DWORD(std::min<u64>(post_size, 0x7FFFFFFFull));
    BOOL ok = WinHttpSendRequest(r, whdrs.c_str(), DWORD(whdrs.size()),
                                 total_len ? const_cast<void*>(post_data) : WINHTTP_NO_REQUEST_DATA,
                                 total_len, total_len, 0);
    if (ok) ok = WinHttpReceiveResponse(r, nullptr);
    if (ok) {
        DWORD code = 0, sz = sizeof code;
        if (WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX))
            out_status = int(code);
        DWORD hbytes = 0;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &hbytes, WINHTTP_NO_HEADER_INDEX);
        if (hbytes >= sizeof(wchar_t)) {
            std::vector<wchar_t> wbuf(hbytes / sizeof(wchar_t) + 1, 0);
            if (WinHttpQueryHeaders(r, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, wbuf.data(), &hbytes, WINHTTP_NO_HEADER_INDEX))
                out_hdrs = narrow(wbuf.data());
        }
        out_body.clear();
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(r, &avail) || !avail) break;
            size_t old = out_body.size();
            out_body.resize(old + avail);
            DWORD got = 0;
            if (!WinHttpReadData(r, out_body.data() + old, avail, &got)) {
                out_body.resize(old);
                break;
            }
            out_body.resize(old + got);
            if (!got) break;
        }
    }
    WinHttpCloseHandle(r);
    WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok == TRUE && out_status > 0;
}

}  // namespace

// ---- Red básica (libSceNet / libSceNetCtl / libSceSsl)
static int g_net_errno;
HLE(int*, sceNetErrnoLoc, ()) { return &g_net_errno; }
OK(sceNetInit);
OK(sceNetTerm);
OK(sceNetPoolDestroy);
HLE(int, sceNetPoolCreate, (const char*, int, int)) { return 1; }
HLE(u32, sceNetHtonl, (u32 v)) { return __builtin_bswap32(v); }
HLE(u16, sceNetHtons, (u16 v)) { return __builtin_bswap16(v); }
HLE_ALIAS(sceNetNtohl, sceNetHtonl);
HLE_ALIAS(sceNetNtohs, sceNetHtons);

HLE(int, sceNetEpollCreate, (const char*, int)) { return 1; }
HLE(int, sceNetEpollWait, (int, void*, int, i32 us)) {
    if (us) sleep_us(us < 0 ? 100000 : std::min(us, 100000));
    return 0;
}
OK(sceNetEpollControl);
OK(sceNetEpollDestroy);
OK(sceNetEpollAbort);

OK(sceNetCtlInit);
OK(sceNetCtlTerm);
HLE(int, sceNetCtlGetState, (int* st)) {
    if (st) *st = online_active() ? 3 : 0;  // 3 = SCE_NET_CTL_STATE_IPOBTAINED
    return 0;
}
HLE(int, sceNetCtlGetInfo, (int code, void* info)) {
    if (!online_active()) return kErrNetNotConnected;
    if (info) {
        // SceNetCtlInfo es una unión de hasta 256 bytes según el código solicitado.
        if (code == 2) *static_cast<u32*>(info) = 1500;                             // MTU
        else if (code == 14) snprintf(static_cast<char*>(info), 16, "127.0.0.1");   // IP_ADDRESS
        else if (code == 15) snprintf(static_cast<char*>(info), 16, "255.255.255.0");
        else if (code == 16) snprintf(static_cast<char*>(info), 16, "127.0.0.1");   // DEFAULT_ROUTE
        else if (code == 17) snprintf(static_cast<char*>(info), 16, "127.0.0.1");   // PRIMARY_DNS
        else memset(info, 0, 16);
    }
    return 0;
}
HLE(int, sceNetCtlGetNatInfo, (void* info)) {
    if (!online_active()) return kErrNetNotConnected;
    if (info) {
        struct NatInfo { u32 size; int stun_status; int nat_type; u32 mapped_addr; };
        auto* n = static_cast<NatInfo*>(info);
        n->stun_status = 2;          // SCE_NET_CTL_NATINFO_STUN_OK
        n->nat_type = 2;             // SCE_NET_CTL_NATINFO_NAT_TYPE_2
        n->mapped_addr = 0x0100007F; // 127.0.0.1 en orden de red
    }
    return 0;
}
HLE(int, sceNetCtlRegisterCallback, (void*, void*, int* id)) { if (id) *id = 1; return 0; }
OK(sceNetCtlUnregisterCallback);
OK(sceNetCtlCheckCallback);

HLE(int, sceSslInit, (u64)) { return 1; }
OK(sceSslTerm);

// ---- PSN / NP (libSceNpCommon, libSceNpManager, libSceNpAuth, libSceNpWebApi, etc.)
OK(sceNpSetNpTitleId);
OK(sceNpSetContentRestriction);
OK(sceNpCheckCallback);
OK(sceNpCheckCallbackForLib);
OK(sceNpRegisterStateCallback);
OK(sceNpUnregisterStateCallback);
OK(sceNpRegisterPlusEventCallback);
OK(sceNpUnregisterPlusEventCallback);
OK(sceNpRegisterGamePresenceCallback);
OK(sceNpUnregisterGamePresenceCallback);

HLE(int, sceNpGetState, (int, int* st)) {
    if (st) *st = online_active() ? 2 : 1;  // 2 = SCE_NP_STATE_SIGNED_IN, 1 = SIGNED_OUT
    return 0;
}
HLE(int, sceNpGetNpId, (int, SceNpId* out)) {
    if (!online_active()) return kErrSignedOut;
    if (out) {
        memset(out, 0, sizeof *out);
        fill_online_id(&out->handle);
    }
    return 0;
}
HLE(int, sceNpGetOnlineId, (int, SceNpOnlineId* out)) {
    if (!online_active()) return kErrSignedOut;
    fill_online_id(out);
    return 0;
}
HLE(int, sceNpGetAccountId, (int, u64* out)) {
    if (!online_active()) return kErrSignedOut;
    if (out) *out = ensure_identity().account_id;
    return 0;
}
HLE(int, sceNpCheckNpAvailability, (int, void*)) {
    return online_active() ? 0 : kErrSignedOut;
}
HLE(int, sceNpCheckPlus, (int, const void*, int* authorized)) {
    if (!online_active()) return kErrSignedOut;
    if (authorized) *authorized = 1;
    return 0;
}
HLE(int, sceNpGetParentalControlInfo, (int, int8_t* age, void* restriction)) {
    if (!online_active()) return kErrSignedOut;
    if (age) *age = 25;
    if (restriction) memset(restriction, 0, 8);
    return 0;
}
HLE(int, sceNpGetGamePresenceStatus, (int, int* status)) {
    if (!online_active()) return kErrSignedOut;
    if (status) *status = 1;
    return 0;
}
HLE(int, sceNpSetGamePresenceOnline, (int, const char*, const void*)) {
    return online_active() ? 0 : kErrSignedOut;
}

static std::atomic<int> g_np_req_id{1};
HLE(int, sceNpCreateAsyncRequest, (const void*)) {
    return online_active() ? g_np_req_id.fetch_add(1) : kErrSignedOut;
}
HLE(int, sceNpDeleteRequest, (int)) { return 0; }
HLE(int, sceNpAbortRequest, (int)) { return 0; }
HLE(int, sceNpPollAsync, (int, int* result)) {
    if (!online_active()) return kErrSignedOut;
    if (result) *result = 0;
    return 0;  // 0 = SCE_NP_ASYNC_RET_FINISHED
}
HLE(int, sceNpWaitAsync, (int, int* result)) {
    if (!online_active()) return kErrSignedOut;
    if (result) *result = 0;
    return 0;
}

OK(sceNpAuthInit);
OK(sceNpAuthTerm);
HLE(int, sceNpAuthCreateAsyncRequest, (const void*)) {
    return online_active() ? g_np_req_id.fetch_add(1) : kErrSignedOut;
}
HLE(int, sceNpAuthCreateRequest, ()) {
    return online_active() ? g_np_req_id.fetch_add(1) : kErrSignedOut;
}
OK(sceNpAuthDeleteRequest);
OK(sceNpAuthAbortRequest);
HLE(int, sceNpAuthPollAsync, (int, int* result)) {
    if (!online_active()) return kErrSignedOut;
    if (result) *result = 0;
    return 0;
}
HLE(int, sceNpAuthWaitAsync, (int, int* result)) {
    if (!online_active()) return kErrSignedOut;
    if (result) *result = 0;
    return 0;
}
HLE(int, sceNpAuthGetAuthorizationCode, (int, const void*, void* auth_code, int* issuer_id)) {
    if (!online_active()) return kErrSignedOut;
    const LocalIdentity& id = ensure_identity();
    if (auth_code) {
        // SceNpAuthorizationCode: char code[128]; u8 padding[8];
        memset(auth_code, 0, 136);
        snprintf(static_cast<char*>(auth_code), 128, "mp_%016llx_%s",
                 (unsigned long long)id.account_id, id.token.substr(0, 32).c_str());
    }
    if (issuer_id) *issuer_id = 1;
    online_log("NP: sceNpAuthGetAuthorizationCode emitido para %016llx", (unsigned long long)id.account_id);
    return 0;
}

HLE(int, sceNpWebApiInitialize, (int, u64)) { return 1; }
OK(sceNpWebApiTerminate);
HLE(int, sceNpWebApiCreateContext, (int, int)) { return online_active() ? 1 : kErrSignedOut; }
HLE(int, sceNpWebApiCreateContextA, (int, int)) { return online_active() ? 1 : kErrSignedOut; }
OK(sceNpWebApiDeleteContext);

OK(sceNpMatching2Initialize);
OK(sceNpMatching2Terminate);
OK(sceNpSignalingInitialize);
OK(sceNpSignalingTerminate);

// ---- Matching2, Signaling, Score y Lookup (#66, paso 1)
// Sin --online, lo de siempre: «sesión cerrada» o, lo que no tenía respuesta, ENOSYS. Con --online, el contexto de Matching2
// arranca y lo avisa por su callback, como en la consola. Medido en BB 1.09 (941f887a…5ae7): 0x800cbcf70 crea y arranca el
// contexto; el aviso llega a 0x800cbd310, que lo encola, y 0x800cbe1a0 pasa al estado 2 («arrancado») con el evento 0x6f02.
// Con 0x6f01 va al estado de error 6, salvo que viniera de reconectar; 0x6f03 es «parado».
namespace {
constexpr int kEnosys = sce_error(G_ENOSYS);
constexpr u16 kEvStarted = 0x6f02, kEvStopped = 0x6f03;

using ContextCb = GUEST void (*)(u16 ctx, u16 event, u8 cause, int error, void* arg);
std::mutex g_np_lock;
std::condition_variable g_np_cv;
std::deque<std::function<void()>> g_np_events;  // se llaman en un hilo del juego, como los de la consola
ContextCb g_ctx_cb;
void* g_ctx_arg;

GUEST void* np_event_thread(void*) {
    for (;;) {
        std::function<void()> ev;
        {
            std::unique_lock lock(g_np_lock);
            g_np_cv.wait(lock, [] { return !g_np_events.empty(); });
            ev = std::move(g_np_events.front());
            g_np_events.pop_front();
        }
        ev();
    }
    return nullptr;
}

void np_post(std::function<void()> ev) {
    static std::once_flag started;
    std::call_once(started, [] { guest_thread(np_event_thread, nullptr, "MpNpEvents"); });
    std::lock_guard lock(g_np_lock);
    g_np_events.push_back(std::move(ev));
    g_np_cv.notify_one();
}
}  // namespace

HLE(int, sceNpMatching2RegisterContextCallback, (ContextCb cb, void* arg)) {
    if (!online_active()) return kEnosys;
    std::lock_guard lock(g_np_lock);
    g_ctx_cb = cb, g_ctx_arg = arg;
    return 0;
}
HLE(int, sceNpMatching2CreateContext, (const void*, u16* ctx)) {
    if (!online_active()) return kErrSignedOut;
    if (ctx) *ctx = 1;
    return 0;
}
HLE(int, sceNpMatching2DestroyContext, (u16)) { return online_active() ? 0 : kEnosys; }
static int context_event(u16 ctx, u16 event) {
    if (!online_active()) return kEnosys;
    np_post([ctx, event] {
        ContextCb cb;
        void* arg;
        {
            std::lock_guard lock(g_np_lock);
            cb = g_ctx_cb, arg = g_ctx_arg;
        }
        online_log("Matching2: contexto %u, evento %#x", ctx, event);
        if (cb) cb(ctx, event, 0, 0, arg);
    });
    return 0;
}
HLE(int, sceNpMatching2ContextStart, (u16 ctx, u64)) { return context_event(ctx, kEvStarted); }
HLE(int, sceNpMatching2ContextStop, (u16 ctx)) { return context_event(ctx, kEvStopped); }
HLE(int, sceNpMatching2GetServerId, (u16, u16* id)) {
    if (!online_active()) return kEnosys;
    if (id) *id = 1;
    return 0;
}
// Lo que solo guarda una opción o un callback: bien, y de momento sin más.
#define NP_OK(name) \
    HLE(int, name, ()) { return online_active() ? 0 : kEnosys; }
NP_OK(sceNpMatching2RegisterRoomEventCallback)
NP_OK(sceNpMatching2RegisterSignalingCallback)
NP_OK(sceNpMatching2RegisterLobbyEventCallback)
NP_OK(sceNpWebApiDeletePushEventFilter)
NP_OK(sceNpWebApiRegisterPushEventCallback)
NP_OK(sceNpWebApiUnregisterPushEventCallback)
NP_OK(sceNpScoreDeleteNpTitleCtx)
NP_OK(sceNpLookupDeleteTitleCtx)
NP_OK(sceNpSignalingDeleteContext)
// Peticiones de Matching2: devuelven un número y la respuesta llega después por el callback de la petición, o por el que se
// dejó por defecto (0x800cbcf70 lo pone con SetDefaultRequestOptParam: {callback, arg, plazo}). El callback recibe
// (contexto, petición, evento, error, datos, arg); 0x800cbd4a0 trata el evento 2 (lista de mundos) y 0x106 (buscar salas).
namespace {
using RequestCb = GUEST void (*)(u16 ctx, u32 req, u16 event, int error, const void* data, void* arg);
struct RequestOpt {
    RequestCb cb;
    void* arg;
    u32 timeout;
    u16 app_id;
};
RequestOpt g_default_opt;
std::atomic<u32> g_next_req{1};

// Una respuesta vive hasta que el juego vuelve del callback: memoria baja (< 1 TB) que se suelta después.
int matching2_request(u16 ctx, const RequestOpt* opt, u32* req_id, u16 event, std::function<void(u8* base)> build, size_t size) {
    RequestOpt o;
    {
        std::lock_guard lock(g_np_lock);
        o = opt && opt->cb ? *opt : g_default_opt;
    }
    const u32 id = g_next_req++;
    if (req_id) *req_id = id;
    np_post([=] {
        u8* data = size ? static_cast<u8*>(low_alloc(size)) : nullptr;
        if (data) memset(data, 0, size), build(data);
        online_log("Matching2: petición %u, evento %#x, %zu bytes de respuesta", id, event, size);
        if (o.cb) o.cb(ctx, id, event, 0, data, o.arg);
        if (data) low_free(data, size);
    });
    return 0;
}

// Un solo mundo, el nuestro. SceNpMatching2World ocupa 0x28 bytes: siguiente (+0), id (+8), salas (+0x18), gente en salas (+0x1c).
constexpr u32 kWorldId = 1;
}  // namespace

HLE(int, sceNpMatching2SetDefaultRequestOptParam, (u16, const RequestOpt* opt)) {
    if (!online_active()) return kEnosys;
    if (opt) {
        std::lock_guard lock(g_np_lock);
        g_default_opt = *opt;
    }
    return 0;
}
HLE(int, sceNpMatching2GetWorldInfoList, (u16 ctx, const void*, const RequestOpt* opt, u32* req)) {
    if (!online_active()) return kEnosys;
    return matching2_request(ctx, opt, req, 0x0002, [](u8* base) {
        u8* world = base + 16;
        *reinterpret_cast<u8**>(base) = world;  // lista
        *reinterpret_cast<u64*>(base + 8) = 1;  // cuántos
        *reinterpret_cast<u32*>(world + 8) = kWorldId;
    }, 16 + 0x28);
}

HLE(int, sceNpWebApiCreatePushEventFilter, ()) { return online_active() ? 1 : kEnosys; }

HLE(int, sceNpSignalingCreateContext, (const void*, void*, void*, u32* ctx)) {
    if (!online_active()) return kErrSignedOut;
    if (ctx) *ctx = 1;
    return 0;
}
HLE(int, sceNpScoreCreateNpTitleCtx, ()) { return online_active() ? 1 : kErrSignedOut; }
HLE(int, sceNpLookupCreateTitleCtx, ()) { return online_active() ? 1 : kErrSignedOut; }

// SceNpId empieza por el nombre (16 caracteres y su cero): son el mismo jugador si coincide.
HLE(int, sceNpCmpNpId, (const SceNpId* a, const SceNpId* b)) {
    if (!online_active()) return kEnosys;
    if (!a || !b) return int(0x80550003);
    return strncmp(a->handle.data, b->handle.data, 16) ? int(0x80550609) : 0;
}
HLE(int, sceNpCmpOnlineId, (const SceNpOnlineId* a, const SceNpOnlineId* b)) {
    if (!online_active()) return kEnosys;
    if (!a || !b) return int(0x80550003);
    return strncmp(a->data, b->data, 16) ? int(0x80550609) : 0;
}

// Con --online, toda llamada de red al registro: sin ellas no se ve qué pide el juego. Lo que se repite sin parar, fuera.
bool online_watch(const std::string& lib, const std::string& name) {
    if (!online_active()) return false;
    if (lib.rfind("libSceNp", 0) && lib.rfind("libSceNet", 0) && lib.rfind("libSceHttp", 0)) return false;
    if (lib == "libSceNpTrophy") return false;
    for (const char* noisy : {"Wait", "CheckCallback", "Poll", "GetState", "ErrnoLoc", "Hton", "Ntoh", "GetGamePresenceStatus"})
        if (name.find(noisy) != std::string::npos) return false;
    return true;
}

// ---- Cliente HTTP completo (libSceHttp, 24+ funciones)
HLE(int, sceHttpInit, (int, int, u64)) { return 1; }
HLE(int, sceHttpTerm, (int)) {
    std::lock_guard lock(g_http_lock);
    g_reqs.clear();
    g_conns.clear();
    g_templates.clear();
    g_epolls.clear();
    return 0;
}

HLE(int, sceHttpCreateTemplate, (int, const char* ua, int, int)) {
    if (!online_active()) return 1;
    std::lock_guard lock(g_http_lock);
    int id = g_http_next_id++;
    HttpTemplate t;
    if (ua && *ua) t.user_agent = ua;
    g_templates.emplace(id, std::move(t));
    return id;
}
HLE(int, sceHttpDeleteTemplate, (int id)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    g_templates.erase(id);
    return 0;
}

HLE(int, sceHttpCreateConnection, (int tmpl_id, const char* server_name, const char* scheme, u16 port, int)) {
    if (!online_active()) return 1;
    if (!server_name || !*server_name) return kErrHttpBadParam;
    std::lock_guard lock(g_http_lock);
    int id = g_http_next_id++;
    HttpConn c;
    c.tmpl_id = tmpl_id;
    if (auto it = g_templates.find(tmpl_id); it != g_templates.end()) c.cfg = it->second;
    c.https = scheme && eq_ci(scheme, "https");
    c.host = server_name;
    c.port = port ? port : (c.https ? 443 : 80);
    g_conns.emplace(id, std::move(c));
    online_log("HTTP: CreateConnection #%d -> %s://%s:%u", id, c.https ? "https" : "http", server_name, unsigned(port));
    return id;
}
HLE(int, sceHttpCreateConnectionWithURL, (int tmpl_id, const char* url, int)) {
    if (!online_active()) return 1;
    if (!url || !*url) return kErrHttpBadParam;
    ParsedUrl u = parse_url(url);
    if (!u.ok) return kErrHttpBadParam;
    std::lock_guard lock(g_http_lock);
    int id = g_http_next_id++;
    HttpConn c;
    c.tmpl_id = tmpl_id;
    if (auto it = g_templates.find(tmpl_id); it != g_templates.end()) c.cfg = it->second;
    c.https = u.https;
    c.host = u.host;
    c.port = u.port;
    c.base_path = u.path;
    g_conns.emplace(id, std::move(c));
    online_log("HTTP: CreateConnectionWithURL #%d -> %s", id, url);
    return id;
}
HLE(int, sceHttpDeleteConnection, (int id)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    g_conns.erase(id);
    return 0;
}

static int create_request_impl(int conn_id, const char* method_str, const char* path_or_url, u64 content_len) {
    if (!online_active()) return 1;
    std::lock_guard lock(g_http_lock);
    int id = g_http_next_id++;
    HttpReq r;
    r.conn_id = conn_id;
    if (auto it = g_conns.find(conn_id); it != g_conns.end()) r.conn = it->second;
    if (method_str && *method_str) r.method = method_str;
    std::string p = path_or_url ? path_or_url : "/";
    r.orig_url = build_orig_url(r.conn, p);
    ParsedUrl pu = parse_url(r.orig_url);
    r.path = pu.ok ? pu.path : p;
    r.declared_len = content_len;
    g_reqs.emplace(id, std::move(r));
    return id;
}
HLE(int, sceHttpCreateRequest, (int conn_id, int method, const char* path, u64 len)) {
    return create_request_impl(conn_id, method_name(method), path ? path : "/", len);
}
HLE(int, sceHttpCreateRequest2, (int conn_id, const char* method, const char* path, u64 len)) {
    return create_request_impl(conn_id, method, path ? path : "/", len);
}
HLE(int, sceHttpCreateRequestWithURL, (int conn_id, int method, const char* url, u64 len)) {
    return create_request_impl(conn_id, method_name(method), url ? url : "/", len);
}
HLE(int, sceHttpCreateRequestWithURL2, (int conn_id, const char* method, const char* url, u64 len)) {
    return create_request_impl(conn_id, method, url ? url : "/", len);
}
HLE(int, sceHttpDeleteRequest, (int id)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    g_reqs.erase(id);
    return 0;
}

HLE(int, sceHttpAddRequestHeader, (int id, const char* name, const char* value, u32 mode)) {
    if (!online_active() || !name || !value) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) set_header(it->second.conn.cfg.headers, name, value, mode);
    else if (auto it2 = g_conns.find(id); it2 != g_conns.end()) set_header(it2->second.cfg.headers, name, value, mode);
    else if (auto it3 = g_templates.find(id); it3 != g_templates.end()) set_header(it3->second.headers, name, value, mode);
    return 0;
}
HLE(int, sceHttpRemoveRequestHeader, (int id, const char* name)) {
    if (!online_active() || !name) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) remove_header(it->second.conn.cfg.headers, name);
    else if (auto it2 = g_conns.find(id); it2 != g_conns.end()) remove_header(it2->second.cfg.headers, name);
    else if (auto it3 = g_templates.find(id); it3 != g_templates.end()) remove_header(it3->second.headers, name);
    return 0;
}
HLE(int, sceHttpSetRequestContentLength, (int id, u64 len)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) it->second.declared_len = len;
    return 0;
}

static void apply_cfg(int id, auto fn) {
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) fn(it->second.conn.cfg);
    else if (auto it2 = g_conns.find(id); it2 != g_conns.end()) fn(it2->second.cfg);
    else if (auto it3 = g_templates.find(id); it3 != g_templates.end()) fn(it3->second);
}
HLE(int, sceHttpSetNonblock, (int id, int enable)) {
    if (online_active()) apply_cfg(id, [&](HttpTemplate& t) { t.nonblock = enable != 0; });
    return 0;
}
HLE(int, sceHttpSetAutoRedirect, (int id, int enable)) {
    if (online_active()) apply_cfg(id, [&](HttpTemplate& t) { t.auto_redirect = enable != 0; });
    return 0;
}
HLE(int, sceHttpSetResolveTimeOut, (int id, u32 us)) {
    if (online_active()) apply_cfg(id, [&](HttpTemplate& t) { t.resolve_timeout_us = us; });
    return 0;
}
HLE(int, sceHttpSetConnectTimeOut, (int id, u32 us)) {
    if (online_active()) apply_cfg(id, [&](HttpTemplate& t) { t.connect_timeout_us = us; });
    return 0;
}
HLE(int, sceHttpSetSendTimeOut, (int id, u32 us)) {
    if (online_active()) apply_cfg(id, [&](HttpTemplate& t) { t.send_timeout_us = us; });
    return 0;
}
HLE(int, sceHttpSetRecvTimeOut, (int id, u32 us)) {
    if (online_active()) apply_cfg(id, [&](HttpTemplate& t) { t.recv_timeout_us = us; });
    return 0;
}
OK(sceHttpsEnableOption);
OK(sceHttpsDisableOption);
OK(sceHttpsLoadCert);
OK(sceHttpsUnloadCert);
OK(sceHttpsSetSslCallback);

HLE(int, sceHttpSendRequest, (int id, const void* post_data, u64 size)) {
    if (!online_active()) return kErrNetNotConnected;
    HttpReq snap;
    {
        std::lock_guard lock(g_http_lock);
        auto it = g_reqs.find(id);
        if (it == g_reqs.end()) return kErrHttpBadParam;
        snap.conn = it->second.conn;
        snap.method = it->second.method;
        snap.orig_url = it->second.orig_url;
        snap.path = it->second.path;
        snap.declared_len = it->second.declared_len;
    }

    u64 body_len = post_data ? size : 0;
    online_log("HTTP >> #%d %s %s (%llu bytes): %s", id, snap.method.c_str(), snap.orig_url.c_str(),
               (unsigned long long)body_len, hex_preview(post_data, body_len).c_str());

    int status = 0;
    std::string resp_hdrs;
    std::vector<u8> resp_body;
    bool ok = false;
    if (online_trace_only()) {
        fill_trace_response(snap.method, snap.orig_url, post_data, body_len, status, resp_hdrs, resp_body);
        ok = true;
    } else {
        ok = perform_winhttp(snap, post_data, body_len, status, resp_hdrs, resp_body);
    }
    online_log("HTTP << #%d estado=%d (%zu bytes)%s", id, status, resp_body.size(), ok ? "" : " [FALLO DE CONEXIÓN]");

    std::lock_guard lock(g_http_lock);
    auto it = g_reqs.find(id);
    if (it == g_reqs.end()) return kErrHttpBadParam;
    it->second.sent = ok;
    it->second.status_code = status;
    it->second.resp_headers = std::move(resp_hdrs);
    it->second.resp_body = std::move(resp_body);
    it->second.read_pos = 0;
    push_epoll_ready_locked(id, it->second, ok ? (1u | 2u) : 8u);
    return ok ? 0 : kErrNetNotConnected;
}

HLE(int, sceHttpAbortRequest, (int id)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) {
        it->second.aborted = true;
        push_epoll_ready_locked(id, it->second, 16u);
    }
    return 0;
}

HLE(int, sceHttpGetStatusCode, (int id, int* status_code)) {
    if (!online_active()) return kErrNetNotConnected;
    std::lock_guard lock(g_http_lock);
    auto it = g_reqs.find(id);
    if (it == g_reqs.end() || !it->second.sent) return kErrHttpBadParam;
    if (status_code) *status_code = it->second.status_code;
    return 0;
}

HLE(int, sceHttpGetResponseContentLength, (int id, int* result, u64* content_len)) {
    if (!online_active()) return kErrNetNotConnected;
    std::lock_guard lock(g_http_lock);
    auto it = g_reqs.find(id);
    if (it == g_reqs.end() || !it->second.sent) return kErrHttpBadParam;
    if (result) *result = 0;  // 0 = SCE_HTTP_CONTENTLEN_EXIST
    if (content_len) *content_len = it->second.resp_body.size();
    return 0;
}

HLE(int, sceHttpGetAllResponseHeaders, (int id, char** header, u64* header_size)) {
    if (!online_active()) return kErrNetNotConnected;
    if (!header || !header_size) return kErrHttpBadParam;
    std::lock_guard lock(g_http_lock);
    auto it = g_reqs.find(id);
    if (it == g_reqs.end() || !it->second.sent) return kErrHttpBadParam;
    HttpReq& r = it->second;
    size_t need = r.resp_headers.size() + 1;
    if (need > r.low_hdr_cap) {
        r.free_low();
        r.low_hdr_cap = (need + 63) & ~size_t(63);
        r.low_hdr_buf = static_cast<char*>(low_alloc(r.low_hdr_cap));
    }
    memcpy(r.low_hdr_buf, r.resp_headers.data(), r.resp_headers.size());
    r.low_hdr_buf[r.resp_headers.size()] = '\0';
    *header = r.low_hdr_buf;
    *header_size = r.resp_headers.size();
    return 0;
}

HLE(int, sceHttpParseResponseHeader, (const char* header, u64 header_len, const char* field_str, const char** field_val, u64* val_len)) {
    if (!header || !field_str || !field_val || !val_len) return kErrHttpBadParam;
    std::string_view all(header, size_t(header_len)), target(field_str);
    size_t pos = 0;
    while (pos < all.size()) {
        size_t eol = all.find("\r\n", pos);
        std::string_view line = eol == std::string_view::npos ? all.substr(pos) : all.substr(pos, eol - pos);
        pos = eol == std::string_view::npos ? all.size() : eol + 2;
        size_t colon = line.find(':');
        if (colon == std::string_view::npos) continue;
        std::string_view name = line.substr(0, colon);
        while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
        if (!eq_ci(name, target)) continue;
        std::string_view val = line.substr(colon + 1);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
        while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) val.remove_suffix(1);
        *field_val = val.data();
        *val_len = val.size();
        return 0;
    }
    return kErrHttpNotFound;
}

HLE(int, sceHttpReadData, (int id, void* data, u32 size)) {
    if (!online_active()) return kErrNetNotConnected;
    if (!data && size) return kErrHttpBadParam;
    std::lock_guard lock(g_http_lock);
    auto it = g_reqs.find(id);
    if (it == g_reqs.end() || !it->second.sent) return kErrHttpBadParam;
    HttpReq& r = it->second;
    size_t rem = r.read_pos < r.resp_body.size() ? r.resp_body.size() - r.read_pos : 0;
    size_t n = std::min<size_t>(rem, size);
    if (n) {
        memcpy(data, r.resp_body.data() + r.read_pos, n);
        r.read_pos += n;
    }
    return int(n);
}

// ---- Epoll asíncrono de libSceHttp
HLE(int, sceHttpCreateEpoll, (int, u64* eh)) {
    if (!eh) return kErrHttpBadParam;
    if (!online_active()) return *eh = 1, 0;
    std::lock_guard lock(g_http_lock);
    u64 id = ++g_epoll_next_id;
    g_epolls.emplace(id, HttpEpoll{});
    *eh = id;
    return 0;
}
HLE(int, sceHttpDestroyEpoll, (int, u64 eh)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    g_epolls.erase(eh);
    g_http_cv.notify_all();
    return 0;
}
HLE(int, sceHttpSetEpoll, (int id, u64 eh, void* user_arg)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) {
        it->second.epoll_eh = eh;
        it->second.epoll_arg = user_arg;
        if (it->second.sent) push_epoll_ready_locked(id, it->second);
    }
    return 0;
}
HLE(int, sceHttpUnsetEpoll, (int id)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) {
        it->second.epoll_eh = 0;
        it->second.epoll_arg = nullptr;
    }
    return 0;
}
HLE(int, sceHttpGetEpoll, (int id, u64* eh, void** user_arg)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_reqs.find(id); it != g_reqs.end()) {
        if (eh) *eh = it->second.epoll_eh;
        if (user_arg) *user_arg = it->second.epoll_arg;
    }
    return 0;
}

HLE(int, sceHttpWaitRequest, (u64 eh, SceHttpNBEvent* nbev, int maxevents, i32 us)) {
    if (!online_active()) {
        if (us) sleep_us(us < 0 ? 100000 : std::min(us, 100000));
        return 0;
    }
    std::unique_lock lock(g_http_lock);
    auto it = g_epolls.find(eh);
    if (it == g_epolls.end()) return kErrHttpBadParam;
    if (it->second.ready.empty() && !it->second.aborted && us != 0) {
        u64 wait_us = us < 0 ? 100000 : u64(std::min(us, 100000));
        g_http_cv.wait_for(lock, std::chrono::microseconds(wait_us), [&] {
            auto cur = g_epolls.find(eh);
            return cur == g_epolls.end() || !cur->second.ready.empty() || cur->second.aborted;
        });
        it = g_epolls.find(eh);
        if (it == g_epolls.end()) return 0;
    }
    it->second.aborted = false;
    int count = 0;
    while (!it->second.ready.empty() && count < std::max(maxevents, 0)) {
        if (nbev) nbev[count] = it->second.ready.front();
        it->second.ready.pop_front();
        count++;
    }
    return count;
}
HLE(int, sceHttpAbortWaitRequest, (u64 eh)) {
    if (!online_active()) return 0;
    std::lock_guard lock(g_http_lock);
    if (auto it = g_epolls.find(eh); it != g_epolls.end()) {
        it->second.aborted = true;
        g_http_cv.notify_all();
    }
    return 0;
}

// ---- Registro del camino del juego hasta el servidor (#66). Solo con --online, a out\online.log. BB 1.09 (941f887a…5ae7).
#include "hook.h"
namespace {
u64 g_eboot;
// FrpgNetSysStep: sus diez estados, en el mismo orden que en DS3 PC (nombres de 0x1427ac348…, ef5e07c5…498c). En BB, tabla en
// 0x805551578 (la rellena 0x8014937b4) y estado actual en +0xc del step; 0x8014921b0 es el que lo hace avanzar cada fotograma.
GUEST void net_step(u64, u64* regs) {
    static const char* const kStep[] = {"Init", "NetworkInit", "NetworkWait", "OnlineWait", "ConnectManStepInit",
                                        "ConnectManStepWait", "Update", "OfflineWait", "Finish", "FinishWait"};
    static int last = -100;
    const u64 step = regs[0];  // rdi: el step (Ghidra lo da como segundo por un float en xmm0)
    if (*reinterpret_cast<u64*>(step + 0x20) != g_eboot + 0x5551578) return;  // el mismo ejecutor mueve otros steps
    const int now = *reinterpret_cast<int*>(step + 0xc);
    if (now == last) return;
    last = now;
    online_log("FrpgNetSysStep: STEP_%s (%d)", now >= 0 && now < 10 ? kStep[now] : "?", now);
    if (now == 7) {  // STEP_Update (0x801493360) pasa a OfflineWait si se cumple una de estas
        using Flag = GUEST u8 (*)();
        online_log("FrpgNetSysStep: sin conexión porque +0x28 = %u, +0xd4 = %u, +0xd2 = %u (lo pone FrpgNetMan+0xa, la elección del menú), "
                   "NP 0x800cb4320 = %u, 0x800cb4380 = %u",
                   *reinterpret_cast<u8*>(step + 0x28), *reinterpret_cast<u8*>(step + 0xd4), *reinterpret_cast<u8*>(step + 0xd2),
                   reinterpret_cast<Flag>(g_eboot + 0xCB4320)(), reinterpret_cast<Flag>(g_eboot + 0xCB4380)());
    }
}
// Los steps que cuelgan de él, con los nombres de DS3 PC: cada uno tiene su ejecutor (método 3 de su tabla de métodos).
GUEST void sub_step(u64 id, u64* regs) {
    static const std::vector<std::vector<const char*>> kNames = {
        {"Init", "Update", "Finish"},
        {"Init", "ConnectRequestWait", "PassiveConnectInit", "PassiveConnectWait", "LobbyConnectInit", "LobbyConnectWait", "SosConnectInit",
         "SosConnectWait", "ConnectSuccess", "ConnectCheck", "UpdateInit", "Update", "UpdateFinish", "Finish"}};
    static const char* const kClass[] = {"FrpgNetConnectManStep", "FrpgNetConnectStep"};
    static std::mutex lock;
    static std::map<u64, int> seen;
    const u64 step = regs[0];
    const int now = *reinterpret_cast<int*>(step + 0xc);
    std::lock_guard g(lock);
    auto [it, fresh] = seen.try_emplace(step, -100);
    if (it->second == now) return;
    it->second = now;
    const auto& names = kNames[id];
    online_log("%s %#llx: STEP_%s (%d)", kClass[id], (unsigned long long)step, now >= 0 && size_t(now) < names.size() ? names[size_t(now)] : "?", now);
}
// El menú que sale al cargar la partida (0x801b39030): «en línea» (texto 401011) o «sin conexión» (401010). Lo elegido acaba en
// FrpgNetMan+0xa (0x801c3feb0) y en los ajustes de la partida; con «sin conexión», FrpgNetSysStep se va a OfflineWait.
GUEST void menu_choice(u64 online, u64*) {
    online_log("menú de red: el jugador elige %s", online ? "EN LÍNEA" : "SIN CONEXIÓN");
}
}  // namespace

void online_install() {
    if (!online_active()) return;
    g_eboot = u64(module_by_id(1)->base);
    hook_spy(0x14921B0, net_step, 0);
    hook_spy(0x147D6D0, sub_step, 0);  // FrpgNetConnectManStep (tabla de métodos 0x805322440)
    hook_spy(0x14808C0, sub_step, 1);  // FrpgNetConnectStep (0x805322510)
    hook_spy(0x1B49EB0, menu_choice, 1);
    hook_spy(0x1B49CD0, menu_choice, 0);
}
