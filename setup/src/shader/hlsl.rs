//! GCN de BB -> HLSL (SM 5.0): lo mismo que tools/shaders/hlsl.py, línea a línea. Cada cambio aquí se comprueba
//! contra la salida de Python en todos los shaders (setup/src/bin/hlsl.rs --compare).

use super::container::Shader;
use super::gcn::{self, Inst};
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};

const VCC: i64 = 106;
const M0: i64 = 124;
const EXEC: i64 = 126;
const ALL: &str = "4294967295u";

pub fn profile(stage: &str) -> Option<&'static str> {
    Some(match stage {
        "VS" | "ES" | "LS" => "vs_5_0",
        "PS" => "ps_5_0",
        "CS" => "cs_5_0",
        "GS" => "gs_5_0",
        "HS" => "hs_5_0",
        "DS" => "ds_5_0",
        _ => return None,
    })
}

const PRELUDE: &str = "static const float FMAX = 3.402823466e+38;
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
";

type R<T> = Result<T, String>;

/// repr() de Python para un float: el número más corto que vuelve al mismo valor, con su forma de escribirlo.
pub fn py_repr(v: f64) -> String {
    if v == 0.0 {
        return if v.is_sign_negative() { "-0.0".into() } else { "0.0".into() };
    }
    // cuántas cifras hacen falta (lo más corto que vuelve al mismo valor) y, con esas, el redondeo exacto con empate al par,
    // como Python: 20.0000152587890625 se escribe 20.000015258789062
    let shortest = format!("{v:e}");
    let n = shortest.split_once('e').unwrap().0.chars().filter(|c| c.is_ascii_digit()).count();
    // si el redondeo exacto ya no vuelve al mismo valor (junto a una potencia de dos), el más corto: 2^-24 es 5.960464477539063e-08
    let exact = format!("{:.*e}", n - 1, v);
    let s = if exact.parse::<f64>() == Ok(v) { exact } else { shortest };
    let (m, e) = s.split_once('e').unwrap();
    let exp: i32 = e.parse().unwrap();
    let neg = m.starts_with('-');
    let digits: String = m.chars().filter(|c| c.is_ascii_digit()).collect();
    let sign = if neg { "-" } else { "" };
    if (-4..16).contains(&exp) {
        if exp >= 0 {
            let p = exp as usize + 1;
            if digits.len() <= p {
                format!("{sign}{}{}.0", digits, "0".repeat(p - digits.len()))
            } else {
                format!("{sign}{}.{}", &digits[..p], &digits[p..])
            }
        } else {
            format!("{sign}0.{}{}", "0".repeat((-exp - 1) as usize), digits)
        }
    } else {
        let mant = if digits.len() > 1 { format!("{}.{}", &digits[..1], &digits[1..]) } else { digits.clone() };
        format!("{sign}{mant}e{}{:02}", if exp < 0 { '-' } else { '+' }, exp.abs())
    }
}

/// «{0} + {1}».format(*args)
fn fmt(t: &str, args: &[String]) -> String {
    let mut out = String::new();
    let b = t.as_bytes();
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'{' && i + 2 < b.len() && b[i + 2] == b'}' && b[i + 1].is_ascii_digit() {
            out += &args[(b[i + 1] - b'0') as usize];
            i += 3;
        } else {
            out.push(b[i] as char);
            i += 1;
        }
    }
    out
}

fn fdiv(a: i128, b: i128) -> i128 { a.div_euclid(b) }
fn fmod(a: i128, b: i128) -> i128 { a.rem_euclid(b) }
const XYZW: [&str; 4] = ["x", "y", "z", "w"];

#[derive(Clone, PartialEq, Eq, Hash, Debug)]
enum Key { R(i64), W(String) }

/// Lo que se sabe de un registro escalar: (tabla o descriptor, ranura, palabra).
type Sym = (String, i64, i64);

#[derive(Clone, PartialEq)]
enum Dw { N(i64), E(String) }

pub struct Tr<'a> {
    sh: &'a Shader,
    stage: String,
    insts: Vec<Inst>,
    index: HashMap<i64, usize>,
    seen: HashSet<usize>,
    out: Vec<String>,
    indent: i64,
    regs: BTreeSet<String>,
    cbs: BTreeMap<i64, i64>,
    texs: BTreeMap<i64, (String, i64)>,
    uavs: BTreeMap<i64, (String, i64)>,
    samplers: BTreeMap<i64, bool>,
    mrt: BTreeMap<i64, i64>,
    attrs: BTreeSet<i64>,
    flat: BTreeSet<i64>,
    params: BTreeSet<i64>,
    misc: BTreeSet<i64>,
    use_s: HashSet<String>,
    use_pk: BTreeSet<String>,
    use_cube: BTreeSet<String>,
    sym: HashMap<Key, Sym>,
    lit: HashMap<i64, i64>,
    pk: HashMap<i64, String>,
    cube: HashMap<i64, String>,
    sizes: BTreeSet<String>,
    exec_true: bool,
    true_masks: HashSet<i64>,
    live: Option<i64>,
    open: bool,
    tmp: i64,
    num: HashMap<i64, i128>,
    vertex: HashMap<i64, i64>,
    ring: BTreeSet<i64>,
    so: Vec<(i64, i64, i64)>,
    reads: BTreeSet<i64>,
    tess: Option<[i64; 7]>,
    ring_pc: BTreeSet<i64>,
    barrier: Option<usize>,
    udata: HashMap<i64, Sym>,
    targets: HashSet<usize>,
    heads: HashSet<usize>,
}

fn bad(i: &Inst) -> String { format!("{} {}", i.enc, i.op) }

impl<'a> Tr<'a> {
    pub fn new(sh: &'a Shader) -> R<Self> {
        let insts = gcn::decode(&sh.words);
        let mut index: HashMap<i64, usize> = insts.iter().enumerate().map(|(k, i)| (i.pc, k)).collect();
        index.insert(sh.words.len() as i64, insts.len());
        let mut t = Tr {
            sh, stage: sh.stage.clone(), insts, index, seen: HashSet::new(), out: Vec::new(), indent: 1,
            regs: BTreeSet::new(), cbs: BTreeMap::new(), texs: BTreeMap::new(), uavs: BTreeMap::new(), samplers: BTreeMap::new(),
            mrt: BTreeMap::new(), attrs: BTreeSet::new(), flat: BTreeSet::new(), params: BTreeSet::new(), misc: BTreeSet::new(),
            use_s: HashSet::new(), use_pk: BTreeSet::new(), use_cube: BTreeSet::new(),
            sym: HashMap::new(), lit: HashMap::new(), pk: HashMap::new(), cube: HashMap::new(), sizes: BTreeSet::new(),
            exec_true: true, true_masks: HashSet::new(), live: None, open: false, tmp: 0,
            num: HashMap::new(), vertex: HashMap::new(), ring: BTreeSet::new(), so: Vec::new(), reads: BTreeSet::new(),
            tess: None, ring_pc: BTreeSet::new(), barrier: None, udata: HashMap::new(), targets: HashSet::new(), heads: HashSet::new(),
        };
        t.user()?;
        if t.stage == "GS" {
            t.vertex = [0, 1, 3, 4, 5, 6].iter().enumerate().map(|(k, v)| (256 + v, k as i64)).collect();
        }
        if t.stage == "LS" {
            t.num.insert(257, 0);
        } else if t.stage == "DS" {
            t.num.insert(258, 0);
            t.tess = Some([0, 0x400, 1, 0x8000, 0x400, 0x10000, 0x8000]);
        } else if t.stage == "HS" {
            let h = &sh.hull;
            let (a, b) = (h.inputs * 16 * h.cps_in, h.cp_stride * h.cps_out);
            t.tess = Some([h.inputs * 16, h.cp_stride, 1, a, h.consts * 16, a + b, b]);
        }
        Ok(t)
    }

    // ---- descriptores ----
    fn user(&mut self) -> R<()> {
        for s in &self.sh.slots {
            let (kind, slot, reg) = (s[0] as i64, s[1] as i64, s[2] as i64);
            let (name, size): (&str, i64) = if kind == 0 || kind == 4 {
                let table = if kind == 0 { &self.sh.textures } else { &self.sh.uavs };
                let size = if table.get(&slot).is_some_and(|e| [2, 3, 4, 6, 8, 14, 15].contains(&e.0)) { 8 } else { 4 };
                (if kind == 0 { "T" } else { "U" }, size)
            } else {
                match kind {
                    1 => ("S", 4), 2 => ("B", 4), 7 => ("GDS", 1), 18 => ("FETCH", 2), 19 => ("TT", 2), 20 => ("UT", 2),
                    21 => ("ST", 2), 22 => ("BT", 2), 23 => ("VB", 2), 26 => ("GLOBAL", 2), 27 => ("EUD", 2), 24 => ("SO", 2),
                    _ => return Err(format!("ranura de tipo {kind}")),
                }
            };
            for i in 0..size {
                self.udata.insert(reg + i, (name.to_string(), slot, i));
            }
        }
        self.sym = self.udata.iter().filter(|(r, _)| **r < 16).map(|(r, v)| (Key::R(*r), v.clone())).collect();
        Ok(())
    }

    fn table(&self, name: &str, slot: i64, off: i64) -> Option<Sym> {
        match name {
            "EUD" => self.udata.get(&(16 + off)).cloned(),
            "TT" | "UT" => Some((name[..1].to_string(), slot + off.div_euclid(8), off.rem_euclid(8))),
            "BT" | "ST" => Some((name[..1].to_string(), slot + off.div_euclid(4), off.rem_euclid(4))),
            "SO" => Some(("SO".into(), off.div_euclid(4), off.rem_euclid(4))),
            "GLOBAL" => Some(("RING".into(), off.div_euclid(4), off.rem_euclid(4))),
            _ => None,
        }
    }

    fn sget(&self, r: i64) -> Option<&Sym> { self.sym.get(&Key::R(r)) }

    fn desc(&self, reg: i64, kinds: &[&str]) -> R<(String, i64)> {
        match self.sget(reg) {
            Some(s) if kinds.contains(&s.0.as_str()) && s.2 == 0 => Ok((s.0.clone(), s.1)),
            s => Err(format!("descriptor desconocido en s{reg}: {}", match s { Some(s) => format!("('{}', {}, {})", s.0, s.1, s.2), None => "None".into() })),
        }
    }

    // ---- texto ----
    fn line(&mut self, text: &str) {
        self.out.push(format!("{}{}", "  ".repeat((self.indent + self.open as i64) as usize), text));
    }

    fn reg(&mut self, r: i64) -> String {
        let n = if r >= 256 { format!("v{}", r - 256) } else { format!("s{r}") };
        self.regs.insert(n.clone());
        n
    }

    fn u(&mut self, s: i64, lit: Option<i64>) -> R<String> {
        if s >= 256 || s < 128 {
            if s == EXEC || s == EXEC + 1 {
                return Ok(if self.exec_true || self.open { ALL.into() } else { "ex".into() });
            }
            return Ok(self.reg(s));
        }
        if s <= 192 {
            return Ok(format!("{}u", s - 128));
        }
        if s <= 208 {
            return Ok(format!("{}u", (192 - s) & 0xFFFF_FFFF));
        }
        if (240..=247).contains(&s) {
            return Ok(format!("{}u", (Self::konst(s) as f32).to_bits()));
        }
        match s {
            255 => Ok(match lit { Some(l) => format!("{l}u"), None => "Noneu".into() }),
            253 => Ok("scc".into()),
            251 => Ok(format!("({} == 0 ? 1u : 0u)", self.reg(VCC))),
            252 => Ok("(ex == 0 ? 1u : 0u)".into()),
            _ => Err(format!("operando {s}")),
        }
    }

    fn konst(s: i64) -> f64 { [0.5, -0.5, 1.0, -1.0, 2.0, -2.0, 4.0, -4.0][(s - 240) as usize] }

    fn f(&mut self, s: i64, lit: Option<i64>) -> R<String> {
        if (240..=247).contains(&s) {
            return Ok(format!("({})", py_repr(Self::konst(s))));
        }
        if s == 128 {
            return Ok("0.0".into());
        }
        if s == 255 {
            if let Some(l) = lit {
                let v = f32::from_bits(l as u32) as f64;
                if v == v && v.abs() != f64::INFINITY && (v == 0.0 || v.abs() > 1.2e-38) {
                    return Ok(format!("({})", py_repr(v)));
                }
            }
        }
        Ok(format!("asfloat({})", self.u(s, lit)?))
    }

    fn records(&mut self, i: &Inst, s: i64) -> R<String> {
        let (kind, slot, word) = self.sget(s).cloned().unwrap();
        let ok_kind = kind == "T" || kind == "U";
        let tex_like = || {
            let table = if kind == "T" { &self.sh.textures } else { &self.sh.uavs };
            table.get(&slot).is_some_and(|e| [2, 3, 4, 6, 8, 14, 15].contains(&e.0))
        };
        if !ok_kind || word != 2 || tex_like() {
            return Err(format!("{} lee un descriptor como dato: ('{}', {}, {})", i.op, kind, slot, word));
        }
        let n = format!("{}{}", kind.to_lowercase(), slot);
        self.sizes.insert(n.clone());
        Ok(format!("size_{n}()"))
    }

