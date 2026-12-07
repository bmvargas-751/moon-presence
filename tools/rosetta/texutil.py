#!/usr/bin/env python3
"""Empareja los shaders de postproceso de YEBIS (archivo «TexUtil_D3D11») de Bloodborne y DS3 PC.

Los dos ejecutables llevan dentro el mismo archivo empaquetado: una tabla de registros de
256 bytes (nombre[224], desplazamiento[16] y tamaño[16] en texto decimal), seguida de los
datos. En BB cada shader va en un contenedor «FXOR» con programas GCN y su reflexión;
en DS3 PC, en DXBC (D3D11).

Dos pruebas, cada una con su control (los mismos cálculos con los pares barajados):
  1. Tamaño del código: si cada par es el mismo programa compilado para dos máquinas, la
     longitud del bytecode DXBC (PC) y la del código GCN (pie «OrbShdr» de BB) se mueven
     juntas, también entre las variantes de una misma familia. Es la prueba que discrimina.
  2. Nombres de la reflexión: constantes, texturas y cbuffers del DXBC presentes en BB.
     Discrimina poco: casi todos los shaders declaran el mismo bloque de constantes globales.

Solo lee y solo escribe metadatos (nombres, cuentas, resultados): ningún código de shader.

Uso:
  python3 -I texutil.py --out DIR --bb RUTA/eboot.bin --pc RUTA/DarkSoulsIII.exe

Salida en DIR/:
  summary.txt   recuento de pares por resultado
  pairs.csv     un par por fila: nombre, resultado, cuentas y lo que falta en cada lado
"""
import argparse
import collections
import csv
import math
import os
import random
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "inventory"))
import ps4elf  # noqa: E402

RECORD = 256
NAME_LEN, NUM_LEN = 224, 16


class ArchiveError(Exception):
    pass


# ---------------------------------------------------------------- archivo TexUtil

def _record(data, o):
    if o < 0 or o + RECORD > len(data):
        return None
    name = data[o:o + NAME_LEN].split(b"\0")[0]
    off = data[o + NAME_LEN:o + NAME_LEN + NUM_LEN].split(b"\0")[0]
    size = data[o + NAME_LEN + NUM_LEN:o + RECORD].split(b"\0")[0]
    if not name or not all(32 <= c < 127 for c in name) or not off.isdigit() or not size.isdigit():
        return None
    if any(data[o + len(name):o + NAME_LEN]):
        return None
    return name.decode("ascii"), int(off), int(size)


def find_archive(data, marker=b"TexUtil_D3D11\\"):
    """Devuelve {nombre: bytes} del archivo empaquetado cuyos nombres empiezan por marker."""
    m = re.search(rb"\0(" + re.escape(marker) + rb"[\x20-\x7e]{1,200}?)\0", data)
    if not m:
        raise ArchiveError("no se encontró el archivo TexUtil")
    o = m.start() + 1
    while _record(data, o - RECORD):
        o -= RECORD
    records = []
    while (r := _record(data, o)):
        records.append(r)
        o += RECORD
    base = o
    ordered = sorted(records, key=lambda r: r[1])
    if ordered[0][1] != 0 or any(a[1] + a[2] != b[1] for a, b in zip(ordered, ordered[1:])):
        raise ArchiveError("los desplazamientos del archivo no son contiguos")
    if base + ordered[-1][1] + ordered[-1][2] > len(data):
        raise ArchiveError("el archivo se sale del ejecutable")
    return {name: data[base + off:base + off + size] for name, off, size in records}


# ---------------------------------------------------------------- DXBC (DS3 PC)

D3D_SIT = {0: "cbuffer", 1: "tbuffer", 2: "texture", 3: "sampler"}


def _cstr(blob, o):
    end = blob.find(b"\0", o)
    return blob[o:end if end >= 0 else len(blob)].decode("ascii", "replace")


