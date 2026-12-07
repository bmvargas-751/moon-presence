#!/usr/bin/env python3
"""Prueba de pack.py con el ELF sintético de tools/ghidra/selftest.py (sin datos del juego).

Uso: python3 -I selftest.py
"""
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pack  # noqa: E402


def check(cond, msg):
    print(("bien: " if cond else "MAL: ") + msg)
    if not cond:
        sys.exit(1)


def main():
    spec = importlib.util.spec_from_file_location("flat_selftest", os.path.join(HERE, "..", "ghidra", "selftest.py"))
    flat = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(flat)
    elf = flat.build_elf()
    elf = elf[0] if isinstance(elf, tuple) else elf
    body, stats = pack.pack(bytes(elf), {})
    head = pack.HEADER.unpack_from(body)
    nseg, nreloc, nimport, nexport, npatch, nstr = head[1:7]
    check(head[0] == pack.MAGIC and nseg == stats["segmentos"] == 2, "cabecera y segmentos")
    at = pack.HEADER.size
    segs = [pack.SEG.unpack_from(body, at + i * pack.SEG.size) for i in range(nseg)]
    check(body[segs[0][4]:segs[0][4] + 5] == bytes.fromhex("554889e55d"), "el código llega intacto")
    check(segs[-1][4] + segs[-1][2] == len(body), "los datos acaban donde acaba el archivo")
    at += nseg * pack.SEG.size
    relocs = [pack.RELOC.unpack_from(body, at + i * pack.RELOC.size) for i in range(nreloc)]
    check(sum(1 for r in relocs if r[2] == pack.NONE) == 2, "dos relocalizaciones locales")
    check(all(r[2] < nimport for r in relocs if r[2] != pack.NONE), "las demás apuntan a un import")
    read = pack.TLS_READ
    check(pack.find_patches(b"\x90" + read + b"\x90" * 3 + read, 0x100) == ([0x101, 0x10D], 0), "lecturas de fs:0")
    check(pack.find_patches(bytes.fromhex("64488b0c2500000000"), 0) == ([], 1), "avisa de otra forma de leer fs")
    print("todo bien")


if __name__ == "__main__":
    main()
