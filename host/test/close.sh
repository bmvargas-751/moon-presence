#!/bin/bash
# Cierra la prueba abierta y espera a que desaparezca: primero como quien cierra la ventana (deja el resumen de la telemetría), luego a la fuerza.
. "$(dirname "$0")/env.sh"
force=
for _ in $(seq 15); do running || { note_crash; exit 0; }; taskkill.exe $force /IM "$img" >/dev/null 2>&1; force=/F; nap 2; done
echo "$img no se cierra" >&2; exit 1
