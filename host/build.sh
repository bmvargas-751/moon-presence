#!/bin/sh
# Compila bbnative.exe desde WSL con llvm-mingw. Uso: host/build.sh [carpeta de salida]
set -e
here=$(cd "$(dirname "$0")" && pwd)
tool=${LLVM_MINGW:-$HOME/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64}
out=${1:-$HOME/bb-work/host}
mkdir -p "$out/obj"
version=$(sed -n 's/^version = "\(.*\)"/\1/p' "$here/../setup/Cargo.toml" | head -1)  # la misma que Setup.exe: con ella se sabe si hay una más nueva (#93)
"$here/resource.sh" "$out/obj/version.o" bbnative.exe "Bloodborne (Moon Presence)"
pids= objs="$out/obj/version.o"
for src in "$here"/src/*.cpp; do
    o="$out/obj/$(basename "$src" .cpp).o"; objs="$objs $o"
    "$tool/bin/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -g -Wall -Wextra -Wno-format -municode -D_WIN32_WINNT=0x0A00 -DTHD_VERSION="\"$version\"" \
        -c "$src" -o "$o" &
    pids="$pids $!"
done
for src in "$here"/third_party/atrac9/*.c; do
    o="$out/obj/at9_$(basename "$src" .c).o"; objs="$objs $o"
    "$tool/bin/x86_64-w64-mingw32-clang" -O2 -g -w -c "$src" -o "$o" &
    pids="$pids $!"
done
for p in $pids; do wait "$p"; done
# Solo los objetos de los archivos que existen: los de un .cpp ya borrado se quitan, no se enlazan (#55).
for o in "$out"/obj/*.o; do case " $objs " in *" $o "*) ;; *) rm -f "$o"; echo "quitado $(basename "$o"): ya no tiene fuente" ;; esac; done
# Sin ASLR de alta entropía: Windows pone sus pilas y montones por debajo de las zonas fijas del juego.
"$tool/bin/x86_64-w64-mingw32-clang++" -municode -static -g -Wl,--disable-high-entropy-va -Wl,--disable-dynamicbase \
    $objs -o "$out/bbnative.exe" -lsynchronization -lwinmm -ld3d11 -ld2d1 -ldwrite -ldxgi -ldxguid -luser32 -lgdi32 -lole32 -lmfplat -lmfreadwrite -lmfuuid -lwinhttp
echo "$out/bbnative.exe"
