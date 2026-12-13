"""¿Crece la memoria del host con cada carga? (#16)  Sale con 1 si pasa del límite.
Uso: leak.py CARPETA [MB por carga, 40 por defecto]     CARPETA: la de telemetry.csv y run.log (out-test)
Pendiente de la memoria privada menos la de la gráfica, que sube y baja con lo que haya en pantalla, frente a las cargas del
mundo («CSChrThread0»), desde el segundo 300. Con menos de 6 cargas no se juzga."""
import csv
import re
import sys


def slope(x, y):
    mx, my = sum(x) / len(x), sum(y) / len(y)
    return sum((a - mx) * (b - my) for a, b in zip(x, y)) / sum((a - mx) ** 2 for a in x)


out, limit = sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 40
rows = [r for r in csv.DictReader(open(out + "/telemetry.csv")) if r.get("private_mb") and int(r["t_s"]) >= 300]
with open(out + "/run.log", "rb") as f:
    loads = [float(re.match(rb"\s*([0-9.]+)", line)[1]) for line in f if "«CSChrThread0» creado".encode() in line]
seen = [sum(t <= int(r["t_s"]) for t in loads) for r in rows]
if not rows or seen[-1] - seen[0] < 6:
    print("fuga: muy pocas cargas para medirla")
    sys.exit(0)
mb = slope(seen, [float(r["private_mb"]) - float(r["gpu_mb"]) for r in rows])
fog = max(int(r.get("fog_copies") or 0) for r in rows)
bad = mb > limit or fog > 4
print(f"{'MAL: ' if bad else ''}memoria privada sin la gráfica, {mb:+.0f} MB por carga en {seen[-1] - seen[0]} cargas (límite {limit:.0f}); copias de la niebla vivas, {fog} como mucho")
sys.exit(bad)
