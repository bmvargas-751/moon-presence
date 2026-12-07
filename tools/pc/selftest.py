#!/usr/bin/env python3
"""Prueba de peexport.py: el desensamblado se sincroniza en cada función aunque haya basura entre ellas.

Uso: python3 -I selftest.py
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import peexport  # noqa: E402

VA = 0x140001000


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)
    print(f"ok  {msg}")


def main():
    # Función 1 (nop; ret), basura que empieza como un «mov rax, imm64» y se traga la función 2,
    # y función 2: call función 1; jmp [rax+0x88]; lea rcx, [rip+…].
    f1, junk = b"\x90\xc3", b"\x48\xb8\x11"
    start2 = len(f1) + len(junk)
    f2 = b"\xe8" + (-(start2 + 5)).to_bytes(4, "little", signed=True)
    f2 += b"\x48\xff\xa0\x88\x00\x00\x00" + b"\x48\x8d\x0d\x10\x00\x00\x00"
    code = f1 + junk + f2 + b"\xcc" * 32
    with tempfile.TemporaryDirectory() as tmp:
        got = {}
        for name, syms in (("sin", {VA}), ("con", {VA, VA + start2})):
            path = os.path.join(tmp, name)
            peexport.write_synced_elf(path, [(VA, code)], syms)
            got[name] = {va: (mn, ops) for va, mn, ops in peexport.disassemble(path, VA, VA + len(code))}
    check(VA + start2 not in got["sin"], "sin símbolo, la basura se come el inicio de la función")
    check(got["con"].get(VA + start2) == ("call", hex(VA)), "con símbolo, call leído con su destino en 0x…")
    mn, ops = got["con"][VA + start2 + 5]
    check(mn == "jmp" and peexport.MEMREG.match(ops).group(3) == "88", "salto de cola virtual reconocido")
    m = peexport.RIP_COMMENT.search(got["con"][VA + start2 + 12][1])
    check(m and int(m.group(1), 16) == VA + start2 + 19 + 0x10, "destino relativo a RIP reconocido")
    print("\ntodo bien")
    return 0


if __name__ == "__main__":
    sys.exit(main())
