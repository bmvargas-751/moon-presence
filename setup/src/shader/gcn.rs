//! Decodificador de GCN 2 (Sea Islands), la ISA pública de AMD: lo mismo que tools/shaders/gcn.py.

use std::collections::HashMap;
use std::sync::OnceLock;

const SOP2: &str = "add_u32 sub_u32 add_i32 sub_i32 addc_u32 subb_u32 min_i32 min_u32 max_i32 max_u32 cselect_b32 cselect_b64 - -
and_b32 and_b64 or_b32 or_b64 xor_b32 xor_b64 andn2_b32 andn2_b64 orn2_b32 orn2_b64 nand_b32 nand_b64 nor_b32 nor_b64
xnor_b32 xnor_b64 lshl_b32 lshl_b64 lshr_b32 lshr_b64 ashr_i32 ashr_i64 bfm_b32 bfm_b64 mul_i32 bfe_u32 bfe_i32 bfe_u64
bfe_i64 cbranch_g_fork absdiff_i32";
const SOPK: &str = "movk_i32 - cmovk_i32 cmpk_eq_i32 cmpk_lg_i32 cmpk_gt_i32 cmpk_ge_i32 cmpk_lt_i32 cmpk_le_i32 cmpk_eq_u32
cmpk_lg_u32 cmpk_gt_u32 cmpk_ge_u32 cmpk_lt_u32 cmpk_le_u32 addk_i32 mulk_i32 cbranch_i_fork getreg_b32 setreg_b32 -
setreg_imm32_b32";
const SOP1: &str = "- - - mov_b32 mov_b64 cmov_b32 cmov_b64 not_b32 not_b64 wqm_b32 wqm_b64 brev_b32 brev_b64 bcnt0_i32_b32
bcnt0_i32_b64 bcnt1_i32_b32 bcnt1_i32_b64 ff0_i32_b32 ff0_i32_b64 ff1_i32_b32 ff1_i32_b64 flbit_i32_b32 flbit_i32_b64
flbit_i32 flbit_i32_i64 sext_i32_i8 sext_i32_i16 bitset0_b32 bitset0_b64 bitset1_b32 bitset1_b64 getpc_b64 setpc_b64
swappc_b64 rfe_b64 - and_saveexec_b64 or_saveexec_b64 xor_saveexec_b64 andn2_saveexec_b64 orn2_saveexec_b64
nand_saveexec_b64 nor_saveexec_b64 xnor_saveexec_b64 quadmask_b32 quadmask_b64 movrels_b32 movrels_b64 movreld_b32
movreld_b64 cbranch_join - abs_i32 mov_fed_b32";
const SOPC: &str = "cmp_eq_i32 cmp_lg_i32 cmp_gt_i32 cmp_ge_i32 cmp_lt_i32 cmp_le_i32 cmp_eq_u32 cmp_lg_u32 cmp_gt_u32 cmp_ge_u32
cmp_lt_u32 cmp_le_u32 bitcmp0_b32 bitcmp1_b32 bitcmp0_b64 bitcmp1_b64 setvskip";
const SOPP: &str = "nop endpgm branch - cbranch_scc0 cbranch_scc1 cbranch_vccz cbranch_vccnz cbranch_execz cbranch_execnz barrier -
waitcnt sethalt sleep setprio sendmsg sendmsghalt trap icache_inval incperflevel decperflevel ttracedata cbranch_cdbgsys
cbranch_cdbguser cbranch_cdbgsys_or_user cbranch_cdbgsys_and_user";
const VOP2: &str = "cndmask_b32 readlane_b32 writelane_b32 add_f32 sub_f32 subrev_f32 mac_legacy_f32 mul_legacy_f32 mul_f32
mul_i32_i24 mul_hi_i32_i24 mul_u32_u24 mul_hi_u32_u24 min_legacy_f32 max_legacy_f32 min_f32 max_f32 min_i32 max_i32
min_u32 max_u32 lshr_b32 lshrrev_b32 ashr_i32 ashrrev_i32 lshl_b32 lshlrev_b32 and_b32 or_b32 xor_b32 bfm_b32 mac_f32
madmk_f32 madak_f32 bcnt_u32_b32 mbcnt_lo_u32_b32 mbcnt_hi_u32_b32 add_i32 sub_i32 subrev_i32 addc_u32 subb_u32
subbrev_u32 ldexp_f32 cvt_pkaccum_u8_f32 cvt_pknorm_i16_f32 cvt_pknorm_u16_f32 cvt_pkrtz_f16_f32 cvt_pk_u16_u32
cvt_pk_i16_i32";
pub const VOP1: &str = "nop mov_b32 readfirstlane_b32 cvt_i32_f64 cvt_f64_i32 cvt_f32_i32 cvt_f32_u32 cvt_u32_f32 cvt_i32_f32 mov_fed_b32
cvt_f16_f32 cvt_f32_f16 cvt_rpi_i32_f32 cvt_flr_i32_f32 cvt_off_f32_i4 cvt_f32_f64 cvt_f64_f32 cvt_f32_ubyte0
cvt_f32_ubyte1 cvt_f32_ubyte2 cvt_f32_ubyte3 cvt_u32_f64 cvt_f64_u32 trunc_f64 ceil_f64 rndne_f64 floor_f64 - - - - -
fract_f32 trunc_f32 ceil_f32 rndne_f32 floor_f32 exp_f32 log_clamp_f32 log_f32 rcp_clamp_f32 rcp_legacy_f32 rcp_f32
rcp_iflag_f32 rsq_clamp_f32 rsq_legacy_f32 rsq_f32 rcp_f64 rcp_clamp_f64 rsq_f64 rsq_clamp_f64 sqrt_f32 sqrt_f64 sin_f32
cos_f32 not_b32 bfrev_b32 ffbh_u32 ffbl_b32 ffbh_i32 frexp_exp_i32_f64 frexp_mant_f64 fract_f64 frexp_exp_i32_f32
frexp_mant_f32 clrexcp movreld_b32 movrels_b32 movrelsd_b32 log_legacy_f32 exp_legacy_f32";
const VOP3: &str = "mad_legacy_f32 mad_f32 mad_i32_i24 mad_u32_u24 cubeid_f32 cubesc_f32 cubetc_f32
cubema_f32 bfe_u32 bfe_i32 bfi_b32 fma_f32 fma_f64 lerp_u8 alignbit_b32 alignbyte_b32 mullit_f32 min3_f32 min3_i32
min3_u32 max3_f32 max3_i32 max3_u32 med3_f32 med3_i32 med3_u32 sad_u8 sad_hi_u8 sad_u16 sad_u32 cvt_pk_u8_f32
div_fixup_f32 div_fixup_f64 lshl_b64 lshr_b64 ashr_i64 add_f64 mul_f64 min_f64 max_f64 ldexp_f64 mul_lo_u32 mul_hi_u32
mul_lo_i32 mul_hi_i32 div_scale_f32 div_scale_f64 div_fmas_f32 div_fmas_f64 msad_u8 qsad_u8 mqsad_u8 trig_preop_f64
mqsad_u32_u8 mad_u64_u32 mad_i64_i32";

