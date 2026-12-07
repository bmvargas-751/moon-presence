#!/usr/bin/env python3
"""Exporta rasgos de un PE x86-64 de Windows sin Ghidra, en el mismo formato que ExportFeatures.java.

Nace porque Ghidra no termina de analizar DarkSoulsIII.exe (2026-12-06: tres intentos, horas en
analizadores que no aportan nada y al final se quedó sin memoria). Aquí todo sale del propio exe:
  - vtables: RTTI de MSVC. Cada Complete Object Locator (firma 1, pSelf = su propia RVA) da la
    clase (TypeDescriptor) y la vftable que lo apunta en vftable[-1]; las ranuras son los
    punteros a código que siguen.
  - funciones: cada entrada de .pdata es una función con su rango exacto (las encadenadas,
    UNW_FLAG_CHAININFO, son trozos de la función madre). Las funciones hoja no llevan .pdata: se
    toman los destinos de «call» y de saltos de cola directos que caen fuera de .pdata, hasta el
    primer ret o jmp sin ninguna rama pendiente más adelante.
  - instrucciones: objdump (GNU binutils) en sintaxis Intel, desensamblado lineal de cada rango.
    Así se ve también el código que sigue a los saltos hacia secciones cifradas, que Ghidra no sigue.
    Entre funciones, DS3 PC no lleva int3 sino bytes basura que desalinean el desensamblado lineal.
    Por eso objdump lee un ELF temporal con el mismo código y un símbolo en cada inicio de función:
    en cada símbolo vuelve a empezar.
  - por función, las mismas columnas que ExportFeatures.java: callees (call y saltos de cola a
    inicios de función, en orden), imports (por la IAT o por un thunk «jmp [IAT]»), vcalls
    (desplazamiento de «call [reg+disp]»; los saltos de cola «jmp [reg+disp]» van aparte, en la
    columna vjumps, porque ExportFeatures.java no los cuenta), cadenas (ASCII o UTF-16LE de >= 4 caracteres en el
    destino de un operando relativo a RIP), y huellas «shape» y «loose» propias.

Solo lee el exe y escribe metadatos FUERA del repo (llevan direcciones del juego).

Uso:
  python3 -I tools/pc/peexport.py --out ~/bb-work/ds3pc/export-propio --vtables-only DarkSoulsIII.exe
"""
import argparse
import bisect
import collections
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile

IMAGE_SCN_MEM_EXECUTE = 0x20000000


class PE:
    def __init__(self, data):
        self.data = data
        if data[:2] != b"MZ":
            raise ValueError("no es un PE (falta MZ)")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("no es un PE (falta la firma PE)")
        machine, nsec = struct.unpack_from("<HH", data, pe + 4)
        if machine != 0x8664:
            raise ValueError(f"máquina {machine:#x}: solo x86-64")
        optsize = struct.unpack_from("<H", data, pe + 20)[0]
        opt = pe + 24
        if struct.unpack_from("<H", data, opt)[0] != 0x20B:
            raise ValueError("cabecera opcional que no es PE32+")
        self.entry_rva = struct.unpack_from("<I", data, opt + 16)[0]
        self.base = struct.unpack_from("<Q", data, opt + 24)[0]
        ndirs = struct.unpack_from("<I", data, opt + 108)[0]
        self.dirs = [struct.unpack_from("<II", data, opt + 112 + 8 * i) for i in range(ndirs)]
        self.sections = []
        for i in range(nsec):
            name, vsize, va, rsize, roff = struct.unpack_from("<8sIIII", data, opt + optsize + 40 * i)
            chars = struct.unpack_from("<I", data, opt + optsize + 40 * i + 36)[0]
            self.sections.append((name.rstrip(b"\0").decode("ascii", "replace"), va, vsize, roff, rsize, chars))

    def section_of(self, rva):
        for s in self.sections:
            if s[1] <= rva < s[1] + max(s[2], s[4]):
                return s
        return None

    def read(self, rva, n):
        s = self.section_of(rva)
        if s is None:
            return None
        off = rva - s[1]
        if off + n > s[4]:
            return None  # fuera de los bytes del archivo (parte sin inicializar)
        return self.data[s[3] + off:s[3] + off + n]

    def cstring(self, rva, limit=512):
        b = self.read(rva, 1)
        if b is None:
            return None
        s = self.section_of(rva)
        off = s[3] + rva - s[1]
        end = self.data.find(b"\0", off, off + limit)
        return self.data[off:end] if end != -1 else None

    def is_exec(self, rva, excluded=()):
        s = self.section_of(rva)
        return s is not None and s[5] & IMAGE_SCN_MEM_EXECUTE and s[1] not in excluded


