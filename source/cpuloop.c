#include "../copyright"

/*
 * The main CPU in one function.
 *
 * cpuexec.c runs one instruction at a time: a call through a table for the
 * instruction, calls for each memory access, all the registers in memory, and
 * after every instruction the APU, the SA-1, the interrupts and the next
 * H-blank event get their turn. Here the registers are local variables, one
 * instruction jumps straight to the next, and the others only get their turn
 * when it can make a difference. The results are the same, to the bit:
 *
 *  - The clock CPU.Cycles is kept as "rem", the clocks that are left until the
 *    loop must stop, so that one test is enough between two instructions.
 *  - The APU can't see the main CPU but through its four ports, so it runs
 *    before an event, or when the main CPU uses a port. How far it runs
 *    depends on the clock at the start of each instruction, because it may
 *    stop itself in between (APUShutdown). The log keeps those clocks.
 *  - The SA-1 runs up to three instructions after each one of the main CPU.
 *    Both only meet in the I-RAM, the BW-RAM, the SA-1's registers and
 *    through interrupts. It catches up before the main CPU uses one of those.
 *  - Plain memory is accessed through a table with a pointer, a speed and a
 *    "is RAM" flag for each block of 4 KB. For all else load() and store()
 *    call the old memory functions. For the few instructions that aren't
 *    written here, the old function does the whole instruction.
 *  - A loop that only waits for something is not run at all: see cpuidle.h.
 *
 * There's one exception to "the same". Where nothing is mapped, the last byte
 * on the data bus is read (OpenBus), and the SA-1's instructions change that
 * byte too in cpuops.c. Here only the main CPU's do.
 */

#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "cpuexec.h"
#include "cpuops.h"
#include "apu.h"
#include "sa1.h"
#include "cpuloop.h"
#include "cpuidle.h"
#include "cpuloop_tab.h"

#ifdef CPU_LOOP

/* The clocks of an instruction's internal steps, and of slow memory. Another
 * clock ("overclock_cycles") is left to the old loops. */
#define ONE   6
#define TWO   12
#define SLOW  8

/* What's in a block that isn't plain memory */
enum
{
   OTHERS,
   REGISTERS, /* the PPU's, and those from $2200 on */
   SHARED,    /* memory that the SA-1 can write to, too, */
   WINDOW     /* and a part of it that can be moved: Memory.BWRAM */
};

typedef struct
{
   const uint8_t* read;  /* + address = the byte. NULL: not plain memory */
   uint8_t*       write;
   int16_t        speed; /* clocks for a byte */
   uint8_t        kind;
   int32_t        ram;   /* -1 if reading it sets CPU.WaitAddress, or 0 */
} SBlock;

/* From one event to the next there are 1364 clocks at most, and no
 * instruction takes less than 6. */
#define LOG_SIZE 512

typedef struct
{
   int32_t  limit;      /* rem is what's missing in CPU.Cycles to this */
   uint32_t pb;         /* program bank << 16 */
   uint32_t pl;         /* the flags but N, V, Z and C, which are junk here */
   uint8_t* pcbase;     /* CPU.PCBase */
   bool     masked;     /* an interrupt waits for the I flag to clear */
   bool     has_sa1;
   uint32_t bus;        /* OpenBus is only up to date for the old functions */
   int32_t* log_end;
   int32_t* log_apu;    /* the first instruction in the log ... */
   int32_t* log_sa1;    /* ... the APU or the SA-1 has not caught up with */
   int32_t  owed;       /* turns that the SA-1 has not had from before the log */
   const SIdle* sleeping; /* the log is not filled in, */
   int32_t  sleep_at;   /* but it has this loop's instructions from this one ... */
   int32_t  sleep_rem;  /* ... and this rem on */
   int32_t  log[LOG_SIZE]; /* rem at the start of each instruction */
   SBlock   map[MEMMAP_NUM_BLOCKS];
   SIdles   idles;
} SLoop;

static SLoop loop;

/* While record_idle() runs, the old memory functions call S9xCPULoopAccess() */
bool S9xCPULoopRecording = false;

/* Is this a pointer to memory that nothing else than the main CPU changes
 * while it runs? */
static bool is_plain(const uint8_t* pointer)
{
   return pointer >= (const uint8_t*) MAP_LAST && !(Settings.SA1 && in_shared_memory(pointer));
}

void S9xCPUMapChanged(uint32_t first, uint32_t count)
{
   uint32_t i;

   for (i = first; i < first + count; i++)
   {
      SBlock*   block = &loop.map[i];
      uintptr_t bank = (uintptr_t) (i >> 4) << 16;

      block->read = is_plain(Memory.Map[i]) ? (const uint8_t*) ((uintptr_t) Memory.Map[i] - bank) : NULL;
      block->write = is_plain(Memory.WriteMap[i]) ? (uint8_t*) ((uintptr_t) Memory.WriteMap[i] - bank) : NULL;
      block->speed = Memory.MemorySpeed[i];
      block->kind = OTHERS;
      if (Memory.Map[i] == Memory.WriteMap[i])
      {
         if (Memory.Map[i] == (uint8_t*) MAP_PPU)
            block->kind = REGISTERS;
         else if (Settings.SA1 && Memory.Map[i] == (uint8_t*) MAP_BWRAM)
            block->kind = WINDOW;
         else if (Settings.SA1 && in_shared_memory(Memory.Map[i]))
            block->kind = SHARED;
      }
      block->ram = Memory.BlockIsRAM[i] ? -1 : 0;
   }

   if (Settings.SA1)
      S9xSA1BlocksChanged(first, count);
   /* The wait loops may be elsewhere now, or look at something else */
   S9xIdleForget(&loop.idles);
}

/* While the CPU sleeps in a wait loop, only the last entry is in the log */
static void fill_log(SLoop* F)
{
   const SIdle* idle = F->sleeping;
   int32_t      rem = F->sleep_rem;
   int32_t      at = F->sleep_at;
   int32_t*     lg;

   for (lg = F->log; lg < F->log_end; lg++)
   {
      *lg = rem;
      rem -= idle->pace[at].clocks;
      if (++at == idle->count)
         at = 0;
   }
}

/* The APU stopped itself, in its turn before one of the instructions in the log
 * from "entry" on. It goes on to the end of that turn, and gets no other. */
static void end_turn(SLoop* F, const int32_t* entry)
{
   int32_t last;

   if (F->sleeping)
      fill_log(F);
   while (F->limit - *entry < S9xAPUStopped)
      entry++;
   last = F->limit - *entry;
   if (APU.Cycles <= last)
      S9xAPULoop(last);
}

/* Run the APU up to the start of the last instruction in the log */
static void run_apu(SLoop* F)
{
   int32_t* entry = F->log_apu;
   int32_t* end = F->log_end;
   int32_t  last;

   if (entry >= end)
      return;
   F->log_apu = end;
   if (!IAPU.APUExecuting)
      return;

   last = F->limit - end[-1];
   if (APU.Cycles > last)
      return;
   S9xAPULoop(last);
   if (unlikely(!IAPU.APUExecuting))
      end_turn(F, entry);
}

/* Give the SA-1 its turns after the instructions in the log before "end" */
static void run_sa1(SLoop* F, int32_t* end)
{
   int32_t turns = F->owed + (end - F->log_sa1);

   F->owed = 0;
   F->log_sa1 = end;
   if (turns > 0 && SA1.Executing)
      S9xSA1Turns(turns);
}

/* Does the SA-1 need its turn after each instruction? Yes if it can interrupt
 * the main CPU, or change the code that it runs. Not while it sleeps. */
static bool lockstep(void)
{
   return S9xSA1Awake() && S9xSA1Disturbs();
}

/* An interrupt is pending, but nothing happens until the I flag is cleared */
static bool interrupt_masked(void)
{
   return CPU.Flags == IRQ_PENDING_FLAG && CheckFlag(IRQ) &&
          (CPU.IRQCycleCount == 1 ||
           (CPU.IRQCycleCount == 0 && CPU.IRQActive && !Settings.DisableIRQ && !CPU.WaitingForInterrupt));
}

/* Find out when the loop has to stop: at the next event, or before the next
 * instruction if something may happen there. */
static void set_limit(SLoop* F)
{
   int32_t limit = CPU.NextEvent;

   F->masked = false;
   if (CPU.Flags)
   {
      if (interrupt_masked())
         F->masked = true;
      else
         limit = CPU.Cycles;
   }
   if (finishedFrame || (F->has_sa1 && lockstep()))
      limit = CPU.Cycles;

   if (limit != F->limit)
   {
      run_apu(F);
      F->limit = limit;
   }
}

