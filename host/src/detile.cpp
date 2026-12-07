#include "detile.h"

#include <algorithm>

static bool element(DXGI_FORMAT f, u32& bytes, u32& block) {
    block = 1;
    if ((f >= 70 && f <= 72) || (f >= 79 && f <= 81)) return block = 4, bytes = 8, true;                             // BC1, BC4
    if ((f >= 73 && f <= 78) || (f >= 82 && f <= 84) || (f >= 94 && f <= 99)) return block = 4, bytes = 16, true;    // BC2, BC3, BC5, BC6H, BC7
    if (f >= 1 && f <= 4) return bytes = 16, true;
    if (f >= 9 && f <= 22) return bytes = 8, true;
    if ((f >= 23 && f <= 47) || (f >= 87 && f <= 93)) return bytes = 4, true;
    if (f >= 48 && f <= 59) return bytes = 2, true;
    if (f >= 60 && f <= 65) return bytes = 1, true;
    return false;
}
static u32 morton(u32 x, u32 y) { return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 | (x & 4) << 2 | (y & 4) << 3; }
static u32 pow2(u32 x) { return x <= 1 ? 1 : 1u << (32 - __builtin_clz(x - 1)); }

bool detile(const D3D11_TEXTURE2D_DESC& d, u32 mode, u32 total, const u8* src, std::vector<u8>& out, std::vector<D3D11_SUBRESOURCE_DATA>& subs) {
    u32 bytes, block;
    if (!element(d.Format, bytes, block) || (mode != 13 && mode != 8)) return false;
    bool tiled = mode == 13;
    struct Level { u32 w, h, pitch, rows; size_t at, slice, dst; };
    for (u32 pad : {0u, 1u}) {  // capas tal cual, o completadas a potencia de 2 si hay mips
        u32 layers = pad && d.MipLevels > 1 ? pow2(d.ArraySize) : d.ArraySize;
        std::vector<Level> lv;
        size_t at = 0, dst = 0;
        for (u32 m = 0; m < d.MipLevels; m++) {
            u32 w = std::max(1u, d.Width >> m), h = std::max(1u, d.Height >> m);
            u32 pw = m ? pow2(w) : w, ph = m ? pow2(h) : h;
            Level l;
            l.w = (w + block - 1) / block, l.h = (h + block - 1) / block;
            u32 pa = tiled ? std::max(8u, 32 / bytes) : std::max(8u, 64 / bytes);
            l.pitch = ((pw + block - 1) / block + pa - 1) / pa * pa;
            l.rows = tiled ? ((ph + block - 1) / block + 7) & ~7u : (ph + block - 1) / block;
            l.slice = (size_t(l.pitch) * l.rows * bytes + 255) & ~size_t(255);
            l.at = at, l.dst = dst;
            at += l.slice * layers, dst += size_t(l.w) * l.h * bytes * d.ArraySize;
            lv.push_back(l);
        }
        if (at != total) continue;
        out.resize(dst);
        subs.clear();
        for (u32 a = 0; a < d.ArraySize; a++)
            for (Level& l : lv) {
                const u8* s = src + l.at + l.slice * a;
                u8* o = out.data() + l.dst + size_t(l.w) * l.h * bytes * a;
                subs.push_back({o, l.w * bytes, l.w * l.h * bytes});
                for (u32 y = 0; y < l.h; y++)
                    for (u32 x = 0; x < l.w; x++) {
                        size_t e = tiled ? (size_t(y / 8) * (l.pitch / 8) + x / 8) * 64 + morton(x & 7, y & 7) : size_t(y) * l.pitch + x;
                        memcpy(o + (size_t(y) * l.w + x) * bytes, s + e * bytes, bytes);
                    }
            }
        return true;
    }
    return false;
}
