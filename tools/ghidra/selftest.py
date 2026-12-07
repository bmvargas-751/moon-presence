#!/usr/bin/env python3
"""Prueba de ps4flat.py con un ELF de PS4 sintético (sin datos del juego).

El ELF lleva código, .eh_frame con un FDE, .eh_frame_hdr con su tabla, una vtable con dos
RELATIVE, una GOT con dos JUMP_SLOT y un R_X86_64_64 contra un import. Se comprueba el
resultado leyéndolo a mano y con readelf.

Uso: python3 -I selftest.py
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "inventory"))
import ps4elf  # noqa: E402
import ps4flat  # noqa: E402

BASE = 0x8_0000_0000
CODE_VA, DATA_VA = 0x0, 0x10000


def build_elf():
    # --- Segmento R-X: código, .eh_frame (CIE + FDE + terminador) y .eh_frame_hdr.
    code = bytes.fromhex("55 4889e5 5d c3".replace(" ", "")) + b"\xcc" * (0x40 - 6)
    cie_body = b"\0\0\0\0" + b"\x01" + b"zR\0" + b"\x01" + b"\x78" + b"\x10" + b"\x01\x1b" + b"\0" * 3
    cie = struct.pack("<I", len(cie_body)) + cie_body
    eh_frame_va = CODE_VA + len(code)
    fde_va = eh_frame_va + len(cie)
    # FDE: CIE pointer (distancia hacia atrás), pc_begin pcrel sdata4, pc_range, aug len 0.
    pc_begin_field = fde_va + 8
    fde_body = (struct.pack("<I", fde_va + 4 - eh_frame_va)
                + struct.pack("<i", CODE_VA - pc_begin_field) + struct.pack("<I", 6) + b"\0" + b"\0" * 3)
    fde = struct.pack("<I", len(fde_body)) + fde_body
    eh_frame = cie + fde + b"\0\0\0\0"
    hdr_va = eh_frame_va + len(eh_frame)
    hdr = bytes([1, 0x1B, 0x03, 0x3B]) + struct.pack("<i", eh_frame_va - (hdr_va + 4)) + struct.pack("<I", 1)
    hdr += struct.pack("<ii", CODE_VA - hdr_va, fde_va - hdr_va)
    rx = code + eh_frame + hdr

    # --- Segmento RW: vtable (2 RELATIVE), GOT (2 JUMP_SLOT), un puntero (R_X86_64_64 + 8).
    rw = b"\0" * 0x28
    vtable, got, ptr = DATA_VA, DATA_VA + 0x10, DATA_VA + 0x20

    strings = [b"", b"libkernel", b"libSceGnmDriver", b"rTXw65xmLIA#A#A", b"zzzzzzzzzzz#B#B"]
    strtab, off = b"", {}
    for s in strings:
        off[s] = len(strtab)
        strtab += s + b"\0"
    symtab = (b"\0" * 24 + struct.pack("<IBBHQQ", off[b"rTXw65xmLIA#A#A"], 0x12, 0, 0, 0, 0)
              + struct.pack("<IBBHQQ", off[b"zzzzzzzzzzz#B#B"], 0x12, 0, 0, 0, 0))
    jmprel = struct.pack("<QQq", got, (1 << 32) | 7, 0) + struct.pack("<QQq", got + 8, (2 << 32) | 7, 0)
    rela = (struct.pack("<QQq", vtable, 8, 0x0) + struct.pack("<QQq", vtable + 8, 8, 0x30)
            + struct.pack("<QQq", ptr, (1 << 32) | 1, 8))
    dd, pos = b"", {}
    for key, blob in (("str", strtab), ("sym", symtab), ("jmp", jmprel), ("rela", rela)):
        pos[key] = len(dd)
        dd += blob + b"\0" * (-len(blob) % 8)
    D = ps4elf
    dyn = b"".join(struct.pack("<qQ", t, v) for t, v in [
        (D.DT_SCE_IMPORT_LIB, (0 << 48) | (1 << 32) | off[b"libkernel"]),
        (D.DT_SCE_IMPORT_LIB, (1 << 48) | (1 << 32) | off[b"libSceGnmDriver"]),
        (D.DT_SCE_STRTAB, pos["str"]), (D.DT_SCE_STRSZ, len(strtab)),
        (D.DT_SCE_SYMTAB, pos["sym"]), (D.DT_SCE_SYMTABSZ, len(symtab)),
        (D.DT_SCE_JMPREL, pos["jmp"]), (D.DT_SCE_PLTRELSZ, len(jmprel)),
        (D.DT_SCE_RELA, pos["rela"]), (D.DT_SCE_RELASZ, len(rela)), (D.DT_NULL, 0)])

    layout = {"rx": 0x1000, "rw": 0x2000, "dyn": 0x3000, "dd": 0x3400}
    phdrs = [
        (ps4elf.PT_LOAD, 5, layout["rx"], CODE_VA, len(rx), len(rx)),
        (ps4elf.PT_LOAD, 6, layout["rw"], DATA_VA, len(rw), 0x100),
        (ps4elf.PT_DYNAMIC, 4, layout["dyn"], 0, len(dyn), len(dyn)),
        (ps4elf.PT_SCE_DYNLIBDATA, 4, layout["dd"], 0, len(dd), 0),
        (ps4flat.PT_GNU_EH_FRAME, 4, layout["rx"] + hdr_va, hdr_va, len(hdr), len(hdr)),
    ]
    header = struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01\x09" + b"\0" * 8,
                         0xFE10, 0x3E, 1, CODE_VA, 0x40, 0, 0, 64, 56, len(phdrs), 0, 0, 0)
    image = bytearray(header)
    for t, flags, offset, vaddr, filesz, memsz in phdrs:
        image += struct.pack("<IIQQQQQQ", t, flags, offset, vaddr, vaddr, filesz, memsz, 0x10)
    image += b"\0" * (layout["dd"] + len(dd) - len(image))
    for key, blob in (("rx", rx), ("rw", rw), ("dyn", dyn), ("dd", dd)):
        image[layout[key]:layout[key] + len(blob)] = blob
    return bytes(image), dict(vtable=vtable, got=got, ptr=ptr, hdr=hdr_va, eh_frame=eh_frame_va)


def sections_of(elf):
    shoff = struct.unpack_from("<Q", elf, 0x28)[0]
    shnum, shstrndx = struct.unpack_from("<HH", elf, 0x3C)
    heads = [struct.unpack_from("<IIQQQQIIQQ", elf, shoff + 64 * i) for i in range(shnum)]
    names_off = heads[shstrndx][4]
    secs = {}
    for h in heads[1:]:
        secs[ps4elf.cstr(elf, names_off + h[0])] = dict(type=h[1], addr=h[3], offset=h[4], size=h[5], link=h[6])
    return secs


def read_va(elf, secs, va, size):
    for s in secs.values():
        if s["addr"] and s["type"] == ps4flat.SHT_PROGBITS and s["addr"] <= va < s["addr"] + s["size"]:
            off = s["offset"] + va - s["addr"]
            return elf[off:off + size]
    raise AssertionError(f"{va:#x} fuera de las secciones")


def symbols_of(elf, secs):
    st, sstr = secs[".symtab"], secs[".strtab"]
    out = {}
    for off in range(st["offset"] + 24, st["offset"] + st["size"], 24):
        name, info, _, shndx, value, size = struct.unpack_from("<IBBHQQ", elf, off)
        out[ps4elf.cstr(elf, sstr["offset"] + name)] = value
    return out


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)
    print(f"ok  {msg}")


def main():
    data, where = build_elf()
    names = {"rTXw65xmLIA": "sceKernelAllocateDirectMemory"}
    elf, rows, stats = ps4flat.convert(data, names, BASE)
    secs = sections_of(elf)
    q = lambda va: struct.unpack("<Q", read_va(elf, secs, BASE + va, 8))[0]  # noqa: E731

    check(elf[:4] == b"\x7fELF" and struct.unpack_from("<H", elf, 16)[0] == 2, "salida: ELF ET_EXEC")
    check(struct.unpack_from("<H", elf, 18)[0] == 0x3E, "salida: x86-64")
    check(len(rows) == 2 and stats["named"] == 1, "2 imports, 1 con nombre")
    check(q(where["vtable"]) == BASE + 0x0 and q(where["vtable"] + 8) == BASE + 0x30,
          "vtable: los 2 RELATIVE aplicados (BASE + addend)")
    stub1, stub2 = BASE + rows[0]["vaddr"], BASE + rows[1]["vaddr"]
    check(q(where["got"]) == stub1 and q(where["got"] + 8) == stub2, "GOT: cada JUMP_SLOT apunta a su hueco")
    check(q(where["ptr"]) == stub1 + 8, "R_X86_64_64 contra un import: hueco + addend")
    check(read_va(elf, secs, stub1, 1) == b"\xc3", "el hueco del import es un ret")
    check(stats["relocs"] == {"RELATIVE": 2, "JUMP_SLOT": 2, "R_X86_64_64": 1}, "recuento de relocalizaciones")
    syms = symbols_of(elf, secs)
    check(syms.get("sceKernelAllocateDirectMemory") == stub1, "símbolo del import con nombre en su hueco")
    check(syms.get("nid_zzzzzzzzzzz") == stub2, "import sin nombre: nid_<NID>")
    check(secs[".eh_frame_hdr"]["addr"] == BASE + where["hdr"], ".eh_frame_hdr en su sitio")
    check(secs[".eh_frame"]["addr"] == BASE + where["eh_frame"], ".eh_frame en su sitio (sacado de la cabecera)")
    check(secs[".eh_frame"]["addr"] + secs[".eh_frame"]["size"] == secs[".eh_frame_hdr"]["addr"],
          ".eh_frame acaba en su terminador")
    check(stats["fde_starts"] == 1, "1 inicio de función en la tabla de .eh_frame_hdr")
    check(stats["starts"] == [BASE + CODE_VA], "lista de inicios para CreateFunctions.java (con BASE)")
    check(secs[".bss"]["size"] == 0x100 - 0x28, ".bss = memsz - filesz del segmento RW")
    check(struct.unpack_from("<Q", elf, 0x18)[0] == BASE + CODE_VA, "entrada = BASE + entrada original")

    readelf = shutil.which("readelf")
    if readelf:
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "flat.elf")
            with open(path, "wb") as fh:
                fh.write(elf)
            res = subprocess.run([readelf, "-h", "-l", "-S", "-s", "-W", path], capture_output=True, text=True)
            check(res.returncode == 0 and "Warning" not in res.stderr and "Error" not in res.stderr,
                  "readelf lee la salida sin avisos")
            check("sceKernelAllocateDirectMemory" in res.stdout, "readelf ve el nombre del import")
            out = os.path.join(tmp, "cli.elf")
            check(ps4flat.main(["--out", out, os.path.join(tmp, "flat.elf")]) == 1,
                  "un ELF que no es de PS4 se rechaza con error")
    else:
        print("aviso: sin readelf, se omite esa comprobación")
    print("todo bien")


if __name__ == "__main__":
    main()
