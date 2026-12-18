# #143: la luz local que se apaga un fotograma al andar unos pasos adelante y atrás; quieto no sale.
# Caso del usuario: copia de su partida (zone7), sala de ladrillo con una luz cálida en el suelo, justo al cargar.
# Fotograma a fotograma (burst): quieto, y PASSES veces adelante y atrás; flicker.py cuenta los apagones por los brillos
# de la mitad de abajo. Falla si hay alguno. Tomas en OUT/light-walk/TAG.
# Uso: TAG=base host/test/route.sh light-walk [opciones de bbnative]
play "${ZONE:-zone7}" --cheats nodead,hide "$@"
where > "$dir/where.txt"
keep=$BB_OUT/light-walk/${TAG:-walk}; rm -rf "$keep"; mkdir -p "$keep"
n=0 steps="still:- "
for i in $(seq "${PASSES:-3}"); do steps+="w$i:w s$i:s "; done
for step in $steps; do
    name=${step%%:*} keys=${step#*:}
    rm -rf "$BB_OUT/burst"; go "$keys burst ${MS:-1500}"; cp -r "$BB_OUT/burst" "$keep/$name"
    out=$(python3 -I "$here/flicker.py" "$keep/$name" 1)
    k=$(grep -o '[0-9]* caídas sueltas' <<< "$out" | cut -d' ' -f1)
    echo "$name: $(head -1 <<< "$out"); $k apagones $(grep -o ': [0-9 ><()]*$' <<< "$out")"
    n=$((n + k))
done
echo "apagones: $n"
[ "$n" -eq 0 ] || fail "la luz se apaga: $n apagones"
