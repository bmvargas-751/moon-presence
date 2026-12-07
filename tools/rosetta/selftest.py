#!/usr/bin/env python3
"""Prueba de texutil.py con un archivo TexUtil, DXBC y FXOR sintéticos (sin datos de ningún juego).

Uso: python3 -I selftest.py
"""
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import anchors  # noqa: E402
import cg2map  # noqa: E402
import comvtbl  # noqa: E402
import d3dcalls  # noqa: E402
import engine_map  # noqa: E402
import gxmap  # noqa: E402
import texutil  # noqa: E402

VARIABLES = ["fParam_Alpha", "fParam_Beta", "m44_Gamma"]


def build_dxbc(tex_count, code_dwords, kind=0):
    strings, names = b"", {}
    for s in ["asamp2D_Texture", "atex2D_Texture", "$Globals"] + VARIABLES:
        names[s] = strings
        strings += s.encode() + b"\0"
    header_len, res_len, cb_len, var_len = 28, 32 * 3, 24, 24 * len(VARIABLES)
    res_off = header_len
    cb_off = res_off + res_len
    var_off = cb_off + cb_len
    str_off = var_off + var_len
    so = {k: str_off + len(v) for k, v in names.items()}
    rdef = struct.pack("<IIIIBBHII", 1, cb_off, 3, res_off, 0, 4, 0xFFFF, 0, 0)
    rdef += struct.pack("<8I", so["asamp2D_Texture"], 3, 0, 0, 0, 0, tex_count, 0)
    rdef += struct.pack("<8I", so["atex2D_Texture"], 2, 5, 4, 0, 0, tex_count, 0)
    rdef += struct.pack("<8I", so["$Globals"], 0, 0, 0, 0, 0, 1, 0)
    rdef += struct.pack("<6I", so["$Globals"], len(VARIABLES), var_off, 16 * len(VARIABLES), 0, 0)
    for i, v in enumerate(VARIABLES):
        rdef += struct.pack("<6I", so[v], 16 * i, 16, 2, 0, 0)
    rdef += strings
    shdr = struct.pack("<II", (kind << 16) | (4 << 4), code_dwords) + b"\0" * 4 * (code_dwords - 2)
    chunks = [(b"RDEF", rdef), (b"SHDR", shdr)]
    head_len = 32 + 4 * len(chunks)
    offsets, body = [], b""
    for tag, data in chunks:
        offsets.append(head_len + len(body))
        body += tag + struct.pack("<I", len(data)) + data
    total = head_len + len(body)
    return (b"DXBC" + b"\0" * 16 + struct.pack("<III", 1, total, len(chunks))
            + b"".join(struct.pack("<I", o) for o in offsets) + body)


def build_fxor(tex_count, code_bytes, variables=VARIABLES):
    names = [f"atex2D_Texture[{i}]" for i in range(tex_count)] + ["__GLOBAL_CB__"] + list(variables)
    reflection = b"\0" + b"\0".join(n.encode() for n in names) + b"\0"
    footer = b"OrbShdr" + bytes([7]) + struct.pack("<I", code_bytes << 8) + b"\0" * 12
    return b"FXOR" + b"\0" * 60 + footer + reflection


def build_archive(entries):
    table, data = b"", b""
    for name, blob in entries:
        table += (name.encode().ljust(224, b"\0") + str(len(data)).encode().ljust(16, b"\0")
                  + str(len(blob)).encode().ljust(16, b"\0"))
        data += blob
    return b"\0" * 64 + table + data + b"\0" * 16


FUNC_HEADER = "addr\tname\tsize\tninstr\tshape\tloose\tcallees\timports\tvcalls\tstrings\n"


