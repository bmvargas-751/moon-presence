#!/usr/bin/env python3
"""Genera docs/engine-map.md: el backend de GX de DS3 PC con su pareja en DS3 PS4 y en BB.

Junta:
  - las llamadas a D3D11/DXGI de cada función de DS3 PC (llamadas.tsv de d3dcalls.py);
  - las vtables de DS3 PC (vtables.tsv de ExportFeatures.java), que dan clase y ranura;
  - los pares DS3 PC <-> DS3 PS4 y DS3 PS4 <-> BB (pairs.tsv de gxmap.py).

Cada función que llama a D3D11 (directamente) cae en una o más categorías de la puerta 2b
según los métodos que llama. La confianza de la cadena PC -> BB es la más baja de sus dos
pares. Solo escribe direcciones, nombres y cifras: nada de código.

Direcciones: PC como RVA (dirección de Ghidra - 0x140000000); PS4 como vaddr del ELF
(dirección de Ghidra - 0x800000000).

Uso:
  python3 -I engine_map.py --d3d d3d/llamadas.tsv --pc-vtables pc/vtables.tsv \\
      --pc-ps4 map/pc-ps4/pairs.tsv --ps4-bb map/ps4-bb/pairs.tsv \\
      --hashes "DS3 PC=ef5e…,DS3 PS4=d5b7…,BB=941f…" --out docs/engine-map.md
"""
import argparse
import collections
import csv
import sys

csv.field_size_limit(1 << 30)

PC_BASE, PS4_BASE = 0x140000000, 0x800000000
CONF = {"alta": 3, "media": 2, "baja": 1}

# Categorías de la puerta 2b por método COM (Interfaz::Método, o *::Método).
CATEGORIES = [
    ("Texturas", ("CreateTexture1D", "CreateTexture2D", "CreateTexture3D", "CreateShaderResourceView",
                  "CreateUnorderedAccessView", "UpdateSubresource", "CopyResource", "CopySubresourceRegion",
                  "GenerateMips", "PSSetShaderResources", "VSSetShaderResources", "CSSetShaderResources")),
    ("Búferes", ("CreateBuffer", "Map", "Unmap", "IASetVertexBuffers", "IASetIndexBuffer",
                 "VSSetConstantBuffers", "PSSetConstantBuffers", "CSSetConstantBuffers", "GSSetConstantBuffers",
                 "HSSetConstantBuffers", "DSSetConstantBuffers")),
    ("Shaders", ("CreateVertexShader", "CreatePixelShader", "CreateComputeShader", "CreateGeometryShader",
                 "CreateHullShader", "CreateDomainShader", "CreateInputLayout", "VSSetShader", "PSSetShader",
                 "CSSetShader", "GSSetShader", "HSSetShader", "DSSetShader", "IASetInputLayout")),
    ("Estados", ("CreateBlendState", "CreateDepthStencilState", "CreateRasterizerState", "CreateSamplerState",
                 "OMSetBlendState", "OMSetDepthStencilState", "RSSetState", "PSSetSamplers", "VSSetSamplers",
                 "CSSetSamplers", "IASetPrimitiveTopology")),
    ("Render targets", ("CreateRenderTargetView", "CreateDepthStencilView", "OMSetRenderTargets",
                        "OMSetRenderTargetsAndUnorderedAccessViews", "ClearRenderTargetView",
                        "ClearDepthStencilView", "RSSetViewports", "RSSetScissorRects")),
    ("Draws y dispatch", ("Draw", "DrawIndexed", "DrawInstanced", "DrawIndexedInstanced", "DrawAuto",
                          "DrawIndexedInstancedIndirect", "DrawInstancedIndirect", "Dispatch", "DispatchIndirect")),
    ("Presentación y dispositivo", ("Present", "ResizeBuffers", "GetBuffer", "CreateSwapChain",
                                    "CreateDeferredContext", "ExecuteCommandList", "FinishCommandList", "Flush",
                                    "GetDesc", "SetGammaCurve", "SetFullscreenState", "GetFullscreenState")),
]


def read_tsv(path):
    with open(path, encoding="utf-8", newline="") as fh:
        return list(csv.DictReader(fh, delimiter="\t", quoting=csv.QUOTE_NONE))


def load_pairs(path):
    out = {}
    if path:
        for row in read_tsv(path):
            out[int(row["a"], 16)] = (int(row["b"], 16), row["confianza"], row["motivo"])
    return out


