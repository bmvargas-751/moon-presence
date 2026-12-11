---
name: ds3-compare
description: Compara un shader, una función o un efecto de Bloodborne con su versión en Dark Souls III de PS4 y de PC. Usar SIEMPRE como primer paso ante un fallo del port (algo se ve, suena o se comporta mal, o la gráfica se cae), antes de probar a ciegas, y al implementar una pieza nueva del motor.
---

# Comparar con DS3

DS3 PC es lo que hizo From con este mismo código. Primero se mira ahí; luego se toca BB.

Desde la raíz del repo:

```sh
python3 -I tools/ds3/compare.py shader <nombre, trozo del nombre, clave del registro o sha1>
python3 -I tools/ds3/compare.py func <dirección, clase de DS3 PC o texto> [--game bb|ps4|pc] [--code]
```

0. **Mirar `docs/DRAWS.md`:** qué dibuja cada shader, ya medido, y lo descartado. `python3 -I tools/shaders/frame.py MARCA` pone nombre a los dibujos de un volcado; `host/test/tint.sh` tiñe candidatos. Lo que se averigüe, se anota allí.
1. **De qué se trata.** Si es un dibujo, `host/pad.sh - dump 1500` en una prueba en vivo da las claves de sus shaders (`out-test/frame.txt`). Si es otra cosa, una clase, un texto o una dirección.
2. **Shader:** leer el DXBC de From, el GCN de PS4 y nuestro HLSL. `examen: igual` quiere decir que el traductor da lo mismo que From; entonces el fallo está en lo que se le enlaza, no en el shader. Los nombres y la posición de cada constante salen en la cabecera del DXBC.
3. **Función:** `--code` deja las versiones decompiladas en `~/bb-work/compare`. Si no tiene pareja, seguir por los vecinos que enseña, o buscar la clase en DS3 PC (solo él tiene nombres).
4. **Anotar** en el issue qué es igual, qué cambia y las direcciones, con el hash del binario. Nunca el pseudocódigo.

Las parejas con confianza `baja` hay que comprobarlas leyendo el código.
