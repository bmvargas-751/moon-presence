#!/bin/bash
# Compila el host de pruebas en bbtest.exe, sin tocar el bbnative.exe con el que se juega.
. "$(dirname "$0")/env.sh"
"$repo/host/build.sh" "$work/next" && cp "$work/next/bbnative.exe" "$work/bbtest.exe"
