#!/bin/sh
# La ficha que Windows enseña de un ejecutable (Propiedades → Detalles): nombre, versión y de quién es. Deja un .o para enlazar.
# La versión, una sola para todo, sale de setup/Cargo.toml. Uso: host/resource.sh SALIDA.o ARCHIVO.exe "Descripción"
set -e
here=$(cd "$(dirname "$0")" && pwd)
tool=${LLVM_MINGW:-$HOME/tools/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64}
version=$(sed -n 's/^version = "\(.*\)"/\1/p' "$here/../setup/Cargo.toml" | head -1)
cat > "$1.rc" <<RC
1 VERSIONINFO
FILEVERSION $(echo "$version" | tr . ,),0
PRODUCTVERSION $(echo "$version" | tr . ,),0
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "CompanyName", "bmvargas-751"
      VALUE "FileDescription", "$3"
      VALUE "FileVersion", "$version"
      VALUE "LegalCopyright", "MIT, github.com/bmvargas-751/the-hunters-dream"
      VALUE "OriginalFilename", "$2"
      VALUE "ProductName", "The Hunter's Dream"
      VALUE "ProductVersion", "$version"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
RC
"$tool/bin/x86_64-w64-mingw32-windres" "$1.rc" -O coff -o "$1"
rm -f "$1.rc"