/* What comes between two instructions, apart from the SA-1 and the events */
static void before_instruction(SLoop* F)
{
   bool apu_done = false;

   while (CPU.Flags && !interrupt_masked())
   {
      int32_t cycles = CPU.Cycles;

      if (F->has_sa1)
      {
         run_sa1(F, F->log_end);
         S9xSA1Wake(); /* the interrupt's writes to the stack */
      }
      APU_EXECUTE();
      if (CPU.Flags & NMI_FLAG)
      {
         if (--CPU.NMICycleCount == 0)
         {
            CPU.Flags &= ~NMI_FLAG;
            if (CPU.WaitingForInterrupt)
            {
               CPU.WaitingForInterrupt = false;
               CPU.PC++;
            }
            S9xOpcode_NMI();
         }
      }

      if (CPU.Flags & IRQ_PENDING_FLAG)
      {
         if (CPU.IRQCycleCount == 0)
         {
            if (CPU.WaitingForInterrupt)
            {
               CPU.WaitingForInterrupt = false;
               CPU.PC++;
            }
            if (CPU.IRQActive && !Settings.DisableIRQ)
            {
               if (!CheckFlag(IRQ))
                  S9xOpcode_IRQ();
            }
            else
               CPU.Flags &= ~IRQ_PENDING_FLAG;
         }
         else if (--CPU.IRQCycleCount == 0 && CheckFlag(IRQ))
            CPU.IRQCycleCount = 1;
      }

      /* An interrupt takes time, but the APU had its turn already */
      apu_done = CPU.Cycles != cycles;
      if (apu_done)
         F->bus = OpenBus;
      if (!(CPU.Flags & SCAN_KEYS_FLAG))
         break;

      ICPU.Registers.PC = CPU.PC - CPU.PCBase;
      IAPU.Registers.PC = IAPU.PC - IAPU.RAM;
      S9xPackStatus();
      S9xAPUPackStatus();
      CPU.Flags &= ~SCAN_KEYS_FLAG;
      apu_done = false;
   }

   F->log_sa1 = F->log_end = F->log;
   F->log_apu = F->log + apu_done;
   F->limit = CPU.Cycles; /* the log is empty: no need to run the APU for it */
   set_limit(F);
}

/* An event is no reason to run the SA-1, if nothing there depends on what it
 * does. It gets its turns when the main CPU accesses the shared memory. */
static void run_sa1_later(SLoop* F)
{
   if (CPU.Cycles >= CPU.NextEvent && CPU.WhichEvent == HBLANK_START_EVENT && IPPU.HDMA && S9xHDMAShares())
      run_sa1(F, F->log_end);
   else if (S9xSA1Asleep || !S9xSA1Disturbs())
   {
      F->owed += F->log_end - F->log_sa1;
      F->log_sa1 = F->log_end;
   }
   else
      run_sa1(F, F->log_end);
}

/* What comes after the last instruction in the log: the others' turns */
static void after_instruction(SLoop* F)
{
   if (F->has_sa1)
      run_sa1_later(F);
   run_apu(F);
   if (CPU.Cycles >= CPU.NextEvent)
   {
      OpenBus = F->bus; /* HDMA may read from there */
      if (Settings.SuperFX)
         S9xDoHBlankProcessing_SFX();
      else
         S9xDoHBlankProcessing_NoSFX();
      F->bus = OpenBus;
   }
}

/* The others catch up before an instruction accesses "address", if they could
 * see it or change what is there */
static void catch_up(SLoop* F, uint32_t address, bool stores)
{
   uint32_t offset = address & 0xffff;
   bool     everything = offset - 0x4209 < 3; /* $420b: DMA */

   /* the APU's ports */
   if (everything || offset - 0x213e < 0x42)
      run_apu(F);
   /* all but the PPU's and the CPU's own registers */
   if (F->has_sa1 && (everything || (address & 0x400000) || (offset - 0x2100 >= 0xfe && offset - 0x4200 >= 0x180)))
   {
      if (stores)
      {
         run_sa1(F, F->log_end - 1);
         S9xSA1Wake();
      }
      else if (!S9xSA1Asleep)
         run_sa1(F, F->log_end - 1);
   }
}

/*
 * What an instruction reads or writes if it isn't plain memory, for run_cpu(),
 * which does the rest of the instruction. As far as these know, the access is
 * all that happens after the clocks before it, and CPU.PC is at the next
 * instruction already.
 */
static uint32_t __attribute__((noinline)) load(SLoop* F, uint32_t address, bool wide)
{
   const SBlock* block = &F->map[address >> 12];
   uint32_t      offset = address & 0xffff;
   uint32_t      value;

   if (block->kind == REGISTERS && offset < 0x21ff)
   {
      /* None of these change when the loop has to stop */
      if (offset - 0x213f < 0x41)
         run_apu(F);
      CPU.Cycles += block->speed << wide;
      if (offset - 0x2140 < 0x3f && Settings.APUEnabled)
      {
         /* The APU's ports: a game may read them thousands of times a frame
          * while it sends the APU a program or sounds */
         IAPU.APUExecuting = true;
         IAPU.WaitCounter += 1 + wide;
         value = APU.OutPorts[offset & 3];
         if (wide)
            value |= APU.OutPorts[(offset + 1) & 3] << 8;
         return value;
      }
      OpenBus = F->bus;
      value = S9xGetPPU(offset);
      if (wide)
         value |= S9xGetPPU(offset + 1) << 8;
      return value;
   }

   if (block->kind >= SHARED && (!wide || (offset & 0xfff) < 0xfff))
   {
      const uint8_t* pointer = Memory.BWRAM + (offset & 0x7fff) - 0x6000;

      if (!S9xSA1Asleep)
         run_sa1(F, F->log_end - 1);
      if (block->kind == SHARED)
      {
         pointer = Memory.Map[address >> 12] + offset;
         if (block->ram)
            CPU.WaitAddress = CPU.PCAtOpcodeStart;
      }
      CPU.Cycles += block->speed << wide;
      value = pointer[0];
      if (wide)
         value |= pointer[1] << 8;
      if (S9xSA1Disturbs())
         set_limit(F);
      return value;
   }

   catch_up(F, address, false);
   OpenBus = F->bus;
   value = wide ? S9xGetWord(address) : S9xGetByte(address);
   F->bus = OpenBus;
   set_limit(F);
   return value;
}

/* Does this wait loop look at one of these bytes? */
static bool is_watched(const SIdle* idle, const uint8_t* pointer, bool wide)
{
   int32_t i;

   if ((uintptr_t) pointer - idle->watch >= idle->watched)
      return false;
   if (idle->in_ram)
      return true;
   for (i = 0; i < idle->polls; i++)
      if ((uintptr_t) idle->poll[i] - (uintptr_t) pointer <= wide)
         return true;
   return false;
}

static void __attribute__((noinline)) store(SLoop* F, uint32_t address, uint32_t value, bool wide)
{
   const SBlock* block = &F->map[address >> 12];
   uint32_t      offset = address & 0xffff;

   if (block->kind == REGISTERS && offset < 0x21ff)
   {
      if (offset - 0x213f < 0x41)
         run_apu(F);
      CPU.WaitAddress = NULL;
      CPU.Cycles += block->speed << wide;
      S9xSetPPU(value, offset);
      if (wide)
         S9xSetPPU(value >> 8, offset + 1);
      return;
   }

   if (block->kind >= SHARED && (!wide || (offset & 0xfff) < 0xfff))
   {
      uint8_t* pointer = Memory.BWRAM + (offset & 0x7fff) - 0x6000;

      if (block->kind == SHARED)
         pointer = Memory.Map[address >> 12] + offset;
      if (!S9xSA1Asleep || is_watched(S9xSA1Asleep, pointer, wide))
      {
         run_sa1(F, F->log_end - 1);
         S9xSA1Wake();
      }
      if (block->kind == WINDOW)
         CPU.SRAMModified = true;
      else if (pointer == SA1.WaitByteAddress1 || pointer == SA1.WaitByteAddress2)
      {
         /* One of the old speed hacks */
         SA1.Executing = SA1.S9xOpcodes != NULL;
         SA1.WaitCounter = 0;
      }
      CPU.WaitAddress = NULL;
      CPU.Cycles += block->speed << wide;
      pointer[0] = value;
      if (wide)
         pointer[1] = value >> 8;
      if (S9xSA1Disturbs())
         set_limit(F);
      return;
   }

   catch_up(F, address, true);
   OpenBus = F->bus;
   if (wide)
      S9xSetWord(value, address);
   else
      S9xSetByte(value, address);
   F->bus = OpenBus;
   set_limit(F);
}

/* "address" for run_old() if the instruction may access anything */
#define ANYWHERE 0x420b

/* Let the old function do an instruction. "address" is what it accesses. */
static void run_old(SLoop* F, uint32_t address)
{
   catch_up(F, address, true);
   S9xFixCycles();
   CPU.PCAtOpcodeStart = CPU.PC;
   CPU.Cycles += CPU.MemSpeed;
   OpenBus = F->bus;
   (*ICPU.S9xOpcodes[*CPU.PC++].S9xOpcode)();
   F->bus = OpenBus;
   set_limit(F);
}

/* The rest of the time to the next event passes, and the APU's with it */
static void wait_for_event(SLoop* F)
{
   run_apu(F);
   CPU.Cycles = CPU.NextEvent;
   APU_EXECUTE_TO_EVENT();
}

