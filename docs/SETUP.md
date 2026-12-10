# De cero a jugar

En Windows con WSL. Las rutas y las opciones de cada herramienta, en `docs/TOOLS.md`.

1. **Juegos, de tus copias.** Volcado de Bloodborne 1.09 (`CUSA00900`) con `eboot.bin` descifrado y `sce_module/`. Dark Souls III de Steam (`1.15.2`): de ahí salen los shaders del posproceso.
2. **Compilador.** `llvm-mingw` (`20261202-ucrt`) en `~/tools`, o su ruta en `LLVM_MINGW`.
3. **Carpeta de trabajo**, fuera del repo, y copia de `DarkSoulsIII.exe`:

   ```sh
   BB=/mnt/d/Emulation/roms/ps4/Bloodborne/CUSA00900
   mkdir -p ~/bb-work/{bb,ds3pc,ext,host/modules,host/modules-test}
   cp "/mnt/c/Steam/steamapps/common/DARK SOULS III/Game/DarkSoulsIII.exe" ~/bb-work/ds3pc/
   ```

4. **Nombres de funciones del sistema:** la lista de ps4libdoc 4.00 en `~/bb-work/ext/ps4-names-4.00.txt`.
5. **Módulos del juego:**

   ```sh
   N=~/bb-work/ext/ps4-names-4.00.txt
   python3 -I tools/ghidra/ps4flat.py --names $N --out ~/bb-work/bb/SPRJ.flat.elf $BB/eboot.bin
   python3 -I tools/host/pack.py --names $N --out ~/bb-work/host/modules $BB/eboot.bin $BB/sce_module/libc.prx $BB/sce_module/libSceFios2.prx
   ```

6. **Shaders**, todos antes de jugar. Si se corta, se relanza y sigue:

   ```sh
   BB_MODULES=~/bb-work/host/modules tools/shaders/all.sh $BB/dvdroot_ps4
   ```

7. **Candados de git:** `git config core.hooksPath tools/hooks`.
8. **DLC, si los tienes:** los `.pkg` de The Old Hunters y de los sombreros de los mensajeros, en `~/bb-work/bb-dlc`, tal cual. Son licencias: el contenido ya viene en el volcado 1.09. El host lee su `param.sfo` y el juego los ve instalados. En otra carpeta, `BB_DLC=/ruta`; `BB_DLC=` vacío, sin DLC.
9. **Compilar y jugar:** `host/build.sh` y `host/play.sh`. Mando de Xbox o compatible; Alt+F4 cierra. Si el volcado está en otra carpeta, `BB_GAME=/ruta host/play.sh`.

Esta guía no se ha seguido todavía en un PC limpio.
