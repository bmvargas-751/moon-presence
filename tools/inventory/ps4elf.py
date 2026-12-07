#!/usr/bin/env python3
"""Inventario de un ejecutable de PS4 (eboot.bin o .prx de sce_module).

Acepta un ELF ya descifrado o un SELF con los segmentos en claro (firma falsa, el formato
de los volcados de PKG); el ELF se reconstruye en memoria y no se escribe en disco.
Un SELF con segmentos cifrados se rechaza: hay que descifrarlo en la consola.

Solo lee. No copia código ni datos del juego: escribe nombres, cuentas y direcciones.

Salida en DIR_SALIDA/<archivo>/:
  summary.txt   cabecera, segmentos, módulos y bibliotecas importadas, recuentos
  imports.csv   un import por fila: módulo, biblioteca, NID, nombre (si se resolvió), usos
  scan.txt      (con --scan) instrucciones que un PC Intel no ejecuta o que dependen de la PS4

Uso:
  python3 -I ps4elf.py --out DIR_SALIDA [--names nombres.txt] [--scan] eboot.bin [otros.prx ...]

--names: lista de nombres de funciones (uno por línea) o tabla NID<TAB>nombre.
--scan:  desensambla los segmentos ejecutables con objdump (lento: minutos en el eboot).
"""
import argparse
import collections
import csv
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ps4nid import load_names  # noqa: E402

SELF_MAGIC = b"\x4f\x15\x3d\x1d"
SELF_ENCRYPTED, SELF_COMPRESSED, SELF_BLOCKED = 0x2, 0x8, 0x800

E_TYPES = {
    0xFE00: "ET_SCE_EXEC",
    0xFE01: "ET_SCE_REPLAY_EXEC",
    0xFE04: "ET_SCE_RELEXEC",
    0xFE0C: "ET_SCE_STUBLIB",
    0xFE10: "ET_SCE_DYNEXEC",
    0xFE18: "ET_SCE_DYNAMIC",
}

PT_LOAD, PT_DYNAMIC, PT_INTERP, PT_TLS = 1, 2, 3, 7
PT_SCE_DYNLIBDATA = 0x61000000
PT_SCE_PROCPARAM = 0x61000001
PT_SCE_MODULE_PARAM = 0x61000002
PT_SCE_LIBVERSION = 0x6FFFFF01
P_TYPES = {
    1: "LOAD", 2: "DYNAMIC", 3: "INTERP", 7: "TLS",
    PT_SCE_DYNLIBDATA: "SCE_DYNLIBDATA", PT_SCE_PROCPARAM: "SCE_PROCPARAM",
    PT_SCE_MODULE_PARAM: "SCE_MODULE_PARAM", 0x61000010: "SCE_RELRO",
    0x6474E550: "GNU_EH_FRAME", 0x6FFFFF00: "SCE_COMMENT", 0x6FFFFF01: "SCE_LIBVERSION",
}

DT_NULL, DT_NEEDED = 0, 1
DT_SCE_FINGERPRINT = 0x61000007
DT_SCE_ORIGINAL_FILENAME = 0x61000009
DT_SCE_MODULE_INFO = 0x6100000D
DT_SCE_NEEDED_MODULE = 0x6100000F
DT_SCE_EXPORT_LIB = 0x61000013
DT_SCE_IMPORT_LIB = 0x61000015
DT_SCE_JMPREL = 0x61000029
DT_SCE_PLTRELSZ = 0x6100002D
DT_SCE_RELA = 0x6100002F
DT_SCE_RELASZ = 0x61000031
DT_SCE_STRTAB = 0x61000035
DT_SCE_STRSZ = 0x61000037
DT_SCE_SYMTAB = 0x61000039
DT_SCE_SYMTABSZ = 0x6100003F

R_TYPES = {1: "R_X86_64_64", 6: "GLOB_DAT", 7: "JUMP_SLOT", 8: "RELATIVE",
           16: "DTPMOD64", 17: "DTPOFF64", 18: "TPOFF64"}
