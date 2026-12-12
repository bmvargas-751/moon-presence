#!/usr/bin/env python3
"""Caminos por la malla de navegación del juego (#112): la que usan los enemigos, en map/MAPA/MAPA.nvmhktbnd.dcx.

Uso: python3 -I tools/nav/navmesh.py info MAPA                       trozos, caras y caja de la malla
     python3 -I tools/nav/navmesh.py path MAPA X,Y,Z X,Y,Z [--step M] [--avoid x,z;x,z]   puntos x,z para walk.py;
                                                       --avoid: sitios donde se atascó, que el camino evita si puede
     python3 -I tools/nav/navmesh.py near MAPA X,Y,Z                    la cara más cercana y a qué altura
     python3 -I tools/nav/navmesh.py where MAPA X,Y,Z                   dónde está: lo que tiene nombre cerca, en el .msb

Cada trozo es un hkx binario de Havok 2014 (hk_2014.1.0-r1) con un hkaiNavMesh: caras (16 bytes: primera arista,
número de aristas…), aristas (20 bytes: vértices a y b, arista y cara de enfrente) y vértices (x, y, z, w). Las
coordenadas son las del mapa, las mismas que el .msb y player.txt. Los trozos se unen por las aristas de borde que
se solapan. Lee el juego de BB_GAME (como host/run.sh); no deja nada en el repo.
"""
import heapq
import math
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "flow"))
import formats  # noqa: E402

GAME = os.environ.get("BB_GAME", "/mnt/d/Emulation/roms/ps4/Bloodborne/CUSA00900")
NONE = 0xFFFFFFFF


def hkx_navmesh(d):
    """Vértices, caras y aristas del hkaiNavMesh de un hkx binario de 64 bits."""
    if d[:8] != b"\x57\xe0\xe0\x57\x10\xc0\xc0\x10":
        raise ValueError("no es un hkx binario")
    nsec = struct.unpack_from("<i", d, 0x14)[0]
    off = 0x40 + struct.unpack_from("<H", d, 0x3E)[0]
    secs = []
    for _ in range(nsec):
        name = d[off:off + 20].split(b"\0")[0].decode()
        secs.append((name, *struct.unpack_from("<7I", d, off + 20)))
        off += 0x40
    names, o = {}, secs[0][1]
    while o < secs[0][1] + secs[0][7] and d[o:o + 4] != b"\xff\xff\xff\xff":
        o += 5
        s = d[o:d.index(b"\0", o)].decode()
        names[o - secs[0][1]] = s
        o += len(s) + 1
    _, base, lf, gf, vf, ex, _, _ = next(s for s in secs if s[0] == "__data__")
    fix = {}
    for o in range(base + lf, base + gf, 8):
        s, t = struct.unpack_from("<II", d, o)
        if s != NONE:
            fix[s] = t
    obj = None
    for o in range(base + vf, min(base + ex, len(d) - 11), 12):  # acaba en el relleno de 0xFF
        s, _, n = struct.unpack_from("<III", d, o)
        if s == NONE:
            break
        if names.get(n) == "hkaiNavMesh":
            obj = s
    if obj is None:
        return None

    def array(at, stride, fmt):
        n = struct.unpack_from("<i", d, base + obj + at + 8)[0]
        if not n:
            return []
        p = base + fix[obj + at]
        return [struct.unpack_from(fmt, d, p + i * stride) for i in range(n)]
    faces = array(0x10, 16, "<iihh")         # primera arista, primera de usuario, aristas, de usuario
    edges = array(0x20, 20, "<iiIIB")        # a, b, arista de enfrente, cara de enfrente, indicadores
    verts = [v[:3] for v in array(0x30, 16, "<4f")]
    return verts, faces, edges


