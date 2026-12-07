#!/bin/bash
# Prueba corta: carga la partida del Sueño, va a la lápida y viaja a la clínica (unos 100 s). Se comprueba en el registro.
# Uso: host/test/trip.sh [opciones de bbnative]     capturas: out-test/walk.png (Sueño) y live.png (clínica)
here=$(dirname "$0"); . "$here/env.sh"
bad() { grep -aq '887a\|== FALLO' "$log"; }
go() { bad || COLS=3 timeout 100 "$here/step.sh" "$@" >/dev/null 2>&1; }
"$here/close.sh" && "$here/live.sh" dream 1200 "$@" || exit 1
grep -aq 'm21_00_00_00.msb' "$log" || go "- cross 150"
for _ in $(seq 40); do grep -aq 'm21_00_00_00.msb' "$log" && break; nap 1; done; nap 15
go "w - 800" "d - 450" "- - 400" "w - 500" "w - 400" "- - 500"; cp "$BB_OUT/live.png" "$BB_OUT/walk.png"
for _ in 1 2 3; do
    go "- cross 150" "- - 2500" "- cross 150" "- - 8000"
    { bad || grep -aq '/map/m24_01_00_00/' "$log"; } && break
    go "sd - 250" "d - 200" "- - 500"
done
go "- - 12000" "- - 5000" "w - 600" "- - 2000"
"$here/close.sh"
crashes=$(grep -ac '887a\|== FALLO' "$log") clinic=$(grep -ac '/map/m24_01_00_00/' "$log")
skipped=$(grep -a 'dibujos por fotograma, ' "$log" | grep -v Scaleform | grep -vc ' 0 saltados')
echo "caídas $crashes; archivos de la clínica $clinic; $(grep -a 'salud:' "$log" | tail -1 | grep -o '[0-9.]* por segundo'); tramos con dibujos saltados $skipped"
[ "$crashes" = 0 ] && [ "$clinic" -gt 0 ] && echo "todo bien"
