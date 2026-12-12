# Partida nueva hasta la clínica, salto ante la puerta de salida (扉_両開き_診療所出口, m24_01_00_00 -189.3 -47.4 123.2),
# se abre, se cruza y se recorre el patio hasta la verja (扉_鉄格子_診療所庭出口, -187.1 -46.6 102.1), que desde el patio
# no se abre. Sin morir ni ser visto.
KEEP=1 STOP=clinic SKIP=1 "$here/newgame.sh" --cheats nodead,hide "$@" | tail -1
grep -aq '/map/m24_01_00_00/' "$log" || fail "no llega a la clínica"
warp -189.4 -47.4 127.5 180
walk -189.3,125
go "w - 400" "- cross 150" "- - 5000"; shot 1-door
go "w - 2500" "- - 500" "w - 2500" "- - 500"; look; shot 2-yard
roll; roll; hit
warp -187.1 -46.6 106 180; go "w - 1200" "- cross 150" "- - 4000"; look; shot 3-gate
