#!/usr/bin/env python3
"""Mapa del flujo de Bloodborne: qué enciende cada indicador, quién lo lee y qué pasa entonces (#70).

Uso: python3 -I tools/flow/flow.py build              lee el juego y deja el índice (una vez, ~1 min)
     python3 -I tools/flow/flow.py text "trozo"       de un texto en pantalla a su botón, evento y condiciones
     python3 -I tools/flow/flow.py flag N             quién enciende o apaga el indicador N y quién lo lee
     python3 -I tools/flow/flow.py entity N           qué es la entidad N, dónde está y qué eventos la tocan
     python3 -I tools/flow/flow.py event N [--map M] [--slot S]   el evento en claro, con sus copias
     python3 -I tools/flow/flow.py lot N              qué da un lote de objetos y quién lo da
     python3 -I tools/flow/flow.py talk NOMBRE        una conversación (t210000…) en claro
     python3 -I tools/flow/flow.py seen ARCHIVO [NOMBRE]   junta un flags-seen.tsv de una prueba con --trace-flags:
                                                      los indicadores que el código escribe en marcha, también los calculados
     python3 -I tools/flow/flow.py flags              exporta ~/bb-work/flow/flags.tsv para el menú de debug (#76)
     python3 -I tools/flow/flow.py lamps              las lámparas del menú de viaje, con sus indicadores (#112): una
                                                      línea por lámpara, separada por tabuladores (ver cmd_lamps)

Lee el juego instalado (BB_GAME, la misma carpeta que host/run.sh) y el binario plano de
~/bb-work/bb. El índice y todo lo que sale va a ~/bb-work/flow: nada del juego en el repo.
BB_LANG elige el idioma de los textos (spaar, el del juego del usuario, por defecto).
"""
import bisect
import collections
import glob
import hashlib
import os
import pickle
import re
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import formats as F  # noqa: E402

GAME = os.environ.get("BB_GAME", "/mnt/d/Emulation/roms/ps4/Bloodborne/CUSA00900")
DATA = os.path.join(GAME, "dvdroot_ps4")
LANG = os.environ.get("BB_LANG", "spaar")
WORK = os.environ.get("BB_WORK", os.path.expanduser("~/bb-work"))
OUT = os.path.join(WORK, "flow")
INDEX = os.path.join(OUT, "index.pickle")
ELF = os.path.join(WORK, "bb", "SPRJ.flat.elf")
CALLS = os.path.join(WORK, "bb", "calls.txt")
STARTS = os.path.join(WORK, "bb", "SPRJ.flat.elf.starts.txt")
SEEN = os.path.join(OUT, "seen.tsv")  # lo que escribió el juego en las pruebas con --trace-flags: vuelta, indicador, estado, prueba

# Funciones del gestor de indicadores (BB 1.09, 941f887a…5ae7): (gestor, indicador, valor).
# 0x8013cfcc0 lo escribe (la usa la lista de DLC, 0x801fb54d0); 0x8013cfd80 lee sus bits.
CODE_SET, CODE_GET = 0x8013CFCC0, 0x8013CFD80
BB109 = "d65f0b4f01d59166"  # sha256 del eboot.bin de la 1.09 (docs/LOG.md, «Binarios»)

