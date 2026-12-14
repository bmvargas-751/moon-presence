#!/bin/sh
# Setup.exe para Windows, con bbnative.exe y bbfxc.exe dentro. Uso: setup/build.sh [CARPETA del host compilado]
# La carpeta por defecto es ~/bb-work/next-rw (host/build.sh ~/bb-work/next-rw); el resultado, en setup/out/Setup.exe.
set -e
here=$(cd "$(dirname "$0")" && pwd)
host=${1:-$HOME/bb-work/next-rw}
tool=${LLVM_MINGW:-$HOME/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64}
mkdir -p "$here/payload" "$here/out"
cp "$host/bbnative.exe" "$here/payload/"
# Los shaders instalados solo se vuelven a compilar al actualizar si sube SHADERS (setup/src/update.rs). Aquí se comprueba que
# nadie cambie un traductor sin decidirlo: shaders.lock guarda el número y la huella de lo que produce los shaders.
number=$(sed -n 's/^pub const SHADERS: u32 = \([0-9]*\);/\1/p' "$here/src/update.rs")
print=$(cd "$here/.." && find setup/src/shader host/tools/bbfxc.cpp -type f | LC_ALL=C sort | xargs cat | sha256sum | cut -d' ' -f1)
if [ "$2" = --lock ]; then echo "$number $print" > "$here/shaders.lock"; fi
[ "$number $print" = "$(cat "$here/shaders.lock")" ] || {
    echo "los traductores de shaders han cambiado: si cambia el resultado, sube SHADERS en setup/src/update.rs; luego, setup/build.sh CARPETA --lock" >&2; exit 1; }
if [ ! "$host/bbfxc.exe" -nt "$here/../host/tools/bbfxc.cpp" ] || [ ! "$host/bbfxc.exe" -nt "$here/Cargo.toml" ]; then
    "$here/../host/resource.sh" "$host/bbfxc.o" bbfxc.exe "Moon Presence: compilador de shaders"
    "$tool/bin/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -static "$here/../host/tools/bbfxc.cpp" "$host/bbfxc.o" -o "$host/bbfxc.exe"
fi
cp "$host/bbfxc.exe" "$here/payload/"
# El juego que se instala es un programa de ventana: como programa de consola, Windows le abría una Terminal (translúcida) medio
# segundo antes de que la cerrara (#130). El de desarrollo sigue siendo de consola, que es donde se leen las pruebas.
"$tool/bin/llvm-objcopy" --subsystem windows "$here/payload/bbnative.exe"
"$tool/bin/llvm-strip" "$here/payload/bbnative.exe" "$here/payload/bbfxc.exe"  # sin depuración: más pequeño y sin rutas de quien compila
. "$here/env.sh"
cd "$here" && cargo build --release --target x86_64-pc-windows-gnu --bin Setup
cp "$here/target/x86_64-pc-windows-gnu/release/Setup.exe" "$here/out/"
ls -la "$here/out/Setup.exe"
