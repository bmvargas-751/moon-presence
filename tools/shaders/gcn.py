#!/usr/bin/env python3
"""Desensamblador de GCN 2 (Sea Islands), la ISA pública de AMD que usa la GPU de PS4.

Uso: python3 -I tools/shaders/gcn.py <archivo.*po>          lista las instrucciones
     python3 -I tools/shaders/gcn.py --stats <carpeta bin>  cuenta las instrucciones de todos
"""
import collections
import glob
import os
import struct
import sys

SOP2 = """add_u32 sub_u32 add_i32 sub_i32 addc_u32 subb_u32 min_i32 min_u32 max_i32 max_u32 cselect_b32 cselect_b64 - -
and_b32 and_b64 or_b32 or_b64 xor_b32 xor_b64 andn2_b32 andn2_b64 orn2_b32 orn2_b64 nand_b32 nand_b64 nor_b32 nor_b64
xnor_b32 xnor_b64 lshl_b32 lshl_b64 lshr_b32 lshr_b64 ashr_i32 ashr_i64 bfm_b32 bfm_b64 mul_i32 bfe_u32 bfe_i32 bfe_u64
bfe_i64 cbranch_g_fork absdiff_i32""".split()
SOPK = """movk_i32 - cmovk_i32 cmpk_eq_i32 cmpk_lg_i32 cmpk_gt_i32 cmpk_ge_i32 cmpk_lt_i32 cmpk_le_i32 cmpk_eq_u32
cmpk_lg_u32 cmpk_gt_u32 cmpk_ge_u32 cmpk_lt_u32 cmpk_le_u32 addk_i32 mulk_i32 cbranch_i_fork getreg_b32 setreg_b32 -
setreg_imm32_b32""".split()
SOP1 = """- - - mov_b32 mov_b64 cmov_b32 cmov_b64 not_b32 not_b64 wqm_b32 wqm_b64 brev_b32 brev_b64 bcnt0_i32_b32
bcnt0_i32_b64 bcnt1_i32_b32 bcnt1_i32_b64 ff0_i32_b32 ff0_i32_b64 ff1_i32_b32 ff1_i32_b64 flbit_i32_b32 flbit_i32_b64
flbit_i32 flbit_i32_i64 sext_i32_i8 sext_i32_i16 bitset0_b32 bitset0_b64 bitset1_b32 bitset1_b64 getpc_b64 setpc_b64
swappc_b64 rfe_b64 - and_saveexec_b64 or_saveexec_b64 xor_saveexec_b64 andn2_saveexec_b64 orn2_saveexec_b64
nand_saveexec_b64 nor_saveexec_b64 xnor_saveexec_b64 quadmask_b32 quadmask_b64 movrels_b32 movrels_b64 movreld_b32
movreld_b64 cbranch_join - abs_i32 mov_fed_b32""".split()
SOPC = """cmp_eq_i32 cmp_lg_i32 cmp_gt_i32 cmp_ge_i32 cmp_lt_i32 cmp_le_i32 cmp_eq_u32 cmp_lg_u32 cmp_gt_u32 cmp_ge_u32
cmp_lt_u32 cmp_le_u32 bitcmp0_b32 bitcmp1_b32 bitcmp0_b64 bitcmp1_b64 setvskip""".split()
SOPP = """nop endpgm branch - cbranch_scc0 cbranch_scc1 cbranch_vccz cbranch_vccnz cbranch_execz cbranch_execnz barrier -
waitcnt sethalt sleep setprio sendmsg sendmsghalt trap icache_inval incperflevel decperflevel ttracedata cbranch_cdbgsys
cbranch_cdbguser cbranch_cdbgsys_or_user cbranch_cdbgsys_and_user""".split()
SMRD = {0: "load_dword", 1: "load_dwordx2", 2: "load_dwordx4", 3: "load_dwordx8", 4: "load_dwordx16",
        8: "buffer_load_dword", 9: "buffer_load_dwordx2", 10: "buffer_load_dwordx4", 11: "buffer_load_dwordx8",
        12: "buffer_load_dwordx16", 29: "dcache_inv_vol", 30: "memtime", 31: "dcache_inv"}
