#!/usr/bin/env python3
"""Qué llamadas virtuales de DS3 PC van a D3D11/DXGI, y a qué método.

Entrada: las llamadas virtuales que saca ExportVirtualCalls.java (desplazamiento en la
vtable, número de argumentos y origen del objeto) y la tabla de comvtbl.py.

Método, sin adivinar: las llamadas se agrupan por el origen del objeto (el mismo campo de
la misma clase, el mismo global o el retorno de la misma función). Un grupo se asigna a
una interfaz COM solo si TODAS sus llamadas encajan con ella (el desplazamiento cae dentro
de la interfaz y el número de argumentos es el del método) y usa al menos 2 métodos
distintos fuera de IUnknown. Si encajan varias interfaces, el grupo queda «ambiguo» con la
lista; si no encaja ninguna, no es COM o no se sabe.

Uso:
  python3 -I d3dcalls.py --vcalls vcalls.tsv --com com_vtables.tsv [--vtables vtables.tsv] --out d3d/
Escribe grupos.tsv (cada grupo con su interfaz o sus candidatas) y llamadas.tsv (cada
llamada de un grupo asignado, con el método).
"""
import argparse
import collections
import csv
import os
import re
import sys

csv.field_size_limit(1 << 30)

DEFAULT_IFACES = ("ID3D11Device", "ID3D11DeviceContext", "IDXGISwapChain", "IDXGIFactory", "IDXGIFactory1",
                  "IDXGIAdapter", "IDXGIAdapter1", "IDXGIOutput", "IDXGIDevice", "ID3D11Texture2D",
                  "ID3D11Buffer", "ID3D11Resource", "ID3D11Query", "ID3D11InputLayout")


def load_com(path):
    table = collections.defaultdict(list)
    with open(path, encoding="utf-8", newline="") as fh:
        for row in csv.DictReader(fh, delimiter="\t"):
            table[row["interfaz"]].append((row["metodo"], int(row["parametros"])))
    return table


def load_classes(path):
    """función -> clases en cuyas vtables aparece."""
    owner = collections.defaultdict(set)
    if path and os.path.exists(path):
        with open(path, encoding="utf-8", newline="") as fh:
            for row in csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE):
                owner[int(row["destino"], 16)].add(row["clase"])
    return owner


def group_key(func, origin, owner):
    """Clave estable del objeto receptor."""
    if "param_" in origin:
        classes = owner.get(func)
        if origin.count("param_1") and classes:
            return "this:" + "|".join(sorted(classes)) + ":" + origin
        return f"fn:{func:#x}:" + origin  # sin clase conocida: solo dentro de la función
    if re.search(r"mem:|ret\(", origin):
        return origin
    return f"fn:{func:#x}:" + origin


def fits(obs, methods, tolerance=0):
    """Fracción de observaciones (desplazamiento, nargs) que encajan con la interfaz."""
    ok = 0
    for off, nargs in obs:
        idx = off // 8
        if off % 8 == 0 and idx < len(methods) and abs(methods[idx][1] - nargs) <= tolerance:
            ok += 1
    return ok / len(obs) if obs else 0.0


def classify(groups, com, ifaces):
    """{clave: (estado, [interfaces], observaciones)} con estado asignado/ambiguo/ninguno."""
    out = {}
    for key, obs in groups.items():
        distinct = {off for off, _ in obs if off >= 0x18}
        if len(distinct) < 2:
            out[key] = ("pocos métodos", [], obs)
            continue
        perfect = [i for i in ifaces if i in com and fits(obs, com[i]) == 1.0]
        if len(perfect) == 1:
            out[key] = ("asignado", perfect, obs)
        elif perfect:
            out[key] = ("ambiguo", perfect, obs)
        else:
            out[key] = ("ninguno", [], obs)
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--vcalls", required=True)
    ap.add_argument("--com", required=True)
    ap.add_argument("--vtables")
    ap.add_argument("--out", required=True)
    ap.add_argument("--ifaces", default=",".join(DEFAULT_IFACES))
    args = ap.parse_args(argv)
    com = load_com(args.com)
    owner = load_classes(args.vtables)
    ifaces = [i for i in args.ifaces.split(",") if i]
    sites = []
    groups = collections.defaultdict(list)
    with open(args.vcalls, encoding="utf-8", newline="") as fh:
        for row in csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE):
            if row["tipo"] != "vcall":
                continue
            func = int(row["funcion"], 16)
            key = group_key(func, row["receptor"], owner)
            obs = (int(row["destino"], 16), int(row["args"]))
            groups[key].append(obs)
            sites.append((key, row, obs))
    result = classify(groups, com, ifaces)
    os.makedirs(args.out, exist_ok=True)
    states = collections.Counter()
    with open(os.path.join(args.out, "grupos.tsv"), "w", encoding="utf-8") as fh:
        fh.write("estado\tinterfaces\tllamadas\tmetodos_distintos\tgrupo\n")
        for key, (state, cands, obs) in sorted(result.items(), key=lambda kv: (kv[1][0], -len(kv[1][2]))):
            states[state] += 1
            fh.write(f"{state}\t{','.join(cands)}\t{len(obs)}\t{len({o for o, _ in obs})}\t{key}\n")
    per_method = collections.Counter()
    with open(os.path.join(args.out, "llamadas.tsv"), "w", encoding="utf-8") as fh:
        fh.write("funcion\tnombre\tsitio\tinterfaz\tmetodo\tgrupo\n")
        for key, row, (off, _) in sites:
            state, cands, _ = result[key]
            if state != "asignado":
                continue
            method = com[cands[0]][off // 8][0]
            per_method[f"{cands[0]}::{method}"] += 1
            fh.write(f"{row['funcion']}\t{row['nombre']}\t{row['sitio']}\t{cands[0]}\t{method}\t{key}\n")
    print("grupos: " + ", ".join(f"{k} {v}" for k, v in states.most_common()))
    print(f"llamadas asignadas: {sum(per_method.values())} en {len(per_method)} métodos -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