def parse_dxbc(blob):
    """Reflexión mínima de un DXBC: constantes, recursos, firmas y modelo de shader."""
    if blob[:4] != b"DXBC":
        raise ArchiveError("no es DXBC")
    count = struct.unpack_from("<I", blob, 28)[0]
    chunks = {}
    for i in range(count):
        off = struct.unpack_from("<I", blob, 32 + 4 * i)[0]
        tag, size = blob[off:off + 4], struct.unpack_from("<I", blob, off + 4)[0]
        chunks[tag] = blob[off + 8:off + 8 + size]
    out = dict(cbuffers=[], resources=[], inputs=[], outputs=[], model=None, code_dwords=None)

    shdr = chunks.get(b"SHEX") or chunks.get(b"SHDR")
    if shdr:
        tok, length = struct.unpack_from("<II", shdr, 0)
        kind = {0: "ps", 1: "vs", 2: "gs", 3: "hs", 4: "ds", 5: "cs"}.get(tok >> 16, "?")
        out["model"] = f"{kind}_{(tok >> 4) & 0xF}_{tok & 0xF}"
        out["code_dwords"] = length

    rdef = chunks.get(b"RDEF")
    if rdef:
        cb_count, cb_off, rb_count, rb_off = struct.unpack_from("<IIII", rdef, 0)
        major = rdef[17]
        var_size = 40 if major >= 5 else 24
        for i in range(rb_count):
            name_o, typ, _, _, _, bind, bind_count, _ = struct.unpack_from("<8I", rdef, rb_off + 32 * i)
            out["resources"].append(dict(name=_cstr(rdef, name_o), type=D3D_SIT.get(typ, str(typ)),
                                         bind=bind, count=bind_count))
        for i in range(cb_count):
            name_o, nvars, vars_o, size, _, _ = struct.unpack_from("<6I", rdef, cb_off + 24 * i)
            variables = []
            for j in range(nvars):
                vn, start, vsize, flags = struct.unpack_from("<4I", rdef, vars_o + var_size * j)
                variables.append(dict(name=_cstr(rdef, vn), offset=start, size=vsize, used=bool(flags & 2)))
            out["cbuffers"].append(dict(name=_cstr(rdef, name_o), size=size, variables=variables))

    for tag, key in ((b"ISGN", "inputs"), (b"OSGN", "outputs")):
        sig = chunks.get(tag)
        if not sig:
            continue
        n = struct.unpack_from("<I", sig, 0)[0]
        for i in range(n):
            name_o, index, _, _, reg, mask = struct.unpack_from("<5IB", sig, 8 + 24 * i)
            out[key].append(dict(name=_cstr(sig, name_o), index=index, register=reg, mask=mask))
    return out


# ---------------------------------------------------------------- FXOR (Bloodborne)

IDENT = re.compile(rb"(?<![A-Za-z0-9_$\[\]])([A-Za-z_$][A-Za-z0-9_$]{3,}(?:\[(\d+)\])?)\0")
FXOR_MAGIC = {"FXOR", "Shdr", "OrbShdr"}


def parse_fxor(blob):
    """Lo que se sabe leer hoy del contenedor FXOR: programas GCN y nombres de la reflexión."""
    if blob[:4] != b"FXOR":
        raise ArchiveError("no es FXOR")
    footer = blob.find(b"OrbShdr")
    if footer < 0 or footer + 12 > len(blob):
        raise ArchiveError("FXOR sin pie OrbShdr")
    # Tras «OrbShdr» y un byte de versión, un u32 con la longitud del código en los bits 8-31.
    code_bytes = struct.unpack_from("<I", blob, footer + 8)[0] >> 8
    names, arrays = [], collections.defaultdict(int)
    for m in IDENT.finditer(blob):
        full = m.group(1).decode("ascii")
        if full in FXOR_MAGIC:
            continue
        base = full.split("[")[0]
        if m.group(2) is not None:
            arrays[base] = max(arrays[base], int(m.group(2)) + 1)
        if base not in names:
            names.append(base)
    return dict(programs=blob.count(b"OrbShdr"), names=names, arrays=dict(arrays), code_bytes=code_bytes)


# ---------------------------------------------------------------- estadística

def _ranks(values):
    order = sorted(range(len(values)), key=lambda i: values[i])
    ranks = [0.0] * len(values)
    i = 0
    while i < len(order):
        j = i
        while j + 1 < len(order) and values[order[j + 1]] == values[order[i]]:
            j += 1
        for k in range(i, j + 1):
            ranks[order[k]] = (i + j) / 2
        i = j + 1
    return ranks


def spearman(a, b):
    ra, rb = _ranks(a), _ranks(b)
    n = len(ra)
    ma, mb = sum(ra) / n, sum(rb) / n
    cov = sum((x - ma) * (y - mb) for x, y in zip(ra, rb))
    va = math.sqrt(sum((x - ma) ** 2 for x in ra))
    vb = math.sqrt(sum((y - mb) ** 2 for y in rb))
    return cov / (va * vb) if va and vb else 0.0


