#!/usr/bin/env python3
"""NIDs de PS4: el nombre de cada función importada está guardado como un hash.

NID = base64(primeros 8 bytes de SHA1(nombre + sufijo), invertidos), alfabeto '+-'.
Con una lista de nombres candidatos se calcula su NID y se resuelven los imports.

Uso:
  python3 -I ps4nid.py sceKernelAllocateDirectMemory      -> imprime el NID
  python3 -I ps4nid.py --list names.txt > nid_db.tsv      -> NID<TAB>nombre
"""
import base64
import hashlib
import struct
import sys

NID_SUFFIX = bytes.fromhex("518D64A635DED8C1E6B039B1C3E55230")


def nid(name: str) -> str:
    digest = hashlib.sha1(name.encode() + NID_SUFFIX).digest()
    value = struct.unpack("<Q", digest[:8])[0]
    return base64.b64encode(struct.pack(">Q", value), b"+-").rstrip(b"=").decode()


def load_names(path: str) -> dict:
    """Lee un archivo de nombres (uno por línea, '#' comenta) y devuelve {nid: nombre}."""
    table = {}
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            name = line.strip()
            if not name or name.startswith("#"):
                continue
            # Acepta también tablas «NID<TAB>nombre» ya generadas.
            if "\t" in name:
                left, right = name.split("\t", 1)
                if len(left) == 11:
                    table[left] = right
                    continue
            table[nid(name)] = name
    return table


def main(argv):
    if len(argv) >= 2 and argv[0] == "--list":
        for key, name in sorted(load_names(argv[1]).items(), key=lambda kv: kv[1]):
            print(f"{key}\t{name}")
        return 0
    if not argv:
        print(__doc__)
        return 1
    for name in argv:
        print(f"{nid(name)}\t{name}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
