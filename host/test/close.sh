#!/bin/bash
# Cierra la prueba abierta y espera a que desaparezca.
. "$(dirname "$0")/env.sh"
for _ in $(seq 15); do running bbtest || { note_crash; exit 0; }; taskkill.exe /F /IM bbtest.exe >/dev/null 2>&1; nap 2; done
echo "bbtest.exe no se cierra" >&2; exit 1
