# Lo común de las pruebas: otro ejecutable, otra carpeta de salida y una copia de la partida. Nunca se toca lo que juega el usuario.
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
work=${BB_HOST:-$HOME/bb-work/host}
export BB_EXE=${BB_EXE:-$work/bbtest.exe} BB_MODULES=${BB_MODULES:-$work/modules-test} BB_OUT=${BB_OUT:-$work/out-test} BB_USER=$work/user-test
log=$BB_OUT/run.log
keys=5:cross,24:cross,27:cross,30:cross,33:cross,37:cross,41:cross  # del título a continuar la partida
mkdir -p "$BB_OUT"
nap() { perl -e "select(undef,undef,undef,$1)"; }
running() { tasklist.exe | grep -qi "$1"; }
