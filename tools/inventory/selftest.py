#!/usr/bin/env python3
"""Prueba de los scripts de inventario con un ELF de PS4 sintético (sin datos del juego).

Uso: python3 -I selftest.py
"""
import os
import struct
import sys
import tempfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import assets  # noqa: E402
import ps4elf  # noqa: E402
from ps4nid import nid  # noqa: E402

KNOWN_NIDS = {
    "sceKernelAllocateDirectMemory": "rTXw65xmLIA",
    "sceKernelMapDirectMemory": "L-Q3LEjIbgA",
    "__stack_chk_fail": "Ou3iL1abvng",
    "__error": "9BcDykPmo1I",
}


def build_elf(libversion=b""):
    strings = [b"", b"libc.prx", b"libkernel", b"libSceGnmDriver", b"eboot.bin",
               b"rTXw65xmLIA#A#A", b"zzzzzzzzzzz#B#B", b"expexpexpex#C#C"]
    strtab, off = b"", {}
    for s in strings:
        off[s] = len(strtab)
        strtab += s + b"\0"

    def sym(name, info, shndx, value=0):
        return struct.pack("<IBBHQQ", off[name], info, 0, shndx, value, 0)

    symtab = (b"\0" * 24 + sym(b"rTXw65xmLIA#A#A", 0x12, 0) + sym(b"zzzzzzzzzzz#B#B", 0x12, 0)
              + sym(b"expexpexpex#C#C", 0x12, 1, 0x400000))
    jmprel = b"".join(struct.pack("<QQq", 0x500000 + 8 * i, (s << 32) | 7, 0) for i, s in enumerate((1, 2, 1)))
    rela = struct.pack("<QQq", 0x500100, 8, 0x400000)
    fingerprint = bytes(range(20))

    dd = b""
    pos = {}
    for key, blob in (("str", strtab), ("sym", symtab), ("jmp", jmprel), ("rela", rela), ("fp", fingerprint)):
        pos[key] = len(dd)
        dd += blob + b"\0" * (-len(blob) % 8)

    D = ps4elf
    dyn_entries = [
        (D.DT_NEEDED, off[b"libc.prx"]),
        (D.DT_SCE_NEEDED_MODULE, (0 << 48) | (1 << 40) | (1 << 32) | off[b"libkernel"]),
        (D.DT_SCE_NEEDED_MODULE, (1 << 48) | (1 << 40) | (1 << 32) | off[b"libSceGnmDriver"]),
        (D.DT_SCE_IMPORT_LIB, (0 << 48) | (1 << 32) | off[b"libkernel"]),
        (D.DT_SCE_IMPORT_LIB, (1 << 48) | (1 << 32) | off[b"libSceGnmDriver"]),
        (D.DT_SCE_ORIGINAL_FILENAME, off[b"eboot.bin"]),
        (D.DT_SCE_FINGERPRINT, pos["fp"]),
        (D.DT_SCE_STRTAB, pos["str"]), (D.DT_SCE_STRSZ, len(strtab)),
        (D.DT_SCE_SYMTAB, pos["sym"]), (D.DT_SCE_SYMTABSZ, len(symtab)),
        (D.DT_SCE_JMPREL, pos["jmp"]), (D.DT_SCE_PLTRELSZ, len(jmprel)),
        (D.DT_SCE_RELA, pos["rela"]), (D.DT_SCE_RELASZ, len(rela)),
        (D.DT_NULL, 0),
    ]
    dyn = b"".join(struct.pack("<qQ", t, v) for t, v in dyn_entries)

    code = (bytes.fromhex("660f78c00810")              # extrq  $0x10,$0x8,%xmm0
            + bytes.fromhex("f20f79c1")                # insertq %xmm1,%xmm0
            + bytes.fromhex("6448 8b042500000000".replace(" ", ""))  # mov %fs:0x0,%rax
            + bytes.fromhex("0f05")                    # syscall
            + bytes.fromhex("c3"))                     # ret
    procparam = struct.pack("<Q4sIQ", 0x40, b"ORBI", 1, 0x04508101) + b"\0" * 0x28

    layout = {"code": 0x200, "pp": 0x300, "dyn": 0x400, "dd": 0x600}
    phdrs = [
        (ps4elf.PT_LOAD, 5, layout["code"], 0x400000, len(code), len(code)),
        (ps4elf.PT_DYNAMIC, 4, layout["dyn"], 0, len(dyn), len(dyn)),
        (ps4elf.PT_SCE_DYNLIBDATA, 4, layout["dd"], 0, len(dd), len(dd)),
        (ps4elf.PT_SCE_PROCPARAM, 4, layout["pp"], 0x480000, len(procparam), len(procparam)),
    ]
    if libversion:
        layout["lv"] = (layout["dd"] + len(dd) + 0xF) & ~0xF
        phdrs.append((ps4elf.PT_SCE_LIBVERSION, 0, layout["lv"], 0, len(libversion), 0))
    header = struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01\x09" + b"\0" * 8,
                         0xFE10, 0x3E, 1, 0x400000, 0x40, 0, 0, 64, 56, len(phdrs), 0, 0, 0)
    image = bytearray(header)
    for t, flags, offset, vaddr, filesz, memsz in phdrs:
        image += struct.pack("<IIQQQQQQ", t, flags, offset, vaddr, vaddr, filesz, memsz, 0x10)
    size = layout["lv"] + len(libversion) if libversion else layout["dd"] + len(dd)
    image += b"\0" * (size - len(image))
    for key, blob in (("code", code), ("pp", procparam), ("dyn", dyn), ("dd", dd), ("lv", libversion)):
        if not blob:
            continue
        image[layout[key]:layout[key] + len(blob)] = blob
    return bytes(image)