/* The CPU went back to where it last read RAM, without having written to
 * memory: it probably waits for something. This is CPUShutdown() in cpuops.c,
 * but if it returns true the caller has to clear CPU.WaitAddress. */
static bool looped_back(SLoop* F)
{
   if (!Settings.Shutdown)
      return false;
   if (CPU.WaitCounter == 0 && !(CPU.Flags & (IRQ_PENDING_FLAG | NMI_FLAG)))
   {
      wait_for_event(F);
      return true;
   }
   if (CPU.WaitCounter >= 2)
      CPU.WaitCounter = 1;
   else
      CPU.WaitCounter--;
   return false;
}

/*
 * Wait loops: what both CPUs need
 */

/* The memory map has changed. If the CPU sleeps in one of them, that ends. */
void S9xIdleForget(SIdles* idles)
{
   int32_t i;

   for (i = 0; i <= IDLE_LOOPS; i++)
      idles->idle[i].bad = true;
   memset(idles->entry, 0, sizeof(idles->entry));
   idles->patience = idles->failures = 1;
}

/* Get the free one, to record into */
SIdle* S9xIdleStart(SIdles* idles)
{
   SIdle* idle = &idles->idle[idles->free];

   idle->count = 0;
   idle->polls = 0;
   idle->status = -1;
   idle->in_ram = false;
   idle->bad = false;
   idle->changed = false;
   idle->tries = IDLE_TRIES;
   return idle;
}

typedef struct
{
   uint32_t code;
} __attribute__((packed, may_alias)) SCode;

static INLINE uint32_t code_at(const uint8_t* pc)
{
   return ((const SCode*) pc)->code;
}

static bool in_rom(const uint8_t* pointer)
{
   return pointer >= Memory.ROM && pointer < Memory.ROM + MAX_ROM_SIZE;
}

/* The next instruction */
void S9xIdleStep(SIdle* idle, const uint8_t* pc)
{
   int32_t i;

   for (i = 0; i < idle->count; i++)
      if (idle->state[i].pc == pc)
         idle->bad = true; /* been here, but not in the same state */
   idle->code[idle->count++] = code_at(pc);
   if (!in_rom(pc))
      idle->in_ram = true;
}

/* It accesses a byte: "value" is what it writes, or negative */
void S9xIdlePoll(SIdle* idle, uint8_t* pointer, int32_t value)
{
   int32_t i;

   if (value >= 0 && *pointer != value)
      idle->bad = true; /* it does change something */
   if (in_rom(pointer))
      return;
   for (i = 0; i < idle->polls; i++)
      if (idle->poll[i] == pointer)
         return;
   if (idle->polls == IDLE_POLLS)
      idle->bad = true;
   else
   {
      idle->poll[idle->polls] = pointer;
      idle->value[idle->polls++] = *pointer;
   }
}

/* It reads one of the SA-1's registers. Returns false if that's no good. */
bool S9xIdlePollSA1(SIdle* idle, uint32_t offset)
{
   switch (offset)
   {
   case 0x2300: /* the flags and the message that the SA-1 has sent, */
      S9xIdlePoll(idle, &Memory.FillRAM[0x2209], -1);
      S9xIdlePoll(idle, &Memory.FillRAM[0x2300], -1);
      return true;
   case 0x2301: /* and those for the SA-1 */
      S9xIdlePoll(idle, &Memory.FillRAM[0x2200], -1);
      S9xIdlePoll(idle, &Memory.FillRAM[0x2301], -1);
      return true;
   case 0x2302:
   case 0x2303:
   case 0x2304:
   case 0x2305:
      S9xIdlePoll(idle, &Memory.FillRAM[offset], -1);
      return true;
   case 0x230e:
      return true;
   default:
      return false;
   }
}

/* What does an instruction read and write? "p" has the flags M and X. The
 * parts that it writes to must be exact, but it may read less. Returns false
 * if that isn't known here. */
static bool registers(uint32_t code, uint32_t p, uint32_t* reads, uint32_t* writes)
{
   static const uint8_t addressing[32] = /* by the lower bits: what's in the address */
   {
      0, PART_D | PART_X | PART_DB, 0, PART_S, 0, PART_D, 0, PART_D,
      0, 0, 0, 0, 0, PART_DB, 0, 0,
      0, PART_D | PART_Y | PART_DB, PART_D | PART_DB, PART_S | PART_Y | PART_DB, 0, PART_D | PART_X, 0, PART_D | PART_Y,
      0, PART_DB | PART_Y, 0, 0, 0, PART_DB | PART_X, 0, PART_X
   };
   const uint32_t a = p & MemoryFlag ? PART_AL : PART_A;
   const uint32_t nz = PART_N | PART_Z;
   const uint32_t opcode = code & 0xff;
   uint32_t       r = 0;
   uint32_t       w = 0;

   switch (opcode)
   {
   /* BIT, and what loads, stores and compares X and Y */
   case 0x24: r = a | PART_D; w = nz | PART_V; break;
   case 0x2c: r = a | PART_DB; w = nz | PART_V; break;
   case 0x34: r = a | PART_D | PART_X; w = nz | PART_V; break;
   case 0x3c: r = a | PART_DB | PART_X; w = nz | PART_V; break;
   case 0x89: r = a; w = PART_Z; break;
   case 0xa2: w = PART_X | nz; break;
   case 0xa6: r = PART_D; w = PART_X | nz; break;
   case 0xae: r = PART_DB; w = PART_X | nz; break;
   case 0xb6: r = PART_D | PART_Y; w = PART_X | nz; break;
   case 0xbe: r = PART_DB | PART_Y; w = PART_X | nz; break;
   case 0xa0: w = PART_Y | nz; break;
   case 0xa4: r = PART_D; w = PART_Y | nz; break;
   case 0xac: r = PART_DB; w = PART_Y | nz; break;
   case 0xb4: r = PART_D | PART_X; w = PART_Y | nz; break;
   case 0xbc: r = PART_DB | PART_X; w = PART_Y | nz; break;
   case 0x86: r = PART_X | PART_D; break;
   case 0x8e: r = PART_X | PART_DB; break;
   case 0x96: r = PART_X | PART_D | PART_Y; break;
   case 0x84: r = PART_Y | PART_D; break;
   case 0x8c: r = PART_Y | PART_DB; break;
   case 0x94: r = PART_Y | PART_D | PART_X; break;
   case 0x64: r = PART_D; break;
   case 0x74: r = PART_D | PART_X; break;
   case 0x9c: r = PART_DB; break;
   case 0x9e: r = PART_DB | PART_X; break;
   case 0xe0: r = PART_X; w = nz | PART_C; break;
   case 0xe4: r = PART_X | PART_D; w = nz | PART_C; break;
   case 0xec: r = PART_X | PART_DB; w = nz | PART_C; break;
   case 0xc0: r = PART_Y; w = nz | PART_C; break;
   case 0xc4: r = PART_Y | PART_D; w = nz | PART_C; break;
   case 0xcc: r = PART_Y | PART_DB; w = nz | PART_C; break;
   /* Branches and jumps */
   case 0x10: case 0x30: r = PART_N; break;
   case 0x50: case 0x70: r = PART_V; break;
   case 0x90: case 0xb0: r = PART_C; break;
   case 0xd0: case 0xf0: r = PART_Z; break;
   case 0x42: case 0xdb: r = nz | PART_C | PART_V; break; /* waits, and may branch */
   case 0x80: case 0x82: case 0x4c: case 0x5c: case 0x6c: case 0xdc: break;
   case 0x7c: r = PART_X; break;
   case 0x20: case 0x22: case 0x60: case 0x6b: r = w = PART_S; break;
   case 0xfc: r = PART_S | PART_X; w = PART_S; break;
   /* The stack */
   case 0x48: r = PART_S | a; w = PART_S; break;
   case 0xda: r = PART_S | PART_X; w = PART_S; break;
   case 0x5a: r = PART_S | PART_Y; w = PART_S; break;
   case 0x8b: r = PART_S | PART_DB; w = PART_S; break;
   case 0x0b: case 0xd4: r = PART_S | PART_D; w = PART_S; break;
   case 0x4b: case 0xf4: case 0x62: r = w = PART_S; break;
   case 0x68: r = PART_S; w = PART_S | a | nz; break;
   case 0xfa: r = PART_S; w = PART_S | PART_X | nz; break;
   case 0x7a: r = PART_S; w = PART_S | PART_Y | nz; break;
   case 0xab: r = PART_S; w = PART_S | PART_DB | nz; break;
   case 0x2b: r = PART_S; w = PART_S | PART_D | nz; break;
   /* From one register to another, or the same */
   case 0x1a: case 0x3a: r = a; w = a | nz; break;
   case 0x0a: case 0x4a: r = a; w = a | nz | PART_C; break;
   case 0x2a: case 0x6a: r = a | PART_C; w = a | nz | PART_C; break;
   case 0xe8: case 0xca: r = PART_X; w = PART_X | nz; break;
   case 0xc8: case 0x88: r = PART_Y; w = PART_Y | nz; break;
   case 0xaa: r = PART_A; w = PART_X | nz; break;
   case 0xa8: r = PART_A; w = PART_Y | nz; break;
   case 0x8a: r = PART_X; w = a | nz; break;
   case 0x98: r = PART_Y; w = a | nz; break;
   case 0x9b: r = PART_X; w = PART_Y | nz; break;
   case 0xbb: r = PART_Y; w = PART_X | nz; break;
   case 0xba: r = PART_S; w = PART_X | nz; break;
   case 0x9a: r = PART_X; w = PART_S; break;
   case 0x5b: r = PART_A; w = PART_D | nz; break;
   case 0x7b: r = PART_D; w = PART_A | nz; break;
   case 0x1b: r = PART_A; w = PART_S; break;
   case 0x3b: r = PART_S; w = PART_A | nz; break;
   case 0xeb: r = PART_A; w = PART_A | nz; break;
   /* Flags. SEP clears the high bytes of X and Y. */
   case 0x18: case 0x38: w = PART_C; break;
   case 0xb8: w = PART_V; break;
   case 0xc2:
   case 0xe2:
      code >>= 8;
      w = (code & Carry ? PART_C : 0) | (code & Zero ? PART_Z : 0) | (code & Negative ? PART_N : 0) |
          (code & Overflow ? PART_V : 0) | (opcode == 0xe2 && (code & IndexFlag) ? PART_XH : 0);
      break;
   case 0xea: case 0xcb: break;
   default:
      if ((opcode & 0x1f) != 0x09 && !addressing[opcode & 0x1f] && (opcode & 0x1f) != 0x0f)
         return false; /* what changes memory, and a few others */
      r = addressing[opcode & 0x1f];
      switch (opcode >> 5)
      {
      case 3: /* ADC */
      case 7: /* SBC */
         r |= a | PART_C;
         w = a | nz | PART_C | PART_V;
         break;
      case 4: /* STA */
         r |= a;
         break;
      case 5: /* LDA */
         w = a | nz;
         break;
      case 6: /* CMP */
         r |= a;
         w = nz | PART_C;
         break;
      default: /* ORA, AND, EOR */
         r |= a;
         w = a | nz;
      }
   }
   *reads = r;
   *writes = w;
   return true;
}

