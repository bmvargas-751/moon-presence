#!/usr/bin/env python3
"""Saca los shaders de los .shaderbnd.dcx (DCX DFLT + BND4) a una carpeta FUERA del repo.

Uso: python3 -I tools/shaders/unpack.py <carpeta shader del juego> <salida>
Escribe cada archivo distinto como <salida>/bin/<sha1>.<ext> y un índice <salida>/index.tsv
(paquete, nombre, sha1, bytes).
"""
import collections
import glob
import hashlib
import os
import struct
import sys
import zlib


def dcx(data):
    if data[:4] != b"DCX\0":
        return data
    at = data.find(b"DCA\0")
    return zlib.decompress(data[at + struct.unpack_from(">I", data, at + 4)[0]:])


def bnd4(data):
    """(nombre, contenido) de cada archivo. Solo little-endian y sin compresión interna."""
    if data[:4] != b"BND4":
        raise ValueError("no es BND4")
    if data[9]:
        raise ValueError("BND4 big-endian: sin implementar")
    count, = struct.unpack_from("<I", data, 12)
    entry_size, = struct.unpack_from("<Q", data, 0x20)
    utf16, fmt = data[0x30], int(f"{data[0x31]:08b}"[::-1], 2)  # los bits del formato van al revés
    for i in range(count):
        at = 0x40 + i * entry_size
        size, = struct.unpack_from("<Q", data, at + 8)
        p = at + 16
        if fmt & 0x20:  # tamaño sin comprimir
            p += 8
        offset, = struct.unpack_from("<I", data, p)
        p += 4
        if fmt & 0x02:  # identificador
            p += 4
        name_at, = struct.unpack_from("<I", data, p)
        if utf16:
            end = name_at
            while data[end:end + 2] != b"\0\0":
                end += 2
            name = data[name_at:end].decode("utf-16-le")
        else:
            name = data[name_at:data.index(b"\0", name_at)].decode("shift-jis", "replace")
        yield name, data[offset:offset + size]


def main():
    src, out = sys.argv[1:3]
    os.makedirs(os.path.join(out, "bin"), exist_ok=True)
    seen = {}
    with open(os.path.join(out, "index.tsv"), "w", encoding="utf-8") as idx:
        idx.write("paquete\tnombre\tsha1\tbytes\n")
        for path in sorted(glob.glob(os.path.join(src, "*.shaderbnd*"))):
            pack = os.path.basename(path).replace(".dcx", "")
            exts, new = collections.Counter(), 0
            for name, body in bnd4(dcx(open(path, "rb").read())):
                sha = hashlib.sha1(body).hexdigest()
                short = name.replace("\\", "/").rsplit("/", 1)[-1]
                ext = short.rsplit(".", 1)[-1].lower()
                exts[ext] += 1
                if sha not in seen:
                    seen[sha] = 1
                    new += 1
                    with open(os.path.join(out, "bin", f"{sha}.{ext}"), "wb") as fh:
                        fh.write(body)
                idx.write(f"{pack}\t{name}\t{sha}\t{len(body)}\n")
            print(f"{pack}: {sum(exts.values())} archivos, {new} nuevos, {dict(exts)}")
    print(len(seen), "distintos")


if __name__ == "__main__":
    main()
