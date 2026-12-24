#include "../copyright"

#ifndef _CPUIDLE_H_
#define _CPUIDLE_H_

/*
 * Wait loops, for cpuloop.c and sa1loop.c.
 *
 * A game that has nothing to do before the next line, the next frame or a
 * message from the other CPU goes round in a small loop, and each round is the
 * same until one of the few bytes that the loop looks at changes. That only
 * happens at an event, or when the other CPU writes there, so there is no need
 * to run the loop: it's enough to know its instructions and how long they take.
 *
 * record_idle() runs a round with the old functions, which tell what they
 * access. If the memory is the same after it, and so are all the registers that
 * the loop reads before it writes to them, it's such a loop. From then on it's
 * found again by the address of its instructions.
 *
 * The other registers can have any value then. Those that the loop writes to
 * are the same in each round but the first one, and the rest just stays.
 */

#include <stddef.h>
#include "snes9x.h"
#include "sa1.h"
#include "cpuloop.h"

#ifdef CPU_LOOP

#define likely(condition)    __builtin_expect(!!(condition), 1)
#define unlikely(condition)  __builtin_expect(!!(condition), 0)

#define IDLE_LOOPS 8   /* loops to remember, */
#define IDLE_STEPS 24  /* instructions in a loop, */
#define IDLE_POLLS 12  /* bytes it accesses, */
#define IDLE_TRIES 4   /* times to record it again if something is different */
#ifndef IDLE_PATIENCE
#define IDLE_PATIENCE 2048 /* look-ups until the next try to record, at most */
#endif
#define IDLE_INDEX(pc) (((uintptr_t) (pc) ^ ((uintptr_t) (pc) >> 6)) & 63)

typedef struct
{
   uint32_t ax;     /* A and X */
   uint32_t ys;     /* Y and S */
   uint32_t dp;     /* D and all the flags */
   uint32_t db;     /* << 16 */
   uint32_t pb;     /* << 16 */
   uint8_t* pc;
   uint8_t* pcbase;
   int16_t  speed;  /* CPU.MemSpeed */
   int16_t  bus;    /* OpenBus: the first round may begin with another one */
} SState;

/* The parts of an SState, for what an instruction reads and writes */
#define PART_AL    0x0001
#define PART_AH    0x0002
#define PART_A     0x0003
#define PART_X     0x0004
#define PART_XH    0x0008 /* only for SEP: the high bytes of X and Y */
#define PART_Y     0x0010
#define PART_S     0x0020
#define PART_D     0x0040
#define PART_DB    0x0080
#define PART_C     0x0100
#define PART_Z     0x0200
#define PART_N     0x0400
#define PART_V     0x0800
#define PART_REST  0x1000 /* the other flags, PB, PC and CPU.MemSpeed */
#define PART_ALL   0x1fff

/* What an instruction does with the main CPU's clock and CPU.WaitAddress */
typedef struct
{
   uint8_t clocks;
   uint8_t wait;    /* the instruction CPU.WaitAddress points to after it, or: */
   uint8_t target;  /* the instruction it branches to, or NOWHERE */
   uint8_t kind;
} SPace;

#define NOWHERE     0xff
#define WAIT_KEEP   0xfe   /* it doesn't change CPU.WaitAddress */
#define WAIT_NULL   0xfd
#define WAIT_OTHER  0xfc   /* not in the loop */

#define PACE_TIMED  1      /* it reads $4212, which depends on the clock */
#define PACE_EVENT  2      /* it waits for the next event ... */
#define PACE_EVENT6 3      /* ... and takes 6 clocks more */

/* What the main CPU did from one event to the next: if it begins in the same
 * way again, so does the rest. */
