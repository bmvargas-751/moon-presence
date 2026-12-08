"""Empareja los shaders traducidos de DS3 PS4 con los que compiló From para PC, para host/tools/bbdiff.cpp.

Uso: pairs.py <shaders de DS3 PS4, con hlsl/ ya compilado> <shaders de DS3 PC> <salida.tsv>
"""
import glob
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import container  # noqa: E402


def index(root):
    out = {}
    for line in open(os.path.join(root, "index.tsv"), encoding="utf-8").read().splitlines()[1:]:
        pack, name, sha, _ = line.split("\t")
        out[pack, name.replace("/", "\\").split("\\")[-1].lower()] = sha
    return out


def names(sh, hs=None):
    """Ranuras y semánticas L<n> de nuestro DXBC -> nombres del código de From. hs: el HS que alimenta a un DS."""
    o = {f"{c}{slot}": e[2] for c, t in (("b", sh.cbuffers), ("t", sh.textures), ("u", sh.uavs)) for slot, e in t.items()}
    for slot, e in sh.uavs.items():  # un UAV que solo se lee puede venir de la tabla de texturas (rSortCounter)
        o.setdefault(f"t{slot}", e[2])
    if sh.stage == "PS":
        o.update({f"L{15 + a[3]}": f"{a[5].upper()}{a[2]}" for a in sh.attrs_in if a[1] == 36})
    elif sh.stage in ("VS", "DS"):
        attrs = [a for a in sh.attrs_out if a[1] == 36]
        o.update({f"L{e & 0xFF}": f"{a[5].upper()}{a[2]}" for e, a in zip(sh.exports, attrs)})
    elif sh.stage == "GS":  # entradas: las ranuras del anillo de un vértice; salidas: las del shader de copia
        seen = set()
        for a in sh.attrs_in:
            if (a[1], a[5], a[2]) in seen:
                break
            seen.add((a[1], a[5], a[2]))
            o[f"E{a[3]}"] = "SV_POSITION0" if a[1] == 46 else f"{a[5].upper()}{a[2]}"
        attrs = [a for a in sh.attrs_out if a[1] == 36]
        o.update({f"L{e & 0xFF}": f"{a[5].upper()}{a[2]}" for e, a in zip(sh.copy.exports if sh.copy else [], attrs)})
    if hs:  # DS: lo que escribe el HS, palabra a palabra ("NOMBRE:componente|..."), medido en los 122 DS de DS3 (#8)
        cp, pc, after = [], [], False
        for a in hs.attrs_out:
            after |= a[1] in (57, 58)  # los factores de teselación separan los puntos de control de las constantes
            if a[1] == 36:
                (pc if after else cp).append(a)
        words = [f"{a[5].upper()}{a[2]}:{c}" for a in cp for c in range(a[0] + 1)]  # seguidos, sin huecos
        o.update({f"E{k // 4}": "|".join(words[k:k + 4]) for k in range(0, len(words), 4)})
        o.update({f"C{a[3]}": "|".join(f"{a[5].upper()}{a[2]}:{c}" for c in range(a[0] + 1)) for a in pc})  # una ranura cada una
    return o


def main():
    ps4, pc, out = sys.argv[1:4]
    win = lambda p: p if os.name == "nt" else base[0 if p.startswith(ps4) else 1] + p[len(ps4 if p.startswith(ps4) else pc):].replace("/", "\\")
    base = [subprocess.run(["wslpath", "-w", d], capture_output=True, text=True, check=True).stdout.strip() for d in (ps4, pc)]
    ours = {}
    for line in open(os.path.join(ps4, "hlsl", "list.tsv"), encoding="utf-8").read().splitlines():
        key, profile, name = line.split("\t")
        ours[name.split(".")[0]] = key, profile, name
    dxbc = {}
    for p in sorted(glob.glob(os.path.join(ps4, "hlsl", "dxbc", "*")), key=os.path.getmtime):
        dxbc[os.path.basename(p).split(".")[0]] = p
    files = {os.path.basename(p).split(".")[0]: p for p in glob.glob(os.path.join(pc, "bin", "*"))}
    a, b, seen = index(ps4), index(pc), set()
    with open(out, "w", encoding="utf-8", newline="\n") as fh:
        for k, sha in a.items():
            if k not in b or sha not in ours or (sha, b[k]) in seen or ours[sha][0] not in dxbc:
                continue
            seen.add((sha, b[k]))
            key, profile, name = ours[sha]
            sh = container.Shader(open(os.path.join(ps4, "bin", name), "rb").read())
            hs = None
            if sh.stage == "DS":  # el HS del mismo nombre; los _dpta_ usan el de _dpt_
                h = a.get((k[0], k[1].replace(".dpo", ".hpo"))) or a.get((k[0], k[1].replace("_dpta_", "_dpt_").replace(".dpo", ".hpo")))
                hs = h and container.Shader(open(glob.glob(os.path.join(ps4, "bin", h + "*"))[0], "rb").read())
            fh.write("\t".join([f"{k[0].split('.')[0]}/{k[1]}", profile, win(dxbc[key]), win(files[b[k]]), ",".join(f"{x}={y}" for x, y in names(sh, hs).items())]) + "\n")
    print(len(seen), "pares")


if __name__ == "__main__":
    main()