def build_self(elf, encrypted=False):
    """Envuelve el ELF sintético en un SELF: un segmento «por bloques» por cabecera de programa,
    salvo PT_SCE_LIBVERSION, que va pegado al final, fuera del tamaño declarado (como en la PS4)."""
    phoff = struct.unpack_from("<Q", elf, 0x20)[0]
    phnum = struct.unpack_from("<H", elf, 0x38)[0]
    phdrs = [struct.unpack_from("<IIQQQQQQ", elf, phoff + i * 56) for i in range(phnum)]
    blocked = [(i, ph) for i, ph in enumerate(phdrs) if ph[0] != ps4elf.PT_SCE_LIBVERSION]
    tail = b"".join(elf[ph[2]:ph[2] + ph[5]] for ph in phdrs if ph[0] == ps4elf.PT_SCE_LIBVERSION)
    head = elf[:phoff + phnum * 56]
    table_end = 0x20 + len(blocked) * 0x20
    data_start = (table_end + len(head) + 0xF) & ~0xF
    table, body, pos = b"", b"", data_start
    for i, ph in blocked:
        chunk = elf[ph[2]:ph[2] + ph[5]]
        flags = ps4elf.SELF_BLOCKED | 0x4 | (i << 20) | (ps4elf.SELF_ENCRYPTED if encrypted else 0)
        table += struct.pack("<QQQQ", flags, pos, len(chunk), len(chunk))
        body += chunk
        pos += len(chunk)
    header = struct.pack("<IBBBBIHHQHHI", 0x1D3D154F, 0, 1, 1, 0x12, 0x101, 0x100, 0x100,
                         data_start + len(body), len(blocked), 0x22, 0)
    blob = header + table + head
    return blob + b"\0" * (data_start - len(blob)) + body + tail


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)
    print(f"ok  {msg}")