def write_side(folder, funcs, vtables):
    """funcs: (addr, nombre, tamaño, shape, callees, imports, cadenas); vtables: (clase, vt, [destinos])."""
    os.makedirs(folder)
    with open(os.path.join(folder, "functions.tsv"), "w") as fh:
        fh.write(FUNC_HEADER)
        for addr, name, size, shape, callees, imports, strings in funcs:
            fh.write(f"{addr:x}\t{name}\t{size}\t20\t{shape}\t{shape}\t{','.join(f'{c:x}' for c in callees)}\t"
                     f"{','.join(imports)}\t\t{'|'.join(strings)}\n")
    with open(os.path.join(folder, "vtables.tsv"), "w") as fh:
        fh.write("clase\tetiqueta\tvtable\tranura\tdestino\tdestino_nombre\n")
        for cls, vt, slots in vtables:
            for i, t in enumerate(slots):
                fh.write(f"{cls}\tvftable\t{vt:x}\t{i}\t{t:x}\t\n")


def check_gxmap(tmp):
    # Lado A (como DS3 PC): un método con una cadena única, dos ayudantes, un método sin
    # cadenas y una ranura virtual pura (_purecall).
    a = [(0x100, "GXBS::Tex::create", 200, "s1", [0x200, 0x300], [], ["GX.Resource tex"]),
         (0x200, "FUN_200", 50, "s2", [], [], []),
         (0x300, "FUN_300", 120, "s3", [], [], []),
         (0x400, "GXBS::Tex::update", 80, "s4", [], [], []),
         (0x500, "_purecall", 10, "s5", [], [], [])]
    # Lado B (como DS3 PS4): lo mismo con otro compilador; la vtable lleva un destructor de
    # más (ABI Itanium) y la ranura pura apunta a __cxa_pure_virtual. 0x1600 es un señuelo.
    b = [(0x1100, "FUN_1100", 210, "t1", [0x1200, 0x1300], [], ["GX.Resource tex"]),
         (0x1150, "FUN_1150", 12, "t0", [], [], []),
         (0x1200, "FUN_1200", 52, "t2", [], [], []),
         (0x1300, "FUN_1300", 118, "t3", [], [], []),
         (0x1400, "FUN_1400", 84, "t4", [], [], []),
         (0x1500, "__cxa_pure_virtual", 16, "t5", [], ["__cxa_pure_virtual"], []),
         (0x1600, "FUN_1600", 50, "t6", [], [], [])]
    write_side(os.path.join(tmp, "a"), a, [("GXBS::Tex", 0x9000, [0x100, 0x400, 0x500])])
    write_side(os.path.join(tmp, "b"), b, [("vt_19000", 0x19000, [0x1100, 0x1150, 0x1400, 0x1500])])
    m = gxmap.Matcher(gxmap.Side(os.path.join(tmp, "a")), gxmap.Side(os.path.join(tmp, "b")), "cross")
    vt = m.run(log=lambda *_: None)
    check(m.ab.get(0x100) == 0x1100 and m.why[(0x100, 0x1100)][0] == "alta", "gxmap: ancla por cadena única")
    check(vt.get(0x9000, (None,))[0] == 0x19000, "gxmap: vtables emparejadas por la ranura anclada")
    check(m.ab.get(0x400) == 0x1400, "gxmap: ranura alineada saltando el destructor de más")
    check(m.ab.get(0x200) == 0x1200 and m.ab.get(0x300) == 0x1300, "gxmap: callees emparejados en orden")
    check(0x1600 not in m.ba and 0x500 not in m.ab, "gxmap: ni el señuelo ni la ranura pura se emparejan")
    out = os.path.join(tmp, "out")
    check(gxmap.main(["--mode", "cross", "--a", os.path.join(tmp, "a"), "--b", os.path.join(tmp, "b"),
                      "--out", out]) == 0, "gxmap.py termina bien")
    with open(os.path.join(out, "pairs.tsv")) as fh:
        check("GXBS::Tex::update" in fh.read(), "gxmap: pairs.tsv lleva el nombre del lado A")

    # Modo «same»: la huella única basta aunque no haya cadenas.
    write_side(os.path.join(tmp, "c"), [(0x10, "f", 90, "zz", [], [], []), (0x20, "g", 90, "yy", [], [], [])], [])
    write_side(os.path.join(tmp, "d"), [(0x30, "f2", 90, "zz", [], [], []), (0x40, "g2", 90, "xx", [], [], [])], [])
    m2 = gxmap.Matcher(gxmap.Side(os.path.join(tmp, "c")), gxmap.Side(os.path.join(tmp, "d")), "same")
    m2.run(log=lambda *_: None)
    check(m2.ab == {0x10: 0x30}, "gxmap (same): par por huella única y nada más")

    # Orden: dos anclas por cadenas en el mismo orden en los dos lados y, entre ellas, una función
    # sin pareja en cada lado -> se emparejan por el hueco. Entre 0x330 y 0x340 hay otra función en
    # B, pero el par siguiente está antes en B (orden roto): ese hueco no se rellena.
    write_side(os.path.join(tmp, "e"), [(0x100, "a1", 100, "p", [], [], ["ancla uno"]),
                                        (0x110, "a2", 60, "q", [], [], []),
                                        (0x120, "a3", 100, "r", [], [], ["ancla dos"]),
                                        (0x130, "a4", 60, "s", [], [], []),
                                        (0x140, "a5", 100, "u", [], [], ["ancla tres"])], [])
    write_side(os.path.join(tmp, "f"), [(0x300, "b1", 100, "P", [], [], ["ancla uno"]),
                                        (0x310, "b2", 62, "Q", [], [], []),
                                        (0x320, "b3", 100, "R", [], [], ["ancla dos"]),
                                        (0x2f0, "b5", 100, "U", [], [], ["ancla tres"]),
                                        (0x330, "b4", 60, "S", [], [], [])], [])
    m3 = gxmap.Matcher(gxmap.Side(os.path.join(tmp, "e")), gxmap.Side(os.path.join(tmp, "f")), "same")
    m3.run(log=lambda *_: None)
    check(m3.ab.get(0x110) == 0x310 and m3.why[(0x110, 0x310)][1].startswith("hueco 1x1"),
          "gxmap: función del hueco entre dos pares seguros emparejada por orden")
    check(0x130 not in m3.ab, "gxmap: hueco con el orden roto, sin rellenar")


