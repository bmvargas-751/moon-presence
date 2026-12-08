#!/usr/bin/env python3
"""La tira de una prueba con --hitches: una miniatura por segundo (out/timeline), con los tirones y las cargas marcados.

Uso: python3 -I host/test/timeline.py [carpeta de salida] [--around]
  sin --around: hojas de 120 s, timeline-1.png, timeline-2.png…
  --around: una fila por tirón, del segundo de antes a los dos de después, en tirones.png
Las hojas van a la misma carpeta de salida (por defecto, out-test).
"""
import os
import re
import sys

from PIL import Image, ImageDraw

W, H = 240, 135
LOAD = re.compile(r"^\s*([\d.]+) hilo \d+ «CSChrThread0» creado")
SLOW = re.compile(r"^\s*([\d.]+) tirón: ([\d.]+) ms")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    out = args[0] if args else os.path.expanduser("~/bb-work/host/out-test")
    frames = {}
    for name in os.listdir(os.path.join(out, "timeline")):
        if name.endswith(".bmp") and name[:-4].isdigit():
            frames[int(name[:-4])] = os.path.join(out, "timeline", name)
    if not frames:
        sys.exit("sin miniaturas: hace falta --hitches")
    slow, loads = {}, set()
    with open(os.path.join(out, "run.log"), encoding="utf-8", errors="replace") as log:
        for line in log:
            if m := SLOW.match(line):
                t = int(float(m[1]))
                slow[t] = max(slow.get(t, 0), float(m[2]))
            elif m := LOAD.match(line):
                loads.add(int(float(m[1])))

    def tile(t):
        im = Image.new("RGB", (W, H), (40, 40, 40))
        if t in frames:
            im.paste(Image.open(frames[t]).convert("RGB").resize((W, H)))
        d = ImageDraw.Draw(im)
        label = f"{t} s"
        if t in loads:
            label += " carga"
            d.rectangle([0, 0, W - 1, H - 1], outline=(255, 210, 0), width=4)
        if t in slow:
            label += f" {slow[t]:.0f} ms"
            d.rectangle([2, 2, W - 3, H - 3], outline=(255, 40, 40), width=4)
        d.rectangle([0, 0, 8 + 7 * len(label), 16], fill=(0, 0, 0))
        d.text((4, 2), label, fill=(255, 255, 255))
        return im

    if "--around" in sys.argv:
        rows = [t for t in sorted(slow) if t >= 10]  # el arranque, aparte
        sheet = Image.new("RGB", (W * 4, H * len(rows)))
        for r, t in enumerate(rows):
            for c, s in enumerate(range(t - 1, t + 3)):
                sheet.paste(tile(s), (c * W, r * H))
        path = os.path.join(out, "tirones.png")
        sheet.save(path)
        print(path)
        return
    last = max(frames)
    for page, start in enumerate(range(0, last + 1, 120), 1):
        sheet = Image.new("RGB", (W * 12, H * 10))
        for i, t in enumerate(range(start, min(start + 120, last + 1))):
            sheet.paste(tile(t), ((i % 12) * W, (i // 12) * H))
        path = os.path.join(out, f"timeline-{page}.png")
        sheet.save(path)
        print(path)


main()
