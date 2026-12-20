# Moon Presence

Port nativo de Bloodborne 1.09 (PS4) a PC, sin emulador: el código del juego corre en Windows y los gráficos van por DirectX 11.

> Proyecto de fans, sin relación con FromSoftware ni Sony. **No incluye el juego**: hace falta tu propia copia, volcada de tu PS4.

## Qué funciona

Se juega entero, de principio a fin: el juego, **The Old Hunters** y las **mazmorras del cáliz**. A 30 o 60 fps, en 1080p, 1440p o 4K, con sonido, mando, guardado y lanzador propio.

Pendiente: el **online** (mensajes, manchas de sangre, cooperativo e invasiones). Fallo conocido: en la segunda fase de la Reina Yharnam, a sus copias les desaparece el vestido.

## Jugar

1. Baja `MoonPresence.exe` de la [última versión](https://github.com/bmvargas-751/moon-presence/releases/latest).
2. Sigue la [guía](docs/INSTALL.md): le das la carpeta de tu juego y lo prepara todo. Tarda unos minutos.

**Hace falta:** Windows 10 u 11 de 64 bits, una gráfica con DirectX 11 y un mando de Xbox o compatible. Probado en NVIDIA; en AMD e Intel, todavía no.

Al instalar quedan dos accesos directos: **Bloodborne**, para entrar directo al juego, y **Moon Presence**, el lanzador con los ajustes, el respaldo de partidas y las actualizaciones. Cuando sale una versión nueva, el juego avisa y se actualiza con un botón.

## Controles propios del port

| Botón | Qué hace |
|---|---|
| L3 + R3 (las dos palancas) o `F1` | Opciones: pantalla, fps, sonido, salir del juego |
| Back | Menú de gestos (el panel táctil de PS4) |

## Para desarrollar

| Documento | Para qué |
|---|---|
| [Estado](docs/STATUS.md) | En qué fase va |
| [Issues](https://github.com/bmvargas-751/moon-presence/issues) | Lo pendiente |
| [Hoja de ruta](docs/ROADMAP.md) | Las fases y la prueba que cierra cada una |
| [De cero a jugar](docs/SETUP.md) | Entorno de desarrollo |
| [Herramientas](docs/TOOLS.md) | Comandos, rutas y pruebas |
| [Hallazgos](docs/FINDINGS.md) | Cómo funciona el motor |
| [Diario](docs/log/) | Todo lo probado, con cifras: un archivo por issue |

El código propio, con licencia MIT. `host/third_party/atrac9` lleva la suya.
