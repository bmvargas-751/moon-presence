#!/bin/bash
# Para el agente, mientras el usuario juega (#58): sigue el registro y avisa de cada marca (Back + LB), fallo, aviso de D3D o tirón;
# la salud, cada 10 s.
# Uso: host/watch.sh [patrón extra]   termina cuando se cierra el juego. Las marcas: out/marks/HHMMSS (shot, miniaturas, frame.txt, rt)
# BB_OUT: otra carpeta (out-test, para una prueba de host/test/live.sh … open)
out=${BB_OUT:-${BB_HOST:-$HOME/bb-work/host}/out}
case $out in *out-test) exe=bbtest.exe ;; *) exe=bbnative.exe ;; esac
tail -n 0 -F "$out/run.log" 2>/dev/null | grep -a --line-buffered -E "marca|FALLO|== |tirón|mando:|salud:|GPU:|D3D:${1:+|$1}" |
    grep -a --line-buffered -v -E "D3D: ([0-9]+ dibujos por|visibilidad|informe en|gemelos|memoria de la gráfica|contexto )" &  # D3D, sin el informe de cada 10 s
while tasklist.exe 2>/dev/null | grep -qi "$exe"; do sleep 5; done
echo "== el juego se ha cerrado"
pkill -P $$ 2>/dev/null
