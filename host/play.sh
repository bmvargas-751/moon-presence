#!/bin/sh
# Para jugar: pantalla completa y mando de Xbox o compatible (XInput). Alt+F4 cierra.
# Back = panel táctil izquierdo; Back + RB = derecho; Back + LB marca un fallo (out/marks, #58).
# Con --live: el agente pide capturas y volcados con host/pad.sh y sigue el registro con host/watch.sh; no toca el mando.
# Antes de abrir, copia la partida en ~/bb-work/respaldo/saves (se guardan las 20 últimas).
user=${BB_USER:-${BB_HOST:-$HOME/bb-work/host}/user} saves=$HOME/bb-work/respaldo/saves
if [ -d "$user/savedata" ]; then
    mkdir -p "$saves" && cp -r "$user/savedata" "$saves/$(date +%Y%m%d-%H%M%S)"
    ls -d "$saves"/2* | head -n -20 | while read -r old; do rm -rf "$old"; done
fi
exec "$(dirname "$0")/run.sh" --play --live "$@"
