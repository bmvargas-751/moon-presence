#!/bin/sh
# Puerta de la fase 4: continúa la partida guardada y deja el juego girando N minutos (30 por defecto).
# Mira fallos, fotogramas y crecimiento de memoria. Trabaja sobre una copia en ~/bb-work/host-gate4.
# Uso: host/gate4.sh [MINUTOS]   (hace falta una partida en ~/bb-work/host/user)
here=$(cd "$(dirname "$0")" && pwd)
src=${BB_HOST:-$HOME/bb-work/host} dir=$HOME/bb-work/host-gate4 min=${1:-30}
rm -rf "$dir"; mkdir -p "$dir"
cp -r "$src/bbnative.exe" "$src/modules" "$src/user" "$dir/"
BB_HOST=$dir "$here/run.sh" --seconds $((min * 60 + 60)) \
    --input 5:cross,24:cross,27:cross,30:cross,33:cross > /dev/null 2>&1
echo "código $? (4 = llegó al final)"
log=$dir/out/run.log
echo "fallos: $(grep -c '== FALLO' "$log"); avisos: $(grep -c 'AVISO\|GPU: la cola\|GPU: paquete raro' "$log"); archivos de mapa: $(grep -c 'abrir.*map/m' "$log")"
grep ' salud: ' "$log" | sed 's/.*salud: //' | awk -F'[ (]+' '
    { s=$1+0; fps=$5+0 } s>=60 { n++; sum+=fps; if (!min || fps<min) min=fps }
    s>=120 && !first { first=$0 } { last=$0 }
    END { printf "fotogramas por segundo: media %.2f, mínimo %.1f\na los 2 min: %s\nal final:    %s\n", sum/n, min, first, last }'
