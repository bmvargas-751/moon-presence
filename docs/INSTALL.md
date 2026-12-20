# Instalar y configurar Moon Presence

Bloodborne en PC con **tu propia copia** del juego. El instalador no trae nada del juego: lo prepara a partir de lo que le das.

**Hace falta:** Windows 10 u 11 de 64 bits, una tarjeta gráfica con DirectX 11 y un mando de Xbox o compatible.

## Lo que necesitas: tres cosas

| | Qué es | ¿Obligatorio? | Cómo lo comprueba el instalador |
|---|---|---|---|
| **1. El juego** | La carpeta de Bloodborne (`CUSA00900`) volcada de tu PS4: `eboot.bin`, `sce_module/`, `sce_sys/` y `dvdroot_ps4/` | Sí | Que estén esas carpetas y que el `eboot.bin` esté descifrado |
| **2. La actualización 1.09** | La carpeta de la actualización volcada de tu PS4 (la de la versión 1.09). Si tu carpeta del juego ya es la 1.09, no hace falta | Sí, si el juego no es ya la 1.09 | Que el `eboot.bin` que queda, el de la actualización si la das, sea el de la 1.09 (`941f887a…5ae7`) |
| **3. Los DLC** | Los `.pkg` de The Old Hunters y de los sombreros de los mensajeros | No | Que sean de Bloodborne (`CUSA00900`), por su ficha |

### Por qué cada una

- **El juego:** el `eboot.bin` es el código del juego, y el port lo ejecuta tal cual. En la consola viene cifrado: por eso tiene que ser un volcado, ya descifrado. `sce_module/` son las librerías que trae el juego, `sce_sys/` su ficha, su fondo y su icono, y `dvdroot_ps4/` todo el contenido: mapas, modelos, texturas, sonido y shaders.
- **La actualización:** el port está hecho para la 1.09 exacta. Sus arreglos van a direcciones concretas de ese `eboot.bin`: con otra versión el juego se rompe. La 1.09 trae además el contenido de The Old Hunters.
- **Los DLC:** sus `.pkg` son licencias de 1 MB, sin contenido. Sirven para que el juego sepa que los tienes: abre la zona de The Old Hunters y da el regalo de los mensajeros. El contenido ya viene en la actualización.

### Lo que no vale

- **Los `.pkg` del juego o de la actualización tal como se descargan de la tienda.** Están cifrados para tu consola, y descifrarlos no entra en el proyecto. Hace falta el volcado en carpeta.
- **Otra versión que no sea la 1.09.**
- **Copias que no sean tuyas.**

## Paso a paso

1. Abre `MoonPresence.exe`, el que bajaste. Windows puede avisar de que es un programa sin firmar: «Más información» → «Ejecutar de todas formas».
2. **Juego:** elige o arrastra la carpeta `CUSA00900` del juego.
3. **Actualización 1.09:** elige la carpeta de la actualización si tu volcado no es ya la 1.09.
4. **DLC (opcional):** elige la carpeta donde están sus `.pkg`, o añádelos más tarde desde el lanzador.
5. **Ajustes iniciales y destino:** puedes dejar ya elegidos `1080p / 1440p / 4K` y `30 / 60 FPS`, y la carpeta donde instalar (unos 2 GB; el juego original no se duplica, se lee de su carpeta).
6. **Instalar:** empaqueta el código del juego, traduce sus shaders y los compila para tu tarjeta gráfica en un par de minutos.
7. **Dos accesos directos:** en el Escritorio y en el menú Inicio quedan:
   - **Bloodborne:** abre el juego directamente con su icono.
   - **Moon Presence:** abre el lanzador completo para configurar opciones, DLC y partidas.

## El lanzador Moon Presence

Puedes manejarlo con ratón, teclado (`Enter` para jugar, `Ctrl + Tab` para cambiar de sección) o con el mando (`LB / RB` para cambiar de sección, cruceta para ajustar y `Start` para jugar):

- **Ajustes:** resolución (`1920×1080`, `2560×1440` o `3840×2160`, aplicada al arrancar sin necesidad de reiniciar el juego), `FPS` (`30` o `60 FPS`), modo de pantalla (`Sin bordes` o `Ventana`), escalado (`Estándar` o `Nítido`), calidad (`Original PS4` o `Alta`), filtro anisotrópico (`4x / 8x / 16x`), desenfoque de movimiento, aberración cromática, iconos del mando (`Automático / Xbox / PlayStation`), monitor, sonido en segundo plano y búsqueda de actualizaciones. Todo se guarda en el mismo `settings.ini` que el menú interno del juego (`Back + Start` o `F1`).
- **Archivos y partidas:** copias de seguridad de tus partidas en un clic (`backups\`, con restauración segura), añadir o cambiar DLC (con el botón o arrastrándolos a la ventana) y reubicar la carpeta `CUSA00900` sin volver a compilar shaders, ver `out\run.log`, reparar o desinstalar.

## Actualizar

Cuando sale una versión nueva, al abrir **Bloodborne** o **Moon Presence** te la ofrece antes de jugar: actualiza en unos segundos sin tocar tus partidas, tus respaldos ni tus ajustes, y solo vuelve a compilar shaders si esa versión los cambia. Las instalaciones anteriores (*The Hunter's Dream*) migran solas al actualizar, sustituyendo el acceso antiguo por **Bloodborne** y **Moon Presence**.

**Si el juego no se abre:** abre **Moon Presence** (`Setup.exe` en su carpeta) → `Archivos y partidas` → `Reparar`. Si fue Microsoft Defender, que a veces toma por un virus los programas sin firmar, lo verás en Seguridad de Windows → Historial de protección.

## Desinstalar

Abre «Uninstall» en la carpeta instalada, usa `Archivos y partidas` → `Desinstalar…` en **Moon Presence**, o hazlo desde Windows: Configuración → Aplicaciones → Aplicaciones instaladas. Tu copia del juego y tus DLC no se tocan. Las partidas (`user\`), sus copias de seguridad (`backups\`) y los ajustes (`settings.ini`) se conservan si mantienes la casilla marcada.
