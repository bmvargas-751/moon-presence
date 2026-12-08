#!/usr/bin/env python3
"""Traduce los shaders GCN de BB a HLSL (SM 5.0), antes de jugar.

Uso: python3 -I tools/shaders/hlsl.py <carpeta bin> <salida> [prefijo]
Escribe <salida>/<clave>.hlsl (clave = hash del propio shader) y list.tsv (clave, perfil, archivo).

Cada píxel o vértice es un solo carril: las máscaras de 64 bits son 0 o ~0 y «exec» dice si el
carril está activo. Las ramas vuelven a ser if/else/while.
"""
import collections
import glob
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import container  # noqa: E402
import gcn  # noqa: E402

VCC, M0, EXEC = 106, 124, 126
ALL = "4294967295u"
PROFILE = {"VS": "vs_5_0", "PS": "ps_5_0", "CS": "cs_5_0", "ES": "vs_5_0", "GS": "gs_5_0",
           "LS": "vs_5_0", "HS": "hs_5_0", "DS": "ds_5_0"}

PRELUDE = """static const float FMAX = 3.402823466e+38;
float rsqc(float x) { return min(rsqrt(x), FMAX); }
float rcpc(float x) { return clamp(1.0 / x, -FMAX, FMAX); }
float log2c(float x) { return max(log2(x), -FMAX); }
int sx24(uint x) { return (int)(x << 8) >> 8; }
uint m32(bool b) { return b ? 4294967295u : 0u; }
uint mulhi(uint a, uint b) {
    uint al = a & 0xffff, ah = a >> 16, bl = b & 0xffff, bh = b >> 16;
    uint m = ah * bl + (al * bl >> 16), n = al * bh + (m & 0xffff);
    return ah * bh + (m >> 16) + (n >> 16);
}
float4 cubef(float3 d) {  // cara, sc, tc y 2*eje mayor, como GCN
    float3 a = abs(d);
    if (a.z >= a.x && a.z >= a.y) return d.z < 0 ? float4(5, -d.x, -d.y, 2 * d.z) : float4(4, d.x, -d.y, 2 * d.z);
    if (a.y >= a.x) return d.y < 0 ? float4(3, d.x, -d.z, 2 * d.y) : float4(2, d.x, d.z, 2 * d.y);
    return d.x < 0 ? float4(1, d.z, -d.y, 2 * d.x) : float4(0, -d.z, -d.y, 2 * d.x);
}
float3 cubed(float s, float t, float f) {
    float2 u = (float2(s, t) - 1.5) * 2;
    int i = (int)(f + 0.5) % 8;
    if (i == 0) return float3(1, -u.y, -u.x);
    if (i == 1) return float3(-1, -u.y, u.x);
    if (i == 2) return float3(u.x, 1, u.y);
    if (i == 3) return float3(u.x, -1, -u.y);
    if (i == 4) return float3(u.x, -u.y, 1);
    return float3(-u.x, -u.y, -1);
}
"""


class Unsupported(Exception):
    pass


