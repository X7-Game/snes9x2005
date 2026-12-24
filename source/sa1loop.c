#include "../copyright"

/*
 * The SA-1 in one function, like the main CPU in cpuloop.c.
 *
 * It has the same instructions, but there is no clock: it gets a turn of up to
 * three instructions after each one of the main CPU. S9xSA1Turns() does many
 * turns at once, and cpuloop.c knows when it has to.
 *
 *  - An interrupt can only come between two turns, so if something happens that
 *    could cause one, the rest of the turn is done, and then it's looked at.
 *  - While the main CPU sleeps in a wait loop, the SA-1 watches the memory that
 *    the loop looks at. The turn that changes it is the last one for now.
 *  - The SA-1 sleeps in its own wait loops too: then its turns are only
 *    counted, until the main CPU accesses something that both can see.
 */

#include "snes9x.h"
#include "memmap.h"
#include "cpuexec.h"
#include "sa1.h"
#include "cpuloop.h"
#include "cpuidle.h"
#include "cpuloop_tab.h"

#ifdef CPU_LOOP

/* What's in a block */
enum
{
   PLAIN,     /* memory, and if it can't be written to, a write does nothing */
   REGISTERS, /* the PPU's, and those from $2200 on */
   WINDOW,    /* the BW-RAM at $6000, but there's no pointer yet */
   BITMAP,    /* the BW-RAM, but each byte is 2 or 4 bits of it */
   NOTHING    /* only the old functions know what is on the bus then */
};

typedef SSA1Loop SLoop;
#define loop S9xLoops.sa1

const SIdle* S9xSA1Asleep HOT = NULL;

/* While record_idle() runs, the old memory functions call S9xSA1LoopAccess() */
bool S9xSA1LoopRecording HOT = false;

/*
 * The window to the BW-RAM is in 256 blocks of SA1.Map, but a game only uses
 * a few of them, and some move it often. So their pointers are only made when
 * they are needed.
 */
static GETS_F bool open_window(SLoop* F, uint32_t address)
{
   uint32_t  block = address >> 12;
   uintptr_t bank = address & 0xff0000;

   if (F->kind[block] != WINDOW || F->windows == OPEN_WINDOWS)
      return false;
   F->window[F->windows++] = block;
   F->kind[block] = PLAIN;
   F->read[block] = F->write[block] = (uint8_t*) ((uintptr_t) SA1.BWRAM - 0x6000 - bank);
   return true;
}

static uint32_t kind_of(const uint8_t* pointer)
{
   if (pointer >= (const uint8_t*) MAP_LAST)
      return PLAIN;
   if (pointer == (const uint8_t*) MAP_PPU)
      return REGISTERS;
   if (pointer == (const uint8_t*) MAP_BWRAM)
      return WINDOW;
   if (pointer == (const uint8_t*) MAP_BWRAM_BITMAP || pointer == (const uint8_t*) MAP_BWRAM_BITMAP2)
      return BITMAP;
   return NOTHING;
}

void S9xSA1WindowChanged()
{
   uint32_t kind = kind_of(SA1.Map[6]);
   uint32_t i;

   while (loop.windows > 0)
   {
      uint32_t block = loop.window[--loop.windows];

      loop.kind[block] = kind;
      loop.read[block] = loop.write[block] = NULL;
   }
   if (loop.window_kind != kind)
   {
      /* It shows the BW-RAM as a bitmap now, or not anymore */
      loop.window_kind = kind;
      for (i = 0; i < 0x400; i += 0x10)
         loop.kind[i + 6] = loop.kind[i + 7] = loop.kind[i + 0x806] = loop.kind[i + 0x807] = kind;
   }
   S9xIdleForget(&loop.idles);
}

/* For S9xCPUMapChanged() */
void S9xSA1BlocksChanged(uint32_t first, uint32_t count)
{
   uint32_t i;

   S9xSA1WindowChanged();
   for (i = first; i < first + count; i++)
   {
      uintptr_t bank = (uintptr_t) (i >> 4) << 16;

      loop.kind[i] = kind_of(SA1.Map[i]);
      loop.read[i] = SA1.Map[i] >= (uint8_t*) MAP_LAST ? (const uint8_t*) ((uintptr_t) SA1.Map[i] - bank) : NULL;
      loop.write[i] = SA1.WriteMap[i] >= (uint8_t*) MAP_LAST ? (uint8_t*) ((uintptr_t) SA1.WriteMap[i] - bank) : NULL;
   }
}

