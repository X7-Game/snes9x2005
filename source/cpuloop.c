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
 *    "is RAM" flag for each block of 4 KB. For all else, and for the few
 *    instructions that aren't written here, the old function does the whole
 *    instruction.
 */

#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "cpuexec.h"
#include "cpuops.h"
#include "apu.h"
#include "sa1.h"
#include "cpuloop.h"

#ifdef CPU_LOOP

#define likely(condition)    __builtin_expect(!!(condition), 1)
#define unlikely(condition)  __builtin_expect(!!(condition), 0)

/* The clocks of an instruction's internal steps, and of slow memory. Another
 * clock ("overclock_cycles") is left to the old loops. */
#define ONE   6
#define TWO   12
#define SLOW  8

typedef struct
{
   const uint8_t* read;  /* + address = the byte. NULL: not plain memory */
   uint8_t*       write;
   int32_t        speed; /* clocks for a byte */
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
   int32_t* log_end;
   int32_t* log_apu;    /* the first instruction in the log ... */
   int32_t* log_sa1;    /* ... the APU or the SA-1 has not caught up with */
   int32_t  log[LOG_SIZE]; /* rem at the start of each instruction */
   SBlock   map[MEMMAP_NUM_BLOCKS];
} SLoop;

static SLoop loop;

/* Is this a pointer to memory that nothing else than the main CPU changes
 * while it runs? */
static bool is_plain(const uint8_t* pointer)
{
   if (pointer < (const uint8_t*) MAP_LAST)
      return false;
   if (Settings.SA1)
   {
      if (pointer >= Memory.FillRAM && pointer < Memory.FillRAM + 0x8000)
         return false;
      if (pointer >= Memory.SRAM && pointer < Memory.SRAM + 0x20000)
         return false;
   }
   return true;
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
      block->ram = Memory.BlockIsRAM[i] ? -1 : 0;
   }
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
   while (APU.Cycles <= last)
   {
      int32_t cycles = APU.Cycles;

      APU_EXECUTE1();
      if (unlikely(!IAPU.APUExecuting))
      {
         /* It stopped itself, in its turn before this instruction: */
         while (F->limit - *entry < cycles)
            entry++;
         last = F->limit - *entry;
         /* it goes on to the end of its turn, and doesn't get another */
         while (APU.Cycles <= last)
            APU_EXECUTE1();
         return;
      }
   }
}

/* Give the SA-1 its turns after the instructions in the log before "end" */
static void run_sa1(SLoop* F, int32_t* end)
{
   int32_t turns = end - F->log_sa1;

   F->log_sa1 = end;
   while (turns-- > 0 && SA1.Executing)
      S9xSA1MainLoop();
}