def family(name):
    """Familia de un shader: tipo y primera palabra del nombre (ps_TonemapHDR_... -> ('ps', 'TonemapHDR'))."""
    base = name.split("\\")[-1]
    parts = base.split("_")
    return parts[0], parts[1] if len(parts) > 1 else base


def family_agreement(names, x, y):
    """Porcentaje de pares de variantes de una misma familia que quedan en el mismo orden por tamaño."""
    groups = collections.defaultdict(list)
    for n in names:
        groups[family(n)].append(n)
    same = opposite = 0
    for g in groups.values():
        for i in range(len(g)):
            for j in range(i + 1, len(g)):
                s = (x[g[i]] - x[g[j]]) * (y[g[i]] - y[g[j]])
                same += s > 0
                opposite += s < 0
    return 100 * same / (same + opposite) if same + opposite else 0.0, groups


def size_test(names, x, y, seed=7, rounds=3):
    """Prueba 1 con su control: los mismos cálculos con los pares barajados."""
    rng = random.Random(seed)
    real_rho = spearman([x[n] for n in names], [y[n] for n in names])
    real_fam, groups = family_agreement(names, x, y)
    ctrl_rho, ctrl_fam = [], []
    for _ in range(rounds):
        shuffled = names[:]
        rng.shuffle(shuffled)
        ctrl_rho.append(spearman([x[n] for n in names], [y[m] for m in shuffled]))
        ymap = {}
        for g in groups.values():
            sh = g[:]
            rng.shuffle(sh)
            ymap.update(zip(g, (y[m] for m in sh)))
        ctrl_fam.append(family_agreement(names, x, ymap)[0])
    families = sum(1 for g in groups.values() if len(g) > 1)
    return dict(rho=real_rho, ctrl_rho=ctrl_rho, fam=real_fam, ctrl_fam=ctrl_fam, families=families)


# ---------------------------------------------------------------- comparación

GLOBAL_CB = {"$Globals": "__GLOBAL_CB__"}


def compare(pc, bb):
    """Clasifica un par. pc: parse_dxbc; bb: parse_fxor."""
    bb_names = set(bb["names"])
    variables = [v["name"] for cb in pc["cbuffers"] for v in cb["variables"]]
    textures = [r for r in pc["resources"] if r["type"] == "texture"]
    samplers = [r for r in pc["resources"] if r["type"] == "sampler"]
    cbuffers = [GLOBAL_CB.get(cb["name"], cb["name"]) for cb in pc["cbuffers"]]

    missing_vars = [v for v in variables if v not in bb_names]
    missing_tex = [t["name"] for t in textures if t["name"] not in bb_names]
    missing_cb = [c for c in cbuffers if c not in bb_names]
    tex_count_diff = [t["name"] for t in textures
                      if t["name"] in bb["arrays"] and bb["arrays"][t["name"]] != t["count"]]
    # orden: las variables de PC deben aparecer en BB en el mismo orden relativo
    pos = {n: i for i, n in enumerate(bb["names"])}
    seq = [pos[v] for v in variables if v in pos]
    same_order = all(a < b for a, b in zip(seq, seq[1:]))

    if not missing_vars and not missing_tex and not missing_cb and not tex_count_diff and same_order:
        verdict = "encaja"
    elif variables and len(missing_vars) / len(variables) <= 0.2 and not missing_tex:
        verdict = "parcial"
    else:
        verdict = "no encaja"
    return dict(verdict=verdict, variables=len(variables), textures=len(textures), samplers=len(samplers),
                missing_vars=missing_vars, missing_tex=missing_tex, missing_cb=missing_cb,
                tex_count_diff=tex_count_diff, same_order=same_order)


def load_binary(path):
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:4] == ps4elf.SELF_MAGIC:
        data, _ = ps4elf.unself(data)
    return data