SYM_TYPES = {0: "NOTYPE", 1: "OBJECT", 2: "FUNC", 6: "TLS"}
SYM_BINDS = {0: "LOCAL", 1: "GLOBAL", 2: "WEAK"}

ID_ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-"

# sha256 de ELF descifrados conocidos (hashes públicos, sin datos del juego).
KNOWN_ELFS = {
    "941f887a562aae054fac35af8cc8f27cf075f3d4cc2e029fb5ae2a663aaa5ae7":
        "Bloodborne 1.09 (CUSA00900): el ELF que piden bbhost y los ports actuales",
}


class Ps4ElfError(Exception):
    pass


def decode_id(text):
    value = 0
    for ch in text:
        pos = ID_ALPHABET.find(ch)
        if pos < 0:
            raise ValueError(f"id no válido: {text!r}")
        value = value * 64 + pos
    return value


def cstr(blob, offset):
    if offset >= len(blob):
        return f"<fuera de strtab:{offset:#x}>"
    end = blob.find(b"\0", offset)
    if end < 0:
        end = len(blob)
    return blob[offset:end].decode("ascii", errors="replace")


def unself(data):
    """Reconstruye el ELF de un SELF con segmentos en claro.

    Tras la cabecera SELF (0x20 bytes) va la tabla de segmentos (0x20 bytes cada uno) y
    después el ELF embebido con sus cabeceras de programa. Cada segmento «por bloques»
    lleva los datos de la cabecera de programa cuyo índice está en flags[20:32].
    Los datos de PT_SCE_LIBVERSION no van en la tabla: van pegados al final del archivo,
    después del tamaño que declara la cabecera SELF.
    """
    if len(data) < 0x20 or data[:4] != SELF_MAGIC:
        raise Ps4ElfError("no es un SELF")
    declared = struct.unpack_from("<Q", data, 0x10)[0]
    nseg = struct.unpack_from("<H", data, 0x18)[0]
    eoff = 0x20 + nseg * 0x20
    if data[eoff:eoff + 4] != b"\x7fELF":
        raise Ps4ElfError("SELF sin ELF embebido legible")
    e_phoff = struct.unpack_from("<Q", data, eoff + 0x20)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, eoff + 0x36)
    phdrs = [struct.unpack_from("<IIQQQQQQ", data, eoff + e_phoff + i * e_phentsize)
             for i in range(e_phnum)]
    head_len = e_phoff + e_phnum * e_phentsize

    blocks = []
    for i in range(nseg):
        flags, off, csz, _ = struct.unpack_from("<QQQQ", data, 0x20 + i * 0x20)
        if not flags & SELF_BLOCKED:
            continue
        sid = (flags >> 20) & 0xFFF
        if sid >= e_phnum:
            raise Ps4ElfError(f"segmento SELF {i} apunta a una cabecera de programa inexistente ({sid})")
        if flags & SELF_ENCRYPTED:
            raise Ps4ElfError("SELF con segmentos cifrados: hace falta descifrarlo en la consola")
        chunk = data[off:off + csz]
        if flags & SELF_COMPRESSED:
            chunk = zlib.decompress(chunk)
        blocks.append((phdrs[sid], chunk))

    tail = data[declared:] if declared <= len(data) else b""
    if tail:
        covered = {id(ph) for ph, _ in blocks}
        for ph in phdrs:
            if ph[0] == PT_SCE_LIBVERSION and id(ph) not in covered and ph[5] == len(tail):
                blocks.append((ph, tail))
                break

    size = max([head_len] + [ph[2] + ph[5] for ph, _ in blocks])
    image = bytearray(size)
    image[:head_len] = data[eoff:eoff + head_len]
    for ph, chunk in blocks:
        n = min(len(chunk), ph[5])
        image[ph[2]:ph[2] + n] = chunk[:n]
    return bytes(image), dict(segments=nseg, blocks=len(blocks))


