# #54: el agua pegada al suelo que se apaga en fotogramas sueltos al mover la cámara. Quieto no sale: water-stop no lo ve.
# En el mismo sitio, dos giros lentos y unos pasos, fotograma a fotograma (burst); flicker.py cuenta los apagones, por
# los brillos que caen y por la imagen entera.
# Falla si hay alguno. Tomas en OUT/water-turn/TAG. Otro sitio con agua: ZONE=zone AT=- (sin salto), o AT="X Y Z GRADOS".
# Uso: TAG=bias2 host/test/route.sh water-turn --water-bias 2
play "${ZONE:-zone2}" --cheats nodead,hide "$@"
[ "${AT:=-234.3 -59.5 -31.3 135}" = - ] || warp $AT
go "- - 4000"
keep=$BB_OUT/water-turn/${TAG:-turn}; rm -rf "$keep"; mkdir -p "$keep"
n=0
for step in "right - 4000 50" "left - 4000 -50" "walk w 1500 0"; do
    read -r name keys ms turn <<< "$step"
    rm -rf "$BB_OUT/burst"; go "$keys burst $ms $turn 0"; cp -r "$BB_OUT/burst" "$keep/$name"
    out=$(python3 -I "$here/flicker.py" "$keep/$name" 1); echo "$name: $(head -1 <<< "$out"); $(tail -1 <<< "$out" | cut -c1-90)"
    n=$((n + $(grep -o '[0-9]* caídas sueltas' <<< "$out" | cut -d' ' -f1) + $(grep -o '[0-9]* sospechosos' <<< "$out" | cut -d' ' -f1)))
done
[ "$n" -eq 0 ] || fail "el agua se apaga: $n avisos"
