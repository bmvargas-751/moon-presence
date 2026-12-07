#!/usr/bin/env bash
# Análisis de Ghidra por etapas, para ejecutables grandes (DS3 PC: horas). Ghidra sin ventana solo
# guarda el programa al terminar cada ejecución: si se corta antes, se pierde todo (pasó el
# 2026-12-06 con DS3 PC). Aquí cada etapa es una ejecución aparte que guarda y deja una marca;
# volver a lanzar el script sigue desde la primera etapa sin marca.
#   1  importar sin análisis (minutos)
#   2  análisis sin los analizadores del decompilador (en el intento cortado, esa parte llevó ~33 min)
#   3  análisis completo como en BB y DS3 PS4: repasa todo y añade el decompilador (switch y
#      convención de llamada), sin Decompiler Parameter ID (ver SetAnalyzers.java)
# Con la etapa 2 guardada ya se puede exportar con ExportFeatures.java; la 3 la completa.
#
# Uso: tools/ghidra/staged.sh <carpeta_proyecto> <proyecto> <ejecutable> <carpeta_logs> [última_etapa]
# Logs en <carpeta_logs>: stages.log (resumen), stageN.log/.out, y mem.log (memoria libre y RSS de
# Java y del decompilador cada minuto, para saber si un corte fue por memoria).
# Memoria de Java: GHIDRA_HEADLESS_MAXMEM (por defecto 10G). Bloques que no se analizan: EXCLUDE_BLOCKS.
# Modos de SetAnalyzers.java: STAGE2_MODES (por defecto skip-decompiler), STAGE3_MODES (like-ps4).
# Si existe <carpeta_logs>/config.sh, se carga y manda sobre el entorno: deja la configuración de
# cada ejecutable junto a sus logs y permite cambiarla entre etapas sin tocar una cadena en marcha.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
if [[ $# -lt 4 ]]; then
  sed -n '2,15p' "$0" >&2
  exit 2
fi
dir="$1"; proj="$2"; exe="$3"; logs="$4"; last="${5:-3}"
name="$(basename "$exe")"
export GHIDRA_HEADLESS_MAXMEM="${GHIDRA_HEADLESS_MAXMEM:-10G}"
mkdir -p "$logs"
if [[ -f "$logs/config.sh" ]]; then
  # shellcheck source=/dev/null
  source "$logs/config.sh"
fi
note() { echo "$(date '+%F %T') $*" | tee -a "$logs/stages.log"; }

# Un bloqueo que quedó de un corte se quita, solo si no hay ningún Ghidra corriendo.
if [[ -e "$dir/$proj.lock" ]]; then
  if pgrep -f 'AnalyzeHeadless|GhidraRun' >/dev/null; then
    echo "Hay un Ghidra corriendo y el proyecto $proj está bloqueado: no sigo." >&2
    exit 1
  fi
  note "quito el bloqueo viejo $dir/$proj.lock"
  rm -f "$dir/$proj.lock" "$dir/$proj.lock~"
fi

memlog() {
  while :; do
    printf '%s disponible_mb=%s java_mb=%s decompilador_mb=%s\n' "$(date '+%F %T')" \
      "$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)" \
      "$(ps -C java -o rss= | awk '{s+=$1} END {print int(s/1024)}')" \
      "$(ps -C decompile -o rss= | awk '{s+=$1} END {print int(s/1024)}')" >> "$logs/mem.log"
    sleep 60
  done
}
memlog &
mempid=$!
trap 'kill $mempid 2>/dev/null || true' EXIT

stage() {
  local n="$1"; shift
  if [[ -e "$logs/stage$n.done" ]]; then
    note "etapa $n: ya hecha ($(cat "$logs/stage$n.done"))"
    return
  fi
  note "etapa $n: empieza"
  local t0=$SECONDS rc=0
  "$here/headless.sh" "$dir" "$proj" "$@" -scriptPath "$here/scripts" \
    -log "$logs/stage$n.log" -scriptlog "$logs/stage$n.script.log" > "$logs/stage$n.out" 2>&1 || rc=$?
  local mins=$(( (SECONDS - t0) / 60 ))
  if [[ $rc -ne 0 ]] || ! grep -q 'REPORT: Save succeeded' "$logs/stage$n.out"; then
    note "etapa $n: FALLÓ tras $mins min (código $rc); ver $logs/stage$n.out"
    exit 1
  fi
  echo "$(date '+%F %T'), $mins min" > "$logs/stage$n.done"
  note "etapa $n: guardada tras $mins min"
}

s1=(-import "$exe" -overwrite -noanalysis -postScript SetAnalyzers.java list)
# EXCLUDE_BLOCKS="0x... 0x...": bloques que se dejan sin bytes antes de analizar (ExcludeBlocks.java).
[[ -n "${EXCLUDE_BLOCKS:-}" ]] && s1+=(-postScript ExcludeBlocks.java $EXCLUDE_BLOCKS)
stage 1 "${s1[@]}"
[[ $last -ge 2 ]] && stage 2 -process "$name" -preScript SetAnalyzers.java ${STAGE2_MODES:-skip-decompiler}
[[ $last -ge 3 ]] && stage 3 -process "$name" -preScript SetAnalyzers.java ${STAGE3_MODES:-like-ps4}
note "listo hasta la etapa $last"
