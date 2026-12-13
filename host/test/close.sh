#!/bin/bash
# Cierra la prueba abierta y espera a que desaparezca: primero como quien cierra la ventana (deja el resumen de la telemetría), luego a la fuerza.
# Al final suelta la caché de disco de WSL: las capturas y los archivos del juego llegaban a ocuparle a Windows más de 11 GB.
here=$(dirname "$0"); . "$here/env.sh"
force=
for _ in $(seq 15); do running || { note_crash; python3 -I "$here/uncache.py" >/dev/null; exit 0; }; taskkill.exe $force /IM "$img" >/dev/null 2>&1; force=/F; nap 2; done
echo "$img no se cierra" >&2; exit 1