def check_cg2map(tmp):
    """Dos ejecutables falsos con una tabla de 8 órdenes cada uno y un señuelo más largo (inicializadores
    estáticos: repiten callee) que no debe elegirse."""
    sides, tables = [], []
    for name, base in (("g", 0x1000), ("h", 0x5000)):
        funcs = [(base + 0x100 * i, f"m{i}", 40, f"{name}m{i}", [], [], []) for i in range(8)]
        funcs += [(base + 0x1000 + 0x10 * i, f"r{i}", 12, f"{name}r{i}", [base + 0x100 * i], [], []) for i in range(8)]
        funcs += [(base + 0x2000 + 0x10 * i, f"s{i}", 12, f"{name}s{i}", [base], [], []) for i in range(12)]
        write_side(os.path.join(tmp, name), funcs, [])
        side = gxmap.Side(os.path.join(tmp, name))
        data = struct.pack("<2Q", 7, 7) + struct.pack("<12Q", *(base + 0x2000 + 0x10 * i for i in range(12)))
        data += struct.pack("<Q", 0) + struct.pack("<8Q", *(base + 0x1000 + 0x10 * i for i in range(8))) + b"\0" * 12
        sides.append(side)
        tables.append(cg2map.command_table(data, side, cg2map.callers_of(side)))
    check([len(t) for t in tables] == [8, 8] and tables[0][0] == 0x2000, "cg2map: tabla de órdenes, no el señuelo")
    pairs = cg2map.command_pairs(*sides, *tables, ["QueryInterface"])
    check([(p[2], p[3]) for p in pairs] == [(0x1000 + 0x100 * i, 0x5000 + 0x100 * i) for i in range(8)],
          "cg2map: métodos emparejados por código de orden")
    check(cg2map.check_order([("C", "a", 1, 5, ""), ("C", "b", 2, 4, "")]) == [("a", "b")]
          and not cg2map.check_order([("C", "a", 1, 5, ""), ("C", "b", 2, None, ""), ("C", "c", 3, 6, "")]),
          "cg2map: detecta un orden de direcciones roto")
    seeds = os.path.join(tmp, "seeds.tsv")
    with open(seeds, "w") as fh:
        fh.write("a\tb\tmetodo\n0x1000\t0x5000\tuno\n0x1100\t-\tdos\n")
    m = gxmap.Matcher(*sides, "cross")
    check(m.anchor_seeds(seeds) == 1 and m.ab == {0x1000: 0x5000}, "gxmap: semillas, sin las que no tienen pareja")


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)
    print(f"ok  {msg}")


