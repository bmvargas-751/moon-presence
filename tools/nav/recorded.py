#!/usr/bin/env python3
"""Un recorrido grabado jugando (#112) a un recorrido de host/test/route.sh.

Uso: python3 -I tools/nav/recorded.py out/route-rec.tsv NOMBRE --save PARTIDA [--every M] [--from S] [--to S]
     Escribe host/test/routes/NOMBRE.sh. PARTIDA: la copia de la que se parte (dream, zone, zone2…, como live.sh),
     guardada justo donde empezó la grabación. --every: un punto cada M metros (4). --from/--to: solo ese tramo, en
     segundos del registro.

route-rec.tsv sale de bbnative con --record-route o de «Grabar recorrido» en el menú de depuración (L3 + R3): una línea
por metro andado, por cambio de mapa y por cada pulsación de A / ✕ («segundos mapa X Y Z grados [interactuar]»).
Solo lleva coordenadas: el recorrido se puede guardar en el repo.
"""
import math
import os
import sys


def main(argv):
    if len(argv) < 2 or "--save" not in argv:
        print(__doc__)
        return 2
    src, name = argv[0], argv[1]
    opt = lambda k, d: type(d)(argv[argv.index(k) + 1]) if k in argv else d
    save, every, t0, t1 = opt("--save", ""), opt("--every", 4.0), opt("--from", 0.0), opt("--to", 1e12)
    rows = []
    for line in open(src, encoding="utf-8"):
        f = line.rstrip("\n").split("\t")
        if len(f) >= 6 and t0 <= float(f[0]) <= t1:
            rows.append((float(f[0]), f[1], float(f[2]), float(f[3]), float(f[4]), len(f) > 6 and f[6] == "interactuar"))
    # las pulsaciones antes del primer paso son las del título (o las de --input de live.sh): al repetir, sobran
    moved = next((i for i, r in enumerate(rows) if math.hypot(r[2] - rows[0][2], r[4] - rows[0][4]) > 0.5), len(rows))
    rows = [r if i >= moved else r[:5] + (False,) for i, r in enumerate(rows)]
    if not rows:
        print("no hay puntos en ese tramo", file=sys.stderr)
        return 1
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "..", "..", "host", "test", "routes", name + ".sh")
    maps = sorted({r[1] for r in rows}, key=[r[1] for r in rows].index)
    body = [f"# Grabado jugando (tools/nav/recorded.py, {os.path.basename(src)}): {len(rows)} puntos, {rows[-1][0] - rows[0][0]:.0f} s,",
            f"# por {', '.join(maps)}. Parte de la copia «{save}», guardada donde empezó la grabación.",
            f'play {save} "$@"', f"wait_map {rows[0][1]}"]
    last, cur_map, n = None, rows[0][1], 0
    for i, (t, m, x, y, z, act) in enumerate(rows):
        if m != cur_map:
            body += ['go "- - 3000"', f"wait_map {m}", f"shot {n:02d}-{m}"]
            cur_map, last, n = m, None, n + 1
            continue
        far = last is None or math.hypot(x - last[0], z - last[2]) >= every
        if act or far or i == len(rows) - 1:
            body.append(f"goto {x:.2f} {y:.2f} {z:.2f}")
            last = (x, y, z)
        if act:
            body += ['go "- cross 150" "- - 3000"', f"shot {n:02d}-interactuar"]
            n += 1
    body.append(f"look; shot {n:02d}-fin")
    open(out, "w", encoding="utf-8").write("\n".join(body) + "\n")
    print(f"{out}: {sum(1 for b in body if b.startswith('goto'))} puntos, {sum(r[5] for r in rows)} pulsaciones, {len(maps)} mapas")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
