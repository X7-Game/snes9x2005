/* access.c: what rendertest needs from a core, as plain functions. run.sh
 * compiles it into both of the cores, each time with that core's own headers,
 * so the two may have different structures. */
#include <string.h>

#include "libretro.h"
#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "display.h"
#include "gfx.h"
#include "dma.h"
#include "apu.h"

static bool environment(unsigned cmd, void* data)
{
   (void) cmd;
   (void) data;
   return false;
}

/* The original reads tile maps past the end of the video memory in modes 2 and
 * 4 to 6. The SNES starts again at the beginning there, so that is what the
 * test puts behind the original's memory. Behind the other core's there is
 * something else, because it doesn't do that. */
#define VRAM_BEYOND 0x2000
static uint8_t video_memory[0x10000 + VRAM_BEYOND];

static void mirror_vram(void)
{
#ifdef REFERENCE
   memcpy(Memory.VRAM + 0x10000, Memory.VRAM, VRAM_BEYOND);
#else
   memset(Memory.VRAM + 0x10000, 0x5a, VRAM_BEYOND);
#endif
}

/* Starts the core with an empty cartridge. */
bool rt_start(void)
{
   static uint8_t rom[0x40000];
   struct retro_game_info game;

   memset(rom, 0xea, sizeof(rom));
   memcpy(rom + 0x7fc0, "RENDER TEST          ", 21);
   rom[0x7fd5] = 0x20;                       /* LoROM */
   rom[0x7fd6] = 0;
   rom[0x7fd7] = 8;
   rom[0x7fd8] = 0;
   rom[0x7fdc] = 0xff;
   rom[0x7fdd] = 0xff;
   rom[0x7fde] = 0;
   rom[0x7fdf] = 0;
   rom[0x7ffc] = 0x00;
   rom[0x7ffd] = 0x80;
   memset(&game, 0, sizeof(game));
   game.path = "render.sfc";
   game.data = rom;
   game.size = sizeof(rom);
   retro_set_environment(environment);
   retro_init();
   if (!retro_load_game(&game))
      return false;
   Memory.VRAM = video_memory;
   Settings.APUEnabled = false;              /* DMA would let it run */
   IAPU.APUExecuting = false;
   return true;
}

/* New contents for all of the video memory */
void rt_vram(const uint8_t* data)
{
   memcpy(Memory.VRAM, data, 0x10000);
   mirror_vram();
   memset(IPPU.TileCached[TILE_2BIT], 0, MAX_2BIT_TILES);
   memset(IPPU.TileCached[TILE_4BIT], 0, MAX_4BIT_TILES);
   memset(IPPU.TileCached[TILE_8BIT], 0, MAX_8BIT_TILES);
}

void rt_write(uint16_t address, uint8_t byte)
{
   S9xSetPPU(byte, address);
   if (address == 0x2118 || address == 0x2119)
      mirror_vram();
}

void rt_cpu_write(uint16_t address, uint8_t byte)
{
   S9xSetCPU(byte, address);
}

/* New contents for the RAM, 64 KB twice */
void rt_ram(const uint8_t* data)
{
   memcpy(Memory.RAM, data, 0x10000);
   memcpy(Memory.RAM + 0x10000, data, 0x10000);
}

void rt_dma(uint8_t channel)
{
   CPU.NextEvent = 0x7fffffff;               /* no line ends meanwhile */
   S9xDoDMA(channel);
   mirror_vram();
}

/* What H-DMA does at the start of a frame, and before every line */
void rt_start_hdma(void)
{
   extern uint8_t* HDMABasePointers [8];

   /* If a table is empty, what is in here from the last frame ends up in the
    * registers. That is a pointer, so it's not the same in both cores. */
   memset(HDMABasePointers, 0, sizeof(HDMABasePointers));
   CPU.Cycles = 0;
   S9xStartHDMA();
}

void rt_hdma(void)
{
   if (IPPU.HDMA)
      IPPU.HDMA = S9xDoHDMA(IPPU.HDMA);
   mirror_vram();
}

/* What else than the picture has to be the same after a frame: the registers
 * and what they set, the memory, and the time that DMA took */
const uint8_t* rt_state(size_t* size)
{
   static struct
   {
      SPPU    ppu;
      SDMA    dma [8];
      uint8_t registers [0x200];
      uint8_t dma_registers [0x80];
      int32_t cycles;
      uint8_t vram [0x10000];
      uint8_t ram [0x20000];
   } state;

   memcpy(&state.ppu, &PPU, sizeof(state.ppu));
   state.ppu.RecomputeClipWindows = false;     /* windows can change without that */
   memcpy(state.dma, DMA, sizeof(state.dma));
   memcpy(state.registers, Memory.FillRAM + 0x2100, sizeof(state.registers));
   memcpy(state.dma_registers, Memory.FillRAM + 0x4300, sizeof(state.dma_registers));
   state.cycles = CPU.Cycles;
   memcpy(state.vram, Memory.VRAM, sizeof(state.vram));
   memcpy(state.ram, Memory.RAM, sizeof(state.ram));
   *size = sizeof(state);
   return (const uint8_t*) &state;
}

uint8_t rt_read(uint16_t address)
{
   return S9xGetPPU(address);
}

/* drawn, or skipped */
void rt_begin_frame(bool draw)
{
   IPPU.RenderThisFrame = draw;
   PPU.RangeTimeOver = 0;
   S9xStartScreenRefresh();
}

int rt_height(void)
{
   return PPU.ScreenHeight;
}

void rt_line(int line)
{
   RenderLine((uint8_t) line);
}

void rt_end_frame(void)
{
   S9xEndScreenRefresh();
}

/* The picture as the frontend gets it */
const uint8_t* rt_picture(int* width, int* height, int* pitch)
{
   *width = IPPU.RenderedScreenWidth;
   *height = IPPU.RenderedScreenHeight;
   *pitch = GFX.Pitch;
   return GFX.Screen;
}

/* Fills all that the core draws in with one value, as if it was left over from
 * an earlier frame. */
void rt_fill(uint8_t value)
{
   memset(GFX.Screen, value, GFX.RealPitch * IMAGE_HEIGHT);
   memset(GFX.SubScreen, value, GFX.RealPitch * IMAGE_HEIGHT);
   memset(GFX.ZBuffer, value, GFX.ZPitch * IMAGE_HEIGHT);
   memset(GFX.SubZBuffer, value, GFX.ZPitch * IMAGE_HEIGHT);
}
