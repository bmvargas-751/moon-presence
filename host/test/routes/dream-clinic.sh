# Viajes Sueño ↔ Clínica en bucle (#154), con los indicadores de la lápida y de la lámpara, como al elegirlos.
# Uso: [TRIPS=50] [SAVE=dream] host/test/route.sh dream-clinic [opciones]. Se para en la primera caída (route.sh).
play "${SAVE:-dream}" "$@"
wait_map m21_00_00_00
for i in $(seq "${TRIPS:-50}"); do
    travel 18; back 18
    echo "viaje $i: $(grep -a 'salud:' "$log" | tail -1 | grep -o 'en uso [0-9]* MB')" >&2
done
