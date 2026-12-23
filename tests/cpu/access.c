/* access.c: what cputest needs from a core, as plain functions. run.sh
 * compiles it into both of the cores, each time with that core's own headers. */
#define _GNU_SOURCE
#undef malloc /* run.sh has defined them as the ones here */
#undef calloc
#undef free
#include <stdlib.h>
#include <string.h>

#include "libretro.h"
#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "dma.h"
#include "cpuexec.h"
#include "apu.h"
#include "sa1.h"
#include "sar.h"

/* The cores get their memory from here. When an HDMA channel ends, the core
 * can take the difference of a null pointer and an old one for an address, so
 * the lower 16 bits of all pointers have to be the same in both. */
void* ct_malloc(size_t size)
{
   void* p;

   if (posix_memalign(&p, 0x10000, size))
      return NULL;
   memset(p, 0, size);
   return p;
}

void* ct_calloc(size_t n, size_t size)
{
   return ct_malloc(n * size);
}

void ct_free(void* p)
{
   free(p);
}

static uint32_t pad;
static uint32_t sound = 2166136261u;

static bool environment(unsigned cmd, void* data)
{
   (void) cmd;
   (void) data;
   return false;
}

static void video(const void* data, unsigned width, unsigned height, size_t pitch)
{
   (void) data;
   (void) width;
   (void) height;
   (void) pitch;
}

static void audio(int16_t left, int16_t right)
{
   sound = (sound ^ (uint16_t) left) * 16777619u;
   sound = (sound ^ (uint16_t) right) * 16777619u;
}

static size_t audio_batch(const int16_t* data, size_t frames)
{
   size_t i;

   for (i = 0; i < frames; i++)
      audio(data[i * 2], data[i * 2 + 1]);
   return frames;
}

static void input_poll(void)
{
}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void) device;
   (void) index;
   return id < 12 && port < 2 ? (pad >> (id + port * 12)) & 1 : 0;
}

bool ct_start(const uint8_t* rom, uint32_t size)
{
   struct retro_game_info game;

   memset(&game, 0, sizeof(game));
   game.path = "test.sfc";
   game.data = rom;
   game.size = size;
   retro_set_environment(environment);
   retro_set_video_refresh(video);
   retro_set_audio_sample(audio);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   return retro_load_game(&game);
}

void ct_frame(uint32_t buttons)
{
   pad = buttons;
   retro_run();
}

/* What a pointer into one of the memories points to: each core has them at other
 * addresses */
static uint32_t place(const uint8_t* pointer)
{
   const struct { const uint8_t* start; uint32_t size; } memory[] = {
      {Memory.ROM, MAX_ROM_SIZE}, {Memory.RAM, 0x20000}, {Memory.SRAM, 0x20000}, {Memory.FillRAM, 0x8000}};
   uint32_t i;

   for (i = 0; i < sizeof(memory) / sizeof(memory[0]); i++)
      if (pointer >= memory[i].start && pointer < memory[i].start + memory[i].size)
         return (i << 28) | (pointer - memory[i].start);
   return ~0u;
}

/* The last byte on the bus, which is read where there is nothing. With an SA-1
 * it's not the same: both CPUs' instructions change it in the original. */
#define BUS (Settings.SA1 ? 0 : OpenBus)

/* The core calls these two when a line ends and when H-DMA has its turn. That's
 * when everything has to be exact, so the clocks and all that depends on them
 * go into a sum. Registers don't: cpuloop.c may still have them elsewhere. */
static uint32_t events = 2166136261u;

static void event(void)
{
   const uint32_t values[] = {CPU.Cycles, CPU.V_Counter, CPU.WaitCounter, CPU.Flags, CPU.IRQActive, CPU.IRQCycleCount,
                              CPU.NMICycleCount, CPU.WaitingForInterrupt, APU.Cycles, IAPU.PC - IAPU.RAM,
                              IAPU.APUExecuting, IAPU.WaitCounter, IAPU.Registers.YA.W, IAPU.Registers.X, BUS};
   unsigned i;

   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
   {
      events = (events ^ values[i]) * 16777619u;
      events ^= events >> 15;
   }
}

/* What H-DMA has made of the picture's registers by the end of a line */
static void picture(void)
{
   const uint8_t* const starts[] = {(const uint8_t*) &PPU, (const uint8_t*) &PPU.MatrixA, (const uint8_t*) &PPU.OAMWriteRegister};
   const uint8_t* const ends[] = {(const uint8_t*) PPU.CGDATA, (const uint8_t*) PPU.OAMData, (const uint8_t*) (&PPU + 1)};
   const uint8_t*       p;
   int                  i;

   for (i = 0; i < 3; i++)
      for (p = starts[i]; p < ends[i]; p++)
         events = (events ^ *p) * 16777619u;
}

