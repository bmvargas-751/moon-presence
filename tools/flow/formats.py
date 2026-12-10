"""Lectores de los formatos de datos de Bloodborne (PS4) que usa tools/flow (#70).

Todo se lee del juego instalado; aquí solo hay código de formato, ningún dato del juego.
Medido con los archivos de la 1.09: BND4 con cabeceras de 36 bytes, FMG versión 2,
PARAMDEF versión 201, EMEVD 0xCC, ESD «fsSL» y MSB versión 3.
"""
import struct
import zlib


def cstr(b, o, n=None):
    end = b.find(b"\0", o, o + n if n else len(b))
    return b[o:end if end >= 0 else o + n].decode("ascii", "replace")


def wstr(b, o):
    e = o
    while b[e:e + 2] != b"\0\0":
        e += 2
    return b[o:e].decode("utf-16-le", "replace")


def dcx(path):
    """Un archivo .dcx descomprimido (DFLT, zlib); los que no son DCX, tal cual."""
    data = open(path, "rb").read()
    if data[:4] != b"DCX\0":
        return data
    k = data.find(b"DCA\0")
    if k < 0 or b"DFLT" not in data[:k]:
        raise ValueError(f"{path}: DCX que no es DFLT")
    return zlib.decompress(data[k + 8:])


def bnd4(data, ids=False):
    """{nombre del archivo, sin carpeta: bytes}; con ids, {número del archivo: bytes}."""
    if data[:4] != b"BND4":
        raise ValueError("no es BND4")
    n, = struct.unpack_from("<i", data, 0x0C)
    fhs, = struct.unpack_from("<q", data, 0x20)
    if fhs != 36:
        raise ValueError(f"BND4 con cabeceras de {fhs} bytes")
    out = {}
    for k in range(n):
        size, _usize, off, fid, name = struct.unpack_from("<qqIiI", data, 0x40 + k * fhs + 8)
        nm = wstr(data, name) if data[0x30] else cstr(data, name)
        out[fid if ids else nm.replace("\\", "/").split("/")[-1]] = data[off:off + size]
    return out


def fmg(data):
    """{id: texto}."""
    if data[2] != 2:
        raise ValueError(f"FMG versión {data[2]}")
    groups, _strings = struct.unpack_from("<ii", data, 0x0C)
    so, = struct.unpack_from("<q", data, 0x18)
    out = {}
    for g in range(groups):
        oi, first, last, _ = struct.unpack_from("<iiii", data, 0x28 + g * 16)
        for k in range(last - first + 1):
            p, = struct.unpack_from("<q", data, so + (oi + k) * 8)
            if p > 0:
                out[first + k] = wstr(data, p)
    return out


# --- Parámetros -------------------------------------------------------------

SIZE = {"u8": 1, "s8": 1, "u16": 2, "s16": 2, "u32": 4, "s32": 4, "f32": 4, "dummy8": 1}
CODE = {"u8": "B", "s8": "b", "u16": "H", "s16": "h", "u32": "I", "s32": "i", "f32": "f"}


def paramdef(data):
    """(tipo, [(nombre, tipo, byte, bit, bits)], tamaño de fila). bits = 0: campo entero."""
    nf, fsz = struct.unpack_from("<HH", data, 0x08)
    ptype = cstr(data, 0x0C, 0x20)
    # Versión 201, campos de 208 bytes; el nombre visible (64 bytes) puede ir en UTF-16 o no.
    if struct.unpack_from("<H", data, 0x2E)[0] != 201 or fsz != 208:
        raise ValueError(f"{ptype}: PARAMDEF de otra versión")
    fo, = struct.unpack_from("<q", data, 0x30)
    fields, off, unit = [], 0, None
    for k in range(nf):
        f = fo + k * fsz
        dtype = cstr(data, f + 0x40, 8)
        nbytes, = struct.unpack_from("<i", data, f + 0x64)
        name = cstr(data, f + 0x90, 0x20)
        if ":" in name:
            name, bits = name.split(":")
            bits, usize = int(bits), SIZE.get(dtype, 1)
            # Los bits comparten unidad si es del mismo tamaño (un relleno dummy8 va en el byte de un u8).
            if unit and unit[0] == usize and unit[2] + bits <= usize * 8:
                fields.append((name.strip(), dtype, unit[1], unit[2], bits))
                unit[2] += bits
            else:
                fields.append((name.strip(), dtype, off, 0, bits))
                unit = [usize, off, bits]
                off += usize
        else:
            unit = None
            fields.append((name.split("[")[0].strip(), dtype, off, 0, 0))
            off += nbytes
    return ptype, fields, off


