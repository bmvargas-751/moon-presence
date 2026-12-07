// Desensambla un DXBC, suelto o dentro de otro archivo. Uso: bbdis.exe archivo
#include <windows.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include <vector>

int main(int argc, char** argv) {
    FILE* f = argc > 1 ? fopen(argv[1], "rb") : nullptr;
    if (!f) return fprintf(stderr, "no se abre el archivo\n"), 1;
    std::vector<char> b;
    for (char block[65536]; size_t n = fread(block, 1, sizeof block, f);) b.insert(b.end(), block, block + n);
    fclose(f);
    size_t at = 0;
    while (at + 4 < b.size() && memcmp(&b[at], "DXBC", 4)) at++;
    auto dis = reinterpret_cast<decltype(&D3DDisassemble)>(reinterpret_cast<void*>(GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DDisassemble")));
    ID3DBlob* out = nullptr;
    HRESULT hr = dis ? dis(b.data() + at, b.size() - at, 0, nullptr, &out) : E_FAIL;
    if (FAILED(hr)) return fprintf(stderr, "D3DDisassemble: %08lx\n", hr), 1;
    fwrite(out->GetBufferPointer(), 1, strnlen(static_cast<char*>(out->GetBufferPointer()), out->GetBufferSize()), stdout);
}
