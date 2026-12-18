# Herramientas y rutas

## Dónde está cada cosa

| Qué | Ruta |
|---|---|
| Bloodborne 1.09 (`CUSA00900`, EE. UU.), volcado | `D:\Emulation\roms\ps4\Bloodborne\CUSA00900` → `/mnt/d/Emulation/roms/ps4/Bloodborne/CUSA00900` |
| DS3 PS4 (`CUSA07439`, Europa, `01.00`) | `/mnt/d/Emulation/roms/ps4/Dark Souls 3/Image0` (`Sc0/` = `sce_sys`) |
| DS3 PC (Steam, `1.15.2.0`) | `/mnt/c/Steam/steamapps/common/DARK SOULS III/Game` (lleva Seamless Coop instalado: `dinput8.dll`, `SeamlessCoop/`) |
| Informes generados (solo metadatos) | `~/bb-inventario/`: `bb/`, `ds3ps4/`, `bb-assets/`, `ds3ps4-assets/`, `rosetta-texutil/`, `rosetta-anchors/` |
| Ghidra 12.2 + Temurin 25.0.5.1+2 | `~/tools/ghidra_12.2_PUBLIC`, `~/tools/jdk-25.0.5.1+2` (instalado sin sudo; descargas verificadas por sha256 en `~/tools/downloads/`) |
| Shaders de los tres juegos, con `index.tsv` (mismos nombres) | `~/bb-work/bb/shaders` (GCN), `~/bb-work/ds3ps4/shaders` (GCN), `~/bb-work/ds3pc/shaders` (DXBC de From, con nombres de variables) |
| Lanzador de Ghidra sin ventana | `tools/ghidra/headless.sh <carpeta> <proyecto> [opciones]` |
| Copias de trabajo (fuera del repo) | `~/bb-work/`: `ds3pc/DarkSoulsIII.exe` (copia, mismo hash), `bb/SPRJ.flat.elf`, `ds3ps4/FDP.flat.elf`, `ext/` (nombres de NIDs, IDL de Wine, `com_vtables.tsv`) |
| Proyectos de Ghidra | `~/ghidra-projects/`: `ds3pc`, `ds3ps4` (y `bb` cuando se analice) |

Hashes clave (detalle en `docs/LOG.md`): ELF de BB 1.09 reconstruido `941f887a…5ae7` (el público); ELF de DS3 PS4 `d5b7b884…0871`; `DarkSoulsIII.exe` `ef5e07c5…498c`.

## Herramientas y cómo reproducirlo todo

Todas solo leen y solo escriben metadatos. Se ejecutan con `python3 -I`.