# Instrucciones de evento con indicadores, objetos o botones: (nombre, formato, campos).
# Cada formato está medido con ejemplos de los eventos del juego (docs/LOG.md, #65 y #70).
INSTR = {
    (0, 0): ("IfConditionGroup", "<bBb", ("cond", "estado", "grupo")),
    (3, 0): ("IfEventFlag", "<bBBxI", ("cond", "estado", "tipo", "flag")),
    (3, 1): ("IfBatchEventFlags", "<bBBxII", ("cond", "lógica", "tipo", "desde", "hasta")),
    (3, 24): ("IfActionButton", "<bxxxiI", ("cond", "botón", "entidad")),
    (1003, 0): ("WaitForEventFlag", "<BBxxI", ("estado", "tipo", "flag")),
    (1003, 1): ("SkipIfEventFlag", "<BBBxI", ("líneas", "estado", "tipo", "flag")),
    (1003, 2): ("EndIfEventFlag", "<BBBxI", ("fin", "estado", "tipo", "flag")),
    (1003, 3): ("SkipIfBatchEventFlags", "<BBBxII", ("líneas", "lógica", "tipo", "desde", "hasta")),
    (1003, 4): ("EndIfBatchEventFlags", "<BBBxII", ("fin", "lógica", "tipo", "desde", "hasta")),
    (1003, 101): ("GotoIfEventFlag", "<BBBxI", ("etiqueta", "estado", "tipo", "flag")),
    (1003, 103): ("GotoIfBatchEventFlags", "<BBBxII", ("etiqueta", "lógica", "tipo", "desde", "hasta")),
    (2000, 0): ("InitializeEvent", "<iI", ("copia", "evento")),
    (2003, 2): ("SetEventFlag", "<IB", ("flag", "estado")),
    (2003, 4): ("AwardItemLot", "<I", ("lote",)),
    (2003, 22): ("BatchSetEventFlags", "<IIB", ("desde", "hasta", "estado")),
}
READS = {(3, 0), (3, 1), (1003, 0), (1003, 1), (1003, 2), (1003, 3), (1003, 4), (1003, 101), (1003, 103)}
STATE = {0: "OFF", 1: "ON", 2: "CAMBIA"}
# Conversaciones: función 15 = leer indicador; orden 1:11 = poner indicador; 1:19 = opción de menú.
ESD_GET, ESD_SET, ESD_OPTION = 15, (1, 11), (1, 19)
ITEM_FMG = {0: 11, 1: 12, 2: 13, 4: 10}  # categoría del lote → textos (medido: 4, objetos)
NAME_FMGS = (10, 11, 12, 13)


def ints(a):
    return [struct.unpack_from("<i", a, j)[0] for j in range(0, len(a) - len(a) % 4, 4)]


def decode(b, i, a):
    spec = INSTR.get((b, i))
    if not spec or struct.calcsize(spec[1]) > len(a):
        return None
    return dict(zip(spec[2], struct.unpack_from(spec[1], a)))


def show(b, i, a):
    d = decode(b, i, a)
    if d is None:
        return f"{b}[{i:02d}]({', '.join(map(str, ints(a)))})"
    parts = []
    for k, v in d.items():
        if k == "estado":
            v = STATE.get(v, v)
        parts.append(f"{k}={v}")
    if (b, i) == (2000, 0):
        parts.append("args=" + str(ints(a[8:])))
    return f"{INSTR[(b, i)][0]}({', '.join(parts)})"


# --- Construcción -------------------------------------------------------------

def stem(path):
    return os.path.basename(path).split(".")[0]


REG = {"si": "si", "di": "di", "ax": "ax", "bx": "bx", "cx": "cx", "dx": "dx", "bp": "bp"}


def regname(r):
    """«esi», «rsi», «r12d» → nombre común («si», «r12»)."""
    r = r.lstrip("%")
    m = re.fullmatch(r"r(\d+)[dwb]?", r)
    return f"r{m.group(1)}" if m else r[1:] if r[0] in "er" and r[1:] in REG else r


def resolve(dis, reg):
    """El valor de un registro antes de la llamada: (número, «fijo»|«base») o (None, «variable»).
    Los cmov se saltan: solo cambian el valor en el caso raro (fuera de rango, -1)."""
    lines = [m.groups() for m in (re.search(r"\t(\w+)\s+(\S+),(%\w+)$", ln) for ln in dis.splitlines()) if m]
    end, hops = len(lines), 0
    while True:
        for k in range(end - 1, -1, -1):
            op, src, dst = lines[k]
            if regname(dst) != reg or op.startswith("cmov") or op in ("test", "cmp"):
                continue
            if op == "mov" and src.startswith("$0x"):
                return int(src[1:], 16), "fijo"
            if op == "lea" and re.match(r"0x[0-9a-f]+\(%r", src):
                return int(src.split("(")[0], 16), "base"
            if op == "mov" and src.startswith("%") and hops < 3:
                reg, end, hops = regname(src), k, hops + 1
                break
            return None, "variable"
        else:
            return None, "variable"