def parse(data):
    """Devuelve un dict con todo lo que se puede leer del ELF sin ejecutarlo."""
    if data[:4] == SELF_MAGIC:
        raise Ps4ElfError("es un SELF: pásalo antes por unself()")
    if data[:4] != b"\x7fELF":
        raise Ps4ElfError(f"no es un ELF (magic {data[:4].hex()})")
    if data[4] != 2 or data[5] != 1:
        raise Ps4ElfError("no es ELF64 little-endian")

    (_, e_type, e_machine, _, e_entry, e_phoff, _, _, _, e_phentsize, e_phnum,
     _, _, _) = struct.unpack_from("<16sHHIQQQIHHHHHH", data, 0)
    if e_phentsize != 56:
        raise Ps4ElfError(f"tamaño de cabecera de programa inesperado: {e_phentsize}")

    segments = []
    for i in range(e_phnum):
        p_type, p_flags, p_offset, p_vaddr, _, p_filesz, p_memsz, p_align = struct.unpack_from(
            "<IIQQQQQQ", data, e_phoff + i * e_phentsize)
        segments.append(dict(type=p_type, flags=p_flags, offset=p_offset, vaddr=p_vaddr,
                             filesz=p_filesz, memsz=p_memsz, align=p_align))

    info = dict(e_type=e_type, e_machine=e_machine, entry=e_entry, segments=segments,
                needed=[], modules={}, libraries={}, exports_libs={}, imports=[],
                exports=0, reloc_types=collections.Counter(), fingerprint=None,
                original_filename=None, module_info=None, sdk_version=None)

    def seg(kind):
        return next((s for s in segments if s["type"] == kind), None)

    pp = seg(PT_SCE_PROCPARAM)
    if pp and pp["filesz"] >= 0x18:
        size, magic, _, sdk = struct.unpack_from("<Q4sIQ", data, pp["offset"])
        if magic == b"ORBI":
            info["sdk_version"] = sdk

    dyn_seg, dyndata_seg = seg(PT_DYNAMIC), seg(PT_SCE_DYNLIBDATA)
    if not dyn_seg or not dyndata_seg:
        info["warning"] = "sin PT_DYNAMIC o PT_SCE_DYNLIBDATA: no se pueden listar imports"
        return info

    dyn = data[dyn_seg["offset"]:dyn_seg["offset"] + dyn_seg["filesz"]]
    dd = data[dyndata_seg["offset"]:dyndata_seg["offset"] + dyndata_seg["filesz"]]

    entries = []
    for off in range(0, len(dyn) - 15, 16):
        tag, val = struct.unpack_from("<qQ", dyn, off)
        if tag == DT_NULL:
            break
        entries.append((tag, val))
    first = {}
    for tag, val in entries:
        first.setdefault(tag, val)

    for key in (DT_SCE_STRTAB, DT_SCE_STRSZ, DT_SCE_SYMTAB, DT_SCE_SYMTABSZ):
        if key not in first:
            raise Ps4ElfError(f"falta la etiqueta dinámica {key:#x}")
    strtab = dd[first[DT_SCE_STRTAB]:first[DT_SCE_STRTAB] + first[DT_SCE_STRSZ]]

    for tag, val in entries:
        name = cstr(strtab, val & 0xFFFFFFFF)
        if tag == DT_NEEDED:
            info["needed"].append(name)
        elif tag in (DT_SCE_NEEDED_MODULE, DT_SCE_MODULE_INFO):
            mod = dict(name=name, major=(val >> 40) & 0xFF, minor=(val >> 32) & 0xFF,
                       id=(val >> 48) & 0xFFFF)
            if tag == DT_SCE_MODULE_INFO:
                info["module_info"] = mod
            else:
                info["modules"][mod["id"]] = mod
        elif tag in (DT_SCE_IMPORT_LIB, DT_SCE_EXPORT_LIB):
            lib = dict(name=name, version=(val >> 32) & 0xFFFF, id=(val >> 48) & 0xFFFF)
            target = info["libraries"] if tag == DT_SCE_IMPORT_LIB else info["exports_libs"]
            target[lib["id"]] = lib
        elif tag == DT_SCE_ORIGINAL_FILENAME:
            info["original_filename"] = name
        elif tag == DT_SCE_FINGERPRINT:
            info["fingerprint"] = dd[val:val + 20].hex()

    symtab = dd[first[DT_SCE_SYMTAB]:first[DT_SCE_SYMTAB] + first[DT_SCE_SYMTABSZ]]
    symbols = []
    for off in range(0, len(symtab) - 23, 24):
        st_name, st_info, _, st_shndx, st_value, _ = struct.unpack_from("<IBBHQQ", symtab, off)
        symbols.append(dict(name=cstr(strtab, st_name), info=st_info, shndx=st_shndx,
                            value=st_value, uses=0))

    def relocs(tab_tag, size_tag):
        if tab_tag not in first or size_tag not in first:
            return
        blob = dd[first[tab_tag]:first[tab_tag] + first[size_tag]]
        for off in range(0, len(blob) - 23, 24):
            r_offset, r_info, _ = struct.unpack_from("<QQq", blob, off)
            yield r_offset, r_info >> 32, r_info & 0xFFFFFFFF

    for tab_tag, size_tag in ((DT_SCE_JMPREL, DT_SCE_PLTRELSZ), (DT_SCE_RELA, DT_SCE_RELASZ)):
        for _, sym_index, r_type in relocs(tab_tag, size_tag):
            info["reloc_types"][R_TYPES.get(r_type, f"tipo_{r_type}")] += 1
            if sym_index and sym_index < len(symbols):
                symbols[sym_index]["uses"] += 1

    for sym in symbols:
        parts = sym["name"].split("#")
        if len(parts) != 3:
            continue
        if sym["shndx"] != 0:
            info["exports"] += 1
            continue
        nid, lib_code, mod_code = parts
        try:
            lib_id, mod_id = decode_id(lib_code), decode_id(mod_code)
        except ValueError:
            lib_id = mod_id = -1
        lib = info["libraries"].get(lib_id, {}).get("name", f"lib#{lib_code}")
        mod = info["modules"].get(mod_id, {}).get("name", f"mod#{mod_code}")
        info["imports"].append(dict(nid=nid, library=lib, module=mod,
                                    type=SYM_TYPES.get(sym["info"] & 0xF, str(sym["info"] & 0xF)),
                                    bind=SYM_BINDS.get(sym["info"] >> 4, str(sym["info"] >> 4)),
                                    uses=sym["uses"]))
    return info