typedef struct
{
   uint16_t all;       /* the clocks until it waits for the event, */
   uint16_t clocks;    /* without the last instruction's, */
   uint16_t steps;     /* and how many instructions that is */
   uint8_t  at;        /* the first one */
   uint8_t  last;
   uint8_t  next;      /* and the one after the event */
   uint8_t  wait;      /* CPU.WaitAddress in the beginning, like in SPace, */
   uint8_t  wait_then; /* and in the end */
   uint8_t  counter;   /* CPU.WaitCounter in the beginning, or 2 if it's more, */
   uint8_t  counter_then; /* and in the end, or NOWHERE if that's the same */
   uint8_t  late;      /* the clocks that the last one takes after the event */
} SNap;

#define NO_NAP 0xffff  /* in "all": there are never so many */

/* At each event, only the first 64 to 96 bytes are needed, and the pace */
typedef struct SIdle
{
   uint8_t   count;
   uint8_t   polls;
   int16_t   status;             /* $4212, or -1 if the loop doesn't read it */
   bool      in_ram;             /* the code could change */
   bool      bad;                /* it does something that can't be skipped, or
                                  * the memory map has changed since */
   bool      changed;            /* the memory was different the last time */
   uint8_t   tries;
   uint8_t   value[IDLE_POLLS];
   uint8_t*  poll[IDLE_POLLS];
   SNap      nap;
   /* To skip rounds, see walk(): */
   uint16_t  round;              /* the clocks of one, or 0 if that can't be */
   uint16_t  per_round;          /* 65536 / round */
   uint32_t  per_count;          /* 65536 / count */
   bool      keeps;              /* it never changes CPU.WaitAddress */
   uint8_t   steady[IDLE_STEPS]; /* what that is before each instruction, from
                                  * the second round on */
   SPace     pace[IDLE_STEPS];
   uintptr_t watch;              /* where the SA-1 may write to end it: */
   uint32_t  watched;            /* so many bytes from here */
   uint32_t  code[IDLE_STEPS];
   SState    state[IDLE_STEPS + 1]; /* before each instruction */
   uint16_t  writes[IDLE_STEPS]; /* the parts that each instruction writes to, */
   uint16_t  needs[IDLE_STEPS];  /* and those that must be the same before it */
   uint16_t  written;            /* what all of them write to */
} __attribute__((aligned(32))) SIdle;

typedef struct
{
   const uint8_t* pc;
   SIdle*         idle;
   int32_t        step;
} SIdleEntry;

/* The loops of a CPU. One is free, to record into. */
typedef struct
{
   int32_t    patience;          /* look-ups until the next try to record */
   int32_t    failures;          /* what patience was set to after the last one */
   int32_t    free;
   int32_t    oldest;
   bool       differs;           /* the CPU fell asleep in another state than */
   SState     start;             /* the loop's: in this one */
   SState     end;               /* and what it wakes up in then */
   const SIdleEntry* found;      /* by look_up() */
   SIdleEntry entry[64];         /* by IDLE_INDEX */
   SIdle      idle[IDLE_LOOPS + 1];
} SIdles;

/* What the SA-1's loop knows. The addresses are what to add to one of the
 * SA-1's to get to the byte, or NULL if it isn't plain memory. */
#define OPEN_WINDOWS 16
typedef struct
{
   SIdles         idles;
   uint32_t       pb;         /* program bank << 16 */
   uint32_t       pl;         /* the flags but N, V, Z and C, which are junk here */
   uint8_t*       pcbase;     /* SA1.PCBase */
   bool           masked;     /* an interrupt waits for the I flag to clear */
   uint32_t       watched;    /* bytes that the main CPU's wait loop looks at ... */
   uintptr_t      watch;      /* ... from here */
   const SIdle*   watching;
   int32_t        phase;      /* where in the wait loop it fell asleep, */
   uint32_t       steps;      /* and so many instructions ago */
   uint32_t       window_kind;             /* what the BW-RAM window's blocks are if */
   int32_t        windows;                 /* they aren't open. These are: */
   uint16_t       window[OPEN_WINDOWS];
   uint8_t*       write[MEMMAP_NUM_BLOCKS];
   uint8_t        kind[MEMMAP_NUM_BLOCKS]; /* what they are if it isn't plain memory */
   const uint8_t* read[MEMMAP_NUM_BLOCKS];
} SSA1Loop;