struct Tables {
    sop2: Vec<&'static str>, sopk: Vec<&'static str>, sop1: Vec<&'static str>, sopc: Vec<&'static str>, sopp: Vec<&'static str>,
    vop2: Vec<&'static str>, vop1: Vec<&'static str>,
    vop3: HashMap<u32, &'static str>, vopc: HashMap<u32, String>, smrd: HashMap<u32, &'static str>,
    mubuf: HashMap<u32, String>, mimg: HashMap<u32, String>, ds: HashMap<u32, &'static str>,
}

fn tables() -> &'static Tables {
    static T: OnceLock<Tables> = OnceLock::new();
    T.get_or_init(|| {
        let w = |s: &'static str| s.split_whitespace().collect::<Vec<_>>();
        let mut vopc = HashMap::new();
        let fset: Vec<&str> = "f lt eq le gt lg ge o u nge nlg ngt nle neq nlt tru".split(' ').collect();
        let iset: Vec<&str> = "f lt eq le gt lg ge t".split(' ').collect();
        for (base, set, t) in [(0x00, &fset, "f32"), (0x20, &fset, "f64"), (0x40, &fset, "sf32"), (0x80, &iset, "i32"), (0xA0, &iset, "i64"), (0xC0, &iset, "u32"), (0xE0, &iset, "u64")] {
            for (i, n) in set.iter().enumerate() {
                vopc.insert(base + i as u32, format!("cmp_{n}_{t}"));
                vopc.insert(base + i as u32 + 0x10, format!("cmpx_{n}_{t}"));
            }
        }
        vopc.insert(0x88, "cmp_class_f32".into());
        vopc.insert(0x98, "cmpx_class_f32".into());
        let mut mubuf: HashMap<u32, String> = [(0, "load_format_x"), (1, "load_format_xy"), (2, "load_format_xyz"), (3, "load_format_xyzw"), (4, "store_format_x"),
            (5, "store_format_xy"), (6, "store_format_xyz"), (7, "store_format_xyzw"), (8, "load_ubyte"), (9, "load_sbyte"),
            (10, "load_ushort"), (11, "load_sshort"), (12, "load_dword"), (13, "load_dwordx2"), (14, "load_dwordx4"),
            (15, "load_dwordx3"), (24, "store_byte"), (26, "store_short"), (28, "store_dword"), (29, "store_dwordx2"),
            (30, "store_dwordx4"), (31, "store_dwordx3")].into_iter().map(|(k, v)| (k, v.to_string())).collect();
        for (i, n) in "swap cmpswap add sub rsub smin umin smax umax and or xor inc dec fcmpswap fmin fmax".split(' ').enumerate() {
            mubuf.insert(48 + i as u32, format!("atomic_{n}"));
        }
        let mut mimg: HashMap<u32, String> = [(0, "load"), (1, "load_mip"), (2, "load_pck"), (3, "load_pck_sgn"), (4, "load_mip_pck"), (5, "load_mip_pck_sgn"), (8, "store"),
            (9, "store_mip"), (10, "store_pck"), (11, "store_mip_pck"), (14, "get_resinfo"), (96, "get_lod")].into_iter().map(|(k, v)| (k, v.to_string())).collect();
        for (i, n) in "swap cmpswap add sub rsub smin umin smax umax and or xor inc dec".split(' ').enumerate() {
            mimg.insert(15 + i as u32, format!("atomic_{n}"));
        }
        for (i, n) in ["", "_cl", "_d", "_d_cl", "_l", "_b", "_b_cl", "_lz"].iter().enumerate() {
            let i = i as u32;
            mimg.insert(32 + i, format!("sample{n}"));
            mimg.insert(40 + i, format!("sample_c{n}"));
            mimg.insert(48 + i, format!("sample{n}_o"));
            mimg.insert(56 + i, format!("sample_c{n}_o"));
        }
        for (i, n) in [(0, ""), (1, "_cl"), (4, "_l"), (5, "_b"), (6, "_b_cl"), (7, "_lz")] {
            mimg.insert(64 + i, format!("gather4{n}"));
            mimg.insert(72 + i, format!("gather4_c{n}"));
            mimg.insert(80 + i, format!("gather4{n}_o"));
            mimg.insert(88 + i, format!("gather4_c{n}_o"));
        }
        for (i, n) in ["_cd", "_cd_cl"].iter().enumerate() {
            mimg.insert(104 + i as u32, format!("sample{n}"));
            mimg.insert(106 + i as u32, format!("sample_c{n}"));
        }
        Tables {
            sop2: w(SOP2), sopk: w(SOPK), sop1: w(SOP1), sopc: w(SOPC), sopp: w(SOPP), vop2: w(VOP2), vop1: w(VOP1),
            vop3: w(VOP3).into_iter().enumerate().map(|(i, n)| (0x140 + i as u32, n)).collect(),
            vopc,
            smrd: [(0, "load_dword"), (1, "load_dwordx2"), (2, "load_dwordx4"), (3, "load_dwordx8"), (4, "load_dwordx16"),
                (8, "buffer_load_dword"), (9, "buffer_load_dwordx2"), (10, "buffer_load_dwordx4"), (11, "buffer_load_dwordx8"),
                (12, "buffer_load_dwordx16"), (29, "dcache_inv_vol"), (30, "memtime"), (31, "dcache_inv")].into_iter().collect(),
            mubuf, mimg,
            ds: [(0, "add_u32"), (1, "sub_u32"), (5, "min_i32"), (6, "max_i32"), (7, "min_u32"), (8, "max_u32"), (9, "and_b32"), (10, "or_b32"),
                (13, "write_b32"), (14, "write2_b32"), (15, "write2st64_b32"), (32, "add_rtn_u32"), (53, "swizzle_b32"), (54, "read_b32"), (55, "read2_b32"),
                (56, "read2st64_b32"), (61, "consume"), (62, "append"), (63, "ordered_count")].into_iter().collect(),
        }
    })
}