void __real_RenderLine(uint8_t line);
uint8_t __real_S9xDoHDMA(uint8_t channels);

void __wrap_RenderLine(uint8_t line)
{
   event();
   picture();
   __real_RenderLine(line);
}

uint8_t __wrap_S9xDoHDMA(uint8_t channels)
{
   extern uint8_t* HDMABasePointers [8];
   extern uint8_t* HDMAMemPointers [8];
   int             i;

   /* If a program changes a channel that has found the end of its table, what is
    * in here from before ends up in $43x5. That is a pointer, so it's not the
    * same in both cores. */
   for (i = 0; i < 8; i++)
      if (!HDMAMemPointers[i])
         HDMABasePointers[i] = NULL;
   event();
   return __real_S9xDoHDMA(channels);
}

/* The registers of the CPUs, by name, and with offsets instead of pointers.
 * Returns how many there are. */
#define MAX_VALUES 96
int ct_registers(const char** names, uint32_t* values)
{
   int n = 0;

#define VALUE(name, value) names[n] = name; values[n++] = (uint32_t) (value);
#define FLAGS(cpu) \
   ((cpu.Registers.P.W & ~(Carry | Zero | Overflow | Negative)) | (cpu._Carry ? Carry : 0) | \
    (cpu._Zero ? 0 : Zero) | (cpu._Overflow ? Overflow : 0) | (cpu._Negative & Negative))
   VALUE("PB", ICPU.ShiftedPB >> 16)
   VALUE("PC", CPU.PC - CPU.PCBase)
   VALUE("P", FLAGS(ICPU))
   VALUE("A", ICPU.Registers.A.W)
   VALUE("X", ICPU.Registers.X.W)
   VALUE("Y", ICPU.Registers.Y.W)
   VALUE("S", ICPU.Registers.S.W)
   VALUE("D", ICPU.Registers.D.W)
   VALUE("DB", ICPU.ShiftedDB >> 16)
   VALUE("DB too", ICPU.Registers.DB)
   VALUE("cycles", CPU.Cycles)
   VALUE("next event", CPU.NextEvent)
   VALUE("which event", CPU.WhichEvent)
   VALUE("line", CPU.V_Counter)
   VALUE("flags", CPU.Flags)
   VALUE("IRQ sources", CPU.IRQActive)
   VALUE("IRQ delay", CPU.IRQCycleCount)
   VALUE("NMI active", CPU.NMIActive)
   VALUE("NMI delay", CPU.NMICycleCount)
   VALUE("waiting", CPU.WaitingForInterrupt)
   VALUE("wait address", CPU.WaitAddress ? (CPU.WaitAddress - CPU.PCBase) & 0xffff : -1)
   VALUE("wait counter", CPU.WaitCounter)
   VALUE("speed", CPU.MemSpeed)
   VALUE("fast ROM", CPU.FastROMSpeed)
   VALUE("SRAM modified", CPU.SRAMModified)
   VALUE("APU cycles", APU.Cycles)
   VALUE("APU PC", IAPU.PC - IAPU.RAM)
   VALUE("APU YA", IAPU.Registers.YA.W)
   VALUE("APU X", IAPU.Registers.X)
   VALUE("APU S", IAPU.Registers.S)
   VALUE("APU P", (IAPU.Registers.P & 0x3c) | (IAPU._Carry ? 1 : 0) | (IAPU._Zero ? 0 : 2) |
                  (IAPU._Overflow ? 0x40 : 0) | (IAPU._Zero & 0x80))
   VALUE("APU runs", IAPU.APUExecuting)
   VALUE("APU wait counter", IAPU.WaitCounter)
   VALUE("APU wait address 1", IAPU.WaitAddress1 ? IAPU.WaitAddress1 - IAPU.RAM : -1)
   VALUE("APU wait address 2", IAPU.WaitAddress2 ? IAPU.WaitAddress2 - IAPU.RAM : -1)
   VALUE("APU timer 0", APU.Timer[0])
   VALUE("APU timer 1", APU.Timer[1])
   VALUE("APU timer 2", APU.Timer[2])
   VALUE("sound", sound)
   VALUE("clocks at the lines' ends", events)
   VALUE("last instruction", place(CPU.PCAtOpcodeStart))
   VALUE("last byte on the bus", BUS)
   if (Settings.SA1)
   {
      VALUE("SA-1 PB", SA1.ShiftedPB >> 16)
      VALUE("SA-1 PC", SA1.PC - SA1.PCBase)
      VALUE("SA-1 P", FLAGS(SA1))
      VALUE("SA-1 A", SA1.Registers.A.W)
      VALUE("SA-1 X", SA1.Registers.X.W)
      VALUE("SA-1 Y", SA1.Registers.Y.W)
      VALUE("SA-1 S", SA1.Registers.S.W)
      VALUE("SA-1 D", SA1.Registers.D.W)
      VALUE("SA-1 DB", SA1.ShiftedDB >> 16)
      VALUE("SA-1 flags", SA1.Flags)
      VALUE("SA-1 IRQ sources", SA1.IRQActive)
      VALUE("SA-1 waiting", SA1.WaitingForInterrupt)
      VALUE("SA-1 waits", SA1.Waiting)
      VALUE("SA-1 runs", SA1.Executing)
      VALUE("SA-1 operand 1", SA1.op1)
      VALUE("SA-1 operand 2", SA1.op2)
      VALUE("SA-1 operation", SA1.arithmetic_op)
      VALUE("SA-1 sum", SA1.sum)
      VALUE("SA-1 sum high", SA1.sum >> 32)
      VALUE("SA-1 overflow", SA1.overflow)
      VALUE("SA-1 BW-RAM", SA1.BWRAM - Memory.SRAM)
      VALUE("BW-RAM", Memory.BWRAM - Memory.SRAM)
   }
   return n;
}

