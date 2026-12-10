#!/bin/sh
# Lanza bbnative.exe en Windows desde WSL. Uso: host/run.sh [opciones de bbnative]
# BB_GAME: carpeta del juego; BB_HOST: carpeta de trabajo (exe, modules/, out/); BB_USER: partidas; BB_EXE: otro ejecutable; BB_MODULES: otros módulos y shaders.
# BB_DLC: carpeta con los .pkg de los DLC (por defecto ~/bb-work/bb-dlc, si existe); BB_DLC= vacío, sin DLC (#65).
# Las pruebas van con BB_USER=~/bb-work/host/user-test, para no tocar la partida del usuario (host/play.sh).
host=${BB_HOST:-$HOME/bb-work/host}
game=${BB_GAME:-/mnt/d/Emulation/roms/ps4/Bloodborne/CUSA00900}
out=${BB_OUT:-$host/out}
user=${BB_USER:-$host/user}
dlc=${BB_DLC-$HOME/bb-work/bb-dlc}
mkdir -p "$out" "$user"
[ -n "$dlc" ] && [ -d "$dlc" ] && set -- --dlc "$(wslpath -w "$dlc")" "$@"
exec "${BB_EXE:-$host/bbnative.exe}" --game "$(wslpath -w "$game")" --modules "$(wslpath -w "${BB_MODULES:-$host/modules}")" \
    --out "$(wslpath -w "$out")" --user "$(wslpath -w "$user")" "$@"
