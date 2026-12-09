#!/usr/bin/env python3
"""El perfil de --profile (out/profile.tsv) por función del juego: lo que hace el juego y lo que pide al host, a D3D11 o al
controlador. Las funciones del eboot salen de la lista de inicios de Ghidra (~/bb-work/bb/SPRJ.flat.elf.starts.txt).

Uso: python3 -I host/test/profile.py [carpeta de salida] [--threads GXWorker,main] [--top 40] [--host] [--in ntdll.dll]
  --host: por función del host (las dos primeras de la pila, con su nombre); --in: solo las muestras de ese módulo
  --slow [--at 59.4]: en los fotogramas de más de 60 ms (o en el que acaba en ese segundo), todos los hilos
  (profile-slow.tsv): cuánto trabajan y dónde están
"""
import bisect
import collections
import glob
import os
import subprocess
import sys

BASE = 0x800000000  # el eboot de Ghidra empieza ahí; «eboot+0x…» es el desplazamiento


def option(name, default):
    if name in sys.argv:
        return sys.argv[sys.argv.index(name) + 1]
    return default


def main():
    args = [a for i, a in enumerate(sys.argv[1:], 1) if not a.startswith("--") and not sys.argv[i - 1].startswith("--")]
    out = args[0] if args else os.path.expanduser("~/bb-work/host/out-test")
    wanted = [t for t in option("--threads", "").split(",") if t]
    top = int(option("--top", "40"))
    starts = []
    with open(os.path.expanduser("~/bb-work/bb/SPRJ.flat.elf.starts.txt")) as f:
        for line in f:
            if line.startswith("0x"):
                starts.append(int(line, 16))
    starts.sort()

    def function(where):  # «eboot+0x…» -> inicio de su función
        if not where.startswith("eboot+"):
            return None
        a = BASE + int(where[6:], 16)
        i = bisect.bisect_right(starts, a) - 1
        return starts[i] if i >= 0 else a

    if "--host" in sys.argv:
        return by_host(out, wanted, top, option("--in", ""))
    if "--slow" in sys.argv:
        return slow(out, wanted, int(option("--top", "3")), option("--at", ""))
    by_fn = collections.Counter()
    split = collections.defaultdict(collections.Counter)  # por función: el juego, el host, D3D11, el controlador…
    by_thread = collections.Counter()
    total = 0
    with open(os.path.join(out, "profile.tsv"), encoding="utf-8") as f:
        next(f)
        for line in f:
            thread, where, _, caller, n = line.rstrip("\n").split("\t")
            if wanted and not any(thread.startswith(w) for w in wanted):
                continue
            n = int(n)
            total += n
            by_thread[thread.split(":")[0]] += n
            module = where.split("+")[0]
            fn = function(where) if module == "eboot" else function(caller)
            key = f"0x{fn:x}" if fn else module
            by_fn[key] += n
            split[key]["juego" if module == "eboot" else module] += n
    if not total:
        sys.exit("sin muestras")
    print(f"{total} muestras de hilos que no esperaban (una cada 10 ms por hilo)")
    print("por hilo: " + ", ".join(f"{t} {100 * n / total:.1f} %" for t, n in by_thread.most_common(12)))
    print()
    print(f"{'función':>14}  {'%':>5}  dónde")
    for key, n in by_fn.most_common(top):
        parts = ", ".join(f"{m} {100 * k / n:.0f} %" for m, k in split[key].most_common(4))
        print(f"{key:>14}  {100 * n / total:5.1f}  {parts}")


def symbols(addresses):  # «bbtest.exe+0x…» -> nombre: con la información de depuración (y las incrustadas) o, si no hay, la tabla de símbolos
    tools = glob.glob(os.path.expanduser("~/tools/llvm-mingw-*/bin"))
    tool = (lambda name: os.path.join(tools[0], name) if tools else name)
    exe = os.path.expanduser("~/bb-work/host/bbtest.exe")
    addresses = sorted(addresses)
    text = subprocess.run([tool("llvm-symbolizer"), "--obj=" + exe, "--functions=short", "--inlining"] +
                          [hex(0x140000000 + int(a.split("+")[1], 16)) for a in addresses], capture_output=True, text=True).stdout
    table = []
    for line in subprocess.run([tool("llvm-nm"), "--demangle", "-n", exe], capture_output=True, text=True).stdout.splitlines():
        parts = line.split(" ", 2)
        if len(parts) == 3 and parts[1] in "tT":
            table.append((int(parts[0], 16), parts[2]))
    starts = [x for x, _ in table]
    names = {}
    for a, block in zip(addresses, text.strip().split("\n\n")):
        chain = [x for x in block.split("\n")[0::2] if x != "??"]
        if not chain:
            i = bisect.bisect_right(starts, 0x140000000 + int(a.split("+")[1], 16)) - 1
            chain = [table[i][1].split("(")[0]] if i >= 0 else [a]
        names[a] = " < ".join(chain[:3])
    return names


def by_host(out, wanted, top, module):
    rows = []
    with open(os.path.join(out, "profile.tsv"), encoding="utf-8") as f:
        next(f)
        for line in f:
            thread, where, host, caller, n = line.rstrip("\n").split("\t")
            if wanted and not any(thread.startswith(w) for w in wanted):
                continue
            if module and not where.startswith(module):
                continue
            rows.append((host.split(" < ") if host != "-" else [], caller, int(n)))
    total = sum(n for *_, n in rows)
    if not total:
        sys.exit("sin muestras")
    names = symbols({h for hs, _, _ in rows for h in hs if h.startswith("bbtest.exe+")})
    count = collections.Counter()
    for hs, _, n in rows:  # las dos primeras que no son de la biblioteca de C++ (std::mutex…)
        own = [names.get(h, h) for h in hs if not names.get(h, h).startswith("std::")][:2]
        count[" | ".join(own) or "(sin host)"] += n
    print(f"{total} muestras" + (f" en {module}" if module else ""))
    for key, n in count.most_common(top):
        print(f"{100 * n / total:5.1f}  {key[:220]}")


def slow(out, wanted, top, at):  # por hilo: muestras, cuántas esperando y los sitios más vistos (módulo, host y juego)
    rows = []
    with open(os.path.join(out, "profile-slow.tsv"), encoding="utf-8") as f:
        print(next(f).lstrip("# ").strip())
        next(f)
        for line in f:
            when, thread, waiting, where, host, caller, n = line.rstrip("\n").split("\t")
            if at and when != at:
                continue
            if wanted and not any(thread.startswith(w) for w in wanted):
                continue
            rows.append((thread, waiting == "sí", where, host.split(" < ") if host != "-" else [], caller, int(n)))
    names = symbols({h for r in rows for h in r[3] if h.startswith("bbtest.exe+")})
    threads = collections.defaultdict(lambda: [0, 0, collections.Counter()])
    for thread, waiting, where, hs, caller, n in rows:
        own = [names.get(h, h) for h in hs if not names.get(h, h).startswith("std::")][:2]
        place = " < ".join([where.split("+")[0] if not where.startswith(("eboot", "bbtest")) else where] + own + ([caller] if caller != "-" else []))
        t = threads[thread]
        t[0] += n
        t[1] += n if waiting else 0
        t[2][("espera: " if waiting else "") + place] += n
    for thread, (n, w, places) in sorted(threads.items(), key=lambda x: (x[1][1] - x[1][0], x[0])):
        print(f"{thread[:40]:40} {n:4} muestras, {100 * (n - w) / n:3.0f} % trabajando")
        for place, k in places.most_common(top):
            print(f"    {k:4}  {place[:200]}")


main()
