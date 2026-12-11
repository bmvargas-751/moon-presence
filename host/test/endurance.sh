#!/bin/bash
# Resistencia en movimiento (#16): vueltas de unos 3 min durante HOURS horas (4 por defecto), con la partida del Sueño.
# Cada vuelta: de la clínica al Sueño por la lámpara y de vuelta por la lápida (dos cargas), anda hacia la bestia
# atacando y rodando hasta que lo mata (otra carga), y apunta la telemetría en la lámpara: siempre en el mismo sitio,
# para comparar los recursos al volver a la misma zona.
# Uso: HOURS=4 host/test/endurance.sh [opciones de bbnative]      tabla: out-test/endurance.csv
here=$(dirname "$0"); . "$here/env.sh"
hours=${HOURS:-4}
table=$BB_OUT/endurance.csv
bad() { grep -aq "$gone\|== FALLO" "$log"; }
fail() { echo "MAL: $1 (vuelta $lap)"; "$here/close.sh"; exit 1; }
go() { bad || COLS=3 timeout 100 "$here/step.sh" "$@" >/dev/null 2>&1; }
loads() { grep -ac '«CSChrThread0» creado' "$log"; }  # cada carga del mundo: viaje, muerte o partida
wait_load() {  # hasta que haya más cargas que $1
    for _ in $(seq 120); do [ "$(loads)" -gt "$1" ] && return 0; bad && fail "el juego se ha caído"; nap 1; done
    return 1
}
to_clinic() {  # desde la llegada al Sueño, como trip.sh: a la lápida y a la clínica
    local before
    before=$(loads)
    go "w - 800" "d - 450" "- - 400" "w - 500" "w - 400" "- - 500"
    for _ in 1 2 3; do
        go "- cross 150" "- - 2500" "- cross 150" "- - 8000"
        [ "$(loads)" -gt "$before" ] && break
        go "sd - 250" "d - 200" "- - 500"
    done
    wait_load "$before" || fail "no viaja a la clínica"
    go "- - 12000"
}
lap=0
"$here/close.sh" && "$here/live.sh" dream $((hours * 3600 + 600)) "$@" || exit 1
loaded() { grep -aq 'm21_00_00_00.msb' "$log"; }
for _ in 1 2 3; do  # si el título se come una pulsación, otra
    for _ in $(seq 15); do loaded && break 2; nap 1; done
    go "- cross 150"
done
for _ in $(seq 30); do loaded && break; nap 1; done; nap 15
to_clinic
echo "lap,$(head -1 "$BB_OUT/telemetry.csv")" > "$table"
end=$((SECONDS + hours * 3600))
while [ $SECONDS -lt $end ]; do
    lap=$((lap + 1))
    go "- - 10000"
    echo "$lap,$(tail -1 "$BB_OUT/telemetry.csv")" >> "$table"
    # Lámpara: «Regresar al sueño del cazador» y, en el Sueño, otra vez a la clínica
    before=$(loads)
    go "- cross 150" "- - 1500" "- cross 150" "- - 3000"
    wait_load "$before" || fail "la lámpara no lleva al Sueño"
    go "- - 10000"
    to_clinic
    # Hacia la bestia, con golpes y volteretas, hasta que lo mata
    before=$(loads)
    python3 -I "$here/walk.py" -198,164.5 -194,165 >/dev/null
    for _ in $(seq 40); do
        [ "$(loads)" -gt "$before" ] && break
        go "- r1 150" "- - 600" "w circle,tap 700" "- r1 150" "- - 600"
        python3 -I "$here/walk.py" -191,158 -190,148 >/dev/null
    done
    wait_load "$before" || fail "la bestia no lo mata"
    go "- - 8000"
done
"$here/close.sh"
bad && fail "el juego se ha caído"
python3 -I - "$table" <<'P'
import csv, sys
rows = list(csv.DictReader(open(sys.argv[1])))
cols = ["private_mb", "guest_mb", "heaps_mb", "gpu_mb", "buffers", "textures", "views", "shaders_created", "handles"]
print(f"{len(rows)} vueltas")
for r in rows[:3] + rows[-3:]:
    print(f"{r['lap']:>5} " + " ".join(f"{c} {r[c] or '-'}" for c in cols))
if len(rows) > 6:
    a, b = rows[2], rows[-1]
    n = int(b["lap"]) - int(a["lap"])
    print(f"de la vuelta {a['lap']} a la {b['lap']}: " + ", ".join(f"{c} {(float(b[c]) - float(a[c])) / n:+.2f}" for c in cols if a[c] and b[c]) + " por vuelta")
P