VOP2 = """cndmask_b32 readlane_b32 writelane_b32 add_f32 sub_f32 subrev_f32 mac_legacy_f32 mul_legacy_f32 mul_f32
mul_i32_i24 mul_hi_i32_i24 mul_u32_u24 mul_hi_u32_u24 min_legacy_f32 max_legacy_f32 min_f32 max_f32 min_i32 max_i32
min_u32 max_u32 lshr_b32 lshrrev_b32 ashr_i32 ashrrev_i32 lshl_b32 lshlrev_b32 and_b32 or_b32 xor_b32 bfm_b32 mac_f32
madmk_f32 madak_f32 bcnt_u32_b32 mbcnt_lo_u32_b32 mbcnt_hi_u32_b32 add_i32 sub_i32 subrev_i32 addc_u32 subb_u32
subbrev_u32 ldexp_f32 cvt_pkaccum_u8_f32 cvt_pknorm_i16_f32 cvt_pknorm_u16_f32 cvt_pkrtz_f16_f32 cvt_pk_u16_u32
cvt_pk_i16_i32""".split()
VOP1 = """nop mov_b32 readfirstlane_b32 cvt_i32_f64 cvt_f64_i32 cvt_f32_i32 cvt_f32_u32 cvt_u32_f32 cvt_i32_f32 mov_fed_b32
cvt_f16_f32 cvt_f32_f16 cvt_rpi_i32_f32 cvt_flr_i32_f32 cvt_off_f32_i4 cvt_f32_f64 cvt_f64_f32 cvt_f32_ubyte0
cvt_f32_ubyte1 cvt_f32_ubyte2 cvt_f32_ubyte3 cvt_u32_f64 cvt_f64_u32 trunc_f64 ceil_f64 rndne_f64 floor_f64 - - - - -
fract_f32 trunc_f32 ceil_f32 rndne_f32 floor_f32 exp_f32 log_clamp_f32 log_f32 rcp_clamp_f32 rcp_legacy_f32 rcp_f32
rcp_iflag_f32 rsq_clamp_f32 rsq_legacy_f32 rsq_f32 rcp_f64 rcp_clamp_f64 rsq_f64 rsq_clamp_f64 sqrt_f32 sqrt_f64 sin_f32
cos_f32 not_b32 bfrev_b32 ffbh_u32 ffbl_b32 ffbh_i32 frexp_exp_i32_f64 frexp_mant_f64 fract_f64 frexp_exp_i32_f32
frexp_mant_f32 clrexcp movreld_b32 movrels_b32 movrelsd_b32 log_legacy_f32 exp_legacy_f32""".split()
VOP3 = {0x140 + i: n for i, n in enumerate("""mad_legacy_f32 mad_f32 mad_i32_i24 mad_u32_u24 cubeid_f32 cubesc_f32 cubetc_f32
cubema_f32 bfe_u32 bfe_i32 bfi_b32 fma_f32 fma_f64 lerp_u8 alignbit_b32 alignbyte_b32 mullit_f32 min3_f32 min3_i32
min3_u32 max3_f32 max3_i32 max3_u32 med3_f32 med3_i32 med3_u32 sad_u8 sad_hi_u8 sad_u16 sad_u32 cvt_pk_u8_f32
div_fixup_f32 div_fixup_f64 lshl_b64 lshr_b64 ashr_i64 add_f64 mul_f64 min_f64 max_f64 ldexp_f64 mul_lo_u32 mul_hi_u32
mul_lo_i32 mul_hi_i32 div_scale_f32 div_scale_f64 div_fmas_f32 div_fmas_f64 msad_u8 qsad_u8 mqsad_u8 trig_preop_f64
mqsad_u32_u8 mad_u64_u32 mad_i64_i32""".split())}
_F = "f lt eq le gt lg ge o u nge nlg ngt nle neq nlt tru".split()
_I = "f lt eq le gt lg ge t".split()
VOPC = {}
for _base, _set, _t in ((0x00, _F, "f32"), (0x20, _F, "f64"), (0x40, _F, "sf32"), (0x80, _I, "i32"), (0xA0, _I, "i64"),
                        (0xC0, _I, "u32"), (0xE0, _I, "u64")):
    for _i, _n in enumerate(_set):
        VOPC[_base + _i] = f"cmp_{_n}_{_t}"
        VOPC[_base + _i + 0x10] = f"cmpx_{_n}_{_t}"