SCAN_RULES = (
    # (clave, descripción, predicado sobre (mnemónico, operandos))
    ("sse4a", "EXTRQ/INSERTQ (SSE4a: AMD sí, Intel no)",
     lambda m, ops: m in ("extrq", "insertq")),
    ("tls", "mov %fs:0x0,reg (lectura del puntero de hilo: el patrón TLS real)",
     lambda m, ops: m == "mov" and ops.startswith("%fs:0x0,")),
    ("fs_other", "otros usos de %fs: (casi siempre datos leídos como código)",
     lambda m, ops: "%fs:" in ops and not (m == "mov" and ops.startswith("%fs:0x0,"))),
    ("syscall", "syscall directo (debería ir por libkernel)", lambda m, ops: m == "syscall"),
    ("rdtsc", "rdtsc/rdtscp (temporización por ciclos)", lambda m, ops: m in ("rdtsc", "rdtscp")),
)


def scan(data, segments, workdir, keep=20):
    """Desensamblado lineal con objdump de los LOAD ejecutables. Es una estimación:
    los datos mezclados con código pueden dar falsos positivos; Ghidra da la lista exacta."""
    counts = collections.Counter()
    hits = collections.defaultdict(list)
    total = 0
    for s in segments:
        if s["type"] != PT_LOAD or not (s["flags"] & 1) or not s["filesz"]:
            continue
        with tempfile.NamedTemporaryFile(dir=workdir, suffix=".bin", delete=False) as tmp:
            tmp.write(data[s["offset"]:s["offset"] + s["filesz"]])
            raw = tmp.name
        try:
            proc = subprocess.Popen(
                ["objdump", "-D", "-b", "binary", "-m", "i386:x86-64", "--no-show-raw-insn",
                 f"--adjust-vma={s['vaddr']:#x}", raw],
                stdout=subprocess.PIPE, text=True, errors="replace")
            for line in proc.stdout:
                addr, sep, rest = line.partition(":\t")
                if not sep:
                    continue
                total += 1
                fields = rest.split(None, 1)
                if not fields:
                    continue
                mnem, ops = fields[0], (fields[1] if len(fields) > 1 else "")
                for key, _, pred in SCAN_RULES:
                    if pred(mnem, ops):
                        counts[key] += 1
                        if len(hits[key]) < keep:
                            hits[key].append(f"{addr.strip()}  {rest.strip()}")
            if proc.wait() != 0:
                raise Ps4ElfError("objdump falló")
        finally:
            os.unlink(raw)
    return total, counts, hits


