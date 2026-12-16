# Saltos de detalle al mirar a los lados (#143): quieto en varios puntos, la cámara va y vuelve. Con STEP=1, además, dos metros adelante y atrás.
# Uso: LAMPS=16,11 host/test/route.sh popping-turn --detail 8 [opciones]
play dream --lod-log --cheats nodead,hide "$@"; wait_map m21_00_00_00
lamps | cut -f5 | sed 's/^/flag /; s/$/ 1/' > "$BB_OUT/debug-cmd.txt"; nap 5
lamps > "$dir/lamps.tsv"
python3 "$here/popping_turn.py" "$dir/lamps.tsv" "${LAMPS:-16,11}"
