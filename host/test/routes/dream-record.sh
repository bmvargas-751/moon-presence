# Graba un paseo por el Sueño con el mando de prueba (--record-route), para comprobar tools/nav/recorded.py: luego
# «recorded.py out-test/route-rec.tsv dream-replay --save dream» y route.sh dream-replay lo repite.
rm -f "$BB_OUT/route-rec.tsv"
play dream --record-route "$@"
go "w - 3000" "- - 300" "wd - 1500" "- - 300" "w - 2500" "- - 300" "wa - 2000" "- - 300" "- cross 150" "- - 2000" "w - 1500" "- - 500"
shot 1-fin
