# Registro

Una entrada por prueba: fecha, versión y hash del binario, qué se probó, resultado y si se cruzó la puerta.

## Binarios

| Juego | Plataforma | Versión | Archivo | sha256 |
|---|---|---|---|---|
| Bloodborne | PS4, `CUSA00900` (EE. UU.) | `APP_VER 01.09` | `eboot.bin` (SELF) | `d65f0b4f01d59166aed16f8604196d8b7dd805abbf0758b356e8f1354c9429f9` |
| Bloodborne | ELF reconstruido | 1.09 | `SPRJ_ps4_Master_LTO.elf` | `941f887a562aae054fac35af8cc8f27cf075f3d4cc2e029fb5ae2a663aaa5ae7` (el que piden bbhost y los ports) |
| Dark Souls III | PS4, `CUSA07439` (Europa) | `APP_VER 01.00`, sin actualizar | `eboot.bin` (SELF) | `83c9935a75a25033b3006580d7e2d49940cf1c7485df101adbe2a6df57efaa74` |
| Dark Souls III | ELF reconstruido | 01.00 | `FDP_ps4_Master_LTO.elf` | `d5b7b8847e1d0f6b52eeb939c4e46b6bf23e4e8564af37812a47f6950b0d0871` |
| Dark Souls III | PC (Steam) | `1.15.2.0` | `DarkSoulsIII.exe` | `ef5e07c55222f14ffddecf2c724a0c2a95cef0d4da0e075b0de0bb108b69498c` |

Rutas: `D:\Emulation\roms\ps4\Bloodborne\CUSA00900`, `D:\Emulation\roms\ps4\Dark Souls 3\Image0`, `C:\Steam\steamapps\common\DARK SOULS III\Game`. Informes en `~/bb-inventario/` (WSL), fuera del repo.

## Entradas

### 2026-12-05 — Fase 0 y fase 1 (ejecutables)

- Los eboot y los `.prx` son SELF con los segmentos **en claro** (firma falsa). `ps4elf.py` reconstruye el ELF en memoria; los datos de `PT_SCE_LIBVERSION` van pegados al final del SELF.
- Verificación: el ELF reconstruido de BB coincide byte a byte con el hash público de la 1.09.

| Dato | Bloodborne | DS3 PS4 |
|---|---|---|
| Proyecto interno | `SPRJ`, build `Master_LTO` | `FDP`, build `Master_LTO` |
| SDK | `2.00` (`0x02000071`) | `4.00` (`0x04008061`) |
| Código ejecutable | 81 MiB (incluye datos de solo lectura) | 71 MiB |
| Imports (NIDs) | `701` (`661` funciones enlazadas) | `779` |
| Imports comunes con DS3 | `640`; solo BB: `61` (22 de `libSceHttp`, 20 de `libc`) | — |
| `libSceGnmDriver` | `50` | `110` |
| SSE4a (`EXTRQ`/`INSERTQ`) | `0` | `0` |
| Lecturas TLS `mov %fs:0x0` | ~`17.100` | ~`13.800` |
| `rdtsc` (cota superior) | `3.191` | `2.739` |

- DS3 PC 1.15.2: D3D11 + DXGI, XInput 1.3, FMOD (`fmodex64`, `fmod_event64`), Bink, Steam; lleva SteamStub (`.bind`) y una segunda `.text` de 9 MB.
- RTTI: DS3 PC conserva ~9.400 nombres de clase (MSVC); en los eboot de PS4 la búsqueda de nombres con espacio de nombres da ~190. DS3 PC es el diccionario de nombres del motor.
- Contraste con bbhost: su documentación reescribe el TLS en `17.127` puntos, la misma cifra de `mov %fs:0x0` de nuestro inventario. También dice que DS3 PC pone D3D11 bajo la misma capa gráfica (GX) que bbhost lleva a Vulkan.
- Puerta de la fase 1 (ejecutables): **cruzada**. El inventario de datos sigue en curso.
- Actualización de DS3 en `updates/`: es una release de la scene en RAR, no un volcado propio. No se usa (regla 1).

### Decisión

Proyecto propio, con DS3 como eje: sustituir el backend de GX de BB como From hizo con DS3 PC. No se parte de bbhost ni de los ports derivados de shadPS4: todos siguen dejando que BB genere comandos de GPU de PS4. Se usan solo para contrastar datos.

### 2026-12-05 — Datos restaurados

- `dvdroot_ps4/parts` tenía 144 enlaces simbólicos rotos del gestor BB Launcher (mod «Vertex Explosion fix»). Apuntaban a `D:\Emulators & Roms\…\Mods-Active`, que ya no existe.
- Sustituidos por los 144 originales de `Mods-BACKUP`, verificados byte a byte. La copia de seguridad sigue intacta. BB Launcher todavía cree que el mod está activo.

### 2026-12-05 — Pruebas a favor de basarse en DS3

| Evidencia | Dato |
|---|---|
| Espacio de nombres del código de juego de DS3 | `NS_SPRJ` (1.631 clases en DS3 PC); `SPRJ` es el proyecto interno de BB |
| RTTI | DS3 PC: 5.179 clases con espacio de nombres (capas gráficas `GXBS` 173, `GXSR` 115, `GXFFX` 42, `GXSG` 31, `GXVFX` 22). DS3 PS4 y BB: solo las de FMOD |
| Cadenas compartidas | BB tiene 53.309 (≥ 6 caracteres): 32.664 también en DS3 PS4, 30.186 en DS3 PC, 26.350 en los tres |
| Archivos `.cpp` nombrados | BB 454, DS3 PC 373, DS3 PS4 400; comunes BB ∩ DS3 PC: 301 |
| Shaders de YEBIS (`.pso`) | 2.514 nombres en BB y 2.514 en DS3 PC (2.649 en DS3 PS4) |
| Binarios de shader en el ejecutable | BB 5.493 GCN (`OrbShdr`); DS3 PS4 5.741 GCN; DS3 PC 3.534 DXBC |

### 2026-12-05 — Fase 2a: shaders de YEBIS, BB ↔ DS3 PC

Herramienta: `tools/rosetta/texutil.py` (prueba: `tools/rosetta/selftest.py`). Informe en `~/bb-inventario/rosetta-texutil/`.

- Los dos ejecutables llevan el mismo archivo empaquetado `TexUtil_D3D11`: registros de 256 bytes (nombre, desplazamiento y tamaño en texto) y después los datos. **2.551 shaders en cada uno** (2.514 de píxeles y 37 de vértices) y **los mismos nombres, uno a uno**.
- BB: contenedor `FXOR` con 2 programas GCN por shader de píxeles y 3 por shader de vértices, y la reflexión con nombres. DS3 PC: DXBC `ps_4_0` / `vs_4_0`.

| Prueba | Pares reales | Control (pares barajados) |
|---|---|---|
| Correlación de Spearman entre el tamaño del código en PC y en BB | `0,935` | `0,020`, `−0,012`, `0,001` |
| Variantes de una misma familia en el mismo orden por tamaño (72 familias) | `93,8 %` | `49,6 %`, `50,3 %`, `50,0 %` |
| Nombres de la reflexión: «encaja» (descartada como prueba) | `94,8 %` | `21,0 %` (y `73,7 %` «parcial») |

- Conclusión: cada par es el mismo programa compilado para dos máquinas, variante por variante. El postproceso de BB tiene su versión D3D11 escrita por From dentro de `DarkSoulsIII.exe`.
- Descartado: la comparación de nombres no discrimina, porque casi todos los shaders declaran el mismo bloque de 32 constantes globales. Y la tabla de ranuras de entrada del pie `OrbShdr` no se dejó leer con el formato que se suponía: queda pendiente, sin adivinar.
- Lo que esto no prueba todavía: que el backend de GX de BB se pueda emparejar con el de DS3 PC. Eso es la fase 2b.
- Puerta de la fase 2a: **cruzada**.

### 2026-12-05 — Fase 1 (datos)

Herramienta: `tools/inventory/assets.py`. Informes en `~/bb-inventario/bb-assets/` y `~/bb-inventario/ds3ps4-assets/`.

| Dato | Bloodborne | DS3 PS4 |
|---|---|---|
| Archivos / tamaño | 28.736 / 29,2 GiB | 15.245 / 21,7 GiB |
| Contenedores | BND4, BHF4/BDF4, compresión DCX `DFLT` | Los mismos |
| Formatos comunes | FLVER, TPF, MSB, FFX, Scaleform (`gfx`), Havok (`hkxbdt`), FMOD (`fsb` FSB5 + `fev`) | Los mismos |
| Modelos de mapa | Sueltos: 11.033 `flver` | Empaquetados: 7.245 `mapbnd` |
| Shaders de escena | `shaderbnd` (7) | `shaderbdlebnd`: el empaquetado de shaders cambió entre los dos |
| Solo en uno | `gparambnd`, `paramdefbnd`, `filterparam`, `arealoadlist` | `behbnd`, `texbnd`, `mapbnd` |

- Puerta de la fase 1 (datos): **cruzada**.

### 2026-12-06 — Fase 0: Ghidra instalado; fase 2b preparada

- Ghidra 12.2 (`ghidra_12.2_PUBLIC_20261016.zip`, sha256 `2c2cd776db3c1f6a097ba418922378ac3649cadd5e844a6f5f088ae628a7be67`, publicado por la NSA en la release `Ghidra_12.2_build`).
- Ghidra 12.2 pide **Java 25** (`application.java.min=25`): se instaló Temurin `25.0.5.1+2` (sha256 de la API de Adoptium, verificado). El JDK 21 que se bajó primero se borró.
- Todo en `~/tools`, sin sudo. Lanzador: `tools/ghidra/headless.sh`. Prueba: importar y analizar `/bin/true` → `Analysis succeeded`.
- Nueva herramienta `tools/rosetta/anchors.py` (con su prueba en `tools/rosetta/selftest.py`). Reproduce las cifras de «Pruebas a favor de basarse en DS3»: RTTI DS3 PC `5.179`, DS3 PS4 `191`, BB `179` (todo FMOD en PS4); cadenas de BB también en DS3 PC `30.186`; `.cpp` BB ∩ DS3 PC `301`.
- Ficha de los ports existentes, comprobada en GitHub: `docs/research/existing-ports.md`.
- Estado y siguiente paso para retomar: `docs/STATUS.md`.

### 2026-12-06 — Fase 2b: preparación (en curso)

**Steamless no hace falta para el análisis estático.** Entropía por sección de `DarkSoulsIII.exe` (`ef5e07c5…498c`): el `.text` principal (`0x2719e00` bytes) está entre 6,3 y 7,0, lo normal en código x86-64, y empieza con instrucciones válidas; `.bind` (el stub de SteamStub) está en 8,0 y la segunda `.text` (9 MB) en 7,5. `.pdata` declara `222.420` funciones en el `.text` principal y todas empiezan con opcodes corrientes: el stub no cifra el código. Steamless solo haría falta para ejecutar el exe sin Steam, y eso no se necesita.

**GhidraOrbis no sirve:** su última release (`1.0156`, 2026-10-13) llega a Ghidra 12.1.4. Se hizo un convertidor propio.

**Nombres de los imports:** de `idc/ps4libdoc` (rama `4.00`, tarball sha256 `72fa9e7f…380e`) se sacan solo los nombres (16.126); `ps4nid.py` calcula el NID de cada uno, así que un nombre solo se acepta si su hash coincide. Resultado: **701 de 701** imports de BB y **779 de 779** de DS3 PS4 con nombre (los 50 de `libSceGnmDriver` de BB incluidos). Lista en `~/bb-work/ext/ps4-names-4.00.txt`.

**`tools/ghidra/ps4flat.py`** (prueba: `tools/ghidra/selftest.py`): ELF de PS4 → ELF x86-64 corriente en `0x800000000 + vaddr`, con las relocalizaciones aplicadas, un hueco con nombre por import y secciones `.eh_frame`/`.eh_frame_hdr`. Ghidra 12.2 lo importa como `x86:LE:64:default:gcc` sin extensiones.

| Dato | BB 1.09 | DS3 PS4 01.00 |
|---|---|---|
| ELF de origen (sha256) | `941f887a…5ae7` | `d5b7b884…0871` |
| ELF convertido (sha256) | `16b28d0f…dd5e` | `74e0d5f3…7318` |
| Relocalizaciones aplicadas | RELATIVE `231.478`, R_X86_64_64 `2.838`, JUMP_SLOT `661`, GLOB_DAT `23` | RELATIVE `225.374`, R_X86_64_64 `2.406`, JUMP_SLOT `758` |
| Inicios de función en `.eh_frame_hdr` | `162.959` | `139.358` |

**Tabla de métodos COM:** `tools/rosetta/comvtbl.py` lee los IDL de Wine (`d3d11.idl`, `dxgi.idl`, `d3dcommon.idl`, `unknwn.idl`; commit `42c95e67`) y da interfaz, índice, desplazamiento, método y número de parámetros: 59 interfaces; `ID3D11DeviceContext` 115 métodos (`DrawIndexed` en `0x60`, 3 parámetros), `ID3D11Device` 43, `IDXGISwapChain::Present` en `0x40`.

**Anclas de texto de GX en los tres ejecutables:** 317 cadenas con «GX» comunes a BB, DS3 PS4 y DS3 PC, entre ellas las categorías `GX.Device`, `GX.Shader`, `GX.State`, `GX.Resource`… y los parámetros `…:GXParamId`.

**Clases de GX en la RTTI de DS3 PC** (403): `GXBS::GXDeviceContext`, `GXTexture2D`, `GXTexture3D`, `GXTextureCube`, `GXRenderTarget2D`, `GXDepthStencilBuffer`, `GXPixelShader`, `GXVertexShader`, `GXComputeShader`, `GXShaderResourceView`, `GXSwapChainOperator`, `GXSR::GXRenderContext`, `GXSR::GXRenderPassContext`…

### 2026-12-06 — Fase 2b: análisis de los ELF de PS4 y emparejamiento DS3 PS4 ↔ BB

**Fallo corregido: Ghidra no crea las funciones de `.eh_frame`.** En el primer análisis de DS3 PS4 solo había `35.930` funciones de las `139.358` que declara `.eh_frame_hdr` (`104.931` sin crear). `ps4flat.py` escribe ahora `<salida>.starts.txt` y `tools/ghidra/scripts/CreateFunctions.java` (`-preScript`) las crea antes del análisis: `139.357/139.357` en DS3 PS4 y `162.958/162.958` en BB.

| Programa en Ghidra | Análisis | Funciones exportadas | Vtables (ABI Itanium) |
|---|---|---|---|
| DS3 PS4 (`74e0d5f3…7318`) | 20 min | `140.108` | `12.428` (`2.063` ranuras `__cxa_pure_virtual`) |
| BB (`16b28d0f…dd5e`) | 32 min | `166.377` | `12.102` |

**BB y DS3 PS4 no salen del mismo clang.** En los `3.319` pares seguros (conjunto de cadenas único en los dos), solo el `4,0 %` tiene la misma secuencia de mnemónicos y el `13,5 %` el mismo número de instrucciones (razón de tamaño: mediana `0,88`); en cambio el `72,1 %` llama al mismo número de funciones. Los SDK distintos (`2.00` y `4.00`) traen versiones distintas del compilador: las huellas exactas no sirven entre los dos; la estructura de llamadas sí.

**Emparejamiento DS3 PS4 ↔ BB** (`gxmap.py --mode same`, con firmas de callees y callers): `24.998` pares (alta `4.763`, media `8.921`, baja `11.314`) y `1.106` vtables. **Validación** (`--holdout 0.2`: se esconden 663 anclas por cadenas y se mira si la propagación las recupera):

| Confianza | Semilla 1 | Semilla 2 |
|---|---|---|
| media | `157` bien, `1` mal (`99,4 %`) | `139` bien, `3` mal (`97,9 %`) |
| baja | `67` bien, `3` mal (`95,7 %`) | `53` bien, `2` mal (`96,4 %`) |
| sin recuperar | `431` | `460` |

Los pares son fiables; la cobertura es baja (18 % de las funciones de DS3 PS4).

**Gnm, distinto en los dos:** DS3 PS4 llama a `108` funciones `sceGnm*` desde `400` funciones; BB a `45` desde `151`. BB no llama nunca a `sceGnmDrawIndex`, `sceGnmDispatchDirect` ni `sceGnmSetVgtControl` (DS3 PS4: 9 funciones cada una); solo BB usa `sceGnmSetPsShader`, `sceGnmSetCsShader`, `sceGnmUpdatePsShader` y `sceGnmDrawInitDefaultHardwareState200`. Solo `17` de las 400 funciones Gnm de DS3 PS4 tienen pareja en BB.

**BB escribe los paquetes de draw en su propio código.** Nueva columna `pm4` en `ExportFeatures.java`: cabeceras PM4 de tipo 3 que aparecen como constantes (código de operación conocido, flags ≤ 3). DS3 PS4: `644` funciones con cabeceras PM4 y **ninguna** de draw o dispatch (las hace el driver). BB: `334`, y `15` con `DRAW*`/`DISPATCH*` (vaddr del ELF `941f887a…5ae7`):

| vaddr | Paquete | Llamadores |
|---|---|---|
| `0x10740a0`, `0x1074360` | `DRAW_INDEX_2` | 1, 3 |
| `0x10741b0`, `0x1074250` | `DRAW_INDEX_AUTO` | 9, 0 |
| `0x1074420` | `DRAW_INDEX_OFFSET_2` | 5 |
| `0x10744d0`, `0x10745d0`, `0x10746f0`, `0x10747f0` | `DRAW_INDIRECT`, `DRAW_INDIRECT_MULTI`, `DRAW_INDEX_INDIRECT`, `DRAW_INDEX_INDIRECT_MULTI` | 1, 0, 1, 0 |
| `0x1074c50`, `0x1074d10`, `0x108a350`, `0x108a410` | `DISPATCH_DIRECT` | 13, 0, 1, 0 |
| `0x1074de0`, `0x1074e80` | `DISPATCH_INDIRECT` | 3, 0 |

Llamadores directos: `35` (3 en vtables); a dos niveles: `101` (17 en vtables). Es el fondo del camino de dibujo de BB: el backend de GX está por encima, en esos llamadores.

**Pista sin confirmar:** DS3 PS4 contiene una sola vez la ruta `E:\__d\repos\orbisd3d\Library\src\gnmx\lwgfxcontext.cpp` (un archivo de Gnmx compilado dentro de un repositorio llamado `orbisd3d`). BB y DS3 PC no la tienen. Con un solo dato no se afirma nada sobre una capa tipo D3D11 en DS3 PS4.

### 2026-12-06 — DS3 PC: análisis perdido y relanzado por etapas

**El primer análisis de DS3 PC se perdió entero.** Empezó a las 00:09 de una sola vez (`-import` con análisis). El log calla desde las 01:01 y el PC se apagó antes de que terminara. Ghidra sin ventana solo guarda al final, así que el proyecto quedó vacío (`32K`) y con un bloqueo viejo.

**Causa probable de la tardanza:** en un PE, Ghidra 12.2 activa por defecto `Decompiler Parameter ID`, que decompila cada función (en DS3 PC, `222.420`). En los ELF de BB y DS3 PS4 viene apagado y no corrió: sus análisis fueron `Decompiler Switch Analysis` `222 s` y `Call Convention ID` `7 s`, `18–30 min` en total.

**Arreglo:** `tools/ghidra/staged.sh` (etapas que se guardan por separado y se reanudan) y `tools/ghidra/scripts/SetAnalyzers.java` (`skip-decompiler`, `like-ps4`). Etapa 2 sin decompilador; etapa 3 como en PS4: switch y convención de llamada sí, `Parameter ID` no, para que los tres análisis sean comparables. Probado con una DLL pequeña: las tres etapas guardan, cada una corre los analizadores esperados y al relanzar se saltan las hechas.

**Segundo intento parado a mano (13:09, tras 1 h 58 min en la etapa 2).** El volcado de hilos de Java mostraba siempre `ConstantPropagationAnalyzer` / `X86Analyzer.flowConstants` (el analizador de constantes de x86): más de 80 min, frente a `234–240 s` en BB y DS3 PS4. Causa: la segunda `.text` de DS3 PC.

- Saltos `JMP rel32` desde el `.text` principal hacia la segunda `.text` (`0x144dbd000`, `0x903c00` bytes, entropía 7,5): `16.483`, cada uno a un destino distinto. Control con ventanas del mismo tamaño: `1.358` y `2.943` en `.rdata`, `389` en memoria sin mapear. `CALL rel32`: `544` hacia `271` destinos.
- El punto de entrada (`0x1456c1310`) cae en `.bind` (SteamStub, entropía 8,0).
- Lectura: una protección contra manipulaciones con trampolines en la segunda `.text`; Ghidra seguía los saltos y desensamblaba bytes cifrados u ofuscados. No se confirma qué protección es.

**Arreglo:** `tools/ghidra/scripts/ExcludeBlocks.java` deja sin bytes la segunda `.text` y `.bind` en la etapa 1 (`EXCLUDE_BLOCKS` en `staged.sh`); las direcciones siguen existiendo, así que los saltos quedan como referencias. Probado al importar el exe real en un proyecto aparte. Coste conocido: en las funciones con un trampolín, Ghidra no sigue el código posterior al salto; se podrá recuperar con los rangos de `.pdata`. Tercer intento lanzado a las 13:11; logs del segundo en `~/bb-work/ds3pc/staged-intento2-sin-exclusion/`.

**Tercer intento, etapa 2 relanzada sin el analizador de constantes (14:15).** Sin la zona cifrada, `x86 Constant Reference Analyzer` empezó hacia las 13:38 (27 min dentro de la etapa) y a las 14:15 seguía (`~36 min`; en BB y DS3 PS4, `234–240 s`). El volcado de hilos muestra a los hilos de análisis turnándose el candado de la base de datos (`db.DBHandle`) al leer el contexto de registros: avanza con 1-2 núcleos. Medida previa en `d3d11.dll` de Windows (con / sin el analizador): referencias del código a cadenas `734` / `674` (se conserva el 92 %), a otros datos `16.368` / `8.978`, funciones `8.286` / `8.224`. Plan B: `STAGE2_MODES="skip-decompiler no-const"` (modo `no-const` de `SetAnalyzers.java`); la etapa 3 lo mantiene apagado. La etapa 1 guardada se reutilizó; logs de la etapa parada en `~/bb-work/ds3pc/staged/etapa2-intento3-con-const/`. Diferencia con PS4 a tener en cuenta al emparejar: allí sí corrió este analizador.

**Qué analizadores necesita `ExportFeatures.java` (medido en `d3d11.dll` de Windows, 15:00).** Exportación con análisis completo / plan B (sin decompilador ni constantes) / mínimo (además sin pila, escalares, Function ID, Variadic, tablas de direcciones y Shared Return Calls) / mínimo con escalares / plan B sin pila:

| Análisis | Tiempo | Funciones | Llamadas | Cadenas |
|---|---|---|---|---|
| completo | 57 s | 8.014 | 21.022 | 456 |
| plan B | 30 s | 8.008 | 20.910 | 455 |
| plan B sin pila | 16 s | 8.008 | 20.910 | 455 |
| mínimo | 10 s | 7.941 | 20.821 | **7** |
| mínimo con escalares | 14 s | 7.941 | 20.821 | 452 |

`Scalar Operand References` es el que crea las referencias a cadenas de las que vive el emparejamiento; `Stack` no cambia nada de la exportación; el de constantes casi nada. Orden de Ghidra 12.2: constantes y escalares en `REFERENCE_ANALYSIS` (antes), pila en `DATA_TYPE_PROPOGATION` (después). En DS3 PC la etapa 2 (14:15) llegó a escalares hacia las 14:5x y avanza con un solo hilo, con el mismo cuello de botella (búsquedas del contexto de registros en la base de datos). La etapa 3 pasa a `only-switch` (solo `Decompiler Switch Analysis`), en `~/bb-work/ds3pc/staged/config.sh`, que `staged.sh` carga en cada etapa.

**16:10: etapa 2 en `Function ID`** (los escalares ya pasaron). Todos los volcados de hilos de hoy (constantes, escalares, Function ID) caen en el mismo sitio: la lectura del contexto de instrucción (`InstructionDB.getRegisterValue` → `AddressRangeMapDB.getValue` → iterador de la base de datos). Hipótesis probada y **no confirmada**: que el analizador TEB (solo en PE; guarda `GS_OFFSET` en `200` rangos en `d3d11.dll`) obligara a ir a la base de datos. En `d3d11.dll`, sin él, la exportación es idéntica y los tiempos apenas cambian (pila `9,8` → `7,7 s`). DS3 PC tras la etapa 1: `163.299` funciones ya creadas por el cargador y ningún rango de contexto guardado.

### 2026-12-06 — Paso 4: cobertura DS3 PS4 ↔ BB

**Nueva regla en `gxmap.py`: propagación por orden de direcciones.** El enlazador deja juntas las funciones de un mismo `.cpp` en los dos ejecutables: el `89,6 %` de los pares «alta» consecutivos (ordenados por la dirección de DS3 PS4) también va en orden en BB. Entre dos pares seguros consecutivos (alta o media) en el mismo orden y a menos de `0x8000` bytes, las funciones sin pareja del hueco (hasta 6 por lado) se alinean por orden, con la misma similitud que el resto. Huecos 1×1 entre pares seguros: `724`; 2×2: `318`; 3×3: `223`. Rondas por defecto: 20 (para cuando no sale nada nuevo; converge en la 9.ª). Prueba nueva en `tools/rosetta/selftest.py`.

| `--mode same`, DS3 PS4 ↔ BB | Sin orden | Con orden |
|---|---|---|
| Pares | `25.013` (alta 4.763, media 9.003, baja 11.247) | `30.102` (alta 4.763, media 12.354, baja 12.985) |
| Holdout semilla 1: media / baja | `157`/`1` (99,4 %) · `67`/`3` (95,7 %) · sin recuperar `431` | `205`/`1` (99,5 %) · `91`/`5` (94,8 %) · `357` |
| Holdout semilla 2: media / baja | `138`/`3` (97,9 %) · `53`/`2` (96,4 %) · `461` | `189`/`3` (98,4 %) · `81`/`2` (97,6 %) · `382` |

(Antes de esta regla el mapa daba `25.013`, no los `24.998` anotados más arriba, que son de una versión anterior del script. Es determinista: mismo resultado con cualquier `PYTHONHASHSEED`.) Mapa nuevo en `~/bb-work/map/ps4-bb/`; el anterior, en `~/bb-work/map/ps4-bb-sin-orden/`.

**La zona de GX casi no mejora.** Cobertura por nivel sobre las funciones que tocan Gnm (nivel 0: DS3 PS4 importa `sceGnm*`; BB importa `sceGnm*` o escribe PM4):

| Nivel | DS3 PS4 con pareja | BB con pareja |
|---|---|---|
| 0 | `20` → `30` de 400 | `100` → `148` de 468 |
| 1 | `47` → `48` de 445 | `98` → `101` de 315 |
| 2 | `40` → `41` de 166 | `31` de 178 |
| 3 | `49` → `52` de 160 | `29` → `32` de 238 |

