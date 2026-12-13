# Lo que necesita cargo para compilar para Windows con llvm-mingw. Lo leen build.sh y test.sh, con $here (setup/) y $tool puestos.
. "$HOME/.cargo/env"
export CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER="$tool/bin/x86_64-w64-mingw32-clang"
export PATH="$tool/bin:$PATH"
export CC_x86_64_pc_windows_gnu="$tool/bin/x86_64-w64-mingw32-clang" AR_x86_64_pc_windows_gnu="$tool/bin/llvm-ar"
# llvm-mingw usa libunwind y compiler-rt: libgcc_eh es libunwind y libgcc, una librería vacía
shim=$here/target/mingw-shim
mkdir -p "$shim"
cp "$tool/x86_64-w64-mingw32/lib/libunwind.a" "$shim/libgcc_eh.a"
[ -f "$shim/libgcc.a" ] || "$tool/bin/llvm-ar" rc "$shim/libgcc.a"
"$here/../host/resource.sh" "$shim/version.o" Setup.exe "The Hunter's Dream: instalador"
export RUSTFLAGS="-L $shim -C link-arg=$shim/version.o --remap-path-prefix=$HOME=~ --remap-path-prefix=$(cd "$here/.." && pwd)=."  # sin las rutas de quien compila