/// ¿Es una instrucción VOP1? (para «op in gcn.VOP1»)
pub fn is_vop1(op: &str) -> bool { tables().vop1.contains(&op) }

fn list(t: &[&str], op: u32) -> String {
    match t.get(op as usize) {
        Some(n) if *n != "-" => n.to_string(),
        _ => format!("?{op:#x}"),
    }
}
fn map<S: AsRef<str>>(t: &HashMap<u32, S>, op: u32) -> String {
    t.get(&op).map(|s| s.as_ref().to_string()).unwrap_or_else(|| format!("?{op:#x}"))
}

/// Campos de una instrucción. Los que pueden faltar van en Option, como en el dict de Python.
#[derive(Clone, Debug, Default)]
pub struct F {
    pub dst: Option<i64>, pub sdst: Option<i64>, pub lit: Option<i64>, pub k: Option<i64>,
    pub src: Vec<i64>,
    pub imm: i64, pub base: i64, pub off: i64, pub omod: i64, pub neg: i64, pub abs: i64, pub clamp: i64,
    pub attr: i64, pub chan: i64, pub vsrc: i64,
    pub off0: i64, pub off1: i64, pub gds: i64, pub addr: i64, pub data0: i64, pub data1: i64,
    pub offen: i64, pub idxen: i64, pub glc: i64, pub vaddr: i64, pub vdata: i64, pub srsrc: i64, pub slc: i64, pub tfe: i64, pub soff: i64,
    pub lds: i64, pub dfmt: i64, pub nfmt: i64,
    pub dmask: i64, pub unorm: i64, pub da: i64, pub r128: i64, pub lwe: i64, pub ssamp: i64,
    pub en: i64, pub target: i64, pub compr: i64, pub done: i64, pub vm: i64,
}