STATE_FUNCTIONS(SA1, SA1, 0, 0)

/* See cpuloop.h */
void S9xSA1WakeUp()
{
   const SIdle* idle = S9xSA1Asleep;

   wake_up(&loop.idles, idle, (loop.phase + loop.steps) % idle->count, loop.steps);
   S9xSA1Asleep = NULL;
}

/* The main CPU sleeps in this loop, or not anymore if it's NULL */
void S9xSA1Watch(const SIdle* idle)
{
   loop.watching = idle;
   loop.watch = idle ? idle->watch : 0;
   loop.watched = idle ? idle->watched : 0;
}

/* Has the SA-1 done something that wakes the main CPU? */
static GETS_F bool noticed(SLoop* F)
{
   return F->watching && S9xCPULoopEnds(F->watching);
}

/* After an instruction that did more than to change memory: is there something
 * to look at after this turn? */
static GETS_F bool turn_ends(SLoop* F)
{
   bool pending = (SA1.Flags & IRQ_PENDING_FLAG) != 0;

   F->masked = pending && SA1.IRQActive && SA1CheckFlag(IRQ) && !SA1.WaitingForInterrupt;
   return (pending && !F->masked) || noticed(F);
}

/* Can load() and store() do this access? A write to $2200 may reset the SA-1. */
static INLINE bool can_access(const SLoop* F, uint32_t address)
{
   uint32_t kind = F->kind[address >> 12];

   if (kind == REGISTERS)
      return (address & 0xffff) - 0x2201 < 0x1fd;
   return kind == PLAIN || kind == BITMAP;
}

/* What an instruction reads or writes if it isn't plain memory, for run_cpu(),
 * which does the rest of the instruction */
static uint32_t __attribute__((noinline)) GETS_F load(const SLoop* F, uint32_t address, bool wide)
{
   uint32_t offset = address & 0xffff;
   uint32_t value;

   if (F->kind[address >> 12] != REGISTERS)
      return wide ? S9xSA1GetWord(address) : S9xSA1GetByte(address);
   value = S9xGetSA1(offset);
   if (wide)
      value |= S9xGetSA1(offset + 1) << 8;
   return value;
}

/* Returns true if there may be something to look at after this turn */
static bool __attribute__((noinline)) GETS_F store(SLoop* F, uint32_t address, uint32_t value, bool wide)
{
   uint32_t offset = address & 0xffff;

   if (F->kind[address >> 12] == REGISTERS)
   {
      S9xSetSA1(value, offset);
      if (wide)
         S9xSetSA1(value >> 8, offset + 1);
      if (offset - 0x2250 < 4)
         return false; /* the operands of a multiplication */
   }
   else if (wide)
      S9xSA1SetWord(value, address);
   else
      S9xSA1SetByte(value, address);
   return turn_ends(F);
}

/* A byte is about to be read, or written if "value" is not negative */
void S9xSA1LoopAccess(uint32_t address, int32_t value)
{
   SIdle*   idle = &loop.idles.idle[loop.idles.free];
   uint32_t block = (address >> MEMMAP_SHIFT) & MEMMAP_MASK;
   uint32_t offset = address & 0xffff;
   uint8_t* pointer = value < 0 ? (uint8_t*) (uintptr_t) loop.read[block] : loop.write[block];

   if (pointer)
   {
      S9xIdlePoll(idle, pointer + (address & 0xffffff), value);
      return;
   }
   pointer = value < 0 ? SA1.Map[block] : SA1.WriteMap[block];
   if (pointer >= (uint8_t*) MAP_LAST)
      S9xIdlePoll(idle, pointer + offset, value);
   else if (pointer == (uint8_t*) MAP_BWRAM)
      S9xIdlePoll(idle, SA1.BWRAM + (offset & 0x7fff) - 0x6000, value);
   else if (value >= 0 || pointer != (uint8_t*) MAP_PPU || !S9xIdlePollSA1(idle, offset))
      idle->bad = true;
}

