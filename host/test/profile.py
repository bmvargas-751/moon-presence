#!/usr/bin/env python3
"""El perfil de --profile (out/profile.tsv) por función del juego: lo que hace el juego y lo que pide al host, a D3D11 o al
controlador. Las funciones del eboot salen de la lista de inicios de Ghidra (~/bb-work/bb/SPRJ.flat.elf.starts.txt).

Uso: python3 -I host/test/profile.py [carpeta de salida] [--threads GXWorker,main] [--top 40]
"""
import bisect
import collections
import os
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

    by_fn = collections.Counter()
    split = collections.defaultdict(collections.Counter)  # por función: el juego, el host, D3D11, el controlador…
    by_thread = collections.Counter()
    total = 0
    with open(os.path.join(out, "profile.tsv"), encoding="utf-8") as f:
        next(f)
        for line in f:
            thread, where, caller, n = line.rstrip("\n").split("\t")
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


main()
