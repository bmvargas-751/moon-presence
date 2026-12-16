"""Quieto en una lámpara: la cámara gira a un lado y vuelve, 6 veces; luego, dos metros adelante y atrás, 6 veces. Cuenta los saltos
de detalle de cada tanda (#143). Lo llama routes/popping-turn.sh. Uso: popping_turn.py LÁMPARAS.tsv LÁMPARA,LÁMPARA…"""
import re
import sys

import marathon as m

LINE = re.compile(r"cambios de nivel: (.*?); recién aparecidos (\d+); texturas grandes: pedidas (\d+), soltadas (\d+)")


def reports():
    rows = []
    for line in open(m.OUT + "/run.log", encoding="utf-8", errors="replace"):
        if hit := LINE.search(line):
            rows.append([sum(int(x.split()[-1]) for x in hit[1].split(", ")), *map(int, hit.groups()[1:])])
    return rows


def batch(name, orders):
    m.pad("-", "-", 10500)  # que pase el informe de 10 s con lo anterior
    first = len(reports())
    for order in orders * 6:
        m.pad(*order)
    m.pad("-", "-", 10500)
    seen, fresh, up, down = map(sum, zip(*reports()[first:]))
    print(f"{name}: {seen} cambios a la vista, {fresh} recién aparecidos; texturas grandes: {up} pedidas, {down} soltadas", flush=True)


def main(tsv, wanted):
    lamps = {f[0]: f for f in (line.rstrip("\n").split("\t") for line in open(tsv, encoding="utf-8"))}
    for n in wanted.split(","):
        f = lamps[n]
        if not m.travel(f[5], f[1]):
            print(f"{n} {f[1]}: no llega")
            continue
        batch(f"{n} quieto", [("-", "-", 1000)])
        batch(f"{n} girar", [("-", "-", 900, 100, 0), ("-", "-", 900, -100, 0)])
        batch(f"{n} 2 m", [("w", "-", 600), ("s", "-", 600)])
        m.travel(f[6], m.DREAM)


if __name__ == "__main__":
    main(*sys.argv[1:])
