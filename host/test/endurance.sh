#!/bin/bash
# Resistencia en movimiento (#16): vueltas de unos 3 min durante HOURS horas (4 por defecto), con la partida del Sueño.
# Al empezar, del Sueño a la clínica por la lápida. Cada vuelta: anda hacia la bestia atacando y rodando hasta que lo
# mata, reaparece en la lámpara (una carga) y apunta ahí la telemetría: siempre en el mismo sitio, para comparar los
# recursos al volver a la misma zona. La lámpara no se usa: llegar a ella y elegir «Sí» no sale fiable (#16).
# Uso: HOURS=4 host/test/endurance.sh [opciones de bbnative]; MINUTES=10 para una prueba corta      tabla: out-test/endurance.csv
# Falla si la memoria del host crece más de LEAK_MB (40) por carga (leak.py).
here=$(dirname "$0"); . "$here/env.sh"
mins=${MINUTES:-$((${HOURS:-4} * 60))}
table=$BB_OUT/endurance.csv
bad() { grep -aq "$gone\|== FALLO" "$log"; }
fail() { echo "MAL: $1 (vuelta $lap)"; "$here/close.sh"; exit 1; }
go() { bad || COLS=3 timeout 100 "$here/step.sh" "$@" >/dev/null 2>&1; }
loads() { grep -ac '«CSChrThread0» creado' "$log"; }  # cada carga del mundo: viaje, muerte o partida
wait_load() {  # hasta que haya más cargas que $1, en $2 segundos (120 por defecto)
    for _ in $(seq "${2:-120}"); do [ "$(loads)" -gt "$1" ] && return 0; bad && fail "el juego se ha caído"; nap 1; done
    return 1
}
to_clinic() {  # desde el Sueño a la lámpara de la clínica: con su indicador de viaje (flow.py lamps, el de la lápida) o, si no, andando a la lápida como trip.sh
    local before
    before=$(loads)
    echo "flag 72102410 1" > "$BB_OUT/debug-cmd.txt"
    wait_load "$before" 40 && { go "- - 12000"; return; }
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
"$here/close.sh" && "$here/live.sh" dream $((mins * 60 + 600)) "$@" || exit 1
loaded() { grep -aq 'm21_00_00_00.msb' "$log"; }
for _ in 1 2 3; do  # si el título se come una pulsación, otra
    for _ in $(seq 15); do loaded && break 2; nap 1; done
    go "- cross 150"
done
for _ in $(seq 30); do loaded && break; nap 1; done; nap 15
to_clinic
echo "lap,$(head -1 "$BB_OUT/telemetry.csv")" > "$table"
end=$((SECONDS + mins * 60))
while [ $SECONDS -lt $end ]; do
    lap=$((lap + 1))
    go "- - 10000"
    echo "$lap,$(tail -1 "$BB_OUT/telemetry.csv")" >> "$table"
    # Hacia la bestia, con golpes y volteretas, hasta que lo mata
    before=$(loads)
    python3 -I "$here/walk.py" -198,164.5 -194,165 >/dev/null 2>&1
    for _ in $(seq 40); do
        [ "$(loads)" -gt "$before" ] && break
        bad && fail "el juego se ha caído"
        go "- r1 150" "- - 600" "w circle,tap 700" "- r1 150" "- - 600"
        python3 -I "$here/walk.py" -191,158 -190,148 >/dev/null 2>&1
    done
    wait_load "$before" || fail "la bestia no lo mata"
    go "- - 8000"
done
"$here/close.sh"
bad && fail "el juego se ha caído"
python3 -I - "$table" <<'P'
import csv, sys
rows = list(csv.DictReader(open(sys.argv[1])))
cols = ["private_mb", "guest_mb", "heaps_mb", "gpu_mb", "buffers", "textures", "views", "shaders_created", "handles", "gfx_free_mb", "gfx_b_free_mb"]
print(f"{len(rows)} vueltas")
for r in rows[:3] + rows[-3:]:
    print(f"{r['lap']:>5} " + " ".join(f"{c} {r.get(c) or '-'}" for c in cols))
if len(rows) > 6:
    a, b = rows[2], rows[-1]
    n = int(b["lap"]) - int(a["lap"])
    print(f"de la vuelta {a['lap']} a la {b['lap']}: " + ", ".join(f"{c} {(float(b[c]) - float(a[c])) / n:+.2f}" for c in cols if a.get(c) and b.get(c)) + " por vuelta")
P
python3 -I "$here/leak.py" "$BB_OUT" "${LEAK_MB:-40}"  # sale con 1 si la memoria crece con cada carga
