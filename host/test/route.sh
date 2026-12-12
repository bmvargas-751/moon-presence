#!/bin/bash
# Recorrido por puntos (#112). Uso: host/test/route.sh NOMBRE [opciones de bbnative]; KEEP=1 deja el juego abierto.
# Cada recorrido, en host/test/routes/NOMBRE.sh, abre su partida y usa: warp X Y Z GRADOS (salto del menú de depuración),
# walk x,z… (walk.py), go (step.sh), roll, hit, look (vuelta de cámara) y shot NOMBRE. Capturas en out-test/route/NOMBRE.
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
roll() { go "w circle,tap 150" "- - 900"; }
hit() { go "- r1 150" "- - 900"; }
look() { go "- - 700 120 0" "- - 700 120 0" "- - 700 120 0" "- - 700 120 0"; }
shot() { go "- - 100"; python3 -I -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).convert("RGB").resize((960, 540)).save(sys.argv[2])' "$BB_OUT/live.bmp" "$dir/$1.png"; }  # live.png sale mal por encima de 1080p
. "$here/routes/$name.sh" "$@"
[ -n "$KEEP" ] || "$here/close.sh"
echo "$name: $(grep -a 'salud:' "$log" | tail -1 | grep -oE 'salud: [0-9]+ s|\([0-9.]+ por segundo\)' | tr '\n' ' ')en $(where)"
grep -a 'YEBIS: muestreo recursivo' "$log" | cut -c10- | sort -u
grep -aq "$gone\|$down" "$log" || echo "todo bien"
