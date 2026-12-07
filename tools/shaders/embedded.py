#!/usr/bin/env python3
"""Saca los shaders sueltos del eboot de BB: los de Scaleform (338) y los de CoreGraphics2 (16).

Usan el mismo contenedor que los .shaderbnd (cabecera de 0x24 bytes y «Shdr»). Los de YEBIS van en su propio
archivo dentro del eboot (yebis.py). Salida FUERA del repo, lista para hlsl.py.

Uso: python3 -I embedded.py SPRJ.flat.elf CARPETA
"""
import os
import re
import struct
import sys

HEADER = struct.pack("<I", 0x20E20300)


def blobs(elf):
    """(desplazamiento, datos) de cada contenedor; acaba donde empieza el siguiente o pasada su reflexión."""
    starts = [m.start() - 0x24 for m in re.finditer(b"(?<!Orb)Shdr", elf) if elf[m.start() - 0x24:m.start() - 0x20] == HEADER]
    for a, b in zip(starts, starts[1:] + [len(elf)]):
        yield a, elf[a:min(b, a + 0x20000)]


def main():
    src, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    with open(src, "rb") as f:
        elf = f.read()
    n = 0
    for at, data in blobs(elf):
        if b"OrbShdr" not in data:
            continue
        with open(os.path.join(out, f"{at:08x}.sb"), "wb") as f:
            f.write(data)
        n += 1
    print(f"{n} shaders en {out}")


if __name__ == "__main__":
    main()