def build(d3d_rows, pc_vtables, pc_ps4, ps4_bb):
    calls = collections.defaultdict(collections.Counter)
    names = {}
    for row in d3d_rows:
        f = int(row["funcion"], 16)
        calls[f][f"{row['interfaz']}::{row['metodo']}"] += 1
        names[f] = row["nombre"]
    slots = collections.defaultdict(list)
    for row in pc_vtables:
        slots[int(row["destino"], 16)].append((row["clase"], int(row["ranura"])))
    entries = []
    for f, cnt in calls.items():
        methods = {m.split("::", 1)[1] for m in cnt}
        cats = [c for c, ms in CATEGORIES if methods & set(ms)] or ["Otros"]
        where = sorted(set(slots.get(f, [])))
        ps4 = pc_ps4.get(f)
        bb = ps4_bb.get(ps4[0]) if ps4 else None
        conf = None
        if ps4 and bb:
            conf = min((ps4[1], bb[1]), key=lambda c: CONF[c])
        entries.append(dict(pc=f, name=names[f], where=where, calls=cnt, cats=cats, ps4=ps4, bb=bb, conf=conf))
    return entries


def render(entries, hashes):
    lines = ["# Mapa del backend de GX: DS3 PC ↔ DS3 PS4 ↔ Bloodborne", "",
             "Generado con `tools/rosetta/engine_map.py`. Solo direcciones, nombres y cifras.", "",
             "| Binario | sha256 |", "|---|---|"]
    for k, v in hashes.items():
        lines.append(f"| {k} | `{v}` |")
    lines += ["", "Direcciones: DS3 PC como RVA (Ghidra − `0x140000000`); DS3 PS4 y BB como vaddr del ELF "
              "(Ghidra − `0x800000000`, ver `tools/ghidra/ps4flat.py`). Confianza de la cadena = la más baja de "
              "los dos pares.", ""]
    by_cat = collections.defaultdict(list)
    for e in entries:
        for c in e["cats"]:
            by_cat[c].append(e)
    order = [c for c, _ in CATEGORIES] + ["Otros"]
    lines += ["## Resumen", "", "| Categoría | Funciones de PC con llamadas a D3D11 | Con pareja en DS3 PS4 | Con pareja en BB |",
              "|---|---|---|---|"]
    for c in order:
        es = by_cat.get(c, [])
        if es:
            lines.append(f"| {c} | {len(es)} | {sum(1 for e in es if e['ps4'])} | {sum(1 for e in es if e['bb'])} |")
    for c in order:
        es = by_cat.get(c, [])
        if not es:
            continue
        lines += ["", f"## {c}", "", "| DS3 PC (RVA) | Clase y ranura | Llamadas a D3D11/DXGI | DS3 PS4 | BB | Confianza |",
                  "|---|---|---|---|---|---|"]
        for e in sorted(es, key=lambda e: (e["where"][0][0] if e["where"] else "~", e["pc"])):
            where = ", ".join(f"{cl}[{s}]" for cl, s in e["where"][:3]) or e["name"]
            if len(e["where"]) > 3:
                where += f" (+{len(e['where']) - 3})"
            calls = ", ".join(f"{m}×{n}" if n > 1 else m for m, n in sorted(e["calls"].items()))
            ps4 = f"`{e['ps4'][0] - PS4_BASE:#x}` ({e['ps4'][1]})" if e["ps4"] else "—"
            bb = f"`{e['bb'][0] - PS4_BASE:#x}` ({e['bb'][1]})" if e["bb"] else "—"
            lines.append(f"| `{e['pc'] - PC_BASE:#x}` | {where} | {calls} | {ps4} | {bb} | {e['conf'] or '—'} |")
    return "\n".join(lines) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--d3d", required=True)
    ap.add_argument("--pc-vtables", required=True)
    ap.add_argument("--pc-ps4")
    ap.add_argument("--ps4-bb")
    ap.add_argument("--hashes", default="")
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)
    hashes = dict(kv.split("=", 1) for kv in args.hashes.split(",") if "=" in kv)
    entries = build(read_tsv(args.d3d), read_tsv(args.pc_vtables), load_pairs(args.pc_ps4), load_pairs(args.ps4_bb))
    with open(args.out, "w", encoding="utf-8") as fh:
        fh.write(render(entries, hashes))
    full = sum(1 for e in entries if e["bb"])
    print(f"{len(entries)} funciones de PC con llamadas a D3D11; {full} con pareja hasta BB -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