/* Which parts must be the same before each instruction for the loop to go on
 * in the same way? Those that it reads before it writes to them. */
static void find_needs(SIdle* idle)
{
   uint32_t reads[IDLE_STEPS];
   uint32_t needs = PART_REST;
   uint32_t written = 0;
   int32_t  i;

   for (i = 0; i < idle->count; i++)
   {
      uint32_t writes;

      if (!registers(idle->code[i], idle->state[i].dp >> 16, &reads[i], &writes))
      {
         /* All must be the same, then */
         for (i = 0; i < idle->count; i++)
            idle->writes[i] = idle->needs[i] = PART_ALL;
         idle->written = PART_ALL;
         return;
      }
      idle->writes[i] = writes;
      written |= writes;
   }
   idle->written = written;
   for (i = idle->count * 2 - 1; i >= 0; i--)
   {
      int32_t at = i < idle->count ? i : i - idle->count;

      needs = (needs & ~idle->writes[at]) | reads[at];
      idle->needs[at] = needs;
   }
}

/* In which parts are they different? */
uint32_t S9xIdleDifference(const SState* a, const SState* b)
{
   uint32_t ax = a->ax ^ b->ax;
   uint32_t ys = a->ys ^ b->ys;
   uint32_t dp = a->dp ^ b->dp;
   uint32_t parts = 0;

   if (ax & 0x000000ff)
      parts |= PART_AL;
   if (ax & 0x0000ff00)
      parts |= PART_AH;
   if (ax & 0xffff0000)
      parts |= PART_X;
   if (ys & 0x0000ffff)
      parts |= PART_Y;
   if (ys & 0xffff0000)
      parts |= PART_S;
   if (dp & 0x0000ffff)
      parts |= PART_D;
   if (dp & (Carry << 16))
      parts |= PART_C;
   if (dp & (Zero << 16))
      parts |= PART_Z;
   if (dp & (Negative << 16))
      parts |= PART_N;
   if (dp & (Overflow << 16))
      parts |= PART_V;
   if (a->db != b->db)
      parts |= PART_DB;
   if ((dp & ~((uint32_t) (Carry | Zero | Negative | Overflow) << 16 | 0xffff)) || a->pb != b->pb || a->pc != b->pc ||
       a->pcbase != b->pcbase || a->speed != b->speed)
      parts |= PART_REST;
   return parts;
}

/* Take only these parts from "state", and the others from "start" */
static void mix_states(SState* state, const SState* start, uint32_t parts)
{
   uint32_t ax = 0;
   uint32_t ys = 0;
   uint32_t dp = 0;

   if (parts & PART_AL)
      ax |= 0x000000ff;
   if (parts & PART_AH)
      ax |= 0x0000ff00;
   if (parts & PART_XH)
   {
      ax |= 0xff000000;
      ys |= 0x0000ff00;
   }
   if (parts & PART_X)
      ax |= 0xffff0000;
   if (parts & PART_Y)
      ys |= 0x0000ffff;
   if (parts & PART_S)
      ys |= 0xffff0000;
   if (parts & PART_D)
      dp |= 0x0000ffff;
   if (!(parts & PART_C))
      dp |= Carry << 16;
   if (!(parts & PART_Z))
      dp |= Zero << 16;
   if (!(parts & PART_N))
      dp |= Negative << 16;
   if (!(parts & PART_V))
      dp |= Overflow << 16;
   dp ^= 0xffff0000; /* the other flags come from "state" */
   state->ax = (state->ax & ax) | (start->ax & ~ax);
   state->ys = (state->ys & ys) | (start->ys & ~ys);
   state->dp = (state->dp & dp) | (start->dp & ~dp);
   if (!(parts & PART_DB))
      state->db = start->db;
}

/* The state before the instruction "at" of the loop, so many instructions
 * after it was in the state "start" */
void S9xIdleState(SState* state, const SIdle* idle, int32_t at, uint32_t steps, const SState* start)
{
   uint32_t written = idle->written;

   *state = idle->state[at];
   if (steps < idle->count)
   {
      /* Still in the first round */
      written = 0;
      while (steps-- > 0)
      {
         at = at > 0 ? at - 1 : idle->count - 1;
         written |= idle->writes[at];
      }
   }
   mix_states(state, start, written);
}

/* The CPU is back at the first instruction, in the state "end" */
bool S9xIdleFinish(SIdles* idles, const SState* end)
{
   SIdle*      idle = &idles->idle[idles->free];
   SIdleEntry* entry = &idles->entry[IDLE_INDEX(idle->state[0].pc)];
   uintptr_t   low = ~(uintptr_t) 0;
   uintptr_t   high = 0;
   uint32_t    written = 0;
   int32_t     i;

   if (idle->bad || !S9xIdleSameMemory(idle))
      return false;
   find_needs(idle);
   if (S9xIdleDifference(&idle->state[0], end) & idle->needs[0])
      return false;
   if (idle->state[0].bus != end->bus)
   {
      idles->patience = 1; /* that was the first round: try again */
      return false;
   }
   /* That may have been the first round. What an instruction writes to is the
    * same from there on in the next ones. */
   idle->state[0] = *end;
   for (i = 1; i < idle->count; i++)
   {
      written |= idle->writes[i - 1];
      mix_states(&idle->state[i], end, written);
   }

   /* What could the SA-1 write to? */
   for (i = 0; i < idle->polls + (idle->in_ram ? idle->count : 0); i++)
   {
      uint8_t*  pointer = i < idle->polls ? idle->poll[i] : idle->state[i - idle->polls].pc;
      uintptr_t address = (uintptr_t) pointer;

      if (in_shared_memory(pointer))
      {
         if (address < low)
            low = address;
         if (i >= idle->polls)
            address += 3;
         if (address > high)
            high = address;
      }
   }
   idle->watch = low - 2; /* it may be the last one of three bytes */
   idle->watched = high ? high - low + 3 : 0;

   /* It replaces the one that was at the same place, or the oldest one */
   if (entry->pc == idle->state[0].pc)
      idles->free = entry->idle - idles->idle;
   else
   {
      if (idles->oldest == idles->free)
         idles->oldest = (idles->oldest + 1) % (IDLE_LOOPS + 1);
      idles->free = idles->oldest;
      idles->oldest = (idles->oldest + 1) % (IDLE_LOOPS + 1);
   }
   for (i = 0; i < 64; i++)
      if (idles->entry[i].idle == &idles->idle[idles->free])
         idles->entry[i].pc = NULL;

   for (i = idle->count - 1; i >= 0; i--)
   {
      entry = &idles->entry[IDLE_INDEX(idle->state[i].pc)];
      entry->pc = idle->state[i].pc;
      entry->idle = idle;
      entry->step = i;
   }
   idles->patience = idles->failures = 1;
   return true;
}

/* It was no wait loop. If it wasn't a known one that has changed, the next
 * try comes later. */
