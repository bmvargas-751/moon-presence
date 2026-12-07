#!/usr/bin/env python3
"""Lo mismo en DS3 PC, DS3 PS4 y Bloodborne: un shader o una función. Es el primer paso ante cualquier fallo.

Uso: python3 -I tools/ds3/compare.py shader <nombre, trozo del nombre, clave o sha1>
     python3 -I tools/ds3/compare.py func <dirección, clase de DS3 PC o texto> [--game bb|ps4|pc] [--code]

La salida va a ~/bb-work/compare, FUERA del repo. Una dirección sin --game: 0x14… es DS3 PC; las demás, BB (vale la vaddr).
--code decompila con Ghidra las versiones encontradas (unos 5 s por juego).
"""
import argparse
import collections
import glob
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, "tools", "shaders"))
WORK = os.environ.get("BB_WORK", os.path.expanduser("~/bb-work"))
OUT = os.path.join(WORK, "compare")
LABEL = {"pc": "DS3 PC", "ps4": "DS3 PS4", "bb": "BB"}
MAX = 12  # coincidencias que se enseñan antes de pedir algo más concreto


def rows(path, skip=1):
    with open(os.path.join(WORK, path), encoding="utf-8", errors="replace") as fh:
        for i, line in enumerate(fh):
            if i >= skip:
                yield line.rstrip("\n").split("\t")


# ---- Shaders

PACKS = {"pc": ["ds3pc/shaders"], "ps4": ["ds3ps4/shaders"], "bb": ["bb/shaders"]}


def short(name):
    return name.replace("/", "\\").split("\\")[-1].lower()


def shader(query):
    import container
    import gcn
    index, keys = {}, {}
    for game, (root,) in PACKS.items():
        for pack, name, sha, _ in rows(f"{root}/index.tsv"):
            index.setdefault((pack.split(".")[0].lower(), short(name)), {})[game] = sha
        if game != "pc":
            for key, _, name in rows(f"{root}/hlsl/list.tsv", 0):
                keys[game, name.split(".")[0]] = key
    q = query.lower()
    exact = [k for k, v in index.items() if q in (k[1], k[1].rsplit(".", 1)[0]) or any(q == s or keys.get((g, s), " ").startswith(q) and len(q) >= 8 for g, s in v.items())]
    found = exact or [k for k in index if q in k[1]]
    if not found:
        return print(f"ningún shader de escena con «{query}» (los del posproceso: tools/rosetta/texutil.py)"), 1
    groups = {}  # el mismo código con varios nombres se enseña una vez
    for k in sorted(found):
        groups.setdefault(tuple(sorted(index[k].items())), []).append(k)
    if len(groups) > MAX:
        print(f"{len(found)} shaders con «{query}»; concreta más:")
        return [print(f"  {p}/{n}  [{', '.join(LABEL[g] for g in index[p, n])}]") for p, n in sorted(found)[:40]], 1
    exam = {r[2]: r for r in rows("ds3pc/diff.tsv", 0)} if os.path.exists(os.path.join(WORK, "ds3pc/diff.tsv")) else {}
    fxc = os.path.join(WORK, "host", "bbdis.exe")
    src = os.path.join(REPO, "host", "tools", "bbdis.cpp")
    if not os.path.exists(fxc) or os.path.getmtime(fxc) < os.path.getmtime(src):
        tool = os.environ.get("LLVM_MINGW", os.path.expanduser("~/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64"))
        subprocess.run([f"{tool}/bin/x86_64-w64-mingw32-clang++", "-std=c++20", "-O2", "-static", src, "-o", fxc], check=True)
    for k, *more in groups.values():
        pack, name = k
        folder = os.path.join(OUT, re.sub(r"[^\w.@\[\]-]", "_", f"{pack}-{name}"))
        os.makedirs(folder, exist_ok=True)
        e = exam.get(f"{pack}/{name}")
        print(f"\n{pack}/{name}   examen: {e[0] if e else 'sin comparar'}" + (f"   (y {len(more)} nombres más con el mismo código)" if more else ""))
        for game, (root,) in PACKS.items():
            sha = index[k].get(game)
            if not sha:
                print(f"  {LABEL[game]:8} no está")
                continue
            path = glob.glob(os.path.join(WORK, root, "bin", sha + "*"))[0]
            data = open(path, "rb").read()
            if data[:4] == b"DXBC" or game == "pc":
                win = subprocess.run(["wslpath", "-w", path], capture_output=True, text=True, check=True).stdout.strip()
                text = subprocess.run([fxc, win], capture_output=True, text=True, errors="replace", check=True).stdout
                out, note = os.path.join(folder, f"{game}.dxbc.txt"), "DXBC de From"
            else:
                sh = container.Shader(data)
                text = "".join(f"{i.pc:5} {i.enc:6} {i.op:28} {i.f}\n" for i in gcn.decode(sh.words))
                out, key = os.path.join(folder, f"{game}.gcn.txt"), keys.get((game, sha))
                ours = os.path.join(WORK, root, "hlsl", f"{key}.hlsl")
                note = f"GCN, {sh.stage}; nuestro HLSL: {ours}" if key and os.path.exists(ours) else f"GCN, {sh.stage}; sin traducir"
            with open(out, "w", encoding="utf-8") as fh:
                fh.write(text)
            print(f"  {LABEL[game]:8} {text.count(chr(10)):5} líneas  {out}\n           {note}")
    return None, 0


