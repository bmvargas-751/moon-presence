#!/usr/bin/env python3
"""Convierte un eboot.bin o .prx de PS4 en un módulo .bbm para el host nativo (host/).

El .bbm lleva los segmentos tal cual, las relocalizaciones, los imports (con nombre), los
exports y la lista de lecturas «mov rax, fs:[0]» que el host cambia en memoria por
«mov rax, gs:[ranura]» (mismo tamaño: 9 bytes). Contiene código del juego: FUERA del repo.

Uso:
  python3 -I pack.py --names nombres.txt --out ~/bb-work/host/modules eboot.bin sce_module/libc.prx ...

Formato (little-endian): cabecera HEADER; luego, en orden, segmentos SEG, relocalizaciones
RELOC, imports IMPORT, exports EXPORT, parches (u32), cadenas y los datos de los segmentos.
"""
import argparse
import hashlib
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "..", "inventory"), os.path.join(HERE, "..", "ghidra")]
import ps4elf  # noqa: E402
import ps4flat  # noqa: E402
from ps4nid import load_names  # noqa: E402

MAGIC = b"BBM1"
# magic, nseg, nreloc, nimport, nexport, npatch, nstr, is_exec, y 13 u64:
# entry, init, fini, proc_param, tls_vaddr, tls_filesz, tls_memsz, tls_align, eh_hdr, eh_hdr_size,
# eh_frame, eh_frame_size, image_size
HEADER = struct.Struct("<4s7I13Q")
SEG = struct.Struct("<5Q")          # vaddr, memsz, filesz, flags, offset en el .bbm
RELOC = struct.Struct("<QIIq")      # destino, tipo, import (NONE si es local), valor o sumando
IMPORT = struct.Struct("<4I")       # nid, biblioteca, nombre (desplazamientos en cadenas), tipo
EXPORT = struct.Struct("<IIQ")      # nid, tipo, vaddr
NONE = 0xFFFFFFFF
DT_INIT, DT_FINI = 0x0C, 0x0D
TLS_READ = bytes.fromhex("64488b042500000000")
TLS_OTHER = re.compile(rb"\x64[\x48\x4c]\x8b[\x04\x0c\x14\x1c\x24\x2c\x34\x3c]\x25", re.S)


class PackError(Exception):
    pass


def dynamic(data, info):
    seg = next(s for s in info["segments"] if s["type"] == ps4elf.PT_DYNAMIC)
    out = {}
    for off in range(seg["offset"], seg["offset"] + seg["filesz"] - 15, 16):
        tag, val = struct.unpack_from("<qQ", data, off)
        if tag == 0:
            break
        out.setdefault(tag, val)
    return out


def find_patches(blob, vaddr):
    """Lecturas del puntero de hilo en un segmento ejecutable. Otra forma de leerlo es un error."""
    found, pos = [], blob.find(TLS_READ)
    while pos >= 0:
        found.append(vaddr + pos)
        pos = blob.find(TLS_READ, pos + 1)
    other = sum(1 for m in TLS_OTHER.finditer(blob) if blob[m.start():m.start() + 9] != TLS_READ)
    return found, other


