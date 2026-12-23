/* access.c: what aputest needs from a core, as plain functions. run.sh compiles
 * it into both of the cores, each time with that core's own headers. */
#include <stdlib.h>
#include <string.h>

#include "snes9x.h"
#include "memmap.h"
#include "cpuexec.h"
#include "apu.h"
#include "apumem.h"
#include "soundux.h"

#include "access.h"

/* Room after the APU's memory: programs may run out of it. */
#define ROOM 0x1000

static uint8_t* memory;
static uint32_t calls; /* a sum of what the APU does to the sound hardware */

#ifdef REFERENCE
/* What S9xAPULoop() in spc700.h does, with the original's own macro */
static int32_t S9xAPUStopped;

static bool pushes_a_word(uint8_t op)
{
   return (op & 0x0f) == 0x01 || op == 0x0f || op == 0x3f || op == 0x4f; /* TCALL, BRK, CALL, PCALL */
}

static void one_instruction(void)
{
   /* If S is 0, the original pushes the lower byte of a word to $00ff, but it
    * pops it from $01ff. This is the one thing that's not the same in
    * apuloop.c, so do it right here. */
   bool     wrong = IAPU.Registers.S == 0 && pushes_a_word(*IAPU.PC);
   uint8_t  byte = IAPU.RAM[0xff];
   uint8_t  op = *IAPU.PC;
   uint32_t at = IAPU.PC - IAPU.RAM;

   S9xAPUStopped = APU.Cycles;

   /* Where the timers are, an instruction can read its own operand, which is 0
    * then. When SET1, CLR1 and MOV dp,dp look at their operands depends on the
    * compiler in the original. It's before they read anything in apuloop.c. */
   if (at >= 0xfb && at <= 0xfe && ((op & 0x0f) == 0x02 || op == 0xfa))
   {
      uint8_t from = IAPU.PC[1];
      uint8_t to = op == 0xfa ? IAPU.PC[2] : from;
      uint8_t bit = op == 0xfa ? 0 : 1 << (op >> 5);

      byte = S9xAPUGetByteZ(from);
      S9xAPUSetByteZ(op == 0xfa || !(op & 0x10) ? byte | bit : byte & ~bit, to);
      APU.Cycles += S9xAPUCycles[op];
      IAPU.PC += op == 0xfa ? 3 : 2;
      return;
   }
   APU_EXECUTE1();
   if (wrong)
   {
      IAPU.RAM[0x1ff] = IAPU.RAM[0xff];
      IAPU.RAM[0xff] = byte;
   }
}

static void S9xAPULoop(int32_t last)
{
   bool executing = IAPU.APUExecuting;

   do
      one_instruction();
   while (IAPU.APUExecuting == executing &&
          (ICPU.CPUExecuting ? APU.Cycles <= last : APU.Cycles < CPU.NextEvent));
}
#else
#define one_instruction() S9xAPULoop(APU.Cycles)
#endif

static int32_t stopped; /* when the APU stopped in the last turn, or 0 */

static void add(uint32_t value)
{
   calls = (calls ^ value) * 16777619u;
   calls ^= calls >> 15;
}

void __real_S9xSetAPUDSP(uint8_t byte);
void __real_S9xSetAPUControl(uint8_t byte);
uint8_t __real_S9xGetAPUDSP(void);

void __wrap_S9xSetAPUDSP(uint8_t byte)
{
   add(0x10000 | IAPU.RAM[0xf2] << 8 | byte);
   __real_S9xSetAPUDSP(byte);
}

void __wrap_S9xSetAPUControl(uint8_t byte)
{
   add(0x20000 | byte);
   __real_S9xSetAPUControl(byte);
}

uint8_t __wrap_S9xGetAPUDSP(void)
{
   uint8_t byte = __real_S9xGetAPUDSP();

   add(0x30000 | IAPU.RAM[0xf2] << 8 | byte);
   return byte;
}

/* Start a case: "ram" is the APU's memory and the room after it */
void at_start(const uint8_t* ram, const AState* state)
{
   int i;

   if (!memory)
   {
      memory = malloc(0x10000 + ROOM);
      if (!memory)
         abort();
      S9xInitSound();
   }
   IAPU.RAM = memory;
   IAPU.OneCycle = state->one_cycle;
   S9xResetAPU();
   memcpy(memory, ram, 0x10000 + ROOM);
   Settings.Shutdown = state->shutdown;
   Settings.APUEnabled = true;
   calls = 0;
   stopped = 0;

   IAPU.PC = IAPU.RAM + state->pc;
   IAPU.Registers.YA.B.A = state->a;
   IAPU.Registers.YA.B.Y = state->y;
   IAPU.Registers.X = state->x;
   IAPU.Registers.S = state->s;
   IAPU.Registers.P = state->p;
   S9xAPUUnpackStatus();
   IAPU.DirectPage = state->direct_page ? IAPU.RAM + 0x100 : IAPU.RAM;
   IAPU.WaitAddress1 = state->wait1 >= 0 ? IAPU.RAM + state->wait1 : NULL;
   IAPU.WaitAddress2 = state->wait2 >= 0 ? IAPU.RAM + state->wait2 : NULL;
   IAPU.WaitCounter = state->wait_counter;
   IAPU.APUExecuting = state->executing;
   APU.Cycles = state->cycles;
   APU.ShowROM = state->show_rom;
   for (i = 0; i < 3; i++)
      APU.TimerEnabled[i] = state->timers >> i & 1;
   ICPU.CPUExecuting = true;
   CPU.Cycles = state->cycles;
   CPU.NextEvent = state->cycles;
}

