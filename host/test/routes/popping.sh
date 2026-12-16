# Saltos de detalle (#143): el mismo camino de ida y vuelta en varias zonas, contando los cambios de nivel de los modelos.
# Uso: LAMPS=16,17,11 host/test/route.sh popping --detail 4 [opciones]; sin --detail, como en PS4
play dream --lod-log --cheats nodead,hide "$@"; wait_map m21_00_00_00
lamps | cut -f5 | sed 's/^/flag /; s/$/ 1/' > "$BB_OUT/debug-cmd.txt"; nap 5
lamps > "$dir/lamps.tsv"
python3 "$here/popping.py" "$dir/lamps.tsv" "${LAMPS:-16,17,11}"