/* And the main CPU's. From one event to the next there are 1364 clocks at most,
 * and no instruction takes less than 6. */
#define LOG_SIZE 512
typedef struct
{
   SIdles   idles;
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
   int32_t  log[LOG_SIZE] __attribute__((aligned(32))); /* rem at the start of each instruction */
   SBlock   map[MEMMAP_NUM_BLOCKS] __attribute__((aligned(32)));
} SCPULoop;

/* Together that's three pieces of memory for the CPU (see port.h). The maps don't
 * begin at the same place in the 8 KB that each way of the data cache has: their
 * first lines are used all the time. */
#define MAP_AT 0x1800
typedef struct
{
   SSA1Loop sa1;
   uint8_t  unused[PIECE_OF_MEMORY - (sizeof(SSA1Loop) + offsetof(SCPULoop, map) - MAP_AT) % PIECE_OF_MEMORY];
   SCPULoop cpu;
} SLoops;
extern SLoops S9xLoops;

/* For functions that are called with one of them, F. It's in a register, but
 * GCC sees that it's always the same address and would make each of them get it
 * from a table. */
#define GETS_F __attribute__((noclone))

/* What look_up() says */
#define IDLE_RUN    0            /* no wait loop, or it ends now */
#define IDLE_SLEEP  1
#define IDLE_RECORD 2            /* find out whether it's one */

/* get_state(), set_state() and same_state(): between an SState and a CPU's
 * structures. REGS has the registers and flags, PTRS the pointers. All three
 * leave out the bus but get_state().
 * look_up(): is the CPU in a wait loop? If so, "found" is where in which one.
 * wake_up(): set the state before the instruction "at" of a loop, so many
 * instructions after the CPU fell asleep in it. */
#define PACKED_FLAGS(REGS) \
   ((REGS.Registers.P.W & ~(Carry | Zero | Negative | Overflow)) | REGS._Carry | (REGS._Zero ? 0 : Zero) | \
    (REGS._Negative & Negative) | (REGS._Overflow ? Overflow : 0))
#define STATE_FUNCTIONS(REGS, PTRS, SPEED, OPENBUS) \
static void get_state(SState* state) \
{ \
   state->ax = REGS.Registers.A.W | (REGS.Registers.X.W << 16); \
   state->ys = REGS.Registers.Y.W | (REGS.Registers.S.W << 16); \
   state->dp = REGS.Registers.D.W | (PACKED_FLAGS(REGS) << 16); \
   state->db = REGS.ShiftedDB; \
   state->pb = REGS.ShiftedPB; \
   state->pc = PTRS.PC; \
   state->pcbase = PTRS.PCBase; \
   state->speed = SPEED; \
   state->bus = OPENBUS; \
} \
 \
static void set_state(const SState* state) \
{ \
   uint32_t p = state->dp >> 16; \
 \
   REGS.Registers.A.W = state->ax; \
   REGS.Registers.X.W = state->ax >> 16; \
   REGS.Registers.Y.W = state->ys; \
   REGS.Registers.S.W = state->ys >> 16; \
   REGS.Registers.D.W = state->dp; \
   REGS.Registers.P.W = p; \
   REGS._Carry = p & Carry; \
   REGS._Zero = !(p & Zero); \
   REGS._Negative = p & Negative; \
   REGS._Overflow = (p & Overflow) != 0; \
   REGS.Registers.DB = state->db >> 16; \
   REGS.ShiftedDB = state->db; \
   REGS.Registers.PB = state->pb >> 16; \
   REGS.ShiftedPB = state->pb; \
   PTRS.PC = state->pc; \
   PTRS.PCBase = state->pcbase; \
} \
 \
