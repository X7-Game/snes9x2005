#include "../copyright"

/*
 * The sound CPU (SPC700) in one function.
 *
 * spc700.c has a function for each instruction and all the registers in
 * memory. Here the registers are local variables, and one instruction jumps
 * straight to the next. The results are the same, to the bit, but for one
 * thing: a word that's pushed with the stack pointer at 0 goes to $01ff and
 * $0100, like PopW() expects it.
 *
 *  - The clock is kept as "left": how many of its own cycles there are until
 *    it has to stop.
 *  - Half carry and overflow are worked out when something wants to know them:
 *    "vh" has the carries of the last addition, bit by bit.
 *  - $f0 to $ff are the only addresses that need more than a load or a store,
 *    and $ffc0 to $ffff for writes. The functions in apumem.h do those.
 */

#ifndef USE_BLARGG_APU

#include "snes9x.h"
#include "spc700.h"
#include "cpuexec.h"
#include "apu.h"
#include "apumem.h"

#ifdef APU_LOOP

#define likely(condition)    __builtin_expect(!!(condition), 1)
#define unlikely(condition)  __builtin_expect(!!(condition), 0)

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"

/* The same as S9xAPUCycleLengths */
static const uint8_t lengths[256] =
{
   2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 6, 8,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 4, 6,
   2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 4, 5, 4,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 6, 5, 2, 2, 3, 8,
   2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 6, 6,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 4, 5, 2, 2, 4, 3,
   2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 4, 5, 5,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 6,
   2, 8, 4, 5, 3, 4, 3, 6, 2, 6, 5, 4, 5, 2, 4, 5,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 12, 5,
   3, 8, 4, 5, 3, 4, 3, 6, 2, 6, 4, 4, 5, 2, 4, 4,  2, 8, 4, 5, 4, 5, 5, 6, 5, 5, 5, 5, 2, 2, 3, 4,
   3, 8, 4, 5, 4, 5, 4, 7, 2, 5, 6, 4, 5, 2, 4, 9,  2, 8, 4, 5, 5, 6, 6, 7, 4, 5, 4, 5, 2, 2, 6, 3,
   2, 8, 4, 5, 3, 4, 3, 6, 2, 4, 5, 3, 4, 3, 4, 3,  2, 8, 4, 5, 4, 5, 5, 6, 3, 4, 5, 4, 2, 2, 4, 3
};

int32_t S9xAPUStopped HOT;

/* Where it's not just memory. IAPU.DirectPage is always up to date. */

static uint32_t __attribute__((noinline)) read_high(uint8_t* pc, uint32_t offset)
{
   IAPU.PC = pc;
   return S9xAPUGetByteZ(offset);
}

static uint32_t __attribute__((noinline)) read_register(uint8_t* pc, uint32_t address)
{
   IAPU.PC = pc;
   return S9xAPUGetByte(address);
}

static void __attribute__((noinline)) write_high(uint32_t offset, uint32_t value)
{
   S9xAPUSetByteZ(value, offset);
}

static void __attribute__((noinline)) write_register(uint32_t address, uint32_t value)
{
   S9xAPUSetByte(value, address);
}

/* The operands. Code can be where the timers are, and those are 0 after they
 * have been read, so it does matter when an instruction looks at these. */
#define OP1          pc[1]
#define OP2          pc[2]
#define OP16         (pc[1] | pc[2] << 8)

/* A byte in the direct page: "offset" has 8 bits */
#define READ(value, offset) \
   { \
      uint32_t o_ = (offset); \
      if (likely(o_ < 0xf0)) \
         value = dp[o_]; \
      else \
      { \
         value = read_high(pc, o_); \
         wait1 = I->WaitAddress1; \
         wait2 = I->WaitAddress2; \
      } \
   }
#define WRITE(offset, value) \
   { \
      uint32_t o_ = (offset); \
      if (likely(o_ < 0xf0)) \
         dp[o_] = (value); \
      else \
         write_high(o_, value); \
   }

