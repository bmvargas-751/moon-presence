#!/bin/bash
# Pasa a la copia de desarrollo (~/bb-work/host) el ejecutable y los shaders ya probados, con copia de lo anterior en ~/bb-work/respaldo.
# El usuario no juega esa: juega la instalada en Windows con Setup.exe, y ahí los cambios llegan con una release.
. "$(dirname "$0")/env.sh"
running bbnative.exe && { echo "el juego está abierto" >&2; exit 1; }
old=$HOME/bb-work/respaldo/install-$(date +%Y%m%d-%H%M%S)
mkdir -p "$old" && cp "$work/bbnative.exe" "$work"/modules/*.pak "$old/" && cp "$work/bbtest.exe" "$work/bbnative.exe" && cp "$work"/modules-test/*.pak "$work/modules/" && echo "copia de desarrollo al día (no es la que juega el usuario); lo anterior, en $old"