Probado sin éxito: (1) normalizar los imports de Gnm entre SDK (`SetPsShader350` = `SetPsShader`; `sceGnmDrawIndexAuto` = el PM4 `DRAW_INDEX_AUTO` que escribe BB): el mismo número de pares; (2) anclas por el conjunto de operaciones de GPU alcanzables (profundidad 0-2): precisas (todas las que ya tenían pareja coinciden) pero solo 1-5 nuevas; (3) firmas de callees con las operaciones de GPU de los callees sin pareja: 1 clave común. Lectura: la capa de Sony (Gnm, Gnmx) cambia entre el SDK `2.00` de BB y el `4.00` de DS3 PS4 (BB escribe los draws en su propio código; DS3 PS4 llama a `sceGnmDraw*` y lleva además Gnmx de `orbisd3d`), y el código de GX tiene muy pocas cadenas. La zona de GX hay que atacarla desde arriba (las clases de From, con los nombres de la RTTI de DS3 PC), no desde Gnm.

### 2026-12-06 — DS3 PC sin Ghidra: `tools/pc/peexport.py`

**El tercer intento con Ghidra falló a las 16:39** tras 144 min de la etapa 2: `OutOfMemoryError: Java heap space` en `Create Address Tables` (analizador 22 de 26; Java pasó de 7,9 a 10,8 GB en 4 min). Se deja Ghidra para DS3 PC.

**Extractor propio** (`tools/pc/peexport.py`, mismo formato que `ExportFeatures.java`): vtables por la RTTI de MSVC (COL con `pSelf` = su RVA → TypeDescriptor → vftable en `[-1]`); funciones por `.pdata` (las encadenadas son trozos de la madre) más hojas sin `.pdata` (destinos de `call` directos, `lea` relativos a RIP hacia código y ranuras de vtable, hasta el primer `int3`); instrucciones con `objdump -d -M intel` sobre cada rango (también el código que sigue a los saltos hacia la zona cifrada). Validado contra la exportación de Ghidra de `d3d11.dll`: callees idénticos en el `98,6 %` de las funciones (`99,6 %` de los callees de Ghidra), imports `98,1 %`, cadenas `99,9 %`; todas sus funciones existen en Ghidra (Ghidra tiene un 11 % más, sobre todo trozos internos). Tamaño e instrucciones no coinciden (rango de `.pdata` frente a cuerpo por flujo).

DS3 PC (`ef5e07c5…498c`, sin la segunda `.text` ni `.bind`): `61 s`; `10.692` vftables (`96.224` ranuras; `382` de clases GX con `1.810` métodos distintos); `187.702` funciones (`163.299` de `.pdata`); con callees `133.223`, con cadenas `23.264`, con vcalls `46.683`. Salida en `~/bb-work/ds3pc/export-propio/`.

**Emparejamiento DS3 PC ↔ DS3 PS4** (`gxmap.py --mode cross`, 9 s): `4.435` pares (alta `2.092`, media `347`, baja `1.996`), `205` vtables. Holdout: media `24`/`0` y `26`/`1`; baja `41`/`3` (93,2 %) y `30`/`2` (93,8 %); sin recuperar `350` y `359` de `418`. **Métodos de GX de DS3 PC que llegan a BB** (PC → PS4 → BB): `44` de `1.810` (GXSR `33`, GXSG `10`, GXFFX `1`, GXBS `0`). Cuello de botella: el emparejamiento entre compiladores (solo `205` de ~10.000 vtables).

Pendiente: pruebas de `peexport.py` en `tools/pc/` (validado solo contra `d3d11.dll`).

**Vtables por su forma (`gxmap.py`, paso 0).** Cada ranura se resume en «virtual pura» o en cuántas vtables comparten su destino (1, 2-3, 4-9, 10-29, 30+, que refleja la herencia); entre MSVC e Itanium los dos destructores de Itanium cuentan como uno (el 85 % de las vtables ya emparejadas tiene exactamente una ranura más en PS4). Una firma única en los dos lados empareja las vtables, con un voto (sus ranuras salen como pares «baja» si la similitud llega a 0,35). El manejador de virtuales puras sin nombre (PE de `peexport.py`) se reconoce por ser, con mucho, el destino más repetido. Prueba previa: coincide con 38 de 39 vtables ya emparejadas por votos.

| Mapa | Antes | Con forma | Holdout (media · baja) |
|---|---|---|---|
| DS3 PC ↔ DS3 PS4 | `4.435` pares, `205` vtables | `5.643` pares, `390` vtables (`215` por forma) | `24/0`, `25/1` · `44/3` (93,6 %), `36/2` (94,7 %) |
| DS3 PS4 ↔ BB | `30.102` pares, `1.243` vtables | `32.183` pares, `1.551` vtables (`497` por forma) | `202/1`, `183/4` · `96/5` (95,0 %), `95/2` (97,9 %) |

Mapas nuevos en `~/bb-work/map/pc-ps4/` y `~/bb-work/map/ps4-bb/` (los anteriores, con sufijo `-sin-forma`). Métodos de GX de DS3 PC con pareja en DS3 PS4: `89` → `137`; hasta BB: `44` → `57` (GXSR `40`, GXSG `10`, GXFFX `7`). **GXBS sigue en 0:** solo 4 de sus 158 vtables se emparejan con DS3 PS4 y ninguna llega a BB. Lectura: GXBS es la capa que habla con la API gráfica; su código es distinto por fuerza en PC (D3D11) y PS4 (Gnm), y muchas de sus vtables son pequeñas (firmas repetidas). Para GXBS hace falta emparejar por interfaz (las llamadas virtuales que le hacen las capas de arriba ya emparejadas), no por el código.

### 2026-12-06 — La costura es `CoreGraphics2`, no GXBS: backend de BB emparejado con DS3 PC