def demangle_type(name):
    """«.?AVGXDeviceContext@GXBS@@» -> «GXBS::GXDeviceContext». Las plantillas se dejan como están."""
    s = name
    for p in (".?AV", ".?AU"):
        if s.startswith(p):
            s = s[len(p):]
            break
    else:
        return name
    if not s.endswith("@@") or "?$" in s:
        return name
    return "::".join(reversed(s[:-2].split("@")))


def find_vtables(pe, excluded=()):
    """[(clase, offset_en_la_clase, va_vftable, [va_destino...])] a partir de la RTTI de MSVC."""
    cols = {}  # va del COL -> (clase, offset)
    for name, va, vsize, roff, rsize, chars in pe.sections:
        if chars & IMAGE_SCN_MEM_EXECUTE:
            continue
        n = rsize // 4
        words = memoryview(pe.data)[roff:roff + n * 4].cast("I")
        for i in range(n - 6):
            if words[i] == 1 and words[i + 5] == va + 4 * i:
                td = words[i + 3]
                raw = pe.cstring(td + 16)
                if raw and raw.startswith(b".?A"):
                    cols[pe.base + va + 4 * i] = (demangle_type(raw.decode("ascii", "replace")), words[i + 1])
    out = []
    for name, va, vsize, roff, rsize, chars in pe.sections:
        if chars & IMAGE_SCN_MEM_EXECUTE:
            continue
        n = rsize // 8
        qw = memoryview(pe.data)[roff:roff + n * 8].cast("Q")
        for i in range(n - 1):
            col = cols.get(qw[i])
            if col is None:
                continue
            slots = []
            j = i + 1
            while j < n and qw[j] >= pe.base and pe.is_exec(qw[j] - pe.base, excluded) and qw[j] not in cols:
                slots.append(qw[j])
                j += 1
            if slots:
                out.append((col[0], col[1], pe.base + va + 8 * (i + 1), slots))
    return out, len(cols)


def imports(pe):
    """{va de la entrada de la IAT: nombre de la función importada}."""
    out = {}
    rva, size = pe.dirs[1] if len(pe.dirs) > 1 else (0, 0)
    if not rva:
        return out
    off = 0
    while True:
        desc = pe.read(rva + off, 20)
        if desc is None:
            break
        ilt, _, _, name_rva, iat = struct.unpack("<IIIII", desc)
        if not (ilt or name_rva or iat):
            break
        src = ilt or iat
        k = 0
        while True:
            q = pe.read(src + 8 * k, 8)
            if q is None:
                break
            v = struct.unpack("<Q", q)[0]
            if v == 0:
                break
            if v >> 63:
                nm = f"Ordinal_{v & 0xFFFF}"
            else:
                raw = pe.cstring((v & 0x7FFFFFFF) + 2)
                nm = raw.decode("ascii", "replace") if raw else f"imp_{v:x}"
            out[pe.base + iat + 8 * k] = nm
            k += 1
        off += 20
    return out


