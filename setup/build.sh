#!/bin/sh
# Setup.exe para Windows, con bbnative.exe y bbfxc.exe dentro. Uso: setup/build.sh [CARPETA del host compilado]
# La carpeta por defecto es ~/bb-work/next-rw (host/build.sh ~/bb-work/next-rw); el resultado, en setup/out/Setup.exe.
set -e
here=$(cd "$(dirname "$0")" && pwd)
host=${1:-$HOME/bb-work/next-rw}
tool=${LLVM_MINGW:-$HOME/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64}
mkdir -p "$here/payload" "$here/out"
cp "$host/bbnative.exe" "$here/payload/"
[ -f "$host/bbfxc.exe" ] || "$tool/bin/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -static "$here/../host/tools/bbfxc.cpp" -o "$host/bbfxc.exe"
cp "$host/bbfxc.exe" "$here/payload/"
"$tool/bin/llvm-strip" "$here/payload/bbnative.exe" "$here/payload/bbfxc.exe"  # sin depuración: más pequeño y sin rutas de quien compila
. "$HOME/.cargo/env"
export CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER="$tool/bin/x86_64-w64-mingw32-clang"
export PATH="$tool/bin:$PATH"
export CC_x86_64_pc_windows_gnu="$tool/bin/x86_64-w64-mingw32-clang" AR_x86_64_pc_windows_gnu="$tool/bin/llvm-ar"
# llvm-mingw usa libunwind y compiler-rt: libgcc_eh es libunwind y libgcc, una librería vacía
shim=$here/target/mingw-shim
mkdir -p "$shim"
cp "$tool/x86_64-w64-mingw32/lib/libunwind.a" "$shim/libgcc_eh.a"
[ -f "$shim/libgcc.a" ] || "$tool/bin/llvm-ar" rc "$shim/libgcc.a"
export RUSTFLAGS="-L $shim --remap-path-prefix=$HOME=~ --remap-path-prefix=$(cd "$here/.." && pwd)=."  # sin las rutas de quien compila
cd "$here" && cargo build --release --target x86_64-pc-windows-gnu --bin Setup
cp "$here/target/x86_64-pc-windows-gnu/release/Setup.exe" "$here/out/"
ls -la "$here/out/Setup.exe"