def code_refs():
    """Llamadas del código a las funciones del gestor con el indicador a la vista."""
    if not (os.path.exists(ELF) and os.path.exists(CALLS)):
        print("sin binario plano en ~/bb-work/bb: no se miran los indicadores del código")
        return []
    want = {f"{CODE_SET:x}": "escribe", f"{CODE_GET:x}": "lee"}
    sites = []
    with open(CALLS) as fh:
        for line in fh:
            p = line.split()
            if len(p) == 3 and p[1] == "call" and p[2] in want:
                sites.append((int(p[0].rstrip(":"), 16), want[p[2]]))
    starts = sorted(int(x.split()[0], 16) for x in open(STARTS) if x.startswith("0x"))
    elf = open(ELF, "rb").read()
    phoff, = struct.unpack_from("<Q", elf, 0x20)
    phes, phn = struct.unpack_from("<HH", elf, 0x36)
    segs = [struct.unpack_from("<IIQQQQ", elf, phoff + k * phes) for k in range(phn)]
    segs = [(va, off, fs) for t, _f, off, va, _pa, fs in segs if t == 1]

    def at(va, n):
        for v, o, size in segs:
            if v <= va < v + size:
                return elf[o + va - v:o + va - v + n]
        return b""

    out = []
    with tempfile.TemporaryDirectory() as tmp:
        for site, verb in sites:
            fn = starts[bisect.bisect_right(starts, site) - 1]
            begin = fn if site - fn <= 2048 else site - 256
            blob = os.path.join(tmp, "b")
            open(blob, "wb").write(at(begin, site - begin))
            dis = subprocess.run(["objdump", "-D", "-b", "binary", "-m", "i386:x86-64",
                                  f"--adjust-vma={begin:#x}", blob], capture_output=True, text=True).stdout
            flag, how = resolve(dis, "si")
            out.append((site, fn, verb, flag, how))
    return out


def build():
    os.makedirs(OUT, exist_ok=True)
    idx = {"game": GAME, "lang": LANG, "texts": {}, "params": {}, "events": {}, "msb": {}, "esd": {}}
    print("textos…")
    for p in sorted(glob.glob(os.path.join(DATA, "msg", LANG, "*.msgbnd.dcx"))):
        for fid, d in F.bnd4(F.dcx(p), ids=True).items():
            idx["texts"].setdefault(fid, {}).update(F.fmg(d))
    print("parámetros…")
    defs = {}
    for d in F.bnd4(F.dcx(os.path.join(DATA, "paramdef", "paramdef.paramdefbnd.dcx"))).values():
        t, fields, size = F.paramdef(d)
        defs[t] = (fields, size)
    for nm, d in F.bnd4(F.dcx(os.path.join(DATA, "param", "gameparam", "gameparam.parambnd.dcx"))).items():
        t, size, rows = F.param(d)
        if t in defs and defs[t][1] == size:
            idx["params"][nm.split(".")[0]] = (defs[t][0], rows)
        else:
            print(f"  {nm}: no cuadra con su definición; no se usa")
    print("eventos, mapas y conversaciones…")
    for p in sorted(glob.glob(os.path.join(DATA, "event", "*.emevd.dcx"))):
        idx["events"][stem(p)] = F.emevd(F.dcx(p))
    for p in sorted(glob.glob(os.path.join(DATA, "map", "MapStudio", "*.msb.dcx"))):
        idx["msb"][stem(p)] = F.msb(F.dcx(p))
    for p in sorted(glob.glob(os.path.join(DATA, "script", "talk", "*.talkesdbnd.dcx"))):
        for nm, d in F.bnd4(F.dcx(p)).items():
            idx["esd"][(stem(p), nm.split(".")[0])] = F.esd(d)
    print("código…")
    idx["code"] = code_refs()
    eboot = os.path.join(GAME, "eboot.bin")
    idx["eboot"] = hashlib.sha256(open(eboot, "rb").read()).hexdigest() if os.path.exists(eboot) else "?"
    if not idx["eboot"].startswith(BB109):
        print("aviso: el eboot.bin no es el de la 1.09; las direcciones del código pueden no cuadrar")
    index(idx)
    with open(INDEX, "wb") as fh:
        pickle.dump(idx, fh, protocol=pickle.HIGHEST_PROTOCOL)
    n = collections.Counter(r[2] for r in idx["refs"])
    print(f"índice: {INDEX}")
    print(f"  {sum(map(len, idx['events'].values()))} eventos, {len(idx['instances'])} copias, "
          f"{len(idx['esd'])} conversaciones, {sum(map(len, idx['msb'].values()))} entidades de mapa, "
          f"{len(idx['code'])} llamadas del código")
    print("  referencias a indicadores: " + ", ".join(f"{k} {v}" for k, v in n.most_common()))