void S9xIdleFailed(SIdles* idles)
{
   if (idles->patience > 0)
      return;
   if (idles->failures < IDLE_PATIENCE)
      idles->failures *= 2;
   idles->patience = idles->failures;
}

bool S9xIdleSameCode(const SIdle* idle)
{
   int32_t i;

   for (i = 0; i < idle->count; i++)
      if (code_at(idle->state[i].pc) != idle->code[i])
         return false;
   return true;
}

/* Do the bytes that the loop looks at still have the same values? */
bool S9xIdleSameMemory(const SIdle* idle)
{
   int32_t i;

   if (idle->status >= 0 && idle->status != REGISTER_4212())
      return false;
   for (i = 0; i < idle->polls; i++)
      if (*idle->poll[i] != idle->value[i])
         return false;
   return true;
}

/*
 * The main CPU's
 */

STATE_FUNCTIONS(ICPU, CPU, CPU.MemSpeed, loop.bus)

/* Is there an end to the loop that the CPU sleeps in? */
bool S9xCPULoopEnds(const SIdle* idle)
{
   return (CPU.Flags && !interrupt_masked()) || idle->bad || !S9xIdleSameMemory(idle) ||
          (idle->in_ram && !S9xIdleSameCode(idle));
}

/* A byte is about to be read, or written if "value" is not negative */
void S9xCPULoopAccess(uint32_t address, int32_t value)
{
   SIdle*   idle = &loop.idles.idle[loop.idles.free];
   uint32_t block = (address >> MEMMAP_SHIFT) & MEMMAP_MASK;
   uint32_t offset = address & 0xffff;
   uint8_t* pointer = value < 0 ? Memory.Map[block] : Memory.WriteMap[block];

   if (pointer >= (uint8_t*) MAP_LAST && (value < 0 || is_plain(pointer)))
      S9xIdlePoll(idle, pointer + offset, value);
   else if (value < 0 && pointer == (uint8_t*) MAP_CPU && offset == 0x4210 && Memory.FillRAM[offset] == Model->_5A22)
      S9xIdlePoll(idle, &Memory.FillRAM[offset], value); /* reading has cleared it already */
   else if (value < 0 && pointer == (uint8_t*) MAP_CPU && offset - 0x4213 < 13)
      S9xIdlePoll(idle, &Memory.FillRAM[offset], value); /* results of a multiplication, and the joypads */
   else if (value < 0 && pointer == (uint8_t*) MAP_CPU && offset == 0x4212)
   {
      if (idle->status >= 0 && idle->status != REGISTER_4212())
         idle->bad = true;
      idle->status = REGISTER_4212();
      idle->pace[idle->count - 1].kind = PACE_TIMED;
   }
   else if (value < 0 && pointer == (uint8_t*) MAP_BWRAM)
      S9xIdlePoll(idle, Memory.BWRAM + (offset & 0x7fff) - 0x6000, value);
   else if (value >= 0 || pointer != (uint8_t*) MAP_PPU || !Settings.SA1 || !S9xIdlePollSA1(idle, offset))
      idle->bad = true;
}

/* What does the loop do with CPU.WaitAddress if it goes round and round? */
static void find_rounds(SIdle* idle)
{
   int32_t wait = WAIT_KEEP;
   int32_t clocks = 0;
   bool    skips = true;
   int32_t i;

   for (i = 0; i < idle->count * 2; i++)
   {
      int32_t      at = i < idle->count ? i : i - idle->count;
      const SPace* pace = &idle->pace[at];

      idle->steady[at] = wait;
      if (pace->wait != WAIT_KEEP)
         wait = pace->wait;
      if (i >= idle->count)
      {
         clocks += pace->clocks;
         if (pace->target == wait || pace->kind >= PACE_EVENT)
            skips = false;
      }
   }
   idle->keeps = wait == WAIT_KEEP;
   idle->round = skips ? clocks : 0;
   idle->per_round = 65536 / clocks;
   idle->per_count = 65536 / idle->count;
}

/* Run a round of the loop that the CPU is in: at least one instruction, and
 * no more after the next event is due or an interrupt comes. Returns false if
 * it's no wait loop. */
static bool record_idle(SLoop* F)
{
   SIdle*         idle = S9xIdleStart(&F->idles);
   uint32_t       flags = ICPU.Registers.P.W & (IRQ | Decimal);
   const uint8_t* target[IDLE_STEPS];
   int32_t        i, j;

   get_state(&idle->state[0]);
   do
   {
      SPace*   pace = &idle->pace[idle->count];
      uint8_t* pc = CPU.PC;
      uint8_t* wait = CPU.WaitAddress;
      uint8_t* marker = Memory.FillRAM; /* no instruction is there */
      uint32_t opcode = *pc;
      int32_t  speed = CPU.MemSpeed;
      int32_t  cycles = CPU.Cycles;
      int32_t  event = CPU.NextEvent;
      int32_t  clocks;

      pace->kind = 0;
      target[idle->count] = NULL;
      S9xIdleStep(idle, pc);

      *F->log_end++ = F->limit - cycles;
      CPU.WaitAddress = marker;
      S9xCPULoopRecording = true;
      run_old(F, ANYWHERE);
      S9xCPULoopRecording = false;

      if (CPU.WaitAddress == marker)
      {
         CPU.WaitAddress = wait;
         pace->wait = WAIT_KEEP;
      }
      else if (!CPU.WaitAddress)
         pace->wait = WAIT_NULL;
      else if (CPU.WaitAddress == pc)
         pace->wait = idle->count - 1;
      else
         idle->bad = true;

      clocks = CPU.Cycles - cycles;
      if (opcode == 0x42 || opcode == 0xdb || (opcode == 0xcb && Settings.Shutdown))
      {
         /* It has waited for the event already */
         pace->kind = CPU.Cycles == event ? PACE_EVENT : PACE_EVENT6;
         clocks = speed;
      }
      else if (Settings.Shutdown && ((opcode & 0x1f) == 0x10 || opcode == 0x80) && clocks > speed * 2)
      {
         target[idle->count - 1] = CPU.PC;
         if (CPU.PC == CPU.WaitAddress && looped_back(F))
            CPU.WaitAddress = NULL;
      }
      pace->clocks = clocks;
      if (F->has_sa1)
         run_sa1(F, F->log_end); /* it may interrupt this */

      if (idle->bad || clocks > 255 || CPU.NextEvent != event ||
          (ICPU.Registers.P.W & (IRQ | Decimal | Emulation)) != flags || /* it isn't in emulation mode */
          (opcode == 0xcb && CPU.PC != pc)) /* the SA-1 has ended this WAI at once */
         return false;
      if (CPU.PC == idle->state[0].pc)
      {
         SState end;

         get_state(&end);
         if (!S9xIdleFinish(&F->idles, &end))
            return false;
         for (i = 0; i < idle->count; i++)
         {
            idle->pace[i].target = NOWHERE;
            for (j = 0; j < idle->count; j++)
               if (target[i] == idle->state[j].pc)
                  idle->pace[i].target = j;
         }
         find_rounds(idle);
         idle->nap.all = NO_NAP;
         return true;
      }
      get_state(&idle->state[idle->count]);
   } while (idle->count < IDLE_STEPS && CPU.Cycles < CPU.NextEvent && !finishedFrame &&
            (!CPU.Flags || interrupt_masked()));
   return false;
}

/* Where the CPU is in a wait loop */
typedef struct
{
   int32_t  at;    /* the next instruction, */
   int32_t  last;  /* and the one before it, or -1 */
   int32_t  wait;  /* CPU.WaitAddress, like in SPace */
   int32_t  rem;
   int32_t* lg;
   bool     blocked;
} SWalk;

/* Go on for so many instructions, but only up to the limit, and not beyond one
 * that goes back to CPU.WaitAddress or waits for the event: that returns true.
 * Only the last one's entry in the log is right. */
static bool walk(const SIdle* idle, SWalk* w, int32_t instructions)
{
   bool skips = w->rem > idle->round && idle->round > 0;

   for (;;)
   {
      const SPace* pace = &idle->pace[w->at];

      if (skips && (w->wait == idle->steady[w->at] || (idle->keeps && w->wait >= WAIT_OTHER)))
      {
         /* From here on each round is like the one before: leave out all that
          * fit in, if there is at least one instruction left */
         int32_t rounds = ((w->rem - 1) * idle->per_round) >> 16;
         int32_t most = ((instructions - 1) * idle->per_count) >> 16;

         if (rounds > most)
            rounds = most;
         if (rounds > 0)
         {
            w->rem -= rounds * idle->round;
            w->lg += rounds * idle->count;
            w->last = (w->at > 0 ? w->at : idle->count) - 1;
            w->lg[-1] = w->rem + idle->pace[w->last].clocks;
            instructions -= rounds * idle->count;
         }
         skips = false;
      }

      if (pace->kind == PACE_TIMED && w->rem <= pace->clocks)
      {
         w->blocked = true; /* it may read something else this time */
         return false;
      }
      *w->lg++ = w->rem;
      w->rem -= pace->clocks;
      if (pace->wait != WAIT_KEEP)
         w->wait = pace->wait;
      w->last = w->at;
      if (++w->at == idle->count)
         w->at = 0;
      if (pace->target == w->wait || pace->kind >= PACE_EVENT)
         return true;
      if (w->rem <= 0 || --instructions <= 0)
         return false;
   }
}

