#!/usr/bin/env python3
"""Anclas entre Bloodborne, DS3 PS4 y DS3 PC: lo que los tres ejecutables comparten.

Mide la evidencia de que DS3 PC sirve de plantilla para BB:
  - nombres de clase (RTTI): MSVC en DS3 PC, Itanium en los eboot de PS4;
  - espacios de nombres del motor, entre ellos NS_SPRJ (SPRJ es el proyecto interno de BB);
  - cadenas de texto y nombres de archivos .cpp compartidos;
  - binarios de shader incrustados (DXBC en PC, «OrbShdr» en PS4) y nombres «.pso».

Solo escribe cuentas y nombres de espacios de nombres, nunca código.

Uso:
  python3 -I anchors.py --out DIR --bb BB/eboot.bin --ds3ps4 DS3/eboot.bin --pc DarkSoulsIII.exe
"""
import argparse
import collections
import json
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "inventory"))
import ps4elf  # noqa: E402

MSVC_RTTI = re.compile(rb"\.\?A[VU]([A-Za-z0-9_@?$]+?)@@\0")
ITANIUM_NESTED = re.compile(rb"\0(N(?:\d+[A-Za-z_][A-Za-z0-9_]*)+E)\0")
PRINTABLE = re.compile(rb"[\x20-\x7e]{6,}")
KEYS = ["NS_SPRJ", "SPRJ", "GXBS", "GXSR", "GXFFX", "GXSG", "GXVFX", "Gnm", "D3D11", "PPFX",
        "Scaleform", "FD4", "DLGR", "Dantelion", ".cpp", "Shader"]


def msvc_names(data):
    """Nombres de clase de la RTTI de MSVC, como «NS::Clase». Se omiten las plantillas."""
    out = set()
    for m in MSVC_RTTI.finditer(data):
        s = m.group(1).decode("ascii")
        if not s.startswith("?$"):
            out.add("::".join(reversed(s.split("@"))))
    return out


def itanium_names(data):
    """Nombres de tipo anidados de Itanium («N2GX7TextureE» -> «GX::Texture»), con las longitudes comprobadas."""
    out = set()
    for m in ITANIUM_NESTED.finditer(data):
        s = m.group(1)[1:-1].decode("ascii")
        parts, i = [], 0
        while i < len(s):
            j = i
            while j < len(s) and s[j].isdigit():
                j += 1
            if j == i:
                break
            n = int(s[i:j])
            parts.append(s[j:j + n])
            if len(parts[-1]) != n:
                break
            i = j + n
        else:
            if len(parts) >= 2:
                out.add("::".join(parts))
    return out


def strings(data):
    return set(m.group().decode("ascii") for m in PRINTABLE.finditer(data))


def cpp_names(strs):
    return set(re.sub(r".*[\\/]", "", s) for s in strs if s.endswith(".cpp"))


def load(path):
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:4] == ps4elf.SELF_MAGIC:
        data, _ = ps4elf.unself(data)
    return data


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bb", required=True)
    ap.add_argument("--ds3ps4", required=True)
    ap.add_argument("--pc", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)
    os.makedirs(args.out, exist_ok=True)

    bins = {"DS3 PC": load(args.pc), "DS3 PS4": load(args.ds3ps4), "BB": load(args.bb)}
    rtti = {"DS3 PC": msvc_names(bins["DS3 PC"]),
            "DS3 PS4": itanium_names(bins["DS3 PS4"]), "BB": itanium_names(bins["BB"])}
    strs = {k: strings(v) for k, v in bins.items()}
    cpps = {k: cpp_names(v) for k, v in strs.items()}

    lines = ["== Nombres de clase (RTTI) con espacio de nombres",
             "   " + ", ".join(f"{k}: {len(v)}" for k, v in rtti.items()), ""]
    tops = {k: collections.Counter(n.split("::")[0] for n in v) for k, v in rtti.items()}
    lines.append(f"{'espacio de nombres':<22}" + "".join(f"{k:>9}" for k in rtti))
    for ns, _ in (tops["DS3 PC"] + tops["DS3 PS4"] + tops["BB"]).most_common(30):
        lines.append(f"{ns:<22}" + "".join(f"{tops[k][ns]:>9}" for k in rtti))

    lines += ["", "== Cadenas (>= 6 caracteres) que contienen…",
              f"{'clave':<22}" + "".join(f"{k:>9}" for k in bins)]
    for key in KEYS:
        lines.append(f"{key:<22}" + "".join(f"{sum(1 for s in strs[b] if key in s):>9}" for b in bins))

    bb, ds, pc = strs["BB"], strs["DS3 PS4"], strs["DS3 PC"]
    lines += ["", "== Compartido",
              f"cadenas de BB: {len(bb)}; también en DS3 PS4: {len(bb & ds)}; en DS3 PC: {len(bb & pc)}; "
              f"en los tres: {len(bb & ds & pc)}",
              f"archivos .cpp nombrados: BB {len(cpps['BB'])}, DS3 PC {len(cpps['DS3 PC'])}, "
              f"DS3 PS4 {len(cpps['DS3 PS4'])}; BB ∩ DS3 PC {len(cpps['BB'] & cpps['DS3 PC'])}, "
              f"BB ∩ DS3 PS4 {len(cpps['BB'] & cpps['DS3 PS4'])}",
              "", "== Shaders incrustados en el ejecutable",
              f"{'':<10}{'DXBC':>8}{'OrbShdr':>9}{'.pso':>7}"]
    for k, data in bins.items():
        lines.append(f"{k:<10}{data.count(b'DXBC'):>8}{data.count(b'OrbShdr'):>9}{data.count(b'.pso'):>7}")

    with open(os.path.join(args.out, "summary.txt"), "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    with open(os.path.join(args.out, "namespaces.json"), "w", encoding="utf-8") as fh:
        json.dump({k: dict(v.most_common()) for k, v in tops.items()}, fh, indent=1, ensure_ascii=False)
    print(f"RTTI {', '.join(f'{k} {len(v)}' for k, v in rtti.items())}; cadenas BB∩PC {len(bb & pc)} -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