def pack(data, names):
    if data[:4] == ps4elf.SELF_MAGIC:
        data, _ = ps4elf.unself(data)
    info = ps4elf.parse(data)
    if "warning" in info:
        raise PackError(info["warning"])
    symbols, relocs = ps4flat.read_dynamic(data, info)
    dyn = dynamic(data, info)
    strings, str_at = bytearray(b"\0"), {"": 0}

    def intern(text):
        if text not in str_at:
            str_at[text] = len(strings)
            strings.extend(text.encode() + b"\0")
        return str_at[text]

    imports, import_of, exports = [], {}, []
    for index, sym in enumerate(symbols):
        parts = sym["name"].split("#")
        if index == 0 or len(parts) != 3:
            continue
        kind = sym["info"] & 0xF
        if sym["shndx"] != 0:
            exports.append(EXPORT.pack(intern(parts[0]), kind, sym["value"]))
            continue
        lib = info["libraries"].get(ps4elf.decode_id(parts[1]), {}).get("name", "?")
        import_of[index] = len(imports)
        imports.append(IMPORT.pack(intern(parts[0]), intern(lib), intern(names.get(parts[0], "")), kind))

    out_relocs = []
    for where, sym_index, kind, addend in relocs:
        if kind in (ps4flat.R_64, ps4flat.R_GLOB_DAT, ps4flat.R_JUMP_SLOT):
            extra = addend if kind == ps4flat.R_64 else 0
            if sym_index in import_of:
                out_relocs.append(RELOC.pack(where, kind, import_of[sym_index], extra))
            else:
                out_relocs.append(RELOC.pack(where, ps4flat.R_RELATIVE, NONE, symbols[sym_index]["value"] + extra))
        elif kind == ps4flat.R_RELATIVE or (kind == 16 and not symbols[sym_index]["name"]):
            out_relocs.append(RELOC.pack(where, kind, NONE, addend))
        else:
            raise PackError(f"relocalización no prevista: tipo {kind}, símbolo {sym_index}")

    loads = [s for s in info["segments"] if s["type"] in ps4flat.LOADABLE and s["memsz"]]
    patches, strange = [], 0
    for s in loads:
        if s["flags"] & 1:
            found, other = find_patches(data[s["offset"]:s["offset"] + s["filesz"]], s["vaddr"])
            patches += found
            strange += other
    if strange:
        raise PackError(f"{strange} lecturas de %fs con una forma que el host no sabe cambiar")

    tls = next((s for s in info["segments"] if s["type"] == ps4elf.PT_TLS), None)
    proc = next((s for s in info["segments"] if s["type"] == ps4elf.PT_SCE_PROCPARAM), None)
    eh = ps4flat.eh_frame_info(ps4flat.Image(data, info["segments"]), info["segments"])
    size = max(s["vaddr"] + s["memsz"] for s in loads)
    head_size = (HEADER.size + SEG.size * len(loads) + RELOC.size * len(out_relocs) + IMPORT.size * len(imports)
                 + EXPORT.size * len(exports) + 4 * len(patches) + len(strings))
    segs, blobs, offset = [], [], ps4flat.align(head_size, 0x1000)
    pad = offset - head_size
    for s in loads:
        blob = data[s["offset"]:s["offset"] + s["filesz"]]
        segs.append(SEG.pack(s["vaddr"], s["memsz"], len(blob), s["flags"], offset))
        blobs.append(blob)
        offset += len(blob)
    header = HEADER.pack(
        MAGIC, len(segs), len(out_relocs), len(imports), len(exports), len(patches), len(strings), 1 if proc else 0,
        info["entry"], dyn.get(DT_INIT, 0), dyn.get(DT_FINI, 0), proc["vaddr"] if proc else 0,
        tls["vaddr"] if tls else 0, tls["filesz"] if tls else 0, tls["memsz"] if tls else 0,
        max(tls["align"], 1) if tls else 1,
        eh["hdr"] if eh else 0, eh["hdr_end"] - eh["hdr"] if eh else 0,
        eh["eh_frame"] if eh else 0, eh["eh_frame_end"] - eh["eh_frame"] if eh else 0, size)
    body = b"".join([header, *segs, *out_relocs, *imports, *exports,
                     struct.pack(f"<{len(patches)}I", *patches), bytes(strings), b"\0" * pad, *blobs])
    stats = dict(segmentos=len(segs), relocalizaciones=len(out_relocs), imports=len(imports),
                 exports=len(exports), parches_tls=len(patches), elf=hashlib.sha256(data).hexdigest()[:16])
    return body, stats


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--names", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("files", nargs="+")
    args = ap.parse_args(argv)
    names = load_names(args.names)
    os.makedirs(args.out, exist_ok=True)
    for path in args.files:
        with open(path, "rb") as fh:
            data = fh.read()
        try:
            body, stats = pack(data, names)
        except (PackError, ps4elf.Ps4ElfError, ps4flat.FlatError) as exc:
            print(f"{path}: {exc}", file=sys.stderr)
            return 1
        out = os.path.join(args.out, os.path.splitext(os.path.basename(path))[0] + ".bbm")
        with open(out, "wb") as fh:
            fh.write(body)
        print(out + ": " + ", ".join(f"{k} {v}" for k, v in stats.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