def main():
    for name, expected in KNOWN_NIDS.items():
        check(nid(name) == expected, f"NID de {name} = {expected}")

    data = build_elf()
    info = ps4elf.parse(data)
    imports = {i["nid"]: i for i in info["imports"]}
    check(len(imports) == 2, "2 imports")
    check(imports["rTXw65xmLIA"]["library"] == "libkernel", "biblioteca del import 1 = libkernel")
    check(imports["zzzzzzzzzzz"]["module"] == "libSceGnmDriver", "módulo del import 2 = libSceGnmDriver")
    check(imports["rTXw65xmLIA"]["uses"] == 2, "import 1 usado por 2 relocalizaciones")
    check(info["exports"] == 1, "1 export")
    check(info["needed"] == ["libc.prx"], "DT_NEEDED = libc.prx")
    check(info["sdk_version"] == 0x04508101, "sdk_version leído de PROCPARAM")
    check(info["fingerprint"] == bytes(range(20)).hex(), "fingerprint")
    check(info["reloc_types"]["JUMP_SLOT"] == 3 and info["reloc_types"]["RELATIVE"] == 1, "recuento de relocalizaciones")

    rebuilt, selfinfo = ps4elf.unself(build_self(data))
    check(rebuilt == data, "SELF en claro -> ELF idéntico byte a byte")
    check(selfinfo["blocks"] == 4, "SELF: 4 segmentos con datos")
    with_lv = build_elf(libversion=b"version-data-at-the-end")
    rebuilt_lv, _ = ps4elf.unself(build_self(with_lv))
    check(rebuilt_lv == with_lv, "SELF con LIBVERSION al final -> ELF idéntico byte a byte")
    try:
        ps4elf.unself(build_self(data, encrypted=True))
        check(False, "SELF cifrado rechazado")
    except ps4elf.Ps4ElfError:
        check(True, "SELF cifrado rechazado con mensaje claro")

    with tempfile.TemporaryDirectory() as tmp:
        eboot = os.path.join(tmp, "eboot.bin")
        names = os.path.join(tmp, "names.txt")
        with open(eboot, "wb") as fh:
            fh.write(data)
        with open(names, "w") as fh:
            fh.write("sceKernelAllocateDirectMemory\n")
        out = os.path.join(tmp, "out")
        check(ps4elf.main(["--out", out, "--names", names, "--scan", eboot]) == 0, "ps4elf.py termina bien")
        with open(os.path.join(out, "eboot.bin", "imports.csv")) as fh:
            check("sceKernelAllocateDirectMemory" in fh.read(), "imports.csv resuelve el nombre")
        with open(os.path.join(out, "eboot.bin", "scan.txt")) as fh:
            scan = fh.read()
        check("SSE4a: AMD sí, Intel no): 2" in scan, "scan: 2 instrucciones SSE4a")
        check("el patrón TLS real): 1" in scan, "scan: 1 lectura TLS (mov %fs:0x0)")
        check("leídos como código): 0" in scan, "scan: 0 usos de %fs: de otro tipo")
        check("libkernel): 1" in scan, "scan: 1 syscall")

        fself = os.path.join(tmp, "fself", "eboot.bin")
        os.makedirs(os.path.dirname(fself))
        with open(fself, "wb") as fh:
            fh.write(build_self(data))
        out2 = os.path.join(tmp, "out2")
        check(ps4elf.main(["--out", out2, fself]) == 0, "ps4elf.py acepta un SELF en claro")
        with open(os.path.join(out2, "eboot.bin", "summary.txt")) as fh:
            check("sha256 del ELF:" in fh.read(), "summary.txt lleva el hash del ELF reconstruido")

        root = os.path.join(tmp, "dvdroot")
        os.makedirs(os.path.join(root, "chr"))
        payload = zlib.compress(b"BND4" + b"\0" * 60)
        dcx = (b"DCX\0" + struct.pack(">IIIII", 0x11000, 0x18, 0x24, 0x44, 0x4C)
               + b"DCS\0" + struct.pack(">II", 64, len(payload))
               + b"DCP\0DFLT" + struct.pack(">I", 0x20) + b"\x09" + b"\0" * 15
               + b"DCA\0" + struct.pack(">I", 8) + payload)
        with open(os.path.join(root, "chr", "c0000.chrbnd.dcx"), "wb") as fh:
            fh.write(dcx)
        with open(os.path.join(root, "chr", "c0000.tpf"), "wb") as fh:
            fh.write(b"TPF\0" + b"\0" * 12)
        os.symlink(os.path.join(tmp, "no-existe.dcx"), os.path.join(root, "chr", "c9999.chrbnd.dcx"))
        aout = os.path.join(tmp, "assets")
        check(assets.main(["--out", aout, root]) == 0, "assets.py termina bien")
        with open(os.path.join(aout, "assets.csv")) as fh:
            rows = fh.read()
        check("chrbnd,DFLT,64,BND4" in rows, "DCX DFLT con BND4 dentro")
        check("tpf,,,TPF" in rows, "TPF sin comprimir")
        check("chrbnd,,,enlace_roto" in rows, "enlace roto anotado sin romper el inventario")
        with open(os.path.join(aout, "assets_summary.txt")) as fh:
            check("enlaces rotos: 1" in fh.read(), "assets_summary.txt cuenta el enlace roto")

    print("\ntodo bien")
    return 0


if __name__ == "__main__":
    sys.exit(main())
