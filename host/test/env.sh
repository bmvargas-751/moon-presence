# Lo común de las pruebas: otro ejecutable, otra carpeta de salida y una copia de la partida. Nunca se toca lo que juega el usuario.
# Dos pruebas a la vez: la segunda con otro BB_EXE (una copia de bbtest.exe con otro nombre), BB_OUT y BB_TEST_USER.
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
work=${BB_HOST:-$HOME/bb-work/host}
export BB_EXE=${BB_EXE:-$work/bbtest.exe} BB_MODULES=${BB_MODULES:-$work/modules-test} BB_OUT=${BB_OUT:-$work/out-test} BB_USER=${BB_TEST_USER:-$work/user-test}
case $BB_USER in "$work/user" | "$work/user/") echo "BB_TEST_USER: esa es la partida del usuario" >&2; exit 1 ;; esac
img=$(basename "$BB_EXE")  # el proceso de esta prueba
log=$BB_OUT/run.log
keys=5:cross,24:cross,27:cross,30:cross,33:cross,37:cross,41:cross  # del título a continuar la partida
mkdir -p "$BB_OUT"
nap() { perl -e "select(undef,undef,undef,$1)"; }
gone='\b887a00[0-9a-f][0-9a-f]\b'  # error de D3D con la gráfica caída, suelto: las direcciones y las fechas del registro también llevan «887a»
crashes=$BB_OUT/crashes.txt  # freno: una línea por caída de la gráfica; «ok» cuando el validador pasa después
note_crash() {  # apunta la caída de la última prueba, una sola vez
    [ -f "$BB_OUT/on-gpu" ] && grep -aq "$gone" "$log" 2>/dev/null && echo "$(date +%F) caída" >> "$crashes"
    rm -f "$BB_OUT/on-gpu"
}
running() { tasklist.exe | grep -qi "^${1:-$img} "; }  # sin nombre, el de esta prueba