```sh
cd ~/projects/ports/the-hunters-dream
python3 -I tools/inventory/selftest.py && python3 -I tools/rosetta/selftest.py && python3 -I tools/ghidra/selftest.py && python3 -I tools/pc/selftest.py   # pruebas: «todo bien»
BB=/mnt/d/Emulation/roms/ps4/Bloodborne/CUSA00900; DS="/mnt/d/Emulation/roms/ps4/Dark Souls 3/Image0"
PC="/mnt/c/Steam/steamapps/common/DARK SOULS III/Game/DarkSoulsIII.exe"
python3 -I tools/inventory/ps4elf.py --out ~/bb-inventario/bb --scan "$BB/eboot.bin" "$BB"/sce_module/*.prx
python3 -I tools/inventory/ps4elf.py --out ~/bb-inventario/ds3ps4 --scan "$DS/eboot.bin" "$DS"/sce_module/*.prx
python3 -I tools/inventory/assets.py --out ~/bb-inventario/bb-assets "$BB/dvdroot_ps4"         # ~6 min (disco D: desde WSL)
python3 -I tools/rosetta/texutil.py --out ~/bb-inventario/rosetta-texutil --bb "$BB/eboot.bin" --pc "$PC"
python3 -I tools/rosetta/anchors.py --out ~/bb-inventario/rosetta-anchors --bb "$BB/eboot.bin" --ds3ps4 "$DS/eboot.bin" --pc "$PC"
# Fase 2b
N=~/bb-work/ext/ps4-names-4.00.txt   # nombres de ps4libdoc 4.00; cada uno se verifica por hash
python3 -I tools/ghidra/ps4flat.py --names $N --out ~/bb-work/bb/SPRJ.flat.elf "$BB/eboot.bin"
python3 -I tools/ghidra/ps4flat.py --names $N --out ~/bb-work/ds3ps4/FDP.flat.elf "$DS/eboot.bin"
EXCLUDE_BLOCKS="0x144dbd000 0x1456c1000" STAGE2_MODES="skip-decompiler no-const" STAGE3_MODES=only-switch tools/ghidra/staged.sh ~/ghidra-projects ds3pc ~/bb-work/ds3pc/DarkSoulsIII.exe ~/bb-work/ds3pc/staged   # por etapas; se reanuda
GHIDRA_HEADLESS_MAXMEM=4G tools/ghidra/headless.sh ~/ghidra-projects ds3ps4 -import ~/bb-work/ds3ps4/FDP.flat.elf
tools/ghidra/headless.sh ~/ghidra-projects ds3pc -process DarkSoulsIII.exe -noanalysis -readOnly \
  -scriptPath tools/ghidra/scripts -postScript ExportFeatures.java ~/bb-work/ds3pc/export
python3 -I tools/rosetta/comvtbl.py --out ~/bb-work/ext/com_vtables.tsv ~/bb-work/ext/wine-idl/{unknwn,d3dcommon,dxgi,d3d11}.idl
python3 -I tools/pc/peexport.py --exclude 4dbd000,56c1000 --out ~/bb-work/ds3pc/export-propio ~/bb-work/ds3pc/DarkSoulsIII.exe   # 2 min
python3 -I tools/rosetta/cg2map.py --pc ~/bb-work/ds3pc/DarkSoulsIII.exe --pc-export ~/bb-work/ds3pc/export-propio --bb ~/bb-work/bb/SPRJ.flat.elf \
  --bb-export ~/bb-work/bb/export --com ~/bb-work/ext/com_vtables.tsv --out ~/bb-work/map/cg2.tsv --doc docs/engine-map.md
python3 -I tools/rosetta/gxmap.py --mode cross --a ~/bb-work/ds3pc/export-propio --b ~/bb-work/bb/export --seeds ~/bb-work/map/cg2.tsv --out ~/bb-work/map/pc-bb
python3 -I tools/rosetta/gxmap.py --mode cross --a ~/bb-work/ds3pc/export-propio --b ~/bb-work/ds3ps4/export --out ~/bb-work/map/pc-ps4
python3 -I tools/rosetta/gxmap.py --mode same --a ~/bb-work/ds3ps4/export --b ~/bb-work/bb/export --out ~/bb-work/map/ps4-bb
```

