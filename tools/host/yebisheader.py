#!/usr/bin/env python3
"""Genera host/src/yebis_table.h: la capa D3D11 que YEBIS lleva en el eboot de BB 1.09 (941f887a…).

Las dos tablas virtuales siguen el orden de ID3D11Device1 (49 ranuras) e ID3D11DeviceContext1 (133): los nombres
salen de la cabecera de mingw y las direcciones, de las tablas. Ojo: desde la ranura 45 del dispositivo son
extensiones de PS4 y el nombre no dice lo que hacen (ver yebis.cpp).

Uso: python3 -I yebisheader.py SPRJ.flat.elf .../include/d3d11_1.h host/src/yebis_table.h
"""
import re
import struct
import sys

BASE = 0x800000000
TABLES = (("YEBIS_DEVICE", "ID3D11Device1Vtbl", 0x5308810, 49), ("YEBIS_CONTEXT", "ID3D11DeviceContext1Vtbl", 0x530A380, 133))


def reader(elf):
    off, n = struct.unpack_from("<Q", elf, 32)[0], struct.unpack_from("<H", elf, 56)[0]
    segs = [struct.unpack_from("<IIQQQQ", elf, off + 56 * i) for i in range(n)]

    def read(rva, count):
        for kind, _, at, vaddr, _, size in segs:
            if kind == 1 and vaddr <= BASE + rva < vaddr + size:
                return struct.unpack_from(f"<{count}Q", elf, at + BASE + rva - vaddr)
        raise ValueError(hex(rva))
    return read


def main():
    with open(sys.argv[1], "rb") as f:
        read = reader(f.read())
    with open(sys.argv[2], encoding="utf-8") as f:
        header = f.read()
    out = ["// Capa D3D11 que YEBIS lleva dentro del eboot 1.09 (941f887a…): método y dirección, sacados de sus dos tablas virtuales.",
           "// Generado con tools/host/yebisheader.py. No editar a mano.", "#pragma once"]
    for macro, vtbl, at, count in TABLES:
        body = re.search(rf"typedef struct {vtbl} \{{(.*?)\}} {vtbl};", header, re.S)[1]
        names = re.findall(r"STDMETHODCALLTYPE \*(\w+)\)", body)
        rows = [(n, a - BASE) for n, a in zip(names[:count], read(at, count)) if a]
        out += [f"#define {macro}(X) \\"] + [f"    X({n}, {a:#x}) \\" for n, a in rows] + [""]
    with open(sys.argv[3], "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))


if __name__ == "__main__":
    main()
