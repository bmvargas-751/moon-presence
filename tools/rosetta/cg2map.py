#!/usr/bin/env python3
"""Empareja CoreGraphics2 (DLCG2), la capa de From que habla con la API gráfica, entre DS3 PC y BB.

CoreGraphics2 es la costura del port: GX (GraphicsFramework) la llama con llamadas directas y cada
plataforma trae su implementación (D3D11 en PC; Source\\Detail\\gnm en PS4). Lleva listas de
órdenes propias: cada orden es un byte de código más sus argumentos, y una tabla de punteros da la
función que la reproduce. Las dos tablas tienen el mismo tamaño y el mismo orden, y cada función
reproductora llama a un método del contexto: de ahí salen los pares exactos.

  1. Busca en cada ejecutable la tabla: la serie más larga de punteros crecientes a funciones sin
     llamadores directos y con un solo callee, distinto en cada una. Las dos deben medir lo mismo.
  2. Empareja los métodos por código de orden. El nombre sale del método de ID3D11DeviceContext que
     llama el lado de PC.
  3. Añade los demás métodos de cg2_methods.tsv (contexto y dispositivo), cada uno con su evidencia.
     Comprueba los hashes, que las funciones existen y que el orden de direcciones se conserva.
  4. Valida con datos que no se usaron para emparejar: las funciones de las capas de arriba que
     gxmap.py empareja entre PC y BB sin estas semillas. Si una llama al método X en PC, su pareja debe llamar a X en BB. Control: lo
     mismo con los métodos barajados.

Solo lee los ejecutables y los TSV exportados; escribe cg2.tsv (direcciones y nombres) para
gxmap.py --seeds y, con --doc, la tabla de docs/engine-map.md.

Uso:
  python3 -I tools/rosetta/cg2map.py --pc DarkSoulsIII.exe --pc-export ~/bb-work/ds3pc/export-propio \\
      --bb ~/bb-work/bb/SPRJ.flat.elf --bb-export ~/bb-work/bb/export --com ~/bb-work/ext/com_vtables.tsv \\
      --out ~/bb-work/map/cg2.tsv
"""
import argparse
import collections
import csv
import hashlib
import os
import random
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import engine_map  # noqa: E402
import gxmap  # noqa: E402

PC_BASE, PS4_BASE = 0x140000000, 0x800000000
PC_SHA256 = "ef5e07c55222f14ffddecf2c724a0c2a95cef0d4da0e075b0de0bb108b69498c"
# Métodos de PC que saltan por registro («jmp rax»): leídos a mano (ranuras 0xc0 y 0x98 del contexto).
READ_BY_HAND = {1: "IASetPrimitiveTopology", 2: "IASetIndexBuffer"}
HERE = os.path.dirname(os.path.abspath(__file__))


def callers_of(side):
    out = collections.defaultdict(set)
    for f in side.funcs.values():
        for c in f.callees:
            out[c].add(f.addr)
    return out


