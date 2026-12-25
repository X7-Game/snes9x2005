snes9x2005, X7 Game's fork
==========================

The Super Nintendo core of [X7 Game](https://github.com/MarsInsanity/X7Game),
a firmware for the R36SX handheld (MIPS 74Kc at 900 MHz, one core). It is
[libretro/snes9x2005](https://github.com/libretro/snes9x2005) at `a79dfe9`,
made about 2.6 times as fast on that CPU. Games run the same as before,
and save states keep their format.

All of the work is on `master`; `x7` and `x7-next` keep the versions that X7
Game's releases are built from. X7 Game's
[SNES9X2005-PERF.md](https://github.com/MarsInsanity/X7Game/blob/main/docs/SNES9X2005-PERF.md)
describes it for people who want to use it in another firmware.

## Speed

Frames per second with no frame limit, every frame drawn, and nothing going
to the screen or the speaker. Both were measured on the R36SX on 25 December
2026, the fork at `fa75546`, from the same save states with the same scripted
buttons, while the games are being played (the two Kirby games run their own
demo). Game state and sound were the same in all 17.

| Game | Original | Fork | |
|---|---|---|---|
| Doom | 49 | 157 | 3.2x |
| Star Fox | 53 | 190 | 3.6x |
| Star Fox 2 | 54 | 156 | 2.9x |
| Stunt Race FX | 46 | 157 | 3.4x |
| Vortex | 35 | 162 | 4.7x |
| Winter Gold | 45 | 145 | 3.2x |
| Yoshi's Island | 58 | 187 | 3.2x |
| Kirby Super Star | 70 | 128 | 1.8x |
| Kirby's Dream Land 3 | 72 | 153 | 2.1x |
| Super Mario RPG | 112 | 197 | 1.8x |
| Air Strike Patrol | 143 | 246 | 1.7x |
| Chrono Trigger | 102 | 218 | 2.1x |
| Final Fantasy VI | 97 | 210 | 2.2x |
| Rendering Ranger R2 | 73 | 253 | 3.5x |
| Super Mario Kart | 90 | 194 | 2.1x |
| Super Mario World | 141 | 309 | 2.2x |
| Trials of Mana | 73 | 209 | 2.9x |
| **Average** | | | **2.6x** |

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
  read the cache line from memory first (`PREF 30`). What is used all the time
  lies in few pages of memory, and the functions are in an order that suits the
  instruction cache (`functions.ld`).

One difference can be seen in pictures, though not with the eye: colour math
no longer sets the lowest of RGB565's six bits for green. The SNES has five.
A few bugs of the original are fixed; the commits tell which.

## Building

    make platform=unix USE_BLARGG_APU=0 CC="mipsel-linux-gcc -mtune=74kf2_1 -mdspr2"

Leave out `-mdspr2` for a CPU without the DSP ASE. Compilers without labels
as values, big-endian CPUs and `USE_BLARGG_APU=1` get the old loops or the old
drawing where the new ones don't work. `NO_CPU_LOOP`, `NO_APU_LOOP`,
`NO_TILE_ROWS` and `FX_NO_RECOMPILER` switch the new parts off one by one.

The order of the functions needs GNU ld 2.43 or later; the makefile leaves it out
with an older one, which costs about 4%.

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