def param(data):
    """(tipo, tamaño de fila, {id: bytes de la fila})."""
    nrows, = struct.unpack_from("<H", data, 0x0A)
    ptype = cstr(data, 0x0C, 0x20)
    rows = [struct.unpack_from("<iiqq", data, 0x40 + r * 24)[::2] for r in range(nrows)]
    offs = sorted({o for _, o in rows})
    gaps = [b - a for a, b in zip(offs, offs[1:])]
    size = min(gaps) if gaps else struct.unpack_from("<I", data, 0)[0] - offs[0]
    return ptype, size, {rid: data[o:o + size] for rid, o in rows}


def field(row, f):
    _, dtype, off, bit, bits = f
    if dtype not in CODE:
        return None
    v, = struct.unpack_from("<" + CODE[dtype], row, off)
    return (v >> bit) & ((1 << bits) - 1) if bits else v


# --- Eventos (EMEVD) ----------------------------------------------------------

def emevd(data):
    """{id: (instrucciones [(banco, índice, args)], sustituciones [(instr, destino, origen, largo)])}."""
    if data[:4] != b"EVD\0" or struct.unpack_from("<i", data, 8)[0] != 0xCC:
        raise ValueError("EMEVD de otra versión")
    ec, eo, _ic, io = struct.unpack_from("<qqqq", data, 0x10)
    _pc, po = struct.unpack_from("<qq", data, 0x50)
    _al, ao = struct.unpack_from("<qq", data, 0x70)
    out = {}
    for e in range(ec):
        eid, n, first, npar, poff, _rest = struct.unpack_from("<qqqqqB", data, eo + e * 0x30)
        ins = []
        for k in range(n):
            bank, idx, alen, aoff, _layer = struct.unpack_from("<iiqqq", data, io + first + k * 0x20)
            ins.append((bank, idx, data[ao + aoff:ao + aoff + alen] if alen > 0 else b""))
        subs = [struct.unpack_from("<qqqq", data, po + poff + k * 0x20) for k in range(npar)] if npar > 0 else []
        out[eid] = (ins, subs)
    return out


def instance(event, args):
    """Las instrucciones de un evento con los argumentos de un InitializeEvent puestos."""
    ins, subs = event
    ins = [(b, i, bytearray(a)) for b, i, a in ins]
    for k, dst, src, n in subs:
        if k < len(ins) and src + n <= len(args):
            ins[k][2][dst:dst + n] = args[src:src + n]
    return [(b, i, bytes(a)) for b, i, a in ins]


# --- Conversaciones (ESD) -----------------------------------------------------

# Operadores medidos en las conversaciones: «==» y «!=» separan las opciones del menú;
# «&&» y «||» unen condiciones. Los marcados con «?» no están medidos.
OPS = {0x8C: "+?", 0x8E: "-?", 0x8F: "*?", 0x90: "/?", 0x91: "<=?", 0x92: ">=?", 0x93: "<?",
       0x94: ">?", 0x95: "==", 0x96: "!=", 0x98: "&&", 0x99: "||"}