class Mesh:
    def __init__(self, map_name):
        path = f"{GAME}/dvdroot_ps4/map/{map_name}/{map_name}.nvmhktbnd.dcx"
        self.pieces = []
        for name, data in sorted(formats.bnd4(formats.dcx(path)).items()):
            m = hkx_navmesh(data)
            if m:
                self.pieces.append((name, *m))
        # caras: (trozo, índice) -> polígono y centro; vecinas por arista interior o por borde compartido
        self.poly, self.center, self.next = {}, {}, {}
        border = {}
        for p, (_, verts, faces, edges) in enumerate(self.pieces):
            for f, (first, _, n, _) in enumerate(faces):
                pts = [verts[edges[first + i][0]] for i in range(n)]
                key = (p, f)
                self.poly[key] = pts
                self.center[key] = tuple(sum(c[i] for c in pts) / n for i in range(3))
                self.next[key] = []
                for i in range(n):
                    a, b, _, of, _ = edges[first + i]
                    va, vb = verts[a], verts[b]
                    if of != NONE and of < len(faces):
                        self.next[key].append(((p, of), va, vb))
                    else:
                        k = (round(va[0], 1), round(va[1], 1), round(va[2], 1), round(vb[0], 1), round(vb[1], 1), round(vb[2], 1))
                        border[k] = (key, va, vb)
        # bordes de trozos distintos que se solapan (los vértices no siempre coinciden): misma recta, a menos de 0,2 m,
        # y al menos 0,3 m en común; se buscan por celdas de 2 m
        cells = {}
        for k, (key, va, vb) in border.items():
            for c in {(int(math.floor(v[0] / 2)), int(math.floor(v[2] / 2))) for v in (va, vb, mid3(va, vb))}:
                cells.setdefault(c, []).append((key, va, vb))
        done = set()
        for group in cells.values():
            for i, (k1, a1, b1) in enumerate(group):
                for k2, a2, b2 in group[i + 1:]:
                    if k1[0] == k2[0] or (k1, k2) in done:
                        continue
                    shared = overlap(a1, b1, a2, b2)
                    if shared:
                        done.add((k1, k2)), done.add((k2, k1))
                        self.next[k1].append((k2, *shared))
                        self.next[k2].append((k1, *shared))

    def inside(self, x, y, z):
        """Todas las caras que contienen (x, z) a menos de 4 m de altura (puede haber copias de la malla)."""
        return [k for k, pts in self.poly.items() if contains(pts, x, z) and abs(height(pts, x, z) - y) < 4]

    def near(self, x, y, z):
        """La cara que contiene (x, z) más cerca en altura de y; si ninguna, la de centro más cercano."""
        best, inside = None, None
        for key, pts in self.poly.items():
            if contains(pts, x, z):
                h = abs(height(pts, x, z) - y)
                if inside is None or h < inside[0]:
                    inside = (h, key)
        if inside and inside[0] < 4:
            return inside[1]
        for key, c in self.center.items():
            dist = math.dist((x, y, z), c)
            if best is None or dist < best[0]:
                best = (dist, key)
        return best[1]

    def path(self, start, goal, avoid=()):
        """A* entre caras, por los puntos medios de las aristas que se cruzan."""
        starts, goals = self.inside(*start) or [self.near(*start)], set(self.inside(*goal) or [self.near(*goal)])
        seen = {a: (0.0, None, start) for a in starts}
        todo = [(math.dist(start, goal), 0.0, a) for a in starts]
        b = None
        while todo:
            _, cost, key = heapq.heappop(todo)
            if key in goals:
                b = key
                break
            if cost > seen[key][0]:
                continue
            here = seen[key][2]
            for nxt, va, vb in self.next[key]:
                mid = tuple((va[i] + vb[i]) / 2 for i in range(3))
                c = cost + math.dist(here, mid)
                if any(math.hypot(mid[0] - ax, mid[2] - az) < 1.5 or math.hypot(self.center[nxt][0] - ax, self.center[nxt][2] - az) < 1.5
                       for ax, az in avoid):
                    c += 50  # donde se atascó: un mueble u otra cosa que la malla no tiene
                if nxt not in seen or c < seen[nxt][0]:
                    seen[nxt] = (c, key, mid)
                    heapq.heappush(todo, (c + math.dist(mid, goal), c, nxt))
        if b is None:
            return None
        # de cada cara del camino, su centro y el punto medio por el que se entra: lejos de los bordes, donde suele
        # haber muebles y esquinas (la malla no está erosionada: llega hasta la pared)
        pts, key = [goal], b
        while seen[key][1] is not None:
            if key != b:
                pts.append(self.center[key])
            pts.append(seen[key][2])
            key = seen[key][1]
        pts.append(start)
        return pts[::-1]


def mid3(a, b):
    return tuple((a[i] + b[i]) / 2 for i in range(3))


def overlap(a1, b1, a2, b2):
    """El tramo común de dos aristas casi en la misma recta (en planta, y con poca diferencia de altura), o None."""
    dx, dz = b1[0] - a1[0], b1[2] - a1[2]
    n = math.hypot(dx, dz)
    if n < 1e-3:
        return None
    ux, uz = dx / n, dz / n
    side = lambda p: abs((p[0] - a1[0]) * uz - (p[2] - a1[2]) * ux)
    if side(a2) > 0.2 or side(b2) > 0.2 or abs(mid3(a1, b1)[1] - mid3(a2, b2)[1]) > 1.0:
        return None
    t = lambda p: (p[0] - a1[0]) * ux + (p[2] - a1[2]) * uz
    lo, hi = max(0.0, min(t(a2), t(b2))), min(n, max(t(a2), t(b2)))
    if hi - lo < 0.3:
        return None
    at = lambda s: (a1[0] + ux * s, a1[1] + (b1[1] - a1[1]) * s / n, a1[2] + uz * s)
    return at(lo), at(hi)


