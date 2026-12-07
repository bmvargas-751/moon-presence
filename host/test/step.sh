#!/bin/bash
# Manda órdenes al juego en vivo, una por argumento (las de host/pad.sh), y junta las capturas en out-test/live.png.
# Uso: [COLS=4] [DIV=4] host/test/step.sh "w - 800" "- cross 150" "- - 300 90 0" …     DIV: reducción de cada captura
. "$(dirname "$0")/env.sh"
i=0 shots=()
set -f
for c in "$@"; do "$repo/host/pad.sh" $c || break; cp "$BB_OUT/live.bmp" "$BB_OUT/step$i.bmp"; shots+=("$BB_OUT/step$i.bmp"); i=$((i + 1)); done
[ $i -gt 0 ] && python3 -I "$repo/host/test/sheet.py" "$BB_OUT/live.png" "${COLS:-4}" "${DIV:-4}" "${shots[@]}"
grep -a "== FALLO\|$gone\|el juego lee" "$log" | tail -3 | cut -c1-170
[ $i -eq $# ]
