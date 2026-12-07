#!/usr/bin/env python3
"""Empareja funciones y vtables entre dos ejecutables exportados con ExportFeatures.java.

Dos modos:
  --mode cross  compiladores distintos (DS3 PC, MSVC <-> DS3 PS4, clang). Anclas: conjuntos
                de cadenas únicos en los dos lados. Después, vtables y grafo de llamadas.
  --mode same   mismo compilador (DS3 PS4 <-> BB). Anclas: además, huellas de instrucciones
                únicas («shape»: mnemónicos + registros + constantes pequeñas).

Propagación, en rondas hasta que no sale nada nuevo:
  1. vtables: una vtable A se empareja con la vtable B del otro lado en la que caen más
     ranuras ya emparejadas (y sin empate). Sus ranuras se alinean con programación dinámica:
     la ABI Itanium (PS4) pone dos destructores donde MSVC pone uno, así que puede haber huecos.
  2. llamadas: los callees de dos funciones emparejadas se alinean igual, en orden de aparición.
  3. firmas: el conjunto de callees (o de callers) ya emparejados, si es único en los dos lados.
  0. (antes de las rondas) forma de las vtables: cada ranura se resume en «virtual pura» o en
     cuántas vtables comparten ese destino (1, 2-3, 4-9, 10-29, 30+: refleja la herencia). Una
     firma única en los dos lados empareja las dos vtables. Entre MSVC e Itanium, los dos
     destructores de Itanium cuentan como uno. En DS3 PC <-> DS3 PS4 coincide con 38 de 39 vtables
     ya emparejadas por votos.
  4. orden: entre dos pares seguros consecutivos que guardan el orden de direcciones en los dos
     lados, las funciones sin pareja del hueco se alinean por orden (el enlazador deja juntas las
     funciones de un mismo .cpp). En DS3 PS4 <-> BB, de 25.013 a 30.103 pares con la misma precisión.
     Solo en «same»: entre compiladores la precisión de «baja» caía de 95,4 % a 90,3 % (8 semillas).
Cada par lleva su motivo y una confianza (alta, media, baja). Un par contradicho por otro de
más confianza se descarta.

Solo lee los TSV (fuera del repo) y escribe TSV (fuera del repo).

Validación (--holdout 0.2): esconde al azar ese porcentaje de las anclas por cadenas, empareja sin
ellas y cuenta cuántas recupera bien o mal cada nivel de confianza. Es la precisión medida.

Uso:
  python3 -I gxmap.py --mode cross --a ~/bb-work/ds3pc/export --b ~/bb-work/ds3ps4/export --out ~/bb-work/map/pc-ps4
"""
import argparse
import bisect
import collections
import csv
import os
import random
import sys

csv.field_size_limit(1 << 30)

CONF = {"alta": 3, "media": 2, "baja": 1}
MIN_STRING_LEN = 5
PURE = ("_purecall", "__cxa_pure_virtual", "purecall")


class Func:
    __slots__ = ("addr", "name", "size", "ninstr", "shape", "loose", "callees", "imports", "vcalls", "vjumps",
                 "strings", "pm4")

    def __init__(self, row):
        self.addr = int(row["addr"], 16)
        self.name = row["name"]
        self.size = int(row["size"])
        self.ninstr = int(row.get("ninstr") or 0)
        self.shape = row.get("shape", "")
        self.loose = row.get("loose", "")
        self.callees = [int(x, 16) for x in row["callees"].split(",") if x]
        self.imports = frozenset(x for x in row["imports"].split(",") if x)
        self.vcalls = tuple(x for x in row["vcalls"].split(",") if x)
        self.vjumps = tuple(x for x in (row.get("vjumps") or "").split(",") if x)
        self.strings = frozenset(s for s in row["strings"].split("|") if len(s.removeprefix("u:")) >= MIN_STRING_LEN)
        self.pm4 = frozenset(x for x in (row.get("pm4") or "").split(",") if x)