def pdata(pe):
    """[(inicio_rva, fin_rva, raíz_rva)]: cada rango de .pdata con la función a la que pertenece."""
    rva, size = pe.dirs[3] if len(pe.dirs) > 3 else (0, 0)
    raw = pe.read(rva, size) if rva else None
    if not raw:
        return []
    entries = [struct.unpack_from("<III", raw, i) for i in range(0, size - 11, 12)]

    def parent(unwind, depth=0):
        b = pe.read(unwind & ~1, 4)  # bit 0 a 1: la entrada apunta directamente a otra RUNTIME_FUNCTION
        if b is None or depth > 32:
            return None
        if unwind & 1:
            rf = pe.read(unwind & ~1, 12)
            return struct.unpack("<III", rf) if rf else None
        flags, count = b[0] >> 3, b[2]
        if not flags & 4:
            return None
        rf = pe.read(unwind + 4 + 2 * ((count + 1) & ~1), 12)
        return struct.unpack("<III", rf) if rf else None

    out = []
    for begin, end, unwind in entries:
        if begin == 0 and end == 0:
            continue
        root, cur, depth = begin, (begin, end, unwind), 0
        while depth < 32:
            par = parent(cur[2])
            if par is None:
                break
            root, cur, depth = par[0], par, depth + 1
        out.append((begin, end, root))
    return out


LINE = re.compile(r"^ +([0-9a-f]+):\t(\S+)(?: +(.*?))?\s*$")
RIP_COMMENT = re.compile(r"\[rip[+-]0x[0-9a-f]+\]\s+# 0x([0-9a-f]+)")
SYMREF = re.compile(r"\s*<[^<>]*(?:<[^<>]*>[^<>]*)*>$")
BARE_TARGET = re.compile(r"^[0-9a-f]+$")
DIRECT = re.compile(r"^(?:QWORD PTR )?0x([0-9a-f]+)")
MEMREG = re.compile(r"^QWORD PTR \[(r[a-z0-9]+|e[a-z]+)(?:([+-])0x([0-9a-f]+))?\]$")
REGS = re.compile(r"\b(?:[re]?[abcd]x|[abcd][lh]|[re]?[sd]il?|[re]?[sb]pl?|r(?:[89]|1[0-5])[dwb]?|xmm\d+|ymm\d+|rip)\b")
PREFIXES = {"lock", "rep", "repz", "repe", "repnz", "repne", "notrack", "bnd", "data16", "addr32",
            "cs", "ds", "es", "fs", "gs", "ss"}
HEX = re.compile(r"0x([0-9a-f]+)")


def write_synced_elf(path, code, symbols):
    """ELF x86-64 mínimo: secciones [(va, bytes)] de código y un símbolo por cada va de «symbols».
    objdump vuelve a empezar en cada símbolo, así que la basura entre funciones no desalinea nada."""
    shstr = b"\0.text\0.symtab\0.strtab\0"
    nsec = len(code) + 4
    body, off, heads = [], 64, [b"\0" * 64]
    syms = [b"\0" * 24]
    for i, (va, data) in enumerate(code, 1):
        body.append(data)
        heads.append(struct.pack("<IIQQQQIIQQ", 1, 1, 6, va, off, len(data), 0, 0, 1, 0))
        off += len(data)
        syms += [struct.pack("<IBBHQQ", 1, 0x12, 0, i, s, 0) for s in sorted(symbols) if va <= s < va + len(data)]
    for name, typ, data, link, info, ent in ((7, 2, b"".join(syms), nsec - 2, 1, 24), (15, 3, b"\0f\0", 0, 0, 0),
                                             (1, 3, shstr, 0, 0, 0)):
        body.append(data)
        heads.append(struct.pack("<IIQQQQIIQQ", name, typ, 0, 0, off, len(data), link, info, 1, ent))
        off += len(data)
    with open(path, "wb") as fh:
        fh.write(struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\2\1\1", 2, 62, 1, 0, 0, off, 0, 64, 0, 0, 64, nsec, nsec - 1))
        for b in body:
            fh.write(b)
        for h in heads:
            fh.write(h)


def disassemble(exe, start, stop):
    """Líneas (va, mnemónico, operandos) de objdump entre dos va. Los destinos salen siempre como
    «0x…», sin el nombre del símbolo que añade objdump cuando el archivo los lleva."""
    cmd = ["objdump", "-d", "-M", "intel", "--no-show-raw-insn", f"--start-address={start:#x}",
           f"--stop-address={stop:#x}", exe]
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True, bufsize=1 << 20) as p:
        for line in p.stdout:
            m = LINE.match(line)
            if m:
                mn, ops = m.group(2), m.group(3) or ""
                while (mn in PREFIXES or mn.startswith("rex")) and ops:  # «rex.W call ...», «notrack jmp ...»
                    mn, _, ops = ops.partition(" ")
                    ops = ops.strip()
                if ops.endswith(">"):
                    ops = SYMREF.sub("", ops)
                    if "# " in ops:
                        ops = ops.replace("# ", "# 0x") if "# 0x" not in ops else ops
                    elif BARE_TARGET.match(ops):
                        ops = "0x" + ops
                yield int(m.group(1), 16), mn, ops
    if p.returncode:
        raise RuntimeError(f"objdump terminó con código {p.returncode}")


