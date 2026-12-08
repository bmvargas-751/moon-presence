#!/bin/bash
# Prueba larga: partida nueva, sin datos de guardado, del título al Sueño del Cazador, con la introducción (unos 6 min). Sin manos.
# Uso: host/test/newgame.sh [opciones de bbnative]     capturas: out-test/newgame/*.png y sheet.png; KEEP=1 deja el juego abierto
# SKIP=1 salta la introducción con options; STOP=contract para en el creador (sin hoja de capturas)
here=$(dirname "$0"); . "$here/env.sh"
dir=$BB_OUT/newgame dark=
fail() { echo "MAL: $1 (captura: $dir/last.png)"; [ -n "$KEEP" ] || "$here/close.sh"; exit 1; }
go() { COLS=4 timeout 120 "$here/step.sh" "$@" >/dev/null 2>&1; cp "$BB_OUT/live.png" "$dir/last.png"; grep -aq "$gone\|== FALLO" "$log" && fail "el juego se ha caído"; }
shot() {  # captura con nombre; avisa si sale negra
    go "- - 100"; cp "$BB_OUT/live.bmp" "$dir/$1.bmp"
    python3 -I - "$dir/$1.bmp" <<'P' || dark="$dark $1"
import sys
p = open(sys.argv[1], "rb").read()[54:]
s = [max(p[i:i + 3]) for i in range(0, len(p) - 4, 4 * 997)]
sys.exit(sum(s) / len(s) < 3)
P
}
menu() { grep -a 'Scaleform: .* dibujos por fotograma' "$log" | tail -1 | grep -o '[0-9]*\.[0-9]* dibujos' | cut -d. -f1; }  # lo que dibuja la interfaz: más de 40, jugando
until_play() {  # espera a que pase una escena y vuelva el control
    for _ in $(seq 60); do [ "$(menu)" -lt 10 ] && break; nap 2; done
    for _ in $(seq 90); do [ "$(menu)" -gt 40 ] && { nap 3; return; }; nap 2; done
    fail "no acaba la escena de $1"
}
"$here/close.sh" && "$here/live.sh" new 1500 "$@" || exit 1
rm -rf "$dir"; mkdir -p "$dir"

go "- - 12000"; shot 1-title
go "- cross 150" "- - 6000" "- cross 150" "- - 2500" "- cross 150" "- - 4000"          # sin conexión
go "- cross 150" "- - 3000" "- down 120" "- cross 150" "- - 3000" "- up 120" "- cross 150" "- - 4000"  # brillo y controles
grep -aq 'vídeo: empieza' "$log" || fail "no empieza la introducción"
go "- - 8000"; shot 1-video
if [ -n "$SKIP" ]; then
    go "- options 150" "- - 3000"; grep -aq 'vídeo: parado' "$log" || fail "options no salta la introducción"
else
    for _ in $(seq 45); do grep -aq 'vídeo: cerrado' "$log" && break; nap 1; done
fi
grep -aq 'vídeo: cerrado' "$log" || fail "la introducción no acaba"
intro=$(grep -ao 'vídeo: \(acaba\|parado\) en [0-9]* ms' "$log" | tail -1 | cut -d' ' -f2-)
go "- cross 150" "- - 2500"; shot 2-contract                                            # nombre: se abre el cuadro
go "- - 300 0 0 Ñandú\r" "- - 1500"; shot 2-name                                        # escrito con el teclado, e Intro
grep -aq 'teclado: aceptado «Ñandú»' "$log" || fail "el nombre escrito no llega al juego"
if [ "$STOP" = contract ]; then
    [ -n "$KEEP" ] || "$here/close.sh"
    echo "introducción: $intro; capturas negras:${dark:- ninguna}"; [ -z "$dark" ] && echo "todo bien"; exit 0
fi
go "- up 120" "- cross 150" "- - 1500" "- left 120" "- cross 150" "- - 20000"           # firmar
shot 3-transfusion; nap 45; shot 4-beast-scene
until_play "la transfusión"; shot 5-clinic
grep -aq '/map/m24_01_00_00/' "$log" || fail "no se cargó la clínica"
[ "$STOP" = clinic ] && exit 0  # KEEP=1 STOP=clinic: deja el juego abierto en la clínica

# Hasta la bestia, por puntos (walk.py mira dónde está y se corrige)
walk() { python3 -I "$here/walk.py" "$@" > "$dir/walk.txt" || { go "- - 100"; fail "$(head -1 "$dir/walk.txt")"; }; }
walk -195.4,214 -199.5,214.5 -200.2,212 -200.6,210 && go "- cross 150" "- - 4000"           # puerta
walk -200.2,204 -200.2,198 -200.2,192 -199.7,188.5 -199,184 -198.7,180 -198.3,174 -198,169  # escalera y vestíbulo
walk -198,164.5 -194,165 -191,162.5 -191,158 -190,153                                       # sala de la bestia
shot 6-beast
dead() { grep -aq '/map/m21_00_00_00/' "$log"; }
for _ in $(seq 15); do dead && break; go "- r3 100" "w - 1200" "- r1 150" "- - 3000"; done
dead || fail "no encontró a la bestia o no murió"
until_play "la llegada al Sueño"; shot 7-dream
for i in 1 2 3 4; do go "- - 800 120 0"; shot "8-turn$i"; done                                            # pilares y verja, en toda la vuelta
[ -n "$KEEP" ] || "$here/close.sh"
saved=$(python3 -I -c 'import glob, sys; n = "Ñandú".encode("utf-16-le"); print(sum(open(f, "rb").read().count(n) for f in glob.glob(sys.argv[1] + "/savedata/*/userdata*")))' "$BB_USER")

python3 -I "$here/sheet.py" "$dir/sheet.png" 4 4 "$dir"/[1-8]-*.bmp; rm -f "$dir"/*.bmp
skipped=$(grep -a 'dibujos por fotograma, ' "$log" | grep -v Scaleform | grep -vc ' 0 saltados')
echo "$(grep -a 'salud:' "$log" | tail -1 | grep -o 'salud: [0-9]* s'); introducción: $intro; tramos por debajo de 29 fps: $(grep -a 'salud:' "$log" | grep -o '([0-9.]* por' | tr -d '(' | awk '$1 < 29' | wc -l); con dibujos saltados: $skipped; el nombre en la partida guardada: $saved veces; capturas negras:${dark:- ninguna}"
echo "capturas: $dir/sheet.png"
[ "$skipped" = 0 ] && [ "$saved" -gt 0 ] && [ -z "$dark" ] && echo "todo bien"
