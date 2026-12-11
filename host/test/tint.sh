#!/bin/bash
# Tiñe shaders de píxeles para saber qué dibujan (#83): cada uno sale de un color liso. Deja el paquete para --shader-pak.
# Uso: host/test/tint.sh NOMBRE CLAVE:COLOR [CLAVE:COLOR…]
#   CLAVE: las 16 cifras del PS (las da tools/shaders/frame.py); COLOR: r, g, b, y (amarillo), m (magenta), c (cian), w, o R,G,B
#   Con «:a» al final (CLAVE:g:a) se queda la transparencia del shader: se ve la forma de lo que dibuja, no un bloque opaco.
#   Sale ~/bb-work/tint/NOMBRE.pak. Luego: host/test/live.sh same open --shader-pak "$(wslpath -w ~/bb-work/tint/NOMBRE.pak)"
# Lo que se averigüe, a docs/DRAWS.md.
set -euo pipefail
[ $# -ge 2 ] || { sed -n 2,6p "$0"; exit 1; }
name=$1; shift
hlsl=$HOME/bb-work/bb/shaders/hlsl
dir=$HOME/bb-work/tint/$name
rm -rf "$dir"; mkdir -p "$dir"
for kc in "$@"; do
    key=${kc%%:*}; color=${kc#*:}; alpha=1
    [[ $color == *:a ]] && color=${color%:a} alpha=O.c0.a
    case $color in
        r) color=1,0,0 ;; g) color=0,1,0 ;; b) color=0,0,1 ;; y) color=1,1,0 ;; m) color=1,0,1 ;; c) color=0,1,1 ;; w) color=1,1,1 ;;
    esac
    [[ $color =~ ^[0-9.]+,[0-9.]+,[0-9.]+$ ]] || { echo "color desconocido: $color" >&2; exit 1; }
    src=$(ls "$hlsl/$key"*.hlsl 2>/dev/null | head -1)
    [ -n "$src" ] || { echo "no hay HLSL para $key" >&2; exit 1; }
    file=$(basename "$src")
    grep -qE "^\s*return O;" "$src" || { echo "$file: no termina en «return O;»; no se tiñe" >&2; exit 1; }
    line=$(grep -nE "^\s*return O;" "$src" | tail -1 | cut -d: -f1)
    sed "${line}i\\  O.c0 = float4($color, $alpha);  // tint.sh" "$src" > "$dir/$file"
    grep -P "^${file%.hlsl}\t" "$hlsl/list.tsv" >> "$dir/list.tsv"
done
"$HOME/bb-work/host/bbfxc.exe" "$(wslpath -w "$dir")" "$(wslpath -w "$dir.pak")" | tail -1
echo "--shader-pak $(wslpath -w "$dir.pak")"