/* Does the main CPU run code from memory it shares with the SA-1? */
static bool in_shared_memory(void)
{
   return (CPU.PC >= Memory.FillRAM && CPU.PC < Memory.FillRAM + 0x8000) ||
          (CPU.PC >= Memory.SRAM && CPU.PC < Memory.SRAM + 0x20000);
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
   if (finishedFrame)
      limit = CPU.Cycles;
   /* The SA-1 can interrupt the main CPU at any time */
   if (F->has_sa1 && ((Memory.FillRAM[0x2201] & 0xa0) || in_shared_memory()))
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

/* The loop had to stop. Returns false at the end of a frame. */
static bool event(SLoop* F)
{
   if (F->has_sa1)
      run_sa1(F, F->log_end);
   run_apu(F);
   if (CPU.Cycles >= CPU.NextEvent)
   {
      if (Settings.SuperFX)
         S9xDoHBlankProcessing_SFX();
      else
         S9xDoHBlankProcessing_NoSFX();
   }
   if (finishedFrame)
      return false;
   before_instruction(F);
   return true;
}

/* "address" for run_old() if the instruction may access anything */
#define ANYWHERE 0x420b

/* Let the old function do an instruction. "address" is what it accesses. */
static void run_old(SLoop* F, uint32_t address)
{
   uint32_t offset = address & 0xffff;
   bool     everything = offset - 0x4209 < 3; /* $420b: DMA */

   /* the APU's ports */
   if (everything || offset - 0x213e < 0x42)
      run_apu(F);
   /* all but the PPU's and the CPU's own registers */
   if (F->has_sa1 && (everything || (address & 0x400000) || (offset - 0x2100 >= 0xfe && offset - 0x4200 >= 0x180)))
      run_sa1(F, F->log_end - 1);

   S9xFixCycles();
   CPU.PCAtOpcodeStart = CPU.PC;
   CPU.Cycles += CPU.MemSpeed;
   (*ICPU.S9xOpcodes[*CPU.PC++].S9xOpcode)();
   set_limit(F);
}

/* The CPU went back to where it last read RAM, without having written to
 * memory: it probably waits for something. CPUShutdown() in cpuops.c. */
static void idle_loop(SLoop* F)
{
   if (!Settings.Shutdown)
      return;
   if (CPU.WaitCounter == 0 && !(CPU.Flags & (IRQ_PENDING_FLAG | NMI_FLAG)))
   {
      CPU.WaitAddress = NULL;
      run_apu(F);
      CPU.Cycles = CPU.NextEvent;
      if (IAPU.APUExecuting)
      {
         ICPU.CPUExecuting = false;
         do
         {
            APU_EXECUTE1();
         } while (APU.Cycles < CPU.NextEvent);
         ICPU.CPUExecuting = true;
      }
   }
   else if (CPU.WaitCounter >= 2)
      CPU.WaitCounter = 1;
   else
      CPU.WaitCounter--;
}

#undef ABS

#define OPCODES(C, M, X, S) \
   S(00) M(01) S(02) M(03) M(04) M(05) M(06) M(07) C(08) M(09) M(0A) C(0B) M(0C) M(0D) M(0E) M(0F) \
   C(10) M(11) M(12) M(13) M(14) M(15) M(16) M(17) C(18) M(19) M(1A) C(1B) M(1C) M(1D) M(1E) M(1F) \
   C(20) M(21) C(22) M(23) M(24) M(25) M(26) M(27) C(28) M(29) M(2A) C(2B) M(2C) M(2D) M(2E) M(2F) \
   C(30) M(31) M(32) M(33) M(34) M(35) M(36) M(37) C(38) M(39) M(3A) C(3B) M(3C) M(3D) M(3E) M(3F) \
   S(40) M(41) S(42) M(43) X(44) M(45) M(46) M(47) M(48) M(49) M(4A) C(4B) C(4C) M(4D) M(4E) M(4F) \
   C(50) M(51) M(52) M(53) X(54) M(55) M(56) M(57) C(58) M(59) X(5A) C(5B) C(5C) M(5D) M(5E) M(5F) \
   C(60) M(61) C(62) M(63) M(64) M(65) M(66) M(67) M(68) M(69) M(6A) C(6B) C(6C) M(6D) M(6E) M(6F) \
   C(70) M(71) M(72) M(73) M(74) M(75) M(76) M(77) C(78) M(79) X(7A) C(7B) C(7C) M(7D) M(7E) M(7F) \
   C(80) M(81) C(82) M(83) X(84) M(85) X(86) M(87) X(88) M(89) M(8A) C(8B) X(8C) M(8D) X(8E) M(8F) \
   C(90) M(91) M(92) M(93) X(94) M(95) X(96) M(97) M(98) M(99) C(9A) X(9B) M(9C) M(9D) M(9E) M(9F) \
   X(A0) M(A1) X(A2) M(A3) X(A4) M(A5) X(A6) M(A7) X(A8) M(A9) X(AA) C(AB) X(AC) M(AD) X(AE) M(AF) \
   C(B0) M(B1) M(B2) M(B3) X(B4) M(B5) X(B6) M(B7) C(B8) M(B9) X(BA) X(BB) X(BC) M(BD) X(BE) M(BF) \
   X(C0) M(C1) C(C2) M(C3) X(C4) M(C5) M(C6) M(C7) X(C8) M(C9) X(CA) S(CB) X(CC) M(CD) M(CE) M(CF) \
   C(D0) M(D1) M(D2) M(D3) C(D4) M(D5) M(D6) M(D7) C(D8) M(D9) X(DA) S(DB) C(DC) M(DD) M(DE) M(DF) \
   X(E0) M(E1) C(E2) M(E3) X(E4) M(E5) M(E6) M(E7) X(E8) M(E9) C(EA) C(EB) X(EC) M(ED) M(EE) M(EF) \
   C(F0) M(F1) M(F2) M(F3) C(F4) M(F5) M(F6) M(F7) S(F8) M(F9) X(FA) S(FB) C(FC) M(FD) M(FE) M(FF)

#define L_C(op)   &&op_##op,
#define L_M0(op)  &&m0_##op,
#define L_M1(op)  &&m1_##op,
#define L_X0(op)  &&x0_##op,
#define L_X1(op)  &&x1_##op,
#define L_S(op)   &&slow_op,

/* Between the local variables and the old code's structures */
#define SAVE_CPU \
   ICPU.Registers.A.W = a; \
   ICPU.Registers.X.W = x; \
   ICPU.Registers.Y.W = y; \
   ICPU.Registers.S.W = s; \
   ICPU.Registers.D.W = d; \
   ICPU.Registers.DB = db >> 16; \
   ICPU.ShiftedDB = db; \
   ICPU.Registers.PB = F->pb >> 16; \
   ICPU.ShiftedPB = F->pb; \
   ICPU.Registers.PL = F->pl; \
   ICPU._Carry = cf; \
   ICPU._Zero = (nz & 0xffff) != 0; \
   ICPU._Negative = nz < 0 ? 0x80 : 0; \
   ICPU._Overflow = (vf >> 15) & 1; \
   CPU.PC = pc; \
   CPU.PCBase = F->pcbase; \
   CPU.MemSpeed = ms; \
   CPU.MemSpeedx2 = ms * 2; \
   CPU.WaitAddress = (uint8_t*) wait; \
   CPU.Cycles = F->limit - rem; \
   F->log_end = lg;

#define LOAD_CPU \
   a = ICPU.Registers.A.W; \
   x = ICPU.Registers.X.W; \
   y = ICPU.Registers.Y.W; \
   s = ICPU.Registers.S.W; \
   d = ICPU.Registers.D.W; \
   db = ICPU.ShiftedDB; \
   F->pb = ICPU.ShiftedPB; \
   F->pl = ICPU.Registers.PL; \
   cf = ICPU._Carry; \
   nz = (ICPU._Zero != 0) | ((uint32_t) (ICPU._Negative & 0x80) << 24); \
   vf = (uint32_t) ICPU._Overflow << 15; \
   tab = tabs[(ICPU.Registers.P.W & (Emulation | Decimal)) ? 4 : (F->pl >> 4) & 3]; \
   pc = CPU.PC; \
   F->pcbase = CPU.PCBase; \
   ms = CPU.MemSpeed; \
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

#define CYC(clocks)   rem -= (clocks);
#define XONE          (F->pl & IndexFlag ? ONE : 0)
#define CLRWAIT       wait = 0;
#define IRQFLAG(length) \
   if (unlikely(F->masked)) \
   { \
      start = pc - (length); \
      goto irq_flag; \
   }

/* Have the old function do this instruction, of which "len" bytes are behind
 * pc. It accesses ea, or anything */
#define LEAVE(len)    { pc -= (len); goto slow; }
#define LEAVEA(len)   { ea = ANYWHERE; pc -= (len); goto slow; }

#define BLOCK(address)  const SBlock* b_ = &F->map[(address) >> 12];
/* The second byte of a word may be in another block */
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
      if (unlikely(ea >= 0x1fff)) \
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
/* A pointer: where it points to is yet unknown */
#define PTR16(value, len) \
   { \
      if (unlikely(ea >= 0x1fff)) \
         LEAVEA(len) \
      value = ram[ea] | (ram[ea + 1] << 8); \
      rem -= SLOW * 2; \
      wait = (uintptr_t) pc - (len); \
   }
#define PTR24(value, len) \
   { \
      if (unlikely(ea >= 0x1ffe)) \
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

/* Bytes of each instruction, with 8-bit immediate operands */
static const uint8_t length[256] =
{
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   3, 2, 4, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   1, 2, 2, 2, 3, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 1, 4, 3, 3, 4,
   1, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4
};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"

/* Runs until the end of a frame. The argument is there to have the structure's
 * address in a register: it takes a load of its own elsewhere. */
static void __attribute__((noinline, noclone)) run_cpu(SLoop* const F, uint8_t* const ram)
{
   static void* const tabs[5][256] =
   {
      { OPCODES(L_C, L_M0, L_X0, L_S) },
      { OPCODES(L_C, L_M0, L_X1, L_S) },
      { OPCODES(L_C, L_M1, L_X0, L_S) },
      { OPCODES(L_C, L_M1, L_X1, L_S) },
      { OPCODES(L_S, L_S, L_S, L_S) }
   };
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

slow_op:
   pc--;
   ea = ANYWHERE;

slow: /* the old function does the instruction from its start */
   rem = lg[-1];
   SAVE_CPU
   run_old(F, ea);
   LOAD_CPU
   NEXT(CPU.PCAtOpcodeStart)

stop:
   SAVE_CPU
   CPU.PCAtOpcodeStart = (uint8_t*) start;
   if (!event(F))
      return;
   LOAD_CPU
   DISPATCH

looped:
   CPU.PC = (uint8_t*) pc;
   CPU.WaitAddress = (uint8_t*) wait;
   CPU.Cycles = F->limit - rem;
   F->log_end = lg;
   idle_loop(F);
   wait = (uintptr_t) CPU.WaitAddress;
   rem = F->limit - CPU.Cycles;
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
   before_instruction(&loop);
   run_cpu(&loop, Memory.RAM);

   ICPU.Registers.PC = CPU.PC - CPU.PCBase;
   IAPU.Registers.PC = IAPU.PC - IAPU.RAM;
   finishedFrame = false;
}

#endif /* CPU_LOOP */
