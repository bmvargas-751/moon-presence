#!/bin/bash
# Mando de prueba para bbnative --live. Uso: host/pad.sh [w|a|s|d…] [botones] [ms] [giro x] [giro y] [texto]
# texto: llega a la ventana como teclas, con los escapes de printf %b (\r es Intro, \e es Esc, \b es Retroceso).
# w/a/s/d mueven la palanca izquierda (se pueden juntar); botones: cross,circle,… o -; look, con --no-draw, dibuja durante la orden; mid, la captura (y con dump, el volcado) a mitad de la orden; allvis cambia --all-visible en marcha; burst guarda cada fotograma de la orden en out/burst; tap suelta los botones a los 150 ms y deja la palanca (rodar: w circle,tap); idle alterna quitar y poner los destinos sin salida (#62, como --all-targets); giro: de -127 a 127.
# Espera a que acabe y deja la pantalla en out/live.bmp.
out=${BB_OUT:-${BB_HOST:-$HOME/bb-work/host}/out}
lx=128 ly=128 bits=0
[[ $1 == *w* ]] && ly=0; [[ $1 == *s* ]] && ly=255; [[ $1 == *a* ]] && lx=0; [[ $1 == *d* ]] && lx=255
declare -A b=([l3]=2 [r3]=4 [options]=8 [up]=16 [right]=32 [down]=64 [left]=128 [l2]=256 [r2]=512 [l1]=1024 [r1]=2048 [triangle]=4096 [circle]=8192 [cross]=16384 [square]=32768 [touch]=1048576 [dump]=2147483648 [look]=1073741824 [mid]=536870912 [allvis]=268435456 [burst]=134217728 [tap]=67108864 [idle]=33554432)
for k in ${2//,/ }; do [[ $k == - ]] || bits=$((bits | ${b[$k]:?botón desconocido: $k})); done
rm -f "$out/live.bmp"
text=${6:+ $(printf '%b' "$6")}
printf '%d %d %d %d %d %x %d%s\n' $(($(date +%s%N) / 1000000 % 1000000000)) $lx $ly $((128 + ${4:-0})) $((128 + ${5:-0})) $bits "${3:-200}" "$text" > "$out/pad.tmp"
mv "$out/pad.tmp" "$out/pad.txt"
for _ in $(seq 400); do [[ $(stat -c %s "$out/live.bmp" 2>/dev/null) -ge 8294454 ]] && exit 0; sleep 0.1; done
echo "sin respuesta del juego" >&2; exit 1