def run(bb_data, pc_data, outdir, seed=7):
    bb_arc, pc_arc = find_archive(bb_data), find_archive(pc_data)
    os.makedirs(outdir, exist_ok=True)
    unpaired = sorted(set(bb_arc) ^ set(pc_arc))
    names, pcs, bbs, errors = [], {}, {}, []
    for name in sorted(set(bb_arc) & set(pc_arc)):
        try:
            pcs[name], bbs[name] = parse_dxbc(pc_arc[name]), parse_fxor(bb_arc[name])
            names.append(name)
        except (ArchiveError, struct.error) as exc:
            errors.append(f"{name}: {exc}")

    # Prueba 1: tamaño del código, con control.
    x = {n: pcs[n]["code_dwords"] for n in names}
    y = {n: bbs[n]["code_bytes"] for n in names}
    sizes = size_test(names, x, y, seed=seed)

    # Prueba 2: nombres de la reflexión, con control (pares barajados).
    real = {n: compare(pcs[n], bbs[n]) for n in names}
    shuffled = names[:]
    random.Random(seed).shuffle(shuffled)
    control = collections.Counter(compare(pcs[a], bbs[b])["verdict"] for a, b in zip(names, shuffled))
    verdicts = collections.Counter(c["verdict"] for c in real.values())
    models = collections.Counter(pcs[n]["model"] for n in names)

    fields = ["name", "model", "pc_code_dwords", "bb_code_bytes", "bb_programs", "names_verdict",
              "variables", "textures", "samplers", "same_order", "missing_in_bb", "texture_count_diff"]
    with open(os.path.join(outdir, "pairs.csv"), "w", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=fields)
        w.writeheader()
        for n in names:
            c = real[n]
            w.writerow(dict(name=n, model=pcs[n]["model"], pc_code_dwords=x[n], bb_code_bytes=y[n],
                            bb_programs=bbs[n]["programs"], names_verdict=c["verdict"],
                            variables=c["variables"], textures=c["textures"], samplers=c["samplers"],
                            same_order=c["same_order"],
                            missing_in_bb=" ".join(c["missing_vars"] + c["missing_tex"] + c["missing_cb"]),
                            texture_count_diff=" ".join(c["tex_count_diff"])))

    def pct(counter, key, total):
        return f"{100 * counter[key] / total:.1f}%" if total else "-"

    ctrl_rho = ", ".join(f"{r:.3f}" for r in sizes["ctrl_rho"])
    ctrl_fam = ", ".join(f"{f:.1f}%" for f in sizes["ctrl_fam"])
    lines = [
        f"shaders en BB: {len(bb_arc)}   en DS3 PC: {len(pc_arc)}   pares: {len(names)}"
        f"   sin pareja: {len(unpaired)}   errores de lectura: {len(errors)}",
        "modelos de shader en DS3 PC: " + ", ".join(f"{k} {v}" for k, v in models.most_common()),
        "",
        "== Prueba 1: tamaño del código (la que discrimina)",
        f"{'medida':<52}{'pares reales':>14}   control barajado",
        f"{'correlación de Spearman (todos los pares)':<52}{sizes['rho']:>14.3f}   {ctrl_rho}",
        f"{'variantes de una familia en el mismo orden':<52}{sizes['fam']:>13.1f}%   {ctrl_fam}",
        f"({sizes['families']} familias con más de una variante; el azar da ~50 %)",
        "",
        "== Prueba 2: nombres de la reflexión (discrimina poco)",
        f"{'resultado':<14}{'pares reales':>14}{'control':>10}",
    ]
    for v in ("encaja", "parcial", "no encaja"):
        lines.append(f"{v:<14}{pct(verdicts, v, len(names)):>14}{pct(control, v, len(names)):>10}")
    lines += ["«encaja»: todas las constantes, texturas y cbuffers del DXBC están en la reflexión de BB,",
              "en el mismo orden y con el mismo tamaño de array de texturas. Casi todos los shaders",
              "declaran el mismo bloque de constantes, por eso el control también encaja a menudo."]
    if unpaired:
        lines += ["", "sin pareja:"] + [f"  {n}" for n in unpaired[:20]]
    if errors:
        lines += ["", "errores:"] + [f"  {e}" for e in errors[:20]]
    with open(os.path.join(outdir, "summary.txt"), "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    return dict(pairs=len(names), rho=sizes["rho"], fam=sizes["fam"], ctrl_rho=sizes["ctrl_rho"],
                ctrl_fam=sizes["ctrl_fam"], names=verdicts, unpaired=len(unpaired), errors=len(errors))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bb", required=True)
    ap.add_argument("--pc", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)
    try:
        result = run(load_binary(args.bb), load_binary(args.pc), args.out)
    except (ArchiveError, ps4elf.Ps4ElfError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(f"{result['pairs']} pares; Spearman {result['rho']:.3f} (control "
          f"{max(abs(r) for r in result['ctrl_rho']):.3f}); familias {result['fam']:.1f}% "
          f"(control {max(result['ctrl_fam']):.1f}%) -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
