# Instalar The Hunter's Dream

Bloodborne en PC con **tu propia copia** del juego. El instalador no trae nada del juego: lo prepara a partir de lo que le das.

**Hace falta:** Windows 10 u 11 de 64 bits, una tarjeta gráfica con DirectX 11 y un mando de Xbox o compatible.

## Lo que necesitas: tres cosas

| | Qué es | ¿Obligatorio? | Cómo lo comprueba el instalador |
|---|---|---|---|
| **1. El juego** | La carpeta de Bloodborne (`CUSA00900`) volcada de tu PS4: `eboot.bin`, `sce_module/`, `sce_sys/` y `dvdroot_ps4/` | Sí | Que estén esas carpetas y que el `eboot.bin` esté descifrado |
| **2. La actualización 1.09** | La carpeta de la actualización volcada de tu PS4 (la de la versión 1.09). Si tu carpeta del juego ya es la 1.09, no hace falta | Sí, si el juego no es ya la 1.09 | Que el `eboot.bin` que queda, el de la actualización si la das, sea el de la 1.09 (`941f887a…5ae7`) |
| **3. Los DLC** | Los `.pkg` de The Old Hunters y de los sombreros de los mensajeros | No | Que sean de Bloodborne (`CUSA00900`), por su ficha |

### Por qué cada una

- **El juego:** el `eboot.bin` es el código del juego, y el port lo ejecuta tal cual. En la consola viene cifrado: por eso tiene que ser un volcado, ya descifrado. `sce_module/` son las librerías que trae el juego, `sce_sys/` su ficha y su icono (el del acceso directo), y `dvdroot_ps4/` todo el contenido: mapas, modelos, texturas, sonido y shaders.
- **La actualización:** el port está hecho para la 1.09 exacta. Sus arreglos van a direcciones concretas de ese `eboot.bin`: con otra versión el juego se rompe. La 1.09 trae además el contenido de The Old Hunters.
- **Los DLC:** sus `.pkg` son licencias de 1 MB, sin contenido. Sirven para que el juego sepa que los tienes: abre la zona de The Old Hunters y da el regalo de los mensajeros. El contenido ya viene en la actualización.

### Lo que no vale

- **Los `.pkg` del juego o de la actualización tal como se descargan de la tienda.** Están cifrados para tu consola, y descifrarlos no entra en el proyecto. Hace falta el volcado en carpeta.
- **Otra versión que no sea la 1.09.**
- **Copias que no sean tuyas.**

## Paso a paso

1. Abre `Setup.exe`. Windows puede avisar de que es un programa sin firmar: «Más información» → «Ejecutar de todas formas».
2. **Juego:** elige la carpeta `CUSA00900` del juego.
3. **Actualización:** elige la carpeta de la actualización 1.09, o marca «mi juego ya es la 1.09».
4. **DLC:** elige la carpeta donde están sus `.pkg`, o sáltalo.
5. **Dónde instalar:** la carpeta del port (necesita unos 2 GB). El juego no se copia: se lee de donde está.
6. **Instalar:** el instalador empaqueta el código del juego, traduce sus 7.000 shaders y los compila para tu tarjeta gráfica. Tarda unos minutos, con barra de progreso. Si se corta, se vuelve a abrir y sigue.
7. **Accesos directos:** en el escritorio y en el menú Inicio. Las opciones (pantalla, resolución, 30 o 60 fps) están dentro del juego: Back + Start en el mando, o `F1`.

## Actualizar

Cuando sale una versión nueva, al abrir el juego aparece una ventana: «Actualizar y jugar» descarga unos 7 MB, cambia el programa y abre el juego; «Jugar sin actualizar» lo abre como está. No toca las partidas ni los ajustes, y solo compila shaders si esa versión los cambia. Si dices que no, queda un aviso en el menú principal y «Actualizar el juego» en Opciones (Back + Start, o `F1`). Para que no pregunte: Opciones → «Avisar de versiones nuevas».

**Desde la 0.2.0**, que aún no tiene esa ventana: el aviso sale en el menú principal, y se actualiza desde Opciones.

**Desde la 0.1.0**, que aún no avisa: baja el `Setup.exe` nuevo, ábrelo y pulsa «Actualizar». Es solo esa vez.

**Si el juego no se abre:** abre el `Setup.exe` de su carpeta y pulsa «Reparar». Si fue Microsoft Defender, que a veces toma por un virus los programas sin firmar, lo verás en Seguridad de Windows → Historial de protección.

## Desinstalar

Abre el `Setup.exe` de la carpeta del port y pulsa «Desinstalar…», o hazlo desde Windows: Configuración → Aplicaciones → Aplicaciones instaladas. Tu copia del juego y tus DLC no se tocan. Las partidas y los ajustes, que están en la carpeta del port, se conservan si no quitas la marca: al volver a instalar en esa carpeta siguen ahí.