**La premisa anterior era falsa.** GXBS no habla con la API gráfica ni se la llama por vtable para eso. Debajo está `CoreGraphics2` (espacio `DLCG2`), y sus clases solo tienen el destructor virtual: GX la llama con llamadas directas. Versiones (cadenas de los ejecutables): BB `CoreGraphics2 v1.7.18` y `GraphicsFramework v0.147.3`; DS3 PS4 `v1.13.10` y `v1.34.32`; DS3 PC `v1.13.10` y `v1.34.33`. En PS4 la implementación está en `CoreGraphics2\Source\Detail\gnm\`. From portó DS3 cambiando esa implementación por la de D3D11.

**Arreglo de `peexport.py`.** Entre funciones, DS3 PC lleva bytes basura que desalineaban el desensamblado lineal. Ahora `objdump` lee un ELF temporal con un símbolo por función. Funciones: `187.702` → `220.461`; callees `348.031` → `362.675`; 2 min. Los saltos de cola virtuales van en la columna nueva `vjumps`. Prueba: `tools/pc/selftest.py`. Exportación anterior: `~/bb-work/ds3pc/export-propio-sin-sincronia/`.

**`gxmap.py`.** La regla de orden queda solo para `same`. En `cross`, con 8 semillas de holdout, la precisión de «baja» era `90,3 %` con ella y `95,4 %` sin ella, a cambio de 79 pares. Opción nueva `--seeds`.

| Mapa | Pares | Holdout, 8 semillas (media · baja) |
|---|---|---|
| DS3 PC ↔ DS3 PS4 | `6.829` (antes `5.643`) | `151/6` (96,2 %) · `268/13` (95,4 %) |
| DS3 PC ↔ BB, directo, con semillas | `10.574` | `533/17` (96,9 %) · `495/14` (97,2 %) |

El camino directo rinde más que pasar por DS3 PS4, donde el compilador fundió más funciones.

**`cg2map.py`: tabla de órdenes.** `CoreGraphics2` graba listas de órdenes: un byte de código más los argumentos, en bloques de `0x610` bytes. Una tabla de punteros da la función que reproduce cada orden: DS3 PC `0x3a3a0e8` (RVA), BB `0x52b9fb8` (vaddr), 36 entradas en los dos y en el mismo orden. Cada una llama a un método del contexto. De `93` métodos (contexto, dispositivo y cadena de presentación), `89` tienen pareja en BB: `36` por la tabla, `14` leídos en el código y `39` por el orden de las funciones (17 de ellos con el nombre en una cadena de PC). Resultado en `docs/engine-map.md`; los leídos y los de orden, en `tools/rosetta/cg2_methods.tsv`.

Validación: sembrando la mitad de los métodos (6 repartos), las funciones nuevas de arriba aciertan `33` de `35` usos de la mitad oculta con confianza media y `44` de `59` con baja; control barajado, `2`–`13 %`. Sin semillas: `10` de `13` frente a `3,6 %`. Las semillas apenas hacen crecer el mapa (`10.428` → `10.574`) y los métodos virtuales de GXBS siguen sin pareja: ya no hacen falta, porque GX se queda como está y se sustituye lo de debajo.

**Los métodos vacíos de BB reciben sus argumentos.** `VSSetShader`, `PSSetShader`, `RSSetState`, `IASetPrimitiveTopology`, `OMSetBlendState` y `OMSetRenderTargets` son un `ret` (o guardan un byte): el estado se guarda en una copia dentro del contexto y se aplica al dibujar. Aun así, el argumento `rdx` está preparado en `372` de `373` sitios de llamada. **Corrección (fase 5):** eso no basta para engancharlos; muchos métodos están incrustados en quien los llama, y el estado se lee del contexto al dibujar.

**Quién usa Gnm sin pasar por `CoreGraphics2`** (por zonas de dirección y cadenas vecinas; `102` funciones de `CoreGraphics2` llaman a Gnm):

| Grupo | Funciones | Nota |
|---|---|---|
| YEBIS y una capa D3D11 sobre Gnm (`ID3D11Device`, `IDXGIFactory1`…, `0x11d0000`–`0x11fffff`, `0x2a30000`–`0x2a4ffff`) | ~225 | YEBIS de BB ya habla D3D11 a través de esa capa |
| Scaleform (`HAL::…`, `0x330000`, `0x3a0000`, `0x24b0000`–`0x24cffff`) | ~41 | Su HAL de PS4 |
| Utilidades de shaders (`0x109d000`–`0x10affff`) | 28 | Lectura de binarios de shader |
| GX y juego | 9 | `0x1f5c1b0`, `0x1f60860`, `0x1f62640`, `0x1f644e0` (cómputo asíncrono), `0x21a2270`, `0x21a2320` (dispatch), `0x21d2dd0`, `0x21d5f80` (LUT del desenfoque), `0x2250690` (predicación) |

Sin resolver: `ExecuteCommandList`, `FinishCommandList` y `Flush` (candidatas en BB: `0x216a7d0`, `0x216a980`, `0x216aca0`), `ResizeBuffers`, y la creación del dispositivo y de la cadena de presentación.

### 2026-12-06 — Fase 3: el eboot de BB corre en Windows. Puerta cruzada

Binarios: ELF de BB `941f887a…`, `libc.prx` `9190c68ea3e1f5ce…`, `libSceFios2.prx` `8d52cf49b87b8127…` (sha256 del ELF reconstruido). PC: Ryzen 5 9600X, 32 GB, Windows `10.0.26300`.

**Cómo funciona.** `tools/host/pack.py` pasa cada módulo a `.bbm`. `bbnative.exe` (`host/`) los coloca en `0x800000000` (la base de Ghidra), aplica relocalizaciones, une los imports y salta a la entrada. `libc` y `Fios2` son los del propio juego: cubren `256` imports. No hay traducción de código: se cambian `17.127` instrucciones, todas `mov rax, fs:[0]` → `mov rax, gs:[ranura TLS]`, del mismo tamaño (9 bytes).

| Puerta | Resultado |
|---|---|
| Llega a `sceVideoOutOpen` sin fallo | `40` de `40` ejecuciones |
| Misma secuencia de llamadas | Hilo principal: `28.334` llamadas (repeticiones seguidas cuentan una), idénticas en las 40. `GXRenderThread` y los `EzWorkPool`, también |
| Hilos que varían | Los de sonido (FMOD, `MOMainThread`): siguen un reloj y el corte les cae en sitios distintos |

Se repite con `host/gate3.sh 40`.

**Más allá de la puerta:** 12 de 12 ejecuciones acaban en el mismo punto. El juego registra 3 búferes de `1920x1080`, carga `gxshader.shaderbnd.dcx`, texturas y menús, arranca Havok, llega a 40 hilos, manda su primer fotograma y `GXRenderThread` espera el aviso de que se ha mostrado (`eboot+0x26d6f2b`).

**Lo que hubo que aprender:**

- El juego guarda punteros en 40 bits (su cerrojo, `eboot+0x2036900`, mete ahí el identificador de hilo). Hilos, pilas y objetos del sistema van por debajo de 1 TB (`low.cpp`).
- Con el ASLR de alta entropía, Windows pone a veces sus pilas en las zonas del juego (2 de 10 arranques fallaban). El `.exe` se enlaza sin él y reserva sus zonas lo primero.
- La cola de trabajos (`eboot+0x208bf20`) no vuelve a comprobar tras esperar: un despertar de más la rompe. Las condiciones despiertan exactamente a un hilo por aviso.
- Memoria directa que pide: unos `4,5 GB`, sin direcciones fijas.

**Por comprobar en la consola:** tamaño total de la memoria directa (puesto a `4.800 MB`).

**Compilador:** llvm-mingw `20261202` desde WSL, en lugar de CMake + clang-cl. No hay que instalar nada en Windows.

### 2026-12-06 — Fase 4: dentro de la partida a 30 fps, sin dibujar. Puerta cruzada

Binario: ELF de BB `941f887a…`.

**Andamio de GPU (`host/src/gpu.cpp`).** Recorre los paquetes PM4 y ejecuta solo lo que el motor usa para saber por dónde va la GPU: marcas de fin (`EVENT_WRITE_EOP`, `EVENT_WRITE_EOS`, `RELEASE_MEM`), `WAIT_REG_MEM`, `WRITE_DATA`, `DMA_DATA` y el resultado de las consultas de visibilidad. Un hilo por cola. No dibuja, y la fase 5 lo quita. La salida de vídeo marca `59,94 Hz`.

**Recorrido comprobado** (pulsaciones con `--input`, segundos desde el arranque):

| Momento | Qué hace el juego |
|---|---|
| 3,4 s | Logos de Sony, Japan Studio y From |
| 17 s | Pantalla de título |
| Primera X | Crea la partida `SPRJ0005` (11 archivos) |
| Partida nueva | Salta el vídeo, creador de personaje, pide el nombre, guarda |
| Carga | `m24_01_00_00` en unos 7,5 s; luego, 30 fps dentro del mapa |
| Siguiente arranque | Avisa de que no se salió bien (se cortó el proceso); tras X, «Continuar» carga la partida |

Para partida nueva desde cero: `--input 22:cross,24:cross,26:cross,28:cross,34:up,35.5:cross,37:up,38.5:cross,42:cross,45:up,46.5:cross,48:left,49.5:cross`. Para continuar: `5:cross,24:cross,27:cross,30:cross,33:cross`.

**Visor de pasos (`steps.cpp`).** El motor guarda cada proceso como una máquina de pasos (`FD4StepTemplate`). El juego rellena al arrancar 87 tablas de `{función, ajuste, nombre L"Clase::STEP_X"}`; el objeto lleva su vtable en `+0`, la tabla en `+8` o `+0x10`, el paso actual en `+0x58` y el siguiente en `+0x5c`. El volcado de `--seconds` dice en qué paso está cada uno.

**Pruebas:** `host/run.sh --selftest`, 30 comprobaciones de `libkernel` llamadas como las llama el juego. La puerta 3 sigue dando la misma secuencia (10 de 10).

**Fuera de esta fase:** AT9 (`sceAjmInstanceCreate` da error: sin sonido), vídeos (`sceAvPlayerInit` devuelve nulo: se saltan), mando real y ventana.

**Puerta (30 min sin fallos ni crecimiento de memoria):**

| Prueba | Duración | Fotogramas por segundo | En uso, 2 min → final | Reservada por el proceso |
|---|---|---|---|---|
| Título | 31 min, 0 fallos | 30,0 | `1.273` → `1.273 MB` | `5.139 MB`, fija |
| Dentro de la partida (`host/gate4.sh 31`) | 32 min, 0 fallos | media `30,00`, mínimo `29,9` | `2.750` → `2.764 MB`; los últimos 8 min, quieta | `5.147 MB`, fija |

Los `14 MB` son páginas de la memoria ya reservada que el juego toca por primera vez: la reservada no cambia. A los 146 s el juego guarda solo. El personaje no se movió en la prueba; jugar de verdad durante horas es la prueba de la fase 7.

### 2026-12-06 — Fase 5: del arranque a la escena inicial, en D3D11

Binario: ELF de BB `941f887a…`; direcciones como RVA del eboot.

**Estado del contexto.** `GuestState` está en contexto + `0xB730` y se lee en cada dibujo:

| Desplazamiento | Campo |
|---|---|
| `0x000` / `0x008` | Layout / topología |
| `0x010` / `0x018` / `0x01C` | Búfer de índices / formato / desplazamiento |
| `0x020` / `0x120` / `0x1A0` | Vértices[32] / pasos / desplazamientos |
| `0x240` / `0x248` / `0x3C8` | Rasterizador / viewports[16] / scissors[16] |
| `0x4D0` / `0x4D8` / `0x568` / `0x584` | Mezcla / profundidad / factor / referencia de stencil |
| `0x4E0` / `0x520` / `0x2368` | Destinos[8] / profundidad / UAV de cómputo[8] |
| `0x598` | Etapas vs, hs, ds, gs, ps, cs: `0x4F8` bytes cada una (16 muestreadores, 128 texturas, 14 constantes, shader) |

Los objetos de estado de PS4 llevan dentro la descripción original. Un recurso guarda su dirección en `+0x20`, asignada después de crearlo. Funciones internas enganchadas, porque el método está incrustado: limpiar color `0x26B4EF0`, limpiar profundidad `0x26B5F50`, preparar dispatch `0x26CBE50` y dispatch de Gnm `0x1074C50`.

**Shaders.** Todo se compila antes de jugar (`tools/shaders/all.sh`). La clave de cada uno son los bytes 12..24 de su último pie `OrbShdr`.

| Grupo | De dónde | Compilan |
|---|---|---|
| Escena (`.shaderbnd`) | Traducidos de GCN a HLSL | `3.832` de `4.376`; faltan 529 de LS/HS/DS/ES/GS y 15 sueltos |
| YEBIS | DS3 PC: en `2.521` de `2.551` las constantes están en el mismo sitio (control barajado: `833`) | `2.521` |
| YEBIS, los 30 que cambiaron | Traducidos de BB, con las entradas de DS3 | `30` de `30` |
| Scaleform | Traducidos de BB (101 de vértices y 199 de píxeles, en el eboot) | `300` de `300` |

Scaleform usa los de BB y no los de DS3 PC: las constantes llegan ya colocadas para los binarios de BB, y traducirlos no exige emparejar nada.

**YEBIS.** La capa D3D11 del eboot tiene las tablas de `ID3D11Device` (`0x5308810`) e `ID3D11DeviceContext1` (`0x530a380`). Las ranuras 45, 46 y 47 del dispositivo son extensiones: envuelven una textura 2D, una 3D y un destino de Gnm. El motor le entrega la escena con un dibujo directo a Gnm dentro de `0x21d5f80`; sin reproducirlo, la pantalla sale blanca.

**Scaleform.** Su HAL son las funciones `0x33d5f0`–`0x33e6f0`; el contexto de Gnm está en HAL + `0x2ca30`. Se apuntan 16 funciones de Gnm, solo si el contexto es el suyo, y se dibuja en sus 3 funciones de dibujo. Las imágenes son texturas del motor; las letras, una textura propia de 1024×1024 que se sube cuando cambia.

**Medido** (Ryzen 5 9600X, 110 s continuando la partida): `1.640` dibujos por fotograma en la escena inicial, de 5 a 12 saltados; Scaleform, hasta `21` por fotograma, ninguno perdido; D3D11 sin errores de dispositivo. Capturas en `~/bb-work/host/out/keep/`.

### 2026-12-07 — Fase 5: geometría, teselación, partículas y el Sueño del Cazador

Binario: ELF de BB `941f887a…`; direcciones como RVA del eboot.

**Traductor.** Shaders de escena: `4.372` de `4.376`.

- **ES/GS:** ES compila como `vs_5_0`; el GS lleva dentro su programa de copia. Anillos en la tabla global / 4: 2 escribe ES, 3 lee GS, 4 escribe GS, 8 lee la copia, 9 factores de teselación. 51 GS que pintan las 6 caras de un cubo van con una instancia por tira, por el límite de 1.024 números.
- **LS/HS/DS:** como si cada grupo tuviera un solo parche. Las direcciones de la memoria local se resuelven al traducir. 28 HS son de triángulos PN y 11 de cuadrados. Con un HS puesto, la topología es una lista de parches con los puntos que declara su cabecera (`+0x58`).
- **Recorte:** `PA_CL_VS_OUT_CNTL` está en `0x54` (VS y DS) o en `+0x20` de la copia del GS. 1.057 VS y 174 DS exportaban distancias de recorte que se perdían; ahora son `SV_ClipDistance0`.
- **Contadores de UAV:** `append` es `IncrementCounter()` y `consume`, `DecrementCounter() + 1`. Valores iniciales en contexto + `0x1FD0`, solo si el bit `36 + i` de contexto + `0x1FB8` está puesto. `CopyStructureCount` es `0x2168BE0`; `DispatchIndirect` entra por `0x21A2320`.

**Medido.** Continuando la partida: `0` dibujos saltados. De la clínica al Sueño, 341 s seguidos, entre `28,8` y `29,8` fps en el Sueño.

**La caída de la GPU (sin resolver, rodeada).** Se probó a subir solo los trozos de vértices que lee cada dibujo, por si la cabeza que falta era un búfer sin subir. Resultado: la cabeza no salió, faltaban la capa, la niebla y las llamas, y la GPU se caía al cargar la partida en casi todos los arranques (`887a0006`, suceso 153 de `nvlddmkm`).

| Prueba | Caídas |
|---|---|
| Con la subida antigua (4 MB enteros en cada `Map`) | `0` de 5 |
| Sin el dibujo de la esfera de distorsión (VS `02030c00b513dd65`, PS `00060c0093b05001`, 2.160 vértices) | `0` de 4 |
| Esa esfera sin shader de píxel, sin sus texturas o sin destinos (5 pruebas) | `3` de 3 en cada una |
| Sin cómputo, indirectos, geometría ni teselación | `4` de 4 |

Los vértices y las ranuras de ese dibujo son correctos. Se sospecha de una carrera que la subida antigua tapa por ser lenta, sin demostrar. Se ha vuelto a la subida antigua: los 2 arranques posteriores, sin caídas.

**Arreglos que se quedan**, ninguno de ellos la causa: un cerrojo para el contexto inmediato, que al cargar también usa `main`; YEBIS y Scaleform solo se cierran desde el hilo que presenta; lo que el juego sustituye se suelta 8 fotogramas después (las listas no: retenerlas subía la memoria a `13,2 GB`); texturas y contadores nuevos a 0; copias recortadas a la textura.

### 2026-12-07 — Memoria dinámica, 30 fps, sonido y mando

Binario: BB 1.09, `941f887a…5ae7`. Direcciones como vaddr del ELF.

**Memoria dinámica.** Un búfer dinámico no está en su dirección fija (`+0x20`): cada contexto guarda la suya en una tabla (contexto + `0xB6F8`). `0x26D0D30` pide sitio nuevo y `0x26D0FF0` lo busca al dibujar. Al cerrar la lista, `0x26D1090` copia lo escrito a la dirección fija. Consecuencias:

- La subida por trozos de la entrada anterior leía de `+0x20`: datos equivocados. Por eso faltaban la capa, la niebla y las llamas.
- `0x1449190` (vértices de un modelo, posición y normal) y `0x21D921D` (un cuadrado) piden sitio sin pasar por `Map`. Ahora se engancha `0x26D0D30`, que lo cubre todo.
- `0x26DB1B0` reparte un búfer grande en trozos. Ahora ese búfer es dinámico en D3D11, con `DISCARD` y `NO_OVERWRITE` cuando lo hace el juego, como DS3 en PC.

| Medida en el Sueño | Antes | Ahora |
|---|---|---|
| Velocidad | `23` fps | `30` fps |
| Memoria en uso | `5,5 GB` | `3,4 GB` |
| Trozos por fotograma | búfer entero | unos `80`, `50` KB |
| Escritos después de subirlos | — | `0` |

**La caída de la GPU vuelve al ir rápido**, con `UpdateSubresource` (1 de 2 arranques) y con búferes dinámicos (1 de 1): no depende de cómo se suban los datos. Sin el dibujo de la esfera de distorsión (PS `00060c0093b05001`), `0` de 5. Se omite ese dibujo.

**Lecturas de la GPU.** `0xE49180`, `0xE49830` y `0x21BBAF0` (color medio de un mapa de entorno) leen texturas de vuelta. En el Sueño no se usan; si pasa, sale «el juego lee de la GPU» en el registro.

**Sonido.** Códec AT9 de FMOD: `0xD18C40` a `0xD1A330`. Indicadores de AJM: versión en los bits 0-2; 11, datos del códec; 12, varias tramas; 13, reinicio; 14, inicio; 45, recorte; 47, cuenta. Al terminar un sonido la cuenta de muestras tiene que volver a 0: así lo detecta FMOD. Los lotes que no son de la mezcla leen de la pila de quien llama, que no espera: se ejecutan en el momento.

Medido en 65 s: `0` errores, `0` cortes, `0,6 %` de un núcleo.

**Otros:** textura BC1 de 2×2, que D3D11 rechaza, pasada a 4×4 repitiendo píxeles; cursor oculto con `--play`.

### 2026-12-07 — Clínica y patio de Yharnam; la caída de la GPU ya se reproduce

Binario: BB 1.09, `941f887a…5ae7`. Direcciones como vaddr del ELF.

**Recorrido** (copia de la partida): Sueño → lápida → clínica → bestia → escalera → patio de Yharnam, con muertes, recargas y vuelta al Sueño por la lámpara. `30` fps, `0` dibujos saltados, sin lecturas de la GPU. La verja del patio no se ha cruzado.

**Bordes de colores y escaleras: son del juego.** YEBIS aplica aberración cromática (`ps_MadT1_S3`) y después va el antialias del motor, `DLAA` (PS `01050c00a9ac1fda`): umbral `0,1`, lambda `2,44`, epsilon `0,25`, filtro lineal, desplazamientos correctos y lista ejecutada tras YEBIS. Los píxeles con luminancia menor de `0,1` no se suavizan. Falta compararlo con una captura de PS4.

**Soltar lo que el juego destruye** (`--free-destroyed`, apagado). Se engancha la ranura 0 de la vtable (destructor) de búferes, texturas y vistas. Por muerte, la memoria sube `60` a `220` MB en vez de unos `220`. Memoria de la gráfica (`QueryVideoMemoryInfo`): `1.732` MB en el Sueño y `1.789` en la clínica, de `11.229`. Con la opción puesta, el viaje del Sueño a la clínica cuelga la GPU (`887a0006`):

| Prueba del viaje | Caídas |
|---|---|
| Ejecutable instalado, sin soltar nada | `0` de 2 |
| Soltar a los 8 fotogramas | `2` de 2 |
| Quitar el objeto pero no soltarlo nunca | `1` de 1 |
| Quitarlo y soltarlo a los 60 fotogramas | `1` de 1 |
| Lo mismo, con el filtro de argumentos indirectos | `1` de 2 |
| Lo mismo, y un despacho al poner a 0 cada contador nuevo | `1` de 1 |
| Código actual, sin soltar nada y con el filtro | `0` de 1 |

Con `--gpu-marks`, la última marca cumplida y la primera pendiente son dos `CopyStructureCount` de partículas de GPU. No hay HS sin DS ni al revés. La esfera de distorsión va sin teselación (topología 4); dibujarla sigue colgando la GPU al cargar, también con el filtro (1 de 1).

**Fallo medido, sea o no la causa:** el CS `01030c009de754a9` prepara el despacho de cada grupo de partículas a partir de una cuenta, y esa cuenta llega con basura: `302` despachos en los primeros 40 s, todos de `0x200000` grupos (el tope de 65.536 vueltas del bucle traducido × 32 hilos). `arguments()` los deja ahora en 0 y los cuenta en el registro («argumentos indirectos con basura»). **Descartado:** que el 0 inicial de los contadores no llegue por no haber un despacho entre enlazar y soltar la vista; con él salen los mismos `304`. La cuenta no se corrige sola: más o menos un despacho malo por fotograma, desde que carga la partida. Por hacer: leer los 12 bytes de la cuenta en la CPU y ver por qué está mal la cuenta que deja `CopyStructureCount` tras `01070c009268a74c` (valor inicial de los contadores, `DecrementCounter` por debajo de 0).

### 2026-12-07 — Cuentas de partículas con basura: dos fallos de shaders

Binario: BB 1.09, `941f887a…5ae7`.

**1. El traductor perdía el cuerpo de los simuladores.** El compilador de PS4 escribe un salto largo como `cbranch_execnz +5; branch LEJOS; nop×4`. `run()` lo pasaba a `cbranch_execz LEJOS`, pero dejaba el `branch`, que se saltaba todo. Afectaba a 4 CS (`010b0c0021a5f242`, `010b0c0060fea72d`, `000a0c00306c3997`, `000a0c007317b954`), con `3.632` a `4.622` instrucciones perdidas cada uno. Ahora `lost()` compara lo emitido con lo alcanzable en el programa original y rechaza el shader si falta algo.

**2. `d3dcompiler_47` quitaba la salida de un bucle.** En `ex = ex & s106; if (ex == 0) break;` daba la condición por imposible y solo quedaba el tope de 65.536 vueltas. Eran 5 bucles en 4 CS (`01030c009de754a9`, `01030c005ae7f081`, `01040c00c053bf6b`, `01040c009e3c2b1f`; el último corre en el Sueño). De ahí los `0x200000` grupos (65.536 × 32), con cualquier cuenta. Normalizar `ex` al empezar cada vuelta lo evita. `bbfxc` rechaza los DXBC con un bucle que solo salga por el tope.

También: `RWByteAddressBuffer` (tipo 19, sin índice). Shaders de escena: `4.374` de `4.376`.

| Medido con `--counts` | Antes | Ahora |
|---|---|---|
| Despachos con basura (carga y Sueño) | `601` en 60 s | `0` |
| Grupos que pide una cuenta de 30 | `2.097.152` | `1` |
| Partículas tras simular 30 | `0` | `30` |

**Los cuelgues de la GPU no venían de ahí**, los tres con los shaders nuevos:

| Prueba | Caídas |
|---|---|
| Cargar la partida con `--draw-omitted` | `1` de 1 |
| Viajar a la clínica con `--free-destroyed` | `1` de 1 |
| Viajar a la clínica en modo normal (antes, con los shaders antiguos, `0` de 3) | `1` de 1 |

El último se cuelga al aceptar el viaje, aún en el Sueño. Tres «viajes» anteriores de ese día con `ab.sh` no cuentan: las capturas muestran que no llegó a la lápida.

### 2026-12-07 — La caída de la GPU: causa encontrada con DS3 y un validador propio

Binarios: BB 1.09 `941f887a…5ae7`; DS3 PC `ef5e07c5…498c`.

**Shaders de DS3 PC.** `tools/pc/ds3data.py` los saca de `Data1.bdt`. Son DXBC con los nombres de las variables. Coinciden por nombre:

| Paquete | BB y DS3 PC | DS3 PS4 y DS3 PC |
|---|---|---|
| `gxffxshader` (los 62 CS incluidos) | `271` de 301 | `327` de 327 |
| `gxflvershader` | `5.828` | `7.774` |
| `gxposteffect` | `119` de 119 | `127` |
| `gxrenderershader` | `71` de 111 | `96` de 96 |
| `gxdecal`, `gxgui`, `gxshader` | todos los de BB | todos |

**Tipo de búfer equivocado.** Comparando declaraciones en 455 pares: From lee las cuentas de partículas (`rUavCounter`, `rUpdateUavCounter`…) como `Buffer<uint3>` y nosotros como búfer estructurado, con una vista de formato 42. En D3D11 no está definido qué pasa. Ahora el tipo 0 de la reflexión es `Buffer<uint4>`. Con esto compilan `337` de 337 shaders del eboot.

**Validador (`--check`).** Hace lo que la capa de depuración de D3D11, que no está en este Windows. Con `--warp --no-draw` va a 30 fps sin tocar la gráfica. Control: con los shaders antiguos detecta el tipo equivocado en 3 CS.

**La causa.** Con la esfera incluida salía: dibujo sin VS, sin vista y sin topología. `begin()` usaba una sola marca de «estado puesto» para dibujo y cómputo. Si tras empezar una lista (o tras `arguments()`) lo primero era un despacho, se ponía solo el cómputo y se daba todo por puesto; el dibujo siguiente mandaba solo las diferencias sobre un contexto vacío. Al revés, el CS `00080c0023af09a5` corría sin `b0` ni `b5`. Explica que la esfera cayera sin PS, sin texturas y sin destinos, y que quitar ese dibujo lo evitara.

**Arreglo:** `valid` y `generation` por separado para dibujo y cómputo. Tras un despacho se vuelven a poner vértices e índices, y las texturas de HS, DS y GS, que D3D11 suelta si el cómputo escribe en ellos.

| Con WARP, `--draw-omitted` y `--free-destroyed` | Antes | Ahora |
|---|---|---|
| Avisos de estado que falta | `5` | `0` |
| Carga, Sueño y viaje a la clínica | — | completo, con imagen correcta |

Queda un aviso legal: el PS `01050c0068764ced` no tiene muestreador en `s2`, y D3D11 usa el de por defecto. **Sin probar aún en la NVIDIA.**

**Visto en internet, solo como referencia:** un fork de shadPS4 perdía la gráfica NVIDIA (Xid 69) tras la intro por búferes de vértices no válidos (rilwal/shadPS4-launcher, PR 16), y shadPS4 trata `ds_append` con `mbcnt` como aquí (PR 3184).

### 2026-12-07 — Confirmado en la NVIDIA: ya no se cuelga

Carga de la partida y viaje a la clínica, con la esfera de distorsión dibujada y soltando lo que el juego destruye: `0` caídas en 4 arranques, a `30` fps, `0` dibujos saltados. Antes, con cualquiera de las dos cosas, caía casi siempre. Se quita la omisión de la esfera, y soltar lo destruido queda activo por defecto (`--keep-destroyed` lo apaga). Instalado para jugar; lo anterior, en `~/bb-work/respaldo/pak-1206`.

### 2026-12-07 — El traductor, examinado con DS3

`tools/shaders/ds3test.sh`: traduce los GCN de DS3 PS4 con `hlsl.py`, los ejecuta en WARP junto al DXBC de From del mismo shader, con las mismas constantes, texturas y vértices (tres rondas de valores), y compara las salidas (1 % de margen). Para leer DS3 se añaden `sad_u32` y `mad_u64_u32`, que BB no usa.

| | Pares | Iguales | Distintos |
|---|---|---|---|
| Comparados (VS, PS, CS) | `2.049` | `1.993` | `56` |
| Sin comparar (DS, GS, texturas 3D de escritura, `VT_aForceParam`) | `186` | | |

Fallos del traductor que salieron:

| Fallo | En BB |
|---|---|
| Cara trasera: el juego compara el registro con cero y se le daba `1.0` o `-1.0`. Las caras traseras no giraban la normal | `1.057` PS |
| Tamaño del búfer leído en el descriptor (palabra 2): valía 0 y la escritura no se hacía nunca. Afecta a `InitSort`, `SparkInitSort`, `BitonicSort` y `WanderingVision` | `19` CS y `5` del eboot |
| `pos.w` al revés (`1/w`) | `1` PS de depuración |
| Carga de constantes que pisa su propia posición | `0` (94 en DS3) |

Leer otra parte de un descriptor como dato da ahora error de traducción en vez de cero.

Los 56 distintos: 17 VS que en PS4 van a HS o GS, o a búfer, y no se pueden comparar así; 10 partículas suaves (`0/0` con ceros en la prueba); 18 de agua y `GXRend_CopyShadowMapDepth`, sin explicar; el resto, cambios de From entre PS4 y PC, `log` de negativos, umbrales del FXAA HQ y el descarte con `exec = 0` al final, que el compilador de BB no genera.

En la NVIDIA, con los shaders nuevos: 3 cargas y 3 viajes a la clínica, `0` caídas, `30` fps. En el Sueño aparece bruma que antes no se veía. Instalado; lo anterior, en `~/bb-work/respaldo/pak-1207`.

### 2026-12-07 — Pilares lejanos del Sueño: las consultas de visibilidad decían «nada»

Direcciones de BB 1.09 (`941f887a…5ae7`). El motor dibuja la caja de cada grupo de objetos (14 vértices, `0x802285e10`) dentro de una consulta de píxeles (Begin `0x2169ec0`, End `0x216a070`, GetData `0x216a2f0`). `0x802287920` compara la cuenta con un umbral de `10` (`0x80513ad50`): por debajo, el grupo no se dibuja. En DS3 PC hay clases con esos nombres: `GXSgVisibilityTestSceneImpl` y `GXVisibilityQueryHandle`.

`gpu.cpp` escribía el mismo valor al empezar y al acabar: `0` píxeles siempre. Ahora la cuenta crece en cada marca, y todo sale visible. Misma vuelta de cámara en el Sueño, antes y después: los pilares y la verja del fondo desaparecían en un tramo y ahora están en todo el giro. Cargas y viaje a la clínica: `0` caídas, `30` fps, `0` dibujos saltados; hasta `1.475` dibujos por fotograma en la clínica.

Coste: también se dibuja lo que está tapado. No se ha encontrado otro uso de la cuenta (brillos, por ejemplo). Instalado; el ejecutable anterior, en `~/bb-work/respaldo/exe-1207`.

### 2026-12-07 — Partida nueva, del título al Sueño

Sin datos de guardado, con lo instalado (`bbtest.exe` igual a `bbnative.exe`, carpeta `modules`) y el mando de prueba. Título → brillo y controles → creador → escena de la transfusión → clínica → bestia → muerte → escena de llegada → Sueño, con control. `441` s, `0` caídas, `0` dibujos saltados, `30` fps salvo en dos cargas (`24,9` al arrancar y `29,3` al entrar en la clínica).

- El vídeo de introducción (`sceAvPlayerInit`, al pasar de controles al creador) no se ve: se salta, como ya se sabía.
- El zoom del creador (L2/R2) no respondió con `pad.sh`, que manda el botón pero no el valor analógico del gatillo. Sin probar con mando real.
- Sin destellos en las capturas.

Capturas y registro: `~/bb-work/respaldo/newgame-1207`. Partida resultante: `~/bb-work/host/user-new`.

### 2026-12-07 — El proyecto pasa a un repo

Repo privado `bmvargas-751/the-hunters-dream`, en `~/projects/ports/the-hunters-dream` (antes, `ports/bloodborne`, sin git). Lo pendiente pasa a issues; `STATUS.md` se reparte en `STATUS.md`, `TOOLS.md` y `FINDINGS.md`. Los guiones de prueba, antes en `~/bb-work/host/test-scripts`, quedan en `host/test`. Compilado desde la ruta nueva y `host/test/trip.sh --warp --no-draw`: `0` caídas, `0` dibujos saltados, `29,9` fps.

### 2026-12-07 — Flujo de trabajo: comparador, partida nueva sin manos, freno y candados (#19)

**Cámara para las pruebas.** Con `--live`, el host lee `cbSceneParam` de BB (864 bytes): plano lejano en `0`, pantalla en `16` e inversa de vista en `720`. La del jugador es la única con el plano lejano en `3000`; las demás son sombras y sondas de luz. La posición va a `out-test/camera.txt`, y `walk.py` camina por puntos con ella y se corrige.

**Partida nueva sin manos** (`host/test/newgame.sh`), dos pasadas en la NVIDIA, del título al Sueño, pasando por el creador, las dos escenas, la clínica y la muerte con la bestia:

| Pasada | Juego | Caídas | Dibujos saltados | Por debajo de 29 fps | Capturas negras |
|---|---|---|---|---|---|
| 1 | `321` s | `0` | `0` | el arranque (`24,4`) | `0` de 11 |
| 2 | `321` s | `0` | `0` | el arranque (`24,5`) | `0` de 11 |

Hasta `1.638` dibujos por fotograma. Pilares y verja en los cuatro giros del Sueño. A mano, el mismo camino había llevado `441` s. Capturas y registros: `~/bb-work/respaldo/newgame-19`.

**Validador y viaje corto.** `trip.sh --check --warp --no-draw`: `0` caídas, `894` archivos de la clínica, `29,5` fps y ningún aviso aparte del de `s2`. `trip.sh` en la NVIDIA: `0` caídas, `894`, `29,9` fps.

**Freno.** Probado sin abrir el juego: una caída bloquea; tres caídas en un día bloquean aunque haya `ok`; «887a» dentro de una fecha no cuenta; `887a0005` de D3D sí. La alarma que lo había puesto era de ese tipo, por una fecha del registro.

**Candados.** El de Claude Code (`tools/hooks/selftest.py`): `16` órdenes que deben pararse y `16` que deben pasar, todas bien. Los de git, en una copia del repo: paran una captura, un binario, pseudocódigo, un commit en `main` y un push a `main`; dejan pasar texto en una rama y el push a una rama.

**Comparador.** `compare.py shader 01050c0068764ced`: es `gxposteffect/colorgrading.ppo`, `examen: igual`. En DS3 PC, From declara `s2` como `SS_ClampPoint` y lo usa para leer la imagen; aquí queda el muestreador por defecto de D3D11, que es lineal. Pasa a #20, y mientras tanto `trip.sh` excluye ese aviso.

Arreglos en las pruebas:

- `trip.sh`: la pulsación extra del título caía encima de la de `--input` a los `41` s y el juego veía una sola. El menú de cargar se quedaba esperando y el viaje se hacía durante la carga (`0` archivos de la clínica). Ahora espera a que pasen las programadas y solo pulsa si la partida no ha cargado.
- `newgame.sh`: `menu()` leía la última línea de Scaleform, que a veces no es la de los dibujos («textura propia»), y no sacaba ningún número.

### 2026-12-07 — Vídeos: la introducción se ve, se oye y se salta (#1)

Direcciones de BB 1.09 (`941f887a…5ae7`), DS3 PS4 (`74e0d5f3…7318`) y DS3 PC (`ef5e07c5…498c`).

**Con DS3.** BB y DS3 PS4 llevan el mismo reproductor de PS4 (tabla de 16 ranuras en `0x8052e3800`; abrir `0x8028fddc0` = DS3 PS4 `0x800454930`, confianza alta) e importan las mismas `16` funciones de `libSceAvPlayer`. DS3 PC lo cambia por Bink (`MVMoviePlayerImplBink`, 18 ranuras) y dibuja con CG2 (`MVBinkGraphics`). El de PS4 también crea con CG2 sus texturas, luma `R8` y croma `R8G8` (`0x8028ff6a0`), y su destino `B8G8R8A8`, pero copia cada fotograma con DMA de Gnm (`0x8028fe7c0`), que no llega a D3D11. Por eso no hace falta cambiar el reproductor como hizo From: basta con `libSceAvPlayer` y subir el fotograma por el contexto de CG2.

**Lo hecho.** `host/src/movie.cpp`: `libSceAvPlayer` sobre Media Foundation, con un hilo de decodificación por vídeo, `16` fotogramas NV12 por delante (fuera de la memoria del juego) y reloj desde `Start`. `cg2.cpp` engancha `0x28FE7C0` y sube luma y croma con `UpdateSubresource`. Los `.mp4` son H.264 High 1080p y AAC LC 5.1 a 48 kHz; la introducción dura `40,7` s y trae 8 audios, uno por idioma.

Lo que salió por el camino:

| Fallo | Causa medida | Arreglo |
|---|---|---|
| El juego cerraba el vídeo a los 15 ms | `sceAudioOutOpen` rechazaba bloques de `1024` muestras sin decirlo (`QUEUE / 2` = 512) | Cada puerto puede tener pendiente el doble de su bloque; los rechazos quedan en el registro |
| Sonaba el idioma que no era | Media Foundation da los audios de `sprj_opening` al revés que el archivo (MF 0 = el último … MF 7 = el primero; cada uno igual a su pareja, correlación `1,0000`) | Se invierte el orden de los audios; el juego pide el segundo (idioma 1, inglés) y suena `a:1` |
| Al saltar, el último subtítulo se quedaba en el creador | Tras `Stop`, el juego pide el tiempo una vez más, y se le daba uno dentro del subtítulo | Parado, el tiempo es `0` |

El sonido va en estéreo: con más canales, el juego abre un puerto de 8 (`0x802822790`) y el bloque no cuadra. El 5.1 se mezcla con centro y traseros a `0,707`.

**En la NVIDIA**, con lo instalado:

| Prueba | Resultado |
|---|---|
| `newgame.sh --wav`, 3 veces | La introducción acaba en `40.702`, `40.710` y `40.718` ms y sigue al creador y al Sueño; `0` caídas, `0` dibujos saltados, `0` capturas negras |
| Sonido grabado contra `a:1`, por tramos de 5 s | Correlación `0,86`–`1,00` en toda la introducción, desfase constante: sin cortes ni deriva |
| `SKIP=1 STOP=contract newgame.sh`, 3 veces | `options` la salta (a los `12,8` s) y sigue al creador, sin subtítulo |
| `trip.sh --check --warp --no-draw` | `0` caídas, `0` avisos, `29,6` fps |

Sin probar: `sprj_advertise` y los dos `sprj_staffroll`, que tienen un solo audio; la sincronía exacta entre imagen y sonido; si el orden de Media Foundation cambia con otra versión de Windows. Instalado; lo anterior, en `~/bb-work/respaldo/install-20261207-152443`. Capturas y sonido: `~/bb-work/respaldo/videos-1`.

### 2026-12-07 — Los 4.376 shaders de escena, traducidos (#2)

Direcciones de BB 1.09 (`941f887a…5ae7`).

**Los 10 eran 2.** El registro dice ahora la etapa y la clave de cada shader sin traducir (una vez por clave). En `trip.sh` salían solo 2 claves con un total de `10`: son los 2 de geometría con salida a búfer, creados una vez por nombre. `GXFlver_*_DeepSnow_SO*` tiene 6 nombres y `GXFlver_SOPos_SO*` tiene 4. El juego los crea al cargar los shaders, con la creación normal, y en los 11 registros guardados (también la partida del usuario) nunca llama a `Dev_CreateGeometryShaderWithStreamOutput`, `Ctx_SOSetTargets` ni `Ctx_DrawAuto`.

**Con DS3.** `GXFlver_SOPos_SO` está en las tres versiones. En DS3 PC es un GS de puntos que saca `SV_Position` y `NORMAL`, creado con la llamada de D3D11, un búfer y sin flujo que se dibuje (`0xffffffff`). BB hace la misma llamada (`0x8021a5a70`, a `0x802167140`). `DeepSnow_SO` solo está en BB. En PS4, lo que va al búfer lo escribe el programa de copia de la geometría (`tstore_format` sobre la tabla `SO`), y eso dice dónde va cada dato.

**Lo hecho.**
- `hlsl.py`: en la copia, cada escritura a la tabla `SO` es una salida propia, con su sitio en la semántica (`SOA3` = búfer 0, palabra 3), y `mbcnt` vale `0`, porque hay un vértice por invocación. El índice de escritura y el límite de vértices sobran: los pone D3D11.
- `host/src/stream_out.h`: la declaración de D3D11 sale de esas salidas; la del juego nombra las de su HLSL y aquí no sirve.
- `cg2.cpp`: engancha `Dev_CreateGeometryShaderWithStreamOutput` con esa declaración y los pasos del juego.

| Prueba | Resultado |
|---|---|
| WARP: los 2 GS del paquete con la declaración de `stream_out.h`, 3 puntos | `SOPos_SO`: `e0.xyz` y `e1.xyz` por vértice (paso 24); `DeepSnow_SO`: `e0.x` (paso 4); lo mismo que escribe el GCN |
| `hlsl.py` con los shaders de escena | `4.376` de `4.376` traducidos |
| `ds3test.sh` | `1.993` iguales, `56` distintos, `186` sin comparar; en DS3 PS4, un GS más traducido (`7`), que `bbdiff` no compara |
| `trip.sh --check --warp --no-draw` y `trip.sh` en la NVIDIA | `todo bien`, `0 shaders sin traducir`, `0` caídas, `30,1` fps |

Enlazar los búferes y dibujar con lo escrito, cuando se llegue a un mapa que lo use: #22.

### 2026-12-07 — Color grading: los muestreadores que nombra From (#20)

Direcciones de BB 1.09 (`941f887a…5ae7`).

**Lo medido.**
- **DS3 PC.** Los muestreadores no tienen ranura fija: `SS_ClampPoint` va en `s7` en 175 shaders y en `s2` en 23. Cada shader los nombra.
- **BB.** El contenedor guarda los nombres en la reflexión: un registro de 16 bytes por muestreador, con la ranura en `+8` y el nombre en `+12`. Están en 308 de los 4.376.
- **El volcado de un fotograma** (`--dump-at`, WARP). En los dibujos de escena, el motor enlaza su juego de siempre: `s2` = punto con recorte, `s3` = lineal con recorte. En el color grading enlaza punto con recorte en `s0` y lineal en `s3`, y deja `s2` vacío. El código que lo hace (`0x8021d5f80`) toma los dos de su tabla global (`+0x2D0` y `+0x2D8`) y nunca toca la ranura 2. El fallo es del juego, también en PS4.
- **Sin medir:** qué recibe la PS4 en una ranura vacía.

**Lo hecho.**
- `cg2.cpp`: al crear un shader, lee de la reflexión qué muestreador declara en cada ranura. Si al dibujar el juego deja vacía una ranura con nombre conocido (`SS_ClampPoint`, `SS_ClampLinear`), pone el del motor con ese nombre, sacado de su tabla global.
- `trip.sh`: ya no excluye el aviso.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw`, sin la excepción | `todo bien`, `0` avisos del validador |
| `trip.sh` en la NVIDIA, ejecutable de antes (2 veces) y nuevo, mismos paquetes | `todo bien` las tres; el Sueño se ve igual |
| Color medio de las 6 viñetas de `walk.png` | entre dos pasadas del mismo ejecutable, hasta `6` puntos de 255; la nueva queda en ese margen, a `1`–`2` de una de las 12:51 |

Aquí origen, destino y vista miden `1920x1080`, y cada píxel se lee en el centro de su texel. Por eso punto y lineal dan lo mismo, y la imagen no cambia. El arreglo quita el aviso y pone lo que pide el shader.

### 2026-12-07 — Consultas de visibilidad con D3D11 (#4)

Direcciones de BB 1.09 (`941f887a…5ae7`).

**Lo medido.**
- **DS3 PC.** `CGDevice::CreateQuery` (`0x141926110`), `CGDeviceContext::Begin` (`0x141921960`), `End` (`0x1419219d0`) y `GetData` (`0x141921a10`) son envoltorios de D3D11. GetData pasa `DONOTFLUSH` si su último argumento es `0`, y da `0` con `S_OK` y `10` con `S_FALSE`.
- **BB.** Las mismas cuatro (`0x21674f0`, `0x2169ec0`, `0x216a070`, `0x216a2f0`) escriben PM4 y leen la memoria de la GPU. Mismos códigos de vuelta. Clase `1` = píxeles: 8 parejas (principio, fin) de `u64`, con el bit 63 al estar escritas. La cuenta es la suma de `fin − principio`.
- **El motor espera.** Cada consulta tiene estado (`+0x18`): `1` pedida, `3` en vuelo, `4` con resultado. Mientras está en `3` pregunta en cada fotograma sin cambiar lo que decidió (`0x800e2f190`, `0x802285e10`, `0x802288da0`). Con `10` píxeles o menos esconde el grupo y vuelve a pedir (`0x802287920`).

**Lo hecho.** `cg2.cpp` crea una `D3D11_QUERY_OCCLUSION` para cada consulta de clase `1`. Hace Begin y End en el contexto del motor, y GetData en el inmediato. Si un dibujo de dentro no llega a D3D11, con `--no-draw` por ejemplo, o si la respuesta tarda más de `8` fotogramas, se queda la cuenta de `gpu.cpp`, que dice «visible». Las otras clases no cambian. En el registro, una línea nueva: `visibilidad: … respuestas por fotograma, … tapadas, … tardías`.

| Prueba | Antes | Ahora |
|---|---|---|
| `trip.sh --check --warp --no-draw` | — | `todo bien`, `0` respuestas: todas por `gpu.cpp` |
| `trip.sh --check --warp`, dibujando | — | `0` avisos del validador y de la capa, `0` errores de GetData. A `1` fps no llega a la clínica |
| `trip.sh` en la NVIDIA, dibujos por fotograma en el Sueño | `754`–`795` | `723`–`778`; `9,8` respuestas, `8,2` tapadas |
| Ídem, en la clínica | `1.475` | `1.400`; `28,6` respuestas, `25,3` tapadas |
| Vuelta de cámara en el Sueño, 8 capturas, los dos ejecutables | `732`–`790` | `723`–`779`; pilares y verja en las 8, igual que antes |
| `newgame.sh` | hasta `1.676` | hasta `1.654`; `361` s, `0` caídas, `0` saltados, `0` tardías, sin capturas negras |

