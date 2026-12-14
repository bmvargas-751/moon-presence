# Reglas del repo

Al empezar: `docs/STATUS.md` y los issues con la etiqueta `siguiente`. No rehacer cifras ni inventarios: están en `docs/log/` (desde el 2026-12-12) y en `docs/LOG.md` (hasta entonces).

## Método

- **DS3 es el eje.** Ante un fallo, por este orden:
  1. Buscar el mismo shader, función o efecto en DS3 PS4 (GCN) y DS3 PC (DXBC, D3D11) y comparar: `tools/ds3/compare.py`, skill `ds3-compare`.
  2. `--check --warp --no-draw`, que no toca la gráfica.
  3. Mirar en internet cómo lo resolvieron otros, solo para aprender.
  4. La gráfica, al final.
- No se usa ni se hereda shadPS4, ni se proponen forks de bbhost, bbport o el port de Mrsuss60.
- Si un fallo no cede en pocos intentos: rodeo, anotarlo en su issue y seguir. Nada de relanzar el juego en bucle: `host/test` frena tras una caída de la gráfica.
- No se dice «causa encontrada» sin haberlo medido.

## Límites

- Nada del juego en el repo ni en los issues: ni binarios, ni assets, ni pseudocódigo decompilado, ni capturas. Todo eso vive en `~/bb-work`.
- El repo es público desde el 2026-12-13: todo lo que se sube, también issues y comentarios, lo lee cualquiera. Sin datos personales del usuario ni rutas de su PC con su nombre.
- Solo copias propias. Nada del SDK filtrado de Sony.
- Cada dirección se anota con el hash del binario del que sale.
- Los candados de `tools/hooks` no se saltan: protegen la partida del usuario, los commits y `main`.
- Las pruebas van con `host/test`, nunca con la partida del usuario (`~/bb-work/host/user`). Avisar antes de una prueba que pueda colgar la gráfica.

## Dónde juega el usuario

- Juega desde **su instalación de Windows**, la de `Setup.exe`. La carpeta cambia si reinstala: está en `InstallLocation`, en `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\MoonPresence`. No abre `~/bb-work/host`. El registro de sus partidas está en `out\run.log` de esa carpeta.
- Los arreglos le llegan con una release: el juego le avisa, le da a descargar y ya (actualizador, #120). Nunca se le pide desinstalar, reinstalar ni copiar archivos a mano.
- Un arreglo fusionado o probado **no** está en su juego. No se dice «instalado» ni «ya lo tienes» sin comprobar el `bbnative.exe` de esa carpeta.
- Esa carpeta no se toca sin preguntarle.
- Publicar: subir la versión en `setup/Cargo.toml`, notas en `docs/releases/VERSIÓN.md` y, ya en `main`, `setup/release.sh`, que deja un borrador. **La publica el usuario**, nunca el agente.
- Antes de publicar, el `bbnative.exe` y el `Setup.exe` se pasan por Microsoft Defender (`setup/scan.sh`; ya lo hace `release.sh`). El 2026-12-13 le borró el juego en plena partida por una falsa alarma. Su antivirus no se toca.

## Paso a paso de un issue

1. Coger uno con `siguiente`. Rama `N-nombre-corto`, donde `N` es el número del issue.
2. Seguir sus casillas y marcarlas al cumplirse.
3. Probar según lo tocado: la tabla está en la skill `issue` (`.claude/skills/issue/SKILL.md`).
4. Anotar en `docs/log/N.md`, el archivo del issue, qué se probó y con qué cifras. Un archivo por issue, para que dos ramas no choquen. Si cambia una fase, `docs/STATUS.md`.
5. Commit, push y pull request con `Closes #N`, sin pedir permiso. Si el anterior sigue abierto, se sigue en esa misma rama.
6. El usuario fusiona; el agente nunca fusiona. Todo cambio en `main` entra así.
7. Lo probado se pasa a la copia de desarrollo (`~/bb-work/host`) con `host/test/install.sh`. Al usuario le llega con la siguiente release.

Lo nuevo que aparezca por el camino va a un issue aparte, en el milestone de su fase.

## Estilo

Documentos, issues, commits y pull requests en español, cortos y sin firma del agente. Código, opciones y nombres de archivo en inglés.