/* Have "see" called before each instruction of the original loops, which take
 * their functions from these tables. Modes 0 to 3 are the M and X flags, 4 is
 * emulation mode. */
static SOpcodes* const tables[2][5] =
{
   {S9xOpcodesM0X0, S9xOpcodesM0X1, S9xOpcodesM1X0, S9xOpcodesM1X1, S9xOpcodesE1},
   {S9xSA1OpcodesM0X0, S9xSA1OpcodesM0X1, S9xSA1OpcodesM1X0, S9xSA1OpcodesM1X1, S9xSA1OpcodesE1}
};
static SOpcodes functions[2][5][256];
static void (*see)(int cpu, int mode, uint32_t address, const uint8_t* code);

static void seen(int cpu, const SOpcodes* table, uint32_t bank, const uint8_t* base, const uint8_t* code)
{
   int mode = 0;

   while (tables[cpu][mode] != table)
      mode++;
   see(cpu, mode, bank | (uint32_t) (code - base), code);
   functions[cpu][mode][*code].S9xOpcode();
}

static void main_instruction(void)
{
   seen(0, ICPU.S9xOpcodes, ICPU.ShiftedPB, CPU.PCBase, CPU.PC - 1);
}

static void sa1_instruction(void)
{
   seen(1, SA1.S9xOpcodes, SA1.ShiftedPB, SA1.PCBase, SA1.PC - 1);
}

void ct_watch(void (*callback)(int cpu, int mode, uint32_t address, const uint8_t* code))
{
   int cpu, mode, op;

   see = callback;
   for (cpu = 0; cpu < 2; cpu++)
      for (mode = 0; mode < 5; mode++)
         for (op = 0; op < 256; op++)
         {
            functions[cpu][mode][op] = tables[cpu][mode][op];
            tables[cpu][mode][op].S9xOpcode = cpu ? sa1_instruction : main_instruction;
         }
}

/* Block "which" of the memory, or NULL after the last one */
const uint8_t* ct_memory(int which, const char** name, uint32_t* size)
{
   switch (which)
   {
   case 0:
      *name = "WRAM";
      *size = 0x20000;
      return Memory.RAM;
   case 1:
      *name = "registers and I-RAM";
      *size = 0x8000;
      return Memory.FillRAM;
   case 2:
      *name = "SRAM";
      *size = 0x20000;
      return Memory.SRAM;
   case 3:
      *name = "VRAM";
      *size = 0x10000;
      return Memory.VRAM;
   case 4:
      *name = "sound RAM";
      *size = 0x10000;
      return IAPU.RAM;
   case 5:
      *name = "palette";
      *size = sizeof(PPU.CGDATA);
      return (const uint8_t*) PPU.CGDATA;
   case 6:
      *name = "sprites";
      *size = sizeof(PPU.OAMData);
      return PPU.OAMData;
   case 7:
      *name = "DMA";
      *size = sizeof(DMA);
      return (const uint8_t*) DMA;
   case 8:
      /* This one is set at the start of each frame. Until then it depends on
       * when the last lines were drawn. */
      PPU.RecomputeClipWindows = true;
      *name = "the picture's registers";
      *size = sizeof(PPU);
      return (const uint8_t*) &PPU;
   }
   return NULL;
}