def expr(b, i):
    """(texto, [(función, [args enteros])]) de la expresión que empieza en b[i]."""
    st, calls = [], []
    while i < len(b):
        c = b[i]
        i += 1
        if c < 0x80:
            st.append(c - 64)
        elif c == 0x80:
            st.append(round(struct.unpack_from("<f", b, i)[0], 3)); i += 4
        elif c == 0x81:
            st.append(round(struct.unpack_from("<d", b, i)[0], 3)); i += 8
        elif c == 0x82:
            st.append(struct.unpack_from("<i", b, i)[0]); i += 4
        elif 0x84 <= c <= 0x8A:
            n = c - 0x84
            args = st[len(st) - n:] if n else []
            del st[len(st) - n:]
            fn = st.pop() if st else "?"
            calls.append((fn, [a for a in args if isinstance(a, int)]))
            st.append(f"f{fn}({', '.join(map(str, args))})")
        elif c in OPS:
            r, l_ = (st.pop() if st else "?"), (st.pop() if st else "?")
            st.append(f"({l_} {OPS[c]} {r})")
        elif c == 0xA1:
            break
        elif c == 0xA5:
            e = i
            while b[e:e + 2] != b"\0\0":
                e += 2
            st.append(repr(b[i:e].decode("utf-16-le", "replace"))); i = e + 2
        elif 0xA7 <= c <= 0xAE:
            st.append(f"r{c - 0xA7}:={st.pop() if st else '?'}")
        elif 0xAF <= c <= 0xB6:
            st.append(f"r{c - 0xAF}")
        else:
            st.append(f"<{c:02x}>")
    return " ; ".join(map(str, st)), calls


def esd(data):
    """{grupo: [(estado, entrada, condiciones)]}; entrada = [(banco, id, [expresiones])];
    condiciones = [(expresión, llamadas, estado destino, órdenes, subcondiciones)]."""
    if data[:4] != b"fsSL":
        raise ValueError("no es ESD")
    ds = 0x6C
    q = lambda o: struct.unpack_from("<q", data, ds + o)[0]
    ngroups, = struct.unpack_from("<i", data, 0x28)
    groups = {}

    def cmds(off, n):
        out = []
        for k in range(n if off >= 0 else 0):
            bank, cid, ao, ac = struct.unpack_from("<iiqq", data, ds + off + k * 0x18)
            out.append((bank, cid, [expr(data, ds + q(ao + a * 16)) for a in range(ac)]))
        return out

    def conds(off, n, sbase):
        out = []
        for k in range(n if off >= 0 else 0):
            co = q(off + k * 8)
            to, po, pc, so, sc, eo, _el = struct.unpack_from("<qqqqqqq", data, ds + co)
            text, calls = expr(data, ds + eo)
            out.append((text, calls, (to - sbase) // 0x48 if to >= 0 else None, cmds(po, pc), conds(so, sc, sbase)))
        return out

    for g in range(ngroups):
        gid, so, sc, _ = struct.unpack_from("<qqqq", data, ds + q(0x18) + g * 32)
        states = []
        for s in range(sc):
            sid, co, cc, eo, ec, _xo, _xc, _wo, _wc = struct.unpack_from("<9q", data, ds + so + s * 0x48)
            states.append((sid, cmds(eo, ec), conds(co, cc, so)))
        groups[gid] = states
    return groups


# --- Mapas (MSB) ----------------------------------------------------------------

def msb(data):
    """[(sección, nombre, entidad, (x, y, z))] de las partes y las regiones."""
    if data[:4] != b"MSB ":
        raise ValueError("no es MSB")
    out, p = [], 0x10
    while 0 < p < len(data):
        _ver, cnt, no = struct.unpack_from("<iiq", data, p)
        offs = [struct.unpack_from("<q", data, p + 16 + k * 8)[0] for k in range(cnt)]
        sec = wstr(data, no)
        for o in offs[:-1]:
            name = wstr(data, o + struct.unpack_from("<q", data, o)[0])
            if sec == "PARTS_PARAM_ST":
                pos = struct.unpack_from("<3f", data, o + 0x28)
                ent, = struct.unpack_from("<i", data, o + struct.unpack_from("<q", data, o + 0xB0)[0])
                out.append(("parte", name, ent, pos))
            elif sec == "POINT_PARAM_ST":
                pos = struct.unpack_from("<3f", data, o + 0x14)
                ent, = struct.unpack_from("<i", data, o + struct.unpack_from("<q", data, o + 0x48)[0])
                out.append(("región", name, ent, pos))
        p = offs[-1] if offs else 0
    return out