#[derive(Clone, Debug)]
pub struct Inst { pub pc: i64, pub enc: &'static str, pub op: String, pub f: F, pub size: i64 }

pub fn decode(words: &[u32]) -> Vec<Inst> {
    let t = tables();
    let (mut pc, mut out) = (0usize, Vec::new());
    while pc < words.len() {
        let w = words[pc];
        let w1 = if pc + 1 < words.len() { words[pc + 1] } else { 0 };
        let (mut size, mut f) = (1i64, F::default());
        let (enc, op): (&'static str, String);
        let g = |x: u32| x as i64;
        if w >> 31 == 0 {
            if w >> 25 == 0x3F {
                enc = "VOP1";
                op = list(&t.vop1, w >> 9 & 0xFF);
                f.dst = Some(g(w >> 17 & 0xFF));
                f.src = vec![g(w & 0x1FF)];
            } else if w >> 25 == 0x3E {
                enc = "VOPC";
                op = map(&t.vopc, w >> 17 & 0xFF);
                f.sdst = Some(106);
                f.src = vec![g(w & 0x1FF), 256 + g(w >> 9 & 0xFF)];
            } else {
                enc = "VOP2";
                op = list(&t.vop2, w >> 25 & 0x3F);
                let s1 = g(w >> 9 & 0xFF);
                f.dst = Some(g(w >> 17 & 0xFF));
                f.src = vec![g(w & 0x1FF), if op == "readlane_b32" || op == "writelane_b32" { s1 } else { 256 + s1 }];
                if op == "madmk_f32" || op == "madak_f32" {
                    size = 2;
                    f.k = Some(g(w1));
                }
            }
            if f.src[0] == 255 {
                size = 2;
                f.lit = Some(g(w1));
            }
        } else if w >> 30 == 2 {
            if w >> 23 == 0x17D {
                enc = "SOP1";
                op = list(&t.sop1, w >> 8 & 0xFF);
                f.dst = Some(g(w >> 16 & 0x7F));
                f.src = vec![g(w & 0xFF)];
            } else if w >> 23 == 0x17E {
                enc = "SOPC";
                op = list(&t.sopc, w >> 16 & 0x7F);
                f.src = vec![g(w & 0xFF), g(w >> 8 & 0xFF)];
            } else if w >> 23 == 0x17F {
                enc = "SOPP";
                op = list(&t.sopp, w >> 16 & 0x7F);
                f.imm = g(w & 0xFFFF);
            } else if w >> 28 == 0xB {
                enc = "SOPK";
                op = list(&t.sopk, w >> 23 & 0x1F);
                f.dst = Some(g(w >> 16 & 0x7F));
                f.imm = g(w & 0xFFFF);
                if op == "setreg_imm32_b32" {
                    size = 2;
                    f.lit = Some(g(w1));
                }
            } else {
                enc = "SOP2";
                op = list(&t.sop2, w >> 23 & 0x7F);
                f.dst = Some(g(w >> 16 & 0x7F));
                f.src = vec![g(w & 0xFF), g(w >> 8 & 0xFF)];
            }
            if f.src.contains(&255) {
                size = 2;
                f.lit = Some(g(w1));
            }
        } else if w >> 27 == 0x18 {
            enc = "SMRD";
            op = map(&t.smrd, w >> 22 & 0x1F);
            f.dst = Some(g(w >> 15 & 0x7F));
            f.base = g(w >> 9 & 0x3F) * 2;
            f.imm = g(w >> 8 & 1);
            f.off = g(w & 0xFF);
            if f.imm == 0 && f.off == 255 {
                size = 2;
                f.lit = Some(g(w1));
            }
        } else if w >> 26 == 0x32 {
            enc = "VINTRP";
            op = ["interp_p1_f32", "interp_p2_f32", "interp_mov_f32"].get((w >> 16 & 3) as usize).map(|s| s.to_string()).unwrap_or_else(|| format!("?{:#x}", w >> 16 & 3));
            f.dst = Some(g(w >> 18 & 0xFF));
            f.attr = g(w >> 10 & 0x3F);
            f.chan = g(w >> 8 & 3);
            f.vsrc = g(w & 0xFF);
        } else if w >> 26 == 0x34 {
            enc = "VOP3";
            size = 2;
            let code = w >> 17 & 0x1FF;
            f.dst = Some(g(w & 0xFF));
            f.src = vec![g(w1 & 0x1FF), g(w1 >> 9 & 0x1FF), g(w1 >> 18 & 0x1FF)];
            f.omod = g(w1 >> 27 & 3);
            f.neg = g(w1 >> 29);
            if code < 0x100 {
                op = map(&t.vopc, code);
                f.sdst = Some(g(w & 0xFF));
            } else if code < 0x140 {
                op = list(&t.vop2, code - 0x100);
            } else if code < 0x180 {
                op = map(&t.vop3, code);
            } else {
                op = list(&t.vop1, code - 0x180);
            }
            if (0x125..=0x12A).contains(&code) || [0x16D, 0x16E, 0x176, 0x177].contains(&code) {
                f.sdst = Some(g(w >> 8 & 0x7F));
            } else {
                f.abs = g(w >> 8 & 7);
                f.clamp = g(w >> 11 & 1);
            }
        } else if [0x36, 0x37, 0x38, 0x3A, 0x3C, 0x3E].contains(&(w >> 26)) {
            size = 2;
            let k = w >> 26;
            if k == 0x36 {
                enc = "DS";
                op = map(&t.ds, w >> 18 & 0xFF);
                f.off0 = g(w & 0xFF);
                f.off1 = g(w >> 8 & 0xFF);
                f.gds = g(w >> 17 & 1);
                f.addr = g(w1 & 0xFF);
                f.data0 = g(w1 >> 8 & 0xFF);
                f.data1 = g(w1 >> 16 & 0xFF);
                f.dst = Some(g(w1 >> 24));
            } else if k == 0x37 {
                enc = "FLAT";
                op = format!("?{:#x}", w >> 18 & 0x7F);
            } else if k == 0x38 || k == 0x3A {
                f.off = g(w & 0xFFF);
                f.offen = g(w >> 12 & 1);
                f.idxen = g(w >> 13 & 1);
                f.glc = g(w >> 14 & 1);
                f.vaddr = g(w1 & 0xFF);
                f.vdata = g(w1 >> 8 & 0xFF);
                f.srsrc = g(w1 >> 16 & 0x1F) * 4;
                f.slc = g(w1 >> 22 & 1);
                f.tfe = g(w1 >> 23 & 1);
                f.soff = g(w1 >> 24);
                if k == 0x38 {
                    enc = "MUBUF";
                    op = map(&t.mubuf, w >> 18 & 0x7F);
                    f.lds = g(w >> 16 & 1);
                } else {
                    enc = "MTBUF";
                    op = format!("t{}", map(&t.mubuf, w >> 16 & 7));
                    f.dfmt = g(w >> 19 & 15);
                    f.nfmt = g(w >> 23 & 7);
                }
            } else if k == 0x3C {
                enc = "MIMG";
                op = map(&t.mimg, w >> 18 & 0x7F);
                f.dmask = g(w >> 8 & 15);
                f.unorm = g(w >> 12 & 1);
                f.glc = g(w >> 13 & 1);
                f.da = g(w >> 14 & 1);
                f.r128 = g(w >> 15 & 1);
                f.tfe = g(w >> 16 & 1);
                f.lwe = g(w >> 17 & 1);
                f.vaddr = g(w1 & 0xFF);
                f.vdata = g(w1 >> 8 & 0xFF);
                f.srsrc = g(w1 >> 16 & 0x1F) * 4;
                f.ssamp = g(w1 >> 21 & 0x1F) * 4;
            } else {
                enc = "EXP";
                op = "exp".into();
                f.en = g(w & 15);
                f.target = g(w >> 4 & 0x3F);
                f.compr = g(w >> 10 & 1);
                f.done = g(w >> 11 & 1);
                f.vm = g(w >> 12 & 1);
                f.src = [0, 8, 16, 24].iter().map(|s| g(w1 >> s & 0xFF)).collect();
            }
        } else {
            enc = "?";
            op = format!("?{w:#x}");
        }
        out.push(Inst { pc: pc as i64, enc, op, f, size });
        pc += size as usize;
    }
    out
}

pub fn stage_name(n: u32) -> &'static str {
    match n {
        0 => "PS", 1 => "VS", 2 => "ES", 3 => "LS", 4 => "CS", 5 => "GS", 6 => "GS copia", 7 => "HS", 8 => "DS", 9 => "DS(ES)",
        _ => "?",
    }
}

fn find_from(d: &[u8], pat: &[u8], from: usize) -> Option<usize> {
    if from > d.len() { return None }
    d[from..].windows(pat.len()).position(|w| w == pat).map(|p| p + from)
}
fn rfind_before(d: &[u8], pat: &[u8], end: usize) -> Option<usize> {
    let end = end.min(d.len());
    if end < pat.len() { return None }
    (0..=end - pat.len()).rev().find(|&i| &d[i..i + pat.len()] == pat)
}
pub fn u32at(d: &[u8], at: usize) -> Result<u32, String> {
    d.get(at..at + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).ok_or_else(|| format!("lectura fuera del shader en {at:#x}"))
}

/// Cada programa del archivo: (etapa, código en dwords, ranuras de uso).
pub fn programs(data: &[u8]) -> Result<Vec<(&'static str, Vec<u32>, Vec<[u8; 4]>)>, String> {
    let mut out = Vec::new();
    let mut at = 0;
    while let Some(a) = find_from(data, b"OrbShdr", at) {
        let (info, usage) = (u32at(data, a + 8)?, u32at(data, a + 12)?);
        let (length, n) = ((info >> 8) as usize, (usage >> 8 & 0xFF) as usize);
        let mut start = a;
        let mut found = None;
        while let Some(s) = rfind_before(data, b"\xff\x03\xeb\xbe", start) {
            if s + (u32at(data, s + 4)? as usize + 1) * 8 == a {
                found = Some(s);
                break;
            }
            start = s;
        }
        let start = found.ok_or("no encuentro el principio del código")?;
        let table = a - 4 * ((usage & 0xFF) as usize + n);
        let slots = (0..n).map(|i| data.get(table + 4 * i..table + 4 * i + 4).map(|b| [b[0], b[1], b[2], b[3]]).ok_or("ranuras fuera")).collect::<Result<Vec<_>, _>>()?;
        let words = (0..length / 4).map(|i| u32at(data, start + 4 * i)).collect::<Result<Vec<_>, _>>()?;
        out.push((stage_name(info >> 2 & 15), words, slots));
        at = a + 7;
    }
    Ok(out)
}
