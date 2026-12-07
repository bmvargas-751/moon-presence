#!/bin/sh
# Para jugar: pantalla completa y mando de Xbox o compatible (XInput). Alt+F4 cierra.
# Back = panel táctil izquierdo; Back + RB = derecho.
exec "$(dirname "$0")/run.sh" --play "$@"