def command_table(data, side, callers, minimum=8):
    """La serie más larga de qword que apuntan, en orden creciente, a funciones reproductoras."""
    good = {f.addr for f in side.funcs.values() if len(f.callees) == 1 and not callers.get(f.addr)
            and not side.slots_of.get(f.addr)}
    words = memoryview(data)[:len(data) // 8 * 8].cast("Q")
    best, tie, i, n = [], False, 0, len(words)
    while i < n:
        if words[i] not in good:
            i += 1
            continue
        j = i + 1
        while j < n and words[j] in good and words[j] > words[j - 1]:
            j += 1
        # Cada orden llama a un método distinto; las tablas de inicializadores estáticos repiten callee.
        if len({side.funcs[w].callees[0] for w in words[i:j]}) < j - i:
            i = j
            continue
        if j - i > len(best):
            best, tie = list(words[i:j]), False
        elif j - i == len(best):
            tie = True
        i = j
    if len(best) < minimum or tie:
        raise ValueError(f"no hay una única tabla de órdenes (la mejor tiene {len(best)} entradas)")
    return best


def com_name(func, methods):
    """Nombre del método COM si la función llama a uno solo de la interfaz (llamada o salto de cola)."""
    offs = {int(x, 16) for x in (*func.vcalls, *func.vjumps)}
    if len(offs) != 1:
        return None
    off = offs.pop()
    return methods[off // 8] if off >= 0 and off % 8 == 0 and off // 8 < len(methods) else None


def command_pairs(pc, bb, ta, tb, methods):
    if len(ta) != len(tb):
        raise ValueError(f"las tablas de órdenes no miden lo mismo: {len(ta)} y {len(tb)}")
    out = []
    for op, (ha, hb) in enumerate(zip(ta, tb)):
        ma, mb = pc.funcs[ha].callees[0], bb.funcs[hb].callees[0]
        name = com_name(pc.funcs[ma], methods) if ma in pc.funcs else None
        out.append((op, name or READ_BY_HAND.get(op, f"orden {op}"), ma, mb, ha, hb))
    return out


def load_methods(path):
    with open(path, encoding="utf-8", newline="") as fh:
        for r in csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE):
            pc = int(r["pc_rva"], 16) + PC_BASE
            bb = None if r["bb_vaddr"] == "-" else int(r["bb_vaddr"], 16) + PS4_BASE
            yield r["clase"], r["metodo"], pc, bb, r["evidencia"]


def check_order(rows):
    """Dentro de cada clase, los pares ordenados por la dirección de PC deben ir en orden en BB."""
    bad = []
    for cls in sorted({r[0] for r in rows}):
        seq = sorted((r[2], r[3], r[1]) for r in rows if r[0] == cls and r[3] is not None)
        bad += [(x[2], y[2]) for x, y in zip(seq, seq[1:]) if y[1] <= x[1]]
    return bad


def agreement(pc, bb, upper, pairs):
    """(coinciden, total): usos de un método en PC que su función pareja repite en BB."""
    ok = total = 0
    for fa, fb in upper:
        used, there = set(pc.funcs[fa].callees), set(bb.funcs[fb].callees)
        for a, b in pairs:
            if a in used:
                total += 1
                ok += b in there
    return ok, total


def render(rows, pc_calls, bb_calls, summary, hashes):
    """Markdown con cada método por categoría de la puerta 2b. Solo direcciones, nombres y cifras."""
    lines = ["# Mapa del backend gráfico: DS3 PC ↔ Bloodborne", "",
             "Generado con `tools/rosetta/cg2map.py`. No editar a mano: los métodos leídos a mano van en "
             "`tools/rosetta/cg2_methods.tsv`.", "",
             "La capa es `CoreGraphics2` (`DLCG2`): GX la llama con llamadas directas y cada plataforma trae su "
             "implementación (D3D11 en PC, Gnm en PS4).", "", "| Binario | sha256 |", "|---|---|"]
    lines += [f"| {k} | `{v}` |" for k, v in hashes]
    lines += ["", "Direcciones: DS3 PC como RVA; BB como vaddr del ELF. «Llamadores»: funciones que llaman directamente al "
              "método. «Evidencia»: de dónde sale el par.", "", "## Validación", ""] + summary
    by = collections.defaultdict(list)
    for r in rows:
        name = r[1].split(" (")[0]
        by[next((c for c, ms in engine_map.CATEGORIES if name in ms), "Otros")].append(r)
    for cat in [c for c, _ in engine_map.CATEGORIES] + ["Otros"]:
        if by[cat]:
            lines += ["", f"## {cat}", "", "| Clase y método | DS3 PC | BB | Llamadores PC / BB | Evidencia |",
                      "|---|---|---|---|---|"]
            for cls, name, a, b, ev in sorted(by[cat], key=lambda r: r[2]):
                lines.append(f"| `{cls}` {name} | `{a - PC_BASE:#x}` | {f'`{b - PS4_BASE:#x}`' if b else '—'} | "
                             f"{len(pc_calls.get(a, ()))} / {len(bb_calls.get(b, ())) if b else '—'} | {ev} |")
    return "\n".join(lines) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for a in ("--pc", "--pc-export", "--bb", "--bb-export", "--com", "--out"):
        ap.add_argument(a, required=True)
    ap.add_argument("--doc", help="escribe además el mapa en Markdown (docs/engine-map.md)")
    ap.add_argument("--methods", default=os.path.join(HERE, "cg2_methods.tsv"))
    ap.add_argument("--any-hash", action="store_true", help="no exigir el hash del exe (solo pruebas)")
    args = ap.parse_args(argv)
    with open(args.pc, "rb") as fh:
        dpc = fh.read()
    with open(args.bb, "rb") as fh:
        dbb = fh.read()
    sha = hashlib.sha256(dpc).hexdigest()
    if sha != PC_SHA256 and not args.any_hash:
        raise SystemExit(f"hash de DS3 PC distinto del esperado: {sha}")
    pc, bb = gxmap.Side(args.pc_export), gxmap.Side(args.bb_export)
    with open(args.com, encoding="utf-8", newline="") as fh:
        methods = [r["metodo"] for r in csv.DictReader(fh, delimiter="\t") if r["interfaz"] == "ID3D11DeviceContext"]
    pc_calls, bb_calls = callers_of(pc), callers_of(bb)
    ta, tb = command_table(dpc, pc, pc_calls), command_table(dbb, bb, bb_calls)
    cmds = command_pairs(pc, bb, ta, tb, methods)
    rows = [("CGDeviceContext", name, ma, mb, f"tabla de órdenes, código {op}") for op, name, ma, mb, _, _ in cmds]
    rows += list(load_methods(args.methods))
    bad = check_order(rows)
    if bad:
        raise SystemExit(f"orden de direcciones roto: {bad}")
    missing = [(n, hex(b)) for _, n, _, b, _ in rows if b is not None and b not in bb.funcs]
    if missing:
        raise SystemExit(f"no son funciones de BB: {missing}")
    print(f"tabla de órdenes: {len(ta)} en los dos lados; métodos: {len(rows)}, con pareja en BB "
          f"{sum(r[3] is not None for r in rows)}")
    # Validación con un mapa hecho sin estas semillas; los propios métodos no cuentan como «de arriba».
    m = gxmap.Matcher(pc, bb, "cross")
    m.run(log=lambda *_: None)
    own = {r[2] for r in rows} | set(ta)
    upper = [(a, b) for a, b in m.ab.items() if a not in own]
    pairs = [(r[2], r[3]) for r in rows if r[3] is not None]
    ok, total = agreement(pc, bb, upper, pairs)
    for conf in ("alta", "media", "baja"):
        r = agreement(pc, bb, [p for p in upper if m.why[p][0] == conf], pairs)
        print(f"  usos en funciones de arriba con confianza {conf}: {r[0]} de {r[1]} coinciden")
    rng, ctl = random.Random(1), [0, 0]
    for _ in range(200):
        bs = [b for _, b in pairs]
        rng.shuffle(bs)
        r = agreement(pc, bb, upper, [(a, b) for (a, _), b in zip(pairs, bs)])
        ctl = [ctl[0] + r[0], ctl[1] + r[1]]
    if total:
        print(f"validación: {ok} de {total} usos coinciden ({ok / total:.1%}); control barajado {ctl[0] / ctl[1]:.1%}")
    with open(args.out, "w", encoding="utf-8") as fh:
        fh.write("a\tb\tclase\tmetodo\tevidencia\n")
        for cls, name, a, b, ev in sorted(rows, key=lambda r: r[2]):
            fh.write(f"{a:#x}\t{f'{b:#x}' if b else '-'}\t{cls}\t{name}\t{ev}\n")
        for op, name, _, _, ha, hb in cmds:
            fh.write(f"{ha:#x}\t{hb:#x}\tCGCommandList\treproducir {name}\ttabla de órdenes, código {op}\n")
    if args.doc:
        paired = sum(r[3] is not None for r in rows)
        summary = [f"- Tabla de órdenes: `{len(ta)}` entradas en los dos lados, en el mismo orden.",
                   f"- Métodos: `{len(rows)}`; con pareja en BB: `{paired}`.",
                   f"- Usos en funciones de arriba emparejadas sin estas semillas: `{ok}` de `{total}` coinciden "
                   f"(control barajado: `{ctl[0] / max(ctl[1], 1):.1%}`)."]
        with open(args.doc, "w", encoding="utf-8") as fh:
            fh.write(render(rows, pc_calls, bb_calls, summary,
                            [("DS3 PC", sha), ("BB (ELF de trabajo, `ps4flat.py`)", hashlib.sha256(dbb).hexdigest())]))
    print(f"-> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
