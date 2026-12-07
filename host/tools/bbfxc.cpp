// bbfxc: compila los HLSL de tools/shaders/hlsl.py con d3dcompiler_47.dll (la de Windows) y los junta en un paquete.
// Uso: bbfxc.exe <carpeta con list.tsv> <salida.pak> [prefijo de clave]
// Paquete: "BBSP", número, y por shader: clave (12 bytes), tamaño, DXBC. Se reanuda: lo ya compilado en <carpeta>/dxbc no se repite.
#include <windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using std::string;
struct Job { string key, profile, name; std::vector<char> code; string error; };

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
        if (b != string::npos && l.compare(0, prefix.size(), prefix) == 0) jobs.push_back({l.substr(0, a), l.substr(a + 1, b - a - 1), l.substr(b + 1), {}, {}});
        at = end + 1;
    }
    std::atomic<size_t> next{0}, done{0}, cached{0};
    DWORD t0 = GetTickCount();
    std::mutex m;
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < std::max(2u, std::thread::hardware_concurrency()) - 1; t++)
        threads.emplace_back([&] {
            for (size_t i; (i = next++) < jobs.size();) {
                Job& j = jobs[i];
                std::vector<char> src, old;
                if (!read(dir + "/" + j.key + ".hlsl", src)) { j.error = "no se puede leer"; continue; }
                char stamp[32];
                snprintf(stamp, sizeof stamp, "%016llx", hash(src));
                string cache = dir + "/dxbc/" + j.key + "." + stamp;
                if (read(cache, old) && old.size() > 32) { j.code = old; cached++, done++; continue; }
                ID3DBlob *code = nullptr, *err = nullptr;
                DWORD s = GetTickCount();
                HRESULT hr = compile(src.data(), src.size(), j.key.c_str(), nullptr, nullptr, "main", j.profile.c_str(),
                                     D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_SKIP_VALIDATION * 0, 0, &code, &err);
                if (FAILED(hr)) {
                    string e = err ? string(static_cast<char*>(err->GetBufferPointer())) : "error sin texto";
                    size_t p = e.find("error");
                    j.error = p == string::npos ? e.substr(0, 200) : e.substr(p, std::min<size_t>(e.find('\n', p) - p, 200));
                } else {
                    auto* c = static_cast<char*>(code->GetBufferPointer());
                    j.code.assign(c, c + code->GetBufferSize());
                    write(cache, j.code.data(), j.code.size());
                }
                if (code) code->Release();
                if (err) err->Release();
                DWORD ms = GetTickCount() - s;
                std::lock_guard<std::mutex> lock(m);
                if (ms > 20000) printf("lento: %s %s, %lu s\n", j.key.c_str(), j.name.c_str(), ms / 1000), fflush(stdout);
                if (++done % 500 == 0) printf("%zu de %zu, %lu s\n", done.load(), jobs.size(), (GetTickCount() - t0) / 1000), fflush(stdout);
            }
        });
    for (auto& t : threads) t.join();
    for (Job& j : jobs)
        if (!j.code.empty() && endless(j.code)) j.code.clear(), j.error = "bucle sin salida en el DXBC";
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
    for (auto& [k, v] : errors) printf("%5d  %s\n", v.first, v.second.c_str());
    return errors.empty() ? 0 : 1;
}
