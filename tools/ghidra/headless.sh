#!/usr/bin/env bash
# Ghidra sin ventana (analyzeHeadless) con el JDK y la versión instalados en ~/tools.
# Uso: tools/ghidra/headless.sh <carpeta_proyecto> <nombre_proyecto> [opciones de analyzeHeadless...]
# Ejemplo: tools/ghidra/headless.sh ~/ghidra-projects bb -import /ruta/al/elf -overwrite
# Instalado el 2026-12-06: Ghidra 12.2 (pide Java >= 25) y Temurin 25.0.5.1+2, en ~/tools, sin sudo.
set -euo pipefail
GHIDRA_HOME="${GHIDRA_HOME:-$HOME/tools/ghidra_12.2_PUBLIC}"
JAVA_HOME="${JAVA_HOME:-$(ls -d "$HOME"/tools/jdk-25* 2>/dev/null | head -1)}"
if [[ ! -x "$GHIDRA_HOME/support/analyzeHeadless" || ! -x "$JAVA_HOME/bin/java" ]]; then
  echo "No encuentro Ghidra ($GHIDRA_HOME) o Java 25 ($JAVA_HOME). Ver docs/TOOLS.md." >&2
  exit 1
fi
export JAVA_HOME PATH="$JAVA_HOME/bin:$PATH"
exec "$GHIDRA_HOME/support/analyzeHeadless" "$@"
