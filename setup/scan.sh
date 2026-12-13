#!/bin/bash
# Pasa archivos por Microsoft Defender sin que borre nada. Sale con 1 si alguno no le gusta. Uso: setup/scan.sh ARCHIVO…
# Obligatorio antes de publicar: el 2026-12-13 le quitó el juego al usuario en plena partida por una falsa alarma.
mp="/mnt/c/Program Files/Windows Defender/MpCmdRun.exe"
[ -x "$mp" ] || { echo "no está Microsoft Defender: no se puede comprobar" >&2; exit 1; }
bad=0
for f in "$@"; do
    out=$("$mp" -Scan -ScanType 3 -File "$(wslpath -w "$f")" -DisableRemediation 2>&1 | tr -d '\r\0')
    if grep -q 'found no threats' <<< "$out"; then echo "limpio: $f"; else echo "DEFENDER: $f: $(grep -m1 '^Threat  ' <<< "$out" || tail -1 <<< "$out")" >&2; bad=1; fi
done
exit $bad
