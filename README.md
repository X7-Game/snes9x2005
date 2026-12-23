snes9x2005, X7 Game's fork
==========================

The Super Nintendo core of [X7 Game](https://github.com/MarsInsanity/X7Game),
a firmware for the R36SX handheld (MIPS 74Kc at 900 MHz, one core). It is
[libretro/snes9x2005](https://github.com/libretro/snes9x2005) at `a79dfe9`,
made two to four times as fast on that CPU. Games run the same as before,
and save states keep their format.

The work is on the branch `x7`. X7 Game's
[SNES9X2005-PERF.md](https://github.com/MarsInsanity/X7Game/blob/main/docs/SNES9X2005-PERF.md)
describes it for people who want to use it in another firmware.

## Speed

Frames per second with no frame limit, every frame drawn, and nothing going
to the screen or the speaker. Measured on the R36SX with the version
`cdaa0e9`; the newer ones have only run in a simulator of its CPU so far.

| Game | Original, measured | Fork, measured | | Original, simulated | Fork now, simulated | |
|---|---|---|---|---|---|---|
| Doom | 49 | 169 | 3.4x | 50 | 210 | 4.2x |
| Star Fox | 53 | 139 | 2.6x | 50 | 185 | 3.7x |
| Star Fox 2 |  | 171 |  | 52 | 219 | 4.2x |
| Stunt Race FX | 46 | 106 | 2.3x | 47 | 159 | 3.4x |
| Vortex | 35 | 137 | 4.0x | 34 | 166 | 4.9x |
| Winter Gold |  | 114 |  | 42 | 134 | 3.2x |
| Yoshi's Island | 58 | 152 | 2.6x | 57 | 195 | 3.4x |
| Kirby Super Star | 70 | 94 | 1.3x | 72 | 126 | 1.8x |
| Kirby's Dream Land 3 | 72 | 100 | 1.4x | 70 | 135 | 1.9x |
| Super Mario RPG | 84 | 131 | 1.6x | 85 | 164 | 1.9x |
| Air Strike Patrol |  | 131 |  | 48 | 227 | 4.7x |
| Chrono Trigger | 115 | 258 | 2.2x | 108 | 353 | 3.3x |
| Final Fantasy VI | 76 | 177 | 2.3x | 70 | 247 | 3.5x |
| Rock n' Roll Racing | 73 | 185 | 2.5x | 73 | 274 | 3.7x |
| Super Mario Kart | 90 | 135 | 1.5x | 89 | 210 | 2.4x |
| Super Mario World | 162 | 307 | 1.9x | 181 | 434 | 2.4x |
| Trials of Mana | 94 | 160 | 1.7x | 95 | 230 | 2.4x |
| **Average** | | | **2.1x** | | | **3.1x** |

## What is different

* **Super FX:** the GSU's programs are recompiled to MIPS code
  (`source/fxrec.c`). Other CPUs use an interpreter in one function.
* **The main CPU, the SA-1 and the sound CPU** run in one function each
  (`source/cpuloop.c`, `source/sa1loop.c`, `source/apuloop.c`), with their
  registers in local variables. Each only catches up with the others when it
  makes a difference. Loops that only wait are counted, not run.
* **Drawing:** up to 8 lines at a time and four pixels at once
  (`source/tilerow.h`), also with scrolling, windows and colours that change
  on every line, with mode 7, hi-res and interlace. Colour math that changes
  nothing is left out.
* **Sound mixing, DMA and H-DMA** work in larger pieces.
* **MIPS 74K:** the DSP instructions (with `-mdspr2`), and stores that don't
  read the cache line from memory first (`PREF 30`).

One difference can be seen in pictures, though not with the eye: colour math
no longer sets the lowest of RGB565's six bits for green. The SNES has five.
A few bugs of the original are fixed; the commits tell which.

## Building

    make platform=unix USE_BLARGG_APU=0 CC="mipsel-linux-gcc -mtune=74kf2_1 -mdspr2"

Leave out `-mdspr2` for a CPU without the DSP ASE. Compilers without labels
as values, big-endian CPUs and `USE_BLARGG_APU=1` get the old loops or the old
drawing where the new ones don't work. `NO_CPU_LOOP`, `NO_APU_LOOP`,
`NO_TILE_ROWS` and `FX_NO_RECOMPILER` switch the new parts off one by one.

## Tests

`tests/` has five random tests that run this core and the original side by
side and compare everything: `gsu` (Super FX), `cpu` (main CPU, SA-1, DMA and
events), `apu` (sound CPU), `mixer` and `render`. Each has a `run.sh`, which
says how to use it. They run on a PC and, with a cross compiler and qemu, as
MIPS code.

## Licence

The Snes9x licence: see [copyright](copyright). It doesn't allow commercial
use. The changes in this fork are under the same licence.

## Credits

Based on:
* Snes9x 1.43, by the Snes9x team (with research by the ZSNES folks, anomie,
  zsKnight, etc.)
* NDSSFC 1.06, by the Supercard team (porting to the MIPS processor)
* BAGSFC, by BassAceGold (improving over NDSSFC)
* CATSFC, by ShadauxCat and Nebuleon (improving over BAGSFC)
