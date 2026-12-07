#!/usr/bin/env python3
"""ELF de PS4 -> ELF x86-64 estándar que Ghidra carga sin extensiones.

Ghidra 12.2 no tiene cargador para los ELF de PS4 (GhidraOrbis llega hasta la 12.1.4):
`e_type` 0xFE10, la tabla dinámica en PT_SCE_DYNLIBDATA y las relocalizaciones con el
valor en el addend (los slots de las vtables valen 0 en el archivo). Esta herramienta
escribe un ELF corriente (ET_EXEC) con:

  - los segmentos que se cargan (LOAD y SCE_RELRO), en BASE + vaddr;
  - las relocalizaciones ya aplicadas (RELATIVE, 64, GLOB_DAT, JUMP_SLOT);
  - un segmento `.extern_stubs` con un hueco de 16 bytes (`ret`) por import, y cada
    GOT apuntando a su hueco: Ghidra ve `call sceGnmDrawIndex` y no un salto a 0;
  - secciones `.eh_frame` y `.eh_frame_hdr` para que Ghidra saque los inicios de función;
  - `.symtab` con el nombre de cada import (resuelto por NID con --names) y cada export.

BASE por defecto: 0x800000000. Una dirección de Ghidra 0x8XXXXXXXX es el vaddr 0xXXXXXXXX
del ELF original; en las notas se anota el vaddr (sin BASE) y el sha256 del ELF.

Solo lee el ejecutable; el resultado contiene el código del juego: va FUERA del repo.

Uso:
  python3 -I ps4flat.py --names nombres.txt --out ~/bb-work/bb/SPRJ.flat.elf eboot.bin
Escribe además <salida>.imports.tsv (hueco, biblioteca, NID, nombre, relocalizaciones) y
<salida>.starts.txt (inicios de función de .eh_frame_hdr), que se pasa a CreateFunctions.java
como -preScript al importar: el analizador de Ghidra no crea esas funciones por sí solo.
"""
import argparse
import collections
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "inventory"))
import ps4elf  # noqa: E402
from ps4nid import load_names  # noqa: E402

DEFAULT_BASE = 0x8_0000_0000
PT_SCE_RELRO = 0x61000010
PT_GNU_EH_FRAME = 0x6474E550
LOADABLE = (ps4elf.PT_LOAD, PT_SCE_RELRO)
STUB_SIZE = 16
PAGE = 0x1000

R_64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE = 1, 6, 7, 8
R_TLS = (16, 17, 18)  # DTPMOD64, DTPOFF64, TPOFF64: se dejan como están

SHT_PROGBITS, SHT_SYMTAB, SHT_STRTAB, SHT_NOBITS = 1, 2, 3, 8
SHF_WRITE, SHF_ALLOC, SHF_EXECINSTR = 1, 2, 4
STT_OBJECT, STT_FUNC = 1, 2
PF_X, PF_W, PF_R = 1, 2, 4


class FlatError(Exception):
    pass


def align(value, to):
    return (value + to - 1) & ~(to - 1)


def read_dynamic(data, info):
    """Tablas dinámicas del ELF de PS4: símbolos y relocalizaciones con todos sus campos."""
    segs = info["segments"]
    dyn = next(s for s in segs if s["type"] == ps4elf.PT_DYNAMIC)
    dds = next(s for s in segs if s["type"] == ps4elf.PT_SCE_DYNLIBDATA)
    dynb = data[dyn["offset"]:dyn["offset"] + dyn["filesz"]]
    dd = data[dds["offset"]:dds["offset"] + dds["filesz"]]
    first = {}
    for off in range(0, len(dynb) - 15, 16):
        tag, val = struct.unpack_from("<qQ", dynb, off)
        if tag == ps4elf.DT_NULL:
            break
        first.setdefault(tag, val)
    strtab = dd[first[ps4elf.DT_SCE_STRTAB]:first[ps4elf.DT_SCE_STRTAB] + first[ps4elf.DT_SCE_STRSZ]]
    symb = dd[first[ps4elf.DT_SCE_SYMTAB]:first[ps4elf.DT_SCE_SYMTAB] + first[ps4elf.DT_SCE_SYMTABSZ]]
    symbols = []
    for off in range(0, len(symb) - 23, 24):
        st_name, st_info, _, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", symb, off)
        symbols.append(dict(name=ps4elf.cstr(strtab, st_name), info=st_info, shndx=st_shndx,
                            value=st_value, size=st_size))
    relocs = []
    for tab, size in ((ps4elf.DT_SCE_JMPREL, ps4elf.DT_SCE_PLTRELSZ), (ps4elf.DT_SCE_RELA, ps4elf.DT_SCE_RELASZ)):
        if tab not in first or size not in first:
            continue
        blob = dd[first[tab]:first[tab] + first[size]]
        for off in range(0, len(blob) - 23, 24):
            r_offset, r_info, r_addend = struct.unpack_from("<QQq", blob, off)
            relocs.append((r_offset, r_info >> 32, r_info & 0xFFFFFFFF, r_addend))
    return symbols, relocs


