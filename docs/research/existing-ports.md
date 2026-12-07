# Ports existentes de Bloodborne (comprobado el 2026-12-05)

Datos sacados de los README y del código de cada repositorio con `gh api`; las cifras de bbhost se volvieron a comprobar el 2026-12-06. Sirven para contrastar cifras, **no como base** del proyecto (decisión en `docs/LOG.md`).

## Repositorios

| Repositorio | Licencia | Último push | Cómo resuelve la GPU |
|---|---|---|---|
| [deadinside28/bloodborne_pc](https://github.com/deadinside28/bloodborne_pc) (bbport) | GPL-2.0 | 2026-10-28 | Procesador de comandos PM4, renderizador y traductor de shaders propios, que partieron de los de shadPS4 y se reescribieron. El eboot se convierte offline en una imagen de memoria |
| [Mrsuss60/bloodborne_pc_windows_port](https://github.com/Mrsuss60/bloodborne_pc_windows_port) | GPL-2.0 | 2026-11-30 | Fork de bbport para Win32. Su README dice que la emulación de GPU y la traducción de shaders las hace shadPS4 |
| [HatsyRei/bloodborne_pc_windows_port](https://github.com/HatsyRei/bloodborne_pc_windows_port) | GPL-2.0 | 2026-11-17 | Fork de Mrsuss60, sin estrellas ni cambios relevantes |
| [droogie/bbhost](https://github.com/droogie/bbhost) | GPL-3.0 (+ excepción para DLSS/FSR/XeSS) | 2026-11-17 (commit `daea6d0947`) | Se engancha a la capa gráfica de From (GX): cada draw sale de los objetos del motor. Shaders GCN → SPIR-V estructurado → HLSL → DXC |
| [bloodborne-native/bloodborne-recomp](https://github.com/bloodborne-native/bloodborne-recomp) | GPL-2.0 | 2026-11-30 | Recompilación estática a C, pensada para Apple Silicon |
| [bloodborne-native/bloodborne-runtime](https://github.com/bloodborne-native/bloodborne-runtime) | GPL-2.0 | 2026-12-01 | Renderizador derivado de shadPS4, sobre Metal |
| [bloodborne-native/bbcpu](https://github.com/bloodborne-native/bbcpu) | MPL-2.0 | 2026-11-30 | CPU x86-64 dentro de un proceso arm64 (intérprete y JIT) |

Todos piden el eboot 1.09 descifrado. bbhost publica su `sha256`: `941f887a562aae054fac35af8cc8f27cf075f3d4cc2e029fb5ae2a663aaa5ae7`, que es el de nuestro ELF reconstruido.

## bbhost en detalle

- **No usa código de shadPS4.** `third_party/` lleva DLSS, DXC, FidelityFX, ImGui, LibAtrac9, Monocypher y un puente de upscalers. `CONTRIBUTING.md` prohíbe pegar código de otros proyectos: shadPS4 solo sirve como referencia de datos. Las ~40 menciones en el código son datos de referencia, comparaciones de comportamiento o compatibilidad (formato de parches, carpeta `CUSA00900-UPDATE`, cabecera de red).
- Reimplementa las 660 funciones de sistema que el juego enlaza. Nuestro inventario cuenta `661` relocalizaciones `JUMP_SLOT`.
- Reescribe el TLS en `17.127` puntos, la misma cifra de `mov %fs:0x0` de nuestro inventario.
- Su documentación (`docs/rendering.md`) dice que DS3 PC pone D3D11 bajo la misma capa GX que bbhost lleva a Vulkan.
- **Sigue emulado** según su propia documentación:
  - etiquetas y fences, mediante un procesador de comandos PM4;
  - la memoria visible por la GPU se importa entera a Vulkan: en GPU dedicada fija 4-5 GiB de memoria del sistema;
  - compilación de pipelines la primera vez que se ve un sitio;
  - la identidad de parte de los recursos, deducida vigilando escrituras en memoria.
- Funciones de BB reescritas como código fuente: 203 en su lista y 316 tomadas en total, de unas 169.000.

## Las tres conversaciones de asesoría iniciales

| Afirmación | Comprobado |
|---|---|
| El port de Windows es de HatsyRei | Es un fork sin actividad del de Mrsuss60 |
| bbhost es lo más cercano a reconstruir el juego | Cierto |
| La recompilación estática no aporta en un PC x86-64 | Cierto: `bloodborne-recomp` y `bbcpu` existen para Apple Silicon |
| DS3 aporta poco o «no da receta» | **Falso**: ver la evidencia de `docs/LOG.md` (`NS_SPRJ`, RTTI, 2.551 shaders de YEBIS emparejados) |
| Las cifras de `bloodborne-recomp` (99,9 % de funciones…) | Desactualizadas a fecha de la comprobación |
