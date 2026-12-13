# Avanzar lo más posible (#112): las lámparas del juego en el orden de la historia, desde la partida del Sueño, sin manos.
# Se viaja con los indicadores del propio juego (tools/flow/flow.py lamps: los que encienden la lápida y la lámpara al
# elegir), sin menús. Dentro de un mapa, de lámpara en lámpara andando por la malla de navegación (150 s como mucho);
# si no llega, vuelta al Sueño y viaje. En cada lámpara: captura, vuelta de cámara, golpes y volteretas (con
# exterminate, el golpe mata). Si el juego cae, se apunta, se reabre y sigue con la siguiente. En el resumen, por
# lámpara: cómo llegó, fps, recursos que el juego no pudo crear (#115) y líneas nuevas de YEBIS (#105).
# Uso: SECS=9000 host/test/route.sh advance [opciones]; ORDER="18 19" para otras lámparas. Resumen: advance.tsv.
order=${ORDER:-18 19 20 21 16 17 13 14 15 11 12 32 33 38 40 34 35 36 37 42 43 39 41 22 23 24 10 25 26 27 28 29 30 31 44 45 46 47 49 50 51 52 53 54}
cheats=nodead,exterminate,nostamina
lamps > /dev/null
table=$dir/advance.tsv
printf 'lámpara\tmapa\tzona\tcómo\tresultado\tsegundos\tfps\trecursos no creados\tlíneas YEBIS\tdónde\n' > "$table"
crashed() { grep -aq "$gone\|$down" "$log"; }
refusals() { grep -ac 'CG2: el juego no crea' "$log"; }
yebis() { grep -ac 'YEBIS:' "$log"; }  # las del desenfoque (#105) y los fallos de YEBIS
open_dream() {  # la partida del Sueño, con todas las lámparas encendidas
    play dream --cheats "$cheats" "$@"
    wait_map m21_00_00_00
    local n; n=$(grep -ac 'debug: indicador .* = 1' "$log")
    lamps | cut -f5 | sed 's/^/flag /; s/$/ 1/' > "$BB_OUT/debug-cmd.txt"
    for _ in $(seq 20); do go "- - 250"; [ "$(grep -ac 'debug: indicador .* = 1' "$log")" -gt "$n" ] && break; done
    go "- - 1000"
    here_lamp=  # en el Sueño
}
open_dream "$@"
crashes=0
for n in $order; do
    line=$(lamp "$n"); [ -n "$line" ] || continue
    map=$(cut -f2 <<< "$line") zone=$(cut -f3 <<< "$line")
    read -r lx ly lz <<< "$(cut -f8 <<< "$line")"
    start=$SECONDS before=$(refusals) before_y=$(yebis) how=viaje
    echo "== lámpara $n: $zone ($map)" >&2
    (
        KEEP=1
        if [ -n "$here_lamp" ] && [ "$(lamp "$here_lamp" | cut -f2)" = "$map" ]; then  # mismo mapa: andando
            read -r m x y z _ < "$BB_OUT/player.txt"
            pts=$(python3 -I "$here/../../tools/nav/navmesh.py" path "$map" "$x,$y,$z" "$lx,$ly,$lz" 2>/dev/null)
            if [ -n "$pts" ]; then
                timeout 150 python3 -I "$here/walk.py" $pts > "$dir/walk-$n.txt" 2>&1
                read -r m x y z _ < "$BB_OUT/player.txt"
                if python3 -I -c 'import sys, math; a = list(map(float, sys.argv[1:])); sys.exit(math.dist(a[:3], a[3:]) > 6)' "$x" "$y" "$z" "$lx" "$ly" "$lz"; then
                    echo andando > "$dir/how"
                fi
            fi
        fi
        if [ ! -f "$dir/how" ]; then
            [ -n "$here_lamp" ] && back "$here_lamp"
            travel "$n"
        fi
        go "- - 2000"; shot "$n-llega"
        look; hit; hit; roll; hit; roll
        shot "$n-pelea"
    ) > "$dir/step-$n.txt"
    ok=$?
    [ -f "$dir/how" ] && how=$(cat "$dir/how") && rm -f "$dir/how"
    fps=$(grep -a 'salud:' "$log" | tail -1 | grep -o '[0-9.]* por segundo' | cut -d' ' -f1)
    if crashed; then
        result="caída: $(grep -a "$gone\|$down" "$log" | head -1 | cut -c10-110)"
        crashes=$((crashes + 1)); cp "$log" "$dir/crash-$n.log"
    elif [ $ok != 0 ]; then
        result="no llega: $(grep -a '^MAL' "$dir/step-$n.txt" | head -1 | cut -c6-110)"
    elif [ "$(cut -d' ' -f1 "$BB_OUT/player.txt")" = "$map" ]; then
        result=bien
    else
        result="en otro mapa: $(cut -d' ' -f1 "$BB_OUT/player.txt")"
    fi
    place=$(tail -1 "$dir/where.txt" 2>/dev/null | cut -d: -f2- | python3 -I -c 'import sys; print(sys.stdin.read().strip()[:100])')  # por caracteres, no bytes
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$n" "$map" "$zone" "$how" "$result" $((SECONDS - start)) "${fps:--}" $(($(refusals) - before)) $(($(yebis) - before_y)) "$place" >> "$table"
    echo "   $how: $result" >&2
    if crashed || [ $ok != 0 ]; then  # de nuevo desde el Sueño
        [ $crashes -ge 5 ] && { echo "5 caídas: se para" >&2; break; }
        if crashed || ! (KEEP=1; back "$n") > /dev/null; then open_dream "$@"; fi
        here_lamp=
        continue
    fi
    here_lamp=$n
done
column -t -s $'\t' "$table"
