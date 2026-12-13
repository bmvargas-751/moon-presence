---
name: issue
description: Trabaja un issue de the-hunters-dream de principio a fin, con rama, pasos, pruebas, diario y pull request. Usar con «/issue N», «sigue con el siguiente», «vamos con los vídeos» o cualquier petición de avanzar en un issue del port. También para apuntar un fallo que cuente el usuario.
---

# Trabajar un issue

Las reglas están en `AGENTS.md`; esto solo las ordena. Se trabaja desde la raíz del repo.

## Si el usuario cuenta un fallo

Abrir un issue con la plantilla `bug.md`, en el milestone de su fase, y decirle el número. No empezar a arreglarlo si hay otro a medias, salvo que lo pida.

## Con número, o «el siguiente»

1. `gh issue view N`. Sin número: el de la etiqueta `siguiente` más bajo. Si hay un pull request del agente sin fusionar, se sigue en esa rama; si no, `git switch main && git pull --ff-only` y `git switch -c N-nombre-corto`.
2. Decir en una o dos frases qué se va a hacer, y empezar. Sin pedir permiso.
3. Seguir los pasos en orden. Si es un fallo o una pieza del motor, antes de nada la skill `ds3-compare`. Marcar cada casilla al cumplirla, con `gh issue edit N --body-file`.
4. Si algo no cede en pocos intentos: rodeo, comentario en el issue con lo medido, y seguir con el resto.
5. Probar, de menos a más:

   | Se tocó | Prueba |
   |---|---|
   | `tools/shaders/hlsl.py` | `tools/shaders/ds3test.sh` (3 min, sin gráfica) |
   | `host/src` | `host/test/build.sh`, `host/test/trip.sh --check --warp --no-draw` y `host/test/trip.sh` |
   | Arranque, menús, escenas, mando, sonido, vídeo o guardado | además, `host/test/newgame.sh` (6 min); si toca los vídeos, también `SKIP=1 STOP=contract host/test/newgame.sh` (1 min), y mirar `sheet.png` |
   | `tools/hooks` | `python3 -I tools/hooks/selftest.py` |

6. Comprobar el «Listo cuando» tal como está escrito. Si no se cumple, decirlo: no se cierra.
7. `docs/log/N.md` (se crea si no está): qué se probó y las cifras, con fecha. Nunca en `docs/LOG.md`, que choca entre ramas. `docs/STATUS.md`, solo si cambia una fase.
8. `host/test/install.sh`, para la copia de desarrollo. Al juego del usuario no llega hasta la siguiente release (`AGENTS.md`, «Dónde juega el usuario»): decírselo así.
9. Commit, push y pull request con `Closes #N`. Quitar la etiqueta `siguiente` y ponérsela al que toque. El usuario fusiona.
10. Contarle el resultado: qué cambia al jugar, la prueba con su cifra y el enlace al pull request.