def flags_str(f):
    return ("R" if f & 4 else "-") + ("W" if f & 2 else "-") + ("X" if f & 1 else "-")


def write_report(path, data, info, outdir, names, scan_result, container=None):
    """data: los bytes del archivo tal cual; container: (elf, datos_self) si era un SELF."""
    os.makedirs(outdir, exist_ok=True)
    for imp in info["imports"]:
        imp["name"] = names.get(imp["nid"], "")

    with open(os.path.join(outdir, "imports.csv"), "w", newline="", encoding="utf-8") as fh:
        w = csv.writer(fh)
        w.writerow(["module", "library", "nid", "name", "type", "bind", "uses"])
        for imp in sorted(info["imports"], key=lambda i: (i["module"], i["library"], i["name"] or "~", i["nid"])):
            w.writerow([imp["module"], imp["library"], imp["nid"], imp["name"],
                        imp["type"], imp["bind"], imp["uses"]])

    by_lib = collections.OrderedDict()
    for imp in info["imports"]:
        key = (imp["module"], imp["library"])
        total, resolved, funcs = by_lib.get(key, (0, 0, 0))
        by_lib[key] = (total + 1, resolved + bool(imp["name"]), funcs + (imp["type"] == "FUNC"))

    out = []
    out.append(f"archivo:            {os.path.basename(path)}")
    out.append(f"sha256:             {hashlib.sha256(data).hexdigest()}")
    out.append(f"tamaño:             {len(data)} bytes")
    if container:
        elf, selfinfo = container
        out.append(f"contenedor:         SELF en claro ({selfinfo['blocks']} de {selfinfo['segments']} "
                   f"segmentos con datos)")
        elf_hash = hashlib.sha256(elf).hexdigest()
        out.append(f"sha256 del ELF:     {elf_hash} ({len(elf)} bytes, reconstruido)")
        out.append(f"identificado:       {KNOWN_ELFS.get(elf_hash, 'no está en la lista de hashes conocidos')}")
    out.append(f"tipo:               {E_TYPES.get(info['e_type'], hex(info['e_type']))}")
    out.append(f"entrada:            {info['entry']:#x}")
    if info["original_filename"]:
        out.append(f"nombre original:    {info['original_filename']}")
    if info["fingerprint"]:
        out.append(f"fingerprint:        {info['fingerprint']}")
    if info["sdk_version"] is not None:
        out.append(f"sdk_version:        {info['sdk_version']:#010x}")
    if info["module_info"]:
        mi = info["module_info"]
        out.append(f"módulo propio:      {mi['name']} v{mi['major']}.{mi['minor']}")
    if info.get("warning"):
        out.append(f"AVISO:              {info['warning']}")

    out.append("\n== Segmentos")
    out.append(f"{'tipo':<18}{'perm':<6}{'vaddr':>14}{'memsz':>14}{'filesz':>14}")
    for s in info["segments"]:
        out.append(f"{P_TYPES.get(s['type'], hex(s['type'])):<18}{flags_str(s['flags']):<6}"
                   f"{s['vaddr']:>#14x}{s['memsz']:>#14x}{s['filesz']:>#14x}")

    out.append("\n== Módulos que pide (DT_NEEDED: los .prx; resto: módulos del sistema)")
    for n in info["needed"]:
        out.append(f"  archivo  {n}")
    for m in sorted(info["modules"].values(), key=lambda m: m["id"]):
        out.append(f"  módulo   {m['name']} v{m['major']}.{m['minor']}")

    total_imports = len(info["imports"])
    total_resolved = sum(1 for i in info["imports"] if i["name"])
    out.append(f"\n== Imports por biblioteca ({total_imports} en total, {total_resolved} con nombre)")
    out.append(f"{'módulo':<28}{'biblioteca':<34}{'imports':>8}{'func':>6}{'nombre':>8}")
    for (mod, lib), (total, resolved, funcs) in sorted(by_lib.items(), key=lambda kv: -kv[1][0]):
        out.append(f"{mod:<28}{lib:<34}{total:>8}{funcs:>6}{resolved:>8}")
    out.append(f"\nexports propios: {info['exports']}")

    out.append("\n== Relocalizaciones")
    for name, n in info["reloc_types"].most_common():
        out.append(f"  {name:<14}{n:>10}")

    with open(os.path.join(outdir, "summary.txt"), "w", encoding="utf-8") as fh:
        fh.write("\n".join(out) + "\n")

    if scan_result:
        total, counts, hits = scan_result
        lines = [f"instrucciones desensambladas (lineal, estimación): {total}",
                 "Ojo: en la PS4 el segmento ejecutable también lleva los datos de solo lectura.",
                 "El desensamblado lineal los lee como código: estas cifras son cotas superiores.",
                 "La cuenta exacta sale del análisis por funciones (Ghidra, fase 2).", ""]
        for key, desc, _ in SCAN_RULES:
            lines.append(f"== {desc}: {counts.get(key, 0)}")
            lines.extend(f"  {h}" for h in hits.get(key, []))
            if counts.get(key, 0) > len(hits.get(key, [])):
                lines.append(f"  ... ({counts[key] - len(hits[key])} más)")
            lines.append("")
        with open(os.path.join(outdir, "scan.txt"), "w", encoding="utf-8") as fh:
            fh.write("\n".join(lines))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+")
    ap.add_argument("--out", required=True)
    ap.add_argument("--names")
    ap.add_argument("--scan", action="store_true")
    args = ap.parse_args(argv)

    names = load_names(args.names) if args.names else {}
    status = 0
    for path in args.files:
        with open(path, "rb") as fh:
            data = fh.read()
        outdir = os.path.join(args.out, os.path.basename(path))
        container = None
        try:
            elf = data
            if data[:4] == SELF_MAGIC:
                elf, selfinfo = unself(data)
                container = (elf, selfinfo)
            info = parse(elf)
        except Ps4ElfError as exc:
            print(f"{path}: {exc}", file=sys.stderr)
            status = 1
            continue
        os.makedirs(outdir, exist_ok=True)
        scan_result = scan(elf, info["segments"], outdir) if args.scan else None
        write_report(path, data, info, outdir, names, scan_result, container)
        resolved = sum(1 for i in info["imports"] if i["name"])
        print(f"{path}: {len(info['imports'])} imports ({resolved} con nombre) -> {outdir}")
    return status


if __name__ == "__main__":
    sys.exit(main())