/* And anywhere: "address" has 16 bits */
#define READA(value, address) \
   { \
      uint32_t a_ = (address); \
      if (likely(a_ - 0xf0 >= 0x10)) \
         value = ram[a_]; \
      else \
      { \
         value = read_register(pc, a_); \
         wait1 = I->WaitAddress1; \
         wait2 = I->WaitAddress2; \
      } \
   }
#define WRITEA(address, value) \
   { \
      uint32_t a_ = (address); \
      if (likely(((a_ + 0x40) & 0xffff) >= 0x140)) \
         ram[a_] = (value); \
      else \
         write_register(a_, value); \
   }

#define PUSH(value) \
   { \
      ram[0x100 + s] = (value); \
      s = (s - 1) & 0xff; \
   }
#define POP(value) \
   { \
      s = (s + 1) & 0xff; \
      value = ram[0x100 + s]; \
   }
#define PUSHW(value) \
   { \
      uint32_t w_ = (value); \
      ram[0x100 + s] = w_ >> 8; \
      ram[0x100 + ((s - 1) & 0xff)] = w_; \
      s = (s - 2) & 0xff; \
   }
#define POPW(value) \
   { \
      uint32_t w_ = ram[0x100 + ((s + 1) & 0xff)]; \
      s = (s + 2) & 0xff; \
      value = w_ | ram[0x100 + s] << 8; \
   }

/* The flags: nz is 0 for Z, and has N in bit 7 */
#define ZN16(value)  nz = (value) >> 8 | (((value) & 0xff) != 0);
#define HALF         (vh & 0x10)
#define OVER         ((vh ^ vh >> 1) & 0x80)
#define PACK \
   p = (p & (Interrupt | BreakFlag | DirectPageFlag)) | (nz & Negative) | (nz ? 0 : Zero) | c | HALF >> 1 | OVER >> 1;
#define UNPACK \
   nz = (p & Negative) | !(p & Zero); \
   c = p & Carry; \
   vh = (p & (HalfCarry | Overflow)) << 1;

/* On to the next instruction */
#define NEXT(length) \
   { \
      pc += (length); \
      if (unlikely(left <= 0)) \
         goto stop; \
      goto *tab[*pc]; \
   }
#define TARGET(length, offset) \
   pc = ram + (uint16_t) (pc - ram + (length) + (int8_t) (offset));

/* A branch that's taken. The APU may wait for something in a loop: if it goes
 * back to where it last read a port or a timer, see "looped". */
#define TAKEN(length, offset) \
   { \
      TARGET(length, offset) \
      left -= 2; \
      NEXT(0) \
   }