VOPC.update({0x88: "cmp_class_f32", 0x98: "cmpx_class_f32"})
VINTRP = ["interp_p1_f32", "interp_p2_f32", "interp_mov_f32"]
MUBUF = {0: "load_format_x", 1: "load_format_xy", 2: "load_format_xyz", 3: "load_format_xyzw", 4: "store_format_x",
         5: "store_format_xy", 6: "store_format_xyz", 7: "store_format_xyzw", 8: "load_ubyte", 9: "load_sbyte",
         10: "load_ushort", 11: "load_sshort", 12: "load_dword", 13: "load_dwordx2", 14: "load_dwordx4",
         15: "load_dwordx3", 24: "store_byte", 26: "store_short", 28: "store_dword", 29: "store_dwordx2",
         30: "store_dwordx4", 31: "store_dwordx3"}
_AT = "swap cmpswap add sub rsub smin umin smax umax and or xor inc dec fcmpswap fmin fmax".split()
for _i, _n in enumerate(_AT):
    MUBUF[48 + _i] = "atomic_" + _n
MIMG = {0: "load", 1: "load_mip", 2: "load_pck", 3: "load_pck_sgn", 4: "load_mip_pck", 5: "load_mip_pck_sgn", 8: "store",
        9: "store_mip", 10: "store_pck", 11: "store_mip_pck", 14: "get_resinfo", 96: "get_lod"}
for _i, _n in enumerate("swap cmpswap add sub rsub smin umin smax umax and or xor inc dec".split()):
    MIMG[15 + _i] = "atomic_" + _n
for _i, _n in enumerate(""" _cl _d _d_cl _l _b _b_cl _lz""".split(" ")):
    MIMG[32 + _i] = "sample" + _n
    MIMG[40 + _i] = "sample_c" + _n
    MIMG[48 + _i] = "sample" + _n + "_o"
    MIMG[56 + _i] = "sample_c" + _n + "_o"
for _i, _n in {0: "", 1: "_cl", 4: "_l", 5: "_b", 6: "_b_cl", 7: "_lz"}.items():
    MIMG[64 + _i] = "gather4" + _n
    MIMG[72 + _i] = "gather4_c" + _n
    MIMG[80 + _i] = "gather4" + _n + "_o"
    MIMG[88 + _i] = "gather4_c" + _n + "_o"
for _i, _n in enumerate("_cd _cd_cl".split()):
    MIMG[104 + _i] = "sample" + _n
    MIMG[106 + _i] = "sample_c" + _n
DS = {0: "add_u32", 1: "sub_u32", 5: "min_i32", 6: "max_i32", 7: "min_u32", 8: "max_u32", 9: "and_b32", 10: "or_b32",
      13: "write_b32", 14: "write2_b32", 15: "write2st64_b32", 32: "add_rtn_u32", 53: "swizzle_b32", 54: "read_b32", 55: "read2_b32",
      56: "read2st64_b32", 61: "consume", 62: "append", 63: "ordered_count"}

Inst = collections.namedtuple("Inst", "pc enc op f size")  # f: campos; size en dwords


def name_of(table, op):
    if isinstance(table, dict):
        return table.get(op, f"?{op:#x}")
    return table[op] if op < len(table) and table[op] != "-" else f"?{op:#x}"