class Image:
    """Los segmentos que se cargan, como búferes editables indexados por vaddr."""

    def __init__(self, data, segments):
        self.segs = []
        for s in segments:
            if s["type"] in LOADABLE and s["memsz"]:
                buf = bytearray(data[s["offset"]:s["offset"] + s["filesz"]])
                self.segs.append(dict(seg=s, vaddr=s["vaddr"], memsz=s["memsz"], buf=buf))
        self.segs.sort(key=lambda x: x["vaddr"])
        for a, b in zip(self.segs, self.segs[1:]):
            if a["vaddr"] + a["memsz"] > b["vaddr"]:
                raise FlatError(f"segmentos solapados en {b['vaddr']:#x}")

    def find(self, vaddr, size=1):
        for s in self.segs:
            if s["vaddr"] <= vaddr and vaddr + size <= s["vaddr"] + s["memsz"]:
                return s
        return None

    def read(self, vaddr, size):
        s = self.find(vaddr, size)
        if s is None:
            raise FlatError(f"lectura fuera de los segmentos: {vaddr:#x}")
        off = vaddr - s["vaddr"]
        chunk = bytes(s["buf"][off:off + size])
        return chunk + b"\0" * (size - len(chunk))

    def write_u64(self, vaddr, value):
        s = self.find(vaddr, 8)
        if s is None:
            return False
        off = vaddr - s["vaddr"]
        if off + 8 > len(s["buf"]):  # dentro de memsz pero tras filesz: la zona a cero crece
            s["buf"].extend(b"\0" * (off + 8 - len(s["buf"])))
        struct.pack_into("<Q", s["buf"], off, value & 0xFFFFFFFFFFFFFFFF)
        return True

    def end(self):
        return max(s["vaddr"] + s["memsz"] for s in self.segs)


def read_encoded(img, addr, enc, hdr):
    """Un puntero de .eh_frame_hdr con la codificación DW_EH_PE dada. Devuelve (valor, tamaño)."""
    fmt = enc & 0x0F
    sizes = {0x00: ("<Q", 8), 0x03: ("<I", 4), 0x04: ("<Q", 8), 0x0B: ("<i", 4), 0x0C: ("<q", 8)}
    if fmt not in sizes:
        raise FlatError(f"codificación de eh_frame_hdr no soportada: {enc:#x}")
    code, size = sizes[fmt]
    value = struct.unpack(code, img.read(addr, size))[0]
    app = enc & 0x70
    if app == 0x10:
        value += addr
    elif app == 0x30:
        value += hdr
    elif app != 0:
        raise FlatError(f"codificación de eh_frame_hdr no soportada: {enc:#x}")
    return value & 0xFFFFFFFFFFFFFFFF, size