/* An instruction of the APU takes no more clocks than this */
#define APU_LONGEST 300

/* wait_for_event(), for a last instruction that begins at "last" */
static void apu_to_event(SLoop* F, int32_t last)
{
   int32_t event = CPU.NextEvent;

   if (!IAPU.APUExecuting)
      return;
   if (event - last <= APU_LONGEST || APU.Cycles >= event)
   {
      if (APU.Cycles <= last)
      {
         S9xAPULoop(last);
         if (unlikely(!IAPU.APUExecuting))
            end_turn(F, F->log);
      }
      APU_EXECUTE_TO_EVENT();
      return;
   }

   /* Both parts at once. It makes a difference in which one it stops itself. */
   S9xAPULoop(event - 1);
   if (unlikely(!IAPU.APUExecuting))
   {
      if (S9xAPUStopped <= last)
         end_turn(F, F->log);
      else
      {
         IAPU.APUExecuting = true;
         APU.Cycles = event;
      }
   }
}

/* Has the main CPU been in this state before at the start of a sleep? */
static INLINE bool same_nap(const SLoop* F, const SNap* nap, const SWalk* w, uint32_t counter)
{
   return w->rem > nap->all && w->at == nap->at && w->wait == nap->wait && counter == nap->counter &&
          !CPU.Flags && F->log_apu == F->log;
}

/* The CPU is at the instruction "at" of a wait loop: sleep until something
 * happens. Returns true if go_on() has to look at it again. */
static bool sleep_in(SLoop* F, SIdle* idle, int32_t at)
{
   uint8_t* other = CPU.WaitAddress;
   uint8_t* start = CPU.PCAtOpcodeStart;
   bool     more = false;
   bool     changed = false;
   bool     waiting;
   uint32_t steps = 0;
   SWalk    w;
   int32_t  i;

   if ((idle->code[at] & 0xff) == 0xcb)
      CPU.WaitingForInterrupt = true;
   waiting = CPU.WaitingForInterrupt;

   w.at = at;
   w.last = -1;
   w.wait = other ? WAIT_OTHER : WAIT_NULL;
   w.blocked = false;
   for (i = 0; i < idle->count; i++)
      if (idle->state[i].pc == other)
         w.wait = i;

   /* These two show if HDMA has set CPU.WaitAddress */
   CPU.WaitAddress = NULL;
   CPU.PCAtOpcodeStart = Memory.FillRAM;
   if (F->limit != CPU.NextEvent)
   {
      run_apu(F);
      F->limit = CPU.NextEvent;
   }
   F->sleeping = idle;

   for (;;)
   {
      bool     sa1 = F->has_sa1 && S9xSA1Awake() && (idle->watched || S9xSA1Disturbs());
      uint32_t counter = CPU.WaitCounter < 2 ? CPU.WaitCounter : 2;
      SNap*    nap = &idle->nap;

      w.rem = F->sleep_rem = F->limit - CPU.Cycles;
      F->sleep_at = w.at;
      if (!sa1 && same_nap(F, nap, &w, counter))
      {
         F->log_end = F->log_apu = F->log + nap->steps;
         apu_to_event(F, CPU.Cycles + nap->clocks);
         CPU.Cycles = CPU.NextEvent + nap->late;
         if (nap->counter_then != NOWHERE)
            CPU.WaitCounter = nap->counter_then;
         w.at = nap->next;
         w.last = nap->last;
         w.wait = nap->wait_then;
      }
      else
      {
         SNap  this_nap;
         bool  counted = false;

         this_nap.at = w.at;
         this_nap.wait = w.wait;
         this_nap.counter = counter;
         this_nap.all = sa1 || CPU.Flags ? NO_NAP : 0;

         w.lg = F->log;
         if (sa1)
            S9xSA1Watch(idle);
         do
         {
            SWalk before = w;
            bool  special = walk(idle, &w, LOG_SIZE);

            if (sa1)
            {
               /* All its turns but the last one, which comes after the event or
                * whatever makes this one special */
               int32_t turns = w.lg - F->log_sa1 - 1;

               if (turns > 0)
               {
                  F->log_sa1 += S9xSA1Turns(turns);
                  if (S9xCPULoopEnds(idle))
                  {
                     /* It ended the loop: back to where that was */
                     turns = F->log_sa1 - before.lg;
                     w = before;
                     if (turns > 0)
                        walk(idle, &w, turns);
                     changed = true;
                     break;
                  }
               }
            }
            if (special)
            {
               bool    waits = idle->pace[w.last].kind >= PACE_EVENT;
               int32_t all = F->sleep_rem - w.rem;

               CPU.Cycles = F->limit - w.rem;
               F->log_end = w.lg;
               this_nap.late = 0;
               if (waits)
               {
                  wait_for_event(F);
                  if (idle->pace[w.last].kind == PACE_EVENT6)
                  {
                     CPU.Cycles += ONE;
                     this_nap.late = ONE;
                  }
               }
               else
               {
                  counted = true;
                  waits = looped_back(F);
                  if (waits)
                     w.wait = WAIT_NULL;
               }
               w.rem = F->limit - CPU.Cycles;
               if (waits && this_nap.all != NO_NAP)
               {
                  this_nap.all = all;
                  this_nap.clocks = all - idle->pace[w.last].clocks;
                  this_nap.steps = w.lg - F->log;
                  this_nap.last = w.last;
                  this_nap.next = w.at;
                  this_nap.wait_then = w.wait;
                  this_nap.counter_then = counted ? CPU.WaitCounter : NOWHERE;
                  *nap = this_nap;
               }
            }
         } while (w.rem > 0 && !w.blocked);
         if (sa1)
            S9xSA1Watch(NULL);

         CPU.Cycles = F->limit - w.rem;
         F->log_end = w.lg;
      }

      steps += F->log_end - F->log;
      F->bus = idle->state[w.at].bus;
      if (sa1)
         run_sa1(F, w.lg); /* it may end this loop */
      if (w.blocked || changed)
         break;

      after_instruction(F);
      if (CPU.WaitAddress)
      {
         CPU.WaitAddress = NULL;
         w.wait = w.last;
      }
      if (finishedFrame || waiting != CPU.WaitingForInterrupt || (CPU.Flags && !interrupt_masked()))
      {
         more = true;
         break;
      }
      F->log_sa1 = F->log_apu = F->log_end = F->log;
      F->limit = CPU.NextEvent;
      F->masked = CPU.Flags != 0;
      if (!S9xIdleSameMemory(idle) || (idle->in_ram && !S9xIdleSameCode(idle)) || F->bus != idle->state[w.at].bus)
         break;
   }

   run_apu(F); /* the log isn't good for anything else */
   if (F->has_sa1)
      run_sa1(F, F->log_end);
   F->sleeping = NULL;
   wake_up(&F->idles, idle, w.at, steps);
   CPU.MemSpeed = idle->state[w.at].speed;
   CPU.MemSpeedx2 = CPU.MemSpeed * 2;
   if (waiting && !CPU.WaitingForInterrupt)
      CPU.PC++; /* S9xSetIRQ() has ended the WAI */
   if (w.wait == WAIT_OTHER)
      CPU.WaitAddress = other;
   else if (w.wait != WAIT_NULL)
      CPU.WaitAddress = idle->state[w.wait].pc;
   CPU.PCAtOpcodeStart = w.last < 0 ? start : idle->state[w.last].pc;
   if (CPU.Flags && (changed || (w.blocked && !interrupt_masked())))
      return true;
   if (!more)
      set_limit(F);
   return more;
}

/* Something happened at an event, or the CPU is or could be in a wait loop.
 * Returns when it has to run on, or false at the end of a frame. */
static bool __attribute__((noinline)) go_on(SLoop* F)
{
   while (!finishedFrame)
   {
      const SIdleEntry* entry;

      before_instruction(F);
      if (CPU.Flags && (!F->masked || *CPU.PC == 0xcb))
         return true;
      if (F->owed && !S9xSA1Asleep)
         run_sa1(F, F->log_end); /* a wait loop may look at what it does */

      switch (look_up(&F->idles, &entry))
      {
      case IDLE_SLEEP:
         if (!sleep_in(F, entry->idle, entry->step))
            return true;
         break;
      case IDLE_RECORD:
         if (CheckEmulation())
         {
            S9xIdleFailed(&F->idles);
            return true;
         }
         if (!record_idle(F))
            S9xIdleFailed(&F->idles);
         after_instruction(F);
         break;
      default:
         return true;
      }
   }
   return false;
}