def contains(pts, x, z):
    inside, j = False, len(pts) - 1
    for i in range(len(pts)):
        xi, zi, xj, zj = pts[i][0], pts[i][2], pts[j][0], pts[j][2]
        if (zi > z) != (zj > z) and x < (xj - xi) * (z - zi) / (zj - zi) + xi:
            inside = not inside
        j = i
    return inside


def height(pts, x, z):
    w = [1 / (math.hypot(p[0] - x, p[2] - z) + 1e-3) for p in pts]
    return sum(p[1] * k for p, k in zip(pts, w)) / sum(w)


def thin(pts, step):
    """Un punto cada step metros como mucho, y siempre el último."""
    out = [pts[0]]
    for p in pts[1:-1]:
        if math.hypot(p[0] - out[-1][0], p[2] - out[-1][2]) >= step:
            out.append(p)
    return out + [pts[-1]]


# Nombres de mapas y de las palabras que más salen en los nombres internos del .msb, para leerlos de un vistazo
MAPS = {"m21_00": "Sueño del Cazador", "m24_01": "Yharnam central (con la clínica de Iosefka)"}  # comprobados; los demás, por su número
WORDS = [("診療所", "clínica"), ("扉", "puerta"), ("両開き", "doble"), ("出口", "salida"), ("鉄格子", "verja"), ("庭", "patio"),
         ("猟犬", "bestia"), ("広間", "sala"), ("復活ポイント", "reaparición"), ("スタート直後", "del principio"), ("裏", "trasera"),
         ("階段", "escalera"), ("梯子", "escalera de mano"), ("エレベーター", "ascensor"), ("橋", "puente"), ("墓地", "cementerio"),
         ("下水", "alcantarilla"), ("森", "bosque"), ("レバー", "palanca"), ("接続", "paso"), ("霧壁", "niebla"), ("ワープ", "salto"),
         ("配置位置", "colocación"), ("領域", "zona"), ("巡回", "ronda"), ("2F", "1.ª planta"), ("1F", "planta baja"), ("奥", "fondo"),
         ("外", "fuera"), ("内", "dentro"), ("手前", "antes"), ("侵入", "entrada"), ("チュートリアル", "tutorial")]


def plain(name):
    for jp, es in WORDS:
        name = name.replace(jp, " " + es + " ")
    return " ".join(name.replace("_", " ").split())


def where(map_name, x, y, z, n=5):
    d = formats.dcx(f"{GAME}/dvdroot_ps4/map/MapStudio/{map_name}.msb.dcx")
    named = [(math.dist((x, y, z), p), k, nm, p) for k, nm, _, p in formats.msb(d)
             if nm and not nm.startswith(("SFX", "Sound", "環境音", "wind", "風", "m2", "m3", "h2", "h3", "n2", "n3", "c", "o", "【"))]
    named.sort()
    place = MAPS.get(map_name[:6], map_name)
    return f"{map_name}, {place}; cerca: " + "; ".join(f"{plain(nm)} ({nm}) a {dist:.1f} m" for dist, _, nm, _ in named[:n])


def point(s):
    return tuple(float(v) for v in s.split(","))


def main(argv):
    if len(argv) < 2 or argv[0] not in ("info", "path", "near", "where"):
        print(__doc__)
        return 2
    if argv[0] == "where":
        print(where(argv[1], *point(argv[2])))
        return 0
    mesh = Mesh(argv[1])
    if argv[0] == "info":
        allv = [v for _, verts, _, _ in mesh.pieces for v in verts]
        links = sum(1 for k in mesh.next for n in mesh.next[k] if n[0][0] != k[0])
        print(f"{argv[1]}: {len(mesh.pieces)} trozos, {len(mesh.poly)} caras, {links} pasos entre trozos")
        print("caja: x %.1f…%.1f, y %.1f…%.1f, z %.1f…%.1f" % tuple(f(v[i] for v in allv) for i in range(3) for f in (min, max)))
        return 0
    if argv[0] == "near":
        key = mesh.near(*point(argv[2]))
        print(f"cara {key[1]} del trozo {mesh.pieces[key[0]][0]}, centro %.1f,%.1f,%.1f" % mesh.center[key])
        return 0
    step = float(argv[argv.index("--step") + 1]) if "--step" in argv else 2.0
    avoid = [point(a) for a in argv[argv.index("--avoid") + 1].split(";") if a] if "--avoid" in argv else []
    pts = mesh.path(point(argv[2]), point(argv[3]), avoid)
    if not pts:
        print("sin camino por la malla", file=sys.stderr)
        return 1
    print(" ".join("%.1f,%.1f" % (p[0], p[2]) for p in thin(pts[1:], step)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