def eh_frame_info(img, segments):
    """(hdr, hdr_end, eh_frame, eh_frame_end, inicios de función de la tabla) o None."""
    seg = next((s for s in segments if s["type"] == PT_GNU_EH_FRAME), None)
    if not seg or not seg["memsz"]:
        return None
    hdr = seg["vaddr"]
    version, ptr_enc, count_enc, table_enc = img.read(hdr, 4)
    if version != 1:
        raise FlatError(f"versión de eh_frame_hdr inesperada: {version}")
    pos = hdr + 4
    eh_frame, n = read_encoded(img, pos, ptr_enc, hdr)
    pos += n
    starts = []
    if count_enc != 0xFF and table_enc != 0xFF:
        count, n = read_encoded(img, pos, count_enc, hdr)
        pos += n
        for _ in range(count):
            loc, n = read_encoded(img, pos, table_enc, hdr)
            pos += n
            _, n = read_encoded(img, pos, table_enc, hdr)
            pos += n
            starts.append(loc)
    # .eh_frame acaba en el registro de longitud 0 (o donde empieza .eh_frame_hdr).
    end, limit = eh_frame, img.end()
    if eh_frame < hdr:
        limit = hdr
    while end + 4 <= limit:
        length = struct.unpack("<I", img.read(end, 4))[0]
        if length == 0:
            end += 4
            break
        if length == 0xFFFFFFFF:
            length = struct.unpack("<Q", img.read(end + 4, 8))[0] + 8
        end += 4 + length
    return dict(hdr=hdr, hdr_end=hdr + seg["memsz"], eh_frame=eh_frame, eh_frame_end=min(end, limit),
                starts=starts)