def instances(idx):
    """Cada evento tal como corre: las plantillas, con los argumentos de quien las arranca."""
    out = []  # (archivo, evento, copia, quién lo arranca, instrucciones)
    started = collections.defaultdict(list)
    for fname, events in idx["events"].items():
        for eid, (ins, _subs) in events.items():
            for b, i, a in ins:
                if (b, i) == (2000, 0) and len(a) >= 8:
                    slot, target = struct.unpack_from("<iI", a)
                    home = fname if target in events else "common" if target in idx["events"].get("common", {}) else None
                    if home:
                        started[(home, target)].append((slot, f"{fname} evento {eid}", a[8:]))
    for fname, events in idx["events"].items():
        for eid, ev in events.items():
            if ev[1] and started.get((fname, eid)):
                for slot, who, args in started[(fname, eid)]:
                    out.append((fname, eid, slot, who, F.instance(ev, args)))
            else:
                out.append((fname, eid, None, None, ev[0]))
    return out


def index(idx):
    refs = []  # (desde, hasta, tipo, verbo, lugar, detalle)
    buttons, lots, texts, ents = [], [], [], collections.defaultdict(list)
    entity_ids = {e for m in idx["msb"].values() for _k, _n, e, _p in m if e > 0}
    idx["instances"] = instances(idx)
    for n, (fname, eid, slot, who, ins) in enumerate(idx["instances"]):
        place = (fname, eid, slot)
        for k, (b, i, a) in enumerate(ins):
            d = decode(b, i, a)
            for v in set(ints(a)) & entity_ids:
                ents[v].append((place, k))
            if d is None:
                continue
            if (b, i) in READS and d.get("tipo") == 0:
                lo = d.get("flag", d.get("desde"))
                refs.append((lo, d.get("hasta", lo), "evento", "lee", place, k))
            elif (b, i) == (2003, 2):
                refs.append((d["flag"], d["flag"], "evento", "escribe", place, k))
            elif (b, i) == (2003, 22):
                refs.append((d["desde"], d["hasta"], "evento", "escribe", place, k))
            elif (b, i) == (2003, 4):
                lots.append((d["lote"], place, k))
            elif (b, i) == (3, 24):
                buttons.append((d["botón"], d["entidad"], place, k))
    for key, groups in idx["esd"].items():
        for gid, states in groups.items():
            for sid, entry, conds in states:
                place = (key, gid, sid)

                def walk_cmds(cmds):
                    for bank, cid, args in cmds:
                        vals = [int(t) if re.fullmatch(r"-?\d+", t) else None for t, _c in args]
                        if (bank, cid) == ESD_SET and vals and vals[0]:
                            refs.append((vals[0], vals[0], "conversación", "escribe", place, f"SetEventFlag({vals[0]}, {vals[1] if len(vals) > 1 else '?'})"))
                        if (bank, cid) == ESD_OPTION and len(vals) > 1 and vals[1]:
                            texts.append((vals[1], "conversación", place, f"opción {vals[0]}, texto {vals[1]}, indicador {vals[2] if len(vals) > 2 else '?'}"))
                            if len(vals) > 2 and vals[2] and vals[2] > 0:
                                refs.append((vals[2], vals[2], "conversación", "lee", place, f"opción {vals[0]} del menú (texto {vals[1]})"))
                        elif any(v and v > 10000 for v in vals):
                            for v in vals:
                                if v and v > 10000:
                                    texts.append((v, "conversación", place, f"c{bank}_{cid}({', '.join(t for t, _ in args)})"))
                        for _t, calls in args:
                            walk_calls(calls, f"argumento de c{bank}_{cid}")

                def walk_calls(calls, why):
                    for fn, cargs in calls:
                        if fn == ESD_GET and cargs:
                            refs.append((cargs[0], cargs[0], "conversación", "lee", place, why))

                def walk_conds(cs):
                    for text, calls, target, cmds, subs in cs:
                        walk_calls(calls, f"condición: {text[:120]}")
                        walk_cmds(cmds)
                        walk_conds(subs)

                walk_cmds(entry)
                walk_conds(conds)
    for pname, (fields, rows) in idx["params"].items():
        flagf = [f for f in fields if "flag" in f[0].lower() and f[1] in ("u32", "s32")]
        textf = [f for f in fields if re.search(r"text|msg", f[0], re.I) and f[1] in ("u32", "s32")]
        for rid, row in rows.items():
            for f in flagf:
                v = F.field(row, f)
                if v and v > 0:
                    refs.append((v, v, "parámetro", "usa", (pname, rid), f[0]))
            for f in textf:
                v = F.field(row, f)
                if v and v > 0:
                    texts.append((v, "parámetro", (pname, rid), f[0]))
    for site, fn, verb, flag, how in idx["code"]:
        if flag is not None:
            refs.append((flag, flag + (99 if how == "base" else 0), "código", verb, (site, fn), how))
    idx.update(refs=refs, buttons=buttons, lots=lots, textrefs=texts, entrefs=dict(ents))