class Side:
    def __init__(self, folder):
        self.folder = folder
        self.funcs = {}
        with open(os.path.join(folder, "functions.tsv"), encoding="utf-8", newline="") as fh:
            for row in csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE):
                f = Func(row)
                self.funcs[f.addr] = f
        self.vtables = collections.OrderedDict()  # dirección -> (clase, [destinos])
        path = os.path.join(folder, "vtables.tsv")
        if os.path.exists(path):
            with open(path, encoding="utf-8", newline="") as fh:
                for row in csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE):
                    vt = int(row["vtable"], 16)
                    entry = self.vtables.setdefault(vt, (row["clase"], []))
                    entry[1].append(int(row["destino"], 16))
        self.slots_of = collections.defaultdict(list)  # función -> [(vtable, ranura)]
        for vt, (_, slots) in self.vtables.items():
            for i, t in enumerate(slots):
                self.slots_of[t].append((vt, i))

    def is_pure(self, addr):
        if addr == self.pure_slot:
            return True
        f = self.funcs.get(addr)
        if f is None:
            return False
        return any(p in f.name for p in PURE) or any(p in i for i in f.imports for p in PURE)

    @property
    def pure_slot(self):
        """El destino de ranura más repetido, si lo es con mucho: el manejador de virtuales puras.
        Hace falta en un PE sin nombres (peexport.py), donde «_purecall» no tiene nombre."""
        if not hasattr(self, "_pure_slot"):
            cnt = collections.Counter(t for _, slots in self.vtables.values() for t in slots).most_common(2)
            self._pure_slot = cnt[0][0] if cnt and (len(cnt) == 1 or cnt[0][1] > 2 * cnt[1][1]) else None
        return self._pure_slot


def unique_index(side, key):
    idx = collections.defaultdict(list)
    for f in side.funcs.values():
        k = key(f)
        if k:
            idx[k].append(f.addr)
    return {k: v[0] for k, v in idx.items() if len(v) == 1}