    fn srcs(&mut self, i: &Inst, kind: char) -> R<Vec<String>> {
        let mut out = Vec::new();
        for (n, &s) in i.f.src.iter().enumerate() {
            if kind != 'f' {
                let own = s < 128 && self.sym.contains_key(&Key::R(s)) && n < if gcn::is_vop1(&i.op) { 1 } else { 2 }
                    && i.op != "mov_b32" && i.op != "cselect_b32";
                let e = if own { self.records(i, s)? } else { self.u(s, i.f.lit)? };
                out.push(if kind == 'i' { format!("asint({e})") } else { e });
                continue;
            }
            let mut e = self.f(s, i.f.lit)?;
            if i.f.abs >> n & 1 != 0 {
                e = format!("abs({e})");
            }
            if i.f.neg >> n & 1 != 0 {
                e = format!("(-{e})");
            }
            out.push(e);
        }
        Ok(out)
    }

    // ---- escrituras ----
    fn forget(&mut self, r: i64) {
        self.sym.remove(&Key::R(r));
        self.lit.remove(&r);
        self.pk.remove(&r);
        self.cube.remove(&r);
        self.num.remove(&r);
        self.vertex.remove(&r);
    }

    fn vec(&mut self) {
        if !self.exec_true && !self.open {
            let l = format!("{}if (ex != 0) {{", if self.stage == "CS" { "[branch] " } else { "" });
            self.line(&l);
            self.open = true;
        }
    }

    fn close(&mut self) {
        if self.open {
            self.open = false;
            self.line("}");
        }
    }

    fn setv(&mut self, r: i64, expr: &str) {
        self.vec();
        self.forget(256 + r);
        let n = self.reg(256 + r);
        self.line(&format!("{n} = {expr};"));
    }

    fn setf(&mut self, i: &Inst, expr: &str) {
        let mut expr = expr.to_string();
        let m = i.f.omod;
        if m != 0 {
            expr = format!("({expr}) * {}", ["", "2.0", "4.0", "0.5"][m as usize]);
        }
        if i.f.clamp != 0 {
            expr = format!("saturate({expr})");
        }
        self.setv(i.f.dst.unwrap(), &format!("asuint({expr})"));
    }

    fn sets(&mut self, r: i64, expr: &str) -> R<()> {
        self.close();
        self.forget(r);
        self.true_masks.remove(&(r & !1));
        if r == EXEC || r == EXEC + 1 {
            return Err("escritura de 32 bits en exec".into());
        }
        let n = self.reg(r);
        self.line(&format!("{n} = {expr};"));
        Ok(())
    }

    fn mask(&mut self, r: i64, expr: &str, t: bool) {
        self.close();
        if r == EXEC {
            self.exec_true = t;
            self.line(&format!("ex = {expr};"));
            return;
        }
        self.forget(r);
        self.forget(r + 1);
        let (a, b) = (self.reg(r), self.reg(r + 1));
        self.line(&format!("{a} = {expr}; {b} = {a};"));
        self.true_masks.remove(&r);
        if t {
            self.true_masks.insert(r);
        }
    }

    fn is_true(&self, s: i64) -> bool {
        if s == EXEC { self.exec_true } else { self.true_masks.contains(&s) || s == 193 }
    }

    // ---- memoria ----
    fn cb(&mut self, slot: i64, dword: Dw) -> String {
        let name;
        if slot == 15 && !self.sh.cbuffers.contains_key(&15) {
            self.cbs.insert(15, 0);
            name = "icb".to_string();
        } else {
            name = format!("cb{slot}");
            let size = match &dword { Dw::N(d) => d.div_euclid(4) + 1, Dw::E(_) => 4096 };
            let cur = *self.cbs.get(&slot).unwrap_or(&1);
            self.cbs.insert(slot, 4096.min(cur.max(size)));
        }
        match dword {
            Dw::N(d) => format!("{name}[{}].{}", d.div_euclid(4), XYZW[d.rem_euclid(4) as usize]),
            Dw::E(e) => format!("{name}[({e}) >> 2][({e}) & 3]"),
        }
    }

    fn known(&self, s: i64, lit: Option<i64>) -> Option<i128> {
        if (128..=192).contains(&s) {
            Some((s - 128) as i128)
        } else if 192 < s && s <= 208 {
            Some((192 - s) as i128)
        } else if s == 255 {
            lit.map(|l| l as i128)
        } else {
            self.num.get(&s).copied()
        }
    }

    fn fold(&self, i: &Inst) -> Option<i128> {
        if !["VOP1", "VOP2", "VOP3", "SOP1", "SOP2"].contains(&i.enc) {
            return None;
        }
        let argc = match i.op.as_str() {
            "mov_b32" | "readfirstlane_b32" => 1,
            "add_i32" | "add_u32" | "sub_i32" | "mul_i32_i24" | "mul_u32_u24" | "mul_lo_i32" | "mul_lo_u32" | "mul_i32"
            | "lshlrev_b32" | "lshl_b32" | "lshrrev_b32" | "bfe_i32" => 2,
            "mad_i32_i24" | "mad_u32_u24" | "sad_u32" | "bfe_u32" => 3,
            _ => return None,
        };
        let mut a = Vec::new();
        for x in i.f.src.iter().take(argc) {
            a.push(self.known(*x, i.f.lit)?);
        }
        if a.len() < argc {
            return None;
        }
        let sh = |x: i128, n: i128| -> Option<i128> { if (0..100).contains(&n) { x.checked_shl(n as u32) } else { None } };
        let shr = |x: i128, n: i128| -> Option<i128> { if n >= 0 { Some(if n >= 127 { if x < 0 { -1 } else { 0 } } else { x >> n }) } else { None } };
        match i.op.as_str() {
            "mov_b32" | "readfirstlane_b32" => Some(a[0]),
            "add_i32" | "add_u32" => Some(a[0] + a[1]),
            "sub_i32" => Some(a[0] - a[1]),
            "mul_i32_i24" | "mul_u32_u24" | "mul_lo_i32" | "mul_lo_u32" | "mul_i32" => a[0].checked_mul(a[1]),
            "mad_i32_i24" | "mad_u32_u24" => a[0].checked_mul(a[1]).map(|m| m + a[2]),
            "sad_u32" => Some((a[0] - a[1]).abs() + a[2]),
            "lshlrev_b32" => sh(a[1], a[0]),
            "lshl_b32" => sh(a[0], a[1]),
            "lshrrev_b32" => shr(a[1], a[0]),
            "bfe_u32" => Some(shr(a[0], a[1])? & (sh(1, a[2])? - 1)),
            "bfe_i32" => Some(shr(a[0], a[1] & 31)? & (sh(1, a[1] >> 16)? - 1)),
            _ => None,
        }
    }

    fn smrd(&mut self, i: &Inst) -> R<()> {
        let (f, op) = (&i.f, i.op.as_str());
        if op == "dcache_inv" || op == "dcache_inv_vol" {
            return Ok(());
        }
        let n: i64 = if let Some((_, rest)) = op.split_once("dword") {
            let r = rest.trim_start_matches('x');
            if r.is_empty() { 1 } else { r.parse().map_err(|_| format!("tamaño {op}"))? }
        } else {
            0
        };
        let off: Option<i64> = if f.imm != 0 { Some(f.off) } else if f.off == 255 { Some(f.lit.unwrap_or(0)) } else { None };
        let dst = f.dst.unwrap();
        let src = self.sget(f.base).cloned();
        if op.starts_with("buffer_load") {
            let (kind, slot) = self.desc(f.base, &["B", "T"])?;
            let mut dyn_ = match off { None => Some(format!("({} >> 2)", self.u(f.off, None)?)), Some(_) => None };
            if dyn_.is_some() && dst <= f.off && f.off < dst + n - 1 {
                self.tmp += 1;
                self.close();
                let l = format!("uint at{} = {};", self.tmp, dyn_.as_ref().unwrap());
                self.line(&l);
                dyn_ = Some(format!("at{}", self.tmp));
            }
            if self.tess.is_some() && kind == "B" && slot == 19 {
                let off = off.ok_or("medidas de teselación sin posición fija")?;
                let tess = self.tess.unwrap();
                for k in 0..n {
                    let v = if ((off + k) as usize) < tess.len() { tess[(off + k) as usize] } else { 0 };
                    self.sets(dst + k, &format!("{v}u"))?;
                    self.num.insert(dst + k, v as i128);
                }
                return Ok(());
            }
            if kind == "T" {
                let stride = self.sh.textures.get(&slot).or_else(|| self.sh.uavs.get(&slot)).map(|e| e.1).unwrap_or(4);
                let per = 1.max(stride.div_euclid(4));
                self.texs.insert(slot, ("buf".into(), per * 4));
                let at: Vec<String> = (0..n).map(|k| match (&dyn_, off) { (None, Some(o)) => (o + k).to_string(), (Some(d), _) => format!("({d} + {k})"), _ => unreachable!() }).collect();
                let vals: Vec<String> = at.iter().map(|a| format!("t{slot}[{a} / {per}u].d[{a} % {per}u]")).collect();
                self.tmp += 1;
                self.close();
                let t = self.tmp;
                let l = vals.iter().enumerate().map(|(k, v)| format!("uint l{t}_{k} = {v};")).collect::<Vec<_>>().join(" ");
                self.line(&l);
                for k in 0..n {
                    self.sets(dst + k, &format!("l{t}_{k}"))?;
                }
                return Ok(());
            }
            let vals: Vec<String> = (0..n).map(|k| match (&dyn_, off) {
                (None, Some(o)) => self.cb(slot, Dw::N(o + k)),
                (Some(d), _) => self.cb(slot, Dw::E(format!("{d} + {k}"))),
                _ => unreachable!(),
            }).collect();
            for k in 0..n {
                self.sets(dst + k, &vals[k as usize])?;
            }
            return Ok(());
        }
        let (Some(src), Some(off)) = (src.clone(), off) else {
            return Err(format!("lectura de tabla desconocida {}", match src { Some(s) => format!("('{}', {}, {})", s.0, s.1, s.2), None => "None".into() }));
        };
        let found: Vec<Option<Sym>> = (0..n).map(|k| self.table(&src.0, src.1, off + k)).collect();
        for (k, s) in found.into_iter().enumerate() {
            let r = dst + k as i64;
            self.forget(r);
            self.true_masks.remove(&(r & !1));
            if let Some(s) = s {
                self.sym.insert(Key::R(r), s);
            }
        }
        Ok(())
    }

    fn address(&mut self, i: &Inst) -> R<(Option<String>, String)> {
        let f = &i.f;
        let mut parts = Vec::new();
        let mut va = f.vaddr;
        let mut index = None;
        if f.idxen != 0 {
            index = Some(self.reg(256 + va));
            va += 1;
        }
        if f.offen != 0 {
            parts.push(self.reg(256 + va));
        }
        if f.off != 0 {
            parts.push(format!("{}u", f.off));
        }
        if f.soff != 128 {
            parts.push(self.u(f.soff, None)?);
        }
        Ok((index, if parts.is_empty() { "0u".into() } else { parts.join(" + ") }))
    }

    fn buffer(&mut self, i: &Inst) -> R<()> {
        let f = &i.f;
        let op = i.op.trim_start_matches('t').to_string();
        let (kind, slot) = self.desc(f.srsrc, &["B", "T", "U", "RING", "SO"])?;
        if kind == "RING" {
            return self.ring_access(i, slot);
        }
        if kind == "SO" {
            return self.stream_out(i, slot);
        }
        let last = op.rsplit('_').next().unwrap();
        let mut n = if op.contains("atomic") { Some(1) } else { match last { "x" => Some(1), "xy" => Some(2), "xyz" => Some(3), "xyzw" => Some(4), _ => None } };
        if n.is_none() && !op.contains("dword") {
            return Err(i.op.clone());
        }
        if n.is_none() {
            let r = op.split_once("dword").unwrap().1.trim_start_matches('x');
            n = Some(if r.is_empty() { 1 } else { r.parse().map_err(|_| i.op.clone())? });
        }
        let n = n.unwrap();
        if i.enc == "MTBUF" && ![4, 11, 13, 14].contains(&f.dfmt) {
            return Err(format!("formato de búfer {}", f.dfmt));
        }
        let (index, mut off) = self.address(i)?;
        if kind == "B" {
            if let Some(ix) = &index {
                off = format!("{ix} * 16u + {off}");
            }
            self.vec();
            self.tmp += 1;
            let t = self.tmp;
            self.line(&format!("uint a{t} = ({off}) >> 2;"));
            for k in 0..n {
                let c = self.cb(slot, Dw::E(format!("a{t} + {k}")));
                self.setv(f.vdata + k, &c);
            }
            return Ok(());
        }
        let is_t = kind == "T";
        let table = if is_t { &self.sh.textures } else { &self.sh.uavs };
        let entry = table.get(&slot).cloned();
        let stride = match &entry {
            Some(e) => e.1,
            None => if is_t { self.sh.uavs.get(&slot).map(|e| e.1).unwrap_or(4) } else { 4 },
        };
        if is_t && entry.as_ref().is_some_and(|e| e.0 == 0) {
            if !op.contains("load_format") || f.offen != 0 || f.off != 0 || f.soff != 128 || index.is_none() {
                return Err(format!("búfer con formato: {}", i.op));
            }
            self.texs.insert(slot, ("typed".into(), 0));
            self.vec();
            self.tmp += 1;
            let t = self.tmp;
            self.line(&format!("uint4 l{t} = t{slot}.Load({});", index.unwrap()));
            for k in 0..n {
                self.setv(f.vdata + k, &format!("l{t}.{}", XYZW[k as usize]));
            }
            return Ok(());
        }
        let raw = kind == "U" && entry.as_ref().is_some_and(|e| e.0 == 19);
        if raw != index.is_none() || raw && !(op.contains("load") || op.contains("store")) {
            return Err("búfer sin índice".into());
        }
        let v = (if raw { "raw" } else { "buf" }.to_string(), stride);
        if is_t { self.texs.insert(slot, v); } else { self.uavs.insert(slot, v); }
        self.vec();
        self.tmp += 1;
        let t = self.tmp;
        let lk = kind.to_lowercase();
        let rref = |k: i64| if raw { format!("u{slot}.Load(a{t} + {}u)", 4 * k) } else { format!("{lk}{slot}[i{t}].d[a{t} + {k}]") };
        if raw {
            self.line(&format!("uint a{t} = {off};"));
            if op.contains("store") {
                for k in 0..n {
                    let r = self.reg(256 + f.vdata + k);
                    self.line(&format!("u{slot}.Store(a{t} + {}u, {r});", 4 * k));
                }
                return Ok(());
            }
        } else {
            self.line(&format!("uint i{t} = {}, a{t} = ({off}) >> 2;", index.unwrap()));
        }
        if op.contains("load") {
            for k in 0..n {
                self.line(&format!("uint l{t}_{k} = {};", rref(k)));
            }
            for k in 0..n {
                self.setv(f.vdata + k, &format!("l{t}_{k}"));
            }
        } else if op.contains("store") {
            let one = if kind == "U" && entry.as_ref().is_some_and(|e| e.2 == "wUavCounter") { "if (tid.x == 0) " } else { "" };
            for k in 0..n {
                let r = self.reg(256 + f.vdata + k);
                self.line(&format!("{one}{} = {r};", rref(k)));
            }
        } else if op == "atomic_add" {
            let r = self.reg(256 + f.vdata);
            self.line(&format!("uint l{t}; InterlockedAdd({}, {r}, l{t});", rref(0)));
            if f.glc != 0 {
                self.setv(f.vdata, &format!("l{t}"));
            }
        } else {
            return Err(i.op.clone());
        }
        Ok(())
    }