class Translator:
    def __init__(self, sh):
        self.sh, self.stage = sh, sh.stage
        self.insts = gcn.decode(sh.words)
        self.index = {i.pc: k for k, i in enumerate(self.insts)}
        self.index[len(sh.words)] = len(self.insts)
        self.seen = set()  # instrucciones por las que ha pasado region()
        self.out, self.indent = [], 1
        self.regs, self.cbs, self.texs, self.uavs, self.samplers = set(), {}, {}, {}, {}
        self.mrt, self.attrs, self.flat, self.params, self.misc = {}, set(), set(), set(), set()
        self.use, self.sym, self.lit, self.pk, self.cube, self.sizes = set(), {}, {}, {}, {}, set()
        self.exec_true, self.true_masks, self.live, self.open = True, set(), None, False
        self.tmp = 0
        self.num, self.vertex, self.ring = {}, {}, set()  # enteros en registros escalares; vértice de entrada; datos del anillo
        self.so = []  # salida a búfer (copia de geometría): (búfer, palabra, componentes)
        self.user()
        if self.stage == "GS":
            self.vertex = {256 + v: k for k, v in enumerate((0, 1, 3, 4, 5, 6))}
            self.reads = set()
        # Teselación: las etapas hablan por memoria local. Se traduce como si cada grupo tuviera un solo parche (el 0).
        # LS y DS calculan direcciones con números conocidos; con estas bases se sabe qué lee cada acceso.
        self.tess = None
        if self.stage == "LS":
            self.num[257] = 0  # v1: vértice dentro del grupo
        elif self.stage == "DS":
            self.num[258] = 0  # v2: parche dentro del grupo
            self.tess = (0, 0x400, 1, 0x8000, 0x400, 0x10000, 0x8000)
            self.ring_pc = set()
        elif self.stage == "HS":
            h = sh.hull
            a, b = h["inputs"] * 16 * h["cps_in"], h["cp_stride"] * h["cps_out"]
            self.tess = (h["inputs"] * 16, h["cp_stride"], 1, a, h["consts"] * 16, a + b, b)
            self.barrier = None

    # ---- descriptores -----------------------------------------------------------------------------------
    def user(self):
        self.udata = {}
        for kind, slot, reg, extra in self.sh.slots:
            if kind in (0, 4):
                size = 8 if slot in (self.sh.textures if kind == 0 else self.sh.uavs) and (
                    self.sh.textures if kind == 0 else self.sh.uavs)[slot][0] in (2, 3, 4, 6, 8, 14, 15) else 4
                name = "T" if kind == 0 else "U"
            else:
                name, size = {1: ("S", 4), 2: ("B", 4), 7: ("GDS", 1), 18: ("FETCH", 2), 19: ("TT", 2), 20: ("UT", 2),
                              21: ("ST", 2), 22: ("BT", 2), 23: ("VB", 2), 26: ("GLOBAL", 2), 27: ("EUD", 2),
                              24: ("SO", 2)}[kind]
            for i in range(size):
                self.udata[reg + i] = (name, slot, i)
        self.sym = {r: v for r, v in self.udata.items() if r < 16}

    def table(self, name, slot, off):
        """Descriptor al que apunta una tabla, en la posición off (dwords)."""
        if name == "EUD":
            return self.udata.get(16 + off)
        if name in ("TT", "UT"):
            return name[0], slot + off // 8, off % 8
        if name in ("BT", "ST"):
            return name[0], slot + off // 4, off % 4
        if name == "SO":  # búferes de salida, 4 palabras cada uno
            return "SO", off // 4, off % 4
        if name == "GLOBAL":  # anillos de geometría: 2 escribe ES, 3 lee GS, 4 escribe GS, 8 lee la copia
            return "RING", off // 4, off % 4
        return None

    def desc(self, reg, kinds):
        s = self.sym.get(reg)
        if not s or s[0] not in kinds or s[2] != 0:
            raise Unsupported(f"descriptor desconocido en s{reg}: {s}")
        return s[0], s[1]

    # ---- texto ------------------------------------------------------------------------------------------
    def line(self, text):
        self.out.append("  " * (self.indent + self.open) + text)

    def reg(self, r):
        n = f"v{r - 256}" if r >= 256 else f"s{r}"
        self.regs.add(n)
        return n

    def u(self, s, lit=None):
        if s >= 256 or s < 128:
            if s == EXEC or s == EXEC + 1:
                return ALL if self.exec_true or self.open else "ex"
            return self.reg(s)
        if s <= 192:
            return f"{s - 128}u"
        if s <= 208:
            return f"{(192 - s) & 0xFFFFFFFF}u"
        if 240 <= s <= 247:
            return f"{struct.unpack('<I', struct.pack('<f', self.const(s)))[0]}u"
        if s == 255:
            return f"{lit}u"
        if s == 253:
            return "scc"
        if s == 251:
            return f"({self.reg(VCC)} == 0 ? 1u : 0u)"
        if s == 252:
            return "(ex == 0 ? 1u : 0u)"
        raise Unsupported(f"operando {s}")

    @staticmethod
    def const(s):
        return (0.5, -0.5, 1.0, -1.0, 2.0, -2.0, 4.0, -4.0)[s - 240]

    def f(self, s, lit=None):
        if 240 <= s <= 247:
            return f"({self.const(s)})"
        if s == 128:
            return "0.0"
        if s == 255:
            v = struct.unpack("<f", struct.pack("<I", lit))[0]
            if v == v and abs(v) != float("inf") and (v == 0 or abs(v) > 1.2e-38):
                return f"({v!r})"
        return f"asfloat({self.u(s, lit)})"

    def records(self, i, s):
        """Número de elementos de un búfer, leído en su descriptor (palabra 2): así comprueba el juego los límites al escribir."""
        kind, slot, word = self.sym[s]
        if kind not in "TU" or word != 2 or (self.sh.textures if kind == "T" else self.sh.uavs)[slot][0] in (2, 3, 4, 6, 8, 14, 15):
            raise Unsupported(f"{i.op} lee un descriptor como dato: {self.sym[s]}")
        self.sizes.add(kind.lower() + str(slot))
        return f"size_{kind.lower()}{slot}()"

    def srcs(self, i, kind):
        out = []
        for n, s in enumerate(i.f["src"]):
            if kind != "f":
                # el tercero, y en las de un operando el segundo, son de relleno
                own = s < 128 and s in self.sym and n < (1 if i.op in gcn.VOP1 else 2) and i.op not in ("mov_b32", "cselect_b32")
                e = self.records(i, s) if own else self.u(s, i.f.get("lit"))
                out.append(f"asint({e})" if kind == "i" else e)
                continue
            e = self.f(s, i.f.get("lit"))
            if i.f.get("abs", 0) >> n & 1:
                e = f"abs({e})"
            if i.f.get("neg", 0) >> n & 1:
                e = f"(-{e})"
            out.append(e)
        return out

    # ---- escrituras -------------------------------------------------------------------------------------
    def forget(self, r):
        for d in (self.sym, self.lit, self.pk, self.cube, self.num, self.vertex):
            d.pop(r, None)

    def vec(self):
        """Antes de una escritura vectorial: si el carril puede estar apagado, dentro de un if."""
        if not self.exec_true and not self.open:
            self.line(("[branch] " if self.stage == "CS" else "") + "if (ex != 0) {")
            self.open = True

    def close(self):
        if self.open:
            self.open = False
            self.line("}")

    def setv(self, r, expr):
        self.vec()
        self.forget(256 + r)
        self.line(f"{self.reg(256 + r)} = {expr};")

    def setf(self, i, expr):
        m = i.f.get("omod", 0)
        if m:
            expr = f"({expr}) * {('', '2.0', '4.0', '0.5')[m]}"
        if i.f.get("clamp"):
            expr = f"saturate({expr})"
        self.setv(i.f["dst"], f"asuint({expr})")

    def sets(self, r, expr):
        self.close()
        self.forget(r)
        self.true_masks.discard(r & ~1)
        if r in (EXEC, EXEC + 1):
            raise Unsupported("escritura de 32 bits en exec")
        self.line(f"{self.reg(r)} = {expr};")

    def mask(self, r, expr, true=False):
        """Máscara de carriles en un par de registros (la mitad alta es igual y no se usa)."""
        self.close()
        if r == EXEC:
            self.exec_true = true
            self.line(f"ex = {expr};")
            return
        self.forget(r), self.forget(r + 1)
        self.line(f"{self.reg(r)} = {expr}; {self.reg(r + 1)} = {self.reg(r)};")
        self.true_masks.discard(r)
        if true:
            self.true_masks.add(r)

    def is_true(self, s):
        return self.exec_true if s == EXEC else s in self.true_masks or s == 193

    # ---- memoria ----------------------------------------------------------------------------------------
    def cb(self, slot, dword):
        """Constante: dword es un número o una expresión en dwords."""
        if slot == 15 and 15 not in self.sh.cbuffers:
            self.cbs[15] = 0  # tabla de constantes dentro del shader
            name = "icb"
        else:
            name = f"cb{slot}"
            size = dword // 4 + 1 if isinstance(dword, int) else 4096
            self.cbs[slot] = min(4096, max(self.cbs.get(slot, 1), size))
        if isinstance(dword, int):
            return f"{name}[{dword // 4}].{'xyzw'[dword % 4]}"
        return f"{name}[({dword}) >> 2][({dword}) & 3]"

    def known(self, s, lit=None):
        return s - 128 if 128 <= s <= 192 else 192 - s if 192 < s <= 208 else lit if s == 255 else self.num.get(s)

    def fold(self, i):
        """Resultado de una cuenta con enteros si se conocen todos sus operandos."""
        fn = {"mov_b32": lambda a: a, "readfirstlane_b32": lambda a: a, "add_i32": lambda a, b: a + b, "add_u32": lambda a, b: a + b,
              "sub_i32": lambda a, b: a - b, "mul_i32_i24": lambda a, b: a * b, "mul_u32_u24": lambda a, b: a * b,
              "mul_lo_i32": lambda a, b: a * b, "mul_lo_u32": lambda a, b: a * b, "mul_i32": lambda a, b: a * b,
              "mad_i32_i24": lambda a, b, c: a * b + c, "mad_u32_u24": lambda a, b, c: a * b + c,
              "sad_u32": lambda a, b, c: abs(a - b) + c, "lshlrev_b32": lambda a, b: b << a, "lshl_b32": lambda a, b: a << b, "lshrrev_b32": lambda a, b: b >> a,
              "bfe_u32": lambda a, b, c: a >> b & (1 << c) - 1, "bfe_i32": lambda a, b: a >> (b & 31) & (1 << (b >> 16)) - 1}.get(i.op)
        if not fn or i.enc not in ("VOP1", "VOP2", "VOP3", "SOP1", "SOP2"):
            return None
        a = [self.known(x, i.f.get("lit")) for x in i.f["src"][:fn.__code__.co_argcount]]
        return None if None in a else fn(*a)

    def smrd(self, i):
        f, op = i.f, i.op
        if op in ("dcache_inv", "dcache_inv_vol"):
            return
        n = int(op.split("dword")[1].lstrip("x") or 1) if "dword" in op else 0
        off = f["off"] if f["imm"] else f.get("lit", 0) if f["off"] == 255 else None
        src = self.sym.get(f["base"])
        if op.startswith("buffer_load"):
            kind, slot = self.desc(f["base"], ("B", "T"))
            dyn = None if off is not None else f"({self.u(f['off'])} >> 2)"
            if dyn and f["dst"] <= f["off"] < f["dst"] + n - 1:  # la carga pisa su propia posición: se guarda antes
                self.tmp += 1
                self.close()
                self.line(f"uint at{self.tmp} = {dyn};")
                dyn = f"at{self.tmp}"
            if self.tess and (kind, slot) == ("B", 19):  # medidas de la memoria local
                if off is None:
                    raise Unsupported("medidas de teselación sin posición fija")
                for k in range(n):
                    v = self.tess[off + k] if off + k < len(self.tess) else 0
                    self.sets(f["dst"] + k, f"{v}u")
                    self.num[f["dst"] + k] = v
                return
            if kind == "T":  # constantes en un búfer estructurado: se lee como memoria lineal
                per = max(1, (self.sh.textures.get(slot) or self.sh.uavs.get(slot) or (0, 4))[1] // 4)  # paso del búfer
                self.texs[slot] = ("buf", per * 4)
                at = [str(off + k) if dyn is None else f"({dyn} + {k})" for k in range(n)]
                vals = [f"t{slot}[{a} / {per}u].d[{a} % {per}u]" for a in at]
                self.tmp += 1
                self.close()
                self.line(" ".join(f"uint l{self.tmp}_{k} = {v};" for k, v in enumerate(vals)))
                for k in range(n):
                    self.sets(f["dst"] + k, f"l{self.tmp}_{k}")
                return
            vals = [self.cb(slot, off + k) if dyn is None else self.cb(slot, f"{dyn} + {k}") for k in range(n)]
            for k in range(n):
                self.sets(f["dst"] + k, vals[k])
            return
        if not src or off is None:
            raise Unsupported(f"lectura de tabla desconocida {src}")
        found = [self.table(src[0], src[1], off + k) for k in range(n)]
        for k, s in enumerate(found):
            self.forget(f["dst"] + k)
            self.true_masks.discard(f["dst"] + k & ~1)
            if s:
                self.sym[f["dst"] + k] = s

    def address(self, i):
        f = i.f
        parts, va = [], f["vaddr"]
        index = None
        if f["idxen"]:
            index, va = self.reg(256 + va), va + 1
        if f["offen"]:
            parts.append(self.reg(256 + va))
        if f["off"]:
            parts.append(f"{f['off']}u")
        if f["soff"] != 128:
            parts.append(self.u(f["soff"]))
        return index, " + ".join(parts) or "0u"

    def buffer(self, i):
        f, op = i.f, i.op.lstrip("t")
        kind, slot = self.desc(f["srsrc"], ("B", "T", "U", "RING", "SO"))
        if kind == "RING":
            return self.ring_access(i, slot)
        if kind == "SO":
            return self.stream_out(i, slot)
        n = 1 if "atomic" in op else {"x": 1, "xy": 2, "xyz": 3, "xyzw": 4}.get(op.split("_")[-1])
        if not n and "dword" not in op:
            raise Unsupported(i.op)
        n = n or int(op.split("dword")[1].lstrip("x") or 1)
        if i.enc == "MTBUF" and f["dfmt"] not in (4, 11, 13, 14):
            raise Unsupported(f"formato de búfer {f['dfmt']}")
        index, off = self.address(i)
        if kind == "B":
            if index:
                off = f"{index} * 16u + {off}"
            self.vec()
            self.tmp += 1
            self.line(f"uint a{self.tmp} = ({off}) >> 2;")
            for k in range(n):
                self.setv(f["vdata"] + k, self.cb(slot, f"a{self.tmp} + {k}"))
            return
        table = self.sh.textures if kind == "T" else self.sh.uavs
        stride = table[slot][1] if slot in table else self.sh.uavs[slot][1] if kind == "T" and slot in self.sh.uavs else 4
        if kind == "T" and slot in table and table[slot][0] == 0:  # Buffer<uint…>, como en los DXBC de DS3 PC
            if "load_format" not in op or f["offen"] or f["off"] or f["soff"] != 128 or not index:
                raise Unsupported(f"búfer con formato: {i.op}")
            self.texs[slot] = ("typed", 0)
            self.vec()
            self.tmp += 1
            self.line(f"uint4 l{self.tmp} = t{slot}.Load({index});")
            t = self.tmp
            for k in range(n):
                self.setv(f["vdata"] + k, f"l{t}.{'xyzw'[k]}")
            return None
        raw = kind == "U" and slot in table and table[slot][0] == 19  # RWByteAddressBuffer
        if raw != (not index) or raw and not ("load" in op or "store" in op):
            raise Unsupported("búfer sin índice")
        (self.texs if kind == "T" else self.uavs)[slot] = ("raw" if raw else "buf", stride)
        self.vec()
        self.tmp += 1
        t = self.tmp
        if raw:
            self.line(f"uint a{t} = {off};")
            if "store" in op:
                for k in range(n):
                    self.line(f"u{slot}.Store(a{t} + {4 * k}u, {self.reg(256 + f['vdata'] + k)});")
                return
            ref = lambda k: f"u{slot}.Load(a{t} + {4 * k}u)"
        else:
            self.line(f"uint i{t} = {index}, a{t} = ({off}) >> 2;")
            ref = lambda k: f"{kind.lower()}{slot}[i{t}].d[a{t} + {k}]"
        if "load" in op:
            for k in range(n):
                self.line(f"uint l{t}_{k} = {ref(k)};")
            for k in range(n):
                self.setv(f["vdata"] + k, f"l{t}_{k}")
        elif "store" in op:
            # Todo el grupo escribe ahí lo mismo; el compilador lo rechaza por carrera. Basta un hilo.
            one = "if (tid.x == 0) " if kind == "U" and slot in table and table[slot][2] == "wUavCounter" else ""
            for k in range(n):
                self.line(f"{one}{ref(k)} = {self.reg(256 + f['vdata'] + k)};")
        elif op == "atomic_add":
            self.line(f"uint l{t}; InterlockedAdd({ref(0)}, {self.reg(256 + f['vdata'])}, l{t});")
            if f["glc"]:
                self.setv(f["vdata"], f"l{t}")
        else:
            raise Unsupported(i.op)

    def stream_out(self, i, buf):
        """Copia de geometría que escribe un búfer de salida. En D3D11 lo hace la declaración: cada escritura es una
        salida propia, SOA3 = búfer 0, palabra 3, y sobran el índice (escritura + carril) y el límite de vértices."""
        f = i.f
        n = {"x": 1, "xy": 2, "xyz": 3, "xyzw": 4}.get(i.op.split("_")[-1])
        if self.stage != "COPY" or not i.op.startswith("tstore_format") or not n or not f["idxen"] or f["offen"]:
            raise Unsupported(f"salida a búfer: {i.op}")
        if (f["dfmt"], f["nfmt"]) not in ((4, 7), (11, 7), (13, 7), (14, 7), (4, 4), (11, 4), (13, 4), (14, 4)) or f["off"] % 4:
            raise Unsupported(f"salida a búfer con formato {f['dfmt']}/{f['nfmt']}")
        k = len(self.so)
        self.so.append((buf, f["off"] // 4, n))
        self.close()  # siempre: el límite lo pone D3D11
        vals = ", ".join(self.reg(256 + f["vdata"] + c) for c in range(n))
        return self.line(f"O.so{k} = uint{n if n > 1 else ''}({vals});")

    def ring_access(self, i, ring):
        """Datos entre etapas de geometría. El anillo pone cada dato cada 4 * 64 bytes."""
        f = i.f
        if i.op not in ("load_dword", "store_dword") or f["idxen"]:
            raise Unsupported(f"anillo {ring}: {i.op}")
        at = self.known(f["soff"])
        if at is None and ring in (3, 8):
            raise Unsupported("posición desconocida en el anillo")
        at = f["off"] + (at or 0)
        xyzw = lambda c: f"e{c // 4}.{'xyzw'[c % 4]}"
        data = 256 + f["vdata"]
        if (self.stage, ring, i.op, f["offen"]) == ("ES", 2, "store_dword", 0):
            self.ring.add(at // 4)
            self.vec()
            return self.line(f"O.{xyzw(at // 4)} = {self.reg(data)};")
        if (self.stage, ring, i.op, f["offen"]) == ("GS", 3, "load_dword", 1):
            v = self.vertex.get(256 + f["vaddr"])
            if v is None:
                raise Unsupported("vértice de entrada desconocido")
            self.ring.add(at // 256)
            self.reads.add(v)
            return self.setv(f["vdata"], f"I[{v}].{xyzw(at // 256)}")
        if (self.stage, ring, i.op) == ("GS", 4, "store_dword"):
            self.vec()
            more = f" + ({self.reg(256 + f['vaddr'])} >> 2)" if f["offen"] else ""
            return self.line(f"G[{at // 4}{more}] = {self.reg(data)};")
        if (self.stage, ring, i.op, f["offen"]) == ("COPY", 8, "load_dword", 1):
            c = at // (64 * self.sh.max_out)
            self.ring.add(c)
            return self.setv(f["vdata"], f"G[{c * self.sh.max_out} + n]")
        if (self.stage, ring, i.op, f["offen"]) == ("HS", 9, "store_dword", 1):  # factores de teselación
            self.vec()
            return self.line(f"tf[({self.reg(256 + f['vaddr'])} >> 2) & 7] = {self.reg(data)};")
        raise Unsupported(f"anillo {ring} en {self.stage}")

    def image(self, i):
        f, op = i.f, i.op
        kind, slot = self.desc(f["srsrc"], ("T", "U"))
        table = self.sh.textures if kind == "T" else self.sh.uavs
        if slot not in table:
            raise Unsupported(f"textura {kind}{slot} sin describir")
        tex = table[slot][0]
        if tex not in (2, 3, 4, 6, 8, 14, 15):
            raise Unsupported(f"imagen de tipo {tex}")
        (self.texs if kind == "T" else self.uavs)[slot] = ("tex", tex)
        name, va = f"{kind.lower()}{slot}", f["vaddr"]
        coords = {2: 2, 3: 3, 4: 3, 6: 3, 8: 2, 14: 2, 15: 3}[tex]
        chans = [k for k in range(4) if f["dmask"] >> k & 1]
        self.vec()
        self.tmp += 1
        t = f"r{self.tmp}"
        a = lambda k: f"asfloat({self.reg(256 + k)})"
        au = lambda k: self.reg(256 + k)
        if op.startswith(("sample", "gather4", "get_lod")):
            mods = op.split("_")[1:] if not op.startswith("get") else []
            _, samp = self.desc(f["ssamp"], "S")
            cmp = "c" in mods
            self.samplers[samp] = self.samplers.get(samp, False) or cmp
            sname = f"sc{samp}" if cmp else f"ss{samp}"
            self.use.add(sname)
            ofs = ""
            if "o" in mods:
                v = self.lit.get(256 + va)
                if v is None:
                    raise Unsupported("desplazamiento de muestreo no constante")
                s6 = lambda x: (x & 63) - (64 if x & 32 else 0)
                ofs = f", int2({s6(v)}, {s6(v >> 8)})"
                va += 1
            bias = ref = ""
            if "b" in mods:
                bias, va = a(va), va + 1
            if cmp:
                ref, va = a(va), va + 1
            grads = ""
            if "d" in mods:
                if tex == 4:
                    raise Unsupported("sample_d de cubo")
                g = [a(va + k) for k in range(2 * coords)]
                va += 2 * coords
                grads = f", float{coords}({', '.join(g[:coords])}), float{coords}({', '.join(g[coords:])})"
            if tex == 4:
                cd = self.cube.get(256 + va + 2)
                pos = cd or f"cubed({a(va)}, {a(va + 1)}, {a(va + 2)})"
            else:
                pos = f"float{coords}({', '.join(a(va + k) for k in range(coords))})"
            va += coords
            if op == "get_lod":
                p = pos if tex in (3, 4) else pos + ".xy" if coords == 3 else pos
                self.line(f"float2 {t} = float2({name}.CalculateLevelOfDetail({sname}, {p}), "
                          f"{name}.CalculateLevelOfDetailUnclamped({sname}, {p}));")
                for n, k in enumerate(chans):
                    self.setv(f["vdata"] + n, f"asuint({t}.{'xy'[k]})")
                return
            if op.startswith("gather4"):
                call = f"{name}.GatherCmp({sname}, {pos}, {ref}{ofs})" if cmp else \
                    f"{name}.Gather{('Red', 'Green', 'Blue', 'Alpha')[chans[0]]}({sname}, {pos}{ofs})"
                chans = [0, 1, 2, 3]
            elif cmp:
                fn = "SampleCmpLevelZero" if "lz" in mods else "SampleCmp"
                call = f"{name}.{fn}({sname}, {pos}, {ref}{ofs}).xxxx"
            elif grads:
                call = f"{name}.SampleGrad({sname}, {pos}{grads}{ofs})"
            elif "lz" in mods:
                call = f"{name}.SampleLevel({sname}, {pos}, 0{ofs})"
            elif "l" in mods:
                call = f"{name}.SampleLevel({sname}, {pos}, {a(va)}{ofs})"
            elif bias:
                call = f"{name}.SampleBias({sname}, {pos}, {bias}{ofs})"
            else:
                call = f"{name}.Sample({sname}, {pos}{ofs})"
            self.line(f"float4 {t} = {call};")
        elif op in ("load", "load_mip"):
            ints = [f"(int){au(va + k)}" for k in range(coords)]
            if tex == 8:
                call = f"{name}.Load(int2({', '.join(ints)}), (int){au(va + 2)})"
            elif kind == "U":
                call = f"{name}[uint{coords}({', '.join(ints)})]"
            else:
                mip = f"(int){au(va + coords)}" if op == "load_mip" else "0"
                call = f"{name}.Load(int{coords + 1}({', '.join(ints)}, {mip}))"
            self.line(f"float4 {t} = {call};")
        elif op == "store":
            vals = ["0"] * 4
            for n, k in enumerate(chans):
                vals[k] = a(f["vdata"] + n)
            self.line(f"{name}[uint{coords}({', '.join(au(va + k) for k in range(coords))})] = float4({', '.join(vals)});")
            return
        elif op == "get_resinfo":
            if tex not in (2, 3, 4, 6, 8):
                raise Unsupported(f"get_resinfo de tipo {tex}")
            dims = {2: "{t}.x, {t}.y", 3: "{t}.x, {t}.y, {t}.z", 4: "{t}.x, {t}.y", 6: "{t}.x, {t}.y, {t}.z", 8: "{t}.x, {t}.y"}[tex].format(t=t)
            level = "" if tex == 8 else au(va) + ", "
            self.line(f"uint4 {t} = uint4(0, 0, 1, 0); {name}.GetDimensions({level}{dims}, {t}.w);")
            for n, k in enumerate(chans):
                self.setv(f["vdata"] + n, f"{t}.{'xyzw'[k]}")
            return
        else:
            raise Unsupported("imagen " + op)
        for n, k in enumerate(chans):
            self.setv(f["vdata"] + n, f"asuint({t}.{'xyzw'[k]})")

    # ---- instrucciones ----------------------------------------------------------------------------------
    FLOAT = {
        "add_f32": "{0} + {1}", "sub_f32": "{0} - {1}", "subrev_f32": "{1} - {0}", "mul_f32": "{0} * {1}",
        "mul_legacy_f32": "{0} * {1}", "min_f32": "min({0}, {1})", "max_f32": "max({0}, {1})",
        "max_legacy_f32": "max({0}, {1})", "min_legacy_f32": "min({0}, {1})", "mad_f32": "{0} * {1} + {2}",
        "mad_legacy_f32": "{0} * {1} + {2}", "rcp_f32": "1.0 / {0}", "rcp_iflag_f32": "1.0 / {0}",
        "rcp_clamp_f32": "rcpc({0})", "rsq_f32": "rsqrt({0})", "rsq_clamp_f32": "rsqc({0})", "sqrt_f32": "sqrt({0})",
        "exp_f32": "exp2({0})", "log_f32": "log2c({0})", "fract_f32": "frac({0})", "trunc_f32": "trunc({0})",
        "ceil_f32": "ceil({0})", "floor_f32": "floor({0})", "rndne_f32": "round({0})",
        "sin_f32": "sin({0} * 6.283185307)", "cos_f32": "cos({0} * 6.283185307)",
        "max3_f32": "max(max({0}, {1}), {2})", "min3_f32": "min(min({0}, {1}), {2})",
        "med3_f32": "max(min({0}, {1}), min(max({0}, {1}), {2}))", "fma_f32": "{0} * {1} + {2}",
    }
    UINT = {
        "lshlrev_b32": "{1} << ({0} & 31)", "lshrrev_b32": "{1} >> ({0} & 31)", "lshl_b32": "{0} << ({1} & 31)",
        "lshr_b32": "{0} >> ({1} & 31)", "and_b32": "{0} & {1}", "or_b32": "{0} | {1}", "xor_b32": "{0} ^ {1}",
        "ashrrev_i32": "asuint(asint({1}) >> ({0} & 31))", "ashr_i32": "asuint(asint({0}) >> ({1} & 31))",
        "mul_lo_i32": "{0} * {1}", "mul_lo_u32": "{0} * {1}", "mul_hi_u32": "mulhi({0}, {1})",
        "mul_i32_i24": "asuint(sx24({0}) * sx24({1}))", "mul_u32_u24": "({0} & 0xffffff) * ({1} & 0xffffff)",
        "mad_i32_i24": "asuint(sx24({0}) * sx24({1})) + {2}", "mad_u32_u24": "({0} & 0xffffff) * ({1} & 0xffffff) + {2}",
        "min_u32": "min({0}, {1})", "max_u32": "max({0}, {1})", "min_i32": "asuint(min(asint({0}), asint({1})))",
        "max_i32": "asuint(max(asint({0}), asint({1})))", "max3_i32": "asuint(max(max(asint({0}), asint({1})), asint({2})))",
        "not_b32": "~{0}", "bfrev_b32": "reversebits({0})", "bcnt_u32_b32": "countbits({0}) + {1}",
        "bfi_b32": "({0} & {1}) | (~{0} & {2})", "bfm_b32": "((1u << ({0} & 31)) - 1) << ({1} & 31)",
        "bfe_u32": "(({2} & 31) == 0 ? 0u : ({0} >> ({1} & 31)) & ((1u << ({2} & 31)) - 1))",
        "ffbl_b32": "firstbitlow({0})",
        "sad_u32": "(max({0}, {1}) - min({0}, {1})) + {2}",  # solo DS3
        "cvt_f32_u32": "asuint((float){0})", "cvt_f32_i32": "asuint((float)asint({0}))",
        "cvt_f32_ubyte0": "asuint((float)({0} & 255))", "cvt_f32_ubyte1": "asuint((float)({0} >> 8 & 255))",
        "cvt_f32_ubyte2": "asuint((float)({0} >> 16 & 255))", "cvt_f32_ubyte3": "asuint((float)({0} >> 24))",
        "cvt_f32_f16": "asuint(f16tof32({0}))",
    }
    CMP = {"lt": "<", "eq": "==", "le": "<=", "gt": ">", "ge": ">=", "lg": "!=", "neq": "!="}
    NCMP = {"nge": ">=", "ngt": ">", "nle": "<=", "nlt": "<", "nlg": "!="}

    def compare(self, i):
        x = i.op.startswith("cmpx")
        _, rel, kind = i.op.split("_")
        a = self.srcs(i, {"f32": "f", "i32": "i", "u32": "u"}.get(kind) or self.bad(i))[:2]
        if rel in self.CMP:
            e = f"{a[0]} {self.CMP[rel]} {a[1]}"
        elif rel in self.NCMP:
            e = f"!({a[0]} {self.NCMP[rel]} {a[1]})"
        elif rel in ("o", "u"):
            e = f"{'!' if rel == 'o' else ''}(isnan({a[0]}) || isnan({a[1]}))"
        else:
            self.bad(i)
        self.close()
        e = f"m32({e})" if self.exec_true else f"ex & m32({e})"
        self.mask(i.f["sdst"], e)
        if x:
            self.mask(EXEC, self.u(i.f["sdst"]))

    @staticmethod
    def bad(i):
        raise Unsupported(f"{i.enc} {i.op}")

    def vop(self, i):
        f, op = i.f, i.op
        if op.startswith("cmp"):
            return self.compare(i)
        if op in self.FLOAT:
            return self.setf(i, self.FLOAT[op].format(*self.srcs(i, "f")))
        if op.startswith("mbcnt") and self.stage == "CS" and f["src"][0] in (EXEC, EXEC + 1):
            return self.setv(f["dst"], self.u(f["src"][1]))
        if op.startswith("mbcnt") and self.stage == "COPY":  # carril dentro de la ola: un vértice por invocación
            return self.setv(f["dst"], self.u(f["src"][1]))
        if op == "lshlrev_b32" and f["src"][0] == 130 and f["src"][1] in self.vertex:
            v = self.vertex[f["src"][1]]  # desplazamiento del vértice en el anillo, en bytes
            self.setv(f["dst"], self.UINT[op].format(*self.srcs(i, "u"), "0u", "0u"))
            self.vertex[256 + f["dst"]] = v
            return None
        if op in self.UINT:
            e = self.UINT[op].format(*self.srcs(i, "u"), "0u", "0u")
            half = op == "cvt_f32_f16" and (f.get("neg", 0) & 1 or f.get("abs", 0) & 1)
            if op.startswith("cvt_f32_") and (f.get("omod") or f.get("clamp") or half):
                # Da coma flotante: los modificadores cuentan (el GS de partículas de DS3 divide así entre 2)
                x = f"asfloat({e})"
                if half and f.get("abs", 0) & 1:
                    x = f"abs({x})"
                if half and f.get("neg", 0) & 1:
                    x = f"(-{x})"
                return self.setf(i, x)
            return self.setv(f["dst"], e)
        d = self.f(256 + f["dst"])
        if op in ("mac_f32", "mac_legacy_f32"):
            a = self.srcs(i, "f")
            return self.setf(i, f"{a[0]} * {a[1]} + {d}")
        if op in ("madmk_f32", "madak_f32"):
            a, k = self.srcs(i, "f"), self.f(255, f["k"])
            return self.setf(i, f"{a[0]} * {k} + {a[1]}" if op == "madmk_f32" else f"{a[0]} * {a[1]} + {k}")
        if op == "mov_b32" and i.enc == "VOP3" and (f.get("neg", 0) & 1 or f.get("abs", 0) & 1 or f.get("omod") or f.get("clamp")):
            # Con modificadores, el bit de signo cambia como en las de coma flotante (el agua de DS3 niega así la posición)
            e = self.u(f["src"][0], f.get("lit"))
            if f.get("abs", 0) & 1:
                e = f"({e} & 0x7fffffffu)"
            if f.get("neg", 0) & 1:
                e = f"({e} ^ 0x80000000u)"
            return self.setf(i, f"asfloat({e})") if f.get("omod") or f.get("clamp") else self.setv(f["dst"], e)
        if op in ("mov_b32", "readfirstlane_b32"):
            s = f["src"][0]
            e, lit = self.u(s, f.get("lit")), f.get("lit") if s == 255 else s - 128 if 128 <= s <= 192 else None
            cube = self.cube.get(s)
            if op != "mov_b32":
                return self.sets(f["dst"], e)
            self.setv(f["dst"], e)
            if lit is not None and self.exec_true:
                self.lit[256 + f["dst"]] = lit
            if cube and self.exec_true:
                self.cube[256 + f["dst"]] = cube
            return None
        if op == "cndmask_b32":
            a = self.srcs(i, "f") if f.get("neg") or f.get("abs") else None
            b = self.srcs(i, "u")
            m = self.u(f["src"][2]) if i.enc == "VOP3" else self.reg(VCC)
            if a:
                return self.setv(f["dst"], f"({m} != 0 ? asuint({a[1]}) : asuint({a[0]}))")
            return self.setv(f["dst"], f"({m} != 0 ? {b[1]} : {b[0]})")
        if op in ("cvt_u32_f32", "cvt_i32_f32"):
            t = "uint" if op == "cvt_u32_f32" else "int"
            return self.setv(f["dst"], f"asuint(({t}){self.srcs(i, 'f')[0]})")
        if op == "cvt_pkrtz_f16_f32":
            a = self.srcs(i, "f")
            self.vec()
            self.tmp += 1
            n = f"p{self.tmp}"
            self.use.add(("pk", n))
            self.line(f"{n} = float2({a[0]}, {a[1]});")
            self.setv(f["dst"], f"f32tof16({n}.x) | f32tof16({n}.y) << 16")
            self.pk[256 + f["dst"]] = n
            return None
        if op.startswith("cube"):
            a = self.srcs(i, "f")
            comp = {"cubeid_f32": "x", "cubesc_f32": "y", "cubetc_f32": "z", "cubema_f32": "w"}[op]
            if op != "cubeid_f32":
                return self.setf(i, f"cubef(float3({a[0]}, {a[1]}, {a[2]})).{comp}")
            self.vec()
            self.tmp += 1
            n = f"c{self.tmp}"
            self.use.add(("cube", n))
            self.line(f"{n} = float3({a[0]}, {a[1]}, {a[2]});")
            self.setf(i, f"cubef({n}).x")
            self.cube[256 + f["dst"]] = n
            return None
        if op in ("add_i32", "sub_i32", "subrev_i32", "addc_u32"):
            a = self.srcs(i, "u")
            if op == "subrev_i32":
                a = [a[1], a[0]]
            self.tmp += 1
            n, t = f"k{self.tmp}", f"sum{self.tmp}"
            self.close()
            if op == "add_i32":
                self.line(f"uint {t} = {a[0]} + {a[1]}, {n} = m32({t} < {a[0]});")
            elif op == "addc_u32":
                m = self.u(f["src"][2]) if i.enc == "VOP3" else self.reg(VCC)
                self.line(f"uint {t}b = {a[0]} + {a[1]}, {t} = {t}b + ({m} & 1), {n} = m32({t}b < {a[0]} || {t} < {t}b);")
            else:
                self.line(f"uint {t} = {a[0]} - {a[1]}, {n} = m32({a[0]} < {a[1]});")
            self.setv(f["dst"], t)
            return self.mask(f.get("sdst", VCC), n if self.exec_true else f"ex & {n}")
        if op == "mad_u64_u32" and f["src"][2] == 128:  # solo DS3, siempre sin sumando
            a = self.srcs(i, "u")
            self.vec()
            self.tmp += 1
            self.line(f"uint q{self.tmp}a = {a[0]}, q{self.tmp}b = {a[1]};")
            t = self.tmp
            self.setv(f["dst"], f"q{t}a * q{t}b")
            return self.setv(f["dst"] + 1, f"mulhi(q{t}a, q{t}b)")
        if op in ("lshl_b64", "lshr_b64"):
            a, n = f["src"][0], f["src"][1]
            lo = self.u(a)
            hi = self.u(a + 1) if a >= 256 or a < 128 else f"{ALL if 193 <= a <= 208 else 0}"
            self.vec()
            self.tmp += 1
            t = f"h{self.tmp}"
            self.line(f"uint {t} = {self.u(n)} & 63, {t}a = {lo}, {t}b = {hi};")
            if op == "lshl_b64":
                new = (f"{t} < 32 ? {t}a << {t} : 0", f"{t} == 0 ? {t}b : {t} < 32 ? {t}b << {t} | {t}a >> (32 - {t}) : {t}a << ({t} - 32)")
            else:
                new = (f"{t} == 0 ? {t}a : {t} < 32 ? {t}a >> {t} | {t}b << (32 - {t}) : {t}b >> ({t} - 32)", f"{t} < 32 ? {t}b >> {t} : 0")
            self.setv(f["dst"], new[0])
            return self.setv(f["dst"] + 1, new[1])
        if op in ("mbcnt_lo_u32_b32", "mbcnt_hi_u32_b32"):
            raise Unsupported(op)
        if op == "writelane_b32":
            r, e, s = f"w{f['dst']}_{f['src'][1] - 128}", self.u(f["src"][0], f.get("lit")), self.sym.get(f["src"][0])
            self.close()
            self.regs.add(r)
            self.line(f"{r} = {e};")
            self.sym[r] = s
            return None
        if op == "readlane_b32":
            r = f"w{f['src'][0] - 256}_{f['src'][1] - 128}"
            self.sets(f["dst"], r)
            self.regs.add(r)
            if self.sym.get(r):
                self.sym[f["dst"]] = self.sym[r]
            return None
        if op == "nop":
            return None
        return self.bad(i)

    def sop(self, i):
        f, op = i.f, i.op
        src = f["src"]
        if op.endswith("_b64"):
            return self.sop64(i)
        if i.enc == "SOPC":
            a = self.srcs(i, "i" if op.endswith("i32") else "u")
            rel = op.split("_")[1]
            self.close()
            return self.line(f"scc = ({a[0]} {self.CMP.get(rel) or self.bad(i)} {a[1]}) ? 1u : 0u;")
        if i.enc == "SOPK":
            imm = f["imm"] - (65536 if f["imm"] & 0x8000 else 0)
            if op == "movk_i32":
                self.sets(f["dst"], f"{imm & 0xFFFFFFFF}u")
                self.num[f["dst"]] = imm
                return None
            if op == "addk_i32":
                return self.sets(f["dst"], f"{self.reg(f['dst'])} + {imm & 0xFFFFFFFF}u")
            if op.startswith("cmpk"):
                _, rel, kind = op.split("_")
                a = self.u(f["dst"])
                self.close()
                if kind == "u32":
                    return self.line(f"scc = ({a} {self.CMP[rel]} {f['imm']}u) ? 1u : 0u;")
                return self.line(f"scc = (asint({a}) {self.CMP[rel]} ({imm})) ? 1u : 0u;")
            return self.bad(i)
        if f["dst"] == M0 or f["dst"] == 107 and i.pc == 0:
            return None
        a = self.srcs(i, "u")
        if op == "mov_b32":
            s = self.sym.get(src[0])
            self.sets(f["dst"], a[0])
            if s:
                self.sym[f["dst"]] = s
            if src[0] == 255 or 128 <= src[0] <= 192:
                self.num[f["dst"]] = f["lit"] if src[0] == 255 else src[0] - 128
            return None
        if op == "cselect_b32":
            return self.sets(f["dst"], f"(scc != 0 ? {a[0]} : {a[1]})")
        table = {"add_u32": "{0} + {1}", "add_i32": "{0} + {1}", "sub_u32": "{0} - {1}", "sub_i32": "{0} - {1}",
                 "mul_i32": "{0} * {1}", "lshl_b32": "{0} << ({1} & 31)", "lshr_b32": "{0} >> ({1} & 31)",
                 "ashr_i32": "asuint(asint({0}) >> ({1} & 31))", "and_b32": "{0} & {1}", "or_b32": "{0} | {1}",
                 "xor_b32": "{0} ^ {1}", "min_u32": "min({0}, {1})", "max_u32": "max({0}, {1})",
                 "max_i32": "asuint(max(asint({0}), asint({1})))", "min_i32": "asuint(min(asint({0}), asint({1})))"}
        if op in table:
            self.sets(f["dst"], table[op].format(*a))
            if op.split("_")[0] in ("and", "or", "xor", "lshl", "lshr", "ashr"):
                self.line(f"scc = {self.reg(f['dst'])} != 0 ? 1u : 0u;")
            return None
        if op in ("bfe_u32", "bfe_i32"):
            if src[1] != 255 and not 128 <= src[1] <= 192:
                return self.bad(i)
            c = f["lit"] if src[1] == 255 else src[1] - 128
            sh, w = c & 31, c >> 16 & 127
            x = f"{a[0]} << {32 - w - sh}" if w + sh < 32 else a[0]
            e = f"({x}) >> {32 - w}" if op == "bfe_u32" else f"asuint(asint({x}) >> {32 - w})"
            self.sets(f["dst"], e)
            return self.line(f"scc = {self.reg(f['dst'])} != 0 ? 1u : 0u;")
        return self.bad(i)

    def sop64(self, i):
        f, op, src = i.f, i.op, i.f["src"]
        if op == "swappc_b64":
            return None  # la lectura de vértices: la hace D3D11
        d = f["dst"]
        ex = lambda s: "ex" if s == EXEC else self.u(s)
        if op in ("mov_b64", "wqm_b64"):
            if src[0] >= 128 and src[0] != 193:
                a = self.u(src[0])
                if d == EXEC:
                    return self.mask(EXEC, a)
                self.sets(d, a)
                return self.sets(d + 1, "0u")
            s = (self.sym.get(src[0]), self.sym.get(src[0] + 1))
            if op == "wqm_b64" and d == EXEC and src[0] == EXEC:
                return None  # D3D11 ya ejecuta el quad entero
            if s[0] or s[1]:
                for k in (0, 1):
                    self.sets(d + k, self.reg(src[0] + k))
                    if s[k]:
                        self.sym[d + k] = s[k]
                return None
            t = self.is_true(src[0])
            if src[0] != EXEC and src[0] != 193 and d != EXEC and src[0] < 104 and not t:
                hi = self.reg(src[0] + 1)
                self.sets(d, self.reg(src[0]))
                return self.sets(d + 1, hi)
            k = self.index[i.pc] + 1
            wqm = k < len(self.insts) and self.insts[k].op == "wqm_b64" and self.insts[k].f["dst"] == EXEC
            if self.stage == "PS" and src[0] == EXEC and self.live is None and (i.pc < 12 or wqm):
                self.live = d  # píxeles vivos, antes de completar el quad (el agua de DS3 lo guarda en la palabra 12)
            return self.mask(d, ALL if t else ex(src[0]), t)
        if op.endswith("saveexec_b64"):
            t0, t1 = self.exec_true, self.is_true(src[0])
            old = ALL if t0 else "ex"
            self.close()
            self.tmp += 1
            n = f"e{self.tmp}"
            s = ex(src[0]) if src[0] != EXEC else old
            e = {"and": f"{s} & {old}", "or": f"{s} | {old}", "andn2": f"{s} & ~{old}", "xor": f"{s} ^ {old}"}.get(op.split("_")[0])
            if not e:
                return self.bad(i)
            self.line(f"uint {n} = {e};")
            self.mask(d, old, t0)
            self.mask(EXEC, n, t0 and t1 if op[:2] == "an" else False)
            return self.line("scc = ex != 0 ? 1u : 0u;")
        ops = {"and_b64": "{0} & {1}", "or_b64": "{0} | {1}", "xor_b64": "{0} ^ {1}", "andn2_b64": "{0} & ~{1}",
               "xnor_b64": "~({0} ^ {1})", "orn2_b64": "{0} | ~{1}", "nor_b64": "~({0} | {1})", "nand_b64": "~({0} & {1})"}
        if op == "not_b64":
            self.mask(d, f"~{ex(src[0])}")
        elif op == "cselect_b64":
            return self.mask(d, f"(scc != 0 ? {ex(src[0])} : {ex(src[1])})")
        elif op in ops:
            a, b = ((ALL if self.is_true(s) else ex(s)) for s in src)
            t = op == "or_b64" and any(map(self.is_true, src)) or op == "and_b64" and all(map(self.is_true, src))
            if self.live is not None and d == self.live and op in ("andn2_b64", "and_b64"):
                self.close()
                self.line(f"if (({ops[op].format(a, b)}) == 0) discard;")
                self.line("scc = 1u;")
                return self.mask(d, ALL, True)
            self.mask(d, ops[op].format(a, b), t)
        else:
            return self.bad(i)
        return self.line(f"scc = {'ex' if d == EXEC else self.reg(d)} != 0 ? 1u : 0u;")

    def export(self, i):
        f = i.f
        t = f["target"]
        if t == 9 or not f["en"]:
            return
        if f["compr"]:
            vals = []
            for k in (0, 1):
                r = 256 + f["src"][k]
                p = self.pk.get(r)
                vals += [f"{p}.x", f"{p}.y"] if p else [f"f16tof32({self.reg(r)})", f"f16tof32({self.reg(r)} >> 16)"]
        else:
            vals = [f"asfloat({self.reg(256 + s)})" if f["en"] >> k & 1 else "0" for k, s in enumerate(f["src"])]
        self.vec()
        if t < 8:
            self.mrt[t] = f["en"]
            self.line(f"O.c{t} = float4({', '.join(vals)});")
        elif t == 8:
            self.use.add("depth")
            self.line(f"O.depth = {vals[0]};")
        elif t == 12:
            self.line(f"O.pos = float4({', '.join(vals)});")
        elif t in (13, 14, 15):
            self.misc.add(t)
            self.line(f"O.misc{t} = float4({', '.join(vals)});")
        else:
            self.params.add(t - 32)
            self.line(f"O.p{t - 32} = float4({', '.join(vals)});")

    def local(self, i):
        f, two = i.f, "2" in i.op.split("_")[0]
        offs = (f["off0"] * 4, f["off1"] * 4) if two else (f["off0"] | f["off1"] << 8,)
        a = self.reg(256 + f["addr"])
        if self.stage == "HS":
            where = [f"lds[({a} + {x}u) >> 2]" for x in offs]
        else:
            base = self.known(256 + f["addr"])
            if base is None:
                raise Unsupported("dirección local desconocida")
            where = []
            for x in offs:
                at = (base + x) // 4
                if self.stage == "LS":
                    self.ring.add(at)
                    where.append(f"O.e{at // 4}.{'xyzw'[at % 4]}")
                    continue
                const = at >= 0x4000
                cp, at = (at - 0x2000) // 0x100, at % 0x100
                if not const and not 0 <= cp < self.sh.cps:
                    raise Unsupported(f"punto de control {cp} de {self.sh.cps}")
                (self.ring_pc if const else self.ring).add(at)
                where.append((f"C.c{at // 4}" if const else f"P[{cp}].e{at // 4}") + f".{'xyzw'[at % 4]}")
        if i.op in ("write_b32", "write2_b32") and self.stage != "DS":
            self.vec()
            for w, d in zip(where, (f["data0"], f["data1"])):
                self.line(f"{w} = {self.reg(256 + d)};")
        elif i.op in ("read_b32", "read2_b32") and self.stage != "LS":
            self.vec()
            self.tmp += 1
            if len(where) == 2:  # la dirección puede ser uno de los destinos
                self.line(f"uint lm{self.tmp} = {where[1]};")
            self.setv(f["dst"], where[0])
            if len(where) == 2:
                self.setv(f["dst"] + 1, f"lm{self.tmp}")
        else:
            self.bad(i)

    def ds(self, i):
        if self.stage in ("LS", "HS", "DS"):
            return self.local(i)
        if i.op in ("append", "consume") and self.stage == "CS" and i.f["gds"]:
            # El contador del UAV. Aquí cada carril cuenta por su cuenta y mbcnt vale 0; consume da el valor de antes.
            slot = (i.f["off0"] | i.f["off1"] << 8) // 4
            if slot not in self.sh.uavs:
                raise Unsupported(f"contador {slot} sin búfer")
            self.uavs.setdefault(slot, ("buf", self.sh.uavs[slot][1]))
            return self.setv(i.f["dst"], f"u{slot}.IncrementCounter()" if i.op == "append" else f"u{slot}.DecrementCounter() + 1u")
        if i.op != "swizzle_b32" or self.stage != "PS":
            return self.bad(i)
        mode = i.f["off0"] | i.f["off1"] << 8
        x, t = f"asfloat({self.reg(256 + i.f['addr'])})", f"q{self.tmp + 1}"
        self.tmp += 1
        self.vec()
        self.use.add("pos")
        fine = mode in (0x80EE, 0x8044, 0x80F5, 0x80A0)
        step = {0x8000: "-px.x * {t}.x - px.y * {t}.y", 0x8055: "(1 - px.x) * {t}.x - px.y * {t}.y",
                0x80AA: "-px.x * {t}.x + (1 - px.y) * {t}.y", 0x80F5: "(1 - px.x) * {t}.x", 0x80A0: "-px.x * {t}.x",
                0x80EE: "(1 - px.y) * {t}.y", 0x8044: "-px.y * {t}.y"}.get(mode) or self.bad(i)
        g = "fine" if fine else "coarse"
        self.line(f"float2 {t} = float2(ddx_{g}({x}), ddy_{g}({x}));")
        return self.setv(i.f["dst"], f"asuint({x} + {step.format(t=t)})")

    def interp(self, i):
        f = i.f
        if i.op == "interp_p1_f32":
            return
        self.attrs.add(f["attr"])
        if i.op == "interp_mov_f32":
            self.flat.add(f["attr"])
        self.setv(f["dst"], f"asuint(I.a{f['attr']}.{'xyzw'[f['chan']]})")

    def inst(self, i):
        v = self.fold(i) if self.stage in ("LS", "DS") else None
        self.translate(i)
        if v is not None and (self.exec_true or i.enc[0] == "S"):
            self.num[i.f["dst"] + (256 if i.enc[0] == "V" and i.op != "readfirstlane_b32" else 0)] = v

    def translate(self, i):
        e = i.enc
        if e in ("VOP1", "VOP2", "VOP3", "VOPC"):
            self.vop(i)
        elif e in ("SOP1", "SOP2", "SOPC", "SOPK"):
            self.sop(i)
        elif e == "SMRD":
            self.smrd(i)
        elif e == "VINTRP":
            self.interp(i)
        elif e == "MIMG":
            self.image(i)
        elif e in ("MTBUF", "MUBUF"):
            self.buffer(i)
        elif e == "EXP":
            self.export(i)
        elif e == "DS":
            self.ds(i)
        elif e == "SOPP":
            if i.op == "barrier":
                self.close()
                if self.stage == "HS":
                    if self.indent != 1 or self.barrier is not None:
                        raise Unsupported("barrera dentro de una rama")
                    self.barrier = len(self.out)
                    return
                self.line("GroupMemoryBarrierWithGroupSync();")
            elif i.op == "sendmsg" and self.stage == "GS":
                if i.f["imm"] & 15 == 2:
                    self.vec()
                    if i.f["imm"] & 32:
                        self.line("emit(S, ev); ev++;")
                    if i.f["imm"] & 16:
                        self.line("S.RestartStrip();")
            elif i.op not in ("nop", "waitcnt", "endpgm", "ttracedata"):
                self.bad(i)
        else:
            self.bad(i)

    # ---- control de flujo -------------------------------------------------------------------------------
    COND = {"cbranch_scc0": "scc == 0", "cbranch_scc1": "scc != 0", "cbranch_execz": "ex == 0",
            "cbranch_execnz": "ex != 0"}

    def target(self, i):
        d = i.f["imm"]
        return self.index[i.pc + 1 + d - (65536 if d & 0x8000 else 0)]

    def cond(self, i):
        if i.op == "cbranch_vccz":
            return f"{self.reg(VCC)} == 0"
        if i.op == "cbranch_vccnz":
            return f"{self.reg(VCC)} != 0"
        return self.COND[i.op]

    def state(self):
        return self.exec_true, set(self.true_masks), dict(self.sym)

    def merge(self, a, b):
        self.exec_true, self.true_masks = a[0] and b[0], a[1] & b[1]
        self.sym = {r: v for r, v in a[2].items() if b[2].get(r) == v}

    def region(self, k, end, loop, exits=frozenset()):
        """Emite las instrucciones [k, end). loop: (inicio, salida) del bucle que las contiene.
        exits: destinos de salto que equivalen a llegar al final de la región."""
        while k < end:
            back = [j for j in range(k, end) if self.insts[j].op == "branch" and self.target(self.insts[j]) == k] \
                if k in self.heads else []
            if back and (not loop or loop[0] != k):
                last = back[-1]
                self.close()
                self.num.clear()
                written = {i.f.get("sdst", i.f.get("dst")) for i in self.insts[k:last] if "sdst" in i.f or i.enc[0] == "S"}
                self.exec_true = self.exec_true and EXEC not in written and not any(
                    "saveexec" in i.op or "cmpx" in i.op for i in self.insts[k:last])
                self.true_masks -= written
                if self.exec_true:
                    self.line(f"ex = {ALL};")
                self.tmp += 1  # con tope: ni el compilador lo cree infinito ni se cuelga la GPU
                self.line(f"[loop] for (uint lp{self.tmp} = 0; lp{self.tmp} < 65536; lp{self.tmp}++) {{")
                self.indent += 1
                if not self.exec_true:  # sin esto, d3dcompiler_47 da «ex == 0» por imposible y quita la salida del bucle
                    self.line(f"ex = ex != 0 ? {ALL} : 0u;")
                out = last + 1  # tras el salto atrás puede haber código muerto: la salida es el primer destino de un salto
                while out < end and out not in self.targets:
                    out += 1
                self.region(k, last, (k, out))
                self.close()
                self.indent -= 1
                self.line("}")
                self.exec_true = False
                self.true_masks -= written
                k = out
                continue
            i = self.insts[k]
            if i.enc == "SOPP" and "branch" in i.op:
                t = self.target(i)
                self.close()
                if loop and t == loop[1]:
                    if i.op == "branch":
                        self.line("break;")
                        return
                    self.line(f"if ({self.cond(i)}) break;")
                    if i.op == "cbranch_execz":
                        self.exec_true = True
                    k += 1
                    continue
                if loop and t == loop[0]:
                    self.line("continue;" if i.op == "branch" else f"if ({self.cond(i)}) continue;")
                    k += 1
                    continue
                if t in exits:
                    t = end
                if t <= k:
                    raise Unsupported("salto atrás suelto")
                if i.op == "branch":
                    if t > end:
                        raise Unsupported("salto que cruza bloques")
                    k = t  # nada entre medias es alcanzable
                    continue
                if self.kill_exit(k, t):
                    k += 1
                    continue
                if t > end:
                    raise Unsupported("rama que cruza bloques")
                # ¿if / else? La última instrucción antes del destino salta más allá.
                j, other = self.insts[t - 1], t
                inner = exits if t == end else frozenset()
                if t - 1 > k and j.op == "branch" and t != end:
                    to = self.target(j)
                    to = end if to in exits else to
                    if t < to <= end and not (loop and to in loop and to != end):
                        other = to
                        inner = frozenset({to, self.target(j)}) | (exits if to == end else frozenset())
                self.line(("[branch] " if self.stage == "CS" else "") + f"if (!({self.cond(i)})) {{")
                before, num = self.state(), dict(self.num)
                self.indent += 1
                if i.op == "cbranch_execz":
                    self.exec_true = True
                self.region(k + 1, t - 1 if other != t else t, loop, inner)
                self.close()
                self.indent -= 1
                after, num, self.num = self.state(), self.num, num
                self.exec_true, self.true_masks, self.sym = before[0], set(before[1]), dict(before[2])
                if other != t:
                    self.line("} else {")
                    self.indent += 1
                    self.region(t, other, loop, exits if other == end else frozenset())
                    self.close()
                    self.indent -= 1
                self.line("}")
                self.merge(after, self.state())
                self.num = {r: v for r, v in self.num.items() if num.get(r) == v}
                for d in (self.lit, self.pk, self.cube):
                    d.clear()
                k = other
                continue
            self.seen.add(k)
            self.inst(i)
            k += 1

    def lost(self, insts):
        """Cuántas instrucciones alcanzables del programa original no ha emitido region()."""
        todo, live = [0], set()
        while todo:
            k = todo.pop()
            if k in live or k >= len(insts):
                continue
            live.add(k)
            i = insts[k]
            if i.enc == "SOPP" and "branch" in i.op:
                todo.append(self.target(i))
            if i.op not in ("branch", "endpgm"):
                todo.append(k + 1)
        return sum(insts[k].enc != "SOPP" for k in live - self.seen)

    def kill_exit(self, k, t):
        """Salida anticipada cuando ya no quedan píxeles vivos: sobra, porque cada píxel hace discard."""
        if self.stage != "PS" or self.live is None or self.insts[k].op != "cbranch_scc0":
            return False
        p = self.insts[k - 1]
        while p.enc == "SOPP":
            k -= 1
            p = self.insts[k - 1]
        return p.op in ("andn2_b64", "and_b64") and p.f.get("dst") == self.live

    # ---- programa ---------------------------------------------------------------------------------------
    def run(self):
        original = list(self.insts)
        for k, (a, b) in enumerate(zip(self.insts, self.insts[1:])):  # «si hay carriles salta; si no, fuera»: es un execz hasta ese destino
            if a.op == "cbranch_execnz" and b.op == "branch" and a.f["imm"] < 0x8000:
                self.insts[k] = a._replace(op="cbranch_execz", f={**a.f, "imm": b.f["imm"] + 1 & 0xFFFF})
                self.insts[k + 1] = b._replace(op="nop")  # si se queda, se salta el cuerpo entero
        self.targets = {self.target(i) for i in self.insts if i.enc == "SOPP" and "branch" in i.op}
        self.heads = {self.target(i) for k, i in enumerate(self.insts) if i.op == "branch" and self.target(i) <= k}
        self.region(0, len(self.insts), None)
        self.close()
        if n := self.lost(original):
            raise Unsupported(f"se pierden {n} instrucciones")
        return getattr(self, "wrap_" + self.stage)()

    def decls(self):
        o = []
        for slot, size in sorted(self.cbs.items()):
            if slot == 15 and size == 0:
                e = self.sh.embedded
                rows = ", ".join("{" + ", ".join(f"{x}u" for x in e[k:k + 4]) + "}" for k in range(0, len(e), 4))
                o.append(f"static const uint4 icb[{len(e) // 4}] = {{ {rows} }};")
            else:
                if slot > 13:
                    raise Unsupported(f"constantes en la ranura {slot}")
                o.append(f"cbuffer B{slot} : register(b{slot}) {{ uint4 cb{slot}[{size}]; }};")
        for prefix, table, rw in (("t", self.texs, ""), ("u", self.uavs, "RW")):
            for slot, (kind, what) in sorted(table.items()):
                if kind == "buf":
                    n = f"S{prefix}{slot}"
                    o.append(f"struct {n} {{ uint d[{max(1, what // 4)}]; }};")
                    o.append(f"{rw}StructuredBuffer<{n}> {prefix}{slot} : register({prefix}{slot});")
                elif kind == "typed":
                    o.append(f"Buffer<uint4> {prefix}{slot} : register({prefix}{slot});")
                elif kind == "raw":
                    o.append(f"{rw}ByteAddressBuffer {prefix}{slot} : register({prefix}{slot});")
                else:
                    name = {14: "RWTexture2D", 15: "RWTexture3D"}.get(what) or container.TEX[what]
                    o.append(f"{name}<float4> {prefix}{slot} : register({prefix}{slot});")
        for n in sorted(self.sizes):
            kind = (self.texs if n[0] == "t" else self.uavs).get(int(n[1:]), ("",))[0]
            if not kind:
                raise Unsupported(f"tamaño de {n} sin usarlo")
            o.append(f"uint size_{n}() {{ uint n{', stride' if kind == 'buf' else ''}; {n}.GetDimensions(n{', stride' if kind == 'buf' else ''}); return n{' >> 2' if kind == 'raw' else ''}; }}")
        for slot in sorted(self.samplers):
            if f"ss{slot}" in self.use:
                o.append(f"SamplerState ss{slot} : register(s{slot});")
            if f"sc{slot}" in self.use:
                o.append(f"SamplerComparisonState sc{slot} : register(s{slot});")
        return o

    def body(self, init):
        regs = sorted(self.regs)
        o = [f"  uint {', '.join(r + ' = 0' for r in regs[k:k + 16])};" for k in range(0, len(regs), 16)]
        o.append(f"  uint ex = {ALL}, scc = 0;")
        pk = sorted(x[1] for x in self.use if isinstance(x, tuple) and x[0] == "pk")
        cu = sorted(x[1] for x in self.use if isinstance(x, tuple) and x[0] == "cube")
        if pk:
            o.append("  float2 " + ", ".join(p + " = 0" for p in pk) + ";")
        if cu:
            o.append("  float3 " + ", ".join(p + " = 0" for p in cu) + ";")
        return o + [x for x in init if x] + self.out

    @staticmethod
    def links(used):
        """Semánticas enlazadas, en registros fijos: 15..25 y, si hace falta, 51..61 detrás de todas las primeras."""
        hi = [s for s in used if s >= 51]
        lo = [s for s in used if s < 51]
        out = list(range(15, 26 if hi else max(lo, default=14) + 1))
        return out + list(range(51, max(hi) + 1)) if hi else out

    def vertex_inputs(self):
        names = {a[3]: a for a in self.sh.attrs_in if a[1] == 36}
        ins, init = [], []
        for sem, vgpr, size, _ in self.sh.inputs:
            if sem not in names:
                raise Unsupported(f"entrada {sem} sin nombre")
            kind, _, index, _, _, name = names[sem]
            ins.append(f"  {'uint4' if kind >= 12 else 'float4'} i{sem} : {name}{index};")
            for k in range(size):
                if f"v{vgpr + k}" in self.regs:
                    init.append(f"  v{vgpr + k} = asuint(I.i{sem}.{'xyzw'[k]});")
        for v, name, sv in ((0, "vid", "SV_VertexID"), (3, "iid", "SV_InstanceID")):
            if f"v{v}" in self.regs:
                ins.append(f"  uint {name} : {sv};")
                init.insert(0, f"  v{v} = I.{name};")
        return ins, init

    def wrap_ES(self):
        ins, init = self.vertex_inputs()
        n = max(self.ring, default=0) // 4 + 1
        o = self.decls() + ["struct In {"] + ins + ["};", "struct Out {"] + [f"  nointerpolation uint4 e{k} : E{k};" for k in range(n)]
        o += ["};", f"Out main({'In I' if ins else ''}) {{", "  Out O = (Out)0;"]
        return PRELUDE + "\n".join(o + self.body(init)) + "\n  return O;\n}\n"

    wrap_LS = wrap_ES

    @staticmethod
    def fields(letter, n):
        return [f"  nointerpolation uint4 {letter}{k} : {letter.upper()}{k};" for k in range(n)]

    def wrap_HS(self):
        """Dos funciones: la de los puntos de control llega a la barrera; la del parche lo hace todo como el punto 0."""
        h = self.sh.hull
        n_in, n_cp, n_pc = h["inputs"], h["cp_stride"] // 16, h["consts"]
        edges, insides = {1: (3, 1), 2: (4, 2)}[h["param"] & 3]
        a, b, c = self.tess[3] // 4, self.tess[5] // 4, self.tess[5] // 4 + n_pc * 4
        o = self.decls() + ["struct In {"] + self.fields("e", n_in) + ["};", "struct Cp {"] + self.fields("e", n_cp or n_in) + ["};"]
        o += ["struct Pc {"] + [f"  uint4 c{k} : C{k};" for k in range(n_pc)]
        o += [f"  float edge[{edges}] : SV_TessFactor;", f"  float inside{'[2]' if insides == 2 else ''} : SV_InsideTessFactor;", "};"]
        o += [f"static uint lds[{c}];", "static uint tf[8];"]
        put = lambda at, v: f"  lds[{at}] = {v}.x; lds[{at + 1}] = {v}.y; lds[{at + 2}] = {v}.z; lds[{at + 3}] = {v}.w;"
        get = lambda at: f"uint4(lds[{at}], lds[{at + 1}], lds[{at + 2}], lds[{at + 3}])"
        load = [put((v * n_in + k) * 4, f"I[{v}].e{k}") for v in range(h["cps_in"]) for k in range(n_in)]
        patch = f"InputPatch<In, {h['cps_in']}> I"
        o += [f"Pc constants({patch}, const OutputPatch<Cp, {h['cps_out']}> P) {{", "  Pc C;"]
        o += load + [put(a + (v * n_cp + k) * 4, f"P[{v}].e{k}") for v in range(h["cps_out"]) for k in range(n_cp)]
        o += [f"  lds[{b + k}] = 0;" for k in range(n_pc * 4)] + [f"  tf[{k}] = 0;" for k in range(8)] + self.body([])
        o += [f"  C.c{k} = {get(b + k * 4)};" for k in range(n_pc)]
        o += [f"  C.edge[{k}] = asfloat(tf[{k}]);" for k in range(edges)]
        o += [f"  C.inside{f'[{k}]' if insides == 2 else ''} = asfloat(tf[{edges + k}]);" for k in range(insides)] + ["  return C;", "}"]
        part = {0: "integer", 1: "pow2", 2: "fractional_odd", 3: "fractional_even"}[h["param"] >> 2 & 7]
        topo = {1: "line", 2: "triangle_cw", 3: "triangle_ccw"}[h["param"] >> 5 & 7]
        o += [f'[domain("{"tri" if edges == 3 else "quad"}")] [partitioning("{part}")] [outputtopology("{topo}")]',
              f'[outputcontrolpoints({h["cps_out"]})] [patchconstantfunc("constants")] [maxtessfactor({h["max"]:.1f})]',
              f"Cp main({patch}, uint cp : SV_OutputControlPointID) {{", "  Cp O;"]
        if n_cp:
            full, self.out = self.out, self.out[:self.barrier]
            o += load + [f"  lds[{k}] = 0;" for k in range(a, b)] + self.body(["  v1 = cp << 8;"]) + [f"  uint at = {a} + cp * {n_cp * 4};"]
            o += [f"  O.e{k} = uint4(lds[at + {k * 4}], lds[at + {k * 4 + 1}], lds[at + {k * 4 + 2}], lds[at + {k * 4 + 3}]);" for k in range(n_cp)]
            self.out = full
        else:
            o += [f"  O.e{k} = I[cp].e{k};" for k in range(n_in)]
        return PRELUDE + "\n".join(o) + "\n  return O;\n}\n"

    def wrap_DS(self):
        quad = self.sh.quad
        n, m = max(self.ring, default=0) // 4 + 1, max(self.ring_pc, default=-1) // 4 + 1
        fields, tail, extra = self.outputs()
        o = self.decls() + ["struct Cp {"] + self.fields("e", n) + ["};", "struct Pc {"] + [f"  uint4 c{k} : C{k};" for k in range(m)]
        o += [f"  float edge[{4 if quad else 3}] : SV_TessFactor;", f"  float inside{'[2]' if quad else ''} : SV_InsideTessFactor;", "};"]
        o += ["struct Out {"] + fields + ["};"]
        o += [f'[domain("{"quad" if quad else "tri"}")]',
              f"Out main(Pc C, float{2 if quad else 3} uv : SV_DomainLocation, const OutputPatch<Cp, {self.sh.cps}> P) {{", "  Out O = (Out)0;"]
        o += [f"  float4 misc{m} = 0;" for m in sorted(self.misc)]
        text = "\n".join(self.body([f"  v{k} = asuint(uv.{c});" for k, c in enumerate("xy") if f"v{k}" in self.regs])).replace("O.misc", "misc")
        for p in extra:
            text = text.replace(f"O.p{p} = ", f"q{p} = ")
        o += ["  float4 " + ", ".join(f"q{p} = 0" for p in extra) + ";"] if extra else []
        return PRELUDE + "\n".join(o + [text] + tail) + "\n  return O;\n}\n"

    def wrap_GS(self):
        sh = self.sh
        copy = Translator(sh.copy)
        copy.heads = copy.targets = set()
        copy.region(0, len(copy.insts), None)
        copy.close()
        prim = {1: "point", 2: "line", 3: "triangle", 4: "lineadj", 6: "triangleadj"}.get(max(self.reads, default=-1) + 1)
        if not prim:
            raise Unsupported(f"geometría con entradas {sorted(self.reads)}")
        n = max(self.ring) // 4 + 1
        o = self.decls() + ["struct In {"] + [f"  nointerpolation uint4 e{k} : E{k};" for k in range(n)] + ["};"]
        fields, tail, extra = copy.outputs()
        o += ["struct Out {"] + fields + (["  uint layer : SV_RenderTargetArrayIndex;"] if 13 in copy.misc else [])
        o += [f"  uint{n if n > 1 else ''} so{k} : SO{'ABCD'[b]}{w};" for k, (b, w, n) in enumerate(copy.so)] + ["};"]
        # D3D11 admite 1.024 números por instancia. Las 6 caras de un cubo no caben: una instancia por tira.
        size = sum(4 if "float4" in x else 1 for x in fields) + 1
        body, pid, count, split = self.body(["  v2 = pid;"] if "v2" in self.regs else []), "v2" in self.regs, sh.max_out, ""
        if size * count > 1024:
            if any("branch" in i.op for i in self.insts):
                raise Unsupported("geometría grande con saltos")
            strips, longest, now = 0, 0, 0
            for k, x in enumerate(body):
                if x.strip() == "emit(S, ev); ev++;":
                    body[k], now = f"  if (inst == {strips}) emit(S, ev); ev++;", now + 1
                    longest = max(longest, now)
                elif x.strip() == "S.RestartStrip();":
                    body[k], strips, now = "", strips + 1, 0
            count, split = longest, f"[instance({strips + (now > 0)})] "
        stream = {0: "PointStream", 1: "LineStream", 2: "TriangleStream"}[sh.regs[3]] + "<Out>"
        o += [f"static uint G[{(max(copy.ring) + 1) * sh.max_out}];", f"void emit(inout {stream} S, uint n) {{", "  Out O = (Out)0;"]
        text = "\n".join(copy.body([]))
        for p in extra:
            text = text.replace(f"O.p{p} = ", f"q{p} = ")
        o += ["  float4 " + ", ".join(f"q{p} = 0" for p in extra) + ";"] if extra else []
        o += [f"  float4 misc{m} = 0;" for m in sorted(copy.misc)]
        o += [text.replace("O.misc", "misc")] + tail + (["  O.layer = asuint(misc13.z) & 0x1fff;"] if 13 in copy.misc else []) + ["  S.Append(O);", "}"]
        args = f"{prim} In I[{max(self.reads) + 1}], {'uint pid : SV_PrimitiveID, ' if pid else ''}{'uint inst : SV_GSInstanceID, ' if split else ''}inout {stream} S"
        o += [f"{split}[maxvertexcount({count})]", f"void main({args}) {{", "  uint ev = 0;"]
        return PRELUDE + "\n".join(o + body) + "\n}\n"

    def wrap_VS(self):
        ins, init = self.vertex_inputs()
        fields, tail, extra = self.outputs()
        o = self.decls() + ["struct In {"] + ins + ["};", "struct Out {"] + fields
        o += ["};", f"Out main({'In I' if ins else ''}) {{", "  Out O = (Out)0;"] + [f"  float4 misc{m} = 0;" for m in sorted(self.misc)]
        text = "\n".join(self.body(init)).replace("O.misc", "misc")
        for p in extra:
            text = text.replace(f"O.p{p} = ", f"q{p} = ")
        if extra:
            o.append("  float4 " + ", ".join(f"q{p} = 0" for p in extra) + ";")
        return PRELUDE + "\n".join(o) + "\n" + text + "\n" + "\n".join(tail) + "\n  return O;\n}\n"

    def outputs(self):
        """Salida hacia el píxel: campos, asignaciones finales y exportaciones que van a una variable."""
        sems = {}
        for e in self.sh.exports:
            sems[e & 0xFF] = e >> 8 & 31
        o = ["  precise float4 pos : SV_Position;"]
        # De 49 en adelante, fuera del VS: ningún píxel de BB las lee (DS3 sí lee la 26 y la 27)
        links = self.links([s for s in sems if s < 49 or self.stage == "VS"])
        sems = {s: p for s, p in sems.items() if s in links}
        o += [f"  float4 p{sems[s]} : L{s};" if s in sems and list(sems.values()).count(sems[s]) == 1 else f"  float4 x{s} : L{s};"
              for s in links]
        have = {sems[s] for s in sems if list(sems.values()).count(sems[s]) == 1}
        tail = [f"  O.x{s} = q{sems[s]};" for s in sems if sems[s] not in have]
        extra = sorted({sems[s] for s in sems if sems[s] not in have} | {p for p in self.params if p not in have})
        if self.sh.clip and self.sh.clip[0] in self.misc:
            o.append(f"  float4 clip : SV_ClipDistance0;" if self.sh.clip[1] > 3 else f"  float{self.sh.clip[1]} clip : SV_ClipDistance0;")
            tail.append(f"  O.clip = misc{self.sh.clip[0]}.{'xyzw'[:self.sh.clip[1]]};")
        return o, tail, extra

    def wrap_PS(self):
        sems = {}
        for k, e in enumerate(self.sh.ps_inputs):
            sems.setdefault(e & 0xFF, []).append(k)
        ins = ["  float4 pos : SV_Position;"]
        for s in self.links(sems):
            flat = any(k in self.flat for k in sems.get(s, []))
            ins.append(f"  {'nointerpolation ' if flat else ''}float4 l{s} : L{s};")
        ena, r, init = self.sh.regs[4], 0, []
        for bit, n in ((0, 2), (1, 2), (2, 2), (3, 3), (4, 2), (5, 2), (6, 2), (7, 1)):
            r += n if ena >> bit & 1 else 0
        for bit, e in ((8, "asuint(I.pos.x)"), (9, "asuint(I.pos.y)"), (10, "asuint(I.pos.z)"), (11, "asuint(I.pos.w)"),
                       (12, "I.face ? 0xffffffffu : 0u"), (13, None), (14, None), (15, None)):
            if ena >> bit & 1:
                if not e:
                    raise Unsupported(f"entrada de píxel {bit}")
                if bit == 12:
                    ins.append("  bool face : SV_IsFrontFace;")
                if f"v{r}" in self.regs:
                    init.append(f"  v{r} = {e};")
                r += 1
        out = [f"  float4 c{t} : SV_Target{t};" for t in sorted(self.mrt)] + (["  float depth : SV_Depth;"] if "depth" in self.use else [])
        if "pos" in self.use:
            init.append("  float2 px = float2((uint2)I.pos.xy & 1);")
        o = self.decls() + ["struct In {"] + ins + ["};"]
        early = "[earlydepthstencil] " if self.sh.regs[8] >> 12 & 1 else ""
        text = "\n".join(self.body(init))
        for s, ks in sems.items():
            for k in ks:
                text = text.replace(f"I.a{k}.", f"I.l{s}.")
        if out:
            o += ["struct Out {"] + out + ["};", f"{early}Out main(In I) {{", "  Out O = (Out)0;"]
            return PRELUDE + "\n".join(o) + "\n" + text + "\n  return O;\n}\n"
        return PRELUDE + "\n".join(o) + f"\n{early}void main(In I) {{\n" + text + "\n}\n"

    def wrap_CS(self):
        rsrc2, (x, y, z) = self.sh.regs[1], self.sh.regs[2:5]
        r, init = rsrc2 >> 1 & 31, []
        for bit, c in ((7, "x"), (8, "y"), (9, "z")):
            if rsrc2 >> bit & 1:
                if f"s{r}" in self.regs:
                    init.append(f"  s{r} = gid.{c};")
                r += 1
        init += [f"  v{k} = tid.{c};" for k, c in enumerate("xyz") if f"v{k}" in self.regs]
        return (PRELUDE + "\n".join(self.decls()) + f"\n[numthreads({x}, {max(1, y)}, {max(1, z)})]\n"
                "void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {\n" + "\n".join(self.body(init)) + "\n}\n")


def main():
    src, out = sys.argv[1:3]
    prefix = sys.argv[3] if len(sys.argv) > 3 else ""
    os.makedirs(out, exist_ok=True)
    good, bad, example = collections.Counter(), collections.Counter(), {}
    with open(os.path.join(out, "list.tsv"), "w", encoding="utf-8", newline="\n") as lst:
        for path in sorted(glob.glob(os.path.join(src, prefix + "*"))):
            data = open(path, "rb").read()
            if data[:4] == b"DXBC":  # DS3 PS4 trae 13 de PC
                continue
            sh = container.Shader(data)
            try:
                if sh.stage not in PROFILE:
                    raise Unsupported(f"etapa {sh.stage}")
                text = Translator(sh).run()
            except Unsupported as e:
                bad[(sh.stage, str(e))] += 1
                example.setdefault((sh.stage, str(e)), os.path.basename(path))
                continue
            good[sh.stage] += 1
            with open(os.path.join(out, sh.key + ".hlsl"), "w", encoding="utf-8", newline="\n") as fh:
                fh.write(text)
            lst.write(f"{sh.key}\t{PROFILE[sh.stage]}\t{os.path.basename(path)}\n")
    print("traducidos:", dict(good), "; sin traducir:", sum(bad.values()))
    for k, n in bad.most_common(30):
        print(f"{n:5} {k[0]}: {k[1]}   {example[k]}")


if __name__ == "__main__":
    main()
