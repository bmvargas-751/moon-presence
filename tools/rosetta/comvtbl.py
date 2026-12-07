#!/usr/bin/env python3
"""Orden de los métodos de las interfaces COM (D3D11, DXGI) a partir de los IDL públicos.

Una llamada COM en x64 es `call [vtable + 8 * n]`: con el orden de los métodos, cada
desplazamiento se convierte en un nombre (0x60 en ID3D11DeviceContext = DrawIndexed).
Lee los .idl (por ejemplo los de Wine: d3d11.idl, dxgi.idl, unknwn.idl), resuelve la
herencia (IUnknown -> ID3D11DeviceChild -> ...) y escribe interfaz, índice, desplazamiento
y método. Solo nombres de la API, nada del juego.

Uso:
  python3 -I comvtbl.py --out com_vtables.tsv unknwn.idl d3dcommon.idl dxgi.idl d3d11.idl
"""
import argparse
import re
import sys

INTERFACE = re.compile(r"\binterface\s+(\w+)\s*:\s*(\w+)\s*\{", re.S)
METHOD = re.compile(r"(\w+)\s*\(")


def strip(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    return text


def body_at(text, start):
    """Texto entre la llave que abre en `start - 1` y su pareja."""
    depth, i = 1, start
    while depth and i < len(text):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
        i += 1
    return text[start:i - 1]


def count_params(args):
    """Parámetros de una declaración: comas de primer nivel; «void» o nada = 0."""
    args = args.strip()
    if not args or args == "void":
        return 0
    depth, n = 0, 1
    for ch in args:
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            n += 1
    return n


def parse(texts):
    """{interfaz: (padre, [(método, nº de parámetros sin this) en orden])}."""
    out = {"IUnknown": (None, [("QueryInterface", 2), ("AddRef", 0), ("Release", 0)])}
    for text in texts:
        text = strip(text)
        for m in INTERFACE.finditer(text):
            name, parent = m.group(1), m.group(2)
            body = re.sub(r"\[[^\]]*\]", " ", body_at(text, m.end()))
            methods = []
            for stmt in body.split(";"):
                mm = METHOD.search(stmt)
                if mm:
                    close = stmt.rfind(")")
                    methods.append((mm.group(1), count_params(stmt[mm.end():close])))
            out[name] = (parent, methods)
    return out


def flatten(table):
    """{interfaz: [todos los métodos, heredados primero]}."""
    result = {}

    def walk(name, seen=()):
        if name in result:
            return result[name]
        if name in seen or name not in table:
            raise ValueError(f"interfaz desconocida o herencia circular: {name}")
        parent, own = table[name]
        result[name] = (walk(parent, seen + (name,)) if parent else []) + own
        return result[name]

    for name in table:
        walk(name)
    return result


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("idl", nargs="+")
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)
    texts = []
    for path in args.idl:
        with open(path, encoding="utf-8", errors="replace") as fh:
            texts.append(fh.read())
    flat = flatten(parse(texts))
    with open(args.out, "w") as fh:
        fh.write("interfaz\tindice\tdesplazamiento\tmetodo\tparametros\n")
        for name in sorted(flat):
            for i, (method, nparams) in enumerate(flat[name]):
                fh.write(f"{name}\t{i}\t{8 * i:#x}\t{method}\t{nparams}\n")
    print(f"{len(flat)} interfaces -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