/* An event is over. Is there nothing to do but to go on at pc? */
static bool quiet(SLoop* F, const uint8_t* pc)
{
   if (CPU.Flags || finishedFrame || F->idles.patience <= 1 || F->idles.entry[IDLE_INDEX(pc)].pc == pc)
      return false;
   F->idles.patience--;
   F->log_sa1 = F->log_apu = F->log_end = F->log;
   F->limit = F->has_sa1 && lockstep() ? CPU.Cycles : CPU.NextEvent;
   F->masked = false;
   return true;
}

/* Between the local variables and the old code's structures */
#define SAVE_CPU \
   SAVE_REGISTERS(ICPU, CPU) \
   CPU.MemSpeed = ms; \
   CPU.MemSpeedx2 = ms * 2;
#define SAVE_CLOCK \
   CPU.PC = (uint8_t*) pc; \
   CPU.WaitAddress = (uint8_t*) wait; \
   CPU.Cycles = F->limit - rem; \
   F->log_end = lg;

#define LOAD_CPU \
   LOAD_REGISTERS(ICPU, CPU) \
   pc = CPU.PC; \
   ms = CPU.MemSpeed; \
   LOAD_CLOCK
#define LOAD_CLOCK \
   wait = (uintptr_t) CPU.WaitAddress; \
   rem = F->limit - CPU.Cycles; \
   lg = F->log_end;

/* On to the next instruction. "last" is where the one before starts: HDMA
 * wants to know (CPU.PCAtOpcodeStart), so it's worked out for an event only. */
#define DISPATCH \
   { \
      uint32_t op_ = *pc++; \
      *lg++ = rem; \
      rem -= ms; \
      goto *tab[op_]; \
   }
#define NEXT(last) \
   { \
      if (unlikely(rem <= 0)) \
      { \
         start = (last); \
         goto stop; \
      } \
      DISPATCH \
   }

#define LOOPED \
   if (unlikely((uintptr_t) pc == wait)) \
      goto looped;
#define CYC(clocks)   rem -= (clocks);
#define BUS(value)    F->bus = (value);
#define XONE          (F->pl & IndexFlag ? ONE : 0)
#define CLRWAIT       wait = 0;
#define IRQFLAG(length) \
   if (unlikely(F->masked)) \
   { \
      start = pc - (length); \
      goto irq_flag; \
   }

/* An access to ea can't be done here: go back to the start of the instruction,
 * of which "len" bytes are behind pc. The second one is for instructions that
 * may access something else too, or whose ea is not yet known. */
#define LEAVE(len)    { pc -= (len); goto slow; }
#define LEAVEA(len)   { pc -= (len); goto slow_anywhere; }

#define BLOCK(address)  const SBlock* b_ = &F->map[(address) >> 12];
/* The second byte of a word may be in another block, and OpenBus gets the
 * first one then */
#define LAST(address)   (!(((address) + 1) & 0xfff))
#define WAIT(len)       wait ^= (wait ^ ((uintptr_t) pc - (len))) & (intptr_t) b_->ram;

#define READ8(value, len, LEAVE) \
   { \
      BLOCK(ea) \
      const uint8_t* p_ = b_->read; \
      if (unlikely(!p_)) \
         LEAVE(len) \
      value = p_[ea]; \
      rem -= b_->speed; \
      WAIT(len) \
   }
#define READ16(value, len, LEAVE) \
   { \
      BLOCK(ea) \
      const uint8_t* p_ = b_->read; \
      if (unlikely(!p_ || LAST(ea))) \
         LEAVE(len) \
      p_ += ea; \
      value = p_[0] | (p_[1] << 8); \
      rem -= b_->speed * 2; \
      WAIT(len) \
   }
#define WRITE8(value, len, LEAVE) \
   { \
      BLOCK(ea) \
      uint8_t* p_ = b_->write; \
      if (unlikely(!p_)) \
         LEAVE(len) \
      p_[ea] = (value); \
      rem -= b_->speed; \
      wait = 0; \
   }
#define RD8(value, len)    READ8(value, len, LEAVE)
#define RD8A(value, len)   READ8(value, len, LEAVEA)
#define RD16(value, len)   READ16(value, len, LEAVE)
#define RD16A(value, len)  READ16(value, len, LEAVEA)
#define WR8(value, len)    WRITE8(value, len, LEAVE)
#define WR8A(value, len)   WRITE8(value, len, LEAVEA)
#define WR16(value, len) \
   { \
      BLOCK(ea) \
      uint8_t* p_ = b_->write; \
      if (unlikely(!p_ || LAST(ea))) \
         LEAVE(len) \
      p_ += ea; \
      p_[0] = (value); \
      p_[1] = (value) >> 8; \
      rem -= b_->speed * 2; \
      wait = 0; \
   }

/* Read, change and write */
#define RM8(value, len) \
   { \
      BLOCK(ea) \
      const uint8_t* p_ = b_->read; \
      if (unlikely(!p_ || !b_->write)) \
         LEAVE(len) \
      value = p_[ea]; \
   }
#define WM8(value) \
   { \
      BLOCK(ea) \
      b_->write[ea] = (value); \
      rem -= b_->speed * 2; \
      wait = 0; \
   }
#define RM16(value, len) \
   { \
      BLOCK(ea) \
      const uint8_t* p_ = b_->read; \
      if (unlikely(!p_ || !b_->write || LAST(ea))) \
         LEAVE(len) \
      p_ += ea; \
      value = p_[0] | (p_[1] << 8); \
   }
#define WM16(value) \
   { \
      BLOCK(ea) \
      uint8_t* p_ = b_->write + ea; \
      p_[0] = (value); \
      p_[1] = (value) >> 8; \
      rem -= b_->speed * 4; \
      wait = 0; \
   }

/* The first 8 KB of bank 0, where most direct pages and all stacks are */
#define RDZ8(value, len) \
   { \
      if (unlikely(ea >= 0x2000)) \
         LEAVE(len) \
      value = ram[ea]; \
      rem -= SLOW; \
      wait = (uintptr_t) pc - (len); \
   }
#define RDZ16(value, len) \
   { \
      if (unlikely(ea >= 0x2000 || LAST(ea))) \
         LEAVE(len) \
      value = ram[ea] | (ram[ea + 1] << 8); \
      rem -= SLOW * 2; \
      wait = (uintptr_t) pc - (len); \
   }
#define WRZ8(value, len) \
   { \
      if (unlikely(ea >= 0x2000)) \
         LEAVE(len) \
      ram[ea] = (value); \
      rem -= SLOW; \
      wait = 0; \
   }
#define WRZ16(value, len) \
   { \
      if (unlikely(ea >= 0x1fff)) \
         LEAVE(len) \
      ram[ea] = (value); \
      ram[ea + 1] = (value) >> 8; \
      rem -= SLOW * 2; \
      wait = 0; \
   }
#define RMZ8(value, len)   RDZ8(value, len)
#define RMZ16(value, len)  RDZ16(value, len)
#define WMZ8(value, len)   WRZ8(value, len)
#define WMZ16(value, len)  WRZ16(value, len)
/* A pointer: where it points to is yet unknown */
#define PTR16(value, len) \
   { \
      if (unlikely(ea >= 0x2000 || LAST(ea))) \
         LEAVEA(len) \
      value = ram[ea] | (ram[ea + 1] << 8); \
      rem -= SLOW * 2; \
      wait = (uintptr_t) pc - (len); \
   }
#define PTR24(value, len) \
   { \
      if (unlikely(ea >= 0x1ffe || LAST(ea))) \
         LEAVEA(len) \
      value = ram[ea] | (ram[ea + 1] << 8) | (ram[ea + 2] << 16); \
      rem -= SLOW * 3; \
      wait = (uintptr_t) pc - (len); \
   }

#define PUSH8(value, len) \
   { \
      if (unlikely(s - 1 >= 0x1fff)) \
         LEAVEA(len) \
      ram[s] = (value); \
      s--; \
      rem -= SLOW; \
      wait = 0; \
   }
#define PUSH16(value, len) \
   { \
      if (unlikely(s - 2 >= 0x1ffe)) \
         LEAVEA(len) \
      ram[s] = (value) >> 8; \
      ram[s - 1] = (value); \
      s -= 2; \
      rem -= SLOW * 2; \
      wait = 0; \
   }
#define PUSH24(bank, value, len) \
   { \
      if (unlikely(s - 3 >= 0x1ffd)) \
         LEAVEA(len) \
      ram[s] = (bank); \
      ram[s - 1] = (value) >> 8; \
      ram[s - 2] = (value); \
      s -= 3; \
      rem -= SLOW * 3; \
      wait = 0; \
   }
#define PULL8(value, len) \
   { \
      if (unlikely(s >= 0x1fff)) \
         LEAVEA(len) \
      value = ram[s + 1]; \
      s++; \
      rem -= SLOW; \
      wait = (uintptr_t) pc - (len); \
   }
#define PULL16(value, len) \
   { \
      if (unlikely(s >= 0x1ffe)) \
         LEAVEA(len) \
      value = ram[s + 1] | (ram[s + 2] << 8); \
      s += 2; \
      rem -= SLOW * 2; \
      wait = (uintptr_t) pc - (len); \
   }