class Matcher:
    def __init__(self, a, b, mode, holdout_fraction=0.0, seed=1):
        self.a, self.b, self.mode = a, b, mode
        self.ab, self.ba = {}, {}
        self.why = {}
        self.holdout_fraction, self.seed, self.holdout = holdout_fraction, seed, {}
        self.shapes = {}

    def add(self, fa, fb, conf, why):
        """Añade un par si no choca con uno de igual o más confianza. Devuelve True si es nuevo."""
        if fa not in self.a.funcs or fb not in self.b.funcs:
            return False
        old_b, old_a = self.ab.get(fa), self.ba.get(fb)
        if old_b == fb:
            return False
        for old in ((fa, old_b), (old_a, fb)):
            if old[0] is not None and old[1] is not None and CONF[self.why[old][0]] >= CONF[conf]:
                return False
        for old in ((fa, old_b), (old_a, fb)):
            if old[0] is not None and old[1] is not None:
                self.ab.pop(old[0], None)
                self.ba.pop(old[1], None)
                self.why.pop(old, None)
        self.ab[fa], self.ba[fb] = fb, fa
        self.why[(fa, fb)] = (conf, why)
        return True

    # --- Anclas
    def anchor_seeds(self, path):
        """Pares ya comprobados (columnas a y b en hexadecimal, p. ej. cg2.tsv): confianza alta."""
        n = 0
        with open(path, encoding="utf-8", newline="") as fh:
            for row in csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE):
                if row["b"] != "-":
                    n += self.add(int(row["a"], 16), int(row["b"], 16), "alta", f"semilla: {row['metodo']}")
        return n

    def anchor_strings(self):
        key = lambda f: f.strings if f.strings else None  # noqa: E731
        ua, ub = unique_index(self.a, key), unique_index(self.b, key)
        n = 0
        pairs = sorted((fa, ub[k]) for k, fa in ua.items() if k in ub)
        if self.holdout_fraction:
            # Validación: se esconde una parte de las anclas y se mira si la propagación las recupera.
            rng = random.Random(self.seed)
            hidden = set(rng.sample(range(len(pairs)), int(len(pairs) * self.holdout_fraction)))
            self.holdout = {pairs[i][0]: pairs[i][1] for i in hidden}
            pairs = [p for i, p in enumerate(pairs) if i not in hidden]
        for fa, fb in pairs:
            n += self.add(fa, fb, "alta", "cadenas únicas")
        return n

    def evaluate_holdout(self):
        """{confianza: [aciertos, fallos]} sobre las anclas escondidas que la propagación volvió a emparejar."""
        res = collections.defaultdict(lambda: [0, 0])
        for fa, fb in self.holdout.items():
            if fa in self.ab:
                conf = self.why[(fa, self.ab[fa])][0]
                res[conf][0 if self.ab[fa] == fb else 1] += 1
            elif fb in self.ba:
                res[self.why[(self.ba[fb], fb)][0]][1] += 1
        return dict(res)

    def anchor_platform(self):
        """Mismo SDK de sistema (PS4 <-> PS4): combinación única de imports del sistema y paquetes PM4.
        Solo cuenta si lleva algo más que libc (un import sce* o un paquete PM4) y si se parecen."""
        def key(f):
            sysimp = frozenset(i for i in f.imports if i.startswith("sce"))
            if not sysimp and not f.pm4:
                return None
            k = (frozenset(f.imports), f.pm4)
            return k if len(k[0]) + len(k[1]) >= 2 else None
        ua, ub = unique_index(self.a, key), unique_index(self.b, key)
        n = 0
        for k, fa in ua.items():
            fb = ub.get(k)
            if fb is not None and fa not in self.ab and fb not in self.ba and self.similar(fa, fb) >= 0.5:
                n += self.add(fa, fb, "media", "imports del sistema y PM4 únicos")
        return n

    def anchor_shapes(self):
        n = 0
        for field, conf in (("shape", "alta"), ("loose", "media")):
            key = lambda f, field=field: getattr(f, field) if f.ninstr >= 12 else None  # noqa: E731
            ua, ub = unique_index(self.a, key), unique_index(self.b, key)
            for k, fa in ua.items():
                if k in ub and fa not in self.ab and ub[k] not in self.ba:
                    n += self.add(fa, ub[k], conf, f"huella «{field}» única")
        return n

    # --- Similitud de dos funciones sin emparejar (0..1)
    def similar(self, fa, fb):
        x, y = self.a.funcs.get(fa), self.b.funcs.get(fb)
        if x is None or y is None:
            return 0.0
        if self.a.is_pure(fa) and self.b.is_pure(fb):
            return 1.0
        if self.a.is_pure(fa) != self.b.is_pure(fb):
            return 0.0
        if self.mode == "same" and x.shape == y.shape:
            return 1.0

        def jaccard(p, q, weight):
            if not p and not q:
                return weight / 2  # sin datos en ninguno de los dos: neutro
            return weight * len(p & q) / len(p | q)

        s = 0.3 * min(x.size, y.size) / max(x.size, y.size, 1)
        nc_a, nc_b = len(x.callees), len(y.callees)
        s += 0.2 * (1.0 - abs(nc_a - nc_b) / max(nc_a, nc_b, 1))
        s += jaccard(x.strings, y.strings, 0.2)
        # Desplazamientos de las llamadas virtuales: dependen del diseño de las clases, no del compilador.
        s += jaccard(set(x.vcalls), set(y.vcalls), 0.15)
        # Imports: comparables con el mismo SDK de sistema (PS4 <-> PS4); entre PC y PS4, neutro.
        s += jaccard(x.imports | x.pm4, y.imports | y.pm4, 0.15) if self.mode == "same" else 0.075
        return s

    def score(self, fa, fb):
        if self.ab.get(fa) == fb:
            return 4.0
        if fa in self.ab or fb in self.ba:
            return -4.0
        return self.similar(fa, fb)

    def align(self, xs, ys, gap=-0.6):
        """Needleman-Wunsch sobre dos listas de funciones. Devuelve [(i, j)] alineados."""
        n, m = len(xs), len(ys)
        if n * m > 250_000:
            return []
        dp = [[0.0] * (m + 1) for _ in range(n + 1)]
        bt = [[0] * (m + 1) for _ in range(n + 1)]
        for i in range(1, n + 1):
            dp[i][0], bt[i][0] = i * gap, 1
        for j in range(1, m + 1):
            dp[0][j], bt[0][j] = j * gap, 2
        for i in range(1, n + 1):
            for j in range(1, m + 1):
                best, how = dp[i - 1][j - 1] + self.score(xs[i - 1], ys[j - 1]), 0
                if dp[i - 1][j] + gap > best:
                    best, how = dp[i - 1][j] + gap, 1
                if dp[i][j - 1] + gap > best:
                    best, how = dp[i][j - 1] + gap, 2
                dp[i][j], bt[i][j] = best, how
        out, i, j = [], n, m
        while i > 0 or j > 0:
            how = bt[i][j]
            if i > 0 and j > 0 and how == 0:
                out.append((i - 1, j - 1))
                i, j = i - 1, j - 1
            elif i > 0 and (j == 0 or how == 1):
                i -= 1
            else:
                j -= 1
        return out[::-1]

    # --- Vtables
    def vtable_shapes(self):
        """{vtable_a: vtable_b} por la forma de la vtable (ver el punto 0 de la cabecera)."""
        def shapes(side, ndtor):
            pop = collections.Counter(t for _, slots in side.vtables.values() for t in set(slots))

            def tok(t):
                if side.is_pure(t):
                    return "P"
                c = pop[t]
                return "1" if c == 1 else "2" if c <= 3 else "3" if c <= 9 else "4" if c <= 29 else "5"
            idx = collections.defaultdict(list)
            for vt, (_, slots) in side.vtables.items():
                if len(slots) < ndtor:
                    continue
                key = ("D",) + tuple(tok(t) for t in slots[ndtor:])
                if len(key) >= 3:
                    idx[key].append(vt)
            return {k: v[0] for k, v in idx.items() if len(v) == 1}
        # MSVC (lado A en cross) tiene un destructor virtual; Itanium (PS4), dos.
        da, db = (1, 2) if self.mode == "cross" else (1, 1)
        ua, ub = shapes(self.a, da), shapes(self.b, db)
        return {ua[k]: ub[k] for k in ua if k in ub}

    def match_vtables(self):
        """{vtable_a: (vtable_b, votos, alineación)} con la mejor vtable del otro lado, sin empate."""
        votes = collections.defaultdict(collections.Counter)
        for vt, (_, slots) in self.a.vtables.items():
            for t in slots:
                tb = self.ab.get(t)
                if tb is None or self.a.is_pure(t) or len(self.a.slots_of[t]) > 3:
                    continue  # una función repetida en muchas vtables (base, ICF) no decide nada
                for vb, _ in self.b.slots_of.get(tb, ()):
                    votes[vt][vb] += 1
        result = {}
        taken = collections.Counter()
        for vt, cnt in votes.items():
            (best, n1), *rest = cnt.most_common(2) + [(None, 0)]
            n2 = rest[0][1] if rest else 0
            if n1 >= 1 and n1 > n2:
                result[vt] = (best, n1)
                taken[best] += 1
        result = {vt: v for vt, v in result.items() if taken[v[0]] == 1}
        used = {v[0] for v in result.values()}
        for va, vb in self.shapes.items():
            if va not in result and vb not in used:
                result[va] = (vb, 1)  # un voto: las ranuras salen con confianza baja
                used.add(vb)
        return result

    def propagate_vtables(self, matched):
        n = 0
        for vt, (vb, votes) in matched.items():
            xs, ys = self.a.vtables[vt][1], self.b.vtables[vb][1]
            for i, j in self.align(xs, ys):
                fa, fb = xs[i], ys[j]
                if fa in self.ab or fb in self.ba or self.a.is_pure(fa) or self.b.is_pure(fb):
                    continue
                if len(self.a.slots_of[fa]) > 3 or len(self.b.slots_of[fb]) > 3:
                    continue
                sim = self.similar(fa, fb)
                conf = "media" if votes >= 2 and sim >= 0.5 else "baja"
                if sim >= 0.35:
                    n += self.add(fa, fb, conf, f"ranura {i}<->{j} de vtables emparejadas ({votes} votos)")
        return n

    def propagate_calls(self):
        n = 0
        for fa, fb in list(self.ab.items()):
            xa, xb = self.a.funcs.get(fa), self.b.funcs.get(fb)
            if not xa or not xb or not xa.callees or not xb.callees:
                continue
            for i, j in self.align(xa.callees, xb.callees):
                ca, cb = xa.callees[i], xb.callees[j]
                if ca in self.ab or cb in self.ba:
                    continue
                sim = self.similar(ca, cb)
                if sim >= 0.6:
                    conf = "media" if CONF[self.why[(fa, fb)][0]] >= 2 and sim >= 0.75 else "baja"
                    n += self.add(ca, cb, conf, f"llamada {i}<->{j} desde un par")
        return n

    def propagate_signatures(self):
        """Firma de una función sin pareja = conjunto de sus callees (o de sus callers) ya emparejados,
        traducidos al otro lado. Una firma única en los dos lados empareja las dos funciones."""
        callers_a, callers_b = collections.defaultdict(set), collections.defaultdict(set)
        for f in self.a.funcs.values():
            for c in f.callees:
                callers_a[c].add(f.addr)
        for f in self.b.funcs.values():
            for c in f.callees:
                callers_b[c].add(f.addr)
        n = 0
        for kind in ("callees", "callers"):
            def sig_a(f):
                rel = f.callees if kind == "callees" else callers_a.get(f.addr, ())
                return frozenset(self.ab[c] for c in rel if c in self.ab)

            def sig_b(f):
                rel = f.callees if kind == "callees" else callers_b.get(f.addr, ())
                return frozenset(c for c in rel if c in self.ba)

            ia, ib = collections.defaultdict(list), collections.defaultdict(list)
            for f in self.a.funcs.values():
                if f.addr not in self.ab:
                    s = sig_a(f)
                    if len(s) >= 2:
                        ia[s].append(f.addr)
            for f in self.b.funcs.values():
                if f.addr not in self.ba:
                    s = sig_b(f)
                    if len(s) >= 2:
                        ib[s].append(f.addr)
            for s, fas in ia.items():
                fbs = ib.get(s)
                if len(fas) != 1 or not fbs or len(fbs) != 1:
                    continue
                sim = self.similar(fas[0], fbs[0])
                if sim < 0.35:
                    continue
                conf = "media" if len(s) >= 3 and sim >= 0.5 else "baja"
                n += self.add(fas[0], fbs[0], conf, f"firma de {kind} única ({len(s)})")
        return n

    def propagate_order(self, max_gap=6, max_span=0x8000):
        """Huecos entre dos pares seguros (alta o media) consecutivos y en el mismo orden en los dos
        lados: las funciones sin pareja de dentro se alinean por orden de dirección. En DS3 PS4 <-> BB
        el 90 % de los pares «alta» consecutivos conserva el orden."""
        if not hasattr(self, "_sorted"):
            self._sorted = (sorted(self.a.funcs), sorted(self.b.funcs))
        fa, fb = self._sorted
        safe = sorted((x, y) for (x, y), (c, _) in self.why.items() if CONF[c] >= 2)
        n = 0
        for (a1, b1), (a2, b2) in zip(safe, safe[1:]):
            if b2 <= b1 or a2 - a1 > max_span or b2 - b1 > max_span:
                continue
            ga = [x for x in fa[bisect.bisect_right(fa, a1):bisect.bisect_left(fa, a2)] if x not in self.ab]
            gb = [y for y in fb[bisect.bisect_right(fb, b1):bisect.bisect_left(fb, b2)] if y not in self.ba]
            if not ga or not gb or len(ga) > max_gap or len(gb) > max_gap:
                continue
            same = len(ga) == len(gb)
            for i, j in self.align(ga, gb):
                x, y = ga[i], gb[j]
                if x in self.ab or y in self.ba:
                    continue
                sim = self.similar(x, y)
                if same and (len(ga) == 1 and sim >= 0.5 or sim >= 0.7):
                    conf = "media" if sim >= 0.7 else "baja"
                elif sim >= 0.6:
                    conf = "baja"
                else:
                    continue
                n += self.add(x, y, conf, f"hueco {len(ga)}x{len(gb)} entre pares seguros")
        return n

    def run(self, rounds=20, log=print, seeds=None):
        if seeds:
            log(f"semillas: {self.anchor_seeds(seeds)}")
        n = self.anchor_strings()
        log(f"anclas por cadenas únicas: {n}")
        self.shapes = self.vtable_shapes()
        log(f"vtables emparejadas por su forma: {len(self.shapes)}")
        if self.mode == "same":
            log(f"anclas por huellas únicas: {self.anchor_shapes()}")
            log(f"anclas por imports del sistema y PM4: {self.anchor_platform()}")
        vt = {}
        for r in range(1, rounds + 1):
            vt = self.match_vtables()
            nv = self.propagate_vtables(vt)
            nc = self.propagate_calls()
            ns = self.propagate_signatures()
            no = self.propagate_order() if self.mode == "same" else 0
            log(f"ronda {r}: vtables emparejadas {len(vt)}, pares nuevos por vtables {nv}, por llamadas {nc}, "
                f"por firmas {ns}, por orden {no}; total {len(self.ab)}")
            if nv + nc + ns + no == 0:
                break
        return vt