def decode(words):
    """Instrucciones hasta el último s_endpgm. pc en dwords."""
    pc, out = 0, []
    while pc < len(words):
        w = words[pc]
        w1 = words[pc + 1] if pc + 1 < len(words) else 0
        size, f = 1, {}
        if w >> 31 == 0:
            if w >> 25 == 0x3F:
                enc, op = "VOP1", name_of(VOP1, w >> 9 & 0xFF)
                f = dict(dst=w >> 17 & 0xFF, src=[w & 0x1FF])
            elif w >> 25 == 0x3E:
                enc, op = "VOPC", name_of(VOPC, w >> 17 & 0xFF)
                f = dict(sdst=106, src=[w & 0x1FF, 256 + (w >> 9 & 0xFF)])
            else:
                enc, op = "VOP2", name_of(VOP2, w >> 25 & 0x3F)
                s1 = w >> 9 & 0xFF
                f = dict(dst=w >> 17 & 0xFF, src=[w & 0x1FF, s1 if op in ("readlane_b32", "writelane_b32") else 256 + s1])
                if op in ("madmk_f32", "madak_f32"):
                    size, f["k"] = 2, w1
            if f["src"][0] == 255:
                size, f["lit"] = 2, w1
        elif w >> 30 == 2:
            if w >> 23 == 0x17D:
                enc, op, f = "SOP1", name_of(SOP1, w >> 8 & 0xFF), dict(dst=w >> 16 & 0x7F, src=[w & 0xFF])
            elif w >> 23 == 0x17E:
                enc, op, f = "SOPC", name_of(SOPC, w >> 16 & 0x7F), dict(src=[w & 0xFF, w >> 8 & 0xFF])
            elif w >> 23 == 0x17F:
                enc, op, f = "SOPP", name_of(SOPP, w >> 16 & 0x7F), dict(imm=w & 0xFFFF, src=[])
            elif w >> 28 == 0xB:
                enc, op = "SOPK", name_of(SOPK, w >> 23 & 0x1F)
                f = dict(dst=w >> 16 & 0x7F, imm=w & 0xFFFF, src=[])
                if op == "setreg_imm32_b32":
                    size, f["lit"] = 2, w1
            else:
                enc, op = "SOP2", name_of(SOP2, w >> 23 & 0x7F)
                f = dict(dst=w >> 16 & 0x7F, src=[w & 0xFF, w >> 8 & 0xFF])
            if 255 in f["src"]:
                size, f["lit"] = 2, w1
        elif w >> 27 == 0x18:
            enc, op = "SMRD", name_of(SMRD, w >> 22 & 0x1F)
            f = dict(dst=w >> 15 & 0x7F, base=(w >> 9 & 0x3F) * 2, imm=w >> 8 & 1, off=w & 0xFF)
            if not f["imm"] and f["off"] == 255:
                size, f["lit"] = 2, w1
        elif w >> 26 == 0x32:
            enc, op = "VINTRP", name_of(VINTRP, w >> 16 & 3)
            f = dict(dst=w >> 18 & 0xFF, attr=w >> 10 & 0x3F, chan=w >> 8 & 3, vsrc=w & 0xFF)
        elif w >> 26 == 0x34:
            enc, size, code = "VOP3", 2, w >> 17 & 0x1FF
            f = dict(dst=w & 0xFF, src=[w1 & 0x1FF, w1 >> 9 & 0x1FF, w1 >> 18 & 0x1FF], omod=w1 >> 27 & 3, neg=w1 >> 29,
                     abs=0, clamp=0)
            if code < 0x100:
                op, f["sdst"] = name_of(VOPC, code), w & 0xFF
            elif code < 0x140:
                op = name_of(VOP2, code - 0x100)
            elif code < 0x180:
                op = name_of(VOP3, code)
            else:
                op = name_of(VOP1, code - 0x180)
            if 0x125 <= code <= 0x12A or code in (0x16D, 0x16E, 0x176, 0x177):  # VOP3b
                f["sdst"] = w >> 8 & 0x7F
            else:
                f["abs"], f["clamp"] = w >> 8 & 7, w >> 11 & 1
        elif w >> 26 in (0x36, 0x37, 0x38, 0x3A, 0x3C, 0x3E):
            size, k = 2, w >> 26
            if k == 0x36:
                enc, op = "DS", name_of(DS, w >> 18 & 0xFF)
                f = dict(off0=w & 0xFF, off1=w >> 8 & 0xFF, gds=w >> 17 & 1, addr=w1 & 0xFF, data0=w1 >> 8 & 0xFF,
                         data1=w1 >> 16 & 0xFF, dst=w1 >> 24)
            elif k == 0x37:
                enc, op = "FLAT", f"?{w >> 18 & 0x7F:#x}"
            elif k in (0x38, 0x3A):
                f = dict(off=w & 0xFFF, offen=w >> 12 & 1, idxen=w >> 13 & 1, glc=w >> 14 & 1, vaddr=w1 & 0xFF,
                         vdata=w1 >> 8 & 0xFF, srsrc=(w1 >> 16 & 0x1F) * 4, slc=w1 >> 22 & 1, tfe=w1 >> 23 & 1, soff=w1 >> 24)
                if k == 0x38:
                    enc, op, f["lds"] = "MUBUF", name_of(MUBUF, w >> 18 & 0x7F), w >> 16 & 1
                else:
                    enc, op = "MTBUF", "t" + name_of(MUBUF, w >> 16 & 7)
                    f["dfmt"], f["nfmt"] = w >> 19 & 15, w >> 23 & 7
            elif k == 0x3C:
                enc, op = "MIMG", name_of(MIMG, w >> 18 & 0x7F)
                f = dict(dmask=w >> 8 & 15, unorm=w >> 12 & 1, glc=w >> 13 & 1, da=w >> 14 & 1, r128=w >> 15 & 1,
                         tfe=w >> 16 & 1, lwe=w >> 17 & 1, vaddr=w1 & 0xFF, vdata=w1 >> 8 & 0xFF,
                         srsrc=(w1 >> 16 & 0x1F) * 4, ssamp=(w1 >> 21 & 0x1F) * 4)
            else:
                enc, op = "EXP", "exp"
                f = dict(en=w & 15, target=w >> 4 & 0x3F, compr=w >> 10 & 1, done=w >> 11 & 1, vm=w >> 12 & 1,
                         src=[w1 >> s & 0xFF for s in (0, 8, 16, 24)])
        else:
            enc, op = "?", f"?{w:#x}"
        out.append(Inst(pc, enc, op, f, size))
        pc += size
    return out


