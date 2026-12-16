"""El mismo camino de ida y vuelta en varias zonas, a pasos de 1,5 m, para contar los saltos de detalle (#143); lo llama
routes/popping.sh. Uso: popping.py LÁMPARAS.tsv LÁMPARA,LÁMPARA…
El destino es el enemigo más lejano a entre 25 y 60 m de camino: siempre el mismo. Cada paso es el salto del menú de depuración,
así que dos pruebas pasan por los mismos puntos. Capturas cada 6 pasos de la primera ida, en OUT/popping/LÁMPARA-PASO.png."""
import math
import os
import sys
import time

import marathon as m


def length(pts):
    return sum(math.dist(a, b) for a, b in zip(pts, pts[1:]))


def path(name, a, b):  # con alturas, al contrario que marathon.way
    try:
        mesh = m.meshes.setdefault(name, None) or m.navmesh.Mesh(name)
        m.meshes[name] = mesh
        return [tuple(p) for p in mesh.path(a, b, []) or []]
    except Exception:
        return []


def shot(name):
    from PIL import Image
    os.makedirs(m.OUT + "/popping", exist_ok=True)
    Image.open(m.OUT + "/live.bmp").convert("RGB").resize((1280, 720)).save(f"{m.OUT}/popping/{name}.png")


def moves(since):  # cambios de nivel desde ese segundo, sin 2-0: ahí están los modelos recién creados, que nacen en el nivel 2
    total = {}
    for line in open(m.OUT + "/run.log", encoding="utf-8", errors="replace"):
        if "cambios de nivel:" in line and float(line.split()[0]) > since:
            for pair in line.split("nivel:")[1].split(","):
                kind, n = pair.split()
                total[kind] = total.get(kind, 0) + int(n)
    return sum(n for kind, n in total.items() if kind != "2-0"), total


def main(table, wanted):
    lamps = {int(f[0]): f for f in (l.rstrip("\n").split("\t") for l in open(table))}
    for n in map(int, wanted.split(",")):
        f = lamps[n]
        if not m.travel(f[5], f[1]):
            print(f"{n} {f[1]}: no llega")
            continue
        _, at = m.player()
        ways = [w for w in (path(f[1], at, e) for e in m.enemies(f[1]) if math.dist(at, e) < 60) if w and 25 < length(w) < 60]
        if not ways:
            print(f"{n} {f[1]}: sin camino")
            m.travel(f[6], m.DREAM)
            continue
        out = max(ways, key=length)
        m.pad("-", "-", 11000)  # que pase el informe de 10 s con la carga
        second = m.telemetry(0)[0]
        steps = []
        for a, b in zip(out, out[1:]):
            k = max(1, round(math.dist(a, b) / 1.5))
            steps += [tuple(a[j] + (b[j] - a[j]) * i / k for j in range(3)) for i in range(k)]
        for lap in range(4):
            way = steps[::-1] if lap % 2 else steps
            for i, p in enumerate(way[:-1]):
                yaw = math.degrees(math.atan2(steps[min(i + 3, len(steps) - 1)][0] - steps[i][0], steps[min(i + 3, len(steps) - 1)][2] - steps[i][2])) if lap == 0 else last
                last = yaw
                with open(m.OUT + "/debug-cmd.txt", "w") as f2:
                    f2.write(f"warp {p[0]:.2f} {p[1] + 0.1:.2f} {p[2]:.2f} {yaw:.0f}\n")
                time.sleep(0.45)
                if lap == 0 and i % 6 == 0:
                    m.pad("-", "-", 2500)
                    shot(f"{n}-{i:02d}")
        m.pad("-", "-", 11000)  # hasta el siguiente informe de 10 s
        (count, kinds), t = moves(second), m.telemetry(second)
        print(f"{n} {f[1]}: {length(out):.0f} m, dos idas y vueltas en {t[0] - second} s; {count} cambios de nivel {kinds}; "
              f"{t[1]:.1f} fps, {t[2]} tirones, libre {t[4]} y {t[5]} MB", flush=True)
        m.travel(f[6], m.DREAM)


if __name__ == "__main__":
    main(*sys.argv[1:])