# ---- Funciones

EXPORT = {"pc": "ds3pc/export-propio", "ps4": "ds3ps4/export", "bb": "bb/export"}
MAPS = [("pc", "bb", "map/pc-bb/pairs.tsv"), ("ps4", "bb", "map/ps4-bb/pairs.tsv"), ("pc", "ps4", "map/pc-ps4/pairs.tsv")]
GHIDRA = {"pc": ("ds3pc", "DarkSoulsIII.exe"), "ps4": ("ds3ps4", "FDP.flat.elf"), "bb": ("bb", "SPRJ.flat.elf")}


class Games:
    def __init__(self):
        self.pair = collections.defaultdict(dict)  # (juego, dir) -> {otro juego: (dir, confianza)}
        for a, b, path in MAPS:
            for r in rows(path):
                self.link(a, int(r[0], 16), b, int(r[2], 16), r[4])
        self.method = {}
        for r in rows("map/cg2.tsv"):
            if r[1] not in ("-", ""):
                self.link("pc", int(r[0], 16), "bb", int(r[1], 16), "leída")
                self.method["pc", int(r[0], 16)] = self.method["bb", int(r[1], 16)] = f"{r[2]}::{r[3]}"
        self.size, self.strings, self.calls, self.callers = {}, {}, {}, collections.defaultdict(set)
        for g, root in EXPORT.items():
            for r in rows(f"{root}/functions.tsv"):
                at = g, int(r[0], 16)
                self.size[at], self.strings[at] = int(r[2]), r[9]
                self.calls[at] = [int(x, 16) for x in r[6].split(",") if x]
                for c in self.calls[at]:
                    self.callers[g, c].add(at[1])
        self.classes = collections.defaultdict(set)
        for r in rows(f"{EXPORT['pc']}/vtables.tsv"):
            self.classes["pc", int(r[4], 16)].add(f"{r[0]}[{r[3]}]")
        self.starts = {g: sorted(a for h, a in self.size if h == g) for g in EXPORT}

    def link(self, a, x, b, y, how):
        self.pair[a, x][b], self.pair[b, y][a] = (y, how), (x, how)

    def entry(self, g, addr):  # la función que contiene la dirección
        import bisect
        i = bisect.bisect_right(self.starts[g], addr) - 1
        start = self.starts[g][i] if i >= 0 else None
        return start if start is not None and addr < start + max(self.size[g, start], 1) else None

    def same(self, g, addr):  # directas y, si falta una, por el tercer juego
        out = {g: (addr, "")}
        for h, (x, how) in self.pair[g, addr].items():
            out[h] = x, how
        for h, (x, how) in list(out.items()):
            for k, (y, how2) in self.pair[h, x].items():
                out.setdefault(k, (y, f"{how2}, por {LABEL[h]}"))
        return out

    def name(self, g, addr, query=""):
        tags = [self.method[g, addr]] if (g, addr) in self.method else []
        return ", ".join(tags + sorted(self.classes.get((g, addr), []), key=lambda n: (query.lower() not in n.lower(), n))[:2])