# --- Consultas ----------------------------------------------------------------

def load():
    if not os.path.exists(INDEX):
        sys.exit("falta el índice: python3 -I tools/flow/flow.py build")
    with open(INDEX, "rb") as fh:
        return pickle.load(fh)


def where(idx, place, kind):
    if kind == "evento":
        fname, eid, slot = place
        return f"{fname} evento {eid}" + (f" copia {slot}" if slot is not None else "")
    if kind == "conversación":
        (bnd, esd), gid, sid = place
        return f"{bnd}/{esd} grupo {gid} estado {sid}"
    if kind == "parámetro":
        return f"{place[0]} fila {place[1]}"
    if kind == "código":
        return f"código {place[0]:#x} (función {place[1]:#x}, BB 1.09, 941f887a…5ae7)"
    return str(place)


def instr_at(idx, place, k):
    for fname, eid, slot, _who, ins in idx["instances"]:
        if (fname, eid, slot) == place:
            return show(*ins[k])
    return "?"


def ref_line(idx, r):
    lo, hi, kind, verb, place, det = r
    rng = f" (rango {lo}–{hi})" if hi != lo else ""
    if kind == "evento":
        det = instr_at(idx, place, det)
    elif kind == "código":
        det = {"fijo": "con el número fijo", "base": f"{lo} + una variable"}.get(det, det)
    return f"{verb:8s} {where(idx, place, kind)}: {det}{rng}"


def flag_refs(idx, n):
    return [r for r in idx["refs"] if r[0] <= n <= r[1]]


def seen_rows(n):
    """Lo visto en marcha para el indicador n: [(vuelta, estado, prueba)]."""
    if not os.path.exists(SEEN):
        return []
    out = []
    with open(SEEN) as fh:
        for line in fh:
            p = line.rstrip("\n").split("\t")
            if len(p) == 4 and p[1] == str(n):
                out.append((int(p[0], 16), int(p[2]), p[3]))
    return out


def seen_where(idx, back):
    """De la vuelta de 0x8013cfcc0 a la llamada y su función: si es una llamada directa conocida, la llamada; si no, la vuelta."""
    sites = {site for site, *_ in idx["code"]}
    site = back - 5 if back - 5 in sites else None
    starts = idx.get("starts")
    if starts is None and os.path.exists(STARTS):
        starts = idx["starts"] = sorted(int(x.split()[0], 16) for x in open(STARTS) if x.startswith("0x"))
    fn = starts[bisect.bisect_right(starts, back) - 1] if starts else None
    at = f"código {site:#x}" if site is not None else f"vuelta {back:#x}"
    return at + (f" (función {fn:#x}, BB 1.09, 941f887a…5ae7)" if fn is not None else "")


def cmd_seen(path, name):
    """Junta un flags-seen.tsv (vuelta, indicador, estado) en SEEN, sin repetir."""
    os.makedirs(OUT, exist_ok=True)
    have = set()
    if os.path.exists(SEEN):
        with open(SEEN) as fh:
            have = {tuple(line.split("\t")[:3]) for line in fh}
    new = 0
    with open(path) as src, open(SEEN, "a") as dst:
        for line in src:
            if line.startswith("#"):
                continue
            p = line.rstrip("\n").split("\t")
            if len(p) != 3 or tuple(p) in have:
                continue
            have.add(tuple(p))
            dst.write("\t".join(p + [name]) + "\n")
            new += 1
    print(f"{new} escrituras nuevas de «{name}»; en total {len(have)}, en {SEEN}")


