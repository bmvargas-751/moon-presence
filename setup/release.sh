#!/bin/bash
# Deja en GitHub, como BORRADOR, la versión de setup/Cargo.toml: compila desde main, pasa las pruebas de setup/ y Defender, y sube
# MoonPresence.exe (el Setup.exe con ese nombre) con las notas de docs/releases/VERSIÓN.md. El actualizador no ve los borradores: la publica el usuario, con «Publish release».
set -e
here=$(cd "$(dirname "$0")" && pwd); cd "$here/.."
stop() { echo "release: $1" >&2; exit 1; }
version=$(sed -n 's/^version = "\(.*\)"/\1/p' setup/Cargo.toml | head -1)
notes=docs/releases/$version.md
git fetch -q origin --tags
[ -z "$(git status --porcelain)" ] || stop "hay cambios sin guardar"
[ "$(git rev-parse HEAD)" = "$(git rev-parse origin/main)" ] || stop "se publica desde main al día"
[ -f "$notes" ] || stop "faltan las notas: $notes"
! gh release view "$version" >/dev/null 2>&1 || stop "la $version ya existe: sube la versión en setup/Cargo.toml"
out=$HOME/bb-work/release-$version
setup/test.sh 2>&1 | grep -E '^test result|FAILED|panicked'
host/build.sh "$out" && setup/build.sh "$out"
setup/scan.sh setup/out/Setup.exe setup/payload/bbnative.exe setup/payload/bbfxc.exe
cp setup/out/Setup.exe setup/out/MoonPresence.exe  # el actualizador acepta los dos nombres (update.rs)
gh release create "$version" setup/out/MoonPresence.exe --draft --target "$(git rev-parse HEAD)" --title "$version" --notes-file "$notes"
sha256sum setup/out/MoonPresence.exe
