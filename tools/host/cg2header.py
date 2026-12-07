#!/usr/bin/env python3
"""Genera host/src/cg2_table.h (nombre y dirección de cada método de CoreGraphics2 en BB) desde cg2.tsv.

Uso: python3 -I tools/host/cg2header.py ~/bb-work/map/cg2.tsv host/src/cg2_table.h
"""
import csv
import sys

CLASSES = {"CGDeviceContext": "Ctx", "CGDevice": "Dev", "CGSwapChain": "Swap"}


def main():
    rows, seen = [], {}
    with open(sys.argv[1], encoding="utf-8", newline="") as fh:
        for r in csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE):
            if r["clase"] not in CLASSES or not r["b"].startswith("0x"):
                continue
            name = CLASSES[r["clase"]] + "_" + r["metodo"].split(" ")[0]
            seen[name] = seen.get(name, 0) + 1
            if seen[name] > 1:
                name += str(seen[name])
            rows.append((int(r["b"], 16) - 0x800000000, name))
    # Listas de órdenes: leídas a mano en BB, justo detrás de los métodos del contexto.
    rows += [(0x216A7D0, "Ctx_ExecuteCommandList"), (0x216A980, "Ctx_ExecuteCommandLists"),
             (0x216ACA0, "Ctx_FinishCommandList")]
    with open(sys.argv[2], "w", encoding="utf-8") as fh:
        fh.write("// Generado con tools/host/cg2header.py desde cg2.tsv. No editar a mano.\n"
                 "// X(método de CoreGraphics2, dirección en el eboot de BB 1.09)\n#define CG2_METHODS(X) \\\n")
        fh.write(" \\\n".join(f"    X({n}, {a:#x})" for a, n in sorted(rows)) + "\n")
    print(len(rows), "métodos")


if __name__ == "__main__":
    main()