def write(matcher, vt, out):
    os.makedirs(out, exist_ok=True)
    a, b = matcher.a, matcher.b
    with open(os.path.join(out, "pairs.tsv"), "w", encoding="utf-8") as fh:
        fh.write("a\ta_nombre\tb\tb_nombre\tconfianza\tmotivo\n")
        for (fa, fb), (conf, why) in sorted(matcher.why.items()):
            fh.write(f"{fa:#x}\t{a.funcs[fa].name}\t{fb:#x}\t{b.funcs[fb].name}\t{conf}\t{why}\n")
    with open(os.path.join(out, "vtables.tsv"), "w", encoding="utf-8") as fh:
        fh.write("vtable_a\tclase_a\tranuras_a\tvtable_b\tclase_b\tranuras_b\tvotos\tranuras_emparejadas\n")
        for va, (vb, votes) in sorted(vt.items()):
            xs, ys = a.vtables[va][1], b.vtables[vb][1]
            paired = sum(1 for x in xs if matcher.ab.get(x) in set(ys))
            fh.write(f"{va:#x}\t{a.vtables[va][0]}\t{len(xs)}\t{vb:#x}\t{b.vtables[vb][0]}\t{len(ys)}\t{votes}\t{paired}\n")
    counts = collections.Counter(c for c, _ in matcher.why.values())
    return counts


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--mode", choices=("cross", "same"), required=True)
    ap.add_argument("--a", required=True, help="carpeta exportada del lado A")
    ap.add_argument("--b", required=True, help="carpeta exportada del lado B")
    ap.add_argument("--out", required=True)
    ap.add_argument("--rounds", type=int, default=20)
    ap.add_argument("--holdout", type=float, default=0.0,
                    help="validación: fracción de anclas por cadenas que se esconden (p. ej. 0.2)")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--seeds", help="TSV con pares ya comprobados (cg2map.py)")
    args = ap.parse_args(argv)
    a, b = Side(args.a), Side(args.b)
    print(f"A: {len(a.funcs)} funciones, {len(a.vtables)} vtables; B: {len(b.funcs)} funciones, {len(b.vtables)} vtables")
    m = Matcher(a, b, args.mode, args.holdout, args.seed)
    vt = m.run(args.rounds, seeds=args.seeds)
    if args.holdout:
        res = m.evaluate_holdout()
        print(f"validación: {len(m.holdout)} anclas escondidas; recuperadas por la propagación:")
        for conf in ("alta", "media", "baja"):
            ok, bad = res.get(conf, (0, 0))
            if ok + bad:
                print(f"  {conf}: {ok} bien, {bad} mal (precisión {ok / (ok + bad):.1%})")
        print(f"  sin recuperar: {len(m.holdout) - sum(sum(v) for v in res.values())}")
    counts = write(m, vt, args.out)
    print(f"pares: {len(m.ab)} ({', '.join(f'{k} {v}' for k, v in counts.most_common())}); vtables: {len(vt)} -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
