# Estado

Actualizado: 2026-12-14. Se juega del título al Sueño del Cazador, también con partida nueva y su introducción, y se ha jugado por la clínica, Yharnam central y la zona del agua. Va en D3D11, a `30` o `60` fps y a 1080p, 1440p o 4K (#91, por fusionar), con sonido, mando, guardado, un menú de opciones propio (Back + Start o `F1`) y otro de depuración (L3 + R3 o `F2`).

| Fase | Estado |
|---|---|
| 0 — Material y entorno | Hecha |
| 1 — Inventario de ejecutables y datos | Hecha |
| 2 — Mapa del motor, DS3 PC ↔ BB | Hecha: `89` de `93` métodos de `CoreGraphics2` emparejados |
| 3 — Cargador nativo | Hecha: `40` de `40` arranques con la misma secuencia |
| 4 — Sistema | Hecha: 32 min en partida, sin fallos y con la memoria estable |
| 5 — Gráficos | **En curso** |
| 6 — Audio, mando, guardado y vídeos | **En curso**: falta la puerta, de la clínica a Gascoigne (#13) |
| 7 — Resistencia | **En curso** (#16): casi 3 h quieto y 5 h en movimiento a 4K, sin caídas; fuga de memoria arreglada y comprobada en otras 5 h (de `+4.990` a `+129` MB/h); quedan ese resto y `38` shaders creados jugando |
| 8 — Frecuencia de imagen | **En curso**: `60` fps con la misma velocidad de juego (#18), la misma cámara (#46) y sin tirones de los enemigos (#74); falta jugarlo |
| 9 — Reescritura | **Empezada** (#92): banco de pruebas diferencial (`--rewrite-diff`); falta perfilar y elegir la primera función |
| 10 — DLC y actualizaciones | En marcha (#65): el juego ve los DLC y da el regalo de los mensajeros; falta jugar la zona de The Old Hunters |
| 11 — Online | Inventario hecho (#66): 194 funciones de red y 37 llamadas al servidor de From, por HTTP. La dirección del servidor se cambia con `Game.Network.SsInfoUrl`; falta elegir el camino |

Lo pendiente está en los [issues](https://github.com/bmvargas-751/moon-presence/issues), agrupado por fase en los [milestones](https://github.com/bmvargas-751/moon-presence/milestones). Lo siguiente lleva la etiqueta `siguiente`. Aquí no se repite.

Las puertas de cada fase, en `docs/ROADMAP.md`. Lo hecho, con cifras, en `docs/log/` (un archivo por issue) y, hasta el 2026-12-11, en `docs/LOG.md`.