def cmd_flag(idx, n, indent=""):
    rs = flag_refs(idx, n)
    seen = seen_rows(n)
    events = {e for m in idx["events"].values() for e in m}
    if n in events:
        print(f"{indent}(también es el número de un evento: se enciende cuando ese evento termina)")
    if not rs:
        print(f"{indent}nadie lo toca en eventos, conversaciones, parámetros ni código con número fijo")
    elif not seen and not any(r[3] in ("escribe", "usa") for r in rs):
        print(f"{indent}nadie lo escribe con número a la vista: lo pondrá el código con un número calculado "
              "o una instrucción de evento que flow.py aún no nombra; con --trace-flags se ve en marcha")
    for back, state, run in seen:
        print(f"{indent}{'escribe':8s} en marcha, {seen_where(idx, back)}: {'encendido' if state else 'apagado'} [{run}]")
    for verb in ("escribe", "usa", "lee"):
        for r in rs:
            if r[3] == verb:
                print(indent + ref_line(idx, r))


def entity_name(idx, ent):
    return [(m, k, nm, pos) for m, rows in idx["msb"].items() for k, nm, e, pos in rows if e == ent]


def text_name(idx, tid):
    for fid in sorted(idx["texts"]):
        if tid in idx["texts"][fid]:
            return idx["texts"][fid][tid]
    return None


def item_name(idx, cat, iid):
    fid = ITEM_FMG.get(cat)
    if fid is not None and iid in idx["texts"].get(fid, {}):
        return idx["texts"][fid][iid]
    for fid in NAME_FMGS:
        if iid in idx["texts"].get(fid, {}):
            return idx["texts"][fid][iid] + " (?)"
    return "?"


def event_flags(idx, place):
    """Lo que lee y escribe una copia de un evento, en una línea por instrucción."""
    for fname, eid, slot, _who, ins in idx["instances"]:
        if (fname, eid, slot) == place:
            for b, i, a in ins:
                if (b, i) in READS or (b, i) in ((2003, 2), (2003, 22), (2003, 4), (3, 24)):
                    yield show(b, i, a)


def cmd_text(idx, needle):
    low = needle.casefold()
    hits = [(fid, tid, t) for fid, m in idx["texts"].items() for tid, t in m.items() if low in t.casefold()]
    hits.sort(key=lambda h: (h[2].casefold() != low, len(h[2])))
    if not hits:
        print("ningún texto lo contiene")
    seen = set()
    for fid, tid, t in hits[:8]:
        if tid in seen:
            continue
        seen.add(tid)
        print(f"\ntexto {tid} (archivo {fid}): {t[:80]!r}")
        for v, kind, place, det in idx["textrefs"]:
            if v != tid:
                continue
            print(f"  {kind}: {where(idx, place, kind)}: {det}")
            if kind == "parámetro" and place[0] == "ActionButtonParam":
                for btn, ent, eplace, _k in idx["buttons"]:
                    if btn != place[1]:
                        continue
                    names = entity_name(idx, ent)
                    loc = "; ".join(f"{m} {nm or '(sin nombre)'} en ({p[0]:.1f}, {p[1]:.1f}, {p[2]:.1f})" for m, _k2, nm, p in names) or "?"
                    print(f"    botón {btn} sobre la entidad {ent}: {loc}")
                    print(f"    lo pone {where(idx, eplace, 'evento')}, que hace:")
                    flags = set()
                    for line in event_flags(idx, eplace):
                        print(f"      {line}")
                        flags.update(int(x) for x in re.findall(r"(?:flag|desde|hasta)=(\d+)", line))
                    for fl in sorted(flags):
                        writers = [r for r in flag_refs(idx, fl) if r[3] in ("escribe", "usa") and r[4] != eplace]
                        if writers:
                            print(f"      ¿quién toca {fl}?")
                            for r in writers[:6]:
                                print("        " + ref_line(idx, r))
                            if len(writers) > 6:
                                print(f"        … y {len(writers) - 6} más: flow.py flag {fl}")