    fn stream_out(&mut self, i: &Inst, buf: i64) -> R<()> {
        let f = &i.f;
        let n = match i.op.rsplit('_').next().unwrap() { "x" => Some(1), "xy" => Some(2), "xyz" => Some(3), "xyzw" => Some(4), _ => None };
        if self.stage != "COPY" || !i.op.starts_with("tstore_format") || n.is_none() || f.idxen == 0 || f.offen != 0 {
            return Err(format!("salida a búfer: {}", i.op));
        }
        let n = n.unwrap();
        let okf = [(4, 7), (11, 7), (13, 7), (14, 7), (4, 4), (11, 4), (13, 4), (14, 4)].contains(&(f.dfmt, f.nfmt));
        if !okf || f.off % 4 != 0 {
            return Err(format!("salida a búfer con formato {}/{}", f.dfmt, f.nfmt));
        }
        let k = self.so.len();
        self.so.push((buf, f.off / 4, n));
        self.close();
        let vals: Vec<String> = (0..n).map(|c| self.reg(256 + f.vdata + c)).collect();
        self.line(&format!("O.so{k} = uint{}({});", if n > 1 { n.to_string() } else { String::new() }, vals.join(", ")));
        Ok(())
    }

    fn ring_access(&mut self, i: &Inst, ring: i64) -> R<()> {
        let f = &i.f;
        if (i.op != "load_dword" && i.op != "store_dword") || f.idxen != 0 {
            return Err(format!("anillo {ring}: {}", i.op));
        }
        let at = self.known(f.soff, None);
        if at.is_none() && (ring == 3 || ring == 8) {
            return Err("posición desconocida en el anillo".into());
        }
        let at = f.off as i128 + at.unwrap_or(0);
        let xyzw = |c: i128| format!("e{}.{}", fdiv(c, 4), XYZW[fmod(c, 4) as usize]);
        let data = 256 + f.vdata;
        let st = self.stage.clone();
        if st == "ES" && ring == 2 && i.op == "store_dword" && f.offen == 0 {
            self.ring.insert(fdiv(at, 4) as i64);
            self.vec();
            let r = self.reg(data);
            self.line(&format!("O.{} = {r};", xyzw(fdiv(at, 4))));
            return Ok(());
        }
        if st == "GS" && ring == 3 && i.op == "load_dword" && f.offen == 1 {
            let v = *self.vertex.get(&(256 + f.vaddr)).ok_or("vértice de entrada desconocido")?;
            self.ring.insert(fdiv(at, 256) as i64);
            self.reads.insert(v);
            self.setv(f.vdata, &format!("I[{v}].{}", xyzw(fdiv(at, 256))));
            return Ok(());
        }
        if st == "GS" && ring == 4 && i.op == "store_dword" {
            self.vec();
            let more = if f.offen != 0 { format!(" + ({} >> 2)", self.reg(256 + f.vaddr)) } else { String::new() };
            let r = self.reg(data);
            self.line(&format!("G[{}{more}] = {r};", fdiv(at, 4)));
            return Ok(());
        }
        if st == "COPY" && ring == 8 && i.op == "load_dword" && f.offen == 1 {
            let c = fdiv(at, 64 * self.sh.max_out as i128);
            self.ring.insert(c as i64);
            self.setv(f.vdata, &format!("G[{} + n]", c * self.sh.max_out as i128));
            return Ok(());
        }
        if st == "HS" && ring == 9 && i.op == "store_dword" && f.offen == 1 {
            self.vec();
            let (a, r) = (self.reg(256 + f.vaddr), self.reg(data));
            self.line(&format!("tf[({a} >> 2) & 7] = {r};"));
            return Ok(());
        }
        Err(format!("anillo {ring} en {}", self.stage))
    }

    fn image(&mut self, i: &Inst) -> R<()> {
        let (f, op) = (&i.f, i.op.as_str());
        let (kind, slot) = self.desc(f.srsrc, &["T", "U"])?;
        let table = if kind == "T" { &self.sh.textures } else { &self.sh.uavs };
        let tex = table.get(&slot).ok_or_else(|| format!("textura {kind}{slot} sin describir"))?.0;
        if ![2, 3, 4, 6, 8, 14, 15].contains(&tex) {
            return Err(format!("imagen de tipo {tex}"));
        }
        if kind == "T" { self.texs.insert(slot, ("tex".into(), tex)); } else { self.uavs.insert(slot, ("tex".into(), tex)); }
        let name = format!("{}{}", kind.to_lowercase(), slot);
        let mut va = f.vaddr;
        let coords: i64 = match tex { 2 | 8 | 14 => 2, _ => 3 };
        let mut chans: Vec<i64> = (0..4).filter(|k| f.dmask >> k & 1 != 0).collect();
        self.vec();
        self.tmp += 1;
        let t = format!("r{}", self.tmp);
        macro_rules! a { ($k:expr) => { format!("asfloat({})", self.reg(256 + $k)) } }
        macro_rules! au { ($k:expr) => { self.reg(256 + $k) } }
        let call;
        if op.starts_with("sample") || op.starts_with("gather4") || op.starts_with("get_lod") {
            let mods: Vec<&str> = if !op.starts_with("get") { op.split('_').skip(1).collect() } else { vec![] };
            let (_, samp) = self.desc(f.ssamp, &["S"])?;
            let cmp = mods.contains(&"c");
            let prev = *self.samplers.get(&samp).unwrap_or(&false);
            self.samplers.insert(samp, prev || cmp);
            let sname = if cmp { format!("sc{samp}") } else { format!("ss{samp}") };
            self.use_s.insert(sname.clone());
            let mut ofs = String::new();
            if mods.contains(&"o") {
                let v = *self.lit.get(&(256 + va)).ok_or("desplazamiento de muestreo no constante")?;
                let s6 = |x: i64| (x & 63) - if x & 32 != 0 { 64 } else { 0 };
                ofs = format!(", int2({}, {})", s6(v), s6(v >> 8));
                va += 1;
            }
            let (mut bias, mut rf) = (String::new(), String::new());
            if mods.contains(&"b") {
                bias = a!(va);
                va += 1;
            }
            if cmp {
                rf = a!(va);
                va += 1;
            }
            let mut grads = String::new();
            if mods.contains(&"d") {
                if tex == 4 {
                    return Err("sample_d de cubo".into());
                }
                let g: Vec<String> = (0..2 * coords).map(|k| a!(va + k)).collect();
                va += 2 * coords;
                let c = coords as usize;
                grads = format!(", float{coords}({}), float{coords}({})", g[..c].join(", "), g[c..].join(", "));
            }
            let pos = if tex == 4 {
                match self.cube.get(&(256 + va + 2)).cloned() {
                    Some(cd) => cd,
                    None => format!("cubed({}, {}, {})", a!(va), a!(va + 1), a!(va + 2)),
                }
            } else {
                let p: Vec<String> = (0..coords).map(|k| a!(va + k)).collect();
                format!("float{coords}({})", p.join(", "))
            };
            va += coords;
            if op == "get_lod" {
                let p = if tex == 3 || tex == 4 { pos.clone() } else if coords == 3 { format!("{pos}.xy") } else { pos.clone() };
                self.line(&format!("float2 {t} = float2({name}.CalculateLevelOfDetail({sname}, {p}), {name}.CalculateLevelOfDetailUnclamped({sname}, {p}));"));
                for (n, k) in chans.iter().enumerate() {
                    self.setv(f.vdata + n as i64, &format!("asuint({t}.{})", ["x", "y"][*k as usize]));
                }
                return Ok(());
            }
            if op.starts_with("gather4") {
                call = if cmp {
                    format!("{name}.GatherCmp({sname}, {pos}, {rf}{ofs})")
                } else {
                    let c = *chans.first().ok_or("gather sin canal")?;
                    format!("{name}.Gather{}({sname}, {pos}{ofs})", ["Red", "Green", "Blue", "Alpha"][c as usize])
                };
                chans = vec![0, 1, 2, 3];
            } else if cmp {
                let fname = if mods.contains(&"lz") { "SampleCmpLevelZero" } else { "SampleCmp" };
                call = format!("{name}.{fname}({sname}, {pos}, {rf}{ofs}).xxxx");
            } else if !grads.is_empty() {
                call = format!("{name}.SampleGrad({sname}, {pos}{grads}{ofs})");
            } else if mods.contains(&"lz") {
                call = format!("{name}.SampleLevel({sname}, {pos}, 0{ofs})");
            } else if mods.contains(&"l") {
                call = format!("{name}.SampleLevel({sname}, {pos}, {}{ofs})", a!(va));
            } else if !bias.is_empty() {
                call = format!("{name}.SampleBias({sname}, {pos}, {bias}{ofs})");
            } else {
                call = format!("{name}.Sample({sname}, {pos}{ofs})");
            }
            self.line(&format!("float4 {t} = {call};"));
        } else if op == "load" || op == "load_mip" {
            let ints: Vec<String> = (0..coords).map(|k| format!("(int){}", au!(va + k))).collect();
            let call = if tex == 8 {
                format!("{name}.Load(int2({}), (int){})", ints.join(", "), au!(va + 2))
            } else if kind == "U" {
                format!("{name}[uint{coords}({})]", ints.join(", "))
            } else {
                let mip = if op == "load_mip" { format!("(int){}", au!(va + coords)) } else { "0".into() };
                format!("{name}.Load(int{}({}, {mip}))", coords + 1, ints.join(", "))
            };
            self.line(&format!("float4 {t} = {call};"));
        } else if op == "store" {
            let mut vals = vec!["0".to_string(); 4];
            for (n, k) in chans.iter().enumerate() {
                vals[*k as usize] = a!(f.vdata + n as i64);
            }
            let c: Vec<String> = (0..coords).map(|k| au!(va + k)).collect();
            self.line(&format!("{name}[uint{coords}({})] = float4({});", c.join(", "), vals.join(", ")));
            return Ok(());
        } else if op == "get_resinfo" {
            let dims = match tex {
                2 | 4 | 8 => format!("{t}.x, {t}.y"),
                3 | 6 => format!("{t}.x, {t}.y, {t}.z"),
                _ => return Err(format!("get_resinfo de tipo {tex}")),
            };
            let level = if tex == 8 { String::new() } else { format!("{}, ", au!(va)) };
            self.line(&format!("uint4 {t} = uint4(0, 0, 1, 0); {name}.GetDimensions({level}{dims}, {t}.w);"));
            for (n, k) in chans.iter().enumerate() {
                self.setv(f.vdata + n as i64, &format!("{t}.{}", XYZW[*k as usize]));
            }
            return Ok(());
        } else {
            return Err(format!("imagen {op}"));
        }
        for (n, k) in chans.iter().enumerate() {
            self.setv(f.vdata + n as i64, &format!("asuint({t}.{})", XYZW[*k as usize]));
        }
        Ok(())
    }