#define TAKENW(length, offset, op) \
   { \
      TARGET(length, offset) \
      left -= 2; \
      if (unlikely(pc == wait1 || pc == wait2)) \
      { \
         v = lengths[0x##op] + 2; \
         goto looped; \
      } \
      NEXT(0) \
   }

/* Operations on d, a register or a variable, with the byte in b */
#define DO_OR(d, b)  d |= (b); nz = d;
#define DO_AND(d, b) d &= (b); nz = d;
#define DO_EOR(d, b) d ^= (b); nz = d;
#define DO_CMP(d, b) \
   { \
      uint32_t b_ = (b); \
      c = (d) >= b_; \
      nz = ((d) - b_) & 0xff; \
   }
#define DO_ADC(d, b) \
   { \
      uint32_t b_ = (b); \
      uint32_t r_ = (d) + b_ + c; \
      vh = (d) ^ b_ ^ r_; \
      c = r_ >> 8; \
      d = nz = r_ & 0xff; \
   }
#define DO_SBC(d, b) DO_ADC(d, (b) ^ 0xff)
#define DO_MOV(d, b) d = nz = (b);

#define DO_ASL(d) \
   c = d >> 7; \
   d = nz = (d << 1) & 0xff;
#define DO_LSR(d) \
   c = d & 1; \
   d = nz = d >> 1;
#define DO_ROL(d) \
   d = d << 1 | c; \
   c = d >> 8; \
   d = nz = d & 0xff;
#define DO_ROR(d) \
   d |= c << 8; \
   c = d & 1; \
   d = nz = d >> 1;
#define DO_INC(d) \
   d = nz = (d + 1) & 0xff; \
   I->WaitCounter++;
#define DO_DEC(d) \
   d = nz = (d - 1) & 0xff; \
   I->WaitCounter++;

/* An instruction */
#define OP(op)       op_##op: left -= lengths[0x##op];

/* A register and a byte in memory */
#define R_DP(op, DO, d)    OP(op) READ(v, OP1) DO(d, v) NEXT(2)
#define R_DPX(op, DO, d)   OP(op) READ(v, (OP1 + x) & 0xff) DO(d, v) NEXT(2)
#define R_DPY(op, DO, d)   OP(op) READ(v, (OP1 + y) & 0xff) DO(d, v) NEXT(2)
#define R_X(op, DO, d)     OP(op) READ(v, x) DO(d, v) NEXT(1)
#define R_ABS(op, DO, d)   OP(op) READA(v, OP16) DO(d, v) NEXT(3)
#define R_ABSX(op, DO, d)  OP(op) READA(v, (OP16 + x) & 0xffff) DO(d, v) NEXT(3)
#define R_ABSY(op, DO, d)  OP(op) READA(v, (OP16 + y) & 0xffff) DO(d, v) NEXT(3)
#define R_IMM(op, DO, d)   OP(op) DO(d, OP1) NEXT(2)
#define R_INDX(op, DO, d) \
   OP(op) \
   v = (OP1 + x) & 0xff; \
   v = dp[v] | dp[(v + 1) & 0xff] << 8; \
   READA(v, v) DO(d, v) NEXT(2)
#define R_INDY(op, DO, d) \
   OP(op) \
   v = OP1; \
   v = dp[v] | dp[v + 1] << 8; \
   READA(v, (v + y) & 0xffff) DO(d, v) NEXT(2)

/* A register into memory */
#define W_DP(op, r)        OP(op) WRITE(OP1, r) NEXT(2)
#define W_DPX(op, r)       OP(op) WRITE((OP1 + x) & 0xff, r) NEXT(2)
#define W_DPY(op, r)       OP(op) WRITE((OP1 + y) & 0xff, r) NEXT(2)
#define W_ABS(op, r)       OP(op) WRITEA(OP16, r) NEXT(3)
#define W_ABSX(op, r)      OP(op) WRITEA((OP16 + x) & 0xffff, r) NEXT(3)
#define W_ABSY(op, r)      OP(op) WRITEA((OP16 + y) & 0xffff, r) NEXT(3)

/* Memory and memory, or a constant */
#define M_DPDP(op, DO)     OP(op) READ(v, OP1) READ(t, OP2) DO(t, v) WRITE(OP2, t) NEXT(3)
#define M_DPIMM(op, DO)    OP(op) v = OP1; READ(t, OP2) DO(t, v) WRITE(OP2, t) NEXT(3)
#define M_XY(op, DO)       OP(op) READ(t, x) READ(v, y) DO(t, v) WRITE(x, t) NEXT(1)

#define M_DP(op, DO)       OP(op) READ(v, OP1) DO(v) WRITE(OP1, v) NEXT(2)
#define M_DPX(op, DO)      OP(op) READ(v, (OP1 + x) & 0xff) DO(v) WRITE((OP1 + x) & 0xff, v) NEXT(2)
#define M_ABS(op, DO)      OP(op) at = OP16; READA(v, at) DO(v) WRITEA(at, v) NEXT(3)
#define M_REG(op, DO, r)   OP(op) DO(r) NEXT(1)

#define ALU(h, g, DO) \
   R_DP(h##4, DO, a) R_ABS(h##5, DO, a) R_X(h##6, DO, a) R_INDX(h##7, DO, a) R_IMM(h##8, DO, a) \
   R_DPX(g##4, DO, a) R_ABSX(g##5, DO, a) R_ABSY(g##6, DO, a) R_INDY(g##7, DO, a)
#define ALUM(h, g, DO) \
   M_DPDP(h##9, DO) M_DPIMM(g##8, DO) M_XY(g##9, DO)
#define SHIFT(h, g, DO) \
   M_DP(h##B, DO) M_ABS(h##C, DO) M_DPX(g##B, DO) M_REG(g##C, DO, a)

#define BRANCH(op, condition) \
   OP(op) \
   if (condition) \
      TAKENW(2, OP1, op) \
   NEXT(2)

/* A bit in the direct page */
#define SET1(op, bit)      OP(op) at = OP1; READ(v, at) WRITE(at, v | 1 << bit) NEXT(2)
#define CLR1(op, bit)      OP(op) at = OP1; READ(v, at) WRITE(at, v & ~(1 << bit)) NEXT(2)
#define BBS(op, bit)       OP(op) at = OP2; READ(v, OP1) if (v & 1 << bit) TAKEN(3, at) NEXT(3)
#define BBC(op, bit)       OP(op) at = OP2; READ(v, OP1) if (!(v & 1 << bit)) TAKEN(3, at) NEXT(3)
#define BITS(h, g, bit)    SET1(h##2, bit) CLR1(g##2, bit) BBS(h##3, bit) BBC(g##3, bit)

/* A bit in the first 8 KB, and C */
#define MEMBIT \
   v = OP16; \
   t = v >> 13; \
   v &= 0x1fff;

#define ROW(h) \
   &&op_##h##0, &&op_##h##1, &&op_##h##2, &&op_##h##3, &&op_##h##4, &&op_##h##5, &&op_##h##6, &&op_##h##7, \
   &&op_##h##8, &&op_##h##9, &&op_##h##A, &&op_##h##B, &&op_##h##C, &&op_##h##D, &&op_##h##E, &&op_##h##F

/* Run it for so many of its cycles, or a little longer: to the end of the last
 * instruction that begins before that. "start" is the clock now. */
static void __attribute__((noinline, noclone)) run(SIAPU* const I, uint8_t* const ram, const int32_t start, const int32_t cycles)
{
   static void* tab[256] HOT_TABLE =
   {
      ROW(0), ROW(1), ROW(2), ROW(3), ROW(4), ROW(5), ROW(6), ROW(7),
      ROW(8), ROW(9), ROW(A), ROW(B), ROW(C), ROW(D), ROW(E), ROW(F)
   };
   int32_t        left = cycles;
   uint8_t*       pc = I->PC;
   uint8_t*       dp = I->DirectPage;
   const uint8_t* wait1 = I->WaitAddress1;
   const uint8_t* wait2 = I->WaitAddress2;
   uint32_t       a = I->Registers.YA.B.A;
   uint32_t       y = I->Registers.YA.B.Y;
   uint32_t       x = I->Registers.X;
   uint32_t       s = I->Registers.S;
   uint32_t       p = I->Registers.P;
   uint32_t       nz = I->_Zero;
   uint32_t       c = I->_Carry;
   uint32_t       vh = (p & HalfCarry) << 1 | (I->_Overflow ? 0x80 : 0);
   uint32_t       v, t, at;

   NEXT(0)

   /* The ones that make up most of all the programs come first */
   R_DP(E4, DO_MOV, a)
   R_ABS(E5, DO_MOV, a)
   R_X(E6, DO_MOV, a)
   R_IMM(E8, DO_MOV, a)
   R_DPX(F4, DO_MOV, a)
   R_ABSX(F5, DO_MOV, a)
   R_ABSY(F6, DO_MOV, a)
   R_INDY(F7, DO_MOV, a)
   R_DP(EB, DO_MOV, y)
   R_ABS(EC, DO_MOV, y)
   R_DPX(FB, DO_MOV, y)
   R_IMM(8D, DO_MOV, y)
   R_DP(F8, DO_MOV, x)
   R_IMM(CD, DO_MOV, x)

   W_DP(C4, a)
   W_ABS(C5, a)
   W_DPX(D4, a)
   W_ABSX(D5, a)
   W_ABSY(D6, a)
   W_DP(CB, y)
   W_ABS(CC, y)
   W_DP(D8, x)

   OP(8F) /* MOV dp,#imm */
      v = OP1;
      WRITE(OP2, v)
      NEXT(3)

   OP(FA) /* MOV dp,dp */
      at = OP2;
      READ(v, OP1)
      WRITE(at, v)
      NEXT(3)

   OP(BA) /* MOVW YA,dp */
      READ(a, OP1)
      READ(y, (OP1 + 1) & 0xff)
      nz = y | (a != 0);
      NEXT(2)

   OP(DA) /* MOVW dp,YA */
      WRITE(OP1, a)
      WRITE((OP1 + 1) & 0xff, y)
      NEXT(2)

   OP(5D) x = nz = a; NEXT(1)
   OP(7D) a = nz = x; NEXT(1)
   OP(DD) a = nz = y; NEXT(1)
   OP(FD) y = nz = a; NEXT(1)

   BRANCH(F0, nz == 0)
   BRANCH(D0, nz != 0)
   BRANCH(10, !(nz & 0x80))
   BRANCH(30, nz & 0x80)
   BRANCH(90, !c)
   BRANCH(B0, c)

   OP(2F) /* BRA */
      TARGET(2, OP1)
      NEXT(0)

   OP(3F) /* CALL abs */
      v = OP16;
      PUSHW(pc + 3 - ram)
      pc = ram + v;
      NEXT(0)

   OP(6F) /* RET */
      POPW(v)
      pc = ram + v;
      NEXT(0)

   OP(2E) /* CBNE dp,rel */
      at = OP2;
      READ(v, OP1)
      if (v != a)
         TAKENW(3, at, 2E)
      NEXT(3)

   OP(FE) /* DBNZ Y,rel */
      y = (y - 1) & 0xff;
      if (y)
         TAKEN(2, OP1)
      NEXT(2)

   M_REG(3D, DO_INC, x)
   M_REG(FC, DO_INC, y)
   M_REG(BC, DO_INC, a)
   M_REG(1D, DO_DEC, x)
   M_REG(DC, DO_DEC, y)
   M_REG(9C, DO_DEC, a)

   R_IMM(C8, DO_CMP, x)
   R_DP(3E, DO_CMP, x)
   R_ABS(1E, DO_CMP, x)
   R_IMM(AD, DO_CMP, y)
   R_DP(7E, DO_CMP, y)
   R_ABS(5E, DO_CMP, y)

   OP(60) c = 0; NEXT(1)
   OP(80) c = 1; NEXT(1)

   ALU(6, 7, DO_CMP)
   ALU(8, 9, DO_ADC)
   ALU(2, 3, DO_AND)
   SHIFT(0, 1, DO_ASL)
   SHIFT(4, 5, DO_LSR)
   SHIFT(2, 3, DO_ROL)

   OP(CF) /* MUL YA */
      v = a * y;
      a = v & 0xff;
      y = nz = v >> 8;
      NEXT(1)

   OP(7A) /* ADDW YA,dp */
      READ(v, OP1)
      READ(t, (OP1 + 1) & 0xff)
      v |= t << 8;
      t = a | y << 8;
      a = v + t;
      vh = (v ^ t ^ a) >> 8;
      c = a >> 16;
      y = (a >> 8) & 0xff;
      a &= 0xff;
      nz = y | (a != 0);
      NEXT(2)

   OP(3A) /* INCW dp */
      READ(v, OP1)
      READ(t, (OP1 + 1) & 0xff)
      v = ((v | t << 8) + 1) & 0xffff;
      WRITE(OP1, v)
      WRITE((OP1 + 1) & 0xff, v >> 8)
      ZN16(v)
      NEXT(2)

   OP(2D) PUSH(a) NEXT(1)
   OP(4D) PUSH(x) NEXT(1)
   OP(6D) PUSH(y) NEXT(1)
   OP(AE) POP(a) NEXT(1)
   OP(CE) POP(x) NEXT(1)
   OP(EE) POP(y) NEXT(1)

   OP(5F) /* JMP abs */
      pc = ram + OP16;
      NEXT(0)

   OP(1F) /* JMP (abs+X) */
      t = OP16 + x;
      READA(v, t & 0xffff)
      READA(t, (t + 1) & 0xffff)
      pc = ram + (v | t << 8);
      NEXT(0)

   BITS(0, 1, 0)
   BITS(2, 3, 1)
   BITS(4, 5, 2)
   BITS(6, 7, 3)
   BITS(8, 9, 4)
   BITS(A, B, 5)
   BITS(C, D, 6)
   BITS(E, F, 7)

   /* And the rest */
   ALU(0, 1, DO_OR)
   ALU(4, 5, DO_EOR)
   ALU(A, B, DO_SBC)
   ALUM(0, 1, DO_OR)
   ALUM(2, 3, DO_AND)
   ALUM(4, 5, DO_EOR)
   ALUM(8, 9, DO_ADC)
   ALUM(A, B, DO_SBC)

   OP(69) READ(v, OP1) READ(t, OP2) DO_CMP(t, v) NEXT(3)
   OP(78) v = OP1; READ(t, OP2) DO_CMP(t, v) NEXT(3)
   OP(79) READ(t, x) READ(v, y) DO_CMP(t, v) NEXT(1)

   SHIFT(6, 7, DO_ROR)
   M_DP(AB, DO_INC)
   M_ABS(AC, DO_INC)
   M_DPX(BB, DO_INC)
   M_DP(8B, DO_DEC)
   M_ABS(8C, DO_DEC)
   M_DPX(9B, DO_DEC)

   R_INDX(E7, DO_MOV, a)
   R_ABS(E9, DO_MOV, x)
   R_DPY(F9, DO_MOV, x)
   W_ABS(C9, x)
   W_DPY(D9, x)
   W_DPX(DB, y)

   OP(C6) WRITE(x, a) NEXT(1)
   OP(C7) /* MOV [dp+X],A */
      v = (OP1 + x) & 0xff;
      v = dp[v] | dp[(v + 1) & 0xff] << 8;
      WRITEA(v, a)
      NEXT(2)
   OP(D7) /* MOV [dp]+Y,A */
      v = OP1;
      v = dp[v] | dp[v + 1] << 8;
      WRITEA((v + y) & 0xffff, a)
      NEXT(2)
   OP(AF) /* MOV (X)+,A */
      WRITE(x, a)
      x = (x + 1) & 0xff;
      NEXT(1)
   OP(BF) /* MOV A,(X)+ */
      READ(a, x)
      nz = a;
      x = (x + 1) & 0xff;
      NEXT(1)

   OP(9D) x = nz = s; NEXT(1)
   OP(BD) s = x; NEXT(1)

   OP(1A) /* DECW dp */
      READ(v, OP1)
      READ(t, (OP1 + 1) & 0xff)
      v = ((v | t << 8) - 1) & 0xffff;
      WRITE(OP1, v)
      WRITE((OP1 + 1) & 0xff, v >> 8)
      ZN16(v)
      NEXT(2)

   OP(5A) /* CMPW YA,dp */
      READ(v, OP1)
      READ(t, (OP1 + 1) & 0xff)
      v |= t << 8;
      t = a | y << 8;
      c = t >= v;
      v = (t - v) & 0xffff;
      ZN16(v)
      NEXT(2)

   OP(9A) /* SUBW YA,dp */
      READ(v, OP1)
      READ(t, (OP1 + 1) & 0xff)
      v = (v | t << 8) ^ 0xffff;
      t = a | y << 8;
      a = v + t + 1;
      vh = (v ^ t ^ a) >> 8;
      c = a >> 16;
      y = (a >> 8) & 0xff;
      a &= 0xff;
      nz = y | (a != 0);
      NEXT(2)

   OP(50) if (!OVER) TAKEN(2, OP1) NEXT(2)
   OP(70) if (OVER) TAKEN(2, OP1) NEXT(2)

   OP(DE) /* CBNE dp+X,rel */
      at = OP2;
      READ(v, (OP1 + x) & 0xff)
      if (v != a)
         TAKENW(3, at, DE)
      NEXT(3)

   OP(6E) /* DBNZ dp,rel */
      t = OP1;
      at = OP2;
      READ(v, t)
      v = (v - 1) & 0xff;
      WRITE(t, v)
      if (v)
         TAKEN(3, at)
      NEXT(3)

   OP(0A) /* OR1 C,bit */
      if (!c)
      {
         MEMBIT
         READA(v, v)
         c = v >> t & 1;
      }
      NEXT(3)
   OP(2A) /* OR1 C,not bit */
      if (!c)
      {
         MEMBIT
         READA(v, v)
         c = ~v >> t & 1;
      }
      NEXT(3)
   OP(4A) /* AND1 C,bit */
      if (c)
      {
         MEMBIT
         READA(v, v)
         c = v >> t & 1;
      }
      NEXT(3)
   OP(6A) /* AND1 C,not bit */
      if (c)
      {
         MEMBIT
         READA(v, v)
         c = ~v >> t & 1;
      }
      NEXT(3)
   OP(8A) /* EOR1 C,bit */
      MEMBIT
      READA(v, v)
      c ^= v >> t & 1;
      NEXT(3)
   OP(AA) /* MOV1 C,bit */
      MEMBIT
      READA(v, v)
      c = v >> t & 1;
      NEXT(3)
   OP(CA) /* MOV1 bit,C */
      MEMBIT
      {
         uint32_t byte;

         READA(byte, v)
         byte = (byte & ~(1 << t)) | c << t;
         WRITEA(v, byte)
      }
      NEXT(3)
   OP(EA) /* NOT1 bit */
      MEMBIT
      {
         uint32_t byte;

         READA(byte, v)
         byte ^= 1 << t;
         WRITEA(v, byte)
      }
      NEXT(3)

   OP(0E) /* TSET1 abs */
      v = OP16;
      READA(t, v)
      WRITEA(v, t | a)
      nz = (a - t) & 0xff;
      NEXT(3)
   OP(4E) /* TCLR1 abs */
      v = OP16;
      READA(t, v)
      WRITEA(v, t & ~a)
      nz = (a - t) & 0xff;
      NEXT(3)

   OP(9E) /* DIV YA,X */
      vh = (x & 0x0f) <= (y & 0x0f) ? 0x10 : 0;
      v = a | y << 8;
      x <<= 9;
      for (t = 0; t < 9; t++)
      {
         v <<= 1;
         if (v & 0x20000)
            v = (v & 0x1ffff) | 1;
         if (v >= x)
            v ^= 1;
         if (v & 1)
            v = (v - x) & 0x1ffff;
      }
      x >>= 9;
      vh |= (v & 0x100) >> 1;
      y = (v >> 9) & 0xff;
      a = nz = v & 0xff;
      NEXT(1)

   OP(9F) /* XCN A */
      a = nz = (a >> 4 | a << 4) & 0xff;
      NEXT(1)

   OP(BE) /* DAS A */
      if (a > 0x99 || !c)
      {
         a = (a - 0x60) & 0xff;
         c = 0;
      }
      if ((a & 0x0f) > 9 || !HALF)
         a = (a - 6) & 0xff;
      nz = a;
      NEXT(1)

   OP(DF) /* DAA A */
      if (a > 0x99 || c)
      {
         a = (a + 0x60) & 0xff;
         c = 1;
      }
      if ((a & 0x0f) > 9 || HALF)
         a = (a + 6) & 0xff;
      nz = a;
      NEXT(1)

   op_01: op_11: op_21: op_31: op_41: op_51: op_61: op_71:
   op_81: op_91: op_A1: op_B1: op_C1: op_D1: op_E1: op_F1: /* TCALL */
      left -= 8;
      v = 0xffde - (*pc >> 4) * 2;
      PUSHW(pc + 1 - ram)
      pc = ram + (ram[v] | ram[v + 1] << 8);
      NEXT(0)

   OP(4F) /* PCALL */
      v = OP1;
      PUSHW(pc + 2 - ram)
      pc = ram + 0xff00 + v;
      NEXT(0)

   OP(0F) /* BRK */
      PUSHW(pc + 1 - ram)
      PACK
      PUSH(p)
      p = (p | BreakFlag) & ~Interrupt;
      pc = ram + (ram[0xffde] | ram[0xffdf] << 8);
      NEXT(0)

   OP(7F) /* RETI: spc700.c leaves the direct page where it is */
      POP(p)
      UNPACK
      POPW(v)
      pc = ram + v;
      NEXT(0)

   OP(0D) /* PUSH PSW */
      PACK
      PUSH(p)
      NEXT(1)
   OP(8E) /* POP PSW */
      POP(p)
      UNPACK
      dp = I->DirectPage = p & DirectPageFlag ? ram + 0x100 : ram;
      NEXT(1)

   OP(20) /* CLRP */
      p &= ~DirectPageFlag;
      dp = I->DirectPage = ram;
      NEXT(1)
   OP(40) /* SETP */
      p |= DirectPageFlag;
      dp = I->DirectPage = ram + 0x100;
      NEXT(1)

   OP(E0) vh = 0; NEXT(1)
   OP(ED) c ^= 1; NEXT(1)
   OP(A0) p |= Interrupt; NEXT(1)
   OP(C0) p &= ~Interrupt; NEXT(1)
   OP(00) NEXT(1)

   OP(FF) /* STOP */
      Settings.APUEnabled = false; /* until the next reset */
      left += lengths[0xff];
   OP(EF) /* SLEEP */
      APU.TimerEnabled[0] = APU.TimerEnabled[1] = APU.TimerEnabled[2] = false;
      v = lengths[0xef];
      goto halt;

looped:
   /* APUShutdown() in spc700.c */
   if (!Settings.Shutdown)
      NEXT(0)
   if (I->WaitCounter)
   {
      I->WaitCounter = I->WaitCounter >= 2 ? 1 : 0;
      NEXT(0)
   }
   if (!ICPU.CPUExecuting)
   {
      /* The main CPU waits too: on to the next event */
      APU.Cycles = CPU.Cycles = CPU.NextEvent;
      goto save;
   }

halt: /* nothing to do for now. "v" is the length of the last instruction. */
   if (!I->APUExecuting)
      NEXT(0)
   I->APUExecuting = false;
   S9xAPUStopped = start + (cycles - left - (int32_t) v) * I->OneCycle;

stop:
   APU.Cycles = start + (cycles - left) * I->OneCycle;

save:
   I->PC = pc;
   I->Registers.YA.B.A = a;
   I->Registers.YA.B.Y = y;
   I->Registers.X = x;
   I->Registers.S = s;
   I->Registers.P = (p & ~HalfCarry) | HALF >> 1;
   I->_Zero = nz;
   I->_Carry = c;
   I->_Overflow = OVER != 0;
}

#pragma GCC diagnostic pop

void S9xAPULoop(int32_t last)
{
   static int32_t  cycle HOT = 0;
   static uint32_t inverse HOT;
   int32_t         start = APU.Cycles;

   if (unlikely(IAPU.OneCycle != cycle))
   {
      cycle = IAPU.OneCycle;
      inverse = 0xffffffffu / cycle + 1;
   }
   /* (last - start) / cycle + 1, without a division */
   run(&IAPU, IAPU.RAM, start, (int32_t) ((uint64_t) inverse * (uint32_t) (last - start) >> 32) + 1);
}

#endif /* APU_LOOP */
#endif /* USE_BLARGG_APU */