def convert(data, names=None, base=DEFAULT_BASE):
    """Devuelve (elf_bytes, filas_de_imports, estadísticas)."""
    if data[:4] == ps4elf.SELF_MAGIC:
        data, _ = ps4elf.unself(data)
    elf_sha = hashlib.sha256(data).hexdigest()
    info = ps4elf.parse(data)
    if "warning" in info:
        raise FlatError(info["warning"])
    names = names or {}
    symbols, relocs = read_dynamic(data, info)
    img = Image(data, info["segments"])
    if not img.segs:
        raise FlatError("el ELF no tiene segmentos que cargar")

    # Huecos para los imports, en un segmento propio tras el último.
    stub_base = align(img.end(), 0x10000)
    stub_of, rows = {}, []
    for index, sym in enumerate(symbols):
        parts = sym["name"].split("#")
        if index == 0 or sym["shndx"] != 0 or len(parts) != 3:
            continue
        nid, lib_code, mod_code = parts
        try:
            lib = info["libraries"].get(ps4elf.decode_id(lib_code), {}).get("name", f"lib#{lib_code}")
        except ValueError:
            lib = f"lib#{lib_code}"
        stub_of[index] = stub_base + len(rows) * STUB_SIZE
        rows.append(dict(index=index, vaddr=stub_of[index], library=lib, nid=nid,
                         name=names.get(nid, ""), type=sym["info"] & 0xF, relocs=0))
    row_of = {r["index"]: r for r in rows}
    stub_size = align(max(len(rows), 1) * STUB_SIZE, PAGE)

    stats = collections.Counter()
    for r_offset, sym_index, r_type, addend in relocs:
        if r_type == R_RELATIVE:
            value = base + addend
        elif r_type in (R_64, R_GLOB_DAT, R_JUMP_SLOT):
            sym = symbols[sym_index] if sym_index < len(symbols) else None
            if sym is None:
                stats["símbolo inexistente"] += 1
                continue
            if sym_index in stub_of:
                value = base + stub_of[sym_index]
                row_of[sym_index]["relocs"] += 1
            else:
                value = base + sym["value"]
            if r_type == R_64:
                value += addend
        elif r_type in R_TLS:
            stats[f"TLS tipo {r_type} (sin tocar)"] += 1
            continue
        else:
            stats[f"tipo {r_type} desconocido (sin tocar)"] += 1
            continue
        if img.write_u64(r_offset, value):
            stats[ps4elf.R_TYPES.get(r_type, str(r_type))] += 1
        else:
            stats["fuera de los segmentos (sin tocar)"] += 1

    eh = eh_frame_info(img, info["segments"])

    # --- Secciones: cada segmento se trocea por .eh_frame y .eh_frame_hdr.
    sections = []  # (nombre, tipo, flags, vaddr, tamaño, datos o None, índice de segmento)
    for si, s in enumerate(img.segs):
        flags = s["seg"]["flags"]
        sh_flags = SHF_ALLOC | (SHF_WRITE if flags & PF_W else 0) | (SHF_EXECINSTR if flags & PF_X else 0)
        start, filesz, memsz = s["vaddr"], len(s["buf"]), s["memsz"]
        cuts = {start, start + filesz}
        named = {}
        if eh:
            for name, a, b in ((".eh_frame", eh["eh_frame"], eh["eh_frame_end"]),
                               (".eh_frame_hdr", eh["hdr"], eh["hdr_end"])):
                if start <= a < b <= start + filesz:
                    cuts.update((a, b))
                    named[a] = name
        cuts = sorted(c for c in cuts if start <= c <= start + filesz)
        default = ".text" if flags & PF_X else (".data" if flags & PF_W else ".rodata")
        if s["seg"]["type"] == PT_SCE_RELRO:
            default = ".data.rel.ro"
        counts = collections.Counter()
        for a, b in zip(cuts, cuts[1:]):
            if a == b:
                continue
            name = named.get(a, default)
            this_flags = sh_flags & ~SHF_EXECINSTR if name.startswith(".eh_frame") else sh_flags
            counts[name] += 1
            if counts[name] > 1:
                name = f"{name}.{counts[name]}"
            sections.append((name, SHT_PROGBITS, this_flags, a, b - a, si))
        if memsz > filesz:
            sections.append((".bss" if s["seg"]["type"] == ps4elf.PT_LOAD else ".bss.relro",
                             SHT_NOBITS, sh_flags & ~SHF_EXECINSTR, start + filesz, memsz - filesz, si))
    stub_seg_index = len(img.segs)
    sections.append((".extern_stubs", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, stub_base, stub_size,
                     stub_seg_index))

    # --- Tabla de símbolos.
    shstr, strtab = bytearray(b"\0"), bytearray(b"\0")

    def add_str(table, text):
        pos = len(table)
        table.extend(text.encode("utf-8", "replace") + b"\0")
        return pos

    def section_index(vaddr):
        for i, sec in enumerate(sections):
            if sec[3] <= vaddr < sec[3] + sec[4]:
                return i + 1
        return 0

    symtab = bytearray(24)
    stub_section = len(sections)  # .extern_stubs es la última sección con datos (índice 1..n)
    for r in rows:
        stype = STT_OBJECT if r["type"] == STT_OBJECT else STT_FUNC
        label = r["name"] or f"nid_{r['nid']}"
        symtab += struct.pack("<IBBHQQ", add_str(strtab, label), (1 << 4) | stype, 0,
                              stub_section, base + r["vaddr"], STUB_SIZE)
    exports = 0
    for sym in symbols:
        parts = sym["name"].split("#")
        if sym["shndx"] == 0 or len(parts) != 3 or not sym["value"]:
            continue
        label = names.get(parts[0], f"nid_{parts[0]}")
        stype = sym["info"] & 0xF
        symtab += struct.pack("<IBBHQQ", add_str(strtab, label), (1 << 4) | (stype if stype in (1, 2) else 0), 0,
                              section_index(sym["value"]), base + sym["value"], sym["size"])
        exports += 1

    # --- Escritura: cabecera, cabeceras de programa, datos, tablas, cabeceras de sección.
    phdrs = []
    out = bytearray(64 + 56 * (len(img.segs) + 1))
    seg_file_off = []
    for s in img.segs:
        off = align(len(out), PAGE) + (s["vaddr"] % PAGE)
        out.extend(b"\0" * (off - len(out)))
        seg_file_off.append(off)
        out.extend(s["buf"])
        pf = s["seg"]["flags"] & 7
        phdrs.append((ps4elf.PT_LOAD, pf, off, base + s["vaddr"], len(s["buf"]), s["memsz"]))
    off = align(len(out), PAGE)
    out.extend(b"\0" * (off - len(out)))
    stub_off = off
    stub = (b"\xc3" + b"\xcc" * (STUB_SIZE - 1)) * max(len(rows), 1)
    out.extend(stub + b"\xcc" * (stub_size - len(stub)))
    phdrs.append((ps4elf.PT_LOAD, PF_R | PF_X, stub_off, base + stub_base, stub_size, stub_size))
    seg_file_off.append(stub_off)

    sec_headers = [b"\0" * 64]
    for name, stype, sflags, vaddr, size, si in sections:
        seg_vaddr = img.segs[si]["vaddr"] if si < len(img.segs) else stub_base
        file_off = seg_file_off[si] + (vaddr - seg_vaddr) if stype != SHT_NOBITS else 0
        sec_headers.append(struct.pack("<IIQQQQIIQQ", add_str(shstr, name), stype, sflags, base + vaddr,
                                       file_off, size, 0, 0, 16 if sflags & SHF_EXECINSTR else 8, 0))
    tail = {}
    for key, blob in (("symtab", bytes(symtab)), ("strtab", bytes(strtab))):
        off = align(len(out), 8)
        out.extend(b"\0" * (off - len(out)))
        tail[key] = (off, len(blob))
        out.extend(blob)
    strtab_index = len(sections) + 2
    sec_headers.append(struct.pack("<IIQQQQIIQQ", add_str(shstr, ".symtab"), SHT_SYMTAB, 0, 0,
                                   tail["symtab"][0], tail["symtab"][1], strtab_index, 1, 8, 24))
    sec_headers.append(struct.pack("<IIQQQQIIQQ", add_str(shstr, ".strtab"), SHT_STRTAB, 0, 0,
                                   tail["strtab"][0], tail["strtab"][1], 0, 0, 1, 0))
    shstr_name = add_str(shstr, ".shstrtab")
    off = align(len(out), 8)
    out.extend(b"\0" * (off - len(out)))
    shstr_off = len(out)
    out.extend(shstr)
    sec_headers.append(struct.pack("<IIQQQQIIQQ", shstr_name, SHT_STRTAB, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0))
    shoff = align(len(out), 8)
    out.extend(b"\0" * (shoff - len(out)))
    for h in sec_headers:
        out.extend(h)

    ident = b"\x7fELF\x02\x01\x01" + b"\0" * 9
    struct.pack_into("<16sHHIQQQIHHHHHH", out, 0, ident, 2, 0x3E, 1, base + info["entry"], 64, shoff, 0,
                     64, 56, len(phdrs), 64, len(sec_headers), len(sec_headers) - 1)
    for i, (pt, pf, poff, pv, fsz, msz) in enumerate(phdrs):
        struct.pack_into("<IIQQQQQQ", out, 64 + 56 * i, pt, pf, poff, pv, pv, fsz, msz, PAGE)

    stats_out = dict(elf_sha256=elf_sha, base=base, imports=len(rows),
                     named=sum(1 for r in rows if r["name"]), exports=exports,
                     relocs=dict(stats), fde_starts=len(eh["starts"]) if eh else 0,
                     starts=sorted({base + s for s in eh["starts"]}) if eh else [],
                     sections=[(n, base + v, sz) for n, _, _, v, sz, _ in sections],
                     original_filename=info.get("original_filename"))
    return bytes(out), rows, stats_out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("file")
    ap.add_argument("--out", required=True)
    ap.add_argument("--names")
    ap.add_argument("--base", type=lambda s: int(s, 0), default=DEFAULT_BASE)
    args = ap.parse_args(argv)
    with open(args.file, "rb") as fh:
        data = fh.read()
    names = load_names(args.names) if args.names else {}
    try:
        elf, rows, stats = convert(data, names, args.base)
    except (FlatError, ps4elf.Ps4ElfError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as fh:
        fh.write(elf)
    with open(args.out + ".imports.tsv", "w") as fh:
        fh.write("vaddr\tbiblioteca\tnid\tnombre\trelocalizaciones\n")
        for r in rows:
            fh.write(f"{args.base + r['vaddr']:#x}\t{r['library']}\t{r['nid']}\t{r['name']}\t{r['relocs']}\n")
    # El analizador de excepciones de GCC de Ghidra 12.2 no crea funciones en los FDE (en DS3 PS4
    # dejó 104.931 de 139.358 sin crear): CreateFunctions.java las crea con esta lista.
    with open(args.out + ".starts.txt", "w") as fh:
        fh.write("# inicios de función de .eh_frame_hdr (dirección de Ghidra)\n")
        fh.writelines(f"{a:#x}\n" for a in stats["starts"])
    print(f"ELF de origen:  sha256 {stats['elf_sha256']} ({stats['original_filename']})")
    print(f"salida:         {args.out} ({len(elf)} bytes, sha256 {hashlib.sha256(elf).hexdigest()})")
    print(f"base:           {stats['base']:#x}")
    print(f"imports:        {stats['imports']} ({stats['named']} con nombre), exports: {stats['exports']}")
    print(f"inicios de función en .eh_frame_hdr: {stats['fde_starts']}")
    print("relocalizaciones: " + ", ".join(f"{k} {v}" for k, v in sorted(stats["relocs"].items())))
    for name, vaddr, size in stats["sections"]:
        print(f"  sección {name:16} {vaddr:#x} +{size:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