def read_string(pe, va, excluded):
    """Cadena C (ASCII o UTF-16LE) de al menos 4 caracteres, con las reglas de ExportFeatures.java."""
    rva = va - pe.base
    s = pe.section_of(rva)
    if s is None or (s[5] & IMAGE_SCN_MEM_EXECUTE and s[0] != ".text") or s[1] in excluded:
        return None
    buf = pe.read(rva, min(512, s[1] + s[4] - rva))
    if not buf:
        return None
    out = []
    for c in buf:
        if c == 0:
            break
        if c < 0x20 and c not in (9, 10) or c > 0x7E:
            out = None
            break
        out.append(chr(c))
    if out is not None and len(out) >= 4:
        return "".join(out)
    out, low = [], 0
    for i in range(0, len(buf) - 1, 2):
        c = buf[i] | buf[i + 1] << 8
        if c == 0:
            break
        if c < 0x20 and c not in (9, 10) or 0x7E < c < 0xA0 or 0xD800 <= c < 0xE000:
            return None
        low += c < 0x100
        out.append(chr(c))
    return "u:" + "".join(out) if len(out) >= 4 and 2 * low >= len(out) else None


def clean(s):
    return "".join(" " if c in "\t\n\r|" else c for c in s)


def fnv(h, s):
    for c in s:
        h = ((h ^ ord(c)) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return ((h ^ 10) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF


class Fn:
    __slots__ = ("size", "ninstr", "shape", "loose", "callees", "imports", "vcalls", "vjumps", "strings")

    def __init__(self):
        self.size = self.ninstr = 0
        self.shape = self.loose = 0xCBF29CE484222325
        self.callees, self.imports, self.vcalls, self.vjumps, self.strings = {}, {}, set(), set(), {}


def export_functions(pe, exe, out, excluded=(), extra_starts=()):
    iat = imports(pe)
    ranges = sorted((pe.base + b, pe.base + e, pe.base + r) for b, e, r in pdata(pe))
    text = [s for s in pe.sections if s[5] & IMAGE_SCN_MEM_EXECUTE and s[1] not in excluded]
    starts = [r[0] for r in ranges]
    roots = {r[2] for r in ranges}

    def in_pdata(va):
        i = bisect.bisect_right(starts, va) - 1
        return ranges[i][2] if i >= 0 and ranges[i][0] <= va < ranges[i][1] else None

    def in_text(t):
        return any(pe.base + x[1] <= t < pe.base + x[1] + x[2] for x in text)

    code = [(pe.base + s[1], bytes(pe.data[s[3]:s[3] + min(s[2], s[4])])) for s in text]

    def walk(leaves):
        """(función, va, mnemónico, operandos) de cada instrucción con dueño. Una hoja acaba en el primer
        ret o jmp sin ninguna rama pendiente más adelante; lo que sigue hasta otro inicio es basura."""
        with tempfile.TemporaryDirectory() as tmp:
            synced = os.path.join(tmp, "synced.elf")
            write_synced_elf(synced, code, set(starts) | leaves)
            for va0, data in code:
                leaf, pending = None, 0
                for va, mn, ops in disassemble(synced, va0, va0 + len(data)):
                    fo = in_pdata(va)
                    if fo is not None:
                        leaf = None
                        yield fo, va, mn, ops
                        continue
                    if va in leaves:
                        leaf, pending = va, va
                    if leaf is None:
                        continue
                    if mn in ("int3", "(bad)", ".byte"):
                        leaf = None
                        continue
                    yield leaf, va, mn, ops
                    if mn.startswith("j"):
                        m = DIRECT.match(ops)
                        t = int(m.group(1), 16) if m and not ops.startswith("QWORD") else 0
                        if va < t < va + (0x100 if mn == "jmp" else 0x2000) and t not in leaves and in_pdata(t) is None:
                            pending = max(pending, t)
                    if mn in ("ret", "jmp") and pending <= va:
                        leaf = None

    # Pasada 1: funciones hoja (destino de un call o salto directo fuera de .pdata, de un «lea» relativo
    # a RIP que apunta a código, o de una ranura de vtable) y thunks de imports. Se repite con las hojas
    # nuevas hasta que no aparece ninguna (como mucho 4 veces).
    leaves, thunks = {t for t in extra_starts if in_pdata(t) is None and in_text(t)}, {}
    for _ in range(4):
        new = set()
        for fo, va, mn, ops in walk(leaves):
            t = None
            if mn in ("call", "jmp"):
                m = DIRECT.match(ops)
                if m and not ops.startswith("QWORD"):
                    t = int(m.group(1), 16)
                    if mn == "jmp" and in_pdata(va) is None and abs(t - va) < 0x100:
                        t = None  # rama interna de una hoja
                elif mn == "jmp" and "[rip" in ops:
                    m = RIP_COMMENT.search(ops)
                    if m and int(m.group(1), 16) in iat:
                        thunks[va] = iat[int(m.group(1), 16)]
            elif mn == "lea" and "[rip" in ops:
                m = RIP_COMMENT.search(ops)
                t = int(m.group(1), 16) if m else None
            if t is not None and t not in leaves and in_pdata(t) is None and in_text(t):
                new.add(t)
        leaves |= new
        if not new:
            break
    func_starts = roots | leaves
    leaf_sorted = sorted(leaves)

    def owner(va):
        r = in_pdata(va)
        if r is not None:
            return r
        i = bisect.bisect_right(leaf_sorted, va) - 1
        if i < 0:
            return None
        lf = leaf_sorted[i]
        j = bisect.bisect_right(starts, lf)
        return lf if j >= len(starts) or starts[j] > va else None

    # Pasada 2: rasgos por función.
    fns = collections.defaultdict(Fn)
    for b, e, r in ranges:
        fns[r].size += e - b
    for fo, va, mn, ops in walk(leaves):
        if fo in leaves and in_pdata(va) is None:
            fns[fo].size = va - fo + 1  # se corrige con cada instrucción
        f = fns[fo]
        f.ninstr += 1
        shape_ops = HEX.sub(lambda m: m.group(0) if int(m.group(1), 16) < 0x1000 else "#", ops.split("  #")[0])
        f.shape = fnv(f.shape, mn + " " + shape_ops)
        f.loose = fnv(f.loose, mn + " " + REGS.sub("r", shape_ops))
        is_call, is_jump = mn == "call", mn.startswith("j")
        m = RIP_COMMENT.search(ops)
        if m:
            t = int(m.group(1), 16)
            if t in iat:
                if is_call or is_jump:
                    f.imports[iat[t]] = None
            elif not (is_call or is_jump) and len(f.strings) < 40:
                st = read_string(pe, t, excluded)
                if st is not None:
                    f.strings[clean(st[:160])] = None
            continue
        if is_call or is_jump:
            d = DIRECT.match(ops)
            if d and not ops.startswith("QWORD"):
                t = int(d.group(1), 16)
                if t in thunks:
                    f.imports[thunks[t]] = None
                elif t in func_starts and (is_call or owner(t) != fo):
                    f.callees[t] = None
            elif is_call or mn == "jmp":
                mr = MEMREG.match(ops)
                if mr:
                    disp = int(mr.group(3), 16) * (-1 if mr.group(2) == "-" else 1) if mr.group(3) else 0
                    (f.vcalls if is_call else f.vjumps).add(f"{disp:#x}")
    entry = pe.base + pe.entry_rva
    with open(os.path.join(out, "functions.tsv"), "w", encoding="utf-8") as fh:
        fh.write("addr\tname\tsize\tninstr\tshape\tloose\tcallees\timports\tvcalls\tstrings\tpm4\tvjumps\n")
        for a in sorted(fns):
            f = fns[a]
            if f.ninstr == 0:
                continue
            name = "entry" if a == entry else thunks.get(a) and f"thunk_{thunks[a]}" or f"FUN_{a:x}"
            fh.write(f"{a:x}\t{name}\t{f.size}\t{f.ninstr}\t{f.shape:x}\t{f.loose:x}\t"
                     f"{','.join(f'{c:x}' for c in f.callees)}\t{','.join(f.imports)}\t"
                     f"{','.join(sorted(f.vcalls))}\t{'|'.join(f.strings)}\t\t{','.join(sorted(f.vjumps))}\n")
    return len([f for f in fns.values() if f.ninstr]), len(ranges), len(set(r for *_, r in ranges)), len(leaves), len(thunks)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("exe")
    ap.add_argument("--out", required=True)
    ap.add_argument("--vtables-only", action="store_true")
    ap.add_argument("--exclude", default="", help="RVA de secciones que no son código útil, separadas por comas")
    args = ap.parse_args(argv)
    with open(args.exe, "rb") as fh:
        data = fh.read()
    pe = PE(data)
    excluded = tuple(int(x, 16) for x in args.exclude.split(",") if x)
    os.makedirs(args.out, exist_ok=True)
    vts, ncols = find_vtables(pe, excluded)
    with open(os.path.join(args.out, "vtables.tsv"), "w", encoding="utf-8") as fh:
        fh.write("clase\tetiqueta\tvtable\tranura\tdestino\tdestino_nombre\n")
        for cls, off, vt, slots in vts:
            label = "vftable" if off == 0 else f"vftable@{off:#x}"
            for i, t in enumerate(slots):
                fh.write(f"{cls}\t{label}\t{vt:x}\t{i}\t{t:x}\tFUN_{t:x}\n")
    with open(os.path.join(args.out, "program.txt"), "w", encoding="utf-8") as fh:
        fh.write(f"archivo\t{os.path.basename(args.exe)}\nsha256\t{hashlib.sha256(data).hexdigest()}\n")
        fh.write(f"base\t{pe.base:#x}\nextractor\tpeexport.py\n")
        for s in pe.sections:
            fh.write(f"seccion\t{s[0]}\t{pe.base + s[1]:#x}\t{s[2]:#x}\t{'x' if s[5] & IMAGE_SCN_MEM_EXECUTE else '-'}\n")
    print(f"{ncols} COL; {len(vts)} vftables; {sum(len(s) for *_, s in vts)} ranuras -> {args.out}")
    if not args.vtables_only:
        slots = {t for *_, sl in vts for t in sl}
        nf, nr, nroot, nleaf, nthunk = export_functions(pe, args.exe, args.out, excluded, slots)
        print(f".pdata: {nr} rangos, {nroot} funciones; hojas sin .pdata: {nleaf}; thunks de imports: {nthunk}; "
              f"funciones exportadas: {nf} -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
