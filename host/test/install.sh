#!/bin/bash
# Pasa a lo que se juega el ejecutable y los shaders ya probados, con copia de lo anterior en ~/bb-work/respaldo.
. "$(dirname "$0")/env.sh"
running bbnative.exe && { echo "el juego está abierto" >&2; exit 1; }
old=$HOME/bb-work/respaldo/install-$(date +%Y%m%d-%H%M%S)
mkdir -p "$old" && cp "$work/bbnative.exe" "$work"/modules/*.pak "$old/" && cp "$work/bbtest.exe" "$work/bbnative.exe" && cp "$work"/modules-test/*.pak "$work/modules/" && echo "instalado; lo anterior, en $old"
