#!/usr/bin/env python3
"""Paquete con los shaders de posproceso (YEBIS) de DS3 PC, con la clave que tienen en Bloodborne.

Los dos ejecutables llevan los mismos 2.551 shaders con nombre (ver tools/rosetta/texutil.py). Solo entra una
pareja si todas las constantes que lee el programa GCN de BB están en el bloque que usa el DXBC de DS3; las que
no encajan cambiaron entre versiones: se traduce el programa de BB (hlsl/, para bbfxc.exe), con las entradas
declaradas como las de DS3 para que enlacen con sus shaders de vértices.

Uso: python3 -I tools/shaders/yebis.py --bb SPRJ.flat.elf --pc DarkSoulsIII.exe --out CARPETA
Escribe yebis.pak (mismo formato que shaders.pak), yebis.tsv y hlsl/. Salida FUERA del repo.
Después: bbfxc.exe CARPETA/hlsl CARPETA/yebis-bb.pak
"""
import argparse
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "rosetta"), os.path.join(HERE, "..", "inventory")]
import container  # noqa: E402
import gcn  # noqa: E402
import hlsl  # noqa: E402
import texutil  # noqa: E402


def key(blob):
    """La misma clave que calcula el host: bytes 12..24 del último pie OrbShdr."""
    at = blob.rfind(b"OrbShdr")
    return blob[at + 12:at + 24]


def gcn_constants(blob):
    """Posiciones (en dwords) que lee el primer programa con desplazamiento fijo."""
    _, words, _ = next(iter(gcn.programs(blob)))
    used = set()
    for i in gcn.decode(words):
        if i.enc == "SMRD" and "buffer_load" in i.op and i.f["imm"]:
            n = i.op.rpartition("dword")[2]
            used |= set(range(i.f["off"], i.f["off"] + int(n[1:] or 1) if n else i.f["off"] + 1))
    return used


def dxbc_constants(blob):
    return {d for c in texutil.parse_dxbc(blob)["cbuffers"] for v in c["variables"] if v["used"]
            for d in range(v["offset"] // 4, (v["offset"] + v["size"]) // 4)}


def translate(blob):
    """HLSL del shader de píxeles de BB (contenedor en 0x2c). Semántica 15 + n = TEXCOORDn, siempre float2."""
    sh = container.Shader(blob[0x2C:])
    text = hlsl.Translator(sh).run()
    last = max((e & 0xFF for e in sh.ps_inputs), default=14) - 15
    text = re.sub(r"  (nointerpolation )?float4 l\d+ : L\d+;\n", "", text)
    links = f"  float2 tc[{last + 1}] : TEXCOORD0;\n" if last >= 0 else ""
    pos = "  float4 pos : SV_Position;\n"
    text = text.replace(pos, links + (pos if "I.pos" in text else ""), 1)
    return re.sub(r"I\.l(\d+)\.", lambda m: f"I.tc[{int(m[1]) - 15}].", text)


def build(bb, pc):
    """(entradas del paquete, filas, nombres fuera)"""
    pak, rows, out = {}, [], []
    for name in sorted(bb):
        k = key(bb[name])
        if name not in pc or not gcn_constants(bb[name]) <= dxbc_constants(pc[name]):
            out.append(name)
            rows.append((k.hex(), "fuera", name))
            continue
        if k in pak and pak[k] != pc[name]:
            rows.append((k.hex(), "clave repetida", name))
            continue
        pak[k] = pc[name]
        rows.append((k.hex(), "ds3", name))
    return pak, rows, out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for a in ("--bb", "--pc", "--out"):
        ap.add_argument(a, required=True)
    args = ap.parse_args()
    read = lambda p: texutil.find_archive(open(p, "rb").read())
    pak, rows, out = build(read(args.bb), read(args.pc))
    with open(os.path.join(args.out, "yebis.pak"), "wb") as f:
        f.write(b"BBSP" + struct.pack("<I", len(pak)))
        for k, code in pak.items():
            f.write(k + struct.pack("<I", len(code)) + code)
    with open(os.path.join(args.out, "yebis.tsv"), "w", encoding="utf-8") as f:
        f.writelines("\t".join(r) + "\n" for r in rows)
    folder = os.path.join(args.out, "hlsl")
    os.makedirs(folder, exist_ok=True)
    blobs = read(args.bb)
    with open(os.path.join(folder, "list.tsv"), "w", encoding="utf-8", newline="\n") as f:
        for n in out:
            k = key(blobs[n]).hex()
            f.write(f"{k}\tps_5_0\t{n.rpartition(chr(92))[2]}\n")
            with open(os.path.join(folder, k + ".hlsl"), "w", encoding="utf-8", newline="\n") as h:
                h.write(translate(blobs[n]))
    same = sum(r[1] == "clave repetida" for r in rows)
    print(f"{len(pak)} shaders de DS3 en el paquete, {len(out)} traducidos de BB, {same} con la clave repetida")


if __name__ == "__main__":
    main()
