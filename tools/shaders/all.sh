#!/bin/bash
# Todos los shaders, del juego a los .pak que carga bbnative.exe. Nada se compila durante la partida.
# Escribe en modules-test; a modules, con lo que se juega, se copia a mano tras probarlo.
# Uso: tools/shaders/all.sh <dvdroot_ps4 de BB> ; se reanuda: lo ya compilado no se repite.
set -e
here=$(cd "$(dirname "$0")" && pwd)
game=$1 work=${BB_WORK:-$HOME/bb-work}
tool=${LLVM_MINGW:-$HOME/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64}
elf=$work/bb/SPRJ.flat.elf out=$work/bb/shaders yebis=$work/bb/yebis mods=${BB_MODULES:-$work/host/modules-test} fxc=$work/host/bbfxc.exe
[ -f "$fxc" ] || "$tool/bin/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -static "$here/../../host/tools/bbfxc.cpp" -o "$fxc"
pack() { (cd "$work/host" && ./bbfxc.exe "$(wslpath -w "$1")" "$(wslpath -w "$mods/$2")") | cut -c1-200; }
[ -d "$out/bin" ] || python3 -I "$here/unpack.py" "$game/shader" "$out"
python3 -I "$here/hlsl.py" "$out/bin" "$out/hlsl" | head -1          # escena: 8 .shaderbnd
pack "$out/hlsl" shaders.pak
python3 -I "$here/embedded.py" "$elf" "$out/eboot/bin"                # Scaleform y CoreGraphics2
python3 -I "$here/hlsl.py" "$out/eboot/bin" "$out/eboot/hlsl" | head -1
pack "$out/eboot/hlsl" eboot.pak
python3 -I "$here/yebis.py" --bb "$elf" --pc "$work/ds3pc/DarkSoulsIII.exe" --out "$yebis"   # posproceso: los de DS3 PC
cp "$yebis/yebis.pak" "$mods/"
pack "$yebis/hlsl" yebis-bb.pak
