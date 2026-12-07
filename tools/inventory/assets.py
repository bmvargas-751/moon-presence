#!/usr/bin/env python3
"""Inventario de los datos de un juego de From (dvdroot_ps4 de Bloodborne, Game/ de DS3 PC...).

Solo lee la cabecera de cada archivo. No extrae nada: escribe tipo, compresión y tamaños.

Salida en DIR_SALIDA/:
  assets_summary.txt   recuento por (extensión, compresión DCX, formato interior)
  assets.csv           un archivo por fila

Uso:
  python3 -I assets.py --out DIR_SALIDA RAIZ_DE_DATOS
"""
import argparse
import collections
import csv
import os
import struct
import sys
import zlib

MAGICS = (
    (b"BND4", "BND4"), (b"BND3", "BND3"), (b"BHF4", "BHF4"), (b"BDF4", "BDF4"),
    (b"BHD5", "BHD5"), (b"TPF\0", "TPF"), (b"FLVER\0", "FLVER"), (b"MSB ", "MSB"),
    (b"EVD\0", "EMEVD"), (b"ELD\0", "EMELD"), (b"TAE ", "TAE"), (b"FXR\0", "FXR"),
    (b"GNF ", "GNF"), (b"DDS ", "DDS"), (b"\x57\xe0\xe0\x57", "HKX_packfile"),
    (b"TAG0", "HKX_tagfile"), (b"FSB5", "FSB5"), (b"RIFF", "RIFF"), (b"BKHD", "Wwise_BNK"),
    (b"KB2", "Bink2"), (b"BIK", "Bink"), (b"GFX", "Scaleform"), (b"CFX", "Scaleform"),
    (b"FWS", "SWF"), (b"CWS", "SWF"), (b"\x1bLua", "Lua_bytecode"), (b"DRB\0", "DRB"),
    (b"ENFL", "ENFL"), (b"FEV1", "FMOD_FEV"), (b"\x7fELF", "ELF"), (b"\x4f\x15\x3d\x1d", "SELF"),
)


def classify(head):
    for magic, name in MAGICS:
        if head.startswith(magic):
            return name
    if not head:
        return "vacío"
    printable = "".join(chr(b) if 32 <= b < 127 else "." for b in head[:4])
    return f"?{printable}"


def dcx_info(head):
    """Lee la cabecera DCX: (compresión, tamaño descomprimido, formato interior)."""
    comp, usize, inner = "?", None, "?"
    p = head.find(b"DCP\0")
    if p >= 0:
        comp = head[p + 4:p + 8].decode("ascii", errors="replace").strip("\0")
    s = head.find(b"DCS\0")
    if s >= 0 and s + 8 <= len(head):
        usize = struct.unpack_from(">I", head, s + 4)[0]
    a = head.find(b"DCA\0")
    if comp == "DFLT" and a >= 0:
        try:
            inner = classify(zlib.decompressobj().decompress(head[a + 8:], 64))
        except zlib.error:
            inner = "zlib_error"
    elif comp != "DFLT":
        inner = f"(sin mirar: {comp})"
    return comp, usize, inner


def logical_ext(name):
    parts = name.lower().split(".")
    if len(parts) > 2 and parts[-1] == "dcx":
        return parts[-2]
    return parts[-1] if len(parts) > 1 else "(sin)"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("root")
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)
    os.makedirs(args.out, exist_ok=True)

    groups = collections.defaultdict(lambda: [0, 0, 0])
    total_files = total_bytes = links = 0
    broken = []
    with open(os.path.join(args.out, "assets.csv"), "w", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        w.writerow(["path", "size", "ext", "dcx", "uncompressed", "format"])
        for dirpath, dirnames, filenames in os.walk(args.root):
            dirnames.sort()
            for fn in sorted(filenames):
                full = os.path.join(dirpath, fn)
                if os.path.islink(full) and not os.path.exists(full):
                    # Enlace roto (por ejemplo, de un gestor de mods): se anota y se sigue.
                    size, comp, usize, fmt = 0, "", None, "enlace_roto"
                    broken.append(os.path.relpath(full, args.root))
                else:
                    size = os.path.getsize(full)
                    with open(full, "rb") as f:
                        head = f.read(0x400)
                    if head.startswith(b"DCX\0"):
                        comp, usize, fmt = dcx_info(head)
                    else:
                        comp, usize, fmt = "", None, classify(head)
                    if os.path.islink(full):
                        links += 1
                ext = logical_ext(fn)
                rel = os.path.relpath(full, args.root)
                w.writerow([rel, size, ext, comp, usize if usize is not None else "", fmt])
                g = groups[(ext, comp, fmt)]
                g[0] += 1
                g[1] += size
                g[2] += usize or 0
                total_files += 1
                total_bytes += size

    lines = [f"raíz: {os.path.abspath(args.root)}",
             f"archivos: {total_files}   tamaño: {total_bytes / 2**30:.2f} GiB",
             f"enlaces simbólicos que funcionan: {links}   enlaces rotos: {len(broken)}"
             + (f" (por ejemplo {broken[0]})" if broken else ""), "",
             f"{'extensión':<16}{'dcx':<7}{'formato':<22}{'archivos':>9}{'MiB':>11}{'MiB desc.':>11}"]
    for (ext, comp, fmt), (n, size, usize) in sorted(groups.items(), key=lambda kv: -kv[1][1]):
        lines.append(f"{ext:<16}{comp or '-':<7}{fmt:<22}{n:>9}{size / 2**20:>11.1f}"
                     f"{(usize / 2**20 if usize else 0):>11.1f}")
    with open(os.path.join(args.out, "assets_summary.txt"), "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    print(f"{total_files} archivos ({len(broken)} enlaces rotos) -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
