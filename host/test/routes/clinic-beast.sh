# Como clinic-door, pero con la bestia de la clínica despierta (solo nodead, sin hide): se salta justo pasada la bestia
# (sala del vestíbulo, m24_01_00_00 -189.5 -48.9 138), que persigue hasta la puerta de salida; dentro y fuera, la cámara
# gira y se rueda mientras ataca. Es lo que hizo el usuario cuando el juego se cerró al cruzar la puerta (#105).
KEEP=1 STOP=clinic SKIP=1 "$here/newgame.sh" --cheats nodead "$@" | tail -1
grep -aq '/map/m24_01_00_00/' "$log" || fail "no llega a la clínica"
warp -190 -48.9 147 180; go "- - 3000"; shot 1-beast
warp -189.5 -48.9 136 180; look; roll; roll
warp -189.4 -47.4 127.5 180
walk -189.3,125
go "w - 400" "- cross 150" "- - 3000"; look; shot 2-door
go "w - 2500" "- - 300"; look; roll; look; roll; shot 3-yard
go "s - 2000"; look; roll; look; shot 4-back