def func(query, game, code):
    db = Games()
    try:
        addr = int(query, 16) if re.fullmatch(r"(0x)?[0-9a-fA-F]{5,}", query) else None
    except ValueError:
        addr = None
    if addr is not None:
        game = game or ("pc" if 0x140000000 <= addr < 0x150000000 else "bb")
        if game == "pc" and addr < 0x140000000:
            addr += 0x140000000
        elif game != "pc" and addr < 0x800000000:
            addr += 0x800000000
        start = db.entry(game, addr)
        if start is None:
            return print(f"no hay función en {addr:#x} de {LABEL[game]}"), 1
        hits = [(game, start)]
    else:
        q = query.lower()
        hits = [at for at, names in db.classes.items() if any(q in n.lower() for n in names)]
        hits += [at for at, n in db.method.items() if q in n.lower() and at[0] == "pc"]
        hits += [at for at, s in db.strings.items() if q in s.lower() and (not game or at[0] == game)]
        hits = sorted(set(h for h in hits if not game or h[0] == game))
        if not hits:
            return print(f"nada con «{query}» en clases, métodos ni textos"), 1
        if len(hits) > MAX:
            print(f"{len(hits)} funciones con «{query}»; las primeras (pide una por su dirección):")
            return [print(f"  {LABEL[g]:8} {a:#x}  {db.name(g, a, query) or db.strings[g, a][:90]}") for g, a in hits[:40]], 1
    todo, seen = collections.defaultdict(set), set()
    for g, a in hits:
        if (g, a) in seen:
            continue
        same = db.same(g, a)
        seen |= {(h, x) for h, (x, _) in same.items()}
        print()
        for h in ("pc", "ps4", "bb"):
            if h not in same:
                print(f"  {LABEL[h]:8} sin pareja")
                continue
            x, how = same[h]
            todo[h].add(x)
            near = sorted(db.callers[h, x])
            print(f"  {LABEL[h]:8} {x:#x}  {db.size.get((h, x), 0)} bytes  {how and f'({how}) '}{db.name(h, x, query)}")
            if near:
                print(f"           la llaman {len(near)}: " + ", ".join(f"{c:#x}" for c in near[:6]))
            if db.strings.get((h, x)):
                print(f"           textos: {db.strings[h, x][:140]}")
        if len(same) < 3:  # pistas: vecinos con pareja
            for what, near in (("llamadores", sorted(db.callers[g, a])), ("llamadas", db.calls.get((g, a), []))):
                known = [(c, db.pair[g, c]) for c in near if db.pair.get((g, c))][:5]
                if known:
                    print(f"           {what} con pareja: " + "; ".join(f"{c:#x} = " + ", ".join(f"{LABEL[h]} {y:#x}" for h, (y, _) in p.items()) for c, p in known))
    if code:
        for g, addrs in todo.items():
            project, program = GHIDRA[g]
            out = os.path.join(OUT, g)
            subprocess.run([os.path.join(REPO, "tools/ghidra/headless.sh"), os.path.expanduser("~/ghidra-projects"), project, "-process", program, "-noanalysis",
                            "-readOnly", "-scriptPath", os.path.join(REPO, "tools/ghidra/scripts"), "-postScript", "Decompile.java", out, *[f"{x:x}" for x in sorted(addrs)]],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            for x in sorted(addrs):
                path = os.path.join(out, f"{x:09x}.c")
                print(f"  {LABEL[g]:8} {path if os.path.exists(path) else f'Ghidra no tiene función en {x:#x}'}")
    return None, 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=["shader", "func"])
    ap.add_argument("query")
    ap.add_argument("--game", choices=list(LABEL))
    ap.add_argument("--code", action="store_true")
    a = ap.parse_args()
    sys.exit((shader(a.query) if a.what == "shader" else func(a.query, a.game, a.code))[1])


main()
