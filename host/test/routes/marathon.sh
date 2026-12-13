# Jugar seguido (#16): HOURS horas (5 por defecto) en una sola partida, sin trucos. De lámpara en lámpara: viaje, andar
# hacia los enemigos, golpes y volteretas, morir y reaparecer, vuelta al Sueño y otra zona (marathon.py).
# Si el juego se cierra o se atasca, guarda su registro, reabre y sigue. Resumen: marathon.tsv y marathon.txt, en OUT.
# Uso: HOURS=5 host/test/route.sh marathon [opciones de bbnative]
end=$((SECONDS + $(python3 -I -c 'import sys; print(round(float(sys.argv[1]) * 3600))' "${HOURS:-5}")))
rm -f "$BB_OUT"/marathon.tsv "$BB_OUT"/marathon.txt "$BB_OUT"/marathon-*.log
run=1 skip=0
while left=$((end - SECONDS)); [ $left -gt 120 ]; do
    SECS=$((left + 300))
    (KEEP=1; play dream "$@"; wait_map m21_00_00_00) || { echo "partida $run: no arranca"; "$here/close.sh"; break; }
    lamps | cut -f5 | sed 's/^/flag /; s/$/ 1/' > "$BB_OUT/debug-cmd.txt"; nap 5
    lamps > "$dir/lamps.tsv"
    python3 "$here/marathon.py" "$dir/lamps.tsv" "$((end - SECONDS))" "$skip"; code=$?
    [ $code = 0 ] && break
    cp "$log" "$BB_OUT/marathon-$run.log"
    skip=$(($(wc -l < "$BB_OUT/marathon.tsv" 2>/dev/null || echo 0) + run)) run=$((run + 1))
    [ $run -gt 6 ] && { echo "6 partidas: se para"; break; }
done
echo "partidas: $run"
