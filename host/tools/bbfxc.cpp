// bbfxc: compila los HLSL de tools/shaders/hlsl.py con d3dcompiler_47.dll (la de Windows) y los junta en un paquete.
// Uso: bbfxc.exe <carpeta con list.tsv> <salida.pak> [prefijo de clave]
// Paquete: "BBSP", número, y por shader: clave (12 bytes), tamaño, DXBC. Se reanuda: lo ya compilado en <carpeta>/dxbc no se repite.
#include <windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using std::string;
struct Job { string key, profile, name; std::vector<char> code, src; string error; size_t same; };

static bool read(const string& path, std::vector<char>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    out.resize(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    size_t n = fread(out.data(), 1, out.size(), f);
    fclose(f);
    return n == out.size();
}
static bool write(const string& path, const void* data, size_t size) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    fwrite(data, 1, size, f);
    return fclose(f) == 0;
}
static unsigned long long hash(const std::vector<char>& d) {
    unsigned long long h = 14695981039346656037ull;
    for (char c : d) h = (h ^ (unsigned char)c) * 1099511628211ull;
    return h;
}
// El compilador ha llegado a quitar la salida de un bucle y dejar solo el tope de 65.536 vueltas: eso cuelga la GPU.
static bool endless(const std::vector<char>& code) {
    static auto dis = reinterpret_cast<decltype(&D3DDisassemble)>(GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DDisassemble"));
    ID3DBlob* o = nullptr;
    if (!dis || FAILED(dis(code.data(), code.size(), 0, nullptr, &o))) return true;
    std::istringstream in(string(static_cast<char*>(o->GetBufferPointer()), o->GetBufferSize()));
    o->Release();
    std::vector<std::pair<int, bool>> loops;  // salidas y si lleva el tope
    for (string l; std::getline(in, l);) {
        l.erase(0, l.find_first_not_of(' '));
        if (l.rfind("loop", 0) == 0) loops.push_back({0, false});
        else if (loops.empty()) continue;
        else if (l.rfind("endloop", 0) == 0) {
            if (loops.back().second && loops.back().first < 2) return true;
            loops.pop_back();
        } else if (l.rfind("break", 0) == 0 || l.rfind("ret", 0) == 0) loops.back().first++;
        else if (l.rfind("uge", 0) == 0 && l.find("l(0x00010000)") != string::npos) loops.back().second = true;
    }
    return false;
}

// ---- Búferes de constantes leídos con un índice que no se sabe: hlsl.py los declara con 4.096 filas, el máximo, y el
// compilador tarda en proporción a ellas, aunque el código que saca no cambia. Se compila con pocas filas y se escriben las
// 4.096 en el DXBC: sale byte a byte lo mismo, unas diez veces antes (#121).
typedef unsigned u32;
static u32 get(const std::vector<char>& d, size_t at) {
    u32 v = 0;
    if (at + 4 <= d.size()) memcpy(&v, &d[at], 4);
    return v;
}
static void put(std::vector<char>& d, size_t at, u32 v) { memcpy(&d[at], &v, 4); }

// La suma de un DXBC: MD5 de lo que va detrás de ella, con otro final.
static void md5(u32 h[4], const unsigned char* block) {
    static const int turn[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    static const auto sines = [] {
        std::vector<u32> k(64);
        for (int i = 0; i < 64; i++) k[i] = u32(std::floor(std::fabs(std::sin(double(i + 1))) * 4294967296.0));
        return k;
    }();
    u32 w[16], a = h[0], b = h[1], c = h[2], d = h[3];
    memcpy(w, block, 64);
    for (int i = 0; i < 64; i++) {
        u32 f = i < 16 ? (b & c) | (~b & d) : i < 32 ? (d & b) | (~d & c) : i < 48 ? b ^ c ^ d : c ^ (b | ~d);
        int g = i < 16 ? i : i < 32 ? (5 * i + 1) % 16 : i < 48 ? (3 * i + 5) % 16 : 7 * i % 16, t = turn[i / 16][i % 4];
        f += a + sines[i] + w[g];
        a = d, d = c, c = b, b += f << t | f >> (32 - t);
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d;
}
static void checksum(const std::vector<char>& dxbc, u32 h[4]) {
    const auto* p = reinterpret_cast<const unsigned char*>(dxbc.data()) + 20;
    size_t n = dxbc.size() - 20, rest = n % 64;
    h[0] = 0x67452301, h[1] = 0xEFCDAB89, h[2] = 0x98BADCFE, h[3] = 0x10325476;
    for (size_t i = 0; i + 64 <= n; i += 64) md5(h, p + i);
    unsigned char last[128] = {};
    const u32 bits = u32(n * 8), end = bits >> 2 | 1;
    unsigned char* tail = last + (rest >= 56 ? 64 : 0);
    memcpy(last + (rest >= 56 ? 0 : 4), p + n - rest, rest);
    last[(rest >= 56 ? 0 : 4) + rest] = 0x80;
    memcpy(tail, &bits, 4), memcpy(tail + 60, &end, 4);
    if (rest >= 56) md5(h, last);
    md5(h, tail);
}
// Pone `to` filas donde el DXBC declara `from`. Si algo no es como se espera, false: se compila por el camino largo.
static bool resize(std::vector<char>& d, u32 from, u32 to) {
    u32 h[4];
    if (d.size() < 32 || memcmp(&d[0], "DXBC", 4)) return false;
    checksum(d, h);
    if (memcmp(h, &d[4], 16)) return false;
    int code = 0, info = 0;
    for (u32 i = 0; i < get(d, 28); i++) {
        size_t at = get(d, 32 + 4 * i), size = get(d, at + 4), in = at + 8;
        if (in + size > d.size()) return false;
        if (!memcmp(&d[at], "SHEX", 4)) {
            for (size_t p = in + 8; p < in + size;) {
                u32 token = get(d, p), op = token & 0x7FF, n = op == 53 ? get(d, p + 4) : token >> 24 & 0x7F;
                if (!n) return false;
                if (op == 89 && get(d, p + 12) == from) {  // dcl_constantbuffer
                    if (!(token >> 11 & 1)) return false;  // con índice fijo, su tamaño es el de lo que se lee: no se toca
                    put(d, p + 12, to), code++;
                }
                p += 4 * n;
            }
        } else if (!memcmp(&d[at], "RDEF", 4)) {
            std::vector<size_t> types;  // dos búferes iguales comparten el tipo
            for (u32 b = 0; b < get(d, in); b++) {
                size_t cb = in + get(d, in + 4) + 24 * b, var = in + get(d, cb + 8), type = in + get(d, var + 16);
                if (get(d, cb + 12) != from * 16) continue;
                if (get(d, cb + 4) != 1 || get(d, var + 8) != from * 16 || type + 12 > d.size()) return false;
                put(d, cb + 12, to * 16), put(d, var + 8, to * 16), info++;
                if (std::find(types.begin(), types.end(), type) == types.end()) types.push_back(type);
            }
            for (size_t t : types) {
                if ((get(d, t + 8) & 0xFFFF) != from) return false;
                put(d, t + 8, (get(d, t + 8) & 0xFFFF0000) | to);
            }
        }
    }
    if (code > info) return false;  // menos, sí: si el compilador quita las lecturas con índice, declara solo lo que queda
    checksum(d, h);
    memcpy(&d[4], h, 16);
    return true;
}
static const u32 ROWS = 4096;
static string array_of(u32 rows) { return "[" + std::to_string(rows) + "]; };"; }  // como la escribe hlsl.py
static bool compile_short(decltype(&D3DCompile) compile, const Job& j, UINT flags, std::vector<char>& out) {
    string src(j.src.begin(), j.src.end());
    const string full = array_of(ROWS);
    if (src.find(full) == string::npos) return false;
    u32 rows = 256;
    while (src.find(array_of(rows)) != string::npos) rows++;  // que no se confunda con uno que sí mida eso
    for (size_t at; (at = src.find(full)) != string::npos;) src.replace(at, full.size(), array_of(rows));
    ID3DBlob *code = nullptr, *err = nullptr;
    bool ok = SUCCEEDED(compile(src.data(), src.size(), j.key.c_str(), nullptr, nullptr, "main", j.profile.c_str(), flags, 0, &code, &err));
    if (ok) out.assign(static_cast<char*>(code->GetBufferPointer()), static_cast<char*>(code->GetBufferPointer()) + code->GetBufferSize());
    if (code) code->Release();
    if (err) err->Release();
    if (ok && resize(out, rows, ROWS)) return true;
    out.clear();
    return false;
}

int main(int argc, char** argv) {
    if (argc < 3) return printf("uso: bbfxc <carpeta> <salida.pak> [prefijo]\n"), 2;
    string dir = argv[1], prefix = argc > 3 ? argv[3] : "";
    auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile"));
    if (!compile) return printf("falta d3dcompiler_47.dll\n"), 2;
    std::vector<char> list;
    if (!read(dir + "/list.tsv", list)) return printf("falta list.tsv\n"), 2;
    CreateDirectoryA((dir + "/dxbc").c_str(), nullptr);
    std::vector<Job> jobs;
    for (size_t at = 0; at < list.size();) {
        size_t end = std::find(list.begin() + at, list.end(), '\n') - list.begin();
        string l(list.begin() + at, list.begin() + end);
        size_t a = l.find('\t'), b = l.find('\t', a + 1);
        if (b != string::npos && l.compare(0, prefix.size(), prefix) == 0) jobs.push_back({l.substr(0, a), l.substr(a + 1, b - a - 1), l.substr(b + 1), {}, {}, {}, 0});
        at = end + 1;
    }
    std::atomic<size_t> next{0}, done{0}, cached{0}, longer{0};
    DWORD t0 = GetTickCount();
    // Uno de cada diez está repetido con otra clave: se compila el primero y los demás lo copian (#121).
    std::map<std::pair<string, string>, size_t> first;
    std::vector<size_t> order;
    for (size_t i = 0; i < jobs.size(); i++) {
        Job& j = jobs[i];
        if (!read(dir + "/" + j.key + ".hlsl", j.src)) { j.same = i, j.error = "no se puede leer"; continue; }
        j.same = first.try_emplace({j.profile, string(j.src.begin(), j.src.end())}, i).first->second;
        if (j.same == i) order.push_back(i);
        else j.src = {};
    }
    first.clear();
    done = jobs.size() - order.size();
    // Los largos primero: al final no queda un hilo solo con uno de ellos.
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return jobs[a].src.size() > jobs[b].src.size(); });
    std::mutex m;
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < std::max(2u, std::thread::hardware_concurrency()) - 1; t++)
        threads.emplace_back([&] {
            for (size_t i; (i = next++) < order.size();) {
                Job& j = jobs[order[i]];
                const std::vector<char>& src = j.src;
                std::vector<char> old;
                char stamp[32];
                snprintf(stamp, sizeof stamp, "%016llx", hash(src));
                string cache = dir + "/dxbc/" + j.key + "." + stamp;
                if (read(cache, old) && old.size() > 32) { j.code = old; cached++, done++; continue; }
                ID3DBlob *code = nullptr, *err = nullptr;
                DWORD s = GetTickCount();
                const string full = array_of(ROWS);
                const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
                if (compile_short(compile, j, flags, j.code)) {
                    write(cache, j.code.data(), j.code.size());
                } else if (FAILED(compile(src.data(), src.size(), j.key.c_str(), nullptr, nullptr, "main", j.profile.c_str(), flags, 0, &code, &err))) {
                    string e = err ? string(static_cast<char*>(err->GetBufferPointer())) : "error sin texto";
                    size_t p = e.find("error");
                    j.error = p == string::npos ? e.substr(0, 200) : e.substr(p, std::min<size_t>(e.find('\n', p) - p, 200));
                } else {
                    auto* c = static_cast<char*>(code->GetBufferPointer());
                    j.code.assign(c, c + code->GetBufferSize());
                    longer += std::search(src.begin(), src.end(), full.begin(), full.end()) != src.end();
                    write(cache, j.code.data(), j.code.size());
                }
                if (code) code->Release();
                if (err) err->Release();
                DWORD ms = GetTickCount() - s;
                std::lock_guard<std::mutex> lock(m);
                if (ms > 20000) printf("lento: %s %s, %lu s\n", j.key.c_str(), j.name.c_str(), ms / 1000), fflush(stdout);
                if (++done % 100 == 0) printf("%zu de %zu, %lu s\n", done.load(), jobs.size(), (GetTickCount() - t0) / 1000), fflush(stdout);
            }
        });
    for (auto& t : threads) t.join();
    for (Job& j : jobs)
        if (!j.code.empty() && endless(j.code)) j.code.clear(), j.error = "bucle sin salida en el DXBC";
    for (Job& j : jobs)
        if (const Job& k = jobs[j.same]; &k != &j) j.code = k.code, j.error = k.error;
    std::vector<char> pak = {'B', 'B', 'S', 'P', 0, 0, 0, 0};
    std::map<string, std::pair<int, string>> errors;
    unsigned good = 0;
    for (Job& j : jobs) {
        if (j.code.empty()) {
            size_t q = j.error.find('\'');
            auto& e = errors[j.error.substr(0, std::min<size_t>(q, 90))];
            e.first++;
            e.second = j.key + " " + j.name + " " + j.error;
            continue;
        }
        good++;
        for (int k = 0; k < 24; k += 2) pak.push_back(char(strtoul(j.key.substr(k, 2).c_str(), nullptr, 16)));
        unsigned n = unsigned(j.code.size());
        pak.insert(pak.end(), reinterpret_cast<char*>(&n), reinterpret_cast<char*>(&n) + 4);
        pak.insert(pak.end(), j.code.begin(), j.code.end());
    }
    memcpy(&pak[4], &good, 4);
    write(argv[2], pak.data(), pak.size());
    printf("%u de %zu compilados (%zu ya estaban) en %lu s; paquete de %zu KB\n", good, jobs.size(), cached.load(), (GetTickCount() - t0) / 1000, pak.size() / 1024);
    if (longer) printf("por el camino largo: %zu\n", longer.load());
    for (auto& [k, v] : errors) printf("%5d  %s\n", v.first, v.second.c_str());
    return errors.empty() ? 0 : 1;
}
