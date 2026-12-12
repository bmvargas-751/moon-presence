# De la camilla de la clínica a la calle, andando por la malla de navegación (goto), sin saltos: la puerta del cuarto,
# la escalera, la sala de la bestia (dormida: hide), la puerta de salida y el patio. Comprueba goto y la malla.
KEEP=1 STOP=clinic SKIP=1 "$here/newgame.sh" --cheats nodead,hide "$@" | tail -1
grep -aq '/map/m24_01_00_00/' "$log" || fail "no llega a la clínica"
door -200.0 -40.5 209.2; shot 1-room-door  # 扉_両開き_診療所スタート直後
goto -198 -48.9 169; shot 2-hall
door -189.3 -47.4 123.2; shot 3-exit  # 扉_両開き_診療所出口
goto -187.5 -47 108; look; shot 4-yard
