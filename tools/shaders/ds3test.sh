#!/bin/bash
# Examina el traductor con DS3: PS4 traducido frente a lo que compiló From para PC, por software. No toca la gráfica.
# Uso: tools/shaders/ds3test.sh [filtro] ; deja el detalle en ~/bb-work/ds3pc/diff.tsv
set -e
here=$(cd "$(dirname "$0")" && pwd)
work=${BB_WORK:-$HOME/bb-work}
tool=${LLVM_MINGW:-$HOME/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64}
a=$work/ds3ps4/shaders b=$work/ds3pc exe=$work/host/bbdiff.exe src=$here/../../host/tools/bbdiff.cpp
[ "$exe" -nt "$src" ] || "$tool/bin/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -static -Wall "$src" -o "$exe" -ld3d11
python3 -I "$here/hlsl.py" "$a/bin" "$a/hlsl" | head -1
cd "$work/host"
./bbfxc.exe "$(wslpath -w "$a/hlsl")" "$(wslpath -w "$a/ds3.pak")" | grep compilados || true
python3 -I "$here/pairs.py" "$a" "$b/shaders" "$b/pairs.tsv"
./bbdiff.exe "$(wslpath -w "$b/pairs.tsv")" "$(wslpath -w "$b/diff.tsv")" "$@" | tail -1
awk -F'\t' '{split($3, n, "/"); print n[1], $2, $1}' "$b/diff.tsv" | sort | uniq -c