/* Run a round of the loop that the SA-1 is in, which takes less than "rem"
 * instructions. Returns those that are left. If it's a wait loop, "found" is
 * where that begins, or else NULL. */
static int32_t __attribute__((noinline)) GETS_F record_idle(SLoop* F, int32_t rem)
{
   SIdle*   idle = S9xIdleStart(&F->idles);
   uint32_t flags = SA1.Registers.P.W & (IRQ | Decimal | Emulation);
   uint32_t interrupts = SA1.Flags;

   F->idles.found = NULL;
   S9xSA1FixCycles();
   get_state(&idle->state[0]);
   do
   {
      S9xIdleStep(idle, SA1.PC);
      S9xSA1LoopRecording = true;
      (*SA1.S9xOpcodes[*SA1.PC++].S9xOpcode)();
      S9xSA1LoopRecording = false;
      rem--;
      if (idle->bad || !SA1.Executing || SA1.WaitingForInterrupt || SA1.Flags != interrupts ||
          (SA1.Registers.P.W & (IRQ | Decimal | Emulation)) != flags)
         return rem;
      if (SA1.PC == idle->state[0].pc)
      {
         SState end;

         get_state(&end);
         if (S9xIdleFinish(&F->idles, &end))
            F->idles.found = &F->idles.entry[IDLE_INDEX(SA1.PC)];
         return rem;
      }
      get_state(&idle->state[idle->count]);
   } while (idle->count < IDLE_STEPS && rem > 0);
   return rem;
}

#define ONE   0
#define TWO   0
#define XONE  0
#define CYC(clocks)
#define BUS(value)
#define CLRWAIT
#define LOOPED

#define SAVE_CPU \
   SAVE_REGISTERS(SA1, SA1) \
   SA1.PC = (uint8_t*) pc;
#define LOAD_CPU \
   LOAD_REGISTERS(SA1, SA1) \
   pc = SA1.PC;

/* On to the next instruction */
#define DISPATCH \
   { \
      uint32_t op_ = *pc++; \
      rem--; \
      goto *tab[op_]; \
   }
#define NEXT(last) \
   { \
      if (unlikely(rem <= 0)) \
         goto stop; \
      DISPATCH \
   }

/* This turn is the last one for now: more than there can be */
#define CUT 0x4000
#define IRQFLAG(length) \
   if (unlikely(F->masked)) \
      rem -= CUT;
#define STORED(pointer) \
   if (unlikely((uintptr_t) (pointer) - watch < watched)) \
      rem -= CUT;

/* There's no plain memory at ea: "len" bytes of the instruction are behind pc.
 * LEAVEA is for what isn't the instruction's only access. */
#define LEAVE(len)    { pc -= (len); goto slow; }
#define LEAVEA(len)   { pc -= (len); goto slow_anywhere; }

#define READING(address) \
   const uint8_t* p_ = read[(address) >> 12];
#define WRITING(address) \
   uint8_t* p_ = F->write[(address) >> 12];
/* The last bytes of a word or a pointer may be in another block */
#define LAST(address, more) (((address) & 0xfff) > 0xfff - (more))

#define RD8(value, len) \
   { \
      READING(ea) \
      if (unlikely(!p_)) \
         LEAVE(len) \
      value = p_[ea]; \
   }
#define READ16(value, len, LEAVE) \
   { \
      READING(ea) \
      if (unlikely(!p_ || LAST(ea, 1))) \
         LEAVE(len) \
      p_ += ea; \
      value = p_[0] | (p_[1] << 8); \
   }
#define RD16(value, len)   READ16(value, len, LEAVE)
#define PTR16(value, len)  READ16(value, len, LEAVEA)
#define PTR24(value, len) \
   { \
      READING(ea) \
      if (unlikely(!p_ || LAST(ea, 2))) \
         LEAVEA(len) \
      p_ += ea; \
      value = p_[0] | (p_[1] << 8) | (p_[2] << 16); \
   }
#define WR8(value, len) \
   { \
      WRITING(ea) \
      if (unlikely(!p_)) \
         LEAVE(len) \
      p_ += ea; \
      p_[0] = (value); \
      STORED(p_) \
   }