`0` caídas en todas, y `30` fps, el tope, igual que antes. La bajada es de un `3` a un `5` %: en estos sitios el motor solo pregunta por `10` a `30` grupos por fotograma. Instalado. Registros y capturas: `~/bb-work/respaldo/occlusion-1207`.

### 2026-12-08 — Las 9 funciones que usan Gnm directamente (#5)

Direcciones de BB 1.09 (`941f887a…5ae7`).

**Lo leído.** Ninguna dibuja algo que se pierda en D3D11. La tabla de la fase 2 las daba como «cómputo asíncrono» a las 4 primeras: son los menús.

| Función | Qué es | En D3D11 |
|---|---|---|
| `0x1f60860` | Menús: crea el HAL de Scaleform (`+0x940`, `0x2cd60` bytes) y su contexto de Gnmx (`+0xc08`, 2 × 4 MB) | `scaleform.cpp` |
| `0x1f5c1b0`, `0x1f62640`, `0x1f644e0` | Menús: fotograma, principio y fin; el fin envía su contexto (`0x109bc90`) | `scaleform.cpp`; el envío, `gpu.cpp` |
| `0x21a2270`, `0x21a2320` | Dispatch y DispatchIndirect de GX, con la preparación de CG2 incrustada | `cg2.cpp` |
| `0x21d2dd0` | YEBIS: `IPfxContext::Instantiate`, sus 2 contextos de Gnmx y sus texturas | `yebis.cpp` y los métodos de CG2 |
| `0x21d5f80` | YEBIS: 3 dispatch de las LUT, la entrega de la escena y el envío de su contexto | `cg2.cpp` y `yebis.cpp`; el envío, `gpu.cpp` |
| `0x2250690` | Grupo de mallas; con consulta, modo `3` (Begin/End) o `4` (predicación, `SetPredication` incrustado) | los dibujos, `cg2.cpp`; la predicación, sin hacer |

Con DS3: solo `0x21d2dd0` y `0x21d5f80` tienen pareja en DS3 PS4 (`0x802150c90`, `0x802150bb0`). La pareja de `0x2250690` en DS3 PS4 (`0x8021d9130`) no tiene la predicación; DS3 PC hace `CGDeviceContext::SetPredication` (`0x141921a70`) con el de D3D11.

**Lo hecho.** Una línea nueva en el registro, `Gnm directo por fotograma`, cuenta las 9 y la predicación de Gnm (`0x1077570`, `0x1077600`), y cuántos grupos de `0x2250690` traen consulta. `scaleform.cpp` avisa si los menús dibujan con otro HAL u otro contexto.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien`. Menús `1` por fotograma, dispatch `0,3`–`4`, indirectos `0,8`–`3,5`, filtro de YEBIS `1`, grupos `6`–`101` |
| `trip.sh` en la NVIDIA | `todo bien`, `30` fps, `0` saltados; `1.399` dibujos por fotograma en la clínica (#4: `1.400`) |
| `newgame.sh` | `361` s, `0` caídas, `0` saltados, sin capturas negras; hasta `1.659` dibujos por fotograma (#4: `1.654`) |
| Predicación, en las tres | `0` llamadas a `0x1077570`; `0` grupos con consulta en los 36 tramos de la partida nueva |
| Aviso de HAL de los menús | ninguno |

No hay nada que sustituir. El patio no se ha medido (hay que pasar la bestia), pero está en el mismo mapa que la clínica, `m24_01`. La predicación queda en el #24, para cuando aparezca. Los dos envíos de contexto, anotados en el #6. Registros: `~/bb-work/respaldo/gnm-direct-1208`.

### 2026-12-08 — Qué usa todavía el juego de `gpu.cpp` (#6, inventario)

Direcciones de BB 1.09 (`941f887a…5ae7`). Opción nueva, `--gpu-sources`: cuenta lo que `gpu.cpp` hace de verdad y desde dónde se llama a cada función de Gnm que escribe esos paquetes (`out/gpu-sources.txt`). Medido en `trip.sh --warp --no-draw`, `todo bien`; cifras por fotograma en la clínica.

| Hecho por `gpu.cpp` | Por fotograma | Quién lo lee |
|---|---|---|
| Marcas de fin | `300`–`575` | Leído: la CPU, en `Map` (`0x2169c30` espera en un bucle), en la cola de liberación de CG2 (`0x26aa5a0` y 3 más, ~`96`), en las vallas de Scaleform (`0x3a17e0`) y de YEBIS, y en `GetData`. ~`154` son de `0x26b09e0`, que la GPU espera ella misma |
| Esperas | `160`; `0` sin cumplir al llegar | Nadie |
| Escrituras | `43`, de la capa D3D11 de YEBIS | Sin lector conocido |
| Cuentas de píxeles | `4`–`34` | `GetData`, como reserva del #4 |
| Copias y rellenos | `10`–`25`, de los dispatch y `CopyStructureCount` | Sin lector conocido |
| Cambio de búfer | `1` | `video_flip` |
| Avisos | `0`: `sceGnmAddEqEvent` no se llama | — |

Los `560` `DMA_DATA` por fotograma de `0x26bc320` van a un registro (`0x3022c`) y ya se saltaban. El patio (#5), medido con una copia de la partida del usuario: `0` grupos con consulta, `0` predicaciones. Registros: `~/bb-work/respaldo/gpu-inventory-1208`.

### 2026-12-08 — Sin `gpu.cpp` (#6)

Direcciones de BB 1.09 (`941f887a…5ae7`). Decidido con el usuario: en lugar de dejar de llamar a los métodos originales, se hacen en el host las tres cosas que el juego usaba de `gpu.cpp` (inventario de arriba). Dejar de generar PM4 pasa al #26.

**Lo hecho.** `gnm.cpp` sustituye a `gpu.cpp`. Los envíos no hacen nada. El cambio de búfer se hace al momento, como en `sceVideoOutSubmitFlip`. Las marcas se escriben al grabarse, desde las 6 funciones de Gnm que las ponen en la lista: fin de tubería `0x10778f0` y `0x10779c0`, `RELEASE_MEM` `0x108b000` y `0x108b0f0`, fin de shaders `0x1078320` y cambio de búfer con marca `0x1078500`. Las colas de cómputo solo apuntan hasta dónde se ha leído. `GetData` contesta «visible» cuando D3D11 no puede, en lugar de leer la cuenta que escribía `gpu.cpp`.

| Prueba | Con `gpu.cpp` | Sin `gpu.cpp` |
|---|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` | `todo bien` |
| Memoria en uso, misma prueba, cada 10 s | `2.102` → `6.406` MB | `2.126` → `6.433` MB: la cola de liberación suelta igual |
| `trip.sh` en la NVIDIA, clínica | `1.399` dibujos por fotograma | `1.400`; visibilidad `28,8` respuestas, `25,5` tapadas, `0` tardías |
| `newgame.sh` | `361` s, hasta `1.659` dibujos | `361` s, hasta `1.651`; `0` caídas, `0` saltados, sin capturas negras; introducción hasta `40.727` ms |

Los tramos por debajo de `29` fps de la partida nueva son los de siempre: al arrancar (`24,4`) y en la introducción (`28,9`). Registros y capturas: `~/bb-work/respaldo/no-gpu-1208`.

### 2026-12-08 — Examen con DS3: el agua y la copia de sombras (#7)

Método: cuando el GCN de PS4 y el DXBC de From parecen hacer lo mismo, se mide por dentro. Se parchea el DXBC de From para que una salida dé un valor intermedio (con su suma de comprobación recalculada) y se compara con el mismo valor de nuestro HLSL. Para separar partes, una copia de `bbdiff` rellena con un valor fijo las texturas que se le digan, en los dos lados.

| Shader | Qué pasaba | Arreglo |
|---|---|---|
| 18 de agua: `water`, `waterinteraction`, `waterbumptri…` en `fwd` y `gbuf` | Con `g_WaterInteractTexture` plana salían iguales. Medido: las dos derivadas normalizadas de la interacción daban el signo contrario. El compilador de PS4 niega la posición con `v_mov_b32` en VOP3 con `neg`, y `hlsl.py` lo copiaba sin el signo | `mov_b32` en VOP3 con `neg` o `abs`: cambiar el bit de signo, como hace el hardware |
| `fxaa3hq` | El mismo fallo. El diario del 2026-12-07 lo achacaba a los umbrales de From | El mismo |
| `gxflver_water_velo_[a]` | Si mueren todos los píxeles, el GCN exporta con `exec = 0`, que en PS4 los descarta; nosotros escribíamos `0`. La máscara de píxeles vivos solo se reconocía antes de la palabra 12, y aquí se guarda en la 12 | También cuenta el `mov_b64 sX, exec` que va justo antes de `wqm_b64 exec, exec` |
| `GXRend_CopyShadowMapDepth` | Nuestra traducción es igual que el DXBC de From pasado a mano, y esa versión también da distinto. Medido: el `1` de From sale de su última instrucción (`mov oDepth, 1`, tras `discard_nz`), que según D3D esos píxeles ya no ejecutan porque salieron antes con `retc_nz`. Al parchearla a `0.25`, cambian los `180` píxeles distintos; al parchear la primera, ninguno | Ninguno: es WARP ejecutando el DXBC de From. BB no tiene este shader |

Examen completo: `2.013` iguales, `36` distintos y `186` sin comparar (antes `1.993`, `56` y `186`). Ningún par empeora. BB, traducido de nuevo: sus `4.695` shaders (escena y eboot) salen idénticos, así que en el juego no cambia nada y no hace falta rehacer los paquetes.

### 2026-12-08 — Examen con DS3: los 186 pares que faltaban (#8)

`bbdiff` compara ya todas las etapas. Lo nuevo:

| Qué | Cómo se compara |
|---|---|
| `tbuffer` (las 48 hierbas) | Los mismos bytes en los dos lados: búfer estructurado en el nuestro, tipado `R32G32B32A32_UINT` en el de From, con el mismo tamaño para que leer fuera dé `0` en ambos |
| Multimuestra (3 PS) | Textura de 4 muestras rellenada por un PS con `SV_SampleIndex` |
| UAV 3D (6 CS) | Textura 64×64×64 a cero; se lee por cortes |
| Recursos o entradas que From no usa | Ruido y una nota, en vez de quedar sin comparar |
| GS (4) | Un VS hecho a medida da a cada vértice lo suyo por nombre; el GS escribe a un búfer de salida y se comparan los vértices y el número de primitivas. Las entradas enteras llevan dos medios flotantes desde la ronda 1: con enteros pequeños `gs_vfx_wanderingvision` no emitía nada en ninguno de los dos lados |
| DS (122) | Un VS y un HS hechos a medida, con factores de teselación `2`, `3` y `4` según la ronda y 4 parches; el DS escribe a un búfer de salida |

Cómo escribe el HS de PS4 lo que lee el DS, medido en los 122 pares: los puntos de control van seguidos, sin huecos, en el orden de `attrs_out` y con `a[0] + 1` componentes cada uno; cada constante de parche ocupa una ranura de 16 bytes, la `a[3]` (los factores de teselación, las `0..3`). Coincide en orden y componentes con las firmas de From en los 122, con `cp_stride` en 99 y con lo que lee el DS en los 23 cuyo HS solo deja pasar los puntos (`cp_stride = 0`). Los 24 `_dpta_` usan el HS de `_dpt_`. `pairs.py` lo pasa a `bbdiff` palabra a palabra.

Arreglos en `hlsl.py`:

| Shader | Qué pasaba | Arreglo |
|---|---|---|
| `gs_vfx_wanderingvision` (también en BB) | `v_cvt_f32_f16` en VOP3 con `omod = 3` (×0,5): se perdía el modificador y la partícula salía el doble de ancha | Las conversiones a coma flotante respetan `omod`, `clamp` y, si la entrada es de 16 bits, `neg` y `abs` |
| `gxoceanwave` (también en BB, `Sea\GXOceanWave.ppo`) | `v_cvt_f32_i32` con `omod` (×2), el mismo fallo | El mismo |
| 3 `gxffxtessellatesoftbumptexture` | Exportan 13 parámetros; los dos últimos van a las semánticas `26` y `27`, y fuera del VS se tiraban desde la `26` | Se tiran desde la `49`. En BB no hay semánticas entre `26` y `48`, y ningún PS lee de la `26` en adelante |
| `rSortCounter` | Paso `4` en vez de `12` | El paso de un búfer de la tabla de texturas sale también de la lista de UAV |

Queda distinto, con nota: `gxffxtessellatelinecoloronly` usa isolíneas, que fija el HS (`param` = VGT_TF_PARAM, bits 0-1 a `0`), y nuestro DS se declara cuadrado. BB no tiene ningún HS de isolíneas (11 cuadrados y 28 triángulos), así que no se arregla. `gxflver_common_aof_cloth_skin` también queda distinto: From cambió el shader para PC (un hueso por `NORMAL.w`; en PS4, 4 huesos o una matriz fija).

Examen completo: `2.198` iguales, `37` distintos y `0` sin comparar (antes `2.013`, `36` y `186`). Los dos distintos nuevos son los de arriba. BB, traducido de nuevo: cambian 2 de sus `4.695` shaders, `GS_VFX_WanderingVision.gpo` y `Sea\GXOceanWave.ppo`; compilan y van en el `shaders.pak` instalado.

### 2026-12-08 — Salida a búfer: quién la usa y los ganchos (#22, sin cerrar)

Direcciones de BB 1.09 (`941f887a…5ae7`) y DS3 PC 1.15.2.0 (`ef5e07c5…498c`).

**Ningún mapa usa los materiales `_SO`.** Medido en los datos del juego:

| Shader | Quién lo pide |
|---|---|
| `GXFlver_SOPos*` | Solo `Ghost_test_SOPos.mtd` y `Ghost_test_SOPos_Cloth.mtd`, de las 304 MTD. Las usan `c9000` y `c9900` (cuerpos con forma de jugador) y `o000650` (el objeto de los mensajes), entre los 14.583 modelos de mapas, personajes, objetos y equipo. Ningún MSB los coloca |
| `GXFlver_*_DeepSnow_SO*` | `0x802212c50` activa la técnica si el nombre de una MTD lleva `_DeepSnow` (o `_Bloody`). Ninguna lo lleva: las de nieve se llaman `*_snow`. Las `_Bloody` (264 objetos y 13 piezas de mapa) pintan con técnicas `_Pnt`, sin salida a búfer |

**Quién crea y dibuja.** `0x800e536d0` crea el GS por material y `0x800e53e00` dibuja; es el único que llama a `Ctx_SOSetTargets`, y siempre desenlaza al acabar. Los llaman dos sitios:
- un nodo de efecto de tipo `10001` (`0x2711`), registrado en `0x800ef8cf0` al arrancar los efectos (creación `0x800f0abc0`, dibujo `0x800f0d450`), en la zona de `GXFfx`, junto a `SampleWanderingVision*`. El tipo aparece en el mismo sitio de 5 efectos comunes: `f000020002`, `f000020050`, `f000020051`, `f000020052` y `f000020102`;
- el receptor de calcomanías (`gxDecalReceiver`): `0x8022640f0` crea y `0x802260670` dibuja.

`Ctx_DrawAuto` solo se llama al reproducir una lista de órdenes (`0x8026ab7a0`).

**Con DS3.** En PC, `CGDeviceContext::SOSetTargets` (`0x141920c30`) pasa búferes y desplazamientos tal cual a D3D11; la pareja del dibujo (`0x140236980`) cuelga de `GXSR::GXDecalReceiver`, y `DrawAuto` (`0x141921550`) también se llama solo desde la reproducción (`0x1419293c0`). En DS3 PS4, `GXFlver_SOPos` lo piden `C[Ghost].mtd` y `S[Ghost].mtd`, que no lleva ningún modelo: el motor las pone en marcha.

**Lo hecho.** `cg2.cpp` engancha `Ctx_SOSetTargets` (guarda los desplazamientos del juego) y `Ctx_DrawAuto`. `ready()` aplica los búferes de salida del estado (`+0x220`) antes que los de vértices; tras perder el estado, sigue escribiendo donde iba (`-1`). La primera vez que el juego use cada una, lo dice el registro.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien`, `0` avisos del validador |
| `trip.sh`, NVIDIA | `todo bien`, `0` caídas, `29,9` fps |

Ninguna de las dos pasa por la salida a búfer. Falta saber qué lanza esos 5 efectos para probarlo en el juego. Sin medir: podrían ser los fantasmas de otros jugadores, que solo salen en línea.

### 2026-12-08 — El nombre del personaje (#10)

Direcciones de BB 1.09 (`941f887a…5ae7`) y DS3 PC 1.15.2.0 (`ef5e07c5…498c`).

**Qué pide el juego.** Una clase de 6 métodos (tabla `0x8052e3ff0`; la misma en DS3 PS4, `0x8047436f8`). `0x802903f80` abre el teclado con texto inicial, título y guía; `0x802903df0` lee el estado y `0x802903e70` cierra. Con resultado `0` copia el texto; con `1` o `2`, el nombre se queda como estaba. En el contrato: hasta `16` letras, tipo `1`, idiomas `0`, opción `0x20`, sin filtro y con el título «Please Enter Name». La primera vez llega vacío; después, con el nombre que haya.

**Con DS3 PC.** El teclado es el de Steam (`SoftwareKeyboard::detail::SoftwareKeyboardManagerImpl`, `0x14191fb70`) y el menú tiene su propio cuadro, `AppMenu::TextInputDialog`. Aquí también va dentro del juego.

**Lo hecho.** `ime.cpp` dibuja el cuadro con Direct2D sobre la imagen, antes de presentarla. El texto inicial sale seleccionado, y si llega vacío, «Cazador». Con el teclado: Intro acepta, Esc cancela y Retroceso borra. Con el mando, ✕ acepta y ○ cancela; mientras el cuadro está abierto, el juego no ve el mando, y el botón con el que se cierra sigue oculto hasta soltarlo. Para las pruebas, `host/pad.sh` lleva un sexto campo de texto que llega a la ventana como teclas (`WM_CHAR`). `pad.txt` se lee ahora en binario: en modo texto, Windows se comía el `\r` de Intro.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien`, `0` caídas |
| `SKIP=1 STOP=contract newgame.sh` | `todo bien`; «Ñandú» aceptado con Intro y escrito en el contrato, con la letra del juego |
| En vivo, en el contrato | ✕ acepta «Pad»; ○ cancela y deja «Pad». Ninguno de los dos llega al menú |
| `trip.sh`, NVIDIA | `todo bien`, `0` caídas, `30,0` fps |
| `newgame.sh` | `todo bien`, `361` s. «Ñandú» en la partida guardada (`userdata0000` y `userdata0010`). Un tramo por debajo de `29` fps, el del arranque (`24,2`) |

Registros y capturas: `~/bb-work/respaldo/ime-1208`.

### 2026-12-08 — Telemetría a CSV (#14)

**Lo hecho.** `telemetry.cpp` va siempre, también jugando; la línea de salud solo sale con `--seconds`. Cada segundo escribe una línea en `out/telemetry.csv`: fotogramas, tiempo medio y peor, memoria en uso y privada, memoria de la gráfica (local y compartida), gemelos vivos por tipo, shaders creados e identificadores. Cada 10 s y al cerrar, `out/telemetry.txt` da la mediana, el 99 %, el 1 % peor y el peor fotograma, y la pendiente de la memoria. La pendiente se mide desde el segundo `300`, o desde la mitad si la sesión dura menos de 10 min; en sesiones cortas no dice nada, porque pesa la carga. El resumen dice cómo acabó la sesión: ventana cerrada, fin de `--seconds`, fallo, error del host o que el juego termina. Si se mata el proceso, queda el resumen de hace menos de 10 s. Los gemelos por tipo se cuentan al crearlos y al soltarlos; la línea de salud los sigue contando con un recorrido de `g_twins` y avisa si no cuadran. `close.sh` cierra primero como quien cierra la ventana, y `trip.sh` comprueba el CSV y el resumen.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien`, `122` líneas. A los `120` s, `6427` MB en uso y `13885` MB privados; la línea de salud da `6426` y `13884`. La cuenta por tipo cuadra |
| `run.sh --seconds 25 --warp` | Resumen «fin de --seconds» |
| `trip.sh`, NVIDIA | `todo bien`, `105` s, «ventana cerrada»; gráfica `2322` MB, como el registro |
| `newgame.sh` | `todo bien`, `361` líneas; mediana `33,3` ms, el 1 % peor `103,4` ms de media |

El 1 % peor deja ver tirones de unos `100` ms que la media de fps ocultaba. Hay dos patrones: uno cada 10 s, justo después de la línea de salud, y uno casi por segundo en la pelea con la bestia. Sin medir la causa: #29. Registros: `~/bb-work/respaldo/telemetry-1208`.

### 2026-12-08 — La memoria que subía con cada muerte: lo que suelta YEBIS (#15)

Direcciones de BB 1.09 (`941f887a…5ae7`).

**Cómo se mide.** `host/test/deaths.sh N` viaja del Sueño a la clínica y deja que la bestia mate al personaje N veces. Tras cada recarga espera 10 s quieto en la lámpara y guarda una línea de la telemetría. Cada carga del mundo se reconoce porque se crea el hilo `«CSChrThread0»`. `--twins` vuelca al cerrar los gemelos vivos, con cuándo nació cada uno y su tabla virtual.

**Qué no volvía a su número.** Con WARP, por muerte: `+803` MB privados, `+2302` búferes, `+1003` texturas y `+1181` vistas. El juego destruía unos `2.900` objetos por muerte y el gancho de la ranura 0 los veía todos. Los que sobraban seguían vivos en el juego, con su tabla virtual intacta, y casi todos eran de YEBIS. YEBIS los crea con su propia capa D3D11, como gemelos «no visibles», y esos no se vigilaban.

**Cómo los suelta YEBIS.** Sus recursos son como COM: ranura 0 `QueryInterface`, 1 `AddRef` y 2 `Release` (búferes `0x802a52480`, texturas `0x802a4ada0`, vistas `0x802a489a0`). `Release` resta la cuenta y, si llega a 0 y el objeto no lleva la marca de `+0xC`, lo borra: por la ranura 12, o la 11 en las vistas. Si la GPU aún lo usa, espera. DS3 PS4 lleva el mismo `Release` (`0x8007af690`). DS3 PC no tiene esa capa: YEBIS llama al `Release` de D3D11 y es D3D11 quien lo suelta.

**Arreglo.** `cg2.cpp` engancha la ranura 2 de cada clase de YEBIS la primera vez que aparece. Si la cuenta llega a 0 y no hay marca, el gemelo se retira como los que destruye el motor: a los 60 fotogramas, y el objeto de D3D11 a los 8 siguientes. YEBIS suelta unos `300` objetos por segundo, y antes no se retiraba ninguno. Las envolturas de texturas del motor hacen `AddRef` sobre el objeto del motor, así que al retirarlas se suelta solo su referencia.

| 10 muertes, de la 2 a la 10 | WARP | NVIDIA |
|---|---|---|
| Memoria privada | `12703` → `12812` MB | `9530` → `9625` MB |
| Memoria de la gráfica | — | `1576` → `1455` MB |
| Búferes, texturas, vistas | `0`, `+3`, `-2` por muerte | `0`, `-5`, `-4` por muerte |
| Identificadores | `507` → `508` | `859` → `860` |

Con WARP, la memoria privada oscila entre `12,5` y `14,5` GB dentro de cada vida. En la NVIDIA sube `95` MB de la muerte 2 a la 4 y luego se queda: `9629` en la 4 y `9625` en la 10. Las vidas terminadas ya no dejan búferes, texturas ni vistas; solo unos `60` formatos por vida, que se guardan como descripción y pesan poco. Los formatos no tienen tabla virtual (su primer campo apunta fuera del binario), así que no se sabe si el juego los destruye.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` |
| `deaths.sh 10`, WARP y NVIDIA | `0` caídas, `0` objetos desconocidos |
| `trip.sh`, NVIDIA | `todo bien`, `29,9` fps |
| `newgame.sh` | `todo bien`; la hoja, igual que antes |

**El «Listo cuando» no se cumple al pie de la letra:** tras 10 muertes la memoria privada queda `95` MB (un 1 %) por encima de la segunda. Registros: `~/bb-work/respaldo/deaths-1208`.

### 2026-12-08 — Los tirones de 100 ms eran las capturas de las pruebas (#29)

Direcciones de BB 1.09 (`941f887a…5ae7`).

**Cómo se mide.** `--hitches` muestrea cada `4` ms, mientras un fotograma va tarde (más de `40` ms), dónde está el hilo que presenta: la función de Windows y las vueltas al juego de su pila. Si el fotograma pasa de `60` ms, escribe una línea `tirón:` en el registro. La telemetría cuenta además, por segundo, los fotogramas de más de `40` ms (`frames_over_40ms`).

**Qué paraba el fotograma.** Con `deaths.sh 2 --hitches` en la NVIDIA hubo `120` tirones. Casi todos eran iguales: unos `65` ms dentro del `Present`, en `NtWriteFile`, `NtCreateFile` y `NtClose`. Era la captura de pantalla de las pruebas. El `Present` leía el búfer trasero de la GPU, esperando a que acabara, y escribía un BMP de `8` MB desde el hilo que presenta. Había dos clases de captura:

- una cada `300` fotogramas: los tirones de cada `10` s, que coinciden segundo a segundo con ellas y no con la línea de salud;
- una por cada orden de `pad.sh`: `walk.py` y `step.sh` las piden varias veces por segundo, y por eso parecía que la pelea con la bestia daba un tirón casi cada segundo.

Jugando (`--play`) no hay ninguna de las dos. Esos tirones nunca llegaron a la partida del usuario; solo enturbiaban las medidas.

**Arreglo.** El `Present` solo copia a una textura de lectura. Un `Present` siguiente la lee cuando la GPU ya ha acabado (`DO_NOT_WAIT`), y otro hilo escribe el archivo con otro nombre y lo renombra. Así `pad.sh` ve `live.bmp` entero, y `camera.txt` se escribe antes.

| NVIDIA | Antes | Ahora |
|---|---|---|
| `deaths.sh 2`, tirones de más de `60` ms | `120` | `16`, todos cerca de una carga |
| `deaths.sh 2`, el 99 % por debajo de | ~`100` ms | `38,8` ms |
| `newgame.sh`, el 99 % por debajo de | `100` ms | `36,6` ms |
| `newgame.sh`, pelea con la bestia (segundos `200`–`297`) | casi un fotograma de `100` ms por segundo | `9` de `2939` pasan de `40` ms (`0,31` %); el peor, `63` ms |

