#!/bin/bash
# Prueba del modo en línea (#66): el servidor de prueba (tools/online/mock_server.py) y la partida del Sueño, eligiendo «en línea»
# en el menú de red que sale al continuar. Sin gráfica (--warp --no-draw). Unos 100 s.
# Uso: host/test/online.sh [opciones de bbnative]     registro del juego: out-test/online.log; el del servidor: out-test/mock.log
here=$(dirname "$0"); . "$here/env.sh"
port=${BB_ONLINE_PORT:-18080}
rm -f "$BB_OUT/online.log" "$BB_OUT/mock.sqlite3"
python3 -I "$repo/tools/online/mock_server.py" --port "$port" --db "$BB_OUT/mock.sqlite3" > "$BB_OUT/mock.log" 2>&1 &
mock=$!
trap 'kill $mock 2>/dev/null' EXIT
nap 1
# Del título a continuar, como siempre, pero con «arriba» antes del último ✕: el cursor del menú de red empieza en la opción
# guardada en la partida, que en las copias de prueba es «sin conexión». Los ✕ de después pasan las pantallas de noticias.
"$here/close.sh" && "$here/live.sh" dream 1200 --check --warp --no-draw --online "http://127.0.0.1:$port" \
    --input "5:cross,24:cross,27:cross,30:cross,33:cross,37:cross,39:up,41:cross,50:cross,55:cross" "$@" || exit 1
for _ in $(seq 60); do grep -aq 'm21_00_00_00.msb' "$log" && break; nap 1; done
nap 15
"$here/close.sh"
ol=$BB_OUT/online.log
asked=$(grep -a 'HTTP >>' "$ol" | grep -o '/bb/[a-z_]*/[a-z_]*' | sort -u | wc -l)
again=$(grep -a 'HTTP >>' "$ol" | grep -o '/bb/[a-z_]*/[a-z_]*' | sort | uniq -d | grep -v 'basic_utils/login' | tr '\n' ' ')
failed=$(grep -ac 'FALLO DE CONEXIÓN' "$ol")
echo "menú: $(grep -a 'menú de red' "$ol" | tail -1 | sed 's/.*elige //'); login: $(grep -ac 'basic_utils/login' "$ol"); peticiones distintas: $asked;" \
     "repetidas: ${again:-ninguna}; sin conexión con el servidor: $failed; $(grep -a 'FrpgNetSysStep: STEP' "$ol" | tail -1 | sed 's/.*: //')"
grep -aq 'm21_00_00_00.msb' "$log" && grep -aq 'elige EN LÍNEA' "$ol" && grep -aq 'STEP_Update' "$ol" && ! grep -aq 'STEP_OfflineWait' "$ol" &&
    [ "$failed" = 0 ] && [ -z "$again" ] && [ "$asked" -ge 5 ] && ! grep -aq "$gone\|== FALLO" "$log" || exit 1
echo "todo bien"