STAGES = {0: "PS", 1: "VS", 2: "ES", 3: "LS", 4: "CS", 5: "GS", 6: "GS copia", 7: "HS", 8: "DS", 9: "DS(ES)"}


def programs(data):
    """Cada programa del archivo: (etapa, código en dwords, ranuras de uso)."""
    at = 0
    while True:
        at = data.find(b"OrbShdr", at)
        if at < 0:
            return
        info, usage = struct.unpack_from("<II", data, at + 8)
        length, n = info >> 8, usage >> 8 & 0xFF
        # el código empieza con s_mov_b32 vcc_hi, N y el pie está en inicio + (N+1)*8
        start = at
        while start >= 0:
            start = data.rfind(b"\xff\x03\xeb\xbe", 0, start)
            if start >= 0 and start + (struct.unpack_from("<I", data, start + 4)[0] + 1) * 8 == at:
                break
        if start < 0:
            raise ValueError("no encuentro el principio del código")
        table = at - 4 * ((usage & 0xFF) + n)  # detrás va la tabla de máscaras de uso
        slots = [struct.unpack_from("<BBBB", data, table + 4 * i) for i in range(n)]
        yield STAGES.get(info >> 2 & 15, "?"), struct.unpack_from(f"<{length // 4}I", data, start), slots
        at += 7


def main():
    if sys.argv[1] != "--stats":
        for stage, words, slots in programs(open(sys.argv[1], "rb").read()):
            print(f"== {stage}, {len(words)} dwords, ranuras {slots}")
            for i in decode(words):
                print(f"{i.pc:5} {i.enc:6} {i.op:22} {i.f}")
        return
    hist, stages, bad, sizes = collections.Counter(), collections.Counter(), collections.Counter(), []
    files = sorted(glob.glob(os.path.join(sys.argv[2], "*")))
    usage, where = collections.Counter(), {}
    for path in files:
        try:
            for stage, words, slots in programs(open(path, "rb").read()):
                stages[stage] += 1
                insts = decode(words)
                sizes.append(len(insts))
                usage.update(s[0] for s in slots)
                for k in {f"{i.enc} {i.op}" for i in insts}:
                    hist[k] += 1
                    where.setdefault(k, os.path.basename(path))
        except ValueError as e:
            bad[str(e)] += 1
    print(len(files), "archivos;", dict(stages), "; fallos:", dict(bad))
    print("instrucciones por programa: media", sum(sizes) // len(sizes), "máx", max(sizes), "; total", sum(sizes))
    print("tipos de ranura:", dict(usage))
    print(len(hist), "instrucciones distintas")
    for k, n in hist.most_common():
        print(f"{n:6} {k}" + (f"   {where[k]}" if "?" in k or n < 4 else ""))


if __name__ == "__main__":
    main()
