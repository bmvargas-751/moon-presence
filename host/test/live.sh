#!/bin/bash
# Abre una prueba en vivo y espera a estar dentro. Se maneja con step.sh y se cierra con close.sh.
# Uso: host/test/live.sh dream|zone|zoneN|new|same SEGUNDOS|open [opciones de bbnative]
#   open: sin límite y con sonido, para que el usuario la coja con el mando (#58); se cierra con la ventana o close.sh
# Freno: tras una caída de la gráfica solo abre con --warp, hasta que pase «trip.sh --check --warp --no-draw».
# Con 3 caídas en un día, ni así: rodeo, anotarlo en el issue y seguir. BRAKE=off, solo si lo pide el usuario.
#   dream: copia de la partida del Sueño; zone, zone2…: copia de una partida del usuario más avanzada (user-zone,
#   user-zone2…; la hace él con cp); new: sin datos de guardado, parado en el arranque; same: la copia que haya
# La ventana se abre en el segundo monitor, si lo hay (MONITOR=1, en el principal)
. "$(dirname "$0")/env.sh"
save=$1 secs=$2; shift 2 || exit 1
running bbtest && { echo "ya hay una prueba abierta" >&2; exit 1; }
note_crash
case " $* " in
    *" --warp "*) ;;
    *)  if [ "${BRAKE:-on}" = on ]; then
            [ "$(grep -c "^$(date +%F) caída" "$crashes" 2>/dev/null)" -ge 3 ] 2>/dev/null && { echo "freno: 3 caídas hoy. Rodeo, anotarlo en el issue y seguir" >&2; exit 3; }
            tail -1 "$crashes" 2>/dev/null | grep -q caída && { echo "freno: la última prueba tiró la gráfica. Antes, host/test/trip.sh --check --warp --no-draw" >&2; exit 3; }
        fi
        touch "$BB_OUT/on-gpu" ;;
esac
input=(--input "$keys") until=4
case $save in
    dream) rm -rf "$BB_USER"; cp -r "$work/user-dream" "$BB_USER" ;;
    zone|zone[0-9]*) [ -d "$work/user-$save" ] || { echo "no está $work/user-$save" >&2; exit 1; }
        rm -rf "$BB_USER"; cp -r "$work/user-$save" "$BB_USER" ;;
    new) rm -rf "$BB_USER"; mkdir "$BB_USER"; input=() until=1 ;;
    same) ;;
    *) echo "partida desconocida: $save" >&2; exit 1 ;;
esac
rm -rf "$log" "$BB_OUT/pad.txt" "$BB_OUT"/slow-*.bmp "$BB_OUT/timeline" "$BB_OUT/burst"
if [ "$secs" = open ]; then run=("$repo/host/run.sh"); else run=(timeout $((secs + 40)) "$repo/host/run.sh" --seconds "$secs" --mute); fi
nohup "${run[@]}" --live --monitor "${MONITOR:-2}" "${input[@]}" "$@" >/dev/null 2>&1 &
for _ in $(seq 90); do
    nap 1
    grep -aq "salud: $until[0-9] s" "$log" 2>/dev/null || continue
    [ "$secs" = open ] && echo "abierta: con la ventana delante, el mando de Xbox la maneja; Back + LB marca un fallo; se cierra con la ventana"
    exit 0
done
echo "el juego no arranca; registro en $log" >&2; exit 1