/* What the main CPU does to the APU: it writes to a port, */
void at_port(int port, uint8_t value)
{
   IAPU.RAM[0xf4 + port] = value;
   IAPU.APUExecuting = Settings.APUEnabled;
   IAPU.WaitCounter++;
}

/* it reads one, */
void at_look(void)
{
   IAPU.APUExecuting = Settings.APUEnabled;
   IAPU.WaitCounter++;
}

/* a line ends, with ticks of some timers, */
void at_line(int32_t cycles, int ticks)
{
   int i;

   APU.Cycles -= cycles;
   for (i = 0; i < 3; i++)
      if (ticks >> i & 1 && APU.TimerEnabled[i])
      {
         IAPU.RAM[0xfd + i] = (IAPU.RAM[0xfd + i] + 1) & 0xf;
         IAPU.WaitCounter++;
         IAPU.APUExecuting = true;
      }
}

/* and it changes the wait counter */
void at_wait_counter(uint32_t value)
{
   IAPU.WaitCounter = value;
}

int32_t at_clock(void)
{
   return APU.Cycles;
}

bool at_executing(void)
{
   return IAPU.APUExecuting;
}

/* The APU's instructions that begin at "last" or before, or just one. "main" is
 * how the main CPU is doing: it's running, or waits for the event. */
void at_run(int32_t last, bool main, int32_t next_event, bool one)
{
   bool executing = IAPU.APUExecuting;

   ICPU.CPUExecuting = main;
   CPU.NextEvent = next_event;
   CPU.Cycles = next_event - 50; /* the APU sets it if both wait */
   if (one)
      one_instruction();
   else
      S9xAPULoop(last);
   ICPU.CPUExecuting = true;
   stopped = executing && !IAPU.APUExecuting ? S9xAPUStopped : 0;
}

/* The program goes on somewhere else */
void at_jump(uint32_t address)
{
   IAPU.PC = IAPU.RAM + address;
}

/* The instruction that's next */
const uint8_t* at_code(uint32_t* address)
{
   *address = IAPU.PC - IAPU.RAM;
   return IAPU.PC;
}

/* All that there is to compare, by name. Returns how many values there are. */
int at_values(const char** names, uint32_t* values)
{
   int n = 0, i;

#define VALUE(name, value) names[n] = name; values[n++] = (uint32_t) (value);
   VALUE("PC", IAPU.PC - IAPU.RAM)
   VALUE("A", IAPU.Registers.YA.B.A)
   VALUE("Y", IAPU.Registers.YA.B.Y)
   VALUE("X", IAPU.Registers.X)
   VALUE("S", IAPU.Registers.S)
   VALUE("P", (IAPU.Registers.P & (Interrupt | HalfCarry | BreakFlag | DirectPageFlag)) |
              (IAPU._Carry ? Carry : 0) | (IAPU._Zero ? 0 : Zero) |
              (IAPU._Overflow ? Overflow : 0) | (IAPU._Zero & Negative))
   VALUE("C", IAPU._Carry)
   VALUE("direct page", IAPU.DirectPage - IAPU.RAM)
   VALUE("clock", APU.Cycles)
   VALUE("runs", IAPU.APUExecuting)
   VALUE("the time when it stopped", stopped)
   VALUE("enabled", Settings.APUEnabled)
   VALUE("wait counter", IAPU.WaitCounter)
   VALUE("wait address 1", IAPU.WaitAddress1 ? IAPU.WaitAddress1 - IAPU.RAM : -1)
   VALUE("wait address 2", IAPU.WaitAddress2 ? IAPU.WaitAddress2 - IAPU.RAM : -1)
   VALUE("main CPU's clock", CPU.Cycles)
   VALUE("ROM shown", APU.ShowROM)
   VALUE("DSP and control register", calls)
   VALUE("keyed channels", APU.KeyedChannels)
   for (i = 0; i < 4; i++)
   {
      static const char* const ports[4] = {"port 0", "port 1", "port 2", "port 3"};

      VALUE(ports[i], APU.OutPorts[i])
   }
   for (i = 0; i < 3; i++)
   {
      static const char* const timers[3] = {"timer 0", "timer 1", "timer 2"};
      static const char* const targets[3] = {"timer 0's target", "timer 1's target", "timer 2's target"};

      VALUE(timers[i], APU.TimerEnabled[i] | APU.Timer[i] << 1)
      VALUE(targets[i], APU.TimerTarget[i])
   }
   return n;
}

/* Block "which" of the memory, or NULL after the last one */
const uint8_t* at_memory(int which, const char** name, uint32_t* size)
{
   switch (which)
   {
   case 0:
      *name = "memory";
      *size = 0x10000 + ROOM;
      return IAPU.RAM;
   case 1:
      *name = "the memory under the ROM";
      *size = sizeof(APU.ExtraRAM);
      return APU.ExtraRAM;
   case 2:
      *name = "the DSP's registers";
      *size = sizeof(APU.DSP);
      return APU.DSP;
   }
   return NULL;
}