static bool same_state(const SState* state) \
{ \
   return state->pc == PTRS.PC && state->pcbase == PTRS.PCBase && state->speed == (SPEED) && \
          state->ax == (uint32_t) (REGS.Registers.A.W | (REGS.Registers.X.W << 16)) && \
          state->ys == (uint32_t) (REGS.Registers.Y.W | (REGS.Registers.S.W << 16)) && \
          state->dp == (uint32_t) (REGS.Registers.D.W | (PACKED_FLAGS(REGS) << 16)) && \
          state->db == REGS.ShiftedDB && state->pb == REGS.ShiftedPB; \
} \
 \
static int32_t look_up(SIdles* idles) \
{ \
   const SIdleEntry* entry = &idles->entry[IDLE_INDEX(PTRS.PC)]; \
 \
   idles->found = entry; \
   if (entry->pc == PTRS.PC) \
   { \
      SIdle* idle = entry->idle; \
      bool   same; \
 \
      idles->differs = !same_state(&idle->state[entry->step]); \
      same = !idles->differs; \
      if (!same) \
      { \
         get_state(&idles->start); \
         same = !(S9xIdleDifference(&idle->state[entry->step], &idles->start) & idle->needs[entry->step]); \
      } \
      if (same && (!idle->in_ram || S9xIdleSameCode(idle))) \
      { \
         if (S9xIdleSameMemory(idle)) \
         { \
            if (idle->state[entry->step].bus != OPENBUS) \
               return IDLE_RUN; \
            idle->changed = false; \
            idle->tries = IDLE_TRIES; \
            return IDLE_SLEEP; \
         } \
         if (!idle->changed) \
         { \
            idle->changed = true; /* this will end it, most likely */ \
            return IDLE_RUN; \
         } \
      } \
      if (idle->tries > 0) \
      { \
         idle->tries--; \
         return IDLE_RECORD; \
      } \
   } \
   return --idles->patience > 0 ? IDLE_RUN : IDLE_RECORD; \
} \
 \
static void wake_up(SIdles* idles, const SIdle* idle, int32_t at, uint32_t steps) \
{ \
   if (idles->differs) \
      S9xIdleState(&idles->end, idle, at, steps, &idles->start); \
   set_state(idles->differs ? &idles->end : &idle->state[at]); \
}

/* cpuloop.c */
void S9xIdleForget(SIdles* idles);
SIdle* S9xIdleStart(SIdles* idles);
void S9xIdleStep(SIdle* idle, const uint8_t* pc);
void S9xIdlePoll(SIdle* idle, uint8_t* pointer, int32_t value);
bool S9xIdlePollSA1(SIdle* idle, uint32_t offset);
bool S9xIdleFinish(SIdles* idles, const SState* end);
uint32_t S9xIdleDifference(const SState* a, const SState* b);
void S9xIdleState(SState* state, const SIdle* idle, int32_t at, uint32_t steps, const SState* start);
void S9xIdleFailed(SIdles* idles);
bool S9xIdleSameCode(const SIdle* idle);
bool S9xIdleSameMemory(const SIdle* idle);
bool S9xCPULoopEnds(const SIdle* idle);

/* Memory that both CPUs can write to */
static INLINE bool in_shared_memory(const uint8_t* pointer)
{
   return (pointer >= Memory.FillRAM && pointer < Memory.FillRAM + 0x8000) ||
          (pointer >= Memory.SRAM && pointer < Memory.SRAM + 0x20000);
}

/* sa1loop.c. A turn of the SA-1 is up to three instructions. */
int32_t S9xSA1Turns(int32_t turns);
void S9xSA1Watch(const SIdle* idle);
void S9xSA1BlocksChanged(uint32_t first, uint32_t count);

/* Does it need its turns? Not if it's stopped, or waits for an interrupt */
static INLINE bool S9xSA1Awake(void)
{
   return SA1.Executing && !S9xSA1Asleep && (!SA1.WaitingForInterrupt || (SA1.Flags & IRQ_PENDING_FLAG));
}

/* Could it interrupt the main CPU, or change the code that it runs? */
static INLINE bool S9xSA1Disturbs(void)
{
   return (Memory.FillRAM[0x2201] & 0xa0) || in_shared_memory(CPU.PC);
}

#endif /* CPU_LOOP */
#endif
