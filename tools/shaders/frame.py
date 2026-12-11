#!/usr/bin/env python3
"""Los dibujos de un volcado del host, con el nombre de cada shader (#83).

Uso: python3 -I tools/shaders/frame.py VOLCADO [--grep TEXTO] [--all]
  VOLCADO: un frame.txt (--dump-at, --dump-on) o la carpeta de una marca (out-test/marks/HHMMSS)
  Sin --all, una línea por (PS, destino, mezcla): primera línea del volcado, cuántos dibujos, destino y nombre.
  --all: cada dibujo, con su línea, sus shaders, el viewport y las texturas 0 a 3.
  --grep: solo los que tengan ese texto en el nombre del PS (sin distinguir mayúsculas).

Los nombres salen de ~/bb-work/bb/shaders (hlsl/list.tsv: clave -> sha1; index.tsv: sha1 -> nombre). Lo que dibuja
cada shader en pantalla, medido, está en docs/DRAWS.md.
"""
import collections
import os
import re
import sys

WORK = os.environ.get("BB_WORK", os.path.expanduser("~/bb-work"))
SHADERS = os.path.join(WORK, "bb", "shaders")


def names():
    """Clave de 16 cifras -> nombre del shader en el juego."""
    sha = {}
    for line in open(os.path.join(SHADERS, "index.tsv")):
        p = line.rstrip("\n").split("\t")
        if len(p) >= 3:
            sha[p[2]] = p[1]
    out = {}
    for line in open(os.path.join(SHADERS, "hlsl", "list.tsv")):
        p = line.rstrip("\n").split("\t")
        if len(p) >= 3:
            out[p[0][:16]] = sha.get(p[2].split(".")[0], p[2])
    return out


def field(line, name):
    m = re.search(r"\| " + name + r" ([^|]*)", line)
    return m.group(1).strip() if m else "-"


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return
    path = argv[0]
    if os.path.isdir(path):
        path = os.path.join(path, "frame.txt")
    grep = argv[argv.index("--grep") + 1].lower() if "--grep" in argv else None
    every = "--all" in argv
    key2name = names()
    groups = collections.OrderedDict()
    for n, line in enumerate(open(path, errors="replace"), 1):
        if " Draw" not in line and " Dispatch" not in line:
            continue
        m = re.search(r"\bps ([0-9a-f]{16})", line)
        ps = m.group(1) if m else "-"
        name = key2name.get(ps, "?")
        if grep and grep not in name.lower():
            continue
        rt = " ".join(t.split(":", 1)[-1] for t in field(line, "rt").split()[:1]) or "-"
        bl = field(line, "bl").split(" ")[0]
        if every:
            vs = re.search(r"\bvs ([0-9a-f]{16})", line)
            tex = " ".join(t for t in field(line, "pssr").split() if re.match(r"[0-3]=", t))
            print(f"{n:6d} ps {ps} vs {vs.group(1) if vs else '-'} bl{bl} rt {rt} vp {field(line, 'vp').split(' sc')[0]} | {tex} | {name}")
            continue
        k = (ps, rt, bl)
        if k not in groups:
            groups[k] = [n, 0, name]
        groups[k][1] += 1
    for (ps, rt, bl), (first, count, name) in groups.items():
        print(f"{first:6d} {count:4d} bl{bl} {rt:16s} {ps} {name}")


if __name__ == "__main__":
    main(sys.argv[1:])