#define PULL24(value, bank, len) \
   { \
      if (unlikely(s >= 0x1ffd)) \
         LEAVEA(len) \
      value = ram[s + 1] | (ram[s + 2] << 8); \
      bank = ram[s + 3]; \
      s += 3; \
      rem -= SLOW * 3; \
      wait = (uintptr_t) pc - (len); \
   }

#define JUMP(address) \
   { \
      ea = (address); \
      { \
         BLOCK(ea) \
         uint8_t* p_ = (uint8_t*) b_->read; \
         if (unlikely(!p_)) \
            goto jump; \
         ms = b_->speed; \
         pc = p_ + ea; \
         F->pcbase = p_ + (ea & 0xff0000); \
      } \
   }

/* What the instructions do that access memory once: those with a WAY_STORE
 * write, and from WAY_LDX on it depends on the X flag how much */
enum
{
   WAY_ORA = 1, WAY_AND, WAY_EOR, WAY_ADC, WAY_LDA, WAY_CMP, WAY_SBC, WAY_BIT,
   WAY_STORE = 16, WAY_STA = WAY_STORE, WAY_STZ,
   WAY_LDX = 32 + 9, WAY_LDY, WAY_CPX, WAY_CPY,
   WAY_STX = 32 + WAY_STORE, WAY_STY
};
/* The modes 01, 03, 05, 07, 0D, 0F, 11, 12, 13, 15, 17, 19, 1D and 1F */
#define WAYS(op, way) \
   [op + 0x01] = way, [op + 0x03] = way, [op + 0x05] = way, [op + 0x07] = way, [op + 0x0d] = way, \
   [op + 0x0f] = way, [op + 0x11] = way, [op + 0x12] = way, [op + 0x13] = way, [op + 0x15] = way, \
   [op + 0x17] = way, [op + 0x19] = way, [op + 0x1d] = way, [op + 0x1f] = way
static const uint8_t ways[256] =
{
   WAYS(0x00, WAY_ORA), WAYS(0x20, WAY_AND), WAYS(0x40, WAY_EOR), WAYS(0x60, WAY_ADC),
   WAYS(0xa0, WAY_LDA), WAYS(0xc0, WAY_CMP), WAYS(0xe0, WAY_SBC),
   /* STA: but $81 takes a clock or more after the access */
   [0x83] = WAY_STA, [0x85] = WAY_STA, [0x87] = WAY_STA, [0x8d] = WAY_STA, [0x8f] = WAY_STA,
   [0x91] = WAY_STA, [0x92] = WAY_STA, [0x93] = WAY_STA, [0x95] = WAY_STA, [0x97] = WAY_STA,
   [0x99] = WAY_STA, [0x9d] = WAY_STA, [0x9f] = WAY_STA,
   [0x64] = WAY_STZ, [0x74] = WAY_STZ, [0x9c] = WAY_STZ, [0x9e] = WAY_STZ,
   [0x24] = WAY_BIT, [0x2c] = WAY_BIT, [0x34] = WAY_BIT, [0x3c] = WAY_BIT,
   [0xa6] = WAY_LDX, [0xb6] = WAY_LDX, [0xae] = WAY_LDX, [0xbe] = WAY_LDX,
   [0xa4] = WAY_LDY, [0xb4] = WAY_LDY, [0xac] = WAY_LDY, [0xbc] = WAY_LDY,
   [0xe4] = WAY_CPX, [0xec] = WAY_CPX, [0xc4] = WAY_CPY, [0xcc] = WAY_CPY,
   [0x86] = WAY_STX, [0x96] = WAY_STX, [0x8e] = WAY_STX,
   [0x84] = WAY_STY, [0x94] = WAY_STY, [0x8c] = WAY_STY
};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"

/* Runs until the end of a frame. The argument is there to have the structure's
 * address in a register: it takes a load of its own elsewhere. */
static void __attribute__((noinline, noclone)) run_cpu(SLoop* const F, uint8_t* const ram)
{
   static void* const tabs[5][256] = TABLES;
#define F8(name)   [WAY_##name & 15] = &&f8_##name,
#define F16(name)  [WAY_##name & 15] = &&f16_##name,
#define LOADS(X)   X(ORA) X(AND) X(EOR) X(ADC) X(LDA) X(CMP) X(SBC) X(BIT) X(LDX) X(LDY) X(CPX) X(CPY)
   static void* const finish8[16] = { LOADS(F8) };
   static void* const finish16[16] = { LOADS(F16) };
   const uint8_t* pc;
   const uint8_t* start;
   void* const*   tab;
   int32_t*       lg;
   int32_t        rem;
   int32_t        ms;
   int32_t        nz;
   uint32_t       a, x, y, s, d, db, cf, vf, ea;
   uintptr_t      wait;

   LOAD_CPU
   DISPATCH

#include "cpuloop_ops.h"

slow: /* load() or store() does the access, if that's all there is left to do */
   {
      uint32_t way = ways[*pc];
      uint32_t v;
      bool     wide;

      if (way)
      {
         wide = !(F->pl & (way >= WAY_LDX ? IndexFlag : MemoryFlag));
         start = pc;
         pc += length[*pc];
         SAVE_CLOCK
         CPU.PCAtOpcodeStart = (uint8_t*) start;
         ICPU.Registers.PL = F->pl; /* for set_limit() */
         if (way & WAY_STORE)
         {
            v = way == WAY_STA ? a : way == WAY_STX ? x : way == WAY_STY ? y : 0;
            store(F, ea, v, wide);
            LOAD_CLOCK
            NEXT(start)
         }
         v = load(F, ea, wide);
         LOAD_CLOCK
         goto *(wide ? finish16 : finish8)[way & 15];
      }
      goto old;

#define FINISH(name, body8, body16) \
      f8_##name: { body8 } NEXT(start) \
      f16_##name: { body16 } NEXT(start)
      FINISH(ORA, ORA8, ORA16)
      FINISH(AND, AND8, AND16)
      FINISH(EOR, EOR8, EOR16)
      FINISH(ADC, ADC8, ADC16)
      FINISH(LDA, LDA8, LDA16)
      FINISH(CMP, CMP8, CMP16)
      FINISH(SBC, SBC8, SBC16)
      FINISH(BIT, BIT8, BIT16)
      FINISH(LDX, x = v; NZ8(v), x = v; NZ16(v))
      FINISH(LDY, y = v; NZ8(v), y = v; NZ16(v))
      FINISH(CPX, COMPARE8(x), COMPARE16(x))
      FINISH(CPY, COMPARE8(y), COMPARE16(y))
   }

slow_op:
   pc--;
slow_anywhere:
   ea = ANYWHERE;

old: /* the old function does the instruction from its start */
   rem = lg[-1];
   SAVE_CPU
   SAVE_CLOCK
   run_old(F, ea);
   if (unlikely(CPU.WaitingForInterrupt))
   {
      /* WAI. An event may end it, even if no interrupt is left after it: HDMA
       * can write to $2201 and $2202. Then CPU.PC has changed. */
      after_instruction(F);
      goto on;
   }
   LOAD_CPU
   NEXT(CPU.PCAtOpcodeStart)

stop:
   SAVE_CLOCK
   CPU.PCAtOpcodeStart = (uint8_t*) start;
   after_instruction(F);
   if (likely(quiet(F, pc)))
   {
      LOAD_CLOCK
      DISPATCH
   }
   SAVE_CPU
on:
   if (!go_on(F))
      return;
   LOAD_CPU
   DISPATCH

looped:
   SAVE_CLOCK
   if (looped_back(F))
      CPU.WaitAddress = NULL;
   LOAD_CLOCK
   NEXT(start)

jump: /* to where there's no plain memory */
   CPU.Cycles = F->limit - rem;
   F->log_end = lg;
   ICPU.Registers.PL = F->pl;
   S9xSetPCBase(ea);
   set_limit(F);
   pc = CPU.PC;
   F->pcbase = CPU.PCBase;
   ms = CPU.MemSpeed;
   rem = F->limit - CPU.Cycles;
   NEXT(start)

irq_flag:
   CPU.PC = (uint8_t*) pc;
   CPU.Cycles = F->limit - rem;
   F->log_end = lg;
   ICPU.Registers.PL = F->pl;
   set_limit(F);
   rem = F->limit - CPU.Cycles;
   NEXT(start)
}

#pragma GCC diagnostic pop

void S9xCPULoop()
{
   loop.has_sa1 = Settings.SA1;
   loop.bus = OpenBus;
   before_instruction(&loop);
   run_cpu(&loop, Memory.RAM);

   /* The old loops may do the next frame */
   S9xFixCycles();
   if (loop.has_sa1)
   {
      run_sa1(&loop, loop.log_end);
      S9xSA1Wake();
      S9xSA1FixCycles();
   }

   ICPU.Registers.PC = CPU.PC - CPU.PCBase;
   IAPU.Registers.PC = IAPU.PC - IAPU.RAM;
   finishedFrame = false;
}

#endif /* CPU_LOOP */