Los tirones que quedan están en las cargas (viaje, muerte o partida) y en los segundos de después. El hilo que presenta espera al juego en `NtWaitForAlertByThreadId`, llamado desde `0x802083ecd`.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` |
| `trip.sh`, NVIDIA | `todo bien`; el 99 % por debajo de `39,2` ms |
| `newgame.sh` | `todo bien`; la hoja, igual que antes |
| `deaths.sh 2 --hitches` | `0` caídas; `walk.py` llega con las capturas asíncronas |

Registros: `~/bb-work/respaldo/hitches-1208`.

### 2026-12-08 — De dónde salen los MB de las primeras muertes (#32), sin cerrar

Todo en la NVIDIA. Columnas nuevas en la telemetría:

- `guest_mb`: memoria directa y flexible que el juego tiene mapeada.
- `heaps_mb`: lo comprometido en los montones de Windows del proceso (CRT, D3D11 y controlador).

`IDLE=s` en `deaths.sh` añade un tramo quieto al final, con una línea por minuto. `--census` escribe cada `60` s la memoria del host por tamaños.

**Lo medido**

| Prueba | Memoria privada | Montones | Juego |
|---|---|---|---|
| `deaths.sh 20`, de la muerte 2 a la 20 | `9886` → `9998` MB (`+6,2` por muerte) | `2136` → `2195` | `4911` siempre |
| 2 muertes y quieto (asentada) | `9465` | `1997` | `4911` |
| 10 muertes y quieto (asentada) | `9537` | `2036` | `4911` |

- **Del juego, nada.** La memoria que mapea no cambia. Todo lo que sube es del host.
- **No crece con el tiempo, sino con las cargas.** Quieto en la clínica, a los pocos minutos bajan `~350` MB privados, `~130` de los montones y `~680` de la gráfica, y luego la memoria se queda plana. Lo que se mide `10` s tras cada recarga lleva todavía restos de la carga.
- **Asentada, 10 muertes dejan `+72` MB privados y `+39` MB en los montones más que 2.** En la última tanda es un escalón entre la muerte 2 y la 4, plano hasta la 10. En la de 20 muertes subía despacio todo el rato. Hay mucho ruido entre tandas.

**Descartado**

| Sospecha | Medida |
|---|---|
| Recursos de D3D11 | cuentas y memoria de la gráfica estables |
| Formatos de D3D11 del host (`layout_for`) | `161` en total, unos `3` por muerte |
| Objetos de `d3d11.dll` en los montones (tabla `d3d11.dll+0x1d2c48`) | estables en unos `45.600` |
| Audio | `32` decodificadores siempre |
| Archivos abiertos | se cierran todos |
| Avisos del registro | ninguno se repite con texto nuevo |

**Lo que sí crece:** en los montones, bloques de unos `800` bytes sin tabla virtual (`+5.300`, `+4,3` MB en 2 muertes) y bloques grandes de `512` KB a `1` MB. Fuera de los montones crecen zonas privadas de `128` KB a `1` MB, de dueño desconocido. Falta saber quién reserva esa memoria. Registros: `~/bb-work/respaldo/memory-1208`.

### 2026-12-08 — Tirones al cargar y justo después (#34)

Todo en la NVIDIA, BB 1.09 (`941f887a…5ae7`).

**Herramientas.** Con `--hitches`, el host ahora:

- mide el tiempo dentro de cada gancho y de algunos trozos: crear búferes, destejer y el método original del juego;
- captura cada fotograma lento con su brillo medio;
- guarda una miniatura por segundo en `out/timeline`.

`host/test/timeline.py` junta las miniaturas en hojas con la hora, con los tirones y las cargas marcados. Con ellas se ve la prueba entera y se separa la ficha de carga del juego sin adivinar.

**Lo que se ve en las hojas.** El juego sigue dibujando el mundo detrás de la ficha de carga: más de `1.000` dibujos en fotogramas que solo enseñan la ficha. La ficha dura `4`–`8` s tras un viaje y unos `13` s tras una muerte.

Los tirones de `65`–`97` ms que salían `3`–`13` s después de cada carga caían todos en la ficha. Venían de crear las mallas al primer dibujo, con un solo candado para todos los búferes: `113` ms creando y `93` esperando entre todos los hilos en un fotograma.

Crearlas al crearlas el juego, como DS3 PC (`CGDevice::CreateBuffer`, `0x1419254f0`, `ef5e07c5…498c`), los quita, pero cuesta unos `700` MB de la gráfica y otros tantos de memoria del proceso. Como no se ven, no compensa: se deshizo.

**Lo arreglado**

| Tirón | Causa medida | Arreglo |
|---|---|---|
| `74` ms jugando en el Sueño, `22` s después de entrar | `release_retired()` borraba de golpe, a los `600` fotogramas, los gemelos del mapa anterior: `40` ms dentro del `Present` | Como mucho `1.000` por fotograma, fuera del candado |
| Los de crear búferes al primer dibujo (en la ficha) | Un solo candado para todos | Un candado por búfer, repartidos en `64`; la espera pasa de `93` a `19` ms |
| Uno por segundo, de `130`–`167` ms (error del #32, en `main` sin instalar) | `HeapSummary` en la telemetría bloquea los montones | Solo con `--census` |

**Cifras**, con el código final:

| Prueba | Fotogramas de más de `60` ms pasados los `10` s | Dónde |
|---|---|---|
| `deaths.sh 2 --hitches` | `5` | `2` al empezar una carga y `3` sobre la ficha |
| `newgame.sh --hitches` | `14` | `5` en la ficha o al empezar una carga, `8` en negro o en un fundido y `1` con «YOU DIED» apagándose justo antes de cargar; ninguno jugando |

Quedan tres en fundidos: `87` s (negro antes del contrato, `159` ms, mientras el juego carga las piezas del personaje), `297` s y `336` s (`60,1` ms). En una partida nueva anterior salieron tres sueltos de `62`–`65` ms con muchos dibujos: el cuadro del nombre, la escena de la transfusión y una puerta de la clínica. Ninguno venía de una carga.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` |
| `trip.sh`, NVIDIA | `todo bien`; `30,1` por segundo, el 99 % por debajo de `39,4` ms |
| `newgame.sh` | `todo bien`; el 99 % por debajo de `37,0` ms |
| `deaths.sh 2` | `0` caídas; memoria como antes (`gpu_mb` `1578`) |

Un viaje con `--hitches` salió a `27,8` por segundo y no se repitió. La gráfica tenía un `30`–`40` % de uso de otro programa.

`--monitor N` abre la ventana en otro monitor. Las pruebas en vivo usan el `2`.

Registros y hojas: `~/bb-work/respaldo/hitches34-1208`.

### 2026-12-08 — Lo que cuesta el PM4 (#26)

NVIDIA, BB 1.09 (`941f887a…5ae7`), en `trip.sh`, con dos herramientas nuevas:

- `--profile`: cada `10` ms, dónde está cada hilo del juego que no espera.
- `host/test/profile.py`: agrupa las muestras por función del juego y por módulo.

`--hitches` también saca cada `10` s lo que se lleva cada gancho por fotograma.

| Medida | Hilos que dibujan (`GXWorker`, `GXRenderThread`) | `main` |
|---|---|---|
| Muestras en funciones que escriben PM4 (columna `pm4` de `functions.tsv`) | `10` de `2.408` (`0,4` %) | `5` de `9.041` (`0,1` %) |
| Todo el código de CoreGraphics2 para Gnm (`0x802690000`–`0x8026e0000`) | `3,8` % | `0,3` % |
| Métodos originales enganchados («·método original de CG2»), en la clínica | `1,0`–`1,5` ms por fotograma entre todos | `0,2`–`0,3` ms |

El PM4 no pesa: no merece el riesgo de dejar de llamar a los métodos originales. En los hilos que dibujan pesa otra cosa:

| Dónde | Muestras |
|---|---|
| El juego | `30,4` % |
| `ntdll`, casi todo candados SRW (adquirir, soltar, girar antes de dormir) | `29,1` % |
| El host | `13,3` % |
| `d3d11.dll` | `13,1` % |
| El controlador | `6,9` % |

Lo de los candados va al #36. Las muestras de `main` son en su mayoría el limitador de fotogramas, que gira con `gettimeofday`.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` |
| `trip.sh --profile` | `todo bien`; `30,0` por segundo, el 99 % por debajo de `39,2` ms |

Perfil: `~/bb-work/respaldo/profile26-1208`.

### 2026-12-08 — Los candados de los hilos que dibujan (#36)

El perfil ahora deshace la pila con la información de desenrollado de Windows (`RtlVirtualUnwind`): cada muestra de `ntdll`, D3D11 o el controlador se apunta a la función del host que la pidió (`profile.py --host --in ntdll.dll`). El `29` % de `ntdll` del #26 era el candado de los gemelos: `twin()` y su búsqueda se llevaban el `79` % de esas muestras. El `std::shared_mutex` de libc++ es un mutex con dos variables de condición: cada lectura lo toma en exclusiva un momento.

| Cambio | Por qué |
|---|---|
| Los cinco `std::shared_mutex` del host, a `SharedLock` (sobre `SRWLOCK`) | Leer ya no estorba a los demás lectores |
| `put()` crea el gemelo y suelta la lista vieja de D3D11 fuera del candado exclusivo | Cada `FinishCommandList` pasa por ahí |
| `texture_at()` busca solo entre las texturas del motor, con el candado compartido | Recorría en exclusiva los `92.000` gemelos, no las `1.800` texturas: `63` ms en el menú del título |
| El vídeo elige sus pistas sin el candado del reproductor | Media Foundation tarda `69`–`83` ms en crear los decodificadores; el juego esperaba ese candado en `movie_draw` (`50`–`60` ms) |

Hilos que dibujan, en `trip.sh --profile` (`106` s):

| Estado | Muestras ocupadas | En `ntdll` |
|---|---|---|
| Antes | `2.435` | `32,6` % |
| Con `SharedLock` | `1.985` | `18,7` % |
| Con los tres cambios de `cg2.cpp` | `1.727` | `16,6` % |

Host por fotograma en la clínica, jugando: `1,7`–`1,8` ms de `main` y `8,9`–`9,7` de los demás antes; `1,3`–`1,4` y `7,2`–`7,6` después.

Tres `newgame.sh --hitches` seguidas con todo: ningún fotograma de más de `60` ms jugando ni en menús. Antes de los dos últimos cambios, también tres: el menú del título (`63` ms, una vez) y el arranque del vídeo (`63`–`75` ms, en las tres). Los fotogramas sueltos del #34 (el cuadro del nombre, la transfusión y la puerta de la clínica) no salen en ninguna de las seis. El 99 % de los fotogramas, por debajo de `36,4`–`36,7` ms.

