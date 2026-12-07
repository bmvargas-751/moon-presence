# Hallazgos

Lo que se sabe del motor y de los archivos. Las cifras y las pruebas, en `docs/LOG.md`; el mapa de métodos, en `docs/engine-map.md`.

## Hallazgos clave

- **El juego exige punteros de 40 bits y condiciones sin despertares de más** (detalle en `docs/LOG.md`, fase 3).
- **La costura del port es `CoreGraphics2` (`DLCG2`), no GXBS.** GX la llama con llamadas directas y cada plataforma trae su implementación: D3D11 en PC, Gnm en PS4. DS3 PC y DS3 PS4 llevan la misma versión (`v1.13.10`); BB, la `v1.7.18`. Sus métodos siguen a D3D11 uno a uno.
- **YEBIS de BB ya habla D3D11**, sobre una capa D3D11 → Gnm que va dentro del eboot.
- Fuera de `CoreGraphics2` usan Gnm: YEBIS con su capa, Scaleform y 9 funciones sueltas de GX y del juego.
- **DS3 es código de BB portado por From:** el código de juego de DS3 PC vive en `NS_SPRJ` (1.631 clases); `SPRJ` es el proyecto de BB (`SPRJ_ps4_Master_LTO.elf`). DS3 es `FDP_ps4_Master_LTO.elf`.
- **Solo DS3 PC tiene nombres del motor:** 5.179 clases con espacio de nombres (capas gráficas `GXBS` 173, `GXSR` 115, `GXFFX` 42, `GXSG` 31, `GXVFX` 22). Los eboot de PS4 solo traen RTTI de FMOD.
- **Anclas entre compiladores:** BB comparte 30.186 cadenas con DS3 PC y 301 nombres de archivos `.cpp`.
- **Shaders de YEBIS:** el mismo archivo `TexUtil_D3D11` en BB y DS3 PC, con los mismos 2.551 nombres. El tamaño del código se mueve igual: Spearman `0,935` frente a `~0` en el control; `93,8 %` de las variantes de una familia en el mismo orden frente a `~50 %`. Comparar nombres de constantes **no discrimina** (control: 21 %), y se descartó.
- Ejecutables: BB con SDK `2.00`, DS3 PS4 con SDK `4.00`. BB tiene 701 imports (661 funciones enlazadas); 640 también están en DS3 PS4. Cero SSE4a. 17.127 lecturas TLS `mov %fs:0x0`.
- Datos: los mismos formatos en BB y DS3 (BND4/BHF4/BDF4, DCX `DFLT`, FLVER, TPF, MSB, FMOD FSB5 + FEV, Scaleform, Havok). Los shaders de escena se empaquetan distinto: `shaderbnd` en BB, `shaderbdlebnd` en DS3.
- DS3 PC importa D3D11, DXGI, XInput 1.3, FMOD Ex (`fmodex64`, `fmod_event64`), Bink, Steam y `D3DCOMPILER_43`. Lleva SteamStub (sección `.bind`) y una segunda `.text` de 9 MB.

## Al tocar los gráficos

- **Los métodos `Set*` vacíos no bastan:** muchos están incrustados en quien los llama. El estado se lee de `GuestState` (contexto + `0xB730`) en el momento de dibujar; la tabla de campos está en `docs/LOG.md`.
- **Nada de perseguir caídas de la GPU a base de arranques:** más de 100 el 2026-12-07 sin resolverla; `--check` la encontró en 4, sin tocar la gráfica.
- **Líneas finas de color en algunos bordes:** aberración cromática y `DLAA` del propio juego.

## Formatos descubiertos

- **SELF de los volcados:** firma falsa, segmentos en claro. Los datos de `PT_SCE_LIBVERSION` van pegados al final del archivo, tras el tamaño que declara la cabecera SELF; sin ellos el hash del ELF no coincide.
- **Archivo `TexUtil_D3D11` dentro de los ejecutables:** registros de 256 bytes (nombre[224], desplazamiento[16] y tamaño[16] en decimal ASCII). Los datos empiezan justo al final de la tabla y los desplazamientos son contiguos desde 0. Delante de la tabla hay un texto de parámetros (`nombre,n,n` por línea).
- **`FXOR` (BB):** cabecera `FXOR`, u32 0, u32 tamaño total. Lleva 2 programas GCN por shader de píxeles y 3 por shader de vértices, cada uno con su pie `OrbShdr`: un byte de versión (7) y luego un u32 cuyos bits 8-31 son la longitud del código. Después va la reflexión con nombres (`__GLOBAL_CB__`, `atex2D_Texture[n]`…).
- **Pendiente sin resolver:** la tabla de ranuras de entrada antes de `OrbShdr`. Dos lecturas supuestas dieron basura; no adivinar, buscar referencia.

## Mapa del motor (fase 2b)

Hecho (detalle y cifras en `docs/LOG.md`, entrada «Fase 2b: preparación»):

- ~~Steamless~~: no hace falta. El `.text` principal de DS3 PC está en claro; solo `.bind` y la segunda `.text` están cifradas.
- ELF de PS4 en Ghidra: GhidraOrbis no llega a 12.2; `tools/ghidra/ps4flat.py` los convierte y Ghidra los importa sin extensiones. Imports con nombre: 701/701 (BB), 779/779 (DS3 PS4).
- Scripts de exportación (`ExportFeatures.java`, `ExportVirtualCalls.java`), tabla COM (`comvtbl.py`), clasificador de llamadas a D3D11 (`d3dcalls.py`) y emparejador (`gxmap.py`), con sus pruebas.

Hecho también (entrada «análisis de los ELF de PS4 y emparejamiento DS3 PS4 ↔ BB» de `docs/LOG.md`):

- DS3 PS4 y BB analizados en Ghidra con todas las funciones de `.eh_frame` (`CreateFunctions.java` como `-preScript`) y exportados a `~/bb-work/<juego>/export/`.
- DS3 PS4 ↔ BB: `32.183` pares en `~/bb-work/map/ps4-bb/` (reglas de orden y de forma de vtables), con precisión medida del 95–99 % (`--holdout 0.2`).
- El fondo del camino de dibujo de BB: 15 funciones que escriben paquetes `DRAW*`/`DISPATCH*` en `0x10740a0`–`0x1074e80` y `0x108a350`–`0x108a410`.

Hecho también (entrada «La costura es `CoreGraphics2`» de `docs/LOG.md`): backend de BB emparejado con DS3 PC y mapa directo DS3 PC ↔ BB en `~/bb-work/map/pc-bb/` (`10.574` pares, precisión medida del 97 %). Emparejar los métodos virtuales de GXBS ya no hace falta.