#define WR16(value, len) \
   { \
      WRITING(ea) \
      if (unlikely(!p_ || LAST(ea, 1))) \
         LEAVE(len) \
      p_ += ea; \
      p_[0] = (value); \
      p_[1] = (value) >> 8; \
      STORED(p_) \
   }

/* Read, change and write */
#define RM8(value, len) \
   { \
      WRITING(ea) \
      if (unlikely(!p_)) \
         LEAVE(len) \
      value = p_[ea]; \
   }
#define WM8(value) \
   { \
      WRITING(ea) \
      p_ += ea; \
      p_[0] = (value); \
      STORED(p_) \
   }
#define RM16(value, len) \
   { \
      WRITING(ea) \
      if (unlikely(!p_ || LAST(ea, 1))) \
         LEAVE(len) \
      p_ += ea; \
      value = p_[0] | (p_[1] << 8); \
   }
#define WM16(value) \
   { \
      WRITING(ea) \
      p_ += ea; \
      p_[0] = (value); \
      p_[1] = (value) >> 8; \
      STORED(p_) \
   }

/* The direct page can be anywhere in bank 0 */
#define RD8A(value, len)   RD8(value, len)
#define RD16A(value, len)  RD16(value, len)
#define WR8A(value, len)   WR8(value, len)
#define RDZ8(value, len)   RD8(value, len)
#define RDZ16(value, len)  RD16(value, len)
#define WRZ8(value, len)   WR8(value, len)
#define WRZ16(value, len)  WR16(value, len)
#define RMZ8(value, len)   RM8(value, len)
#define RMZ16(value, len)  RM16(value, len)
#define WMZ8(value, len)   WM8(value)
#define WMZ16(value, len)  WM16(value)

/* And so can the stack */
#define PUSH(bytes, len) \
   ea = s; \
   p_ = F->write[ea >> 12]; \
   if (unlikely(!p_ || (ea & 0xfff) < (bytes))) \
      LEAVE(len) \
   p_ += ea; \
   s -= (bytes);
#define PUSH8(value, len) \
   { \
      uint8_t* p_; \
      PUSH(1, len) \
      p_[0] = (value); \
      STORED(p_) \
   }
#define PUSH16(value, len) \
   { \
      uint8_t* p_; \
      PUSH(2, len) \
      p_[0] = (value) >> 8; \
      p_[-1] = (value); \
      STORED(p_ - 1) \
   }
#define PUSH24(bank, value, len) \
   { \
      uint8_t* p_; \
      PUSH(3, len) \
      p_[0] = (bank); \
      p_[-1] = (value) >> 8; \
      p_[-2] = (value); \
      STORED(p_ - 2) \
   }
#define PULL(bytes, len) \
   ea = s; \
   p_ = read[ea >> 12]; \
   if (unlikely(!p_ || LAST(ea, bytes))) \
      LEAVE(len) \
   p_ += ea; \
   s += (bytes);
#define PULL8(value, len) \
   { \
      const uint8_t* p_; \
      PULL(1, len) \
      value = p_[1]; \
   }
#define PULL16(value, len) \
   { \
      const uint8_t* p_; \
      PULL(2, len) \
      value = p_[1] | (p_[2] << 8); \
   }
#define PULL24(value, bank, len) \
   { \
      const uint8_t* p_; \
      PULL(3, len) \
      value = p_[1] | (p_[2] << 8); \
      bank = p_[3]; \
   }

#define JUMP(address) \
   { \
      ea = (address); \
      { \
         READING(ea) \
         if (unlikely(!p_)) \
            goto jump; \
         pc = p_ + ea; \
         F->pcbase = (uint8_t*) p_ + (ea & 0xff0000); \
      } \
   }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"

/* Runs so many instructions, but if something happens only until the end of
 * the turn. Returns how many are left. It gets the address of loop.read, as
 * that's used the most. */
