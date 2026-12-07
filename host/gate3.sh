#!/bin/sh
# Puerta de la fase 3: N ejecuciones hasta sceVideoOutOpen y comparación de la secuencia de llamadas por hilo.
# Uso: host/gate3.sh [N]
here=$(cd "$(dirname "$0")" && pwd)
n=${1:-10} dir=${BB_HOST:-$HOME/bb-work/host}/gate3
rm -rf "$dir"; mkdir -p "$dir"
for i in $(seq 1 "$n"); do
    BB_OUT=$dir/$i "$here/run.sh" --trace seq --stop-at sceVideoOutOpen --seconds 60 > /dev/null 2>&1
    echo "ejecución $i: código $?; $(grep ' == ' "$dir/$i/run.log" | tail -1)"
done
cd "$dir" || exit 1
find . -name 'seq-*.txt' -printf '%f\n' | sort -u | while read -r f; do
    echo "$f: en $(ls -- */"$f" | wc -l) ejecuciones, $(cat -- */"$f" | wc -l | awk -v n="$n" '{print int($1/n)}') llamadas de media, $(md5sum -- */"$f" | cut -c1-32 | sort -u | wc -l) versiones"
done
