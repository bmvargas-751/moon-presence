#!/bin/bash
# Abre una prueba en vivo y espera a estar dentro. Se maneja con step.sh y se cierra con close.sh.
# Uso: host/test/live.sh dream|new|same SEGUNDOS [opciones de bbnative]
#   dream: copia de la partida del Sueño; new: sin datos de guardado, parado en el arranque; same: la copia que haya
. "$(dirname "$0")/env.sh"
save=$1 secs=$2; shift 2 || exit 1
running bbtest && { echo "ya hay una prueba abierta" >&2; exit 1; }
input=(--input "$keys") until=4
case $save in
    dream) rm -rf "$BB_USER"; cp -r "$work/user-dream" "$BB_USER" ;;
    new) rm -rf "$BB_USER"; mkdir "$BB_USER"; input=() until=1 ;;
    same) ;;
    *) echo "partida desconocida: $save" >&2; exit 1 ;;
esac
rm -f "$log" "$BB_OUT/pad.txt"
nohup timeout $((secs + 40)) "$repo/host/run.sh" --seconds "$secs" --mute --live "${input[@]}" "$@" >/dev/null 2>&1 &
for _ in $(seq 90); do nap 1; grep -aq "salud: $until[0-9] s" "$log" 2>/dev/null && exit 0; done
echo "el juego no arranca; registro en $log" >&2; exit 1