def cmd_entity(idx, ent):
    names = entity_name(idx, ent)
    for m, k, nm, p in names:
        print(f"{k} de {m}: {nm or '(sin nombre)'} en ({p[0]:.2f}, {p[1]:.2f}, {p[2]:.2f})")
    if not names:
        print("no está en ningún mapa")
    for place, k in idx["entrefs"].get(ent, []):
        print(f"  {where(idx, place, 'evento')}: {instr_at(idx, place, k)}")


def cmd_event(idx, eid, fmap=None, slot=None):
    found = False
    for fname, e, s, who, ins in idx["instances"]:
        if e != eid or (fmap and fname != fmap) or (slot is not None and s != slot):
            continue
        found = True
        print(f"== {fname} evento {e}" + (f" copia {s}, la arranca {who}" if who else ""))
        if slot is None and s is not None and who and s != min(x[2] for x in idx["instances"] if x[1] == eid and x[0] == fname):
            continue
        for k, (b, i, a) in enumerate(ins):
            print(f"  {k:3d} {show(b, i, a)}")
    if not found:
        print("no hay ese evento")


def cmd_lot(idx, lot):
    fields, rows = idx["params"]["ItemLotParam"]
    row = rows.get(lot)
    if row is None:
        print("no hay ese lote")
        return
    v = {f[0]: F.field(row, f) for f in fields}
    for k in range(1, 9):
        iid, cat = v.get(f"lotItemId0{k}"), v.get(f"lotItemCategory0{k}")
        if iid:
            print(f"  {item_name(idx, cat, iid)} (objeto {iid}, categoría {cat}) x{v.get(f'lotItemNum0{k}')}")
    if v.get("getItemFlagId"):
        print(f"  al cogerlo enciende {v['getItemFlagId']}")
    for l2, place, k in idx["lots"]:
        if l2 == lot:
            print(f"  lo da {where(idx, place, 'evento')}: {instr_at(idx, place, k)}")


def cmd_talk(idx, name):
    keys = [k for k in idx["esd"] if k[1] == name]
    if not keys:
        print("no hay esa conversación")
    for key in keys:
        print(f"== {key[0]}/{key[1]}")
        for gid, states in idx["esd"][key].items():
            print(f" grupo {gid}")
            for sid, entry, conds in states:
                cmds = "; ".join(f"c{b}_{c}({', '.join(t for t, _ in args)})" for b, c, args in entry)
                print(f"  estado {sid}: {cmds}")

                def pc(cs, ind):
                    for text, _calls, target, cmds2, subs in cs:
                        extra = "; ".join(f"c{b}_{c}({', '.join(t for t, _ in args)})" for b, c, args in cmds2)
                        print(f"{ind}si {text[:160]} → estado {target}" + (f" [{extra}]" if extra else ""))
                        pc(subs, ind + "  ")
                pc(conds, "    ")


def cmd_flags(idx):
    labels = {}
    fields, rows = idx["params"].get("ItemLotParam", ([], {}))
    for lot, row in rows.items():
        v = {f[0]: F.field(row, f) for f in fields}
        fl = v.get("getItemFlagId")
        if fl and fl > 0 and fl not in labels:
            items = [item_name(idx, v.get(f"lotItemCategory0{k}"), v.get(f"lotItemId0{k}"))
                     for k in range(1, 9) if v.get(f"lotItemId0{k}")]
            labels[fl] = f"lote {lot}: {', '.join(items[:2])}" if items else f"lote {lot}"
    for lo, hi, kind, verb, place, _det in idx["refs"]:
        if lo != hi or lo <= 0 or lo in labels:
            continue
        if kind == "conversación":
            labels[lo] = f"{place[0][1]} ({verb})"
        elif kind == "evento":
            labels[lo] = f"{place[0]} ev {place[1]}"
        elif kind == "parámetro":
            labels[lo] = f"{place[0]} #{place[1]}"
        elif kind == "código":
            labels[lo] = f"código {place[1]:#x}"
    for fmap, evs in idx["events"].items():
        for eid in evs:
            if eid > 0 and eid not in labels:
                labels[eid] = f"{fmap} fin ev {eid}"
    if os.path.exists(SEEN):
        with open(SEEN) as fh:
            for line in fh:
                p = line.rstrip("\n").split("\t")
                if len(p) == 4 and p[1].isdigit() and int(p[1]) not in labels:
                    labels[int(p[1])] = f"en marcha ({p[3]})"
    out_path = os.path.join(OUT, "flags.tsv")
    with open(out_path, "w", encoding="utf-8") as fh:
        for fl in sorted(labels):
            clean = labels[fl].replace("\t", " ").replace("\n", " ").replace("\r", " ")
            fh.write(f"{fl}\t{clean}\n")
    print(f"{len(labels)} indicadores exportados a {out_path}")