    // ---- instrucciones ----
    fn float_op(op: &str) -> Option<&'static str> {
        Some(match op {
            "add_f32" => "{0} + {1}", "sub_f32" => "{0} - {1}", "subrev_f32" => "{1} - {0}", "mul_f32" => "{0} * {1}",
            "mul_legacy_f32" => "{0} * {1}", "min_f32" => "min({0}, {1})", "max_f32" => "max({0}, {1})",
            "max_legacy_f32" => "max({0}, {1})", "min_legacy_f32" => "min({0}, {1})", "mad_f32" => "{0} * {1} + {2}",
            "mad_legacy_f32" => "{0} * {1} + {2}", "rcp_f32" => "1.0 / {0}", "rcp_iflag_f32" => "1.0 / {0}",
            "rcp_clamp_f32" => "rcpc({0})", "rsq_f32" => "rsqrt({0})", "rsq_clamp_f32" => "rsqc({0})", "sqrt_f32" => "sqrt({0})",
            "exp_f32" => "exp2({0})", "log_f32" => "log2c({0})", "fract_f32" => "frac({0})", "trunc_f32" => "trunc({0})",
            "ceil_f32" => "ceil({0})", "floor_f32" => "floor({0})", "rndne_f32" => "round({0})",
            "sin_f32" => "sin({0} * 6.283185307)", "cos_f32" => "cos({0} * 6.283185307)",
            "max3_f32" => "max(max({0}, {1}), {2})", "min3_f32" => "min(min({0}, {1}), {2})",
            "med3_f32" => "max(min({0}, {1}), min(max({0}, {1}), {2}))", "fma_f32" => "{0} * {1} + {2}",
            _ => return None,
        })
    }

    fn uint_op(op: &str) -> Option<&'static str> {
        Some(match op {
            "lshlrev_b32" => "{1} << ({0} & 31)", "lshrrev_b32" => "{1} >> ({0} & 31)", "lshl_b32" => "{0} << ({1} & 31)",
            "lshr_b32" => "{0} >> ({1} & 31)", "and_b32" => "{0} & {1}", "or_b32" => "{0} | {1}", "xor_b32" => "{0} ^ {1}",
            "ashrrev_i32" => "asuint(asint({1}) >> ({0} & 31))", "ashr_i32" => "asuint(asint({0}) >> ({1} & 31))",
            "mul_lo_i32" => "{0} * {1}", "mul_lo_u32" => "{0} * {1}", "mul_hi_u32" => "mulhi({0}, {1})",
            "mul_i32_i24" => "asuint(sx24({0}) * sx24({1}))", "mul_u32_u24" => "({0} & 0xffffff) * ({1} & 0xffffff)",
            "mad_i32_i24" => "asuint(sx24({0}) * sx24({1})) + {2}", "mad_u32_u24" => "({0} & 0xffffff) * ({1} & 0xffffff) + {2}",
            "min_u32" => "min({0}, {1})", "max_u32" => "max({0}, {1})", "min_i32" => "asuint(min(asint({0}), asint({1})))",
            "max_i32" => "asuint(max(asint({0}), asint({1})))", "max3_i32" => "asuint(max(max(asint({0}), asint({1})), asint({2})))",
            "not_b32" => "~{0}", "bfrev_b32" => "reversebits({0})", "bcnt_u32_b32" => "countbits({0}) + {1}",
            "bfi_b32" => "({0} & {1}) | (~{0} & {2})", "bfm_b32" => "((1u << ({0} & 31)) - 1) << ({1} & 31)",
            "bfe_u32" => "(({2} & 31) == 0 ? 0u : ({0} >> ({1} & 31)) & ((1u << ({2} & 31)) - 1))",
            "ffbl_b32" => "firstbitlow({0})",
            "sad_u32" => "(max({0}, {1}) - min({0}, {1})) + {2}",
            "cvt_f32_u32" => "asuint((float){0})", "cvt_f32_i32" => "asuint((float)asint({0}))",
            "cvt_f32_ubyte0" => "asuint((float)({0} & 255))", "cvt_f32_ubyte1" => "asuint((float)({0} >> 8 & 255))",
            "cvt_f32_ubyte2" => "asuint((float)({0} >> 16 & 255))", "cvt_f32_ubyte3" => "asuint((float)({0} >> 24))",
            "cvt_f32_f16" => "asuint(f16tof32({0}))",
            _ => return None,
        })
    }

    fn cmp_rel(rel: &str) -> Option<&'static str> {
        Some(match rel { "lt" => "<", "eq" => "==", "le" => "<=", "gt" => ">", "ge" => ">=", "lg" => "!=", "neq" => "!=", _ => return None })
    }
    fn ncmp_rel(rel: &str) -> Option<&'static str> {
        Some(match rel { "nge" => ">=", "ngt" => ">", "nle" => "<=", "nlt" => "<", "nlg" => "!=", _ => return None })
    }

    fn compare(&mut self, i: &Inst) -> R<()> {
        let x = i.op.starts_with("cmpx");
        let parts: Vec<&str> = i.op.split('_').collect();
        if parts.len() != 3 {
            return Err(bad(i));
        }
        let (rel, kind) = (parts[1], parts[2]);
        let k = match kind { "f32" => 'f', "i32" => 'i', "u32" => 'u', _ => return Err(bad(i)) };
        let a = self.srcs(i, k)?;
        let e = if let Some(c) = Self::cmp_rel(rel) {
            format!("{} {c} {}", a[0], a[1])
        } else if let Some(c) = Self::ncmp_rel(rel) {
            format!("!({} {c} {})", a[0], a[1])
        } else if rel == "o" || rel == "u" {
            format!("{}(isnan({}) || isnan({}))", if rel == "o" { "!" } else { "" }, a[0], a[1])
        } else {
            return Err(bad(i));
        };
        self.close();
        let e = if self.exec_true { format!("m32({e})") } else { format!("ex & m32({e})") };
        let sd = i.f.sdst.unwrap();
        self.mask(sd, &e, false);
        if x {
            let m = self.u(sd, None)?;
            self.mask(EXEC, &m, false);
        }
        Ok(())
    }

    fn vop(&mut self, i: &Inst) -> R<()> {
        let (f, op) = (&i.f, i.op.as_str());
        let dst = f.dst.unwrap_or(0);
        if op.starts_with("cmp") {
            return self.compare(i);
        }
        if let Some(t) = Self::float_op(op) {
            let s = self.srcs(i, 'f')?;
            self.setf(i, &fmt(t, &s));
            return Ok(());
        }
        if op.starts_with("mbcnt") && self.stage == "CS" && (f.src[0] == EXEC || f.src[0] == EXEC + 1) {
            let e = self.u(f.src[1], None)?;
            self.setv(dst, &e);
            return Ok(());
        }
        if op.starts_with("mbcnt") && self.stage == "COPY" {
            let e = self.u(f.src[1], None)?;
            self.setv(dst, &e);
            return Ok(());
        }
        if op == "lshlrev_b32" && f.src[0] == 130 && self.vertex.contains_key(&f.src[1]) {
            let v = self.vertex[&f.src[1]];
            let mut s = self.srcs(i, 'u')?;
            s.extend(["0u".to_string(), "0u".to_string()]);
            self.setv(dst, &fmt(Self::uint_op(op).unwrap(), &s));
            self.vertex.insert(256 + dst, v);
            return Ok(());
        }
        if let Some(t) = Self::uint_op(op) {
            let mut s = self.srcs(i, 'u')?;
            s.extend(["0u".to_string(), "0u".to_string()]);
            let e = fmt(t, &s);
            let half = op == "cvt_f32_f16" && (f.neg & 1 != 0 || f.abs & 1 != 0);
            if op.starts_with("cvt_f32_") && (f.omod != 0 || f.clamp != 0 || half) {
                let mut x = format!("asfloat({e})");
                if half && f.abs & 1 != 0 {
                    x = format!("abs({x})");
                }
                if half && f.neg & 1 != 0 {
                    x = format!("(-{x})");
                }
                self.setf(i, &x);
                return Ok(());
            }
            self.setv(dst, &e);
            return Ok(());
        }
        let d = self.f(256 + dst, None)?;
        if op == "mac_f32" || op == "mac_legacy_f32" {
            let a = self.srcs(i, 'f')?;
            self.setf(i, &format!("{} * {} + {d}", a[0], a[1]));
            return Ok(());
        }
        if op == "madmk_f32" || op == "madak_f32" {
            let a = self.srcs(i, 'f')?;
            let k = self.f(255, f.k)?;
            let e = if op == "madmk_f32" { format!("{} * {k} + {}", a[0], a[1]) } else { format!("{} * {} + {k}", a[0], a[1]) };
            self.setf(i, &e);
            return Ok(());
        }
        if op == "mov_b32" && i.enc == "VOP3" && (f.neg & 1 != 0 || f.abs & 1 != 0 || f.omod != 0 || f.clamp != 0) {
            let mut e = self.u(f.src[0], f.lit)?;
            if f.abs & 1 != 0 {
                e = format!("({e} & 0x7fffffffu)");
            }
            if f.neg & 1 != 0 {
                e = format!("({e} ^ 0x80000000u)");
            }
            if f.omod != 0 || f.clamp != 0 {
                self.setf(i, &format!("asfloat({e})"));
            } else {
                self.setv(dst, &e);
            }
            return Ok(());
        }
        if op == "mov_b32" || op == "readfirstlane_b32" {
            let s = f.src[0];
            let e = self.u(s, f.lit)?;
            let lit = if s == 255 { f.lit } else if (128..=192).contains(&s) { Some(s - 128) } else { None };
            let cube = self.cube.get(&s).cloned();
            if op != "mov_b32" {
                return self.sets(dst, &e);
            }
            self.setv(dst, &e);
            if let Some(l) = lit {
                if self.exec_true {
                    self.lit.insert(256 + dst, l);
                }
            }
            if let Some(c) = cube {
                if self.exec_true {
                    self.cube.insert(256 + dst, c);
                }
            }
            return Ok(());
        }
        if op == "cndmask_b32" {
            let a = if f.neg != 0 || f.abs != 0 { Some(self.srcs(i, 'f')?) } else { None };
            let b = self.srcs(i, 'u')?;
            let m = if i.enc == "VOP3" { self.u(f.src[2], None)? } else { self.reg(VCC) };
            if let Some(a) = a.filter(|a| !a.is_empty()) {
                self.setv(dst, &format!("({m} != 0 ? asuint({}) : asuint({}))", a[1], a[0]));
                return Ok(());
            }
            self.setv(dst, &format!("({m} != 0 ? {} : {})", b[1], b[0]));
            return Ok(());
        }
        if op == "cvt_u32_f32" || op == "cvt_i32_f32" {
            let t = if op == "cvt_u32_f32" { "uint" } else { "int" };
            let s = self.srcs(i, 'f')?;
            self.setv(dst, &format!("asuint(({t}){})", s[0]));
            return Ok(());
        }
        if op == "cvt_pkrtz_f16_f32" {
            let a = self.srcs(i, 'f')?;
            self.vec();
            self.tmp += 1;
            let n = format!("p{}", self.tmp);
            self.use_pk.insert(n.clone());
            self.line(&format!("{n} = float2({}, {});", a[0], a[1]));
            self.setv(dst, &format!("f32tof16({n}.x) | f32tof16({n}.y) << 16"));
            self.pk.insert(256 + dst, n);
            return Ok(());
        }
        if op.starts_with("cube") {
            let a = self.srcs(i, 'f')?;
            let comp = match op { "cubeid_f32" => "x", "cubesc_f32" => "y", "cubetc_f32" => "z", "cubema_f32" => "w", _ => return Err(bad(i)) };
            if op != "cubeid_f32" {
                self.setf(i, &format!("cubef(float3({}, {}, {})).{comp}", a[0], a[1], a[2]));
                return Ok(());
            }
            self.vec();
            self.tmp += 1;
            let n = format!("c{}", self.tmp);
            self.use_cube.insert(n.clone());
            self.line(&format!("{n} = float3({}, {}, {});", a[0], a[1], a[2]));
            self.setf(i, &format!("cubef({n}).x"));
            self.cube.insert(256 + dst, n);
            return Ok(());
        }
        if ["add_i32", "sub_i32", "subrev_i32", "addc_u32"].contains(&op) {
            let mut a = self.srcs(i, 'u')?;
            if op == "subrev_i32" {
                a = vec![a[1].clone(), a[0].clone()];
            }
            self.tmp += 1;
            let (n, t) = (format!("k{}", self.tmp), format!("sum{}", self.tmp));
            self.close();
            if op == "add_i32" {
                self.line(&format!("uint {t} = {} + {}, {n} = m32({t} < {});", a[0], a[1], a[0]));
            } else if op == "addc_u32" {
                let m = if i.enc == "VOP3" { self.u(f.src[2], None)? } else { self.reg(VCC) };
                self.line(&format!("uint {t}b = {} + {}, {t} = {t}b + ({m} & 1), {n} = m32({t}b < {} || {t} < {t}b);", a[0], a[1], a[0]));
            } else {
                self.line(&format!("uint {t} = {} - {}, {n} = m32({} < {});", a[0], a[1], a[0], a[1]));
            }
            self.setv(dst, &t);
            let e = if self.exec_true { n } else { format!("ex & {n}") };
            self.mask(f.sdst.unwrap_or(VCC), &e, false);
            return Ok(());
        }
        if op == "mad_u64_u32" && f.src[2] == 128 {
            let a = self.srcs(i, 'u')?;
            self.vec();
            self.tmp += 1;
            let t = self.tmp;
            self.line(&format!("uint q{t}a = {}, q{t}b = {};", a[0], a[1]));
            self.setv(dst, &format!("q{t}a * q{t}b"));
            self.setv(dst + 1, &format!("mulhi(q{t}a, q{t}b)"));
            return Ok(());
        }
        if op == "lshl_b64" || op == "lshr_b64" {
            let (a, n) = (f.src[0], f.src[1]);
            let lo = self.u(a, None)?;
            let hi = if a >= 256 || a < 128 { self.u(a + 1, None)? } else if (193..=208).contains(&a) { ALL.to_string() } else { "0".to_string() };
            self.vec();
            self.tmp += 1;
            let t = format!("h{}", self.tmp);
            let nn = self.u(n, None)?;
            self.line(&format!("uint {t} = {nn} & 63, {t}a = {lo}, {t}b = {hi};"));
            let new = if op == "lshl_b64" {
                (format!("{t} < 32 ? {t}a << {t} : 0"), format!("{t} == 0 ? {t}b : {t} < 32 ? {t}b << {t} | {t}a >> (32 - {t}) : {t}a << ({t} - 32)"))
            } else {
                (format!("{t} == 0 ? {t}a : {t} < 32 ? {t}a >> {t} | {t}b << (32 - {t}) : {t}b >> ({t} - 32)"), format!("{t} < 32 ? {t}b >> {t} : 0"))
            };
            self.setv(dst, &new.0);
            self.setv(dst + 1, &new.1);
            return Ok(());
        }
        if op == "mbcnt_lo_u32_b32" || op == "mbcnt_hi_u32_b32" {
            return Err(op.to_string());
        }
        if op == "writelane_b32" {
            let r = format!("w{}_{}", dst, f.src[1] - 128);
            let e = self.u(f.src[0], f.lit)?;
            let s = self.sget(f.src[0]).cloned();
            self.close();
            self.regs.insert(r.clone());
            self.line(&format!("{r} = {e};"));
            match s {
                Some(s) => { self.sym.insert(Key::W(r), s); }
                None => { self.sym.remove(&Key::W(r)); }
            }
            return Ok(());
        }
        if op == "readlane_b32" {
            let r = format!("w{}_{}", f.src[0] - 256, f.src[1] - 128);
            self.sets(dst, &r)?;
            self.regs.insert(r.clone());
            if let Some(s) = self.sym.get(&Key::W(r)).cloned() {
                self.sym.insert(Key::R(dst), s);
            }
            return Ok(());
        }
        if op == "nop" {
            return Ok(());
        }
        Err(bad(i))
    }

    fn sop(&mut self, i: &Inst) -> R<()> {
        let (f, op) = (&i.f, i.op.as_str());
        let src = &f.src;
        if op.ends_with("_b64") {
            return self.sop64(i);
        }
        if i.enc == "SOPC" {
            let a = self.srcs(i, if op.ends_with("i32") { 'i' } else { 'u' })?;
            let rel = op.split('_').nth(1).unwrap_or("");
            self.close();
            let c = Self::cmp_rel(rel).ok_or_else(|| bad(i))?;
            self.line(&format!("scc = ({} {c} {}) ? 1u : 0u;", a[0], a[1]));
            return Ok(());
        }
        let dst = f.dst.unwrap_or(0);
        if i.enc == "SOPK" {
            let imm = f.imm - if f.imm & 0x8000 != 0 { 65536 } else { 0 };
            if op == "movk_i32" {
                self.sets(dst, &format!("{}u", imm & 0xFFFF_FFFF))?;
                self.num.insert(dst, imm as i128);
                return Ok(());
            }
            if op == "addk_i32" {
                let r = self.reg(dst);
                return self.sets(dst, &format!("{r} + {}u", imm & 0xFFFF_FFFF));
            }
            if op.starts_with("cmpk") {
                let parts: Vec<&str> = op.split('_').collect();
                let (rel, kind) = (parts[1], parts[2]);
                let a = self.u(dst, None)?;
                self.close();
                let c = Self::cmp_rel(rel).ok_or_else(|| bad(i))?;
                if kind == "u32" {
                    self.line(&format!("scc = ({a} {c} {}u) ? 1u : 0u;", f.imm));
                } else {
                    self.line(&format!("scc = (asint({a}) {c} ({imm})) ? 1u : 0u;"));
                }
                return Ok(());
            }
            return Err(bad(i));
        }
        if dst == M0 || dst == 107 && i.pc == 0 {
            return Ok(());
        }
        let a = self.srcs(i, 'u')?;
        if op == "mov_b32" {
            let s = self.sget(src[0]).cloned();
            self.sets(dst, &a[0])?;
            if let Some(s) = s {
                self.sym.insert(Key::R(dst), s);
            }
            if src[0] == 255 || (128..=192).contains(&src[0]) {
                let v = if src[0] == 255 { f.lit.unwrap() } else { src[0] - 128 };
                self.num.insert(dst, v as i128);
            }
            return Ok(());
        }
        if op == "cselect_b32" {
            return self.sets(dst, &format!("(scc != 0 ? {} : {})", a[0], a[1]));
        }
        let t = match op {
            "add_u32" | "add_i32" => Some("{0} + {1}"), "sub_u32" | "sub_i32" => Some("{0} - {1}"),
            "mul_i32" => Some("{0} * {1}"), "lshl_b32" => Some("{0} << ({1} & 31)"), "lshr_b32" => Some("{0} >> ({1} & 31)"),
            "ashr_i32" => Some("asuint(asint({0}) >> ({1} & 31))"), "and_b32" => Some("{0} & {1}"), "or_b32" => Some("{0} | {1}"),
            "xor_b32" => Some("{0} ^ {1}"), "min_u32" => Some("min({0}, {1})"), "max_u32" => Some("max({0}, {1})"),
            "max_i32" => Some("asuint(max(asint({0}), asint({1})))"), "min_i32" => Some("asuint(min(asint({0}), asint({1})))"),
            _ => None,
        };
        if let Some(t) = t {
            self.sets(dst, &fmt(t, &a))?;
            if ["and", "or", "xor", "lshl", "lshr", "ashr"].contains(&op.split('_').next().unwrap()) {
                let r = self.reg(dst);
                self.line(&format!("scc = {r} != 0 ? 1u : 0u;"));
            }
            return Ok(());
        }
        if op == "bfe_u32" || op == "bfe_i32" {
            if src[1] != 255 && !(128..=192).contains(&src[1]) {
                return Err(bad(i));
            }
            let c = if src[1] == 255 { f.lit.unwrap() } else { src[1] - 128 };
            let (sh, w) = (c & 31, c >> 16 & 127);
            let x = if w + sh < 32 { format!("{} << {}", a[0], 32 - w - sh) } else { a[0].clone() };
            let e = if op == "bfe_u32" { format!("({x}) >> {}", 32 - w) } else { format!("asuint(asint({x}) >> {})", 32 - w) };
            self.sets(dst, &e)?;
            let r = self.reg(dst);
            self.line(&format!("scc = {r} != 0 ? 1u : 0u;"));
            return Ok(());
        }
        Err(bad(i))
    }

    fn ex(&mut self, s: i64) -> R<String> { if s == EXEC { Ok("ex".into()) } else { self.u(s, None) } }

    fn sop64(&mut self, i: &Inst) -> R<()> {
        let (f, op) = (&i.f, i.op.as_str());
        let src = f.src.clone();
        if op == "swappc_b64" {
            return Ok(());
        }
        let d = f.dst.unwrap();
        if op == "mov_b64" || op == "wqm_b64" {
            if src[0] >= 128 && src[0] != 193 {
                let a = self.u(src[0], None)?;
                if d == EXEC {
                    self.mask(EXEC, &a, false);
                    return Ok(());
                }
                self.sets(d, &a)?;
                return self.sets(d + 1, "0u");
            }
            let s = (self.sget(src[0]).cloned(), self.sget(src[0] + 1).cloned());
            if op == "wqm_b64" && d == EXEC && src[0] == EXEC {
                return Ok(());
            }
            if s.0.is_some() || s.1.is_some() {
                for (k, sk) in [s.0, s.1].into_iter().enumerate() {
                    let r = self.reg(src[0] + k as i64);
                    self.sets(d + k as i64, &r)?;
                    if let Some(v) = sk {
                        self.sym.insert(Key::R(d + k as i64), v);
                    }
                }
                return Ok(());
            }
            let t = self.is_true(src[0]);
            if src[0] != EXEC && src[0] != 193 && d != EXEC && src[0] < 104 && !t {
                let hi = self.reg(src[0] + 1);
                let lo = self.reg(src[0]);
                self.sets(d, &lo)?;
                return self.sets(d + 1, &hi);
            }
            let k = self.index[&i.pc] + 1;
            let wqm = k < self.insts.len() && self.insts[k].op == "wqm_b64" && self.insts[k].f.dst == Some(EXEC);
            if self.stage == "PS" && src[0] == EXEC && self.live.is_none() && (i.pc < 12 || wqm) {
                self.live = Some(d);
            }
            let e = if t { ALL.to_string() } else { self.ex(src[0])? };
            self.mask(d, &e, t);
            return Ok(());
        }
        if op.ends_with("saveexec_b64") {
            let (t0, t1) = (self.exec_true, self.is_true(src[0]));
            let old = if t0 { ALL.to_string() } else { "ex".to_string() };
            self.close();
            self.tmp += 1;
            let n = format!("e{}", self.tmp);
            let s = if src[0] != EXEC { self.ex(src[0])? } else { old.clone() };
            let e = match op.split('_').next().unwrap() {
                "and" => format!("{s} & {old}"), "or" => format!("{s} | {old}"), "andn2" => format!("{s} & ~{old}"), "xor" => format!("{s} ^ {old}"),
                _ => return Err(bad(i)),
            };
            self.line(&format!("uint {n} = {e};"));
            self.mask(d, &old, t0);
            self.mask(EXEC, &n, if &op[..2] == "an" { t0 && t1 } else { false });
            self.line("scc = ex != 0 ? 1u : 0u;");
            return Ok(());
        }
        let ops = |o: &str| -> Option<&'static str> {
            Some(match o {
                "and_b64" => "{0} & {1}", "or_b64" => "{0} | {1}", "xor_b64" => "{0} ^ {1}", "andn2_b64" => "{0} & ~{1}",
                "xnor_b64" => "~({0} ^ {1})", "orn2_b64" => "{0} | ~{1}", "nor_b64" => "~({0} | {1})", "nand_b64" => "~({0} & {1})",
                _ => return None,
            })
        };
        if op == "not_b64" {
            let e = self.ex(src[0])?;
            self.mask(d, &format!("~{e}"), false);
        } else if op == "cselect_b64" {
            let (a, b) = (self.ex(src[0])?, self.ex(src[1])?);
            self.mask(d, &format!("(scc != 0 ? {a} : {b})"), false);
            return Ok(());
        } else if let Some(t) = ops(op) {
            let mut ab = Vec::new();
            for &s in &src {
                ab.push(if self.is_true(s) { ALL.to_string() } else { self.ex(s)? });
            }
            let tr = op == "or_b64" && src.iter().any(|&s| self.is_true(s)) || op == "and_b64" && src.iter().all(|&s| self.is_true(s));
            if self.live == Some(d) && (op == "andn2_b64" || op == "and_b64") {
                self.close();
                self.line(&format!("if (({}) == 0) discard;", fmt(t, &ab)));
                self.line("scc = 1u;");
                self.mask(d, ALL, true);
                return Ok(());
            }
            self.mask(d, &fmt(t, &ab), tr);
        } else {
            return Err(bad(i));
        }
        let r = if d == EXEC { "ex".to_string() } else { self.reg(d) };
        self.line(&format!("scc = {r} != 0 ? 1u : 0u;"));
        Ok(())
    }

    fn export(&mut self, i: &Inst) {
        let f = &i.f;
        let t = f.target;
        if t == 9 || f.en == 0 {
            return;
        }
        let mut vals = Vec::new();
        if f.compr != 0 {
            for k in 0..2 {
                let r = 256 + f.src[k];
                match self.pk.get(&r).cloned() {
                    Some(p) => vals.extend([format!("{p}.x"), format!("{p}.y")]),
                    None => {
                        let n = self.reg(r);
                        vals.extend([format!("f16tof32({n})"), format!("f16tof32({n} >> 16)")]);
                    }
                }
            }
        } else {
            for (k, s) in f.src.iter().enumerate() {
                vals.push(if f.en >> k & 1 != 0 { format!("asfloat({})", self.reg(256 + s)) } else { "0".into() });
            }
        }
        self.vec();
        let v = vals.join(", ");
        if t < 8 {
            self.mrt.insert(t, f.en);
            self.line(&format!("O.c{t} = float4({v});"));
        } else if t == 8 {
            self.use_s.insert("depth".into());
            self.line(&format!("O.depth = {};", vals[0]));
        } else if t == 12 {
            self.line(&format!("O.pos = float4({v});"));
        } else if (13..=15).contains(&t) {
            self.misc.insert(t);
            self.line(&format!("O.misc{t} = float4({v});"));
        } else {
            self.params.insert(t - 32);
            self.line(&format!("O.p{} = float4({v});", t - 32));
        }
    }

    fn local(&mut self, i: &Inst) -> R<()> {
        let f = &i.f;
        let two = i.op.split('_').next().unwrap().contains('2');
        let offs: Vec<i64> = if two { vec![f.off0 * 4, f.off1 * 4] } else { vec![f.off0 | f.off1 << 8] };
        let a = self.reg(256 + f.addr);
        let mut where_ = Vec::new();
        if self.stage == "HS" {
            for x in &offs {
                where_.push(format!("lds[({a} + {x}u) >> 2]"));
            }
        } else {
            let base = self.known(256 + f.addr, None).ok_or("dirección local desconocida")?;
            for &x in &offs {
                let at = fdiv(base + x as i128, 4);
                if self.stage == "LS" {
                    self.ring.insert(at as i64);
                    where_.push(format!("O.e{}.{}", fdiv(at, 4), XYZW[fmod(at, 4) as usize]));
                    continue;
                }
                let konst = at >= 0x4000;
                let (cp, at) = (fdiv(at - 0x2000, 0x100), fmod(at, 0x100));
                if !konst && !(0 <= cp && cp < self.sh.cps as i128) {
                    return Err(format!("punto de control {cp} de {}", self.sh.cps));
                }
                if konst { self.ring_pc.insert(at as i64); } else { self.ring.insert(at as i64); }
                let w = if konst { format!("C.c{}", fdiv(at, 4)) } else { format!("P[{cp}].e{}", fdiv(at, 4)) };
                where_.push(format!("{w}.{}", XYZW[fmod(at, 4) as usize]));
            }
        }
        if (i.op == "write_b32" || i.op == "write2_b32") && self.stage != "DS" {
            self.vec();
            for (w, d) in where_.iter().zip([f.data0, f.data1]) {
                let r = self.reg(256 + d);
                self.line(&format!("{w} = {r};"));
            }
        } else if (i.op == "read_b32" || i.op == "read2_b32") && self.stage != "LS" {
            self.vec();
            self.tmp += 1;
            if where_.len() == 2 {
                let l = format!("uint lm{} = {};", self.tmp, where_[1]);
                self.line(&l);
            }
            let dst = f.dst.unwrap();
            self.setv(dst, &where_[0]);
            if where_.len() == 2 {
                self.setv(dst + 1, &format!("lm{}", self.tmp));
            }
        } else {
            return Err(bad(i));
        }
        Ok(())
    }

    fn ds(&mut self, i: &Inst) -> R<()> {
        if ["LS", "HS", "DS"].contains(&self.stage.as_str()) {
            return self.local(i);
        }
        let f = &i.f;
        if (i.op == "append" || i.op == "consume") && self.stage == "CS" && f.gds != 0 {
            let slot = (f.off0 | f.off1 << 8) / 4;
            let e = self.sh.uavs.get(&slot).ok_or_else(|| format!("contador {slot} sin búfer"))?;
            self.uavs.entry(slot).or_insert(("buf".into(), e.1));
            let v = if i.op == "append" { format!("u{slot}.IncrementCounter()") } else { format!("u{slot}.DecrementCounter() + 1u") };
            self.setv(f.dst.unwrap(), &v);
            return Ok(());
        }
        if i.op != "swizzle_b32" || self.stage != "PS" {
            return Err(bad(i));
        }
        let mode = f.off0 | f.off1 << 8;
        let x = format!("asfloat({})", self.reg(256 + f.addr));
        let t = format!("q{}", self.tmp + 1);
        self.tmp += 1;
        self.vec();
        self.use_s.insert("pos".into());
        let fine = [0x80EE, 0x8044, 0x80F5, 0x80A0].contains(&mode);
        let step = match mode {
            0x8000 => "-px.x * {t}.x - px.y * {t}.y", 0x8055 => "(1 - px.x) * {t}.x - px.y * {t}.y",
            0x80AA => "-px.x * {t}.x + (1 - px.y) * {t}.y", 0x80F5 => "(1 - px.x) * {t}.x", 0x80A0 => "-px.x * {t}.x",
            0x80EE => "(1 - px.y) * {t}.y", 0x8044 => "-px.y * {t}.y",
            _ => return Err(bad(i)),
        };
        let g = if fine { "fine" } else { "coarse" };
        self.line(&format!("float2 {t} = float2(ddx_{g}({x}), ddy_{g}({x}));"));
        self.setv(f.dst.unwrap(), &format!("asuint({x} + {})", step.replace("{t}", &t)));
        Ok(())
    }

    fn interp(&mut self, i: &Inst) {
        let f = &i.f;
        if i.op == "interp_p1_f32" {
            return;
        }
        self.attrs.insert(f.attr);
        if i.op == "interp_mov_f32" {
            self.flat.insert(f.attr);
        }
        self.setv(f.dst.unwrap(), &format!("asuint(I.a{}.{})", f.attr, XYZW[f.chan as usize]));
    }

    fn inst(&mut self, i: &Inst) -> R<()> {
        let v = if self.stage == "LS" || self.stage == "DS" { self.fold(i) } else { None };
        self.translate(i)?;
        if let Some(v) = v {
            if self.exec_true || i.enc.starts_with('S') {
                let add = if i.enc.starts_with('V') && i.op != "readfirstlane_b32" { 256 } else { 0 };
                self.num.insert(i.f.dst.unwrap() + add, v);
            }
        }
        Ok(())
    }

    fn translate(&mut self, i: &Inst) -> R<()> {
        match i.enc {
            "VOP1" | "VOP2" | "VOP3" | "VOPC" => self.vop(i),
            "SOP1" | "SOP2" | "SOPC" | "SOPK" => self.sop(i),
            "SMRD" => self.smrd(i),
            "VINTRP" => { self.interp(i); Ok(()) }
            "MIMG" => self.image(i),
            "MTBUF" | "MUBUF" => self.buffer(i),
            "EXP" => { self.export(i); Ok(()) }
            "DS" => self.ds(i),
            "SOPP" => {
                if i.op == "barrier" {
                    self.close();
                    if self.stage == "HS" {
                        if self.indent != 1 || self.barrier.is_some() {
                            return Err("barrera dentro de una rama".into());
                        }
                        self.barrier = Some(self.out.len());
                        return Ok(());
                    }
                    self.line("GroupMemoryBarrierWithGroupSync();");
                } else if i.op == "sendmsg" && self.stage == "GS" {
                    if i.f.imm & 15 == 2 {
                        self.vec();
                        if i.f.imm & 32 != 0 {
                            self.line("emit(S, ev); ev++;");
                        }
                        if i.f.imm & 16 != 0 {
                            self.line("S.RestartStrip();");
                        }
                    }
                } else if !["nop", "waitcnt", "endpgm", "ttracedata"].contains(&i.op.as_str()) {
                    return Err(bad(i));
                }
                Ok(())
            }
            _ => Err(bad(i)),
        }
    }

    // ---- control de flujo ----
    fn target(&self, i: &Inst) -> R<usize> {
        let d = i.f.imm;
        let pc = i.pc + 1 + d - if d & 0x8000 != 0 { 65536 } else { 0 };
        self.index.get(&pc).copied().ok_or_else(|| format!("salto a {pc}, fuera del código"))
    }

    fn cond(&mut self, i: &Inst) -> String {
        match i.op.as_str() {
            "cbranch_vccz" => format!("{} == 0", self.reg(VCC)),
            "cbranch_vccnz" => format!("{} != 0", self.reg(VCC)),
            "cbranch_scc0" => "scc == 0".into(),
            "cbranch_scc1" => "scc != 0".into(),
            "cbranch_execz" => "ex == 0".into(),
            "cbranch_execnz" => "ex != 0".into(),
            o => format!("<{o}>"),
        }
    }

    fn state(&self) -> (bool, HashSet<i64>, HashMap<Key, Sym>) { (self.exec_true, self.true_masks.clone(), self.sym.clone()) }

    fn merge(&mut self, a: (bool, HashSet<i64>, HashMap<Key, Sym>), b: (bool, HashSet<i64>, HashMap<Key, Sym>)) {
        self.exec_true = a.0 && b.0;
        self.true_masks = a.1.intersection(&b.1).copied().collect();
        self.sym = a.2.into_iter().filter(|(r, v)| b.2.get(r) == Some(v)).collect();
    }

    fn region(&mut self, mut k: usize, end: usize, lp: Option<(usize, usize)>, exits: &HashSet<usize>) -> R<()> {
        while k < end {
            let mut back = Vec::new();
            if self.heads.contains(&k) {
                for j in k..end {
                    if self.insts[j].op == "branch" && self.target(&self.insts[j].clone())? == k {
                        back.push(j);
                    }
                }
            }
            if !back.is_empty() && (lp.is_none() || lp.unwrap().0 != k) {
                let last = *back.last().unwrap();
                self.close();
                self.num.clear();
                let written: HashSet<i64> = self.insts[k..last].iter()
                    .filter(|i| i.f.sdst.is_some() || i.enc.starts_with('S'))
                    .filter_map(|i| i.f.sdst.or(i.f.dst)).collect();
                let any_exec = self.insts[k..last].iter().any(|i| i.op.contains("saveexec") || i.op.contains("cmpx"));
                self.exec_true = self.exec_true && !written.contains(&EXEC) && !any_exec;
                self.true_masks.retain(|m| !written.contains(m));
                if self.exec_true {
                    self.line(&format!("ex = {ALL};"));
                }
                self.tmp += 1;
                let t = self.tmp;
                self.line(&format!("[loop] for (uint lp{t} = 0; lp{t} < 65536; lp{t}++) {{"));
                self.indent += 1;
                if !self.exec_true {
                    self.line(&format!("ex = ex != 0 ? {ALL} : 0u;"));
                }
                let mut out = last + 1;
                while out < end && !self.targets.contains(&out) {
                    out += 1;
                }
                self.region(k, last, Some((k, out)), &HashSet::new())?;
                self.close();
                self.indent -= 1;
                self.line("}");
                self.exec_true = false;
                self.true_masks.retain(|m| !written.contains(m));
                k = out;
                continue;
            }
            let i = self.insts[k].clone();
            if i.enc == "SOPP" && i.op.contains("branch") {
                let mut t = self.target(&i)?;
                self.close();
                if let Some(l) = lp {
                    if t == l.1 {
                        if i.op == "branch" {
                            self.line("break;");
                            return Ok(());
                        }
                        let c = self.cond(&i);
                        self.line(&format!("if ({c}) break;"));
                        if i.op == "cbranch_execz" {
                            self.exec_true = true;
                        }
                        k += 1;
                        continue;
                    }
                    if t == l.0 {
                        let s = if i.op == "branch" { "continue;".to_string() } else { format!("if ({}) continue;", self.cond(&i)) };
                        self.line(&s);
                        k += 1;
                        continue;
                    }
                }
                if exits.contains(&t) {
                    t = end;
                }
                if t <= k {
                    return Err("salto atrás suelto".into());
                }
                if i.op == "branch" {
                    if t > end {
                        return Err("salto que cruza bloques".into());
                    }
                    k = t;
                    continue;
                }
                if self.kill_exit(k) {
                    k += 1;
                    continue;
                }
                if t > end {
                    return Err("rama que cruza bloques".into());
                }
                let j = self.insts[t - 1].clone();
                let mut other = t;
                let mut inner: HashSet<usize> = if t == end { exits.clone() } else { HashSet::new() };
                if t - 1 > k && j.op == "branch" && t != end {
                    let tj = self.target(&j)?;
                    let to = if exits.contains(&tj) { end } else { tj };
                    let in_loop = lp.is_some_and(|l| to == l.0 || to == l.1);
                    if t < to && to <= end && !(in_loop && to != end) {
                        other = to;
                        inner = [to, tj].into_iter().collect();
                        if to == end {
                            inner.extend(exits.iter().copied());
                        }
                    }
                }
                let c = self.cond(&i);
                self.line(&format!("{}if (!({c})) {{", if self.stage == "CS" { "[branch] " } else { "" }));
                let (before, num) = (self.state(), self.num.clone());
                self.indent += 1;
                if i.op == "cbranch_execz" {
                    self.exec_true = true;
                }
                self.region(k + 1, if other != t { t - 1 } else { t }, lp, &inner)?;
                self.close();
                self.indent -= 1;
                let after = self.state();
                let num_after = std::mem::replace(&mut self.num, num);
                self.exec_true = before.0;
                self.true_masks = before.1.clone();
                self.sym = before.2.clone();
                if other != t {
                    self.line("} else {");
                    self.indent += 1;
                    let ex2 = if other == end { exits.clone() } else { HashSet::new() };
                    self.region(t, other, lp, &ex2)?;
                    self.close();
                    self.indent -= 1;
                }
                self.line("}");
                let now = self.state();
                self.merge(after, now);
                self.num.retain(|r, v| num_after.get(r) == Some(v));
                self.lit.clear();
                self.pk.clear();
                self.cube.clear();
                k = other;
                continue;
            }
            self.seen.insert(k);
            self.inst(&i)?;
            k += 1;
        }
        Ok(())
    }

    fn lost(&self, insts: &[Inst]) -> R<usize> {
        let (mut todo, mut live) = (vec![0usize], HashSet::new());
        while let Some(k) = todo.pop() {
            if live.contains(&k) || k >= insts.len() {
                continue;
            }
            live.insert(k);
            let i = &insts[k];
            if i.enc == "SOPP" && i.op.contains("branch") {
                todo.push(self.target(i)?);
            }
            if i.op != "branch" && i.op != "endpgm" {
                todo.push(k + 1);
            }
        }
        Ok(live.iter().filter(|k| !self.seen.contains(k) && insts[**k].enc != "SOPP").count())
    }

    fn kill_exit(&self, k: usize) -> bool {
        if self.stage != "PS" || self.live.is_none() || self.insts[k].op != "cbranch_scc0" {
            return false;
        }
        let n = self.insts.len() as i64;
        let mut k = k as i64;
        let at = |k: i64| &self.insts[(k - 1).rem_euclid(n) as usize];
        let mut p = at(k);
        while p.enc == "SOPP" {
            k -= 1;
            p = at(k);
        }
        (p.op == "andn2_b64" || p.op == "and_b64") && p.f.dst == self.live
    }

    // ---- programa ----
    pub fn run(mut self) -> R<String> {
        let original = self.insts.clone();
        for k in 0..self.insts.len().saturating_sub(1) {
            let (a, b) = (self.insts[k].clone(), original[k + 1].clone());
            if a.op == "cbranch_execnz" && b.op == "branch" && a.f.imm < 0x8000 {
                self.insts[k].op = "cbranch_execz".into();
                self.insts[k].f.imm = (b.f.imm + 1) & 0xFFFF;
                self.insts[k + 1].op = "nop".into();
            }
        }
        let mut targets = HashSet::new();
        let mut heads = HashSet::new();
        for (k, i) in self.insts.iter().enumerate() {
            if i.enc == "SOPP" && i.op.contains("branch") {
                targets.insert(self.target(i)?);
            }
            if i.op == "branch" {
                let t = self.target(i)?;
                if t <= k {
                    heads.insert(t);
                }
            }
        }
        self.targets = targets;
        self.heads = heads;
        self.region(0, self.insts.len(), None, &HashSet::new())?;
        self.close();
        let n = self.lost(&original)?;
        if n != 0 {
            return Err(format!("se pierden {n} instrucciones"));
        }
        match self.stage.as_str() {
            "ES" | "LS" => self.wrap_es(),
            "HS" => self.wrap_hs(),
            "DS" => self.wrap_ds(),
            "GS" => self.wrap_gs(),
            "VS" => self.wrap_vs(),
            "PS" => self.wrap_ps(),
            "CS" => self.wrap_cs(),
            s => Err(format!("etapa {s}")),
        }
    }

    fn decls(&self) -> R<Vec<String>> {
        let mut o = Vec::new();
        for (&slot, &size) in &self.cbs {
            if slot == 15 && size == 0 {
                let e = &self.sh.embedded;
                let rows: Vec<String> = e.chunks(4).map(|c| format!("{{{}}}", c.iter().map(|x| format!("{x}u")).collect::<Vec<_>>().join(", "))).collect();
                o.push(format!("static const uint4 icb[{}] = {{ {} }};", e.len() / 4, rows.join(", ")));
            } else {
                if slot > 13 {
                    return Err(format!("constantes en la ranura {slot}"));
                }
                o.push(format!("cbuffer B{slot} : register(b{slot}) {{ uint4 cb{slot}[{size}]; }};"));
            }
        }
        for (prefix, table, rw) in [("t", &self.texs, ""), ("u", &self.uavs, "RW")] {
            for (slot, (kind, what)) in table {
                match kind.as_str() {
                    "buf" => {
                        let n = format!("S{prefix}{slot}");
                        o.push(format!("struct {n} {{ uint d[{}]; }};", 1.max(what.div_euclid(4))));
                        o.push(format!("{rw}StructuredBuffer<{n}> {prefix}{slot} : register({prefix}{slot});"));
                    }
                    "typed" => o.push(format!("Buffer<uint4> {prefix}{slot} : register({prefix}{slot});")),
                    "raw" => o.push(format!("{rw}ByteAddressBuffer {prefix}{slot} : register({prefix}{slot});")),
                    _ => {
                        let name = match what {
                            14 => "RWTexture2D", 15 => "RWTexture3D", 2 => "Texture2D", 3 => "Texture3D", 4 => "TextureCube",
                            6 => "Texture2DArray", 8 => "Texture2DMS", _ => return Err(format!("textura de tipo {what}")),
                        };
                        o.push(format!("{name}<float4> {prefix}{slot} : register({prefix}{slot});"));
                    }
                }
            }
        }
        for n in &self.sizes {
            let slot: i64 = n[1..].parse().unwrap();
            let kind = if n.starts_with('t') { self.texs.get(&slot) } else { self.uavs.get(&slot) }.map(|x| x.0.clone()).unwrap_or_default();
            if kind.is_empty() {
                return Err(format!("tamaño de {n} sin usarlo"));
            }
            let st = if kind == "buf" { ", stride" } else { "" };
            o.push(format!("uint size_{n}() {{ uint n{st}; {n}.GetDimensions(n{st}); return n{}; }}", if kind == "raw" { " >> 2" } else { "" }));
        }
        for slot in self.samplers.keys() {
            if self.use_s.contains(&format!("ss{slot}")) {
                o.push(format!("SamplerState ss{slot} : register(s{slot});"));
            }
            if self.use_s.contains(&format!("sc{slot}")) {
                o.push(format!("SamplerComparisonState sc{slot} : register(s{slot});"));
            }
        }
        Ok(o)
    }

    fn body(&self, init: &[String]) -> Vec<String> {
        let regs: Vec<&String> = self.regs.iter().collect();
        let mut o: Vec<String> = regs.chunks(16).map(|c| format!("  uint {};", c.iter().map(|r| format!("{r} = 0")).collect::<Vec<_>>().join(", "))).collect();
        o.push(format!("  uint ex = {ALL}, scc = 0;"));
        if !self.use_pk.is_empty() {
            o.push(format!("  float2 {};", self.use_pk.iter().map(|p| format!("{p} = 0")).collect::<Vec<_>>().join(", ")));
        }
        if !self.use_cube.is_empty() {
            o.push(format!("  float3 {};", self.use_cube.iter().map(|p| format!("{p} = 0")).collect::<Vec<_>>().join(", ")));
        }
        o.extend(init.iter().filter(|x| !x.is_empty()).cloned());
        o.extend(self.out.iter().cloned());
        o
    }

    fn links(used: &[i64]) -> Vec<i64> {
        let hi: Vec<i64> = used.iter().copied().filter(|&s| s >= 51).collect();
        let lo: Vec<i64> = used.iter().copied().filter(|&s| s < 51).collect();
        let top = if !hi.is_empty() { 26 } else { lo.iter().copied().max().unwrap_or(14) + 1 };
        let mut out: Vec<i64> = (15..top).collect();
        if !hi.is_empty() {
            out.extend(51..hi.iter().max().unwrap() + 1);
        }
        out
    }

    fn vertex_inputs(&self) -> R<(Vec<String>, Vec<String>)> {
        let mut names = HashMap::new();
        for a in self.sh.attrs_in.iter().filter(|a| a.1 == 36) {
            names.insert(a.3, a.clone());
        }
        let (mut ins, mut init) = (Vec::new(), Vec::new());
        for inp in &self.sh.inputs {
            let (sem, vgpr, size) = (inp[0] as i64, inp[1] as i64, inp[2] as i64);
            let (kind, _, index, _, _, name) = names.get(&sem).cloned().ok_or_else(|| format!("entrada {sem} sin nombre"))?;
            ins.push(format!("  {} i{sem} : {name}{index};", if kind >= 12 { "uint4" } else { "float4" }));
            for k in 0..size {
                if self.regs.contains(&format!("v{}", vgpr + k)) {
                    init.push(format!("  v{} = asuint(I.i{sem}.{});", vgpr + k, XYZW[k as usize]));
                }
            }
        }
        for (v, name, sv) in [(0, "vid", "SV_VertexID"), (3, "iid", "SV_InstanceID")] {
            if self.regs.contains(&format!("v{v}")) {
                ins.push(format!("  uint {name} : {sv};"));
                init.insert(0, format!("  v{v} = I.{name};"));
            }
        }
        Ok((ins, init))
    }

    fn wrap_es(&self) -> R<String> {
        let (ins, init) = self.vertex_inputs()?;
        let n = self.ring.iter().max().copied().unwrap_or(0).div_euclid(4) + 1;
        let mut o = self.decls()?;
        o.push("struct In {".into());
        o.extend(ins.iter().cloned());
        o.push("};".into());
        o.push("struct Out {".into());
        o.extend((0..n).map(|k| format!("  nointerpolation uint4 e{k} : E{k};")));
        o.push("};".into());
        o.push(format!("Out main({}) {{", if ins.is_empty() { "" } else { "In I" }));
        o.push("  Out O = (Out)0;".into());
        o.extend(self.body(&init));
        Ok(format!("{PRELUDE}{}\n  return O;\n}}\n", o.join("\n")))
    }

    fn fields(letter: &str, n: i64) -> Vec<String> {
        (0..n).map(|k| format!("  nointerpolation uint4 {letter}{k} : {}{k};", letter.to_uppercase())).collect()
    }

    fn wrap_hs(&mut self) -> R<String> {
        let h = self.sh.hull.clone();
        let (n_in, n_cp, n_pc) = (h.inputs, h.cp_stride.div_euclid(16), h.consts);
        let (edges, insides) = match h.param & 3 { 1 => (3, 1), 2 => (4, 2), p => return Err(format!("dominio {p}")) };
        let tess = self.tess.unwrap();
        let (a, b) = (tess[3].div_euclid(4), tess[5].div_euclid(4));
        let c = b + n_pc * 4;
        let mut o = self.decls()?;
        o.push("struct In {".into());
        o.extend(Self::fields("e", n_in));
        o.push("};".into());
        o.push("struct Cp {".into());
        o.extend(Self::fields("e", if n_cp != 0 { n_cp } else { n_in }));
        o.push("};".into());
        o.push("struct Pc {".into());
        o.extend((0..n_pc).map(|k| format!("  uint4 c{k} : C{k};")));
        o.push(format!("  float edge[{edges}] : SV_TessFactor;"));
        o.push(format!("  float inside{} : SV_InsideTessFactor;", if insides == 2 { "[2]" } else { "" }));
        o.push("};".into());
        o.push(format!("static uint lds[{c}];"));
        o.push("static uint tf[8];".into());
        let put = |at: i64, v: String| format!("  lds[{at}] = {v}.x; lds[{}] = {v}.y; lds[{}] = {v}.z; lds[{}] = {v}.w;", at + 1, at + 2, at + 3);
        let get = |at: i64| format!("uint4(lds[{at}], lds[{}], lds[{}], lds[{}])", at + 1, at + 2, at + 3);
        let mut load = Vec::new();
        for v in 0..h.cps_in {
            for k in 0..n_in {
                load.push(put((v * n_in + k) * 4, format!("I[{v}].e{k}")));
            }
        }
        let patch = format!("InputPatch<In, {}> I", h.cps_in);
        o.push(format!("Pc constants({patch}, const OutputPatch<Cp, {}> P) {{", h.cps_out));
        o.push("  Pc C;".into());
        o.extend(load.iter().cloned());
        for v in 0..h.cps_out {
            for k in 0..n_cp {
                o.push(put(a + (v * n_cp + k) * 4, format!("P[{v}].e{k}")));
            }
        }
        o.extend((0..n_pc * 4).map(|k| format!("  lds[{}] = 0;", b + k)));
        o.extend((0..8).map(|k| format!("  tf[{k}] = 0;")));
        o.extend(self.body(&[]));
        o.extend((0..n_pc).map(|k| format!("  C.c{k} = {};", get(b + k * 4))));
        o.extend((0..edges).map(|k| format!("  C.edge[{k}] = asfloat(tf[{k}]);")));
        o.extend((0..insides).map(|k| format!("  C.inside{} = asfloat(tf[{}]);", if insides == 2 { format!("[{k}]") } else { String::new() }, edges + k)));
        o.push("  return C;".into());
        o.push("}".into());
        let part = match h.param >> 2 & 7 { 0 => "integer", 1 => "pow2", 2 => "fractional_odd", 3 => "fractional_even", p => return Err(format!("partición {p}")) };
        let topo = match h.param >> 5 & 7 { 1 => "line", 2 => "triangle_cw", 3 => "triangle_ccw", p => return Err(format!("topología {p}")) };
        o.push(format!("[domain(\"{}\")] [partitioning(\"{part}\")] [outputtopology(\"{topo}\")]", if edges == 3 { "tri" } else { "quad" }));
        o.push(format!("[outputcontrolpoints({})] [patchconstantfunc(\"constants\")] [maxtessfactor({:.1})]", h.cps_out, h.max as f64));
        o.push(format!("Cp main({patch}, uint cp : SV_OutputControlPointID) {{"));
        o.push("  Cp O;".into());
        if n_cp != 0 {
            let full = self.out.clone();
            self.out.truncate(self.barrier.unwrap_or(self.out.len()).min(self.out.len()));
            o.extend(load.iter().cloned());
            o.extend((a..b).map(|k| format!("  lds[{k}] = 0;")));
            o.extend(self.body(&["  v1 = cp << 8;".to_string()]));
            o.push(format!("  uint at = {a} + cp * {};", n_cp * 4));
            o.extend((0..n_cp).map(|k| format!("  O.e{k} = uint4(lds[at + {}], lds[at + {}], lds[at + {}], lds[at + {}]);", k * 4, k * 4 + 1, k * 4 + 2, k * 4 + 3)));
            self.out = full;
        } else {
            o.extend((0..n_in).map(|k| format!("  O.e{k} = I[cp].e{k};")));
        }
        Ok(format!("{PRELUDE}{}\n  return O;\n}}\n", o.join("\n")))
    }

    fn wrap_ds(&self) -> R<String> {
        let quad = self.sh.quad;
        let n = self.ring.iter().max().copied().unwrap_or(0).div_euclid(4) + 1;
        let m = self.ring_pc.iter().max().copied().unwrap_or(-1).div_euclid(4) + 1;
        let (fields, tail, extra) = self.outputs();
        let mut o = self.decls()?;
        o.push("struct Cp {".into());
        o.extend(Self::fields("e", n));
        o.push("};".into());
        o.push("struct Pc {".into());
        o.extend((0..m).map(|k| format!("  uint4 c{k} : C{k};")));
        o.push(format!("  float edge[{}] : SV_TessFactor;", if quad { 4 } else { 3 }));
        o.push(format!("  float inside{} : SV_InsideTessFactor;", if quad { "[2]" } else { "" }));
        o.push("};".into());
        o.push("struct Out {".into());
        o.extend(fields);
        o.push("};".into());
        o.push(format!("[domain(\"{}\")]", if quad { "quad" } else { "tri" }));
        o.push(format!("Out main(Pc C, float{} uv : SV_DomainLocation, const OutputPatch<Cp, {}> P) {{", if quad { 2 } else { 3 }, self.sh.cps));
        o.push("  Out O = (Out)0;".into());
        o.extend(self.misc.iter().map(|m| format!("  float4 misc{m} = 0;")));
        let init: Vec<String> = ["x", "y"].iter().enumerate().filter(|(k, _)| self.regs.contains(&format!("v{k}"))).map(|(k, c)| format!("  v{k} = asuint(uv.{c});")).collect();
        let mut text = self.body(&init).join("\n").replace("O.misc", "misc");
        for p in &extra {
            text = text.replace(&format!("O.p{p} = "), &format!("q{p} = "));
        }
        if !extra.is_empty() {
            o.push(format!("  float4 {};", extra.iter().map(|p| format!("q{p} = 0")).collect::<Vec<_>>().join(", ")));
        }
        o.push(text);
        o.extend(tail);
        Ok(format!("{PRELUDE}{}\n  return O;\n}}\n", o.join("\n")))
    }

    fn wrap_gs(&self) -> R<String> {
        let sh = self.sh;
        let copy_sh = sh.copy.as_ref().ok_or("GS sin copia")?;
        let mut copy = Tr::new(copy_sh)?;
        copy.region(0, copy.insts.len(), None, &HashSet::new())?;
        copy.close();
        let prim = match self.reads.iter().max().map(|m| m + 1).unwrap_or(0) {
            1 => "point", 2 => "line", 3 => "triangle", 4 => "lineadj", 6 => "triangleadj",
            _ => return Err(format!("geometría con entradas {:?}", self.reads.iter().collect::<Vec<_>>())),
        };
        let n = self.ring.iter().max().copied().ok_or("anillo vacío")?.div_euclid(4) + 1;
        let mut o = self.decls()?;
        o.push("struct In {".into());
        o.extend((0..n).map(|k| format!("  nointerpolation uint4 e{k} : E{k};")));
        o.push("};".into());
        let (fields, tail, extra) = copy.outputs();
        o.push("struct Out {".into());
        o.extend(fields.iter().cloned());
        if copy.misc.contains(&13) {
            o.push("  uint layer : SV_RenderTargetArrayIndex;".into());
        }
        for (k, (b, w, n)) in copy.so.iter().enumerate() {
            o.push(format!("  uint{} so{k} : SO{}{w};", if *n > 1 { n.to_string() } else { String::new() }, ["A", "B", "C", "D"][*b as usize]));
        }
        o.push("};".into());
        let size: i64 = fields.iter().map(|x| if x.contains("float4") { 4 } else { 1 }).sum::<i64>() + 1;
        let pid = self.regs.contains("v2");
        let mut body = self.body(&if pid { vec!["  v2 = pid;".to_string()] } else { vec![] });
        let mut count = sh.max_out;
        let mut split = String::new();
        if size * count > 1024 {
            if self.insts.iter().any(|i| i.op.contains("branch")) {
                return Err("geometría grande con saltos".into());
            }
            let (mut strips, mut longest, mut now) = (0i64, 0i64, 0i64);
            for x in body.iter_mut() {
                if x.trim() == "emit(S, ev); ev++;" {
                    *x = format!("  if (inst == {strips}) emit(S, ev); ev++;");
                    now += 1;
                    longest = longest.max(now);
                } else if x.trim() == "S.RestartStrip();" {
                    *x = String::new();
                    strips += 1;
                    now = 0;
                }
            }
            count = longest;
            split = format!("[instance({})] ", strips + (now > 0) as i64);
        }
        let stream = format!("{}<Out>", match sh.regs[3] { 0 => "PointStream", 1 => "LineStream", 2 => "TriangleStream", r => return Err(format!("salida de geometría {r}")) });
        let gmax = copy.ring.iter().max().copied().ok_or("copia sin anillo")?;
        o.push(format!("static uint G[{}];", (gmax + 1) * sh.max_out));
        o.push(format!("void emit(inout {stream} S, uint n) {{"));
        o.push("  Out O = (Out)0;".into());
        let mut text = copy.body(&[]).join("\n");
        for p in &extra {
            text = text.replace(&format!("O.p{p} = "), &format!("q{p} = "));
        }
        if !extra.is_empty() {
            o.push(format!("  float4 {};", extra.iter().map(|p| format!("q{p} = 0")).collect::<Vec<_>>().join(", ")));
        }
        o.extend(copy.misc.iter().map(|m| format!("  float4 misc{m} = 0;")));
        o.push(text.replace("O.misc", "misc"));
        o.extend(tail);
        if copy.misc.contains(&13) {
            o.push("  O.layer = asuint(misc13.z) & 0x1fff;".into());
        }
        o.push("  S.Append(O);".into());
        o.push("}".into());
        let rmax = self.reads.iter().max().unwrap() + 1;
        let args = format!("{prim} In I[{rmax}], {}{}inout {stream} S", if pid { "uint pid : SV_PrimitiveID, " } else { "" }, if split.is_empty() { "" } else { "uint inst : SV_GSInstanceID, " });
        o.push(format!("{split}[maxvertexcount({count})]"));
        o.push(format!("void main({args}) {{"));
        o.push("  uint ev = 0;".into());
        o.extend(body);
        Ok(format!("{PRELUDE}{}\n}}\n", o.join("\n")))
    }

    fn wrap_vs(&self) -> R<String> {
        let (ins, init) = self.vertex_inputs()?;
        let (fields, tail, extra) = self.outputs();
        let mut o = self.decls()?;
        o.push("struct In {".into());
        o.extend(ins.iter().cloned());
        o.push("};".into());
        o.push("struct Out {".into());
        o.extend(fields);
        o.push("};".into());
        o.push(format!("Out main({}) {{", if ins.is_empty() { "" } else { "In I" }));
        o.push("  Out O = (Out)0;".into());
        o.extend(self.misc.iter().map(|m| format!("  float4 misc{m} = 0;")));
        let mut text = self.body(&init).join("\n").replace("O.misc", "misc");
        for p in &extra {
            text = text.replace(&format!("O.p{p} = "), &format!("q{p} = "));
        }
        if !extra.is_empty() {
            o.push(format!("  float4 {};", extra.iter().map(|p| format!("q{p} = 0")).collect::<Vec<_>>().join(", ")));
        }
        Ok(format!("{PRELUDE}{}\n{text}\n{}\n  return O;\n}}\n", o.join("\n"), tail.join("\n")))
    }

    /// (campos, asignaciones finales, exportaciones que van a una variable)
    fn outputs(&self) -> (Vec<String>, Vec<String>, Vec<i64>) {
        // dict de Python: orden de la primera aparición, valor de la última
        let mut sems: Vec<(i64, i64)> = Vec::new();
        for &e in &self.sh.exports {
            let (s, p) = (e & 0xFF, e >> 8 & 31);
            match sems.iter_mut().find(|x| x.0 == s) {
                Some(x) => x.1 = p,
                None => sems.push((s, p)),
            }
        }
        let mut o = vec!["  precise float4 pos : SV_Position;".to_string()];
        let used: Vec<i64> = sems.iter().map(|x| x.0).filter(|&s| s < 49 || self.stage == "VS").collect();
        let links = Self::links(&used);
        sems.retain(|x| links.contains(&x.0));
        let count = |p: i64| sems.iter().filter(|x| x.1 == p).count();
        for s in &links {
            match sems.iter().find(|x| x.0 == *s) {
                Some(&(_, p)) if count(p) == 1 => o.push(format!("  float4 p{p} : L{s};")),
                _ => o.push(format!("  float4 x{s} : L{s};")),
            }
        }
        let have: BTreeSet<i64> = sems.iter().filter(|x| count(x.1) == 1).map(|x| x.1).collect();
        let mut tail: Vec<String> = sems.iter().filter(|x| !have.contains(&x.1)).map(|x| format!("  O.x{} = q{};", x.0, x.1)).collect();
        let mut extra: BTreeSet<i64> = sems.iter().filter(|x| !have.contains(&x.1)).map(|x| x.1).collect();
        extra.extend(self.params.iter().filter(|p| !have.contains(p)));
        if let Some((c0, c1)) = self.sh.clip {
            if self.misc.contains(&c0) {
                o.push(if c1 > 3 { "  float4 clip : SV_ClipDistance0;".to_string() } else { format!("  float{c1} clip : SV_ClipDistance0;") });
                tail.push(format!("  O.clip = misc{c0}.{};", &"xyzw"[..c1 as usize]));
            }
        }
        (o, tail, extra.into_iter().collect())
    }

    fn wrap_ps(&self) -> R<String> {
        let mut sems: Vec<(i64, Vec<i64>)> = Vec::new();
        for (k, &e) in self.sh.ps_inputs.iter().enumerate() {
            let s = e & 0xFF;
            match sems.iter_mut().find(|x| x.0 == s) {
                Some(x) => x.1.push(k as i64),
                None => sems.push((s, vec![k as i64])),
            }
        }
        let mut ins = vec!["  float4 pos : SV_Position;".to_string()];
        let keys: Vec<i64> = sems.iter().map(|x| x.0).collect();
        for s in Self::links(&keys) {
            let flat = sems.iter().find(|x| x.0 == s).is_some_and(|x| x.1.iter().any(|k| self.flat.contains(k)));
            ins.push(format!("  {}float4 l{s} : L{s};", if flat { "nointerpolation " } else { "" }));
        }
        let ena = self.sh.regs[4] as i64;
        let (mut r, mut init) = (0i64, Vec::new());
        for (bit, n) in [(0, 2), (1, 2), (2, 2), (3, 3), (4, 2), (5, 2), (6, 2), (7, 1)] {
            r += if ena >> bit & 1 != 0 { n } else { 0 };
        }
        for (bit, e) in [(8, Some("asuint(I.pos.x)")), (9, Some("asuint(I.pos.y)")), (10, Some("asuint(I.pos.z)")), (11, Some("asuint(I.pos.w)")),
            (12, Some("I.face ? 0xffffffffu : 0u")), (13, None), (14, None), (15, None)] {
            if ena >> bit & 1 != 0 {
                let e = e.ok_or_else(|| format!("entrada de píxel {bit}"))?;
                if bit == 12 {
                    ins.push("  bool face : SV_IsFrontFace;".into());
                }
                if self.regs.contains(&format!("v{r}")) {
                    init.push(format!("  v{r} = {e};"));
                }
                r += 1;
            }
        }
        let mut out: Vec<String> = self.mrt.keys().map(|t| format!("  float4 c{t} : SV_Target{t};")).collect();
        if self.use_s.contains("depth") {
            out.push("  float depth : SV_Depth;".into());
        }
        if self.use_s.contains("pos") {
            init.push("  float2 px = float2((uint2)I.pos.xy & 1);".into());
        }
        let mut o = self.decls()?;
        o.push("struct In {".into());
        o.extend(ins);
        o.push("};".into());
        let early = if self.sh.regs[8] >> 12 & 1 != 0 { "[earlydepthstencil] " } else { "" };
        let mut text = self.body(&init).join("\n");
        for (s, ks) in &sems {
            for k in ks {
                text = text.replace(&format!("I.a{k}."), &format!("I.l{s}."));
            }
        }
        if !out.is_empty() {
            o.push("struct Out {".into());
            o.extend(out);
            o.push("};".into());
            o.push(format!("{early}Out main(In I) {{"));
            o.push("  Out O = (Out)0;".into());
            return Ok(format!("{PRELUDE}{}\n{text}\n  return O;\n}}\n", o.join("\n")));
        }
        Ok(format!("{PRELUDE}{}\n{early}void main(In I) {{\n{text}\n}}\n", o.join("\n")))
    }

    fn wrap_cs(&self) -> R<String> {
        let rsrc2 = self.sh.regs[1] as i64;
        let (x, y, z) = (self.sh.regs[2], self.sh.regs[3], self.sh.regs[4]);
        let (mut r, mut init) = (rsrc2 >> 1 & 31, Vec::new());
        for (bit, c) in [(7, "x"), (8, "y"), (9, "z")] {
            if rsrc2 >> bit & 1 != 0 {
                if self.regs.contains(&format!("s{r}")) {
                    init.push(format!("  s{r} = gid.{c};"));
                }
                r += 1;
            }
        }
        for (k, c) in ["x", "y", "z"].iter().enumerate() {
            if self.regs.contains(&format!("v{k}")) {
                init.push(format!("  v{k} = tid.{c};"));
            }
        }
        Ok(format!("{PRELUDE}{}\n[numthreads({x}, {}, {})]\nvoid main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {{\n{}\n}}\n",
            self.decls()?.join("\n"), 1.max(y), 1.max(z), self.body(&init).join("\n")))
    }
}

/// Un shader del juego -> (clave, perfil, HLSL), o por qué no se puede traducir.
pub fn translate(data: &[u8]) -> R<(String, &'static str, String)> {
    let sh = Shader::parse(data)?;
    let p = profile(&sh.stage).ok_or_else(|| format!("etapa {}", sh.stage))?;
    let text = Tr::new(&sh)?.run()?;
    Ok((sh.key, p, text))
}

#[cfg(test)]
mod tests {
    use super::py_repr;
    #[test]
    fn repr_like_python() {
        for (v, want) in [(20.0000152587890625, "20.000015258789062"), (0.5, "0.5"), (1.0, "1.0"), (-2.0, "-2.0"), (100.0, "100.0"),
            (0.1f32 as f64, "0.10000000149011612"), (1e16, "1e+16"), (1.5e-5, "1.5e-05"), (1e-4, "0.0001"), (123456789.0, "123456789.0"),
            (3.4028234663852886e38, "3.4028234663852886e+38"), (1.1754943508222875e-38, "1.1754943508222875e-38"), (5.9604644775390625e-08, "5.960464477539063e-08")] {
            assert_eq!(py_repr(v), want, "{v}");
        }
    }
}