Quedan de más de `60` ms los fundidos (#38) y las fichas de carga:

| Segundo | Qué hay | ms |
|---|---|---|
| `18` | El logo apagándose; `main`, `11`–`13` ms en `CreateTexture2D` | `60`–`65` |
| `46` | El menú de opciones apagándose: el juego abre el vídeo. Abrir el archivo (`MFCreateSourceReaderFromURL`) cuesta `18,3` ms en `sceAvPlayerAddSource`; arrancar Media Foundation, `0,6` | `63`–`65` |
| `87` | El fundido de entrada del creador: `33` ms en `ExecuteCommandLists` | `123`–`141` |
| `135`, `210`, `301` | Negro y «YOU DIED» apagándose | `62`–`104` |

DS3 PC (`ef5e07c5…498c`): `CGDeviceContext::UpdateSubresource` (`0x141920300`) llama a D3D11 con el recurso que guarda en el propio objeto, sin buscarlo ni tomar candados. En BB (`941f887a…5ae7`) es `0x802168a20`; el host tiene que buscar su gemelo en cada llamada.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` |
| `trip.sh` | `todo bien`; `30,0` por segundo |
| `newgame.sh --hitches` ×3 | `todo bien` las tres |

Registros y hojas: `~/bb-work/respaldo/hitches36-1208`.

### 2026-12-08 — Los tirones de los fundidos (#38)

`--profile` ahora apunta también, en cada fotograma de más de `60` ms, todos los hilos del proceso, también los que esperan y los del controlador (`profile.py --slow --at S`). En la entrada al creador no trabajaba nadie: todo eran esperas.

| Tramo del fundido de entrada al creador | ms | Qué es |
|---|---|---|
| `zero_new()`: poner a cero `64` texturas nuevas de `784×784` subiendo ceros (unos `200` MB) | `49` | Del host. También `45` ms al acabar el logo |
| `sceAvPlayerClose` esperaba a que acabara el hilo que decodifica | `26`–`31` | Del host |
| El juego espera a que su hilo de audio del vídeo termine de sonar lo que tiene en cola | `41`–`66` | Del juego: igual en DS3 PS4 (`0x800456e60`, `74e0d5f3…7318`; en BB 1.09 `941f887a…5ae7`, `0x8029002d0`) |
| Crear las texturas del creador (`CreateTexture2D` de D3D11) | `8`–`10` | De D3D11 |

| Cambio | Por qué |
|---|---|
| Lo nuevo que puede ser destino de dibujo se pone a cero en la GPU (`ClearRenderTargetView`) | No sube nada |
| `sceAvPlayerClose` no espera al hilo: el último de los dos (el juego o el hilo) borra el reproductor | El juego cierra en el hilo principal |

Arrancar Media Foundation antes no sirve: cuesta `0,6` ms. Lo que tarda al empezar el vídeo es abrir el archivo (`18,3` ms).

Tres `newgame.sh --hitches`:

| Tirón | Antes (#36) | Ahora |
|---|---|---|
| Fin del logo (`18` s) | `60`–`65` ms, en dos de tres | ninguno |
| Empieza el vídeo (`46` s) | `63`–`65` ms | `62`–`64` ms |
| Fundido de entrada al creador (`87` s) | `123`–`141` ms | `89`–`96` ms |
| Principio de la primera carga (`98` s) | `101`–`130` ms | ninguno |
| Primera escena tras el creador (`135` s): `main` crea las texturas y búferes de YEBIS (`9`–`29` ms) | `104` ms | `98`–`129` ms |

El de `87` s se deja: es en negro, y lo que queda es la espera del juego al audio del vídeo, que es la misma en la PS4. En una de las tres partidas salió un fotograma de `70` ms jugando en la clínica (`280` s, `1.642` dibujos, `60` ms de host en los hilos que dibujan, ocho veces lo normal): va al #42. Y de paso: el audio del vídeo va unos `57` ms por detrás de su reloj (#41).

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` |
| `trip.sh` | `todo bien` |
| `newgame.sh --hitches` ×3 | `todo bien` las tres; el 99 % por debajo de `36,8`–`37,3` ms |

Registros y hojas: `~/bb-work/respaldo/hitches38-1208`.

### 2026-12-08 — De dónde sale el paso de 1/30 (#18)

Leído sin abrir el juego. El flipper (`SprjFlipper`) elige cada fotograma un modo de volcado. De él salen el intervalo de volcado (`+0x10`) y el tiempo por fotograma (`+0x18`). El modo está en `+0x8` (o `+0xc`) y viene de la clave `Game.FlipMode`.

| | Función | Modos | 60 fps |
|---|---|---|---|
| DS3 PS4 (`74e0d5f3…7318`) | `0x8017fe730` | `0`–`5` y fotogramas variables (`Game.IsVFRMode`) | modos `2` y `5` |
| DS3 PC (`ef5e07c5…498c`) | `0x140eed810` | `0`–`5` y fotogramas variables (`+0x358`) | variable: tiempo = `1.0 / fps` (`+0x354`), con tope en `60.0` |
| BB 1.09 (`941f887a…5ae7`) | `0x802034770` | `0`–`4` | modo `2`: cada vblank y `1/60` |

En BB, el flipper es el singleton de `0x8055404f8` y lo prepara `0x802034520`. Ahí lee `Game.FlipMode` con `4` por defecto para `+0x8` y `3` para `+0xc`, los dos a `1/30`. Al arrancar no abre ningún archivo de configuración: se queda con los valores por defecto. El host simula el vblank a `59,94` Hz y el juego pide volcar en cada refresco (`sceVideoOutSetFlipRate(0)`).

`--flip-mode N` pone ese modo en el flipper en cada Present.

### 2026-12-09 — 60 fps con la misma velocidad de juego (#18)

Con `--flip-mode 2` el juego va a `60,0` fps, pero el personaje recorría `2,4` veces más. El tiempo que reciben las tareas no sale de `+0x18`: `0x802018d20` les pasa un `1/30` fijo (escrito en `0x802018e36`, en `+8` del paquete que recibe `0x8020512a0`). En ese mismo punto, DS3 PC pasa la media de los últimos fotogramas que mide su flipper (`+0x268`: escrito en `0x140eee02c`, leído en `0x140ed8f1e`). BB también los mide (`+0x264`), pero no los usa.

Un gancho en `0x8020512a0` hace lo de DS3 PC solo a 60: la media de los 4 últimos, entre `1/60` y `1/30`. Cada `1800` fotogramas anota en el registro el tiempo de juego frente al real.

| Medida (Sueño, `s18.sh`, dos tandas por velocidad) | A 30 | A 60 |
|---|---|---|
| Tiempo de juego por tiempo real | `60,00` s en `60,73` (con la carga) | `30,01` s en `30,01` |
| Voltereta y 1,5 s | `1,86` | `1,87` |
| Ataque y 2,5 s | `1,20` | `1,20` |
| Cámara: correr 2 s / parar 1 s | `5,89` / `1,37` | `6,60`–`6,68` / `0,76`–`0,83` |
| Menú del juego: abrir, fundido, inventario | igual | igual |
| `newgame.sh --hitches --profile` | — | `todo bien`; esperas fijas tras morir `9,02` y `12,69` s (a 30, `9,10` y `12,92`) |
| `trip.sh` | — | `todo bien`, `59,7`–`60,0` fps |

El personaje recorre lo mismo; la cámara va la mitad de rezagada (#46). Registros: `~/bb-work/respaldo/fps60-0909-*`, `menu60-0909-*` y `ng60-0909`.

### 2026-12-09 — El fotograma suelto jugando en la clínica (#42)

Nueve `newgame.sh --hitches` con el equipo libre, seis con `--profile`. Se juega desde que el personaje despierta (`212` s) hasta que muere ante la bestia (`294`–`305` s); los tirones se han mirado en la tira.

| Partidas | Tirones jugando |
|---|---|
| 1 y 2 | `77,3` ms subiendo la escalera (`5,8` ms de host), `62`–`67` ms en la pelea y `87,0` ms (`101` ms en los hilos que dibujan) |
| 3 a 8 | Ninguno; el máximo jugando, `46` ms |
| Una con la CPU cargada desde WSL de `211` a `282` s | Ninguno |

Lo demás de más de `60` ms cae al despertar (YEBIS crea sus texturas, `61`–`69` ms) y en las fichas de carga. Se cumple el «Listo cuando» (tres seguidas sin tirones jugando, dos veces). Lo de las dos primeras no se sabe de dónde viene; mis consultas en paralelo no lo provocan. Registros: `~/bb-work/respaldo/n42-0909-*`.

### 2026-12-09 — Menú de opciones del host (#44)

Back + Start (o `F1`) abre un menú dibujado con Direct2D encima del juego; mientras está abierto, el juego recibe el mando quieto. Los ajustes van en `settings.ini`. «Salir» y Alt+F4 esperan a que no haya ninguna partida montada (como mucho, `5` s). Probado en el Sueño con `pad.sh`, una opción de cada grupo:

| Opción | Cómo se ha medido | Resultado |
|---|---|---|
| Pantalla (con `--play`) | Registro | Sin bordes, `2560×1440` en el monitor 2; en ventana, `1600×900`; al momento |
| Fotogramas | Registro | De 30 a 60 (`modo 4 y 3; se pone el 2`) y vuelta a los modos del juego |
| Aberración cromática | Franjas de color en los bordes | `17,3` → `3,0` |
| Desenfoque de movimiento | Nitidez girando, captura a mitad del giro (`pad.sh - mid`) | `6,2`–`6,5` con él, `12,8`–`13,1` sin él |
| Filtrado anisótropo | Muestreadores y nitidez del suelo | El mundo pide `4x` (`mag 3 min 3`); con `16x` se crean a `16`, pero en esta vista no se distingue (tres alternancias, dentro del ruido) |
| Salir | Registro y otra partida | `ninguna partida montada`; al volver, los ajustes y la partida cargan |

En la prueba del #18 salió un fallo del filtro de Back y Start: si la suelta llegaba en la misma lectura en que vencían los `100` ms de espera, el toque se perdía. Ahora se mira primero la suelta, y el toque tardío dura `80` ms. Con eso, las mismas secuencias de menú salen iguales a 30 y a 60.

Registros: `~/bb-work/respaldo/menu44-0909-*`.

### 2026-12-09 — El juego a 1440p, con WARP (#45)

`--resolution WxH` (o `resolution = 1440` en `settings.ini`) cambia antes de arrancar el tamaño de la pantalla del juego: `0x8051289f8` y `0x8051289fc` en BB 1.09 (`941f887a…5ae7`). SprjWindow (`0x801d969f0`) lo pasa al dispositivo, y de ahí sale el tamaño de todos los destinos. El host lleva al mismo tamaño la cadena de intercambio, la vista de Scaleform, el cuadro del nombre y su menú.

| Prueba, con WARP | 1080p | 1440p | 4K |
|---|---|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien` | `todo bien` (dos veces, una desde `settings.ini`) | `b0` vacío en `5` dibujos de materiales al cargar el Sueño (#48) |
| Destinos de pantalla (volcado del Sueño) | `30` a `1920×1080`, `35` a la mitad, `5` a un cuarto | `31` a `2560×1440`, `35` a `1280×720`, `5` a `640×360`; ninguno a 1080p | — |
| Memoria de esos destinos | `402 MB` | `715 MB` | ~`1.610 MB` |
| Sueño y clínica dibujados (`pad.sh - look`) | — | Enteros, con la interfaz y el menú a su tamaño | — |
| Clínica reducida a 1080p contra 1080p | — | Mejor desplazamiento `0,0`: misma imagen, más nítida | — |

A 1440p con la gráfica aún no se ha probado. Registros y capturas: `~/bb-work/respaldo/res45-0909`.

### 2026-12-09 — El audio de los vídeos, a la par del reloj (#41)

En `sprj_opening.mp4`, `GetAudioData` entregaba cada trozo `54`–`71` ms por detrás del reloj, de principio a fin. El reloj empezaba en `sceAvPlayerStart`, y Media Foundation tarda `68,7` ms en crear los decodificadores después. Como el juego pide el audio al ritmo al que suena, ese retraso no se recuperaba nunca. Ahora el reloj arranca con la primera muestra decodificada.

| Trozo de audio | `ms` / reloj antes | `ms` / reloj ahora |
|---|---|---|
| 1 | `0` / `71` | `0` / `0` |
| 10 | `192` / `248` | `192` / `175` |
| 100 | `2112` / `2167` | `2112` / `2094` |
| 1000 | `21312` / `21366` | `21312` / `21294` |

El audio sale ahora `17`–`18` ms por delante del reloj, menos de un bloque, en lugar de `55` ms por detrás. `newgame.sh --hitches` da `todo bien`, con los subtítulos en la hoja. `SKIP=1 STOP=contract` da `todo bien`: se para a los `13138` ms. Registros: `~/bb-work/respaldo/movie41-0909`.

### 2026-12-09 — Los interruptores de YEBIS en el posproceso (#44)

`0x8021d5f80` (BB 1.09, `941f887a…5ae7`) llama a siete funciones de YEBIS con un booleano. Todas son envoltorios: toman la instancia global (`0x805465ed0`) y saltan a la de verdad. Ninguna tiene pareja en DS3 PC, que sí da nombre a sus `CPostEffect::Set…Enable` (`0x1416f5970`–`0x1416f6d00`). Por tamaño y orden, `0x800bd31f0` (envoltorio `0x800bb37f0`) sería `SetLensDistortionEnable`, porque va justo antes de la aberración, igual que en DS3 PC; sin confirmar. Se apagaron de uno en uno con `--yebis-off`, en el Sueño a 1080p:

| Interruptor (parámetro) | Al apagarlo |
|---|---|
| `0x800bb37a0` (`0x2b`) | Sin aberración cromática (ya en el menú) |
| `0x800bb3870` | Sin desenfoque de movimiento (ya en el menú) |
| `0x800bb3600` (global `0x8055409b0`) | Toda la imagen se desenfoca: energía de bordes `8,1` frente a `13`–`14` |
| `0x800bb34c0`, `0x800bb37f0`, `0x800bb2960`, `0x800bb4160`, `0x800bb31c0` | Nada que se distinga de la niebla, que cambia de una partida a otra (dos bases difieren en `9,3`) |

Las esquinas no cambian de brillo con ninguno: no hay viñeta entre ellos, ni grano. La profundidad de campo no tiene interruptor en esa función, solo parámetros. Capturas: `~/bb-work/respaldo/yebis44-0909`.

### 2026-12-09 — A 60 fps la cámara sigue al personaje como a 30 (#46)

Lo que no era: los 57 `1/30` inmediatos del código pasados a `1/60` no cambian la cámara (`6,68` frente a `6,60`). El acercamiento final de la cámara (`k = 0,1`, tope `0,3`) escalado con el tiempo tampoco (`6,60`). Es el mismo paso en DS3 PS4, sin tiempo.

Cómo se encontró: un vigía temporal con los registros de depuración (no queda en el código) dio quién escribe la posición de la cámara. Es `0x80143ac60` (BB 1.09, `941f887a…5ae7`), de 20 KB, que recibe el tiempo del fotograma en `xmm0` (`0,01667` a 60). Su pareja en DS3 PS4 es `0x800bd8f70` (`74e0d5f3…7318`): mismas constantes y el texto `cam_camPos_Dist`. En DS3 PC es `0x140515790` (`ef5e07c5…498c`).

El hueco entre la cámara y su objetivo era igual a 30 y a 60. Lo que cambiaba era el objetivo: arrancaba y frenaba con un factor de `0,1` por fotograma.

| Paso | BB 1.09 | DS3 PS4 |
|---|---|---|
| Suavizar la traslación del personaje | `k[0x198]` por fotograma (`0x80143ba8b`) | `k · dt/(1/30)` (`0x800bd9e3c`) |
| Acercar `k` a su objetivo | `1/30` por fotograma (`0x80143e2b2`) | `dt` (`0x800bdce7b`) |

Arreglo: con `--flip-mode 2`, esas dos lecturas van a dos flotantes del host, junto a los puentes, que `h_cam` rellena antes de cada llamada, como en DS3. A 30 valen lo mismo que el original.

`s18.sh` en el Sueño, tres tandas a 60 con el arreglo:

| Tramo | A 30 | A 60 antes | A 60 ahora |
|---|---|---|---|
| Correr 2 s | `5,89` | `6,60`–`6,68` | `5,88`–`6,01` (media `5,94`) |
| Parar 1 s | `1,37` | `0,76`–`0,83` | `1,38`–`1,52` (media `1,45`) |
| Atrás 2 s | `5,58`–`5,70` | `6,43`–`6,56` | `5,80`–`5,86` |
| Derecha 1,5 s, parar 1 s | `0,84`, `0,55` | `0,72`, `0,32` | `0,77`, `0,63` |

Correr y parar suman `7,26` a 30 y `7,39`–`7,40` a 60, igual que antes del arreglo (`7,43`). Esa diferencia no es de la cámara: el hueco entre la cámara y el objetivo es el mismo. No se ha medido de dónde sale.
A 30, con el arreglo puesto, sale lo mismo que antes. Capturas: `~/bb-work/respaldo/fps60-0909-fix30`, `fix60`, `fix60b` y `fix60c`.

### 2026-12-09 — Escalado de la imagen y preajustes en el menú del host (#44)

**Escalado de la imagen.** Opción nueva, «De Windows» o «Nítido» (`scaling` en `settings.ini`). Con «Nítido» y la ventana de otro tamaño que el juego, la cadena de intercambio toma el tamaño de la ventana y el host escala con Catmull-Rom (16 muestras). Antes de eso, la imagen del juego, el menú y las capturas van a una textura del tamaño del juego. Con «De Windows», o con la ventana del tamaño del juego, todo sigue como antes: Windows estira con un filtro bilineal. El cambio se hace en el momento, con `ResizeBuffers`. Al jugar sin bordes en 1440p con el juego a 1080p, sube la imagen; en las pruebas (ventana de `1280×720`), la baja.

**Preajustes.** La fila «Calidad» pasa a ser «Preajuste». «Original» deja todo como en PS4: 30 fps, anisótropo del juego, desenfoque, aberración, 1080p y escalado de Windows. «Alto» pone 16x y escalado nítido, y no toca lo demás. La resolución entrará en «Alto» cuando 1440p se pruebe con la gráfica (#45). Si los valores no coinciden con ninguno, se lee «Personalizado».

Probado en el Sueño con `pad.sh`: «Nítido», «De Windows», «Alto» y «Original» desde el menú; la cadena cambia de tamaño en cada paso (`00000000`) y `settings.ini` guarda lo esperado. Salida escalada (`live-out.bmp`) frente a la misma imagen escalada en Python:

| Imagen | Frente a bicúbico | Bordes: host | Bilineal | Bicúbico |
|---|---|---|---|---|
| Sueño, quieto | `38,7` dB | `15,7` | `10,9` | `13,0` |
| Sueño, con el menú | `40,7` dB | `8,6` | `7,0` | `7,7` |

Capturas: `~/bb-work/respaldo/scale44-0909-a`.

### 2026-12-09 — A 4K, el montón de vídeo del juego se quedaba corto (#48)

El juego reserva su memoria directa al arrancar con tamaños fijos, sacados de una tabla. Con `sceKernelGetDirectMemorySize` a `6400 MB` sigue pidiendo lo mismo. El bloque de `2287 MB` (tipo 3) lo crea `0x801fc7f3e`, y el tamaño sale de la tabla `0x804736d40` (fila 1, en `0x804736dd8`; BB 1.09, `941f887a…5ae7`). En él están los destinos que dependen de la pantalla: `402 MB` a 1080p, unos `194` bytes por píxel.

Arreglo: por encima de 1080p, el host agranda esa entrada en lo que crecen los destinos y sube con ella la memoria directa total (`memory_direct_grow`): `+300 MB` a 1440p y `+1152 MB` a 4K.

| `trip.sh --check --warp --no-draw` | Validador | Resultado |
|---|---|---|
| 4K, sin agrandar (control, mismo código) | `5` dibujos con `b0 sin búfer`, a los `64,7` s | — |
| 4K, agrandado | nada | clínica `0`: a `10` fps la prueba no llega a la lápida |
| 1440p, agrandado | nada | `todo bien` |

A 4K falta probarlo con la gráfica, donde la prueba sí llega a la clínica. La tabla de DS3 no se miró.

### 2026-12-09 — Pruebas finales de la rama `18-fps60`

Con todo lo de la noche (#42, #18, #46, #24, #44, #41, #45 y #48):

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw` | `todo bien`, `30,1` fps |
| `trip.sh`, con la gráfica | `todo bien`, `30,0` fps |
| `trip.sh --flip-mode 2` | `todo bien`, `60,0` fps; `30,01 s` de juego en `30,00 s` |
| `newgame.sh --hitches --profile` | `todo bien`: introducción hasta los `40,7` s, un tramo por debajo de 29 fps |
| `newgame.sh --hitches --flip-mode 2` | `todo bien`: introducción hasta los `40,6` s, ningún tramo lento |
| `SKIP=1 STOP=contract newgame.sh` | `todo bien` |

Instalado con `install.sh`; lo anterior, en `~/bb-work/respaldo/install-20261209-054057`.

### 2026-12-09 — Memoria tras las muertes: lo del host (#32)

`deaths.sh 6 --census`, con la NVIDIA y con `--warp --no-draw` (BB 1.09, `941f887a…5ae7`). Los rastreadores de `operator new` fueron temporales.

| Medida | Resultado |
|---|---|
| Todo `operator new` del host, minutos 1, 3 y 8 | `455`, `1159` y `1025 MB`: no crece |
| Copias de mallas sin dibujar (`Dev_CreateBuffer`, `initial`) | `~830–880 MB`, meseta de unas `450` (#49) |
| Entradas vacías de `g_twins` | `+30.000` en 5 min, menos de `1 MB` |
| Bloques de unos `800` bytes | del controlador (`nvwgf2umx.dll`), `+150 KB` en 6 min |
| Bloque de cada hilo (TLS y `Thread`) | `4352` bytes, `~57 KB` por carga |
| WARP sin dibujar, montones del segundo 180 al 480 | comprometida `5879 → 5797 MB`, ocupada `5739 → 5626 MB`, libre `140 → 171 MB` |

Los `95 MB` no son del código del host: lo que sube en los montones es hueco libre, no memoria viva, y la privada de la NVIDIA oscila `±400 MB` con las zonas de subida del controlador (`0x404`).

Efectos de las invocaciones (#22): `0x801a50cc0` lanza `20001`–`20003` en el punto `0x53` si el tipo de personaje (`chr+0x78`) es `3`, `4`, `10` u `11` (tabla `0x8047348a0`).

### 2026-12-09 — Mallas: sin copia en el host (#49)

Con una sonda temporal en `Dev_CreateBuffer` (BB 1.09, `941f887a…5ae7`), el original ya copia los datos a la memoria del juego, con el puntero en `+0x20` del objeto. Así salió en `1001` de `1001` búferes de 4 KB o más, todos inmutables (`Usage 1`). Al primer uso esa copia era igual a la del host en `201` de `201`. Ahora, en los inmutables cuya copia del juego coincide entera al crearlos, el host apunta a ella en lugar de guardar `initial`.

`deaths.sh 6 --census` con la NVIDIA, muerte 6, antes y después:

| | Antes | Después |
|---|---|---|
| `private_mb` | `9920` | `8958` |
| `heaps_mb` | `2171` | `1252` |
| `ws_mb` | `5672` | `4742` |
| `gpu_mb` | `1464` | `1465` |

`trip.sh --check --warp --no-draw` y `trip.sh`, `todo bien`. `newgame.sh --hitches`, `todo bien`: la introducción acaba a los `40,7` s, con un tramo por debajo de 29 fps, como antes, y las capturas son iguales.
También `trip.sh --flip-mode 2` (`59,9` fps), `newgame.sh --hitches --flip-mode 2` y `SKIP=1 STOP=contract newgame.sh`, `todo bien`.

### 2026-12-09 — Formatos de vértice que no se retiraban (#50)

BB crea los formatos con `CGDevice::CreateInputLayout` (`0x802165650`, BB 1.09 `941f887a…5ae7`; en DS3 PC, `0x1419250a0`, `ef5e07c5…498c`). En cada carga crea unos `50` iguales a los anteriores y devuelve los viejos a su reserva. No tienen vtable: lo primero del objeto apunta a datos (`0x805699e68`), y al soltarlos cambia. Antes, de `1884` gemelos de formato, `413` ya no tenían su objeto en el juego.

Cambios:
- El formato de D3D11 se comparte por contenido (elementos y shader), no por gemelo. En 6 muertes no pasa de `150`.
- Cada 300 fotogramas se retiran los gemelos de formato cuyo objeto ha cambiado.

| `deaths.sh 6`, columna `layouts` | Muerte 1 | Muerte 6 |
|---|---|---|
| Antes | `1605` | `1884` |
| Después | `1450` | `1450` |

Sin su objeto al final: `5` formatos (antes `413`). `trip.sh --check --warp --no-draw` y `trip.sh`, `todo bien`. `newgame.sh --hitches`, `todo bien`: la introducción acaba a los `40,7` s, con un tramo por debajo de 29 fps, como antes.

`host/test/live.sh zone`: arranca con una copia de una partida más avanzada del usuario (`~/bb-work/host/user-zone`, hecha con `cp`; el original no se toca).

El primer repaso de los formatos, todos de golpe cada 300 fotogramas, daba un fotograma de `60` ms cada `10,000` s. Repasar 8 por fotograma con `VirtualQuery` bajaba el juego a `7,5` fps: en la memoria del juego, de varios GB, cada llamada tarda ms. Queda en 8 por fotograma leídos con `ReadProcessMemory`: `30,0` fps y sin ese tirón.

### 2026-12-09 — 20 minutos en una partida más avanzada (#16, #24)

`live.sh zone 1200 --hitches`, con la NVIDIA a 1080p: copia de la partida del usuario, mapas `m24_01_00_01` y `m27_00_00_01`, el personaje quieto.

| Métrica de la puerta de la fase 7 | Resultado |
|---|---|
| Memoria privada, del segundo 300 al 1206 | `8474 → 8475 MB` (`+6 MB/h`); gráfica plana |
| Shaders creados jugando | `0` (`15363` desde el segundo 60) |
| Formatos | `1477` todo el rato |
| Fotogramas | `30,0` por segundo; el 1 % peor, `47,1 ms` de media |

Mallas con consulta (#24): `0` en modo 3 y `0` en modo 4 en las `120` líneas de `Gnm directo`.

Tras el cambio de los formatos, 5 minutos (`live.sh zone 300`): `30,0` fps, y queda un fotograma de 40 a 60 ms cada 30 s (#53).

### 2026-12-09 — El tirón del informe de salud (#53) y las entradas vacías de `g_twins` (#51)

`cg2_report` (desde `health()`, cada 10 s) apunta ahora lo que tarda cada parte, y `--hitches` da una línea corta por cada fotograma de 40 a 60 ms. `live.sh zone 300 --hitches` con la NVIDIA a 1080p, en una copia nueva de la partida del usuario (`m24_01_00_01`, BB 1.09 `941f887a…5ae7`):

| Del segundo 60 al 300 | A: solo la medición | B: con los cambios |
|---|---|---|
| Fotogramas de más de 40 ms | `11` | `3` |
| De ellos, en los 60 ms tras el inicio del informe | `6` (`41`–`46 ms`) | `2` (`40,5` y `41,2 ms`) |
| El peor segundo | `68,8 ms` | `41,2 ms` |
| `g_twins` con el candado puesto seguido | `7,7`–`11,9 ms` | `0,11 ms` como mucho |
| Lecturas de la GPU en el informe | hasta `11,1 ms` | `0,0 ms` |
| Fotogramas por segundo | `29,9` | `29,9` |

En A, el fotograma lento acaba justo tras el tramo con el candado: en el segundo 81, el informe empieza en `81,311`, el candado va de `81,312` a `81,320` y el fotograma de `41,3 ms` acaba en `81,327`. Un `put()` que espera el candado deja detrás a todos los hilos que dibujan (`twin()`).

Cambios:
- `g_twins` se recorre a trozos de 2.048 cubos, soltando el candado entre uno y otro.
- Los argumentos indirectos se leen de la copia del informe anterior, sin esperar a la GPU con el candado del contexto inmediato puesto.
- El repaso de gemelos sin su objeto usa `ReadProcessMemory`, no `VirtualQuery`: `20`–`50 ms` en el hilo de la salud, sin candados.
- #51: las direcciones sin gemelo se borran a los 600 fotogramas, de 1.000 en 1.000 cada 60, subiendo `g_generation`. Solo hacían falta un fotograma: cada contexto vuelve a ponerlo todo en cada `FinishCommandList` o `ExecuteCommandList`. Nueva columna `twin_entries` en `telemetry.csv`.

| `deaths.sh 6 --hitches`, NVIDIA | Muerte 2 | Muerte 6 |
|---|---|---|
| `twin_entries` | `115064` | `114528` |
| `private_mb` | `8689` | `8930` (en el #49, `8958`) |

`trip.sh --check --warp --no-draw` y `trip.sh`, `todo bien`. `newgame.sh --hitches`, `todo bien`: la introducción acaba a los `40,6` s, con un tramo por debajo de 29 fps, como antes. `bbtest.exe` enlazaba un `gpu.o` de un `gpu.cpp` ya borrado (#55); quitado de `next/obj`, las pruebas van sin él.

Sin medir: los dos fotogramas de B junto al informe, `0,5` y `1,2 ms` por encima de 40.
Instalado con `install.sh`; lo anterior, en `~/bb-work/respaldo/install-20261209-154830`.

### 2026-12-09 — La mancha de atardecer del agua de las alcantarillas (#54, rodeo)

BB 1.09 (`941f887a…5ae7`), `live.sh zone2`. El reflejo plano del agua solo dibuja las piezas que el MSB marca para él: 24 de las 4.056 de `m24_01_00_01`, entre ellas el cielo. Para esta alcantarilla son mallas hechas para el reflejo (`m060068`, paredes y techo). Donde esa malla se acaba, el reflejo enseña el cielo de atardecer, cuya niebla es débil por datos (`FC_ExtFogParam.x = 0,034`). Eso es la mancha, y también los cambios de oscuro a naranja del fondo al girar la cámara.

| Comprobado | Resultado |
|---|---|
| Plano de recorte del espejo (`cb8[49]`) | Correcto: conserva lo que está por encima del agua (`-60,278`) |
| Proyección de `m060068` desde su FLVER con la matriz copiada | Igual que la profundidad y el G-buffer del reflejo |
| Sin recorte de caras | Sin cambio |
| Shaders del cielo, VS y PS | `examen: igual` frente a DS3 PC |
| Vídeo de PS4 de la zona | Sin mancha |

No se ha encontrado qué hace distinto PS4. Rodeo: en el pase del espejo (`VC_ClipPlane` distinto de cero en `cbSceneParam`, copiado al hacer `UpdateSubresource`), no se dibujan `GXFlver_Col_Fwd` ni `GXFlver_Col_FwdSdw_[A]`. Va por defecto; `--reflect-sky` lo quita. Con el rodeo, la textura del reflejo queda sin cielo y el usuario, moviendo la cámara en el sitio, ya no ve ni la mancha ni los cambios a naranja.

`trip.sh --check --warp --no-draw` y `trip.sh`, `todo bien`: `1.394` dibujos por fotograma en la clínica, `0` saltados.

Sin medir: el agua al aire libre, que ahora tampoco refleja el cielo (#59). Instalado con `install.sh`; lo anterior, en `~/bb-work/respaldo/install-20261209-223924`.

### 2026-12-10 — Anillos en el aire y parpadeos del agua (#54, sin reproducir)

BB 1.09 (`941f887a…5ae7`), `live.sh zone2`, NVIDIA.

**Anillos.** Los dibuja `GXFfxtessellateSoftTexture` (PS `00060c009865c971`): unos 100 dibujos por fotograma, de 2 a 15 partículas, con niebla y salpicaduras.

| Medido | Resultado |
|---|---|
| Vértices que lee la GPU frente a la memoria del juego al dibujar (`--snap-ps`) | `130` de `130` iguales; los otros `65`, de la última lista, aún no se habían ejecutado al volcar |
| Escrituras del juego tras mandar el dibujo, hasta cerrar la lista | `0` números cambiados |
| Camino teselado (`0x8056ccf90`) | Lo enciende siempre `0x801f774a1` (`r9d = 1`, vía `0x8022fd1d0` y `0x8028ec700`): también en PS4 |
| Orientación de cada partícula | La elige el efecto (`+0x4c`, en `0x802a926e0`): cámara, matriz del emisor o un eje fijo |
| Partículas de los volcados (quieto y atacando en el agua) | Todas de cara a la cámara: la tercera columna de su matriz es el frente horizontal de la cámara (`0,249 0 0,969`, a `14,4°`) |

El host pasa los vértices tal cual. Los anillos del vídeo, al recibir un golpe, no han salido aquí sin un enemigo.

**Parpadeos.** `--count-ps` con el agua (`GXFlver_WaterBumpTri_FwdSdw`, `03090c00621002e3`): de `1` a `3` dibujos por fotograma según lo que entra en vista, nunca `0`, rodando y girando la cámara. `135` fotogramas seguidos (`pad.sh … burst`) sin ninguno suelto distinto de sus vecinos (`flicker.py`).

Herramientas nuevas: `--dump-on`, `--count-ps`, `pad.sh … burst` y `host/test/flicker.py`. `trip.sh --check --warp --no-draw`, `todo bien`.

### 2026-12-10 — `build.sh` sin objetos de archivos borrados (#55)

`host/build.sh` enlaza la lista de objetos de los `.cpp` y `.c` que existen, y borra de `obj/` los que ya no tienen fuente. Probado en una copia de `host/` con un `.cpp` de más: en carpeta nueva, `39` objetos; al borrar el `.cpp`, «quitado zz_probe.o» y su función ya no está en el ejecutable (`0` apariciones).

### 2026-12-10 — Opciones del host en una tabla (#57)

`wmain` lee las opciones de una tabla (`kOptions`, `host/src/main.cpp`): nombre, clase (interruptor, entero, número o texto), cómo se llama el valor, una línea de ayuda y qué cambia en `g_opt`. Las mismas `36` opciones que antes, más `--help`, que las lista. Un solo recorrido, dos veces: primero `--play`, `--settings` y `--help`, para cargar `settings.ini`; luego las demás, que mandan sobre el archivo. Avisa de la opción desconocida, del valor que falta y del que no vale (`--monitor x`, `--null-srv 70`).

| Prueba | Resultado |
|---|---|
| `bbnative --help` | `37` filas, código `0` |
| `--settings` con `monitor = 1`, `fps = 30`, `motion_blur = 0`, más `--monitor 2 --flip-mode 2` | `monitor=2 fps=60 motion_blur=0` |
| `trip.sh --check --warp --no-draw` y `trip.sh` | `todo bien` |
| `newgame.sh` | `todo bien`: la introducción acaba a los `40,6` s, un tramo por debajo de 29 fps, como antes |

### 2026-12-10 — Seguir en vivo lo que se juega y marcar fallos con el mando (#58)

- `play.sh` abre con `--live`. Al jugar, el canal solo deja pasar capturas, `dump` y `burst`: ni botones, ni palancas, ni texto.
- Back + LB marca un fallo. Con `--live` se guarda una miniatura por segundo en memoria (las `10` últimas, a `240x135`). La marca escribe en `out/marks/HHMMSS`:
  - la captura entera (`shot.bmp`);
  - las miniaturas;
  - `mark.txt`, con la hora, el segundo, el Present y la cámara;
  - el volcado de los dos fotogramas siguientes (`frame.txt` y `rt`).
- Cada volcado vacía antes `out/rt`. Hasta ahora se juntaban los de volcados anteriores: en la primera prueba salieron `1099` archivos.
- `host/watch.sh` sigue el registro: marcas, fallos, avisos de D3D y la salud. Termina cuando se cierra el juego.
- `live.sh … open` deja la prueba abierta y con sonido. La salud cada `10` s al jugar ya salía desde el #24.

| Prueba (`zone2`) | Resultado |
|---|---|
| `--warp --no-draw`: `step.sh "- touch,l1 300"` | `marks/023013`: `10` miniaturas, `shot.bmp` de `1920x1080`, `mark.txt`, `frame.txt` de `2,3` MB |
| `--play`, mismo canal: `w - 2500` | la cámara no se mueve (`-194.17 -59.05 -59.27`). Sin `--play`, sí (`-193.40 -58.76 -54.32`) |
| `--play`: `- dump 1500` | `77` destinos, `91` archivos en `rt`, solo los suyos |
| `open`, a los `121` s | sigue abierta, sin «cumplidos» |
| `watch.sh` | ve la marca y su volcado; al cerrar, «el juego se ha cerrado», sin procesos colgados |
| Con la gráfica | marca y volcado bien, brillo medio `79` en la captura y `78` en las miniaturas. El tramo del volcado baja a `24,3` fps |
| `trip.sh --check --warp --no-draw` y `trip.sh` | `todo bien` |

Queda la prueba jugando: el usuario marca un fallo y el agente lo ve con `watch.sh`, sin cerrar el juego.

### 2026-12-10 — El rodeo del cielo costaba 11 ms por fotograma (#61)

`sky_in_mirror` (rodeo del #54) sacaba en cada dibujo la clave del PS, y `code_key` recorre todo el `.pak` para encontrarla. Ahora busca una vez los códigos de los dos PS del cielo (`2` en los `.pak`) y en cada dibujo solo compara el puntero. Una línea nueva cada 10 s dice cuánto cielo quita: así se ve dónde actúa el rodeo (#59).

`live.sh zone2 70 --hitches`, NVIDIA a 1080p (BB 1.09, `941f887a…5ae7`). Ms de host por fotograma, últimos tres tramos de 10 s:

| | «main» | los demás | cielo quitado por fotograma |
|---|---|---|---|
| Antes, con el rodeo | `2,5` | `14,9` | `6,0` (por software) |
| `--reflect-sky` | `0,9` | `5,4` | — |
| Ahora, con el rodeo | `1,0` | `5,8` | `6,0` |

`trip.sh --check --warp --no-draw` y `trip.sh`: `todo bien`. A 60 fps (`--flip-mode 2`), `zone2` va a `59,9`–`60,0`; el host, `0,9` ms de «main» y `5` de los demás, más la espera dentro del Present (`15` ms).

Dónde actúa el rodeo, en el #59: `6,0` dibujos por fotograma en `user-zone2`, `4,7` en `user-zone` y `0` en `user-patio` y `user-zone-m24`.

### 2026-12-10 — `flicker.py`, probado (#54)

Miraba la mitad de arriba: las capturas del host van de arriba abajo (alto negativo en el BMP). Corregido. Con un parpadeo puesto a mano (el fotograma 6 de 12 cambiado por el 85 de la ráfaga) lo marca con `18,09`; el siguiente da `-1,01`. Una ráfaga de `90` fotogramas en `zone2`, el personaje quieto y con la gráfica: `0` sospechosos.

### 2026-12-10 — Parpadeo del agua: reproducido girando la cámara (#54, sin causa)

Los destellos dorados del suelo mojado de `zone2` desaparecen en fotogramas sueltos al girar la cámara. Medido con `pad.sh - burst 4000 GIRO 0`, NVIDIA, contando con `flicker.py` los píxeles casi blancos de la mitad de abajo. Caída suelta: menos de 1/2,5 de sus dos vecinos.

| Giro (de `127`) | 30 fps: con brillos / caídas | 60 fps | 30 fps, sin desenfoque |
|---|---|---|---|
| `40` | `118` / `0` | `238` / `0` | `118` / `0` |
| `45` | `118` / `0` | — | — |
| `50` | `61`–`66` / `11`–`12` | `176` / `19` | `94` / `10` |
| `55`–`60` | `11`–`16` / `1` (casi sin brillos) | `72` / `1` | `16` / `0` |

- Con giro `40`–`45` la cámara no gira: el mando cae en la zona muerta (seis volcados en 30 s dan la misma cámara). Los destellos parpadean en cuanto la cámara gira; desde `55`, que gira más deprisa, casi no quedan.
- No es el desenfoque de movimiento (ajuste a `0`), ni las consultas de visibilidad (`--all-visible`), ni el agua (`03090c00621002e3`, mismos dibujos en las caídas), ni el reflejo plano (`--count-ps espejo`: `18` dibujos en todos los fotogramas). Tampoco el ritmo del host: los fotogramas de las caídas duran lo mismo que los demás (`32`–`35` ms).
- Es determinista: desde el mismo arranque, las caídas salen en los mismos fotogramas.
- Los destellos llegan ya más flojos a la entrada de YEBIS: máximo `3,44 → 3,26` y `3,00 → 2,09` en dos caídas; el pase de brillos, un `76`–`78` % menos (un `24` % en un par sin caída).
- Los dos fotogramas de un par tienen los mismos pases.
- Con `--null-srv 32` (el mapa de sombras de `4096`) o `57` (`R16G16_FLOAT` de `960x540`, borrada a `0,502`) no queda ningún destello. Con `30`, `54` o `55` siguen.
- Los destellos son el sol en el agua. Solo `4` PS leen el atlas, y el del agua (`GXFlver_WaterBumpTri_FwdSdw`) calcula su propia sombra con `FC_ProjSpaceToShadowMatrix[4]` de `cbSceneParam` (nombres del DXBC de DS3 PC, `examen: igual`). El atlas sale igual en el fotograma con destellos y en el siguiente sin ellos: `34` dibujos en `4` cascadas de `2048`. Con `--snap-ps 03090c00621002e3,01000800568fe8a0`, la matriz mundo→atlas que usa el agua (`FC_ProjSpaceToShadowMatrix` por su cámara) frente a la que dibuja cada cascada:
  - En x coincide: menos de `1,5` px del atlas.
  - En y y en profundidad no coincide.
  - Con la cámara quieta, la cascada 1 del agua alterna cada fotograma entre `-6,9` y `-1,6` px; su dibujo al atlas no cambia.
  - Girando, el desvío salta: en la cascada 2, de `-88` a `-5` px. En profundidad, hasta `-0,031`.
  - No es la causa: ver «la sombra descartada», más abajo.
- Por ver también: si en PS4 pasa igual al girar a media velocidad.

Herramientas: `pad.sh - dump,mid,burst` vuelca a mitad del giro y `frame.txt` lleva el número de cada Present. En el registro, «ráfaga N: X ms». `--count-ps espejo`. La carpeta `burst` se crea en cada orden. `flicker.py` cuenta las caídas de brillo. Los dos fotogramas de un volcado no se separan limpios en `frame.txt`: las listas del siguiente se graban antes del Present. `trip.sh --check --warp --no-draw`: `todo bien`.

### 2026-12-10 — Parpadeo del agua: la sombra descartada (#54, sin causa)

Nueva opción `--shader-pak RUTA`: los shaders de un `.pak` de `bbfxc.exe` sustituyen a los de los módulos. Ráfagas de `4000` ms girando a `50` en `zone2`, contadas con `flicker.py`:

| Prueba | Con brillos | Caídas |
|---|---|---|
| Normal | `66` | `11` |
| Agua con la sombra forzada a «iluminado» (las 4 `SampleCmp` del atlas a `1`) | `75` | `9` |
| Agua con la sombra forzada a «en sombra» (a `0`) | `0` | `0` |
| `--null-srv 54` (reflejo plano, `960x540`) | `96` | `8` |
| `--null-srv 55` (copia del color de la escena) | `70` | `10` |
| `--null-srv 30,31` (cubemap) | `82` | `10` |
| `--null-srv 56` (copia de la profundidad) | `0` | `0` |
| Sin `GXFfxtessellateSoftTexture` (`00060c009865c971` con `discard`) | `70` | `10` |

- La sombra y su matriz no causan las caídas: con la sombra forzada siguen. El desvío de `FC_ProjSpaceToShadowMatrix` medido antes es real, pero no es esto.
- En la caída, los destellos bajan a la vez en toda la mitad de abajo, y el suelo mojado se ve liso y azulado.
- `--snap-ps` del agua y de tres PS del G-buffer en un par con caída (`1971`: `73`, `1972`: `15`): el suelo y el agua usan la misma `cbSceneParam` en los dos fotogramas. Solo difieren los dibujos del reflejo, que llevan plano de recorte.
- La copia de profundidad que lee el agua (`t56`) se hace en el mismo punto en todos los fotogramas, tras todos los dibujos del G-buffer salvo `2`.
- Las constantes del agua que cambian entre fotogramas cambian igual en los pares con caída y sin ella. Las filas con basura (`b1` fila `6`, `b5` fila `7`, `b6` filas `6`–`12`) no las lee el shader de BB.
- Sin `t56` no queda ningún destello. El agua mezcla según la profundidad del suelo que tiene debajo.

### 2026-12-10 — Parpadeo del agua: z-fighting con el suelo; rodeo (#54)

Siguiendo la tabla anterior, con variantes del agua cargadas con `--shader-pak`. Ráfagas de `4000` ms girando a `50` en `zone2`:

| Prueba | Con brillos | Caídas |
|---|---|---|
| Grosor del agua forzado a `1` (sin mezclar con la escena) | `116` | `12` |
| Mitad derecha: el agua pinta sus mapas de normales | — | `16` (también en esa mitad) |
| VS del agua con `z - 2e-6·w` | `118` | `0` |
| `--water-bias 1`, `4` o `16` (rodeo) | `118` | `0` |
| Sin opciones, ya con el rodeo (`2`) | `118` | `0` |

- Con los mapas de normales pintados tal cual, la caída sigue, y en ese fotograma el agua sale a franjas diagonales. Es *z-fighting*: la capa de agua va pegada al suelo, sin sesgo de profundidad (`b0,0,0` en el volcado, que ahora lo enseña) y con `LESS_EQUAL`. En fotogramas sueltos su profundidad queda un ULP por detrás de la del suelo.
- El VS del agua calcula la posición como en GCN: `v_mac_f32` sin fusionar, y en el DXBC `mul`/`add` con `precise`. El VS del G-buffer más usado en `zone2` (`01070c00cbaaa69d`) hace la misma cadena, operación por operación. El viewport va de `0` a `1` exactos. Queda el rasterizador, o que las dos mallas no coincidan: sin medir, como si PS4 también falla.
- Rodeo: los dibujos con uno de los `40` PS de agua de los pases hacia delante y de G-buffer (`GXFlver_Water*`), con `LESS`/`LESS_EQUAL`, llevan `--water-bias` unidades de D3D11 hacia la cámara. Por defecto `2`; basta `1`. Con `0` se quita.
- En el registro: «rodeo del agua pegada al suelo (#54): 40 shaders» y «agua adelantada 2 unidades».
- A `60` fps, girando a `50`: `233` fotogramas con brillos y `0` caídas (antes, `176` y `19`).
- En `user-zone` (patio de `m24_01`, de noche), la cámara quieta: sin el rodeo, el agua falla la prueba en casi todo el suelo y solo quedan restos punteados y a rayas. Con él se ven los reflejos de las ondas, con bordes rojos y cian de la aberración cromática hacia el borde de la pantalla. Diferencia media `3,3` de 255; `48.448` píxeles cambian más de `20`. La comparación del #59 en ese patio se hizo sin el rodeo. Repetida con él, con y sin `--reflect-sky`: diferencia media `4,3`, casi toda por la niebla y las ondas, que cambian entre arranques. No se distingue el efecto del cielo (#59).
- Girando a `60`: `31` fotogramas con brillos y `1` caída sin el rodeo; `28` y `0` con él. Que a esa velocidad haya pocos destellos no es el *z-fighting*: en `4` s la cámara deja de mirar hacia el sol.
- El volcado enseña el sesgo que pide el juego (`rs … bN,M,K`) y el rango de profundidad del viewport con todas sus cifras.

### 2026-12-10 — Destellos en el Sueño, medida parcial (#3)

`live.sh dream`: `720` fotogramas en seis ráfagas, girando, andando y quieto, junto a velas, flores y el farol. `flicker.py` no marca ninguno suelto. Píxeles que se encienden un solo fotograma (más de `120` niveles sobre los dos vecinos): `0` con la cámara quieta; girando, cielo entre ramas y flores, y el halo del farol al desplazarse. Ningún destello rojo ni amarillo. Falta la media hora jugando.

### 2026-12-10 — Anillos del agua: se reproducen rodando (#54)

Pista del usuario: rodando por el agua también salen gotas donde no deben. `pad.sh` no hacía rodar: el juego rueda al soltar el círculo con la palanca aún empujada, y `pad.sh` soltaba los dos a la vez. Nuevo botón falso `tap`: los botones solo los primeros `150` ms y la palanca toda la orden.

En `live.sh zone2`: `s circle,tap 1500`, `a circle,tap 1500` y `d circle,tap,mid 1100`. En la tercera voltereta sale, en `3` de `3` arranques, un anillo blanco tumbado a media altura delante de la pared, lejos del personaje (fotogramas `1418`–`1424`). Es el de `1.png`. Las salpicaduras de los pies salen donde tocan.

| Descartado | Cómo |
|---|---|
| Que los vértices del juego pongan el anillo en el aire | Proyectados con la ViewProj de su `vsb0` (`GXFfxtessellateSoftTexture`, `GXFfxtessellateTexture`, `GXFfxsoftTexture`, `GXFfxtexture`, `GXFfxsoftTextureGlowD`): ninguno cae sobre el anillo |
| `GXFlver_Col_Fwd_[A]` y `GXFlver_Col_FwdSSdw` | Teñidos con `--shader-pak`: el anillo sigue blanco |

Lo pinta `GXFfxtexture` (PS `00050c008ddf2c83`, VS `02030c001134804d`): teñido de cian solo ese PS, el anillo sale como un disco plano de ocho lados, a media altura delante de la pared. En el volcado, los vértices copiados de sus `12` dibujos (tiras de `4` u `8`, de `56` bytes) proyectan junto a los pies, sobre el agua, donde debería estar. Por qué sale en otro sitio, medido:

| Medido | Resultado |
|---|---|
| Anillos de vértices en listas diferidas | Todas las listas empiezan descartando: `0,0` sin descarte por fotograma (`8,3` listas). No es eso |
| Vértices que lee la GPU (copia en la propia lista al dibujar) | Los mismos que proyectan en los pies. El VS solo multiplica por las filas `0`–`3` de `cb0` |
| Destinos de esos dibujos | `13` de `18`: el `R16G16` de `960x540` (las ondas) y, en la ranura `1`, el RGBA de `1920x1080` del pase hacia delante. Viewport `960x540` |
| PS y mezcla | El PS solo escribe `SV_Target0`. Mezcla sin independencia (`ind0`) y máscara completa |
| Color del anillo con el PS teñido de cian | `(75, 249, 241)`: lleva azul, así que no viene del `R16G16` |
| Posición | La mitad exacta de la de sus vértices: pies hacia `(1000, 950)`, anillo hacia `(500, 475)` |

GCN no toca un destino al que el shader no exporta. En D3D11 queda sin definir, y la NVIDIA escribe en él. Con el viewport de `960x540`, lo escrito en el destino de `1920x1080` cae en la cuarta parte de arriba a la izquierda: el anillo en el aire.

Rodeo (por defecto; `--all-targets` lo quita): no se pone un destino al que el PS no escribe y que no mide lo mismo que el primero en que escribe. Las salidas de cada PS se leen de su firma (`OSGN`, por el nombre `SV_Target`: en el binario no lleva valor de sistema). Actúa en `0,2` dibujos por fotograma en `zone2`.

| Receta del anillo, mismo ejecutable | Fotogramas con píxeles blancos en la mitad de arriba |
|---|---|
| `--all-targets` | `8` de `45` |
| Con el rodeo | `0` de `45` |

Probado y descartado: quitar todos los destinos sin salida. Actuaba en unos `400` dibujos por fotograma y no está comprobado que no estropee nada: el Sueño cambia tanto entre arranques (`11,6` de media entre dos arranques iguales) que la comparación no sirve.

Regresión con el rodeo: `trip.sh --check --warp --no-draw`, `trip.sh` y `newgame.sh` (introducción en `40684` ms), `todo bien`. Instalado (respaldo `install-20261210-082448`).

Herramientas: `pad.sh … tap`; `--ring-discard` (prueba: descartar el anillo al empezar cada lista); la traza del dibujo lleva `ind` y `m1` (mezcla independiente y máscara del destino `1`); el informe, «anillos en listas diferidas» y «destinos sin escribir quitados».

Datos en `~/bb-work/compare/54-roll`.

### 2026-12-10 — Destinos sin salida: primera medida en el Sueño (#62)

`pad.sh - idle 800` alterna en marcha entre el rodeo del #54 (modo `1`) y quitar todos los destinos sin salida (modo `2`, `--idle-targets`). En el Sueño, un mismo arranque, cámara quieta, cinco capturas alternando modos:

| Comparación | Diferencia media | Píxeles que cambian más de `20` |
|---|---|---|
| Mismo modo (`1`–`1`, `1`–`1`, `2`–`2`) | `8,56`, `5,59`, `7,36` | `174.067`, `53.145`, `117.501` |
| Modo distinto | `4,50` a `5,20` | `29.217` a `44.587` |

El brillo medio sube con el tiempo (`72,0` → `75,2`), sin seguir al modo: es la niebla. En el Sueño, quitar todos los destinos sin salida no cambia nada medible. En `zone2`, igual: mismo modo, `2,70` a `4,23`; modo distinto, `1,99` a `3,01`. Girando en `zone2` (ráfagas de `3000` ms, una por modo): las dos, `88` fotogramas con brillos, `0` caídas y `0` sospechosos en `flicker.py`. Falta la clínica. Regresión con el cambio (por defecto, el mismo rodeo): `trip.sh` sin y con gráfica y `newgame.sh` (introducción en `40657` ms), `todo bien`. Instalado.

### 2026-12-10 — Destinos sin salida: la clínica, y quitarlos todos por defecto (#62)

`live.sh dream` y viaje a la clínica; un mismo arranque, `pad.sh - idle` alternando el rodeo del #54 (`1`) y quitar todos (`2`). Diferencia por canal y píxeles con algún canal a más de `20`, con un comparador nuevo (no da las mismas cifras que el de antes: solo vale dentro del arranque).

| Clínica | Resultado |
|---|---|
| Quieta, mismo modo | media `1,33`–`1,50`; `22.535`–`40.089` píxeles |
| Quieta, modo distinto | media `1,26`–`1,63`; `25.784`–`34.767` píxeles |
| Girando, ráfaga de `3000` ms por modo | las dos: `90` fotogramas, `0` sospechosos y `0` caídas de brillo en `flicker.py` |
| Dibujos con destinos quitados, modo `2` | `96`–`434` por fotograma según la vista, de unos `1.400` |

En el Sueño, `zone2` y la clínica, quitarlos todos no cambia nada medible. Como GCN no toca un destino al que el shader no exporta, pasa a ser lo de por defecto: `--all-targets` los pone y `pad.sh - idle` lo alterna en marcha. El modo intermedio del #54 queda dentro y se quita, junto con `--idle-targets`.

Regresión: `trip.sh --check --warp --no-draw` y `trip.sh`, `todo bien` (`1.399` dibujos por fotograma en la clínica, `440,6` con destinos quitados, `29,9` fps); `newgame.sh`, `todo bien` (introducción en `40641` ms, un tramo por debajo de 29 fps, sin capturas negras). Datos en `~/bb-work/compare/62/clinic`.

### 2026-12-10 — Pruebas de cierre de la noche

Con todo lo de la rama: `trip.sh --check --warp --no-draw`, `trip.sh` y `newgame.sh` (introducción a `40,6` s, un tramo por debajo de 29 fps, sin capturas negras), `todo bien`. Instalado para jugar con `install.sh`. Repetidas con el rodeo del agua: las mismas cifras, `todo bien`; instalado otra vez.

### 2026-12-10 — A 2K, la mira del fijado y las barras de vida sobre el enemigo (#63)

Medido con el usuario, en una copia de `user-zone2` (marcas con Back + LB): a `2560x1440`, en las `5` marcas la mira sale a `4/3` de donde está el enemigo, contando desde la esquina de arriba a la izquierda. El punto a `×3/4` cae sobre el enemigo fijado: los cuervos de la viga en cuatro, un rastrero en la quinta. A `1080`, `3` marcas, sobre el enemigo.

Causa (BB 1.09, `941f887a…5ae7`): `0x8016448f0` proyecta el punto de fijado y lo multiplica por el tamaño de la pantalla (`0x8051289f8`/`fc`); `0x8016b3320` (`F20_LockCursor_open`) lo pasa sin escalar a Scaleform, que cuenta en `1920x1080`. Igual las barras de vida (`0x8016439b0` y `0x801644cf0` proyectan; `0x801654d80` y `0x801bfb2a0` las usan). DS3 PC no tiene pareja; la de `0x8016b3320` en DS3 PS4 (`0x800e0e4f0`, `74e0d5f3…7318`) compara con constantes propias.

Arreglo: si la resolución no es `1920x1080`, las `15` lecturas del tamaño en esas siete funciones (con `0x8015e7ce0`, que abre un menú a un lado de la mitad del ancho) apuntan a un par propio de `1920x1080` (`lea r64, [rip+disp32]`). Si alguna no es la esperada, no se toca ninguna. Las demás lecturas (dispositivo, capturas, escenas) siguen con el tamaño real.

| Prueba | Resultado |
|---|---|
| El usuario a `2560x1440`, `2` marcas | La mira sobre el enemigo y la barra encima |
| `trip.sh --check --warp --no-draw --resolution 2560x1440` | `todo bien`; «interfaz: 15 lecturas» en el registro |
| `trip.sh --resolution 2560x1440` | `todo bien`, `30` fps. Una pasada anterior se quedó en el inventario sin viajar; no se repitió |
| `trip.sh` a `1080` | `todo bien`, sin parche |

Datos en `~/bb-work/compare/63`.

### 2026-12-10 — DLC: el juego ve las licencias y da el regalo de los mensajeros (#65)

Los `.pkg` de los DLC (`~/bb-work/bb-dlc`) son solo licencias: tipo `0x1b`, `1` MB, sin archivos. Son `SPDLCMESSENGER00`, `SPDLCMESSENGER01` y `SPEXPANSIONDLC03`. Los mapas de The Old Hunters ya están en la carpeta del juego. El `.pkg` de la actualización (`~/bb-work/bb-updates`, `8,6` GB, cifrado) no hace falta: la carpeta ya es la 1.09 (su `param.sfo` es igual al del `.pkg`) y el juego no pide las tablas del disco (`sce_discmap*.plt`, `0` menciones en el registro).

De `sceAppContent`, el juego solo importa tres funciones. La lista de DLC la lee `0x801fb6730` (BB 1.09, `941f887a…5ae7`), en entradas de `24` bytes, como DS3 PS4 (`0x8017b8120`, `74e0d5f3…7318`). DS3 además monta el contenido si el estado es `4`; BB no monta nada. A cada DLC le da un número `n`, las dos últimas cifras de su etiqueta. Al cargar la partida, `0x801fb54d0` enciende el indicador de evento `6900 + n` de cada uno, y `6899` si está The Old Hunters (`n = 3`).

Arreglo: con `--dlc CARPETA` (`run.sh` lo pone si existe `~/bb-work/bb-dlc`), el host lee el `param.sfo` de cada `.pkg` y acepta el contenido adicional (`ac`) de `CUSA00900`. `sceAppContentGetAddcontInfoList` devuelve sus etiquetas como instaladas. Sin la carpeta, la lista sigue vacía.

| Prueba | Resultado |
|---|---|
| `trip.sh --check --warp --no-draw`, con DLC | `todo bien`; los `3` DLC, leídos al arrancar, al cargar y al viajar |
| Igual, con `BB_DLC=` | `todo bien`; lista vacía, como antes |
| El usuario, en una copia de `user-dream` | El mensajero del regalo, junto al tocón, da los dos sombreros, y los mensajeros los llevan |

Regresión: `newgame.sh`, `todo bien` (introducción en `40664` ms, un tramo por debajo de 29 fps, sin capturas negras). `trip.sh`, la primera vez, se quedó junto a la lápida sin viajar (`0` archivos de la clínica), como una pasada del #63; con DLC, `--check --warp --no-draw` sí viaja. Repetida, `todo bien` (`894` archivos de la clínica, `30,1` fps).

Lo que dicen los guiones del juego: la opción del regalo es el botón de acción `6025`, del evento `12105064` del Sueño. Sale si está encendido `6900`, `6901` o `6902` y ese regalo no se ha cogido; no mira la historia. El mensajero que da la entrada a The Old Hunters pide `6899` y dos indicadores más, que serán los de vencer a Vicaria Amelia. Sin una partida que llegue hasta ahí, la zona queda por probar.

### 2026-12-10 — Mapa del flujo del juego (#70)

`tools/flow/flow.py` lee el juego instalado y responde qué dispara algo y de qué depende, sin abrir el juego. Lectores propios, medidos con la 1.09: BND4, FMG, PARAMDEF y PARAM (las `65` tablas cuadran con su definición), EMEVD (con las copias que arranca cada `InitializeEvent`), conversaciones y MSB (nombre, posición y número de entidad). Del código toma las llamadas a las funciones que escriben y leen indicadores (`0x8013cfcc0` y `0x8013cfd80`, BB 1.09, `941f887a…5ae7`), con el número fijo o «base + variable». Índice y salida, en `~/bb-work/flow`.

| Índice | Cifra |
|---|---|
| Eventos / copias en marcha | `2290` / `5513` |
| Conversaciones / entidades de mapa | `271` / `85.002` |
| Referencias a indicadores | eventos `12.653`, parámetros `7.531`, conversaciones `2.478`, código `130` |

Prueba, la pregunta del #65: `flow.py text` con el texto de la opción del regalo da, sin más, el botón `6025`, la entidad y su sitio en el Sueño, el evento `12105064` con sus condiciones, y que `6900` lo escribe el código (`0x801fb556c`, `6900 + n`). `flow.py lot 10040` da el objeto de entrada a The Old Hunters y el evento que lo entrega (`12101028`); este pide `9801`, que solo leen los eventos: lo pondrá el código con un número calculado, que la herramienta aún no sigue.
### 2026-12-10 — Iconos de botones de Xbox (#64)

- **Dónde salen (BB 1.09, `941f887a…5ae7`):** los `20` iconos de botones (`KG_OK`, `KG_Cancel`, `KG_R_L`, `KG_R_U`, `KG_L1`–`R3`, `KG_LS`/`RS`, `KG_Start`, `KG_TP_L`/`R`, `KG_L_*`) viven en `menu/common.tpf.dcx` como texturas `32×32` BC7 (`DXGI_FORMAT_BC7_UNORM`, `1` mip, `1024` bytes, modo `13`). Los `.gfx` no incrustan imágenes; `69` menús los referencian y el eboot (`0x801ae62f0` y vecinas) y `menu.msgbnd.dcx` (incluido el aviso de acción `17300`) los insertan con `<img src='KG_...' vspace='-8'>`. En BB sigue la convención japonesa: `KG_OK` es círculo (`B`) y `KG_Cancel` es cruz (`A`).
- **DS3 PC (`1.15.2.0`, `ef5e07c5…498c`):** usa los mismos nombres `KG_*` en `/menu/01_common.tpf.dcx` con los iconos de Xbox (dejando `KG_PS4_*` sin usar) y formatea `<img src='img://%s' vspace='-8'>` en `0x140a675a0` → `0x140a670c0` → `0x140a64d90` (emparejada con BB `0x801ae7270`).
- **Implementación:** `host/src/icons.cpp` identifica los `15` `KG_*` específicos de PS4 (dejando intacta la cruceta `KG_L_*`) por su huella FNV-1a de `64` bits en `Dev_CreateTexture2D`, genera los `15` iconos de Xbox en el host (`128×128` con cadena completa de mips, `B8G8R8A8_TYPELESS` con vistas `UNORM` y `sRGB`, dibujados con Direct2D/DirectWrite sin assets externos) y `scaleform.cpp` sustituye la vista en vivo. Nueva opción `buttons = auto|xbox|ps4` en `settings.ini`, fila «Iconos de botones» en el menú del host y `--buttons auto|xbox|ps4` en línea de órdenes; `pad.cpp` expone `pad_kind()` para que `auto` elija Xbox con XInput y PS4 con mando de Sony o sin mando.

| Prueba (en worktree aislado, sin tocar la gráfica) | Resultado |
|---|---|
| `--selftest` | `35` comprobaciones, `0` mal |
| Viaje Sueño → clínica con `--check --warp --no-draw --buttons xbox` | `0` caídas, `894` archivos de la clínica, `30,0` fps, `0` avisos de `CHECK`, `0` tramos con dibujos saltados; `15/15` `KG_*` identificados y `15/15` iconos generados |
| Capturas en `--warp` (`Inventario`, `Sistema`, menú del host y cambio en vivo Xbox ↔ PS4) | `A: Aceptar`, `B: Volver`, `X: Mostrar`, `Y: Alternar estadíst.`, `❐: Controles`, y vuelta instantánea a iconos de PS4 al cambiar en el menú; `settings.ini` guarda `buttons = xbox` / `ps4` |

Pendiente al quedar libre la gráfica: `trip.sh`, `newgame.sh`, `install.sh` y comprobar `buttons = auto` con el mando de Xbox real.

### 2026-12-10 — Iconos de Xbox: el aviso de acción y el candado (#64, revisión del PR #72)

- **Lo que faltaba:** en una marca del usuario, el aviso de acción «Ver notas» seguía con la cruz de PS4. Ese fotograma no usa ninguna textura de `32×32`, así que la cruz no sale de `KG_Cancel`, sino de un atlas. Dos atlas BC7 de `menu/common.tpf.dcx` traen botones dibujados: el de `1024×512` del HUD (círculo, cruz y `L3`) y uno de `1024×1024` (círculo, triángulo y cruz). Se volcaron las `1363` texturas BC7/BC1 de 256 o más que carga el viaje Sueño → clínica y se buscaron discos de 20 a 34 píxeles: no hay ningún otro botón.
- **Arreglo:** `icons.cpp` reconoce los dos atlas por la huella FNV-1a de su nivel 0 destejido. La primera vez que hacen falta con iconos de Xbox, crea una copia con esos 6 recuadros recodificados en BC7 (modo 6), con el estilo de los originales: disco gris y letra en color, sin aro. Con aro, un bloque de modo 6 no da para tres colores. Medido con el decodificador de Pillow: sin aro, error medio de `0,13` a `0,53`; con aro, error máximo de `206` y manchas en el borde.
- **Candado:** `build_all()` dibujaba con Direct2D sobre una superficie de `g_dev` fuera de `g_imm_lock`, desde el hilo del juego. Ahora dibuja en un dispositivo WARP propio, que no toca el contexto inmediato. Cada icono se genera cuando se pide, de uno en uno. El aviso «15 de 15» contaba las veces que se veía un icono; ahora cuenta iconos distintos.

| Prueba | Resultado |
|---|---|
| `--selftest` | `35` comprobaciones, `0` mal |
| `trip.sh --check --warp --no-draw` | todo bien: `0` caídas, `894` archivos de la clínica, `30,0` fps; se reconocen los `15` `KG_*` y los `2` atlas |
| `trip.sh --buttons xbox` | todo bien: `0` caídas, `894` archivos, `29,9` fps, `0` tramos con dibujos saltados; WARP listo en `6` ms y los atlas en `16` y `5` ms; en la lápida, «A» en el aviso de acción |
| `newgame.sh --buttons xbox` (compilación anterior al círculo del segundo atlas) | todo bien: `362` s, `1` tramo por debajo de 29 fps, `0` con dibujos saltados, ninguna captura negra; en el creador, «A: OK» y «B: Return» |

Pendiente: `buttons = auto` con el mando real y los menús que el viaje no carga, como los `menu_knowledge_*`.

### 2026-12-10 — Capa de depuración: fps, tiempos y memoria encima del juego (#73)

Fila nueva en el menú del host, «Depuración», con tres valores: No, FPS y Completo. Se guarda en `settings.ini` (`overlay`) y, para las pruebas, se pasa con `--overlay 0|1|2`. Se dibuja con Direct2D arriba a la izquierda, encima de la imagen y debajo del menú. Con «FPS» se ven los fotogramas del último segundo y su tiempo medio. Con «Completo», además, una barra por cada uno de los últimos 240 fotogramas (de 0 a 50 ms, con una raya en lo que debería durar), el peor del segundo, los que pasan de 40 ms, los dibujos por fotograma, la memoria (en uso, privada y de la gráfica), los recursos vivos y lo que cuesta la propia capa. Las cifras las mide siempre `telemetry.cpp`; la capa solo las lee. Al principio se creaba cada fotograma la superficie de Direct2D sobre la imagen y eso costaba `1,66 ms`. Ahora se guarda de un fotograma al siguiente y se suelta antes de `ResizeBuffers`.

| Prueba | Resultado |
|---|---|
| `--selftest` | `35` comprobaciones, `0` mal |
| `trip.sh --check --warp --no-draw --overlay 2` | todo bien: `0` caídas, `894` archivos de la clínica, `29,9` fps; con WARP, la capa cuesta `11,2 ms` |
| `trip.sh --overlay 2 --buttons xbox` | todo bien: `0` caídas, `894` archivos, `30,0` fps; la capa, `0,37 ms` |
| Menú en vivo (`live.sh dream` y `step.sh`) | «Depuración» pasa de No a FPS y a Completo, y la capa sale en el momento; con la superficie guardada, `0,49`–`0,53 ms` |
| `newgame.sh --overlay 2 --buttons xbox` | todo bien: `372` s, `1` tramo por debajo de 29 fps, `0` con dibujos saltados, ninguna captura negra; la capa se ve en el título, los vídeos, el creador y el juego |

### 2026-12-10 — Menú de opciones: qué está activo y cuándo se aplica cada cosa (#75)

Al probar el PR #72, el usuario eligió 2560×1440 y siguió jugando a 1080 sin saberlo: la resolución solo cambia al volver a abrir el juego. Todo lo demás se aplica al momento. El anisótropo también, porque entra en la clave de la caché de muestreadores; el desenfoque, la aberración, el sonido, los iconos y la capa se miran en cada uso.

- Debajo de la tabla, una línea dice qué hace la fila elegida y cuándo se aplica, con el estado de ahora. Por ejemplo: «El juego se dibuja a 1920×1080 y se ve a 1280×720: lo estira Windows».
- Lo pendiente va en ámbar y lleva «al volver a abrir» al lado. Si «Escalado de la imagen» no hace nada (la ventana es del tamaño del juego), lleva «ahora no hace nada».
- Sí, en verde; No, en gris. «Iconos de botones» en Automático dice qué ha elegido: «Automático · Xbox».
- En la capa de depuración, el tamaño del juego, el de la pantalla y quién escala (`imagen 1920×1080 → 1280×720 (Windows)`). La resolución pendiente va en ámbar.

| Prueba | Resultado |
|---|---|
| `--selftest` | `35` comprobaciones, `0` mal |
| Menú en vivo (`live.sh dream` y `step.sh`) | Resolución a 2560×1440: en ámbar con «al volver a abrir», y la capa dice `al volver a abrir: 2560×1440`; escalado, iconos y depuración, con su explicación |
| `trip.sh --check --warp --no-draw --overlay 2` | todo bien: `0` caídas, `894` archivos de la clínica, `29,9` fps |
| `trip.sh --overlay 2 --buttons xbox` | todo bien: `0` caídas, `894` archivos, `30,0` fps |
| `newgame.sh --overlay 2 --buttons xbox` | todo bien |

Lo que vio el usuario en esa sesión va aparte: la niebla cortada en la zona de agua, en el #54, y los tirones del lobo a 60 fps, en el #74.

### 2026-12-10 — Resolución desde el menú principal, con reinicio (#77)

El usuario quería cambiar la resolución sin cerrar el juego. Cambiarla en marcha no ha salido: lo medido está en el #77 y sigue en el #78. Lo que queda, tal como lo decidió el usuario: lo que pide reiniciar solo se cambia en el menú principal y, al confirmarlo, el juego se reinicia solo.

- En partida, Resolución sale en gris con «solo en el menú principal». «En partida» quiere decir que se dibuja el mundo (el posproceso de YEBIS, `0x8021d5f80` en 1.09 `941f887a…5ae7`) y 5 s más; al volver al menú principal se libera sola.
- En el menú principal, al cambiarla dice «reinicia el juego». Con A, el juego sale sin cortar una escritura de la partida y se vuelve a abrir con la misma línea de órdenes y `--resolution` al final. Sin confirmar no se guarda: al salir de la fila o cerrar el menú vuelve a la que había.
- El preajuste no toca la resolución en partida.
- Un espía en la carga de zona (`0x80156fec0`) tiraba WARP al entrar en la partida (`D3D10Warp.dll+0xdc331`, en `GXRenderThread`). Con él, `3` caídas de `3`; sin él, y con `main`, todo bien. No se usa.

| Prueba | Resultado |
|---|---|
| `--selftest` | `35` comprobaciones, `0` mal |
| `trip.sh --check --warp --no-draw` | todo bien, `0` caídas |
| El usuario con la gráfica (`live.sh same open --settings`) | en partida, bloqueada; al volver al menú principal, libre; 2560×1440 y A: el juego se reinicia solo a 2560×1440 |
| El usuario, con el ejecutable instalado | en la pantalla de carga también sale bloqueada |

### 2026-12-11 — Con WARP, la prueba se caía al entrar en la partida (#80)

Salió al medir el #22: `FALLO 0xc0000005 en D3D10Warp.dll+0xdc331`, en `GXRenderThread`, justo después de `iconos: Direct2D sobre WARP listo`. Solo pasa cuando el juego elige iconos de Xbox: entonces los iconos del #64 preparan Direct2D sobre un dispositivo WARP propio, y el juego también corre sobre WARP. Con la gráfica no se ha visto.

No era la bandera `D3D11_CREATE_DEVICE_SINGLETHREADED`: sin ella se cae igual con `--buttons xbox`. Las pruebas sin la bandera que habían salido bien no llegaron a preparar Direct2D. Rodeo: con `--warp`, que solo se usa en las pruebas, los iconos no preparan Direct2D y los de Xbox no se dibujan.

| Prueba | Resultado |
|---|---|
| `live.sh zone 120 --check --warp --no-draw --buttons xbox`, ejecutable instalado | `1` caída |
| Lo mismo, sin la bandera | `1` caída |
| Lo mismo, con el rodeo | `0` caídas |
| `trip.sh --check --warp --no-draw --buttons xbox`, con el rodeo | todo bien |
| `--selftest` | `35` comprobaciones, `0` mal |

### 2026-12-11 — Mapa del flujo: los indicadores que el código calcula, vistos en marcha (#70)

Faltaban los indicadores que el código escribe con un número calculado: en el binario no se lee el número. Ahora se miden en marcha:

- `--trace-flags` (pruebas): un espía en `0x8013cfcc0` (BB 1.09, `941f887a…5ae7`), la función que escribe los indicadores, apunta cada (vuelta, indicador, estado) la primera vez en `out/flags-seen.tsv`.
- `flow.py seen ARCHIVO [NOMBRE]` lo junta en `~/bb-work/flow/seen.tsv`. `flow.py flag N` lo enseña como «escribe en marcha», con la llamada y su función, y el nombre de la prueba.

| Prueba | Resultado |
|---|---|
| `--selftest` | `35` comprobaciones, `0` mal |
| `trip.sh --check --warp --no-draw --trace-flags` | todo bien; `1128` escrituras distintas |
| `live.sh zone 120 --check --warp --no-draw --trace-flags` | `0` caídas; `1031` escrituras, todas ya vistas en el viaje (son de la carga de la partida) |
| Cobertura | de `1122` indicadores vistos, `841` no tenían quién los escribiera a la vista; `840` los escribe `0x801ab1f80` (por ejemplo, `94005500`) |
| `flow.py flag 6900` | sale lo de antes (`6900 + n`, `0x801fb556c`) y lo visto en marcha, con la misma llamada |

El `9801` que pide la entrada a The Old Hunters no aparece en estas pruebas. No está medido por qué: puede ser que no tenemos el DLC instalado (#65). Cuando se pruebe el DLC, con `--trace-flags` saldrá quién lo escribe.

### 2026-12-11 — Catálogo de qué dibuja cada shader (#83)

En el #54 se tiñeron candidatos a ciegas para la niebla cortada. A partir de ahora queda escrito:

- `docs/DRAWS.md`: lo medido de cada shader (qué dibuja, cómo se supo, issue), lo descartado y lo que solo se intuye por el nombre.
- `tools/shaders/frame.py VOLCADO|MARCA [--grep] [--all]`: los dibujos de un volcado con el nombre de cada shader. Probado con la marca `003104`.
- `host/test/tint.sh NOMBRE CLAVE:COLOR…`: el paquete teñido para `--shader-pak` en una orden. Probado con `010a0c00df505476:y`: `1 de 1 compilados`.
- La skill `ds3-compare` empieza mirando el catálogo.

### 2026-12-11 — #54: la niebla cortada en recto sobre el agua

BB 1.09 (`941f887a…5ae7`), `m24_01`, NVIDIA. Marca `003104` del usuario y pruebas en vivo con `--hitches` (una miniatura por segundo) y un detector de bordes horizontales rectos en la mitad derecha de abajo.

- **El corte:** en la captura, fila `968` de `1080`, el brillo baja de `47,4` a `44,6` de golpe. Ya está en el destino de lo transparente (`31d32880`), no lo pone el posproceso. La fila cambia con la cámara (`117`, `119`, `125` de `135`): no es un recorte fijo.
- **Qué lo dibuja (teñidos):** con el agua en azul, el corte sale encima del agua, en rojo y verde sin teñir (`B` fijo en `~223–227`). No es el agua, ni `GXFlver_Col_Fwd_[A]`, ni `ColDifSpcBumpDOL`, ni la hierba. Con las partículas teñidas, `GXFfxtessellateSoftTexture` llena la pantalla de verde: es la niebla. El primer tinte de partículas se dio por descartado a ojo y estaba mal: la niebla sale a ratos.
- **Por qué (orden de ejecución de las listas, marca `003104`):** el juego copia la profundidad (`282b6a60` → `31d48450`) en la lista `30`; el agua la escribe (`z11`) en la `40` y la `41`; la niebla se dibuja de la `41` a la `47`. Se desvanece contra la copia, que tiene el suelo de debajo del agua, y la prueba de profundidad la recorta contra la superficie del agua: el borde no se suaviza y queda una línea recta. El shader da `examen: igual` frente a DS3 PC. En el vídeo de PS4 del sitio, el mismo detector solo salta con la interfaz y bordes de la geometría.
- **Rodeo (`--fog-depth`, por defecto; `--no-fog-depth` lo quita):** a los dibujos que leen una copia de la profundidad sin escribirla se les da otra del host, rehecha la primera vez en cada lista y tras cada dibujo o borrado que escribe profundidad. La del juego no se toca, porque el agua la lee.
- **Resultado:** con el rodeo, `0` cortes en `237` s por la zona del agua (sin él, `3` en `~150` s). El usuario rodó y se movió por la zona y no lo ve. Autotest `35/0`; `trip.sh --check --warp --no-draw`: todo bien.
- **Contraprueba en el mismo sitio, con `--no-fog-depth`:** el corte vuelve (lo vio el usuario).
- **Coste:** a `60` fps, `59,9` por segundo con y sin el rodeo. Preparar el dibujo, `0,4–0,5 / 2,4–2,8` ms por fotograma (hilo principal / los demás) con él y `0,3–0,5 / 1,7–2,2` sin él, en escenas parecidas (`739` y `607` dibujos). El rodeo alcanza a `~500` dibujos por fotograma (luces y calcos también leen la copia) con `12–18` copias.
- **Aparte:** un parpadeo donde se para el personaje. Sale también sin el rodeo; queda en el #54, sin medir.

### 2026-12-11 — Menú de opciones para jugador y menú de debug interactivo (#76)

Se separan en dos menús independientes las opciones pensadas para cualquier jugador (`Back + Start` o `F1`, `host/src/menu.cpp`) y las herramientas de depuración interactiva (`L3 + R3` / `LS + RS` o `F2`, `host/src/debug.cpp`), con protección de la partida real (`host/src/savedata.cpp`).

- **Estructuras medidas en BB 1.09 (`941f887a…5ae7`, cruzadas con DS3 PC `1.15.2.0`, `ef5e07c5…498c`):**
  - `WorldChrMan` (`*0x80553e878`, `0x80154d7a0` ↔ DS3 PC `0x14060adf0`): `PlayerIns` en `+0x60`; bolsa de módulos en `*(*(*(player + 0x58) + 8) + 0x3b0)`. En `+0x68` (`SprjChrPhysicsModule`): rotación `float[4]` en `+0x1d0` (guiñada en `+0x1d4`), posición `float[4]` en `+0x1e0` y salto de muerte por caída en `+0x390` (`0x8018c1f10`). El teletransporte nativo que mueve a la vez al personaje y su proxy de Havok es la ranura virtual `+0x5f8` de `PlayerIns` (`0x801925310`). En `+0x20` (`SprjChrDataModule`): vida `+0xf8`/`+0xfc` (`0x801bfb2a0`), energía `+0x134`/`+0x138` (`0x8018bdb20`) y máscara por personaje `+0x200` (`0x801923fc0`).
  - Cámara y mapa (`0x80154d7a0`): eje Z de vista en `*(*(*0x80553b148 + 0x18) + 0x10) + 0x30`; mapa actual empaquetado (`mAA_BB_CC_DD`) en `*0x80553b120 + 0xa7c`; cámara de caída mortal en `*0x80553e878 + 0x68` (`0x801920510`).
  - `WorldChrManDbg` (`*0x80553e880`, `0x801920510`): los booleanos globales `0x80553e888`..`0x80553e895` (`PlayerNoDead`, `PlayerExterminate`, `AllNoStamina`, `AllNoMP`/`Arrow`/`MagicQty`, `PlayerHide`, `PlayerSilence`, `AllNoDead`, `AllNoDamage`, `AllNoHit`, `AllNoAttack`, `AllNoMove`, `AllNoUpdateAi`) siguen conectados en el `.text` comercial.
  - `SprjEventFlagMan` (`*0x80553b100`, guarda `*0x80553b0d8`): `SetEventFlag` `0x8013cfcc0` y `GetEventFlag` `0x8013cfd80` (con `1` bit). El gancho de `debug_install` se encadena antes de `flags_install` (`--trace-flags`, #70) y registra solo transiciones reales (`0 → 1` o `1 → 0`); `tools/flow/flow.py flags` exporta `6.946` etiquetas locales a `~/bb-work/flow/flags.tsv`.
- **Menú de Opciones (`Back + Start` / `F1`):** organizado en tres pestañas (`LB` / `RB`: `Pantalla`, `Imagen`, `Mando y juego`), con `Resolución` junto a `Modo de pantalla` (conservando el bloqueo en partida y reinicio desde el menú principal del #77 y las etiquetas del #75), vocabulario claro sin jerga técnica y superficie de Direct2D guardada entre fotogramas.
- **Menú de Depuración (`L3 + R3` / `F2`):** cabecera en vivo (mapa, `X, Y, Z`, ángulo, vida, energía y estado del guardado) y cuatro pestañas (`Posición` con empujones según la cámara, vuelo libre/noclip y `6` ranuras persistentes en `bookmarks.tsv`; `Jugador y mundo` con curación, inmortalidad, un golpe, energía/balas infinitas, sigilo e IA enemiga; `Eventos` con editor de `8` cifras por cruceta o teclado, conmutación `0 ↔ 1` y últimos cambios en vivo seleccionables; `Gráficos y partida` con congelación de guardado, capa de FPS, `water_bias`, `no_reflect_sky`, `fog_depth`, `idle_targets`, `all_visible`, marca #58 y volcado D3D11 cerrando antes el menú para capturar limpio). Todas las mutaciones del juego corren en el hilo principal (`h_task_run`).
- **Protección de partida:** `Congelar guardado` clona `<usuario>/savedata` a `OUT\savedata-frozen` y redirige ahí lecturas y escrituras (activa sola al tocar estado en `--play`, salvo que el usuario la apague).

| Prueba (en worktree aislado) | Resultado |
|---|---|
| `--selftest` | `45` comprobaciones, `0` mal (`0,42` s): retención de `100` ms en `L3 + R3` sin filtrar `R3` y aislamiento de `savedata` congelado verificados |
| En vivo en el Sueño (`--check --warp --no-draw`) | las `3` pestañas de Opciones y las `4` de Depuración verificadas en captura: empujones, vuelo libre (`X -9,20 Y -6,77 Z -19,40` → `X -17,33 Y -1,23 Z -27,99`), ranura `1` guardada y restaurada al centímetro, curación e interruptores de `WorldChrManDbg`, captura y conmutación `0 ↔ 1` del indicador `12100000` y `GUARDADO CONGELADO` |
| Viaje Sueño → clínica (`--check --warp --no-draw --buttons xbox --trace-flags`) | `todo bien`: `0` caídas, `894` archivos de la clínica (`m24_01_00_00`), `0` avisos de `CHECK`, `0` tramos con dibujos saltados y `1.130` líneas en `flags-seen.tsv` encadenando ambos ganchos |

### 2026-12-11 — Predicación de grupos de mallas: solo en Light Pre-pass, descartado (#24)

Análisis estático en BB 1.09 (`941f887a…5ae7`), DS3 PS4 (`74e0d5f3…7318`) y DS3 PC `1.15.2.0` (`ef5e07c5…498c`) de por qué `Gnm directo por fotograma` siempre daba `0` grupos en modo `3` o `4` y `0` llamadas a `gnm_predicate_on`:

- Solo `0x80224df10` saca predicados del depósito de `1.000` (`0x800e31820`, creado al arrancar en `0x80219e900` → `0x800e31510` → `0x8021675d0`) y emite grupos en modo `3` (`Begin`/`End`) y modo `4` (`SetPredication` incrustado en `0x802250690`), y únicamente cuando `render_ctx + 0x524 == 1` (con `0x80513acc5`, «Enable Predicated Rendering» en `0x8022b8280`, a `1`).
- `render_ctx + 0x524` copia `view + 0x68` («Shading Mode» en `0x8022c67b0`): `0` = `ForwardShading`, `1` = `Light Pre-pass`, `2` = `DeferredShading`. La escena principal corre en `DeferredShading` (`2`, fijado en `0x8022979b0` con la bandera `0x2000`) y las vistas secundarias usan `2` o `0`; en `0x8022c53e0` solo se elige `1` con `0x1000` sin `0x2000`, que ninguna vista activa.
- En DS3 PS4 (`0x8021dd290`, pareja de `0x80224df10`), From eliminó esa rama de `Light Pre-pass`.
- `CGDeviceContext::SetPredication` (`0x80216a770` ↔ DS3 PC `0x141921a70`) tiene `0` llamadores directos en BB 1.09; `0x801077570` y `0x801077600` solo se llaman desde `0x80216a770` y el modo `4` de `0x802250690`.

Cerrado sin cambios en el host: enganchar `CreatePredicate` solo crearía `1.000` `ID3D11Predicate` (`D3D11_QUERY_OCCLUSION_PREDICATE` con `D3D11_QUERY_MISC_PREDICATEHINT`, como DS3 PC `0x141930ad0`) sin uso en cada arranque, y el espía de `cg2.cpp` sigue activo por si alguna vez apareciera.

### 2026-12-11 — Panel de depuración y telemetría en tiempo real rediseñado (#88)

Se rehace `host/src/overlay.cpp` (junto con `telemetry.cpp`, `debug.cpp`, `menu.cpp` y `main.cpp`) para sustituir las etiquetas informales en minúscula del #73 por un panel técnico estructurado, con mayúsculas iniciales, alineación tabular y opción de esquina derecha para no tapar las barras de vida, energía y viales:

- **Modos (`overlay = 0..3` en `settings.ini`, Opciones, Depuración y `--overlay`):** `0` `Oculto`, `1` `Solo FPS` (barra compacta con indicador de estado, `FPS`, `ms` medios y `1% Low`), `2` `Completo (izquierda)` y `3` `Completo (derecha)`.
- **Métricas nuevas sin coste por fotograma (`LiveStats` + `debug_overlay_info`):** `1% Low FPS` y `P99` sobre la ventana de `250` fotogramas, tirones `>40 ms` del segundo y acumulados en la sesión, tiempo de sesión (`MM:SS` / `H:MM:SS`), uso de CPU del proceso (`GetProcessTimes`) e hilos activos del juego, memoria PS4 mapeada (`memory_guest_bytes`), VRAM dedicada y compartida (o `Software (WARP)`), vistas y listas D3D11 junto a texturas, búferes y shaders con separador de miles uniforme (`whole > 3`), mapa actual (`mAA_BB_CC_DD`), coordenadas `X, Y, Z` del jugador y estado de guardado/trucos activos.
- **Gráfica (0–50 ms, 250 fotogramas):** agrupa barras contiguas de la misma banda y altura para reducir llamadas a Direct2D, y añade guías de `16,7`/`33,3` ms y `40` ms con pastilla oscura detrás del texto para no chocar con picos altos.

| Prueba (en worktree y binario aislados) | Resultado |
|---|---|
| `--selftest` | `48` comprobaciones, `0` mal (`1,12` s), incluyendo cálculo de `P99`, `1% Low` y estado inicial de escena |
| Título y Sueño del Cazador (`--check --warp --no-draw --flip-mode 2`) | los modos `1` (`Solo FPS`), `2` (`Completo, izquierda`) y `3` (`Completo, derecha`) verificados en captura (`1920×1080 → 1280×720`): `m21_00_00_00 · -8,2, -6,5, -18,4`, `62` hilos activos, `4.911 MB` PS4, `71.285` búferes y `15.361` shaders sin recortes, `Guardado protegido` en verde, `0` avisos de `CHECK` y `0` caídas |

### 2026-12-11 — El tirón de los lobos del puente a 60 fps (#74)

BB 1.09 (`941f887a…5ae7`), Yharnam central, en el puente (`live.sh zone3`). Medido con las herramientas nuevas (`--chr-watch`, `--chr-spy`, `tools/chr/watch.py`).

- **Qué se ve:** a 60 fps los lobos que patrullan hacen un giro casi parado de 30 fotogramas (animaciones `602`/`603`): de `10` a `17` en 75 s por lobo. A 30 fps, `0`: giran andando (`202`/`203`).
- **Cadena, medida hacia atrás:** el giro lo lanza el grafo de Havok (`c1000.hkb`) cuando `MoveSpeedLevel` cae a `0` un fotograma (unas `145` veces en 80 s a 60, `0` a 30). Esa variable es la longitud de la palanca de la IA (`0x801a18bf0`), que queda a cero porque el punto objetivo (`controlador+0x1c0`, copiado en `0x80129042a` del gestor de rutas) cae encima del lobo. El gestor (`0x801234750`) copia el punto del seguidor de caminos (`+0xf8`, `+0xe0`, en `0x801234f35`), y el seguidor (`0x8012389d0`) lo pone a la posición del lobo cuando su dirección suavizada (`+0x210`) vale cero. Esa dirección la escribe `0x801dbc4c1`, en `0x801dbbd00`.
- **Causa (`0x801dbbd00`):** suaviza la dirección con un anillo de `30` entradas y suma una ventana de `N·(1/30)/dt` (`N` en `+0x250`, constante `0x804928e98`). DS3 PS4 (`0x801656b80`) tiene el mismo anillo sin el dt. A 30 fps la ventana no pasa de `29`; a 60 llega a `58`: la lectura (`+0x248`) se queda quieta mientras la escritura (`+0x24c`) avanza, y cada `30` fotogramas coinciden y la suma sale vacía. Con un gancho: `N 29`, `dt 16,67` ms, ventana `58`.
- **Arreglo (`route_ring_fix`, por defecto; `--route-ring-off` lo quita):** solo en ese caso la lectura avanza una casilla y se suman las `29` anteriores. A 30 no cambia nada.
- **Descartado:** la física de los personajes con el tiempo del fotograma (`0x80180df90`, `0x801811040`, `0x801811650`) y la IA en uno de cada dos fotogramas: sin efecto en el tirón, se quitan.

| Prueba | Resultado |
|---|---|
| 60 fps sin el arreglo (`p60`, 4234 fotogramas, 2 lobos) | `10` y `11` giros `602`/`603`; el punto cae encima `115` y `126` veces |
| 60 fps con el arreglo (`fix60`, 3034 fotogramas, 2 lobos) | `0` y `0` giros; el punto cae encima `4` y `8` veces (final de ruta) |
| 30 fps (`p30`, 2082 fotogramas) | `0` giros; el punto cae encima `10` y `7` veces |
| `trip.sh --check --warp --no-draw` | `todo bien` |
| `trip.sh` y `trip.sh --flip-mode 2` | `todo bien`, `29,9` y `60,0` fps (la primera vuelta a 60 no llegó a viajar, sin caídas; la segunda sí) |

### 2026-12-11 — 4K con la gráfica (#48, #45)

BB 1.09 (`941f887a…5ae7`), NVIDIA, con el montón de vídeo ya agrandado (LOG del 9-12).

| Prueba | Resultado |
|---|---|
| `trip.sh --resolution 3840x2160` | `todo bien`, `30,0` fps, `0` caídas |
| `trip.sh --check --resolution 3840x2160` | `todo bien`, `0` avisos del validador |
| `trip.sh --flip-mode 2 --resolution 3840x2160` | `todo bien`, `60,0` fps; el 99 % de los fotogramas por debajo de `23,9` ms (a 1080p, `18,6`); gráfica `3,2–3,4 GB` (a 1080p, `1,2–1,4`) |
| Sueño a 4K, captura a `3840×2160` | nítida, sin piezas a 1080p; las hojas con bordes de color en las esquinas salen igual a 1080p: es la aberración cromática del juego |
| `--selftest`, `trip.sh --check --warp --no-draw` | `48` comprobaciones, `0` mal; `todo bien` |

El menú de Opciones ofrece ahora `3840×2160 (4K)` en «Resolución».
### 2026-12-11 — Revisión del host (#94)

- `hook.cpp`: el desplazamiento de 4 bytes tras un SIB con base 5 y `mod` 0 se cuenta al copiar instrucciones; si se acaba el sitio de puentes (`0x30000`) o de datos (`0x10000`), `fatal` en vez de escribir fuera.
- `files.cpp`: cada archivo abierto se retiene (`shared_ptr`) mientras se lee o escribe, con su candado, y se cierra al soltarlo; `pread`/`pwrite` ya no mueven la posición compartida.
- `savedata.cpp`: icono nulo, `ERR_PARAM`; al reiniciar por la resolución no se repite `--resolution`.
- `--chr-spy`: se vuelve a armar cada `600` fotogramas, para los hilos nuevos (antes solo vigilaba los que había al armarlo), en el primer enemigo que anda; `--chr-spy-at R:OFF,…` elige los campos.

| Prueba | Resultado |
|---|---|
| `--selftest` | sin fallos |
| `trip.sh --check --warp --no-draw` | `todo bien`, `0` caídas |
| `trip.sh` | `todo bien`, `30,0` fps |
### 2026-12-11 — Prueba larga, quieto, a 4K y 60 fps (#16)

`live.sh zone3 14700 --cheats noattack,nodead --flip-mode 2 --hitches --resolution 3840x2160`, con el personaje quieto en el puente. El usuario la dio por buena a las `2 h 50 min` (`10.191` s) y cerró la ventana; salida limpia, `0` errores en el registro.

| Tramo | fps | Memoria privada | Gráfica | Búferes |
|---|---|---|---|---|
| Minutos 1–11 | `59,94` | `11.132` MB | `3.166` MB (carga) | — |
| Desde la media hora | `60` | `11.100`–`11.194` MB, sin crecer | `1.999` MB, fija | `72.119`, fijo |
| Últimos 10 min | `59,78` | `11.132` MB | `1.999` MB | `72.119` |

`58` de `10.132` segundos por debajo de `58` fps. La memoria compartida de la gráfica pasó de `262` a `287` MB entre la hora 1 y la 1 h 30, y luego no se movió. Falta la prueba en movimiento (`host/test/endurance.sh`), de madrugada. Datos en `~/bb-work/host/out-test/endurance-4k-60.csv`.

### 2026-12-11 — Prueba en movimiento, corta (#16)

`host/test/endurance.sh` (`MINUTES=12`, `1080p`, `30` fps): del Sueño a la clínica una vez y, en cada vuelta, hacia la bestia con golpes y volteretas hasta morir; telemetría en la lámpara al reaparecer. La lámpara no se usa: tras cuatro intentos (acercarse, «Sí» en «¿Regresar al sueño del cazador?»), la posición y la cámara cambian entre llegar del Sueño y reaparecer, y no sale fiable. Rodeo anotado en el #16.

| De la vuelta 3 a la 9 | Por vuelta |
|---|---|
| Memoria privada | `+60,8` MB (`8.754` → `9.119`) |
| Memoria del juego (PS4) | `0` (`4.911` MB) |
| Gráfica, búferes, shaders | `0` |
| Texturas, vistas | `−4`, `−1` |

`9` vueltas sin fallos; un tirón de `372` ms en la vuelta 8. La memoria privada que crece es del host, no del juego: la prueba de madrugada dirá si se estabiliza.
