# Bloodborne → PC nativo: hoja de ruta

Objetivo: que el código de Bloodborne 1.09 de tu copia corra en PC como un programa nativo, **sin emulador en medio**. Eso incluye la parte gráfica: ni el renderizador de shadPS4 ni ninguna otra pieza que interprete la GPU de la PS4 en tiempo real.

Estado actual: `docs/STATUS.md`. Lo pendiente de cada fase: los [milestones](https://github.com/bmvargas-751/the-hunters-dream/milestones).

Cada fase termina en una **puerta**: una prueba que tú ejecutas y un criterio con números. No se pasa a la siguiente sin cruzarla.

---

## 1. Qué significa «nativo» aquí

La CPU de la PS4 (AMD Jaguar) es x86-64, igual que la de tu PC. **El código de Bloodborne ya está en el juego de instrucciones del PC.** No hay que traducirlo. Hay que sustituir cuatro cosas:

| Pieza | En la PS4 | En el port |
|---|---|---|
| Sistema | `libkernel`, `libSceVideoOut`, `libScePad`, `libSceAudioOut`, `libSceSaveData`… | Implementación propia sobre Windows (Win32, SDL3) |
| GPU | El motor llena búferes de comandos GCN (PM4) y usa shaders GCN compilados | La capa gráfica del motor reescrita sobre D3D11; shaders traducidos **antes** de jugar |
| Instrucciones | Jaguar tiene SSE4a (`EXTRQ`, `INSERTQ`) | Nada: el inventario encontró `0` en los eboot de BB y DS3 |
| TLS | Acceso a variables por hilo con `%fs:` (~17.000 lecturas `mov %fs:0x0` en el eboot de BB) | En Windows no se puede usar `%fs`: se reescriben una vez para usar el TLS del sistema |

### Por qué un emulador da tirones, sube la RAM y se degrada

No es por usar el binario de PS4. Es por **dónde se corta**: un emulador corta al nivel más bajo (la GPU) y tiene que adivinar lo que el juego quiere.

| Síntoma | Causa en un emulador | Cómo lo evita el port |
|---|---|---|
| Tirones | Traduce cada shader y crea cada pipeline la primera vez que aparece | Todos los shaders y pipelines se compilan antes de jugar. Un contador en pantalla debe quedarse en `0` |
| RAM que sube | Vigila la memoria de la GPU para adivinar cuándo cambia una textura; cachés sin tope | El port se engancha a la capa gráfica del motor: el juego dice cuándo crea y destruye cada recurso |
| Lag tras una hora | Fugas y cachés que crecen | Prueba de resistencia de 4 h con telemetría y criterio numérico (fase 7) |
| CPU de más | Interpreta el flujo de comandos PM4 en la CPU | No hay PM4: la capa del motor llama a D3D11 directamente |

### Dónde está hoy la comunidad

Comprobado en los README de GitHub el 2026-12-05:

| Proyecto | Licencia | GPU |
|---|---|---|
| `deadinside28/bloodborne_pc` (bbport) | GPL-2.0 | Su propio procesador de comandos PM4 y traductor de shaders, partiendo de los de shadPS4 y reescritos |
| `Mrsuss60/bloodborne_pc_windows_port` | GPL-2.0 | Fork de bbport para Win32; su README dice que la GPU la resuelve shadPS4 |
| `droogie/bbhost` | GPL-3.0 | **Se engancha a la capa gráfica de From**: cada draw sale de los objetos del motor; shaders GCN → SPIR-V estructurado → HLSL → DXC. Aún emulado: etiquetas y fences; toda la memoria visible por la GPU (~4 GB) se importa entera en GPU dedicada; tirones al compilar pipelines en sitios no vistos |
| `bloodborne-native/*` | GPL-2.0 / MPL-2.0 | Recompilación estática a C pensada para Apple Silicon; renderizador derivado de shadPS4 sobre Metal |

**Decisión del 2026-12-05:** proyecto propio con DS3 como eje (sección 2). Estos proyectos sirven para contrastar datos, como la cifra del TLS, no como base.

### Modelo de trabajo

El de re3 y OpenRCT2: arrancar con el binario original, enganchar funciones y sustituirlas por código nativo **una a una**, comprobando cada vez que el juego se comporta igual. Cada pieza sustituida se puede probar por separado.

---

## 2. Dark Souls 3: el eje del proyecto

DS3 no es una referencia lateral: es el código de Bloodborne, portado a PC por la propia From. Lo dicen los tres ejecutables (inventario del 2026-12-05):

| Evidencia | Dato |
|---|---|
| El código de juego de DS3 vive en el espacio de nombres de BB | `NS_SPRJ`: 1.631 clases en DS3 PC. `SPRJ` es el proyecto interno de BB (`SPRJ_ps4_Master_LTO.elf`) |
| Solo DS3 PC tiene los nombres del motor | 5.179 clases con espacio de nombres en DS3 PC, entre ellas las capas gráficas `GXBS`, `GXSR`, `GXFFX`, `GXSG` y `GXVFX`. Los eboot de PS4 no traen RTTI de From |
| Anclas entre compiladores | 30.186 cadenas de BB están también en DS3 PC; 301 archivos `.cpp` del código fuente aparecen en los dos |
| Postproceso (YEBIS) | 2.514 shaders `.pso` con nombre en BB y exactamente los mismos 2.514 en DS3 PC. BB los lleva en GCN (5.493 binarios en el eboot); DS3 PC, en D3D11 (3.534 DXBC en el exe) |

El método: hacer con BB lo que From hizo con DS3.

| Paso | Qué da |
|---|---|
| DS3 PC (con RTTI) | Las clases de GX con nombre y qué métodos llaman a D3D11: el backend de PC que escribió From |
| DS3 PC ↔ DS3 PS4 | Los mismos métodos en PS4, llamando a Gnm. Compiladores distintos (MSVC ↔ clang): se anclan por cadenas, archivos `.cpp`, vtables y estructura de llamadas, no por bytes |
| DS3 PS4 ↔ BB | Los mismos métodos en BB. Mismo compilador (clang de Sony): BSim y Version Tracking de Ghidra |
| Resultado | Para cada método del backend de GX de BB, su versión D3D11 escrita por From: `docs/engine-map.md` |

**Diferencia con los ports actuales:** todos dejan que BB siga generando comandos de GPU de PS4 (PM4) y después los traducen o los procesan. bbhost también, para ordenar el trabajo y para las fences. Aquí se sustituye el backend de GX entero, como hizo From: BB no llama nunca a Gnm, así que no hay PM4, ni procesador de comandos, ni memoria de PS4 importada a la GPU.

**Cautelas:** BB es un año anterior a DS3 y no comparten SDK (BB `2.00`, DS3 `4.00`; 50 frente a 110 funciones de `libSceGnmDriver`): cada método se verifica, nunca se da por igual. Y las builds son `Master_LTO`: parte del código de GX puede estar incrustado en quien lo llama. Los métodos virtuales no se pueden incrustar, y son el primer sitio donde cortar.

Los formatos de datos también son casi los mismos (BND4, DCX, FLVER2, PARAM, FMG, EMEVD, ESD, TAE). Las diferencias conocidas: texturas (GNF con tiling de PS4 ↔ DDS), shaders (GCN ↔ DXBC), mapas (MSB de BB ↔ MSB de DS3) y el códec del audio. La fase 1 lo confirma con tus archivos.

---

## 3. Reglas del proyecto

1. **Solo copias propias**, volcadas de tu consola y compradas en Steam.
2. **Nada del juego en el repo**: ni el eboot, ni assets extraídos, ni pseudocódigo decompilado, ni el proyecto de Ghidra. En el repo van herramientas, notas con direcciones y nombres, y el código del port.
3. **Si algún día se publica algo**, solo herramientas que cada persona aplica a su propia copia, como hacen los proyectos «recomp».
4. **Nada del SDK filtrado de Sony.** Para pruebas en la PS4, OpenOrbis (libre).
5. **Todo fijado a una versión**: cada dirección de las notas lleva el `sha256` del binario del que sale.

---

## 4. Fases

### Fase 0 — Material y entorno

1. Vuelca desde tu PS4: Bloodborne 1.09 (con The Old Hunters si lo tienes) y DS3 PS4 en su última versión. De cada juego necesitas la carpeta con `eboot.bin` **descifrado** y `sce_module/`.
2. DS3 PC por Steam. Anota la versión que muestra el menú del juego.
3. Guarda los volcados **fuera** de este repo.
4. Ghidra 12.2 (pide Java 25) con Temurin 25, instalados en `~/tools` dentro de WSL sin sudo; se usa sin ventana con `tools/ghidra/headless.sh`. Para los ELF de PS4 hace falta un cargador: probar el ELF estándar, GhidraOrbis si tiene versión para 12.2, o uno propio sobre `ps4elf.py`.
5. En WSL: Python 3.11+ y `objdump`.

**Prueba:** `python3 -I tools/inventory/selftest.py` termina en `todo bien`.
**Puerta:** los tres binarios identificados con versión y `sha256` en `docs/LOG.md`.

### Fase 1 — Inventario: qué hay que sustituir

```sh
cd tools/inventory
# 1. Ejecutables (el --scan tarda unos minutos con el eboot)
python3 -I ps4elf.py --out ~/bb-inventario/bb --scan /ruta/BB/eboot.bin /ruta/BB/sce_module/*.prx
python3 -I ps4elf.py --out ~/bb-inventario/ds3ps4 --scan /ruta/DS3/eboot.bin
# 2. Datos
python3 -I assets.py --out ~/bb-inventario/bb-assets /ruta/BB/dvdroot_ps4
```

Para poner nombre a los NIDs, pasa `--names nombres.txt` con una lista de nombres de funciones del SDK (uno por línea; sale de proyectos libres de documentación de NIDs como ps4libdoc). Sin lista, el informe ya da las cuentas por biblioteca.

Qué sale:

| Archivo | Para qué sirve |
|---|---|
| `summary.txt` | Segmentos, módulos y bibliotecas importadas, con cuántas funciones usa de cada una |
| `imports.csv` | La lista exacta de funciones de sistema que el port tiene que implementar |
| `scan.txt` | Cuántas instrucciones SSE4a y accesos `%fs:` hay que reescribir |
| `assets_summary.txt` | Formatos de datos reales (mirando la cabecera, no la extensión) |

Después: comparar las bibliotecas de BB con las de DS3 PS4. **Lo que BB usa y DS3 no** es trabajo sin referencia de PC; hay que saberlo pronto.

**Prueba:** me pasas los `summary.txt`, `scan.txt` y `assets_summary.txt` (solo nombres y cuentas, nada del juego).
**Puerta:** lista cerrada y priorizada de bibliotecas de sistema, y lista de formatos de datos.

### Fase 2 — Mapa de GX: DS3 PC → DS3 PS4 → BB

**2a. Prueba de concepto: los shaders de YEBIS.** Una herramienta saca de cada ejecutable la tabla nombre → shader (GCN en BB, DXBC en DS3 PC), empareja los 2.514 nombres y compara entradas, salidas y constantes. El DXBC trae los nombres de sus constantes; el GCN no, así que de paso se le ponen nombre. Si la mayoría de los pares encajan, queda probado con datos que el código de PC de DS3 sirve de plantilla para BB.

**Resultado (2026-12-05): cruzada.** `tools/rosetta/texutil.py`: los 2.551 nombres coinciden uno a uno y el tamaño del código se mueve igual en los dos lados (Spearman `0,935` frente a `~0` en el control barajado; `93,8 %` de las variantes de una familia en el mismo orden frente a `~50 %`). La comparación de nombres de constantes se descartó como prueba: no discrimina. Detalle en `docs/LOG.md`.

**2b. Ghidra.**
1. DS3 PC 1.15.2: quitar SteamStub (sección `.bind`) con Steamless sobre una copia. La segunda `.text` de 9 MB parece una capa anti-manipulación: esas zonas se anotan y se sigue. Cargar la RTTI: clases de GX con nombre y sus vtables. Marcar los métodos que llaman a D3D11.
2. DS3 PS4: las mismas clases por vtables, cadenas y archivos `.cpp`. Marcar los métodos que escriben comandos de Gnm.
3. BB: base BSim con DS3 PS4; confirmar los pares con Version Tracking y con las anclas compartidas.
4. Lo mismo con el resto de la frontera de plataforma: archivos (`DLIO`), memoria, hilos, audio (FMOD en los dos), entrada y guardado.

Tu DS3 de PS4 es la `01.00` y el de PC la `1.15.2`. Si puedes volcar de tu PS4 la última actualización, la comparación será más limpia.

**Prueba:** `docs/engine-map.md`: por cada método de GX, su dirección en BB, en DS3 PS4 y en DS3 PC, su nombre (de la RTTI de PC) y el grado de confianza.
**Puerta:** el backend de GX de BB localizado y emparejado con el de DS3 PC: creación de texturas, búferes, shaders, estados y render targets; draws; presentación del frame.

### Fase 3 — Cargador nativo (el «host»)

El ejecutable final corre en **Windows** (el soporte de GPU de WSL no sirve para esto). Las herramientas pueden seguir en WSL.

1. Herramienta `rewriter` (se ejecuta una vez, en tu PC, sobre tu eboot): produce una imagen parcheada. `EXTRQ`/`INSERTQ` → rutinas equivalentes; accesos `%fs:` → TLS del host; tabla de enganches.
2. Host en C++20 (llvm-mingw desde WSL, `host/build.sh`): reserva la dirección base del eboot, mapea los segmentos, aplica relocalizaciones, resuelve cada import por NID a una función nuestra (ABI System V: `__attribute__((sysv_abi))` en Windows), monta el TLS y salta a la entrada.
3. Los `.prx` que trae el propio juego en `sce_module/` (por ejemplo `libc.prx`) son también código x86-64: se cargan igual que el eboot.
4. Cada import sin implementar → un stub que registra la primera llamada y devuelve un error controlado.

**Prueba:** el log muestra la secuencia de llamadas al sistema hasta la primera que falta.
**Puerta:** llega a la creación de la salida de vídeo sin crash, y dos ejecuciones dan la misma secuencia.

### Fase 4 — Sistema (libkernel y compañía)

Orden según el inventario. Grupos: memoria (directa, flexible, mapeos a dirección fija), hilos y sincronización, tiempo, archivos (`/app0/` → carpeta), E/S asíncrona, módulos, usuario y sistema (stubs coherentes).

**La PS4 es el oráculo:** para cada función dudosa, un homebrew de prueba con OpenOrbis mide su comportamiento en tu consola y se compara con el nuestro.

**Prueba:** una prueba automática por función + arranque.
**Puerta:** el juego entra en su bucle principal (manda frames, aunque todavía no se dibuje nada) y aguanta 30 min sin crash ni crecimiento de memoria.

### Fase 5 — Gráficos: el backend de GX de DS3 PC, en Bloodborne

1. **Sustituir el backend de GX** método a método por una versión nativa que sigue la de DS3 PC. Los recursos son objetos de la API, como en PC, y Gnm no se llama nunca.
2. **API: D3D11 primero, como From.** Los objetos de estado y los shaders se crean al cargar y el driver gestiona la memoria. Es lo que usa DS3 PC, sin los tirones por compilación de pipelines de Vulkan y D3D12. Otra API, solo si las mediciones lo piden.
3. **Shaders, por orden de preferencia:** el equivalente D3D11 de DS3 PC, leído de tu instalación (YEBIS y todo lo que la fase 2 empareje); si no existe, traducción GCN → HLSL offline, validada contra el original. Todo compilado antes de jugar.
4. **Texturas:** GNF con tiling de PS4 → formato lineal, **una vez**, al instalar. Nunca vigilando la memoria.
5. **Primer frame:** pantalla de título. A partir de aquí funciona RenderDoc, la gran ventaja de un port nativo.

**Prueba:** overlay con shaders compilados durante el juego, RAM, VRAM y tiempo de frame. Capturas en tu PS4 en los mismos sitios para comparar.
**Puerta:** título y Sueño del Cazador se ven como en la PS4, con el contador de compilación en `0`.

### Fase 6 — Audio, mando, guardado y vídeos

| Pieza | Plan |
|---|---|
| Audio | Confirmar el códec en el inventario; si es ATRAC9, decodificador libre; salida por WASAPI o SDL3 |
| Mando | `libScePad` → SDL3 (DualShock 4, DualSense, Xbox) |
| Guardado | `libSceSaveData` → carpeta de usuario |
| Red y trofeos | Stubs: modo sin conexión |
| Vídeos | Según el formato que dé el inventario |

**Puerta:** partida completa del primer tramo (Clínica → Gascoigne) con sonido, mando y guardado.

### Fase 7 — Resistencia (tu problema principal)

Telemetría a CSV cada segundo: RAM privada, VRAM, tiempo de frame, recursos vivos por tipo y shaders compilados.

Sesiones de 4 h: una ruta fija (Yharnam Central → Catedral, ida y vuelta) y otra quieto en una zona densa.

**Puerta:**

| Métrica | Criterio |
|---|---|
| RAM tras 10 min de calentamiento | Pendiente cercana a 0 MB/h |
| Recursos vivos al volver a la misma zona | Los mismos que la primera vez |
| Shaders compilados durante el juego | `0` |
| 1 % low del tiempo de frame | Igual en la hora 4 que en la hora 0 |

### Fase 8 — Frecuencia de imagen

- **30 → 60:** la lógica de BB está atada al frame. DS3 PC tiene un tope de 60 por la misma razón: se estudia cómo gestiona el tiempo entre frames y se lleva a BB.
- **Más de 60:** sistema por sistema (física, animación, escaleras, menús). Es donde más se rompen los juegos de From. Cada arreglo, con su prueba.

### Fase 9 — Reescritura incremental (largo plazo)

Sustituir funciones de BB por C++ propio, una a una, con pruebas diferenciales: misma entrada → misma salida que el original. Es el camino hacia un port de código fuente.

### Fase 10 — DLC y actualizaciones

The Old Hunters, los DLC pequeños y la actualización del juego, extraídos de tu copia a `~/bb-work`. El host responde a `sceAppContent*` con lo extraído (#65).

**Puerta:** con el DLC puesto, el juego lo reconoce y la zona de The Old Hunters se puede jugar; sin él, todo sigue igual.

### Fase 11 — Online (lo último)

Hoy se juega sin conexión. Sin los servidores de PSN: un servidor propio para quienes jueguen con el port. Primero mensajes, manchas de sangre y fantasmas; después cooperativo e invasiones (#66).

**Puerta:** dos PC con el port ven los mensajes y las manchas de sangre del otro, y pueden jugar juntos.

---

## 5. Escala, sin adornos

- Fases 0–2: semanas a pocos meses. Es análisis, y todo lo demás depende de ellas.
- Fases 3–4: meses.
- Fase 5: la más larga. Ver el primer frame es cuestión de muchos meses; que todo se vea bien, más.
- Jugar de principio a fin con la fase 7 superada: años de trabajo para una persona.

Si la fase 5 se atascara, el mismo mapa del motor sirve para otro camino: llevar el contenido de BB al motor de DS3 PC. Sería otro proyecto; solo se valora si llega ese momento.

---

## 6. Cómo trabajamos

1. Cada fase es un milestone, y cada tarea, un issue con sus pasos y su «Listo cuando».
2. Lo que tienes que probar tú lleva la etiqueta `tu parte`.
3. Cuando un milestone se queda sin issues, ejecutas la prueba de la fase y decidimos si se cruza la puerta. Se anota en `docs/log/fase-N.md`.

Las reglas para trabajar un issue, en `AGENTS.md`.
