#!/usr/bin/env python3
"""Lee OUT/chrwatch.bin (bbnative --chr-watch) y busca qué campos de un enemigo cambian cuando pasa algo.

    python3 -I tools/chr/watch.py chrwatch.bin                 resumen y campos que cambian al frenar en seco
    python3 -I tools/chr/watch.py chrwatch.bin --field R:OFF   valores de un campo alrededor de cada frenazo
    python3 -I tools/chr/watch.py chrwatch.bin --series R:OFF  el campo entero, fotograma a fotograma, del primer enemigo

Regiones (R): 0 IA (lo que recibe 0x8012a85c0), 1 dueño de la IA (IA+8), 2 personaje (dueño+0x10), 3 bolsa de módulos
(personaje+0x3b0), 4+i módulo i de la bolsa (bolsa + 8·i), 36 palanca de la IA (personaje+0x58 → +0x280, o +0x80),
37 su controlador de movimiento (palanca+0xb0; punto objetivo en +0x1c0), 38 el gestor de rutas (controlador+0x790),
39 lo que cuelga de su +0x20, 40 su seguidor de caminos (gestor+0xf8: estado en +0xf0, el punto que da en +0xe0, la dirección suavizada
en +0x210; con la dirección a cero, el punto es la posición del propio personaje). La física es el módulo 13 (posición en +0x1e0, giro en +0x1d4).

Un frenazo es un fotograma sin avance entre fotogramas que avanzan más de --step mm, tras el que el enemigo arranca
despacio (menos de un tercio): el tirón del #74.
"""
import argparse
import math
import struct
import sys
from array import array
from collections import defaultdict

HDR = struct.Struct('<IIQQHHI')
PHYS = 4 + 13
POS = 0x1E0 // 4


def read(path):
    """Devuelve dt por fotograma, fotogramas mirados por enemigo y, por (enemigo, región, palabra), los cambios."""
    d = open(path, 'rb').read()
    if d[:8] != b'CHRWATCH':
        sys.exit(f'{path}: no es de --chr-watch')
    dt, seen = {}, defaultdict(list)
    changes = defaultdict(lambda: (array('I'), array('I')))  # fotogramas, valores
    at = 8
    while at + HDR.size <= len(d):
        frame, present, ai, base, region, kind, n = HDR.unpack_from(d, at)
        at += HDR.size
        if at + 4 * n * (2 if kind == 1 else 1 if kind == 0 else 0) > len(d):
            break  # el último registro, cortado al cerrar el juego
        if kind == 2:
            dt[frame] = struct.unpack('<f', struct.pack('<I', base & 0xFFFFFFFF))[0]
        elif kind == 3:
            seen[ai].append(frame)
        elif kind == 0:
            words = array('I', d[at:at + 4 * n])
            at += 4 * n
            for i, v in enumerate(words):
                f, vals = changes[(ai, region, i)]
                if not vals or vals[-1] != v:
                    f.append(frame), vals.append(v)
        elif kind == 1:
            pairs = array('I', d[at:at + 8 * n])
            at += 8 * n
            for j in range(0, len(pairs), 2):
                f, vals = changes[(ai, region, pairs[j])]
                f.append(frame), vals.append(pairs[j + 1])
        else:
            sys.exit(f'registro desconocido en {at}')
    return dt, seen, changes


def as_float(v):
    return struct.unpack('<f', struct.pack('<I', v))[0]


def value_at(fv, frame):
    f, vals = fv
    lo, hi = 0, len(f)
    while lo < hi:
        mid = (lo + hi) // 2
        if f[mid] <= frame:
            lo = mid + 1
        else:
            hi = mid
    return vals[lo - 1] if lo else None


def positions(seen, changes):
    out = {}
    for ai, frames in seen.items():
        keys = [changes.get((ai, PHYS, POS + k)) for k in range(3)]
        if not all(keys):
            continue
        out[ai] = {fr: [as_float(value_at(k, fr)) for k in keys] for fr in frames}
    return out


