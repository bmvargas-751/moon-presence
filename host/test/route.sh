#!/bin/bash
# Recorrido por puntos (#112). Uso: host/test/route.sh NOMBRE [opciones de bbnative]; KEEP=1 deja el juego abierto.
# Cada recorrido, en host/test/routes/NOMBRE.sh, abre su partida y usa: warp X Y Z GRADOS (salto del menú de depuración),
# play PARTIDA, wait_map MAPA, walk x,z… (walk.py), goto X Y Z (por la malla de navegación), door X Y Z, go (step.sh), roll, hit, look (vuelta de cámara),
# shot NOMBRE, flag N 0|1 (indicador de evento) y travel N / back (viajes del juego, con los indicadores de flow.py lamps). Capturas en out-test/route/NOMBRE.
# SECS: tope de cada partida abierta con play (1500 s por defecto).
here=$(cd "$(dirname "$0")" && pwd); . "$here/env.sh"
down='== FALLO\|== El juego lanza\|== __stack_chk_fail\|== El hilo principal ha terminado'  # caídas; «== Entrada…» es normal
name=$1; shift || { echo "uso: route.sh NOMBRE [opciones]; recorridos: $(ls "$here/routes" | sed 's/\.sh$//' | tr '\n' ' ')" >&2; exit 1; }
[ -f "$here/routes/$name.sh" ] || { echo "no está el recorrido $name" >&2; exit 1; }
dir=$BB_OUT/route/$name; rm -rf "$dir"; mkdir -p "$dir"
fail() { echo "MAL: $1 (captura: $dir/last.png)"; [ -n "$KEEP" ] || "$here/close.sh"; exit 1; }
go() { COLS=4 timeout 120 "$here/step.sh" "$@" >/dev/null 2>&1; cp "$BB_OUT/live.png" "$dir/last.png" 2>/dev/null; grep -aq "$gone\|$down" "$log" && fail "el juego se ha caído: $(grep -a "$down" "$log" | head -1 | cut -c1-160)"; return 0; }
where() { cat "$BB_OUT/player.txt"; }
warp() {
    local n; n=$(grep -ac 'debug: salto' "$log")
    echo "warp $*" > "$BB_OUT/debug-cmd.txt"
    for _ in $(seq 20); do go "- - 250"; [ "$(grep -ac 'debug: salto' "$log")" -gt "$n" ] && { go "- - 1000"; return 0; }; done
    fail "no salta a $*"
}
walk() { python3 -I "$here/walk.py" "$@" > "$dir/walk.txt" || fail "$(head -1 "$dir/walk.txt")"; }
goto() {  # goto X Y Z: el camino por la malla de navegación (tools/nav/navmesh.py); si se atasca, otro que evite ese punto
    local map x y z pts avoid= try
    for try in 1 2 3 4; do
        read -r map x y z _ < "$BB_OUT/player.txt"
        pts=$(python3 -I "$here/../../tools/nav/navmesh.py" path "$map" "$x,$y,$z" "$1,$2,$3" --avoid "$avoid" 2>/dev/null) || pts="$1,$3"  # sin malla: recto
        echo "goto $* (intento $try): $pts" >> "$dir/goto.txt"
        python3 -I "$here/walk.py" $pts > "$dir/walk.txt" && return 0
        avoid="$avoid;$(grep -o 'no llega a [-0-9.]*,[-0-9.]*' "$dir/walk.txt" | cut -d' ' -f4)"
        go "s - 400" "- - 200"
    done
    fail "$(head -1 "$dir/walk.txt") (tras 4 caminos)"
}

door() { goto "$@"; go "- cross 150" "- - 4000"; }  # door X Y Z: hasta el centro de la puerta (del .msb), mirándola, y se abre
hud() { grep -a 'Scaleform: .* dibujos por fotograma' "$log" | tail -1 | grep -o '[0-9]*\.[0-9]* dibujos' | cut -d. -f1; }  # más de 40, jugando
play() {  # play PARTIDA [opciones]: abre una copia (dream, zone, zone2… como live.sh) y espera a estar jugando
    local save=$1; shift
    "$here/close.sh" && "$here/live.sh" "$save" "${SECS:-1500}" "$@" >/dev/null || fail "no abre la partida $save"
    for _ in $(seq 90); do
        local m; m=$(cut -d' ' -f1 "$BB_OUT/player.txt" 2>/dev/null)
        [[ $m == m* ]] && [ "$(hud)" -gt 40 ] 2>/dev/null && { go "- - 2000"; return 0; }
        [[ $m == m* ]] && go "- - 1500" || go "- cross 150" "- - 1500"  # en el título, por si se come la pulsación de --input
    done
    fail "la partida $save no llega a jugarse"
}
wait_map() {  # wait_map MAPA: tras una carga, hasta estar en ese mapa y jugando
    for _ in $(seq 60); do [ "$(cut -d' ' -f1 "$BB_OUT/player.txt")" = "$1" ] && [ "$(hud)" -gt 40 ] 2>/dev/null && { go "- - 1500"; return 0; }; go "- - 1000"; done
    fail "no llega al mapa $1"
}
flag() {  # flag N 0|1: el indicador, con el gestor de eventos del juego (debug.cpp)
    local n; n=$(grep -ac "debug: indicador $1 " "$log")
    echo "flag $1 $2" > "$BB_OUT/debug-cmd.txt"
    for _ in $(seq 20); do go "- - 250"; [ "$(grep -ac "debug: indicador $1 = " "$log")" -gt "$n" ] && return 0; done
    fail "no cambia el indicador $1"
}
lamps() { [ -n "$lamp_table" ] || lamp_table=$(python3 -I "$here/../../tools/flow/flow.py" lamps) || fail "sin la lista de lámparas (flow.py build)"; echo "$lamp_table"; }
lamp() { lamps | awk -F'\t' -v n="$1" '$1 == n'; }  # lamp N: su línea de flow.py lamps
travel() {  # travel N: del Sueño a la lámpara N del menú de viaje, con el indicador con que lo hace la lápida
    local line map; line=$(lamp "$1"); [ -n "$line" ] || fail "no hay lámpara $1"
    map=$(cut -f2 <<< "$line")
    flag "$(cut -f6 <<< "$line")" 1
    wait_map "$map"
}
back() {  # vuelta al Sueño desde la lámpara N, como al elegir «Sí» en ella
    flag "$(lamp "$1" | cut -f7)" 1
    wait_map m21_00_00_00
}
roll() { go "w circle,tap 150" "- - 900"; }
hit() { go "- r1 150" "- - 900"; }
look() { go "- - 700 120 0" "- - 700 120 0" "- - 700 120 0" "- - 700 120 0"; }
shot() { go "- - 100"; python3 -I -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).convert("RGB").resize((960, 540)).save(sys.argv[2])' "$BB_OUT/live.bmp" "$dir/$1.png"
    local map x y z _; read -r map x y z _ < "$BB_OUT/player.txt"
    echo "$1: $(python3 -I "$here/../../tools/nav/navmesh.py" where "$map" "$x,$y,$z" 2>&1)" >> "$dir/where.txt"; }  # live.png sale mal por encima de 1080p
. "$here/routes/$name.sh" "$@"
[ -n "$KEEP" ] || "$here/close.sh"
echo "$name: $(grep -a 'salud:' "$log" | tail -1 | grep -oE 'salud: [0-9]+ s|\([0-9.]+ por segundo\)' | tr '\n' ' ')en $(where)"
grep -a 'YEBIS: muestreo recursivo' "$log" | cut -c10- | sort -u
grep -aq "$gone\|$down" "$log" || echo "todo bien"
