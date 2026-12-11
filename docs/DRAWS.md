# Qué dibuja cada shader

Catálogo de lo **medido** (#83): qué se ve en pantalla de cada shader, cómo se supo y en qué issue. Antes de teñir a ciegas, mirar aquí. Después, anotarlo aquí, también lo descartado.

- Claves: las 16 cifras del PS en los volcados del host (BB 1.09, `941f887a…5ae7`). `python3 -I tools/shaders/frame.py VOLCADO --grep TEXTO` las da con su nombre.
- Teñir: `host/test/tint.sh NOMBRE CLAVE:COLOR…` y luego `live.sh … --shader-pak`.
- «Por el nombre» quiere decir que no está medido: solo es una pista.
- Lo que sale a ratos no se mide a ojo: `--hitches` deja una miniatura por segundo en `out-test/timeline` y se miran todas. Un tinte opaco tapa la forma (la niebla llena la pantalla); con `CLAVE:COLOR:a`, `tint.sh` conserva la transparencia del shader.

## Medido

| Shader (PS) | Clave | Qué dibuja | Cómo se midió | Issue |
|---|---|---|---|---|
| `GXFlver_WaterBumpTri_WatDpt`, `GXFlver_WaterBumpTri_FwdSdw` | `03090c00621002e3` (FwdSdw) | El agua de `m24_01`. Lee el reflejo en `t54` (960×540), la refracción en `t55`, la profundidad en `t56` y la interacción en `t57` | Volcado y comparación con DS3 (`examen: igual`) | #54 |
| `GXFlver_WaterBumpTriInteraction_WatDpt` | `03090c007a2a8da2` | El agua con interacción (ondas del personaje) | Volcado | #54 |
| `GXFlver_WaterBumpTri_FwdSdw` | `03090c00621002e3` | En `m24_01`, todo el suelo encharcado. Escribe profundidad (`z11`) | Teñido de azul: cubre el suelo | #54 |
| `GXFfxtessellateSoftTexture` | `00060c009865c971` (con HS) | La niebla: carteles enormes, teselados, que se desvanecen contra una copia de la profundidad (`t3`). En `m24_01` llenan la pantalla cuando el personaje está dentro | Teñido de verde, vigilado con `--hitches` | #54 |
| `GXFlver_Col_Fwd`, `GXFlver_Col_FwdSdw_[A]` | — | El cielo, también en el reflejo plano del agua (pase con `VC_ClipPlane`). En ese pase no se dibuja por un rodeo; `--reflect-sky` lo deja | Volcado y rodeo | #54, #59 |
| `GXFfxtexture` | `00050c008ddf2c83` (VS `02030c001134804d`) | Las ondas del agua en `R16G16` de 960×540, y el anillo blanco al rodar en el agua | Teñido de cian: el anillo sale como un disco de ocho lados | #54 |
| `gxposteffect/fxaa.vpo` + `DLAA.ppo` | `01050c00a9ac1fda` | El antialiasing de la imagen final. Lee con un rectángulo cuyas coordenadas guarda el juego | Volcado y DS3 (`examen: igual`) | #77, #78 |

## Descartado

| Qué se buscaba | No es | Cómo se midió | Issue |
|---|---|---|---|
| El anillo blanco a media altura en el agua | `GXFlver_Col_Fwd_[A]`, `GXFlver_Col_FwdSSdw` | Teñidos: el anillo sigue blanco | #54 |
| La niebla del suelo cortada por una línea recta, en `m24_01` (marca `003104`) | `GXFlver_Col_Fwd_[A]`, el agua (`GXFlver_WaterBumpTri*`), `GXFlver_ColDifSpcBumpDOL_FwdSdw_[A]`, la hierba (`GXFlver_GrassSpcBump_*`) | Teñidos; el corte sale encima del agua azul, en rojo y verde sin teñir. La niebla era `GXFfxtessellateSoftTexture` (arriba) y el corte venía de la profundidad con que se desvanece (`--fog-depth`, #54) | #54 |
| (Primer intento, mal medido) | `GXFfxtessellateSoftTexture` (`00060c009865c971`), `GXFfxsoftTexture` (`00060c00b64c225e`), `GXFfxsoftTextureGlowD` (`01060c00b3ab8d89`), `GXFfxtessellateSoftTextureGlowD` (`01060c0069c429d7`), `GXFfxtexture` (`00050c008ddf2c83`) | Teñidos; el usuario no vio la niebla de ningún color. Error de medida: la niebla sale de repente y no apareció mientras miraba. Teñida otra vez y vigilada con `--hitches`, la niebla es la de `tessellateSoft` | #54 |

## Por el nombre, sin medir

| Shader | Pista |
|---|---|
| `Filter\GXLightAcc_*` | Luces diferidas. También a 960×540, con recortes en baldosas de 128×128 |
| `EmissiveToGlowPS`, `Sample13WeightforGlow*` | El brillo (glow) |
| `DepthScale2x2OutputDepth`, `DepthScale2x2_Direct` | Reducción de la profundidad a media y a cuarta resolución |
| `ColorGrading` | La corrección de color final |