def brakes(pos, step_mm):
    """Fotogramas de frenazo en seco con arranque lento, por enemigo."""
    ev = {}
    for ai, p in pos.items():
        fr = sorted(p)
        st = {}
        for a, b in zip(fr, fr[1:]):
            if b == a + 1:
                st[b] = math.dist(p[a], p[b]) * 1000
        ev[ai] = [f for f in fr if st.get(f, 1) <= 0.1 and st.get(f - 1, 0) > step_mm and 0 < st.get(f + 1, 0) < step_mm / 3]
    return ev, st


def fmt(v):
    if v is None:
        return '—'
    x = as_float(v)
    if v and 1e-4 < abs(x) < 1e6 and math.isfinite(x):
        return f'{x:.4g}'
    return str(v if v < 0x80000000 else v - (1 << 32))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('file')
    ap.add_argument('--step', type=float, default=10, help='mm por fotograma de «en marcha» (10 a 60 fps, 20 a 30)')
    ap.add_argument('--top', type=int, default=30)
    ap.add_argument('--field', action='append', default=[], help='R:OFF, en hexadecimal; se puede repetir')
    ap.add_argument('--series', help='R:OFF: el campo de un enemigo, fotograma a fotograma, junto a su avance')
    ap.add_argument('--who', help='enemigo (final de su dirección) para --series')
    a = ap.parse_args()

    dt, seen, changes = read(a.file)
    pos = positions(seen, changes)
    ev, _ = brakes(pos, a.step)
    total = sum(len(v) for v in ev.values())
    print(f'{len(dt)} fotogramas; dt medio {1000 * sum(dt.values()) / max(len(dt), 1):.2f} ms; {len(seen)} enemigos mirados')
    for ai in seen:
        print(f'  {ai:x}: {len(seen[ai])} fotogramas, {len(ev.get(ai, []))} frenazos')

    def key(s):
        r, o = s.split(':')
        return int(r), int(o, 16) // 4

    if a.series:
        r, w = key(a.series)
        ai = next((x for x in pos if a.who and f'{x:x}'.endswith(a.who)), max(pos, key=lambda x: len(ev.get(x, []))))
        fv = changes.get((ai, r, w))
        p = pos[ai]
        fr = sorted(p)
        for x, y in zip(fr, fr[1:]):
            mark = '  ← frenazo' if y in ev.get(ai, []) else ''
            print(f'{y}  {math.dist(p[x], p[y]) * 1000:6.1f} mm  {fmt(value_at(fv, y)) if fv else "—"}{mark}')
        return

    for s in a.field:
        r, w = key(s)
        print(f'\n{s}:')
        for ai, es in ev.items():
            fv = changes.get((ai, r, w))
            for e in es[:6]:
                vals = ' '.join(fmt(value_at(fv, f)) if fv else '—' for f in range(e - 4, e + 5))
                print(f'  {ai & 0xFFFF:04x} {e}: {vals}')
    if a.field:
        return

    if not total:
        print('Sin frenazos: nada que comparar.')
        return
    rows = []
    for (ai, r, w), (f, _) in changes.items():
        frames = seen.get(ai)
        es = ev.get(ai)
        if not frames or not es or len(f) < 2:
            continue
        fs = set(f[1:])
        hits = sum(1 for e in es if fs & {e - 1, e, e + 1})
        rows.append(((r, w), hits, len(es), len(fs) / len(frames)))
    agg = defaultdict(lambda: [0, 0, 0.0, 0])
    for k, h, n, bg in rows:
        g = agg[k]
        g[0] += h
        g[1] += n
        g[2] += bg
        g[3] += 1
    out = []
    for (r, w), (h, n, bg, m) in agg.items():
        hr, bg = h / n, bg / m
        if hr < 0.5:
            continue
        out.append((hr - 3 * bg, r, w, hr, bg, h, n))
    out.sort(reverse=True)
    print(f'\nCampos que cambian en el frenazo (±1 fotograma), de {total} frenazos; «fondo»: fotogramas en que cambia sin frenazo')
    print('región:desplaz.   en frenazos   fondo')
    for score, r, w, hr, bg, h, n in out[:a.top]:
        print(f'{r:2d}:{w * 4:04x}          {h:3d}/{n:<3d} {100 * hr:4.0f} %   {100 * bg:5.1f} %')


if __name__ == '__main__':
    main()
