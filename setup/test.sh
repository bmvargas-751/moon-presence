#!/bin/sh
# Las pruebas de setup/: en Linux, y en Windows las mismas más la descarga real de la última versión desde GitHub.
set -e
here=$(cd "$(dirname "$0")" && pwd)
tool=${LLVM_MINGW:-$HOME/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64}
(. "$HOME/.cargo/env"; cd "$here" && cargo test --lib)
. "$here/env.sh"
cd "$here" && cargo test --target x86_64-pc-windows-gnu --lib -- --include-ignored --nocapture
