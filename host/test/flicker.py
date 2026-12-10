"""Parpadeos: fotogramas sueltos que no se parecen a sus vecinos (A B A), en la mitad de abajo de cada captura.
Uso: flicker.py carpeta [cuántos]     (carpeta: out-test/burst, de «pad.sh … burst»)
Puntuación: lo que se aleja el fotograma de sus dos vecinos menos lo que se alejan ellos entre sí. Por encima de 0, sospechoso.
Brillos: píxeles casi blancos de la mitad de abajo (los destellos del agua). Una caída suelta: menos de 1/2,5 de los dos vecinos."""
import os, struct, sys
bright = []
def gray(p):
    d = open(p, 'rb').read(); w, h = struct.unpack_from('<ii', d, 18); px = d[54:]
    rows = range(-h // 2, -h, 2) if h < 0 else range(0, h // 2, 2)  # las del host van de arriba abajo (alto negativo)
    v = [sum(px[(y * w + x) * 4:(y * w + x) * 4 + 3]) for y in rows for x in range(0, w, 2)]
    bright.append(sum(x > 240 for x in v))
    return v
def dist(a, b): return sum(abs(x - y) for x, y in zip(a, b)) / len(a)
folder = sys.argv[1]
names = sorted(f for f in os.listdir(folder) if f.endswith('.bmp'))
g = [gray(os.path.join(folder, f)) for f in names]
rows = []
for i in range(1, len(g) - 1):
    a, b, c = dist(g[i - 1], g[i]), dist(g[i], g[i + 1]), dist(g[i - 1], g[i + 1])
    rows.append((min(a, b) - c, names[i], a, b, c))
rows.sort(reverse=True)
print(f"{len(names)} fotogramas; {sum(r[0] > 0 for r in rows)} sospechosos")
for s, n, a, b, c in rows[:int(sys.argv[2]) if len(sys.argv) > 2 else 8]:
    print(f"{n}  {s:7.2f}  (antes {a:.2f}, después {b:.2f}, entre vecinos {c:.2f})")
dips = [f"{names[i][:-4]} ({bright[i - 1]} > {bright[i]} < {bright[i + 1]})" for i in range(1, len(names) - 1)
        if min(bright[i - 1], bright[i + 1]) >= 30 and bright[i] * 2.5 < min(bright[i - 1], bright[i + 1])]
print(f"brillos: {sum(min(bright[i - 1], bright[i + 1]) >= 30 for i in range(1, len(names) - 1))} fotogramas con brillos a los dos lados; {len(dips)} caídas sueltas" + (": " + ", ".join(dips) if dips else ""))
