# DOSBox-X with real floppy drives (Greaseweazle)

Fork of [DOSBox-X](https://github.com/joncampbell123/dosbox-x) with changes by **DROMAN** for RetroSystem, a desktop application for classic computers. This is not the official version: for the usual emulator, go to the [original repository](https://github.com/joncampbell123/dosbox-x).

The changes are in the `retrosystem` branch, on top of the `dosbox-x-v2026.12.01` tag. They have not been submitted to DOSBox-X. [See them all](https://github.com/dromandev/dosbox-x/compare/dosbox-x-v2026.12.01...retrosystem).

**This code was made with the help of AI.** The [DOSBox-X AI policy](https://github.com/joncampbell123/dosbox-x/blob/master/CODE_OF_CONDUCT.md) doesn't accept AI-generated code outside its `main-ai` branch, so please don't submit it to the main branch.

*En español: [más abajo](#en-español).*

## What changes

A real PC floppy drive, connected with a Greaseweazle, can be mounted like any disk image:

```
IMGMOUNT A greaseweazle:COM8 -t floppy
BOOT A:
```

`-fs none` also works, for disks without a FAT file system. It's used by the DOSBox-X DOS, by BOOT and by INT 13h.

- **Reading**: the first time that a sector is needed its whole track is read, without waiting for the index. While the disk is in use, a thread reads the other tracks ahead. If nothing is found with the density of the disk, the other one is tried.
- **Geometry**: from the boot sector (BPB) if it agrees with track 0. Otherwise from track 0, with 80 cylinders and two sides.
- **Writing**: a changed track is saved after 300 ms without more changes and read again to check it, up to three attempts. The write protect tab is respected. High density tracks are written with 100 ns of precompensation.
- **Disk changes**: the cache is emptied, and DOS and the BIOS see the change.
- **Motor**: on when the disk is used, off 2 s later.
- `RETRO_GW_TRACE=file` logs every operation with its time.

### Changing the floppy while the PC is running

Another program can change the disk in A: without a restart. DOSBox-X can only rotate between images that were mounted together, or ask for another one with a dialog. RetroSystem asks a message-only window, class `RetroSystemFloppy`: the path of the image with `WM_COPYDATA` (`dwData` is `0x52464431`), and then the result with `WM_APP` (1, pending; 2, done; 3, not possible). Only on Windows.

- In the DOSBox-X DOS it uses `DriveManager::ChangeDisk`, or `IMGMOUNT` if A: was empty. With another system started by BOOT it changes the BIOS disk and raises the disk change signal of INT 13h.
- If a program has files open on the disk that goes out, its drive is kept until they are closed, and the same one comes back if that disk is inserted again.
- Fixed: `DriveManager::ChangeDisk` updated the DPB of the last drive mounted instead of the one that changes.

New files: `src/ints/retro_floppy.cpp` (the floppy change), `src/ints/imagedisk_greaseweazle.cpp` (the `imageDiskGreaseweazle` class) and `src/hardware/greaseweazle/`. They're connected in `src/dos/dos_programs.cpp`, `src/dos/drives.cpp` and `src/gui/sdlmain.cpp`.

## Building

Only the Visual Studio project has been updated: `vs/dosbox-x.sln`, configuration `Release SDL2`, `x64`. The Greaseweazle files are compiled as C++20 and the rest of DOSBox-X as before. With Visual Studio 2026 add `-p:PlatformToolset=v145`.

**The autotools and MinGW builds don't include the new files yet**, so they won't link.

## What has been tested

Only on Windows (x64). On real disks: starting DOS from a disk, reading, and filling a high density disk from its own DOS.

The floppy change, with disk images: in the DOSBox-X DOS, and with a small test system started by BOOT.

Not tested: the floppy change with a real MS-DOS or FreeDOS started by BOOT, Linux and macOS.

## Credits and licence

- **DOSBox-X**: Jonathan Campbell and the authors of DOSBox-X and DOSBox.
- **Changes in the `retrosystem` branch**: DROMAN, 2026.
- **Greaseweazle**, by Keir Fraser: the board, and its host tools (public domain) as the reference for the protocol. [Code](https://github.com/keirf/greaseweazle).

Licence: GPL 2 or later, like DOSBox-X (`COPYING`).

## En español

Fork de DOSBox-X con los cambios de **DROMAN** para RetroSystem. No es la versión oficial ni se ha propuesto a sus autores.

**Este código se ha hecho con ayuda de IA.** La norma de DOSBox-X no admite código generado con IA fuera de su rama `main-ai`, así que no lo mandes a la rama principal.

Monta una disquetera de PC de verdad, conectada con una Greaseweazle, como si fuera una imagen: `IMGMOUNT A greaseweazle:COM8 -t floppy`. Lee y graba en doble y alta densidad, comprueba cada pista que graba, respeta la pestaña de protección y detecta el cambio de disco. También arranca el DOS del disquete con `BOOT A:`.

Además, otro programa puede cambiar el disquete de A: con el PC en marcha, sin reiniciar, por medio de una ventana de mensajes (`RetroSystemFloppy`). Funciona en el DOS de DOSBox-X y con otro sistema arrancado con BOOT, aunque no se ha probado con un MS-DOS de verdad. De paso, corrige `DriveManager::ChangeDisk`, que ponía los datos del disco nuevo en la unidad equivocada.

Se compila solo con el proyecto de Visual Studio (`Release SDL2`, `x64`) y se ha probado solo en Windows.