def main():
    shaders = [(f"TexUtil_D3D11\\ps_Fam_S{i}.pso", 1 + i % 3, 20 + 10 * i) for i in range(1, 7)]
    pc_bin = build_archive([(n, build_dxbc(t, d)) for n, t, d in shaders])
    bb_bin = build_archive([(n, build_fxor(t, 8 * d)) for n, t, d in shaders])

    arc = texutil.find_archive(pc_bin)
    check(len(arc) == 6 and all(b[:4] == b"DXBC" for b in arc.values()), "archivo TexUtil: 6 entradas DXBC")
    pc = texutil.parse_dxbc(arc["TexUtil_D3D11\\ps_Fam_S2.pso"])
    check(pc["model"] == "ps_4_0" and pc["code_dwords"] == 40, "DXBC: modelo ps_4_0 y longitud del código")
    check([v["name"] for v in pc["cbuffers"][0]["variables"]] == VARIABLES, "DXBC: variables del cbuffer")
    check([(r["type"], r["count"]) for r in pc["resources"]][:2] == [("sampler", 3), ("texture", 3)],
          "DXBC: samplers y texturas con su tamaño de array")

    bb = texutil.parse_fxor(texutil.find_archive(bb_bin)["TexUtil_D3D11\\ps_Fam_S2.pso"])
    check(bb["code_bytes"] == 320 and bb["arrays"]["atex2D_Texture"] == 3, "FXOR: longitud del código y array de texturas")
    check(texutil.compare(pc, bb)["verdict"] == "encaja", "par real: los nombres encajan")
    other = texutil.parse_fxor(build_fxor(1, 100))
    check(texutil.compare(pc, other)["verdict"] != "encaja", "par cambiado: distinto tamaño de array -> no encaja")
    missing = texutil.parse_fxor(build_fxor(3, 100, VARIABLES[:1]))
    check(texutil.compare(pc, missing)["missing_vars"] == VARIABLES[1:], "constantes que faltan en BB")

    check(abs(texutil.spearman([1, 2, 3, 4], [10, 20, 30, 40]) - 1) < 1e-9, "Spearman = 1 con el mismo orden")
    check(abs(texutil.spearman([1, 2, 3, 4], [40, 30, 20, 10]) + 1) < 1e-9, "Spearman = -1 con el orden inverso")

    with tempfile.TemporaryDirectory() as tmp:
        result = texutil.run(bb_bin, pc_bin, tmp)
        check(result["pairs"] == 6 and abs(result["rho"] - 1) < 1e-9, "run(): 6 pares con correlación 1")
        check(result["fam"] == 100.0, "run(): las variantes de la familia en el mismo orden")
        with open(os.path.join(tmp, "summary.txt"), encoding="utf-8") as fh:
            text = fh.read()
        check("Prueba 1" in text and "control barajado" in text, "summary.txt con la prueba y su control")

    broken = bytearray(pc_bin)
    pos = broken.find(b"TexUtil_D3D11\\ps_Fam_S2.pso") + 224
    broken[pos:pos + 16] = b"99999".ljust(16, b"\0")
    try:
        texutil.find_archive(bytes(broken))
        check(False, "desplazamientos no contiguos rechazados")
    except texutil.ArchiveError:
        check(True, "desplazamientos no contiguos rechazados")

    blob = b"xx\0.?AVTexture@GX@@\0.?AV?$Tmpl@H@@\0.?AUState@GXSR@NS@@\0zz"
    check(anchors.msvc_names(blob) == {"GX::Texture", "NS::GXSR::State"}, "RTTI de MSVC: espacios de nombres, sin plantillas")
    blob = b"\0N2GX7TextureE\0\0N2GX9TextureE\0\0N3FD43JobE\0"
    check(anchors.itanium_names(blob) == {"GX::Texture", "FD4::Job"}, "RTTI de Itanium: longitudes comprobadas")
    check(anchors.cpp_names({"N:/SPRJ/Source/A/b.cpp", "C:\\x\\c.cpp", "nada"}) == {"b.cpp", "c.cpp"}, "nombres de archivos .cpp")

    idl = ("/* comentario */ interface IFoo : IUnknown { HRESULT A(int x, int y); void B(void); }\n"
           "interface IBar : IFoo { UINT C([in] const int *p, [out] int **q, int r); }")
    flat = comvtbl.flatten(comvtbl.parse([idl]))
    check(flat["IBar"] == [("QueryInterface", 2), ("AddRef", 0), ("Release", 0), ("A", 2), ("B", 0), ("C", 3)],
          "IDL: herencia resuelta y parámetros contados")
    check([m for m, _ in flat["IBar"]].index("C") * 8 == 0x28, "IDL: C en el desplazamiento 0x28")

    com = {"IFoo": flat["IBar"], "IBaz": flat["IUnknown"] + [("X", 1), ("Y", 1)]}
    res = d3dcalls.classify({"g1": [(0x18, 2), (0x28, 3), (0x18, 2)], "g2": [(0x18, 1), (0x20, 1)],
                             "g3": [(0x18, 9), (0x20, 0)], "g4": [(0x18, 2)]}, com, ["IFoo", "IBaz"])
    check(res["g1"][:2] == ("asignado", ["IFoo"]), "d3dcalls: desplazamiento y nº de argumentos -> IFoo")
    check(res["g2"][:2] == ("asignado", ["IBaz"]), "d3dcalls: mismo desplazamiento, otros argumentos -> IBaz")
    check(res["g3"][0] == "ninguno" and res["g4"][0] == "pocos métodos", "d3dcalls: sin encaje o con un solo método, sin asignar")
    check(d3dcalls.group_key(0x10, "*(param_1+0x30)", {0x10: {"GXBS::Ctx"}}) == "this:GXBS::Ctx:*(param_1+0x30)",
          "d3dcalls: un campo de this se agrupa por clase")

    d3d_rows = [{"funcion": "140001000", "nombre": "FUN_140001000", "interfaz": "ID3D11Device", "metodo": "CreateTexture2D"},
                {"funcion": "140002000", "nombre": "FUN_140002000", "interfaz": "ID3D11DeviceContext", "metodo": "DrawIndexed"}]
    vt_rows = [{"clase": "GXBS::GXTexture2D", "destino": "140001000", "ranura": "4"}]
    entries = engine_map.build(d3d_rows, vt_rows, {0x140001000: (0x800010000, "alta", "x")},
                               {0x800010000: (0x800020000, "media", "y")})
    tex = next(e for e in entries if e["pc"] == 0x140001000)
    check(tex["cats"] == ["Texturas"] and tex["conf"] == "media", "engine_map: categoría y confianza de la cadena")
    md = engine_map.render(entries, {"BB": "941f"})
    check("GXBS::GXTexture2D[4]" in md and "`0x20000` (media)" in md and "## Draws y dispatch" in md,
          "engine_map: tabla con clase, ranura y vaddr de BB")

    with tempfile.TemporaryDirectory() as tmp:
        check_gxmap(tmp)
        check_cg2map(tmp)

    print("\ntodo bien")
    return 0


if __name__ == "__main__":
    sys.exit(main())
