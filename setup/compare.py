#!/usr/bin/env python3
"""Compara el HLSL que saca Setup (setup/target/release/shaders) con el de tools/shaders, archivo por archivo.

Uso: python3 -I setup/compare.py SALIDA_RUST [BB_WORK]
Las carpetas de Python son las de tools/shaders/all.sh y yebis.py --only-bb, en BB_WORK (por defecto ~/bb-work).
"""
import glob
import os
import sys

rust = sys.argv[1]
work = sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser("~/bb-work")
bad = 0
for name, py in (("game", "bb/shaders/hlsl"), ("eboot", "bb/shaders/eboot/hlsl"), ("yebis", "bb/yebis/hlsl-only")):
    py, rs = os.path.join(work, py), os.path.join(rust, name)
    P = {os.path.basename(f) for f in glob.glob(py + "/*.hlsl")}
    R = {os.path.basename(f) for f in glob.glob(rs + "/*.hlsl")}
    diff = sorted(n for n in P & R if open(f"{py}/{n}", "rb").read() != open(f"{rs}/{n}", "rb").read())
    bad += len(diff) + len(P ^ R)
    print(f"{name}: Python {len(P)}, Rust {len(R)}; distintos {len(diff)}, solo en Python {len(P - R)}, solo en Rust {len(R - P)}",
          (diff + sorted(P ^ R))[:3] or "")
print("igual" if not bad else f"{bad} diferencias")
sys.exit(1 if bad else 0)
