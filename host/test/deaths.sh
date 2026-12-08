#!/bin/bash
# Prueba de memoria: viaja del Sueño a la clínica y deja que la bestia mate al personaje N veces (cerca de 1 min cada una).
# Tras cada recarga, 10 s quieto en la lámpara y una línea de la telemetría. Uso: host/test/deaths.sh [N] [opciones de bbnative]
# Tabla: out-test/deaths.csv (la cabecera de telemetry.csv, con la muerte delante)
# Con IDLE=s, tras la última muerte sigue s segundos quieto en la lámpara, con una línea por minuto (muerte «q1», «q2»…)
here=$(dirname "$0"); . "$here/env.sh"
deaths=${1:-10}; shift
table=$BB_OUT/deaths.csv
bad() { grep -aq "$gone\|== FALLO" "$log"; }
fail() { echo "MAL: $1"; "$here/close.sh"; exit 1; }
go() { bad || COLS=3 timeout 100 "$here/step.sh" "$@" >/dev/null 2>&1; }
loads() { grep -ac '«CSChrThread0» creado' "$log"; }  # cada carga del mundo: viaje, muerte o partida
settle() { go "- - 10000"; echo "$1,$(tail -1 "$BB_OUT/telemetry.csv")" >> "$table"; }
"$here/close.sh" && "$here/live.sh" dream $((deaths * 150 + ${IDLE:-0} + 300)) "$@" || exit 1

# Como trip.sh: a la lápida y a la clínica
loaded() { grep -aq 'm21_00_00_00.msb' "$log"; }
for _ in 1 2 3; do  # si el título se come una pulsación, otra
    for _ in $(seq 15); do loaded && break 2; nap 1; done
    go "- cross 150"
done
for _ in $(seq 30); do loaded && break; nap 1; done; nap 15
go "w - 800" "d - 450" "- - 400" "w - 500" "w - 400" "- - 500"
for _ in 1 2 3; do
    go "- cross 150" "- - 2500" "- cross 150" "- - 8000"
    { bad || grep -aq '/map/m24_01_00_00/' "$log"; } && break
    go "sd - 250" "d - 200" "- - 500"
done
grep -aq '/map/m24_01_00_00/' "$log" || fail "no viaja a la clínica"
go "- - 12000"
echo "death,$(head -1 "$BB_OUT/telemetry.csv")" > "$table"
settle 0

for i in $(seq "$deaths"); do
    before=$(loads)
    python3 -I "$here/walk.py" -198,164.5 -194,165 -191,162.5 -191,158 -190,153 -190,148 >/dev/null  # si la bestia lo tumba antes, da igual
    for _ in $(seq 120); do [ "$(loads)" -gt "$before" ] && break; bad && fail "el juego se ha caído"; nap 1; done
    [ "$(loads)" -gt "$before" ] || fail "la bestia no lo mata (muerte $i)"
    go "- - 8000"  # la recarga
    settle "$i"
done
for m in $(seq $((${IDLE:-0} / 60))); do go "- - 50000"; settle "q$m"; done
"$here/close.sh"
bad && fail "el juego se ha caído"
python3 -I - "$table" <<'P'
import csv, sys
rows = list(csv.DictReader(open(sys.argv[1])))
cols = ["ws_mb", "private_mb", "guest_mb", "heaps_mb", "gpu_mb", "buffers", "textures", "views", "handles"]
print("muerte " + " ".join(f"{c:>10}" for c in cols))
for r in rows:
    print(f"{r['death']:>6} " + " ".join(f"{r[c] or '-':>10}" for c in cols))
if len(rows) > 3:
    dead = [r for r in rows if r["death"].isdigit()]
    a, b = dead[min(2, len(dead) - 1)], dead[-1]
    n = int(b["death"]) - int(a["death"])
    if n > 0:
        print(f"de la muerte {a['death']} a la {b['death']}: " + ", ".join(f"{c} {(float(b[c]) - float(a[c])) / n:+.1f}" for c in cols if a[c] and b[c]) + " por muerte")
    if rows[-1] is not b:
        q = rows[-1]
        print(f"quieto, de la muerte {b['death']} a {q['death']}: " + ", ".join(f"{c} {float(q[c]) - float(b[c]):+.1f}" for c in cols if q[c] and b[c]))
P