def cmd_lamps(idx):
    """Las lámparas a las que se viaja (ReturnPointParam con warpChairNo), para host/test/routes/advance.sh (#112).

    Columnas: número en el menú de viaje, mapa, zona, punto de regreso, indicador de encendida (común 7000), el que viaja
    desde el Sueño (m21_00 evento 12107000: con él encendido, el juego lleva al punto de regreso), el que vuelve al Sueño
    (común 7200) y la posición de la lámpara en el .msb. Lo que falta, «-».
    """
    fields, rows = idx["params"]["ReturnPointParam"]
    chair = {rid: F.field(row, next(f for f in fields if f[0] == "warpChairNo")) for rid, row in rows.items()}
    lit, back, travel = {}, {}, {}
    for fname, _eid, _slot, _who, ins in idx["instances"]:
        for b, i, a in ins:
            if (b, i) != (2000, 0) or len(a) < 12:
                continue
            target = struct.unpack_from("<I", a, 4)[0]
            args = struct.unpack_from(f"<{(len(a) - 8) // 4}i", a, 8)
            if target == 7000 and len(args) >= 4:
                lit[args[1]] = args[3]  # charla, lámpara, condición, encendida
            elif target == 7200 and len(args) >= 3:
                back[args[1]] = args[0]  # indicador, lámpara, destino en el Sueño
            elif target == 12107000 and fname == "m21_00_00_00" and len(args) >= 3:
                travel[args[2]] = args[0]  # indicador, lápida, punto de regreso
    pos = {}
    for m, ents in idx["msb"].items():
        for _k, _n, e, p in ents:
            if e > 0:
                pos.setdefault(e, (m, p))
    names = idx["texts"].get(19, {})
    for rp in sorted(rows, key=lambda r: chair[r]):
        if chair[rp] < 0 or rp not in travel:
            continue
        lamp = rp - 1000  # la lámpara (objeto del .msb) y su punto de regreso van a la par: 2411951 y 2412951
        area, block = rp // 100000, rp // 10000 % 10
        m, p = pos.get(lamp, (f"m{area}_{block:02d}_00_00", None))
        where = " ".join(f"{v:.2f}" for v in p) if p else "- - -"
        name = names.get(area * 100 + block * 10, "-").strip().replace("\t", " ")
        print("\t".join(map(str, (chair[rp], m, name, rp, lit.get(lamp, "-"), travel[rp], back.get(lamp, "-"), where))))


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return
    cmd, rest = argv[0], argv[1:]
    if cmd == "build":
        build()
        return
    if cmd == "seen":
        cmd_seen(rest[0], rest[1] if len(rest) > 1 else os.path.basename(os.path.dirname(os.path.abspath(rest[0]))))
        return
    idx = load()
    if cmd == "flag":
        cmd_flag(idx, int(rest[0]))
    elif cmd == "text":
        cmd_text(idx, " ".join(rest))
    elif cmd == "entity":
        cmd_entity(idx, int(rest[0]))
    elif cmd == "event":
        fmap = rest[rest.index("--map") + 1] if "--map" in rest else None
        slot = int(rest[rest.index("--slot") + 1]) if "--slot" in rest else None
        cmd_event(idx, int(rest[0]), fmap, slot)
    elif cmd == "lot":
        cmd_lot(idx, int(rest[0]))
    elif cmd == "talk":
        cmd_talk(idx, rest[0])
    elif cmd == "flags":
        cmd_flags(idx)
    elif cmd == "lamps":
        cmd_lamps(idx)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