| Herramienta | Qué hace |
|---|---|
| `tools/inventory/ps4nid.py` | NID de PS4 a partir de un nombre (verificado con 4 NIDs conocidos) |
| `tools/inventory/ps4elf.py` | SELF en claro → ELF en memoria; imports por biblioteca; `--scan`: SSE4a, TLS, syscall, rdtsc |
| `tools/inventory/assets.py` | Tipos de archivo de `dvdroot_ps4` por cabecera; anota enlaces rotos |
| `tools/shaders/frame.py` | Los dibujos de un volcado o de una marca, con el nombre de cada shader (#83). Lo medido de cada uno, en `docs/DRAWS.md` |
| `tools/flow/flow.py` | Flujo del juego (#70, #76): `build` lee eventos, conversaciones, parámetros, mapas, textos y llamadas del código a `~/bb-work/flow`; `text`, `flag`, `entity`, `event`, `lot` y `talk` dicen qué dispara algo y de qué depende; `seen` junta lo que escribió el juego en una prueba con `--trace-flags`; `flags` exporta `~/bb-work/flow/flags.tsv` para el menú de depuración |
| `tools/rosetta/texutil.py` | Empareja los 2.551 shaders de YEBIS de BB y DS3 PC, con controles barajados |
| `tools/rosetta/anchors.py` | RTTI, cadenas, `.cpp` y binarios de shader compartidos entre los tres ejecutables |
| `tools/ghidra/ps4flat.py` | ELF de PS4 → ELF corriente para Ghidra (`0x800000000` + vaddr): relocalizaciones aplicadas, imports con nombre, `.eh_frame` |
| `tools/ghidra/staged.sh` | Análisis por etapas que se guardan por separado (1 importar, 2 sin decompilador, 3 como en PS4); al relanzar sigue desde la última guardada |
| `tools/ghidra/scripts/ExcludeBlocks.java` | Deja sin bytes bloques de memoria antes de analizar (en DS3 PC, la segunda `.text` y `.bind`, cifradas) |
| `tools/ghidra/scripts/SetAnalyzers.java` | Lista o cambia los analizadores del decompilador (`list`, `skip-decompiler`, `like-ps4`) |
| `tools/ghidra/scripts/ExportFeatures.java` | Por función: tamaño, huellas, llamadas, imports, llamadas virtuales y cadenas; vtables (RTTI en PC, ABI Itanium en PS4) |
| `tools/ghidra/scripts/ExportVirtualCalls.java` | Con el decompilador: cada llamada virtual con desplazamiento, nº de argumentos y origen del objeto |
| `tools/shaders/pairs.py`, `host/tools/bbdiff.cpp` | Emparejan y ejecutan en WARP cada shader de DS3 PS4 traducido y el de From, con las mismas entradas; detalle en `~/bb-work/ds3pc/diff.tsv` |
| `tools/pc/ds3data.py` | Saca archivos de los `DataN.bdt` de DS3 PC por su ruta (claves públicas en `~/bb-work/ext/ArchiveKeys.cs`, de UXM) |
| `tools/pc/peexport.py` | PE x86-64 → `functions.tsv` y `vtables.tsv` como `ExportFeatures.java`, sin Ghidra (`.pdata`, RTTI de MSVC, `objdump`) |
| `tools/rosetta/comvtbl.py` | Orden y nº de parámetros de los métodos COM (D3D11, DXGI) desde los IDL |
| `tools/rosetta/d3dcalls.py` | Asigna grupos de llamadas virtuales a una interfaz COM solo si todas encajan |
| `tools/rosetta/cg2map.py` | Empareja `CoreGraphics2` entre DS3 PC y BB por la tabla de órdenes y `cg2_methods.tsv`; escribe `docs/engine-map.md` |
| `tools/rosetta/gxmap.py` | Empareja funciones y vtables entre dos ejecutables (anclas por cadenas o huellas, vtables, llamadas) |

### Host nativo (fases 3 a 5)

```sh
BB=/mnt/d/Emulation/roms/ps4/Bloodborne/CUSA00900
python3 -I tools/host/pack.py --names ~/bb-work/ext/ps4-names-4.00.txt --out ~/bb-work/host/modules \
  $BB/eboot.bin $BB/sce_module/libc.prx $BB/sce_module/libSceFios2.prx
tools/shaders/ds3test.sh [filtro]       # examina el traductor: DS3 PS4 traducido frente al DXBC de From, por software (3 min). Pasarlo tras tocar hlsl.py
tools/shaders/all.sh $BB/dvdroot_ps4   # todos los shaders, a los .pak de ~/bb-work/host/modules-test; se reanuda. A modules (con lo que se juega), a mano
host/build.sh                       # bbnative.exe en ~/bb-work/host (llvm-mingw en ~/tools)
~/bb-work/host/bbnative.exe --help  # todas las opciones que acepta, de la tabla de host/src/main.cpp; las de abajo, con ejemplos
host/run.sh --dlc CARPETA …        # los .pkg de los DLC (licencias de CUSA00900): el juego los ve instalados. run.sh la pone sola con ~/bb-work/bb-dlc; BB_DLC= vacío, sin DLC (#65)
host/run.sh --seconds 12            # registro en ~/bb-work/host/out/run.log; a los 12 s, volcado de hilos
host/gate3.sh 40                    # puerta de la fase 3
host/gate4.sh 31                    # puerta de la fase 4 (continúa la partida de ~/bb-work/host/user)
host/run.sh --selftest              # 45 comprobaciones (libkernel, mando y congelación de partida)
host/play.sh                        # para jugar: pantalla completa y mando por XInput; usa la partida de ~/bb-work/host/user
                                    # Back + Start (F1) abre Opciones; L3 + R3 (F2) abre Depuración (posición, vuelo libre, eventos y rodeos, #76)
                                    # Back + LB marca un fallo: out/marks/HHMMSS con la captura, las 10 últimas miniaturas (una por segundo),
                                    # mark.txt (hora, Present, cámara) y el volcado (frame.txt y rt); el volcado para el juego unos 2 s
host/watch.sh                       # mientras el usuario juega: marcas, fallos, avisos de D3D y la salud cada 10 s; acaba con el juego
host/pad.sh - - 200                 # al jugar, el canal en vivo solo pide capturas (out/live.bmp), «dump» y «burst»; el mando no se toca
host/run.sh --seconds 80 --input 5:cross,24:cross,27:cross,30:cross,33:cross   # continuar partida sin manos
host/run.sh --seconds 70 --dump-at 64 --input …  # lo que recibe D3D11 en 2 fotogramas (out/frame.txt) y los destinos (out/rt; las profundidades, también exactas en 24 bits, _z.bmp)
host/run.sh --seconds 600 --live --input …   # mando por órdenes: host/pad.sh [w|a|s|d|-] [botones|-] [ms] [giro x] [giro y]; deja out/live.bmp
host/pad.sh - dump 1500             # con --live: vuelca el fotograma siguiente
host/pad.sh - mid 400 127 0         # con --live: la captura a mitad de la orden, con el mando aún movido (el desenfoque al girar)
host/pad.sh - dump,mid,burst 5000 50 0   # el volcado también a mitad de la orden: dos fotogramas girando; frame.txt marca «Present N», el número de su captura en out/burst
host/run.sh --gpu-marks …           # si la GPU se cae, dice por qué dibujo iba; --debug-layer, la capa de D3D11
host/run.sh --counts …              # valor de cada contador de partículas en cada paso, a out/counts.txt
host/run.sh --all-visible …         # las consultas de visibilidad dicen siempre «visible» (prueba)
host/run.sh --snap-ps CLAVE,… …       # en el volcado, constantes del PS y del VS y vértices (desde su desplazamiento) de cada dibujo con ese PS, al dibujarlo; 1 KB por búfer, y la pila del juego que llega al dibujo
host/run.sh --shader-pak RUTA …    # prueba: los shaders de ese .pak (bbfxc.exe CARPETA PAK, con su list.tsv) sustituyen a los de los módulos
host/run.sh --null-srv 30,31 …      # esas ranuras de textura, vacías en todas las etapas (prueba)
host/run.sh --dump-on CLAVE …       # vuelca el primer fotograma en que se dibuja con ese PS, pasado el segundo 45. Con --snap-ps, además, los
                                    # vértices en la memoria del juego al dibujar y al cerrar la lista (líneas «JUEGO vb» de frame.txt)
host/run.sh --count-ps CLAVE,… …    # cuántos dibujos con ese PS (o esos) ejecuta cada fotograma, y los que llegan sin dibujarse; una línea «cuenta PS» en el registro cuando cambia. Con varias claves, además, «cuenta PS por clave» (n.º de la clave en la lista: dibujos). «espejo»: los del reflejo plano, con cualquier PS
host/run.sh --no-light-hold …       # sin repetir la luz puntual que falta un solo fotograma (rodeo del #143: la antorcha al andar)
TAG=x host/test/route.sh light-walk # #143: copia de la partida (zone7), quieto y adelante y atrás fotograma a fotograma; cuenta los apagones de luz
host/pad.sh - burst 1500            # con --live: cada fotograma de la orden, a 480x270, en out/burst (se junta con host/test/sheet.py); en el registro, «ráfaga N: X ms», lo que duró cada uno
host/pad.sh w circle,tap,burst 1500 # tap: los botones, solo los primeros 150 ms, y la palanca toda la orden. Así rueda: el juego pide soltar el círculo con la palanca empujada
python3 -I host/test/flicker.py out-test/burst   # fotogramas sueltos que no se parecen a sus vecinos (A B A), en la mitad de abajo
host/run.sh --water-bias N …      # unidades de profundidad que se adelanta el agua pegada al suelo (rodeo del #54; por defecto 16, 0 lo quita)
host/run.sh --all-targets …        # pone también los destinos a los que el PS no escribe (sin la opción se quitan, como en GCN: #54, los anillos en el aire, y #62); en marcha, pad.sh - idle 800 lo alterna
host/run.sh --ring-discard …       # prueba del #54: descarta cada anillo de vértices la primera vez que lo escribe una lista diferida
host/run.sh --no-fog-depth …        # la niebla vuelve a desvanecerse contra la copia de la profundidad del juego, sin el agua, y se corta en recto (sin la opción, rodeo del #54)
host/run.sh --reflect-sky …         # el cielo vuelve al reflejo plano del agua; sin la opción no se dibuja (rodeo del #54)
host/run.sh --check --warp --no-draw …   # valida cada dibujo como la capa de depuración, por software y a 30 fps. Con --live, «host/pad.sh - look 9000» dibuja solo para esa captura
host/run.sh --keep-destroyed …      # no suelta lo que el juego destruye ni lo que suelta YEBIS (prueba)
host/run.sh --monitor 2 …           # la ventana, en el segundo monitor (1 es el principal; los demás, de izquierda a derecha). Las pruebas en vivo abren en el 2
host/run.sh --twins …               # al cerrar, los gemelos vivos a out/twins.tsv: cuándo nació cada uno, tipo, clase del juego (vtable) y descripción
host/test/tint.sh NOMBRE CLAVE:COLOR …   # tiñe esos PS de un color liso (#83); deja ~/bb-work/tint/NOMBRE.pak para --shader-pak
host/run.sh --trace-flags …         # cada indicador de evento que escribe el juego, con quién lo llama, a out/flags-seen.tsv; luego flow.py seen (#70)
host/run.sh --hitches …             # en cada fotograma de más de 60 ms, una línea «tirón:» en el registro: dónde estaban los hilos, dibujos, tiempo
                                    # dentro de los ganchos del host (los que más) y una captura out/slow-T.bmp con su brillo medio; cada 10 s, el host
                                    # por fotograma; y una miniatura por segundo en out/timeline
host/run.sh --shots …               # una captura entera cada 300 fotogramas, a out/shotN.bmp; apagada por defecto porque llena el disco (a 4K, 32 MB cada una)
host/run.sh --flip-mode 2 …         # el modo de volcado del juego (Game.FlipMode): 2 = 60 fps; sin la opción, el 4 (30 fps)
host/run.sh --overlay 2 …           # capa de depuración (#73), como «Depuración» en el menú: 1, fps; 2, además tiempos de fotograma, dibujos y memoria
host/run.sh --settings RUTA …       # los ajustes del menú del host (Back + Start o F1); con --play, el settings.ini junto al ejecutable. La línea de órdenes manda
host/run.sh --resolution 2560x1440 … # a qué tamaño dibuja el juego (de 640x360 a 7680x4320; por defecto 1920x1080). 4K aún falla (#48)
host/run.sh --yebis-off bb37f0:1 …   # pruebas: pone a 0 el argumento N de esas funciones (RVA:N, hasta 6), para ver qué efecto de YEBIS enciende cada interruptor
host/run.sh --census …              # cada 60 s, la memoria del host por tamaños (montones, zonas y primer puntero de cada bloque) a out/census-N.tsv
host/run.sh --profile …             # cada 10 ms, dónde está cada hilo del juego que no espera, a out/profile.tsv (cada 30 s y al cerrar),
                                    # con su pila deshecha: las cuatro primeras funciones del host y la primera del juego. En los fotogramas
                                    # de más de 60 ms, todos los hilos del proceso, también los que esperan, a out/profile-slow.tsv
python3 -I tools/host/selftest.py   # prueba
```

### Comparar con DS3

```sh
python3 -I tools/ds3/compare.py shader <nombre, clave o sha1>            # DXBC de From, GCN de PS4 y nuestro HLSL, a ~/bb-work/compare
python3 -I tools/ds3/compare.py func <dirección, clase o texto> --code   # la misma función en los tres, decompilada
```

### Candados (`tools/hooks`)

`pre-commit` y `pre-push`, de git: nada del juego en un commit y nada directo en `main`. `guard.py`, de Claude Code: la partida del usuario no se toca. `host/play.sh` copia la partida en `~/bb-work/respaldo/saves` antes de abrir.

### Pruebas (`host/test`)

Usan `bbtest.exe`, `modules-test`, `out-test` y `user-test`: nunca el ejecutable, los shaders ni la partida con los que se juega.

**Freno:** si una prueba tira la gráfica, `live.sh` solo abre con `--warp` hasta que pase `trip.sh --check --warp --no-draw`. Con 3 caídas en un día, se deja y se anota.

```sh
host/test/build.sh                  # compila en bbtest.exe
host/test/trip.sh [opciones]        # prueba corta: carga, Sueño y viaje a la clínica (100 s); acaba en «todo bien»
host/test/newgame.sh                # prueba larga: partida nueva, del título al Sueño, con la introducción, sin manos (6 min); capturas en out-test/newgame/sheet.png
SKIP=1 STOP=contract host/test/newgame.sh   # salta la introducción con options y para en el creador (1 min)
host/test/deaths.sh [N] [opciones]  # memoria: viaja a la clínica y deja que la bestia lo mate N veces (1 min cada una); tabla en out-test/deaths.csv
IDLE=420 host/test/deaths.sh 10     # y después 7 min quieto en la lámpara, una línea por minuto: la memoria ya asentada
python3 -I host/test/profile.py [--threads GXWorker,main]  # tras --profile: muestras por función del juego (con la lista de Ghidra) y
                                    # por módulo; --host, por función del host (con sus nombres); --in ntdll.dll, solo las de ese módulo;
                                    # --slow [--at 59.7], en los tirones: cuánto trabaja cada hilo y dónde espera
python3 -I host/test/timeline.py [--around]  # tras una prueba con --hitches: hojas de 120 s con una miniatura por segundo, tirones
                                    # y cargas marcados (out-test/timeline-N.png); --around, una fila por tirón (tirones.png)
python3 -I host/test/walk.py -200.6,210   # lleva al personaje a ese punto (x,z) y dice dónde está; sin puntos, solo lo dice. --live deja la cámara en out-test/camera.txt
host/test/live.sh dream 1200        # abre en vivo la partida del Sueño; «new», sin datos de guardado
host/test/live.sh zone2 open        # sin límite y con sonido, para que el usuario la coja con el mando; BB_OUT=…/out-test host/watch.sh la sigue
COLS=4 host/test/step.sh "w - 800" "- cross 150" "- - 300 90 0"   # mueve, pulsa, gira; capturas en out-test/live.png
host/test/live.sh zone3 80 --chr-watch --flip-mode 2   # en el puente de Yharnam central, con los lobos (user-zone3)
python3 -I tools/chr/watch.py out-test/chrwatch.bin --series 7:0xcc   # la memoria de cada enemigo, fotograma a fotograma: aquí, su animación
HOURS=4 host/test/endurance.sh      # resistencia en movimiento (#16): vueltas de viajes, golpes y muertes; tabla en out-test/endurance.csv
host/run.sh --rewrite-diff NOMBRE   # fase 9 (#92): la función reescrita y la original con la misma entrada; diferencias y ciclos al registro
python3 -I tools/shaders/yebis.py --bb SPRJ.flat.elf --only-bb --out DIR   # posproceso solo de BB, sin DS3 PC (#93); el host lo usa con --yebis-bb
host/test/close.sh                  # cierra la prueba como quien cierra la ventana; si no responde, a la fuerza
host/test/install.sh                # pasa lo probado a ~/bb-work/host (desarrollo), con copia de lo anterior; no toca la instalación de Windows
```

| Archivo de `host/src` | Qué hace |
|---|---|
| `loader.cpp` | Módulos, relocalizaciones, imports y traza (`--trace first`, `all` o `seq`) |
| `threads.cpp`, `memory.cpp`, `files.cpp`, `kernel.cpp` | `libkernel` sobre Windows |
| `system.cpp` | Usuario, mando, audio, partidas y red: respuestas mínimas, sin conexión |
| `cg2.cpp`, `cg2.h` | `CoreGraphics2` sobre D3D11: cada objeto del juego tiene un gemelo, y el estado se lee de `GuestState` al dibujar |
| `yebis.cpp` | Posproceso: la capa D3D11 del eboot, repetida en el D3D11 de verdad, con los shaders de DS3 PC |
| `scaleform.cpp` | Título, menús e interfaz: estado que Scaleform fija en su contexto de Gnm, repetido en D3D11 |
| `icons.cpp` | Iconos de botones de Xbox (#64): identifica por huella los `KG_*` y dos atlas de `common.tpf.dcx` con botones dibujados. Los iconos se dibujan con Direct2D/DirectWrite sobre WARP (en los atlas, recodificados en BC7) y `scaleform.cpp` cambia la vista en vivo según `buttons` y el mando |
| `audio.cpp` | AJM (ATRAC9 con `host/third_party/atrac9`, MIT) y AudioOut (WASAPI en estéreo). `--mute`: sin altavoces; `--wav`: guarda la mezcla en `out/audio.wav` |
| `pad.cpp` | Mando de Xbox o compatible (XInput), con vibración; solo con la ventana en primer plano |
| `ime.cpp` | Teclado en pantalla: el cuadro para escribir el nombre, dibujado con Direct2D sobre la imagen |
| `overlay.cpp` | Capa de depuración (#73): arriba a la izquierda, los fps y, en «Completo», el tiempo de los últimos 240 fotogramas, los dibujos, la memoria y los recursos vivos; las cifras, de `telemetry.cpp` |
| `telemetry.cpp` | Cada segundo, una línea en `out/telemetry.csv`: fotogramas (y cuántos pasan de 40 ms), memoria (también la mapeada por el juego y, con `--census`, la de los montones de Windows), memoria de la gráfica, recursos vivos por tipo y shaders creados. El resumen va a `out/telemetry.txt` cada 10 s y al cerrar: tiempos de fotograma, el 1 % peor y la pendiente de la memoria. También jugando; cada sesión pisa la anterior |
| `check.cpp` | `--check`: compara lo enlazado con lo que declaran los shaders (tipos, enlaces entre etapas, vistas, vértices, destinos) |
| `detile.cpp`, `hook.cpp` | Texturas de PS4 a lineales; ganchos sobre funciones del eboot |
| `video.cpp` | Salida de vídeo: refresco de 59,94 Hz y cambios de búfer, sin ventana |
| `movie.cpp` | Vídeos del juego: `libSceAvPlayer` sobre Media Foundation (H.264 a NV12, AAC 5.1 a estéreo). El fotograma se sube a las texturas del reproductor en `cg2.cpp` |
| `gnm.cpp` | `libSceGnmDriver` sin GPU de PS4: los envíos no hacen nada, el cambio de búfer va al momento y las marcas que lee la CPU se escriben al grabarse |
| `flags.cpp` | `--trace-flags` (#70): espía de `0x8013cfcc0`, la función del juego que escribe los indicadores |
| `savedata.cpp` | Partidas en `~/bb-work/host/user/savedata` |
| `steps.cpp` | Visor: en qué paso (`Clase::STEP_X`) está cada proceso del motor |
| `chrtrace.cpp` | Enemigos por dentro (#74): `--chr-trace` (posiciones a `chr.csv`), `--chr-watch` (la memoria de los enemigos a menos de 40 m en cada fotograma: IA, personaje, módulos, palanca, ruta y las variables de su grafo de Havok, a `chrwatch.bin`) y `--chr-spy` (vigía por hardware con la pila de quien escribe). `--cheats` pone desde el arranque los interruptores del menú de depuración (`noattack`, `aifreeze`…) |
| `tests.cpp` | `--selftest` |
| `update.cpp` | Pregunta por la última versión publicada y abre `Setup.exe --update` (#120) |
| `low.cpp` | Memoria por debajo de 1 TB para lo que recibe el juego |

El juego (`/app0`) se abre solo para lectura; lo que escribe va a `~/bb-work/host/user`.

## Instalador y lanzador Moon Presence (`setup/`, Rust)

`Setup.exe` instala **Moon Presence** en el PC del jugador (lo que en desarrollo hacen `tools/host/pack.py` y `tools/shaders/`) y, una vez instalado, actúa como lanzador completo (`settings.ini`, gestión de rutas y DLC en `moon-presence.ini` con compatibilidad con `thd.ini`, copias de seguridad en `backups\` y actualizador). Crea dos accesos directos: **Bloodborne** (`bbnative.exe`) y **Moon Presence** (`Setup.exe`). Guía para el jugador: `docs/INSTALL.md`.

```sh
curl https://sh.rustup.rs | sh -s -- -y --profile minimal && rustup target add x86_64-pc-windows-gnu   # una vez
host/build.sh ~/bb-work/next-rw && setup/build.sh            # setup/out/Setup.exe, con bbnative.exe y bbfxc.exe dentro
setup/test.sh                                                 # pruebas de Rust, en Linux y en Windows, con la descarga real de GitHub
setup/scan.sh ARCHIVO…                                        # Microsoft Defender, sin que borre nada
setup/release.sh                                              # la versión de setup/Cargo.toml, a un borrador de GitHub; la publica el usuario
cargo run --release --bin check -- JUEGO [ACTUALIZACIÓN] [DLC]  # lo que comprueba Setup.exe
cargo run --release --bin pack -- SALIDA eboot.bin ...        # mismos .bbm que pack.py, sin nombres (el host empareja por NID)
cargo run --release --bin shaders -- JUEGO SALIDA && python3 -I compare.py SALIDA   # mismo HLSL que Python: «igual»
Setup.exe --auto JUEGO DESTINO [--patch C] [--dlc C] [--shaders-from C]   # instalación sin ventanas, para pruebas (install.log)
```

Actualizar (#120, #124, #130): el juego (`host/src/update.cpp`) solo pregunta: antes de cargarse abre `Setup.exe --offer X.Y.Z` si hay una versión nueva (salvo con `MP_NO_OFFER=1` o `THD_NO_OFFER=1`, que pone el lanzador al abrirlo), y luego avisa en el menú. El lanzador también comprueba versiones nuevas en segundo plano. `Setup.exe --update` baja el nuevo a `update\`, y ese, con `--apply CARPETA`, cambia el programa (`setup/src/update.rs`) y migra accesos y registro si venían del nombre anterior. Queda en `out\update.log`. Para probarlo:

```sh
bbnative.exe --version-as 0.0.9        # en una carpeta instalada: como si fuera esa versión, para ver la ventana; con MP_NO_OFFER=1, el aviso del menú
MP_UPDATE_FROM=RUTA Setup.exe --update    # ese Setup.exe del disco en vez del publicado (también acepta THD_UPDATE_FROM)
Setup.exe --apply CARPETA --shaders-from C   # la segunda parte sola, con los .pak ya hechos
Setup.exe --uninstall --quiet          # desinstala su propia carpeta sin ventana, conservando partidas, respaldos y ajustes; sale con 0 si todo fue bien
```

La cadena entera, con GitHub de verdad: compilar host e instalador con una versión anterior a la publicada en `setup/Cargo.toml` (sin subirlo), instalar con `--auto` en otra carpeta y abrir su `bbnative.exe`. Desinstalar está en `setup/src/uninstall.rs`.

Si cambia un traductor, `setup/build.sh` se para: se sube `SHADERS` en `setup/src/update.rs` si cambia el resultado, y se repite con `--lock`.

Cada cambio en `tools/shaders/hlsl.py` se repite en `setup/src/shader/hlsl.rs`, y `compare.py` tiene que dar «igual».