static int32_t __attribute__((noinline, noclone)) run_cpu(const uint8_t** const read, int32_t rem)
{
   SLoop* const F = (SLoop*) ((uint8_t*) read - offsetof(SLoop, read));
   static void* tabs[5][256] HOT_TABLE = TABLES;
   static void* finish8[16] HOT_TABLE = { FINISH8 };
   static void* finish16[16] HOT_TABLE = { FINISH16 };
   const uint8_t* pc;
   const uint8_t* start;
   void* const*   tab;
   int32_t        left = 0;
   int32_t        nz;
   uint32_t       a, x, y, s, d, db, cf, vf, ea;
   uintptr_t      watch = F->watch;
   uint32_t       watched = F->watched;

   LOAD_CPU
   NEXT(pc)

/* For the instructions that load() or store() do the access for */
#define SLOW_START \
   if (open_window(F, ea)) \
      AGAIN \
   if (unlikely(!can_access(F, ea))) \
      goto old;
#define AGAIN \
   { \
      rem++; \
      DISPATCH \
   }
#define SLOW_PATH
#define SLOW_LOAD(value, wide) \
   value = load(F, ea, wide);
#define SLOW_STORE(value, wide) \
   if (store(F, ea, value, wide)) \
      LAST_TURN
/* After this turn there's something to look at */
#define LAST_TURN \
   { \
      left += rem / 3 * 3; \
      rem %= 3; \
   }

#include "cpuloop_ops.h"

slow_op:
   pc--;
   goto old;

slow_anywhere:
   if (open_window(F, ea))
      AGAIN

old: /* the old function does the instruction from its start */
   SAVE_CPU
   S9xSA1FixCycles();
   (*SA1.S9xOpcodes[*SA1.PC++].S9xOpcode)();
   if (turn_ends(F))
      LAST_TURN
   if (!SA1.Executing || SA1.WaitingForInterrupt)
      return left; /* the rest of this turn does nothing */
   LOAD_CPU
   NEXT(pc)

jump: /* to where there's no plain memory */
   SAVE_CPU
   S9xSA1SetPCBase(ea);
   pc = SA1.PC;
   F->pcbase = SA1.PCBase;
   NEXT(pc)

stop:
   if (rem < -CUT / 2)
   {
      rem += CUT;
      if (F->masked || S9xCPULoopEnds(F->watching))
         LAST_TURN
      if (rem > 0)
         DISPATCH
   }
   SAVE_CPU
   (void) start;
   return left;
}

#pragma GCC diagnostic pop

/* Instructions until S9xSA1Turns() looks for a wait loop again: whole turns */
#define BATCH 192

/* Do so many turns, or less if the main CPU sleeps, and one of them does
 * something that could wake it. Returns how many turns it did. */
int32_t S9xSA1Turns(int32_t turns)
{
   SLoop*  F = &loop;
   int32_t rem = turns * 3;

   if (S9xSA1Asleep)
   {
      F->steps += rem;
      return turns;
   }

   while (rem > 0 && SA1.Executing)
   {
      if (turn_ends(F) || SA1.WaitAddress)
      {
         /* An interrupt, or one of the old speed hacks for a few games */
         S9xSA1FixCycles();
         S9xSA1MainLoop();
         rem -= 3;
      }
      else if (SA1.WaitingForInterrupt)
         break;
      else
      {
         switch (look_up(&F->idles))
         {
         case IDLE_SLEEP:
            S9xSA1Asleep = F->idles.found->idle;
            F->phase = F->idles.found->step;
            F->steps = rem;
            return turns;
         case IDLE_RECORD:
            rem = record_idle(F, rem);
            if (F->idles.found)
            {
               S9xSA1Asleep = F->idles.found->idle;
               F->idles.differs = false;
               F->phase = 0;
               F->steps = rem;
               return turns;
            }
            S9xIdleFailed(&F->idles);
            if (!SA1.Executing)
               break;
            if (turn_ends(F))
            {
               int32_t left = rem / 3 * 3;

               rem = left + run_cpu(F->read, rem - left);
               break;
            }
            /* fall through */
         default:
            if (rem > BATCH + 2)
            {
               /* Look for a wait loop again soon */
               int32_t some = BATCH + rem % 3;

               rem += run_cpu(F->read, some) - some;
            }
            else
               rem = run_cpu(F->read, rem);
         }
      }
      if (noticed(F))
         return turns - rem / 3;
   }
   return turns;
}

#endif /* CPU_LOOP */
