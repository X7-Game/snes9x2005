#include "../copyright"

#include "fxemu.h"
#include "fxinst.h"
#include "fxrec.h"

/*
 * The GSU (Super FX) recompiler.
 *
 * Turns the GSU's code into MIPS code the first time it runs, and runs
 * that from then on. The interpreter in fxinst.c defines what every
 * instruction does; compiled code leaves the same registers, flags and RAM
 * behind, and leaves the rare instructions to the interpreter altogether.
 * tests/gsu/ compares the two on random programs.
 *
 * Only code in ROM is compiled (nothing can change it, except cheats, which
 * throw the compiled code away).
 *
 * How it works:
 *
 * - Blocks. A block starts anywhere a program jumps to and follows the code
 *   through every branch that is not taken and every jump to a fixed
 *   address. Taken branches leave the block. A block is found by the place
 *   it starts at and everything else that is fixed when its code is made:
 *   the program bank, the plot options and colour depth, and the ALT, WITH,
 *   TO and FROM prefixes in effect there. So prefixes and NOPs take no code.
 *
 * - The pipeline. An instruction byte is fetched while the one before it
 *   runs, so the byte behind a jump still runs, with R15 already at the
 *   target. A State holds the address of the fetched byte and R15; decode()
 *   follows both exactly as the interpreter does.
 *
 * - Registers. R0-R14 always stay in host registers, with the 16 bit value
 *   in the upper half and zeros in the lower. Then the sign is the host's
 *   sign, comparisons and carries need no masking, and most instructions
 *   are a single host instruction. R15 is always known.
 *
 * - Flags. They are not computed where they are set, only remembered (see
 *   Known): "zero if R3 is 0", "carry of R1 + R2". A branch then compares the
 *   registers directly. If a register a flag depends on is about to change
 *   while the flag is still needed, the flag is computed and stored at its
 *   home first. Whether it is needed is known: look_ahead() follows the
 *   program from every exit of a block.
 *
 * - The ROM buffer. The GSU fetches the byte at R14 whenever R14 changes.
 *   Compiled code reads it where it is used. Only ROMB needs care: until R14
 *   changes, the byte still is the one from the old bank ("romsaved").
 *
 * - R13. LOOP jumps to the address in R13, nearly always the same one. A
 *   block that has a LOOP makes sure at its start that R13 is what it was
 *   when the block was compiled, and the same for registers with word
 *   addresses in them that they are even. If not, another version of the
 *   block that relies on nothing ("careful") takes over.
 *
 * - Runs with a limit. Most games let the GSU run until it stops, but Winter
 *   Gold and Dirt Racer give it so many instructions for each line of the
 *   picture. Their blocks count: each one begins with a look at whether all
 *   of it still fits, and if not, the interpreter runs what is left. The next
 *   run goes on in the middle of something, and the interpreter also does
 *   that, up to the next jump. In between, the flags that nothing will read
 *   may have old values; everything else is right after any number of
 *   instructions.
 */

#ifdef FX_RECOMPILER

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

extern FxRegs_s GSU;

/* The code buffer: everything is thrown away when it is full */
#ifndef CODE_BYTES
#define CODE_BYTES   (2 * 1024 * 1024)
#endif
#define BLOCK_BYTES  (96 * 1024)    /* no block takes more than this */
#define MAX_BLOCKS   8192
#define MAX_EXITS    32768
#define HASH_SIZE    4096           /* a power of 2 */
#ifndef JUMPS_SIZE
#define JUMPS_SIZE   512            /* a power of 2 */
#endif
#define MAX_INS      96             /* instructions in a block, without prefixes */
#define MAX_COUNT    250            /* ... and with them */
#define LIMIT_COUNT  40             /* the same for runs with a limit: what doesn't fit is interpreted */
#define MAX_LEAVES   (2 * MAX_INS + 8)
#define LOOK_AHEAD   64             /* instructions to follow from an exit */

/* tests/gsu/ builds this file with a counter here: which entries of the
 * opcode table have been compiled */
#ifndef FX_REC_TRACE
#define FX_REC_TRACE(index)
#endif

/* ------------------------------------------------------------------ */
/* The MIPS side: registers and instructions */

enum
{
   HZERO = 0,
   HT1 = 1, HT2, HT3, HT4, HT5,     /* for one instruction's own use */
   HC1 = 6, HC2,                    /* what a branch compares */
   HR0 = 8,                         /* R0 - R14 are $8 - $22 */
   HRAM = 23,                       /* the RAM bank */
   HROM = 24,                       /* the ROM bank */
   HCY = 25,                        /* the carry flag's home: 0 or 0x10000 */
   HONE = 28,                       /* 0x10000, a 1 in the upper half */
   HSP = 29,
   HGSU = 30,                       /* &GSU */
   HPL = 31                         /* the color register's low nibble as bit planes */
};
#define HR(n) ((uint32_t) HR0 + (n))

/* fxemu.h brings in the 65c816's registers */
#undef SH

static uint32_t* cp;                /* where the next instruction goes */
static uint32_t* fill_from;         /* a branch may take an instruction behind this into its delay slot */

#define EMIT_R(rs, rt, rd, sa, fn) \
   (*cp++ = ((uint32_t) (rs) << 21) | ((uint32_t) (rt) << 16) | ((uint32_t) (rd) << 11) | ((uint32_t) (sa) << 6) | (fn))
#define EMIT_R2(op, rs, rt, rd, sa, fn) \
   (*cp++ = ((uint32_t) (op) << 26) | ((uint32_t) (rs) << 21) | ((uint32_t) (rt) << 16) | ((uint32_t) (rd) << 11) \
          | ((uint32_t) (sa) << 6) | (fn))
#define EMIT_I(op, rs, rt, imm) \
   (*cp++ = ((uint32_t) (op) << 26) | ((uint32_t) (rs) << 21) | ((uint32_t) (rt) << 16) | ((uint32_t) (imm) & 0xffff))

#define NOP()               (*cp++ = 0)
#define SLL(rd, rt, sa)     EMIT_R(0, rt, rd, sa, 0x00)
#define SRL(rd, rt, sa)     EMIT_R(0, rt, rd, sa, 0x02)
#define SRA(rd, rt, sa)     EMIT_R(0, rt, rd, sa, 0x03)
#define SRLV(rd, rt, rs)    EMIT_R(rs, rt, rd, 0, 0x06)
#define MOVZ(rd, rs, rt)    EMIT_R(rs, rt, rd, 0, 0x0a)
#define MFHI(rd)            EMIT_R(0, 0, rd, 0, 0x10)
#define MULT(rs, rt)        EMIT_R(rs, rt, 0, 0, 0x18)
#define MULTU(rs, rt)       EMIT_R(rs, rt, 0, 0, 0x19)
#define ADDU(rd, rs, rt)    EMIT_R(rs, rt, rd, 0, 0x21)
#define SUBU(rd, rs, rt)    EMIT_R(rs, rt, rd, 0, 0x23)
#define AND(rd, rs, rt)     EMIT_R(rs, rt, rd, 0, 0x24)
#define OR(rd, rs, rt)      EMIT_R(rs, rt, rd, 0, 0x25)
#define XOR(rd, rs, rt)     EMIT_R(rs, rt, rd, 0, 0x26)
#define NOR(rd, rs, rt)     EMIT_R(rs, rt, rd, 0, 0x27)
#define SLT(rd, rs, rt)     EMIT_R(rs, rt, rd, 0, 0x2a)
#define SLTU(rd, rs, rt)    EMIT_R(rs, rt, rd, 0, 0x2b)
#define ADDIU(rt, rs, imm)  EMIT_I(9, rs, rt, imm)
#define SLTIU(rt, rs, imm)  EMIT_I(11, rs, rt, imm)
#define ANDI(rt, rs, imm)   EMIT_I(12, rs, rt, imm)
#define ORI(rt, rs, imm)    EMIT_I(13, rs, rt, imm)
#define XORI(rt, rs, imm)   EMIT_I(14, rs, rt, imm)
#define LUI(rt, imm)        EMIT_I(15, 0, rt, imm)
#define LW(rt, ofs, rs)     EMIT_I(35, rs, rt, ofs)
#define LBU(rt, ofs, rs)    EMIT_I(36, rs, rt, ofs)
#define LHU(rt, ofs, rs)    EMIT_I(37, rs, rt, ofs)
#define SB(rt, ofs, rs)     EMIT_I(40, rs, rt, ofs)
#define SH(rt, ofs, rs)     EMIT_I(41, rs, rt, ofs)
#define SW(rt, ofs, rs)     EMIT_I(43, rs, rt, ofs)
#define MUL(rd, rs, rt)     EMIT_R2(28, rs, rt, rd, 0, 0x02)
#define EXT(rt, rs, pos, n) EMIT_R2(31, rs, rt, (n) - 1, pos, 0x00)
#define INS(rt, rs, pos, n) EMIT_R2(31, rs, rt, (pos) + (n) - 1, pos, 0x04)
#define WSBH(rd, rt)        EMIT_R2(31, 0, rt, rd, 0x02, 0x20)
#define SEB(rd, rt)         EMIT_R2(31, 0, rt, rd, 0x10, 0x20)
/* DSP ASE, release 1 and 2 */
#define LHX(rd, rx, rs)     EMIT_R2(31, rs, rx, rd, 0x04, 0x0a)
#define LBUX(rd, rx, rs)    EMIT_R2(31, rs, rx, rd, 0x06, 0x0a)
#define SHRAPH(rd, rt, sa)  EMIT_R2(31, sa, rt, rd, 0x09, 0x13)
#define SHRLPH(rd, rt, sa)  EMIT_R2(31, sa, rt, rd, 0x19, 0x13)
#define PRECRQPHW(rd, rs, rt)  EMIT_R2(31, rs, rt, rd, 0x14, 0x11)
#define PRECRQQBPH(rd, rs, rt) EMIT_R2(31, rs, rt, rd, 0x0c, 0x11)

#define MOVE(rd, rs) \
   do { \
      if ((rd) != (rs)) \
         ADDU(rd, rs, HZERO); \
   } while (0)

/* A field of GSU, for loads and stores */
#define OFS(field) ((int32_t) offsetof(FxRegs_s, field))

/* Conditions: a branch instruction and what it compares. The one with the
 * number ^ 1 is the opposite. */
enum { B_EQ, B_NE, B_LTZ, B_GEZ };

typedef struct
{
   uint8_t op, rs, rt;
} Cond;

static uint32_t branch_word(const Cond* c)
{
   switch (c->op)
   {
      case B_EQ:
         return (4u << 26) | ((uint32_t) c->rs << 21) | ((uint32_t) c->rt << 16);
      case B_NE:
         return (5u << 26) | ((uint32_t) c->rs << 21) | ((uint32_t) c->rt << 16);
      case B_LTZ:
         return (1u << 26) | ((uint32_t) c->rs << 21);
      default:
         return (1u << 26) | ((uint32_t) c->rs << 21) | (1u << 16);
   }
}

/* The register an instruction writes, 0 if none */
static uint32_t written_by(uint32_t w)
{
   uint32_t fn = w & 63;
   switch (w >> 26)
   {
      case 0:
         return fn == 0x18 || fn == 0x19 ? 0 : (w >> 11) & 31;
      case 28:
         return (w >> 11) & 31;
      case 31:
         return fn == 0x00 || fn == 0x04 ? (w >> 16) & 31 : (w >> 11) & 31;
      case 40:
      case 41:
      case 43:
         return 0;
      default:
         return (w >> 16) & 31;
   }
}

/* Emits a branch or jump, with the instruction before it in its delay slot
 * if that is possible. Returns where the branch is. */
static uint32_t* emit_jump(uint32_t word, uint32_t reads1, uint32_t reads2)
{
   uint32_t* at;
   if (cp > fill_from)
   {
      uint32_t before = cp[-1];
      uint32_t w = written_by(before);
      if (w == 0 || (w != reads1 && w != reads2))
      {
         at = cp - 1;
         at[0] = word;
         *cp++ = before;
         fill_from = cp;
         return at;
      }
   }
   at = cp;
   *cp++ = word;
   NOP();
   fill_from = cp;
   return at;
}

static uint32_t* emit_branch(const Cond* c)
{
   return emit_jump(branch_word(c), c->rs, c->op <= B_NE ? c->rt : 0);
}

static uint32_t jump_word(const uint32_t* to)
{
   return (2u << 26) | (((uint32_t) (uintptr_t) to >> 2) & 0x3ffffff);
}

/* Points a branch at an address. False if it is too far away. */
static int aim(uint32_t* at, const uint32_t* to)
{
   ptrdiff_t d = to - (at + 1);
   if (d < -32768 || d > 32767)
      return 0;
   *at = (*at & 0xffff0000) | ((uint32_t) d & 0xffff);
   return 1;
}

/* A branch from somewhere before leads here */
static void bind_here(uint32_t* at)
{
   aim(at, cp);
   fill_from = cp;
}

/* A host register with a 16 bit value in the upper half */
static uint32_t upper(uint32_t value, uint32_t temp)
{
   value &= 0xffff;
   if (value == 0)
      return HZERO;
   if (value == 1)
      return HONE;
   LUI(temp, value);
   return temp;
}

/* ------------------------------------------------------------------ */
/* The GSU side: decoding */

/* Where the GSU is between two instructions */
typedef struct
{
   uint16_t at;      /* the address of the byte in the pipeline, the next one to run */
   uint16_t r15;     /* R15, where the pipeline is filled from next: at + 1, but not behind a jump */
   uint8_t  alt;     /* ALT1 is bit 0, ALT2 bit 1 */
   uint8_t  b;       /* the B flag */
   uint8_t  s, d;    /* the source and destination registers */
} State;

/* Flags, and other things that live on from one instruction to the next */
#define F_SZ   1     /* sign and zero */
#define F_C    2     /* carry */
#define F_OV   4     /* overflow */
#define F_LR   8     /* the last RAM address used */
#define F_RB   16    /* the ROM buffer */
#define F_ALL  31

enum
{
   I_NONE,           /* NOP, a prefix or a jump to a fixed address: takes no code */
   I_STOP,
   I_SLOW,           /* the interpreter's */
   I_BRANCH, I_LOOP, I_JUMP, I_CACHE,
   I_CONST, I_MOVE, I_MOVES, I_INC, I_DEC,
   I_ADD, I_ADC, I_SUB, I_SBC, I_CMP,
   I_AND, I_BIC, I_OR, I_XOR, I_NOT,
   I_MULT, I_UMULT, I_FMULT, I_LMULT,
   I_LSR, I_ASR, I_DIV2, I_ROL, I_ROR, I_SWAP, I_SEX, I_LOB, I_HIB, I_MERGE,
   I_LDW, I_LDB, I_STW, I_STB, I_SBK, I_LM, I_SM,
   I_GETB, I_GETBH, I_GETBL, I_GETBS, I_GETC, I_COLOR, I_PLOT, I_RAMB, I_ROMB,
   I_COUNT
};

#define N_IMM  16    /* instead of a register number: the value is in imm */

typedef struct
{
   uint8_t  op;
   uint8_t  s, d;    /* source and destination register */
   uint8_t  n;       /* the other operand's register, or N_IMM */
   uint16_t imm;
   uint16_t pc;      /* R15 as the instruction sees it */
   uint8_t  cond;    /* I_BRANCH: opcode - 6 */
   uint8_t  fixed;   /* one byte long and independent of R15, so it does the
                        same in a delay slot, whether the jump is taken or not */
   uint8_t  use, def; /* the flags it reads and writes */
   uint8_t  live;    /* the flags that matter behind it */
   uint8_t  joined;  /* it is in the delay slot of the branch before it */
   int16_t  leave;   /* the branch taken behind it, or -1 */
   uint16_t count;   /* instructions since the start of the block, with this one */
   int32_t  r13;     /* R13 behind it, -1 if not known */
   State    before, after;
   State    taken;   /* I_BRANCH: where the branch goes */
} Ins;

#define HAS_S  1     /* reads register s */
#define HAS_D  2     /* writes register d */
static const uint8_t ins_info[I_COUNT] =
{
   0, 0, 0,
   0, 0, 0, 0,
   HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D,
   HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S,
   HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D,
   HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D,
   HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D,
   HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_D,
   HAS_D, HAS_D, HAS_S, HAS_S, HAS_S, HAS_D, HAS_S,
   HAS_D, HAS_S | HAS_D, HAS_S | HAS_D, HAS_D, 0, HAS_S, 0, HAS_S, HAS_S
};

static const uint8_t* prg;          /* the program bank being compiled */

/* Whether nothing is left over from a prefix */
static int is_clean(const State* st)
{
   return !(st->alt | st->b | st->s | st->d);
}

static void decode(const State* st, Ins* in)
{
   uint32_t op  = prg[st->at];
   uint32_t n   = op & 15;
   uint32_t alt = st->alt;
   uint16_t pc  = st->r15;
   uint32_t b1  = prg[pc];
   int32_t  reg_n = -1;             /* a register operand */

   in->op     = I_SLOW;
   in->s      = st->s;
   in->d      = st->d;
   in->n      = N_IMM;
   in->imm    = 0;
   in->pc     = pc;
   in->cond   = 0;
   in->fixed  = 1;
   in->use    = 0;
   in->def    = 0;
   in->live   = 0;
   in->joined = 0;
   in->leave  = -1;
   in->before = *st;
   /* What most instructions do: one byte, and the prefixes are used up */
   in->after.at  = pc;
   in->after.r15 = (uint16_t) (pc + 1);
   in->after.alt = in->after.b = in->after.s = in->after.d = 0;

/* Leaves the prefixes alone */
#define KEEP_PREFIXES() \
   (in->after.alt = st->alt, in->after.b = st->b, in->after.s = st->s, in->after.d = st->d)
/* Has more bytes: they come from where R15 points */
#define MORE_BYTES(k) \
   (in->fixed = 0, in->after.at = (uint16_t) (pc + (k)), in->after.r15 = (uint16_t) (pc + (k) + 1))

   switch (op >> 4)
   {
      case 0x0:
         switch (n)
         {
            case 0x0:
               in->op    = I_STOP;
               in->use   = F_SZ | F_C | F_OV | F_LR;
               in->fixed = 0;
               break;
            case 0x1:
               in->op = I_NONE;
               break;
            case 0x2:
               in->op    = I_CACHE;
               in->imm   = pc & 0xfff0;
               in->fixed = 0;
               break;
            case 0x3:
               in->op  = I_LSR;
               in->def = F_SZ | F_C;
               break;
            case 0x4:
               in->op  = I_ROL;
               in->use = F_C;
               in->def = F_SZ | F_C;
               break;
            case 0x5:               /* bra */
               in->op = I_NONE;
               KEEP_PREFIXES();
               MORE_BYTES(1);
               in->after.r15 = (uint16_t) (pc + 1 + SEX8(b1));
               break;
            default:
            {
               static const uint8_t reads[5] = { F_SZ | F_OV, F_SZ, F_SZ, F_C, F_OV };
               in->op   = I_BRANCH;
               in->cond = (uint8_t) (n - 6);
               in->use  = reads[in->cond >> 1];
               KEEP_PREFIXES();
               MORE_BYTES(1);
               in->taken     = in->after;
               in->taken.r15 = (uint16_t) (pc + 1 + SEX8(b1));
               break;
            }
         }
         break;

      case 0x1:                     /* to, or move after with */
         if (!st->b)
         {
            in->op = I_NONE;
            KEEP_PREFIXES();
            in->after.d = (uint8_t) n;
         }
         else if (n != 15)
         {
            in->op = I_MOVE;
            in->d  = (uint8_t) n;
         }
         else if (st->s != 15)
         {
            in->op    = I_JUMP;
            in->n     = st->s;
            in->fixed = 0;
         }
         else
         {
            in->op        = I_NONE;
            in->after.r15 = pc;
            in->fixed     = 0;
         }
         break;

      case 0x2:                     /* with */
         in->op = I_NONE;
         in->after.alt = st->alt;
         in->after.b   = 1;
         in->after.s   = in->after.d = (uint8_t) n;
         break;

      case 0x3:
         if (n < 12)
         {
            in->op  = alt & 1 ? I_STB : I_STW;
            in->def = F_LR;
            reg_n   = (int32_t) n;
         }
         else if (n == 12)
         {
            in->op    = I_LOOP;
            in->def   = F_SZ;
            in->fixed = 0;
         }
         else
         {
            in->op = I_NONE;
            KEEP_PREFIXES();
            in->after.alt = (uint8_t) (alt | (n - 12));
            in->after.b   = 0;
         }
         break;

      case 0x4:
         if (n < 12)
         {
            in->op  = alt & 1 ? I_LDB : I_LDW;
            in->def = F_LR;
            reg_n   = (int32_t) n;
         }
         else if (n == 12)
            in->op = alt & 1 ? I_SLOW : I_PLOT;
         else if (n == 13)
         {
            in->op  = I_SWAP;
            in->def = F_SZ;
         }
         else if (n == 14)
            in->op = alt & 1 ? I_SLOW : I_COLOR;
         else
         {
            in->op  = I_NOT;
            in->def = F_SZ;
         }
         break;

      case 0x5:
         in->op  = alt & 1 ? I_ADC : I_ADD;
         in->use = alt & 1 ? F_C : 0;
         in->def = F_SZ | F_C | F_OV;
         if (alt & 2)
            in->imm = (uint16_t) n;
         else
            reg_n = (int32_t) n;
         break;

      case 0x6:
      {
         static const uint8_t ops[4] = { I_SUB, I_SBC, I_SUB, I_CMP };
         in->op  = ops[alt];
         in->use = alt == 1 ? F_C : 0;
         in->def = F_SZ | F_C | F_OV;
         if (alt == 2)
            in->imm = (uint16_t) n;
         else
            reg_n = (int32_t) n;
         break;
      }

      case 0x7:
      case 0xc:
         if (n == 0)
         {
            in->op  = op == 0x70 ? I_MERGE : I_HIB;
            in->def = op == 0x70 ? F_SZ | F_C | F_OV : F_SZ;
            break;
         }
         in->op  = op < 0x80 ? (alt & 1 ? I_BIC : I_AND) : (alt & 1 ? I_XOR : I_OR);
         in->def = F_SZ;
         if (alt & 2)
            in->imm = (uint16_t) n;
         else
            reg_n = (int32_t) n;
         break;

      case 0x8:
         in->op  = alt & 1 ? I_UMULT : I_MULT;
         in->def = F_SZ;
         if (alt & 2)
            in->imm = (uint16_t) n;
         else
            reg_n = (int32_t) n;
         break;

      case 0x9:
         switch (n)
         {
            case 0:
               in->op  = I_SBK;
               in->use = F_LR;
               break;
            case 1: case 2: case 3: case 4:      /* link */
               in->op    = I_CONST;
               in->d     = 11;
               in->imm   = (uint16_t) (pc + n);
               in->fixed = 0;
               break;
            case 5:
               in->op  = I_SEX;
               in->def = F_SZ;
               break;
            case 6:
               in->op  = alt & 1 ? I_DIV2 : I_ASR;
               in->def = F_SZ | F_C;
               break;
            case 7:
               in->op  = I_ROR;
               in->use = F_C;
               in->def = F_SZ | F_C;
               break;
            case 14:
               in->op  = I_LOB;
               in->def = F_SZ;
               break;
            case 15:
               in->op  = alt & 1 ? I_LMULT : I_FMULT;
               in->def = F_SZ | F_C;
               break;
            default:                /* jmp; ljmp is the interpreter's */
               in->fixed = 0;
               if (!(alt & 1))
               {
                  in->op = I_JUMP;
                  in->n  = (uint8_t) n;
               }
               break;
         }
         break;

      case 0xa:
      case 0xf:
      {
         uint32_t value = op < 0xb0 ? b1 : b1 | ((uint32_t) prg[(uint16_t) (pc + 1)] << 8);
         if (op < 0xb0)
         {
            MORE_BYTES(1);
            value = alt ? value << 1 : (uint32_t) SEX8(value);
         }
         else
            MORE_BYTES(2);
         in->imm = (uint16_t) value;
         if (alt == 0)              /* ibt, iwt */
         {
            if (n == 15)
            {
               in->op        = I_NONE;
               in->after.r15 = (uint16_t) value;
            }
            else
            {
               in->op = I_CONST;
               in->d  = (uint8_t) n;
            }
         }
         else if (alt == 2)         /* sms, sm */
         {
            in->op  = I_SM;
            in->s   = (uint8_t) n;
            in->def = F_LR;
         }
         else                       /* lms, lm */
         {
            in->op  = I_LM;
            in->d   = (uint8_t) n;
            in->def = F_LR;
         }
         break;
      }

      case 0xb:                     /* from, or moves after with */
         if (!st->b)
         {
            in->op = I_NONE;
            KEEP_PREFIXES();
            in->after.s = (uint8_t) n;
         }
         else
         {
            in->op  = I_MOVES;
            in->s   = (uint8_t) n;
            in->def = F_SZ | F_OV;
         }
         break;

      case 0xd:
      case 0xe:
         if (n < 15)
         {
            in->op  = op < 0xe0 ? I_INC : I_DEC;
            in->s   = in->d = (uint8_t) n;
            in->def = F_SZ;
         }
         else if (op == 0xdf)
         {
            in->op  = alt == 3 ? I_ROMB : alt == 2 ? I_RAMB : I_GETC;
            in->use = alt < 2 ? F_RB : 0;
         }
         else
         {
            in->op  = (uint8_t) (I_GETB + alt);
            in->use = F_RB;
         }
         break;
   }
#undef KEEP_PREFIXES
#undef MORE_BYTES

   if (reg_n == 15)                 /* R15 as an operand is a constant */
   {
      in->imm   = pc;
      in->fixed = 0;
   }
   else if (reg_n >= 0)
      in->n = (uint8_t) reg_n;
   if ((ins_info[in->op] & HAS_S) && in->s == 15)
   {
      in->fixed = 0;
      if (in->op == I_MOVE)
      {
         in->op  = I_CONST;
         in->imm = pc;
      }
   }
   if (ins_info[in->op] & HAS_D)
   {
      if (in->d == 15)
         in->op = I_SLOW;           /* a jump to a computed address */
      else if (in->d == 14)
         in->def |= F_RB;
   }
   if (in->op == I_SLOW)
   {
      in->use   = F_ALL;
      in->def   = 0;
      in->fixed = 0;
   }
}

/* The GSU registers an instruction writes, one bit each */
static uint32_t registers_written(const Ins* in)
{
   uint32_t w = ins_info[in->op] & HAS_D ? 1u << in->d : 0;
   if (in->op == I_LMULT)
      w |= 1u << 4;
   else if (in->op == I_PLOT)
      w |= 1u << 1;
   else if (in->op == I_LOOP)
      w |= 1u << 12;
   return w;
}

/* R13 after an instruction, if it was r13 before it (-1: not known) */
static int32_t r13_after(const Ins* in, int32_t r13)
{
   if (!(registers_written(in) & (1u << 13)))
      return r13;
   return in->op == I_CONST ? in->imm : -1;
}

/* ------------------------------------------------------------------ */
/* Which flags matter at an exit */

#define MAX_SEEN 24

typedef struct
{
   uint32_t live;                   /* flags found to be read before they are written */
   int      budget;                 /* instructions left to look at */
   int      num_seen;
   struct
   {
      State    st;
      int32_t  r13;
      uint32_t open;
   } seen[MAX_SEEN];
} Look;

/* Follows the program from st. "open" are the flags whose fate is not known. */
static void look(Look* l, State st, uint32_t open, int32_t r13)
{
   int i;

   /* Been here already, with at least the same questions? */
   for (i = 0; i < l->num_seen; i++)
      if (l->seen[i].r13 == r13 && !memcmp(&l->seen[i].st, &st, sizeof(State)) && !(open & ~l->seen[i].open))
         return;
   if (l->num_seen < MAX_SEEN)
   {
      l->seen[l->num_seen].st   = st;
      l->seen[l->num_seen].r13  = r13;
      l->seen[l->num_seen].open = open;
      l->num_seen++;
   }

   while ((open &= ~l->live) != 0)
   {
      Ins in;
      if (l->budget-- <= 0)
      {
         l->live |= open;
         return;
      }
      decode(&st, &in);
      l->live |= open & in.use;
      open &= ~(uint32_t) (in.use | in.def);
      switch (in.op)
      {
         case I_STOP:
            return;
         case I_JUMP:
            l->live |= open;
            return;
         case I_SLOW:
            return;                 /* reads everything */
         case I_BRANCH:
            look(l, in.taken, open, r13);
            break;
         case I_LOOP:
            if (r13 < 0)
            {
               l->live |= open;
               return;
            }
            in.taken     = in.after;
            in.taken.r15 = (uint16_t) r13;
            look(l, in.taken, open, r13);
            break;
      }
      r13 = r13_after(&in, r13);
      st  = in.after;
   }
}

static uint32_t look_ahead(const State* st, int32_t r13)
{
   Look l;
   l.live     = 0;
   l.budget   = LOOK_AHEAD;
   l.num_seen = 0;
#ifdef FX_REC_ALL_LIVE
   l.live     = F_ALL;              /* test builds: every flag is right at every exit */
#endif
   look(&l, *st, F_ALL, r13);
   return l.live;
}

/* ------------------------------------------------------------------ */
/* What is known about flags and registers at one point of a block */

enum
{
   K_DEAD,           /* nobody needs it, so nobody knows it */
   K_HOME,           /* it is at its home */
   K_CONST,          /* it is always the same: imm (for F_SZ, the result it comes from) */
   K_VALUE,          /* F_SZ: of register d */
   K_BYTE,           /* F_SZ: of the low byte of register d, which is all there is in it */
   K_ADD, K_SUB,     /* of d = a + b, d = a - b; two of the three registers are enough
                        (after an addition, F_SZ is a K_VALUE) */
   K_MERGE,          /* the four odd tests MERGE does on its result d */
   K_BIT15, K_BIT7   /* the flag is this bit of register d */
};
#define GONE 0xff    /* this register has another value by now */

typedef struct
{
   uint8_t  kind;
   uint8_t  a, b, d;
   uint16_t imm;     /* b, if b is N_IMM */
   uint16_t id;      /* the instruction it comes from */
} Flag;

#define LR_DEAD  0xfd
#define LR_HOME  0xfe
#define LR_CONST 0xff

typedef struct
{
   Flag     sz, c, ov;
   uint8_t  lr;      /* the register that holds the last RAM address, or LR_... */
   uint16_t lr_at;
   uint8_t  romsaved; /* the ROM buffer is in GSU.vRomBuffer, not at R14 */
   uint16_t even, odd; /* registers known to be even or odd, one bit each */
} Known;

static Known now;

static void bug(const char* what)
{
#ifdef FX_REC_CHECK
   fprintf(stderr, "GSU recompiler: %s\n", what);
   abort();
#else
   (void) what;
#endif
}

/* How many of the three registers of an addition or subtraction are left */
static int registers_left(const Flag* f)
{
   return (f->a != GONE) + (f->b != GONE) + (f->d != GONE);
}

/* What is left of a flag's origin when the registers in "lost" change */
static Flag without(Flag f, uint32_t lost)
{
   switch (f.kind)
   {
      case K_ADD:
      case K_SUB:
         if (f.a != GONE && (lost >> f.a & 1))
            f.a = GONE;
         if (f.b < N_IMM && (lost >> f.b & 1))
            f.b = GONE;
         if (f.d != GONE && (lost >> f.d & 1))
            f.d = GONE;
         if (registers_left(&f) < 2)
            f.kind = K_DEAD;
         break;
      case K_VALUE:
      case K_BYTE:
      case K_MERGE:
      case K_BIT15:
      case K_BIT7:
         if (lost >> f.d & 1)
            f.kind = K_DEAD;
         break;
   }
   return f;
}

#define WANT_A 1
#define WANT_B 2
#define WANT_D 4

/* Host registers with a, b and d of an addition or subtraction. One that is
 * gone comes from the other two. Uses HT3 - HT5. */
static void operands(const Flag* f, int want, uint32_t* a, uint32_t* b, uint32_t* d)
{
   *a = f->a == GONE ? HT4 : HR(f->a);
   *d = f->d == GONE ? HT3 : HR(f->d);
   *b = f->b == GONE ? HT5 : f->b == N_IMM ? upper(f->imm, HT5) : HR(f->b);
   if ((want & WANT_A) && f->a == GONE)
   {
      if (f->kind == K_ADD)
         SUBU(HT4, *d, *b);
      else
         ADDU(HT4, *d, *b);
   }
   if ((want & WANT_B) && f->b == GONE)
   {
      if (f->kind == K_ADD)
         SUBU(HT5, *d, *a);
      else
         SUBU(HT5, *a, *d);
   }
   if ((want & WANT_D) && f->d == GONE)
   {
      if (f->kind == K_ADD)
         ADDU(HT3, *a, *b);
      else
         SUBU(HT3, *a, *b);
   }
}

/* A host register that has the sign flag in bit 31. Uses t, HT3 - HT5. */
static uint32_t sign_bit(uint32_t t)
{
   uint32_t a, b, d;
   const Flag* f = &now.sz;
   switch (f->kind)
   {
      case K_HOME:
         LW(t, OFS(vRecSZ), HGSU);
         return t;
      case K_CONST:
         return f->imm & 0x8000 ? (LUI(t, 0x8000), t) : HZERO;
      case K_VALUE:
         return HR(f->d);
      case K_BYTE:
         SLL(t, HR(f->d), 8);
         return t;
      case K_SUB:
         operands(f, WANT_D, &a, &b, &d);
         return d;
      case K_MERGE:
         SLL(t, HR(f->d), 8);
         OR(t, t, HR(f->d));
         return t;
   }
   bug("the sign flag is lost");
   return HZERO;
}

/* A host register that has the overflow flag in bit 31. Uses t, HT1 - HT5. */
static uint32_t overflow_bit(uint32_t t)
{
   uint32_t a, b, d;
   const Flag* f = &now.ov;
   switch (f->kind)
   {
      case K_HOME:
         LW(t, OFS(vRecOV), HGSU);
         return t;
      case K_CONST:
         return f->imm ? (LUI(t, 0x8000), t) : HZERO;
      case K_ADD:                   /* both operands' signs differ from the result's */
         operands(f, WANT_A | WANT_B | WANT_D, &a, &b, &d);
         XOR(HT1, a, d);
         XOR(HT2, b, d);
         AND(t, HT1, HT2);
         return t;
      case K_SUB:                   /* the operands' signs differ, and the result's from the first */
         operands(f, WANT_A | WANT_B | WANT_D, &a, &b, &d);
         XOR(HT1, a, b);
         XOR(HT2, a, d);
         AND(t, HT1, HT2);
         return t;
      case K_MERGE:
         LUI(HT1, 0xc0c0);
         AND(HT1, HT1, HR(f->d));
         SLTU(HT1, HZERO, HT1);
         SLL(t, HT1, 31);
         return t;
      case K_BIT7:
         SLL(t, HR(f->d), 8);
         return t;
   }
   bug("the overflow flag is lost");
   return HZERO;
}

/* A host register that is 0 or 0x10000, the carry flag. Uses t, HT3 - HT5. */
static uint32_t carry_value(uint32_t t)
{
   uint32_t a, b, d;
   const Flag* f = &now.c;
   switch (f->kind)
   {
      case K_HOME:
         return HCY;
      case K_CONST:
         return f->imm ? HONE : HZERO;
      case K_ADD:                   /* the result is less than an operand */
         operands(f, WANT_D, &a, &b, &d);
         SLTU(t, d, f->b != GONE ? b : a);
         break;
      case K_SUB:                   /* no borrow */
         operands(f, WANT_A | WANT_B, &a, &b, &d);
         SLTU(t, a, b);
         XORI(t, t, 1);
         break;
      case K_MERGE:
         LUI(t, 0xe0e0);
         AND(t, t, HR(f->d));
         SLTU(t, HZERO, t);
         break;
      case K_BIT15:
         SRL(t, HR(f->d), 31);
         break;
      default:
         bug("the carry flag is lost");
         return HZERO;
   }
   SLL(t, t, 16);
   return t;
}

/* The condition "this flag is set". Its operands may be in any register. */
static Cond flag_set(uint32_t cond)
{
   uint32_t a, b, d;
   const Flag* f;
   Cond c;
   c.op = B_LTZ;
   c.rt = HZERO;
   switch (cond >> 1)
   {
      case 0:                       /* less than: sign and overflow differ */
         f = &now.ov;
         if (f->kind == K_SUB && f->id == now.sz.id)
         {
            operands(f, WANT_A | WANT_B, &a, &b, &d);
            if (b == HZERO)
            {
               c.rs = (uint8_t) a;
               return c;
            }
            SLT(HC1, a, b);
            c.op = B_NE;
            c.rs = HC1;
            return c;
         }
         a = overflow_bit(HC2);
         b = sign_bit(HC1);
         if (a != HZERO)
         {
            XOR(HC1, a, b);
            b = HC1;
         }
         c.rs = (uint8_t) b;
         break;

      case 1:                       /* zero */
         f = &now.sz;
         c.op = B_EQ;
         switch (f->kind)
         {
            case K_HOME:
               LW(HC1, OFS(vRecSZ), HGSU);
               SLL(HC1, HC1, 1);
               c.rs = HC1;
               break;
            case K_CONST:
               c.rs = f->imm ? HONE : HZERO;
               break;
            case K_VALUE:
            case K_BYTE:
               c.rs = (uint8_t) HR(f->d);
               break;
            case K_SUB:
               operands(f, WANT_A | WANT_B, &a, &b, &d);
               c.rs = (uint8_t) a;
               c.rt = (uint8_t) b;
               break;
            case K_MERGE:
               LUI(HC1, 0xf0f0);
               AND(HC1, HC1, HR(f->d));
               c.op = B_NE;
               c.rs = HC1;
               break;
            default:
               bug("the zero flag is lost");
               c.rs = HZERO;
         }
         break;

      case 2:                       /* sign */
         c.rs = (uint8_t) sign_bit(HC1);
         break;

      case 3:                       /* carry */
         f = &now.c;
         c.op = B_NE;
         switch (f->kind)
         {
            case K_ADD:
               operands(f, WANT_D, &a, &b, &d);
               SLTU(HC1, d, f->b != GONE ? b : a);
               c.rs = HC1;
               break;
            case K_SUB:
               operands(f, WANT_A | WANT_B, &a, &b, &d);
               SLTU(HC1, a, b);
               c.op = B_EQ;
               c.rs = HC1;
               break;
            case K_MERGE:
               LUI(HC1, 0xe0e0);
               AND(HC1, HC1, HR(f->d));
               c.rs = HC1;
               break;
            case K_BIT15:
               c.op = B_LTZ;
               c.rs = (uint8_t) HR(f->d);
               break;
            default:
               c.rs = (uint8_t) carry_value(HC1);
         }
         break;

      default:                      /* overflow */
         c.rs = (uint8_t) overflow_bit(HC1);
         break;
   }
   return c;
}

/* Bring flags home:
 * sign and zero: GSU.vRecSZ, negative if the sign flag is set, and 0 without
 *    the sign bit if the zero flag is set (MERGE can set both);
 * carry: HCY; overflow: GSU.vRecOV, bit 31; last RAM address: GSU.vLastRamAdr */
static void send_home(uint32_t which)
{
   if ((which & F_SZ) && now.sz.kind != K_HOME)
   {
      uint32_t r;
      if (now.sz.kind == K_MERGE)
      {
         r = HR(now.sz.d);
         SLL(HT1, r, 8);
         OR(HT1, HT1, r);           /* the sign */
         SRL(HT1, HT1, 31);
         SLL(HT1, HT1, 31);
         LUI(HT2, 0xf0f0);
         AND(HT2, HT2, r);
         SLTIU(HT2, HT2, 1);        /* not zero */
         OR(HT1, HT1, HT2);
      }
      else
      {
         if (now.sz.kind == K_CONST)
            r = upper(now.sz.imm, HT1);
         else
            r = sign_bit(HT1);
         SRA(HT1, r, 1);
      }
      SW(HT1, OFS(vRecSZ), HGSU);
      now.sz.kind = K_HOME;
   }
   if ((which & F_C) && now.c.kind != K_HOME)
   {
      uint32_t r = carry_value(HCY);
      MOVE(HCY, r);
      now.c.kind = K_HOME;
   }
   if ((which & F_OV) && now.ov.kind != K_HOME)
   {
      uint32_t r = overflow_bit(HT1);
      SW(r, OFS(vRecOV), HGSU);
      now.ov.kind = K_HOME;
   }
   if ((which & F_LR) && now.lr != LR_HOME)
   {
      if (now.lr == LR_CONST)
         ORI(HT1, HZERO, now.lr_at);
      else if (now.lr == LR_DEAD)
         bug("the last RAM address is lost");
      else
         SRL(HT1, HR(now.lr), 16);
      SW(HT1, OFS(vLastRamAdr), HGSU);
      now.lr = LR_HOME;
   }
}

/* The registers in "lost" are about to change: brings home what depends on
 * them and is still needed */
static void save_flags(uint32_t lost, uint32_t needed)
{
   uint32_t which = 0;
   if ((needed & F_SZ) && now.sz.kind != K_DEAD && without(now.sz, lost).kind == K_DEAD)
      which |= F_SZ;
   if ((needed & F_C) && now.c.kind != K_DEAD && without(now.c, lost).kind == K_DEAD)
      which |= F_C;
   if ((needed & F_OV) && now.ov.kind != K_DEAD && without(now.ov, lost).kind == K_DEAD)
      which |= F_OV;
   if ((needed & F_LR) && now.lr < 15 && (lost >> now.lr & 1))
      which |= F_LR;
   send_home(which);
}

/* The registers in "lost" have changed */
static void forget(uint32_t lost)
{
   now.sz = without(now.sz, lost);
   now.c  = without(now.c, lost);
   now.ov = without(now.ov, lost);
   if (now.lr < 15 && (lost >> now.lr & 1))
      now.lr = LR_DEAD;
   now.even &= (uint16_t) ~lost;
   now.odd  &= (uint16_t) ~lost;
   if (lost >> 14 & 1)
      now.romsaved = 0;
}

/* ------------------------------------------------------------------ */
/* Blocks and the ways out of them */

typedef struct
{
   uint32_t  place, how;            /* the key, see place_of() and how_of() */
   uint32_t* entry;
   uint32_t* body;                  /* behind the checks at the entry */
   int32_t   r13;                   /* they make sure that R13 is this (-1: not checked) */
   uint16_t  even;                  /* ... and that these registers are even */
   uint16_t  next;                  /* in the same hash slot */
} Block;

enum
{
   L_LINK,           /* to another block */
   L_JUMP,           /* to the address in HC1 */
   L_SLOW,           /* the interpreter goes on */
   L_STOP,           /* the GSU stops */
   L_BUDGET          /* test builds: the block has more instructions than there are left to run */
};

/* A way out of the block being compiled */
typedef struct
{
   uint8_t    kind;
   uint8_t    live;                 /* the flags that matter there */
   uint8_t    is_loop;              /* L_JUMP: to R13. L_LINK: to the careful version of the block */
   uint8_t    reg;                  /* odd: the register with the address. back: the number of PLOTs */
   State      to;
   uint16_t   count;
   int32_t    r13;
   const Ins* odd;                  /* a memory access at an odd address comes first */
   uint32_t*  back;                 /* ... and then it goes back there, not to "to" */
   uint32_t*  from;                 /* the branch that leads here */
   Known      known;                /* what was known there */
} Leave;

/* A way out of compiled code, for fx_run_recompiled */
typedef struct
{
   uint32_t  place, how;            /* where to go */
   uint32_t* jump;                  /* L_LINK: this jump can go to the block directly */
   uint32_t* branch;                /* ... and so can this branch, if there is one */
   int32_t   r13;                   /* what is known there: may skip the block's checks */
   uint16_t  even;
   uint8_t   kind;
} Exit;

/* "how" of a key: the bank, plot options and depth, then the prefixes */
#define HOW_MODE(how)  ((how) & 3)
#define HOW_POR(how)   (((how) >> 2) & 0x1f)
#define HOW_BANK(how)  (((how) >> 7) & 0x7f)
#define HOW_CONTEXT    0x3fff
#define HOW_ROMSAVED   (1u << 25)
#define HOW_CAREFUL    (1u << 26)

/* What an address jumped to by register looks like in the table */
#define TAG_ROMSAVED   0x4000       /* in the upper half, with the context */

static struct
{
   uint32_t* code;                  /* the buffer, or NULL */
   uint32_t* first_block;
   uint32_t  (*enter)(const uint32_t* code, FxRegs_s* gsu);
   uint32_t* leave;                 /* back to where enter was called, with $2 as the result */
   uint32_t* dispatch;              /* to the address in HC1, with HT2 the tag's upper half */
   uint8_t   tried;
   uint8_t   dsp;                   /* the CPU has the DSP ASE, release 2 */
   uint8_t   counting;              /* blocks count their instructions: there is a limit */
   uint32_t  flushes;
   uint32_t  num_blocks, num_exits;
   uint32_t  how;                   /* the context being compiled */
   uint16_t  hash[HASH_SIZE];       /* block number + 1 */
   Block     blocks[MAX_BLOCKS];
   Exit      exits[MAX_EXITS];
   struct
   {
      uint32_t  tag;
      uint32_t* code;
   } jumps[JUMPS_SIZE];
} rec;

static Ins   ins[MAX_INS + 4];
static Leave leaves[MAX_LEAVES];
static int   num_leaves;

static uint32_t place_of(const State* st)
{
   return st->at | ((uint32_t) st->r15 << 16);
}

static uint32_t how_of(const State* st)
{
   return ((uint32_t) st->alt << 14) | ((uint32_t) st->b << 16) | ((uint32_t) st->s << 17) | ((uint32_t) st->d << 21);
}

static uint32_t hash_of(uint32_t place, uint32_t how)
{
   uint32_t h = (place & 0xffff) ^ (how * 0x9e3779b1u >> 16);
   return (h ^ (h >> 12)) & (HASH_SIZE - 1);
}

static Block* find_block(uint32_t place, uint32_t how)
{
   uint32_t i = rec.hash[hash_of(place, how)];
   while (i)
   {
      Block* b = &rec.blocks[i - 1];
      if (b->place == place && b->how == how)
         return b;
      i = b->next;
   }
   return NULL;
}

/* Where to enter a block: behind its checks, if what they check is known */
static uint32_t* way_in(const Block* b, int32_t r13, uint32_t even)
{
   if ((b->r13 < 0 || b->r13 == r13) && !(b->even & ~even))
      return b->body;
   return b->entry;
}

static Leave* new_leave(uint32_t kind, const State* to, uint32_t live, uint32_t count, int32_t r13)
{
   Leave* l = &leaves[num_leaves++];
   if (num_leaves > MAX_LEAVES)
      bug("too many ways out of a block");
   memset(l, 0, sizeof(*l));
   l->kind  = (uint8_t) kind;
   l->to    = *to;
   l->live  = (uint8_t) live;
   l->count = (uint16_t) count;
   l->r13   = r13;
   return l;
}

/* The code that leaves the block. "now" is what is known at this point. */
static void emit_leave(const Leave* l)
{
   uint32_t* start = cp;
   uint32_t  how;
   Exit*     x;

   if (l->kind == L_JUMP && l->is_loop)
      MOVE(HC1, HR(13));
   send_home(l->live);
   if (rec.counting && l->kind != L_BUDGET)
   {
      LW(HT1, OFS(vRecCount), HGSU);
      ADDIU(HT1, HT1, -(int32_t) l->count);
      SW(HT1, OFS(vRecCount), HGSU);
   }

   if (l->kind == L_JUMP)
   {
      LUI(HT2, (rec.how & HOW_CONTEXT) | (now.romsaved ? TAG_ROMSAVED : 0));
      emit_jump(jump_word(rec.dispatch), 0, 0);
      return;
   }

   how = (rec.how & HOW_CONTEXT) | how_of(&l->to);
   if (now.romsaved && (l->live & F_RB))
      how |= HOW_ROMSAVED;
   x = &rec.exits[rec.num_exits];
   x->place  = place_of(&l->to);
   x->how    = how;
   x->kind   = l->kind;
   x->r13    = l->r13;
   x->even   = now.even;
   x->jump   = NULL;
   x->branch = NULL;
   if (l->kind == L_LINK)
   {
      const Block* b = find_block(x->place, how);
      if (b)
      {
         uint32_t* to = way_in(b, l->r13, now.even);
         /* If there is nothing to do on the way, the branch goes there itself */
         if (cp == start && l->from && aim(l->from, to))
            return;
         emit_jump(jump_word(to), 0, 0);
         return;
      }
      if (cp == start)
         x->branch = l->from;
      x->jump = cp;
   }
   *cp++ = jump_word(rec.leave);
   ORI(2, HZERO, rec.num_exits);
   fill_from = cp;
   rec.num_exits++;
}

/* ------------------------------------------------------------------ */
/* Code for one instruction */

/* The host register of a source operand */
static uint32_t source(uint32_t s, uint32_t pc, uint32_t temp)
{
   return s == 15 ? upper(pc, temp) : HR(s);
}

/* The flags after an instruction, unless nobody needs them */
static Flag flag(const Ins* in, uint32_t which, uint32_t kind, uint32_t d)
{
   Flag f;
   f.kind = (uint8_t) (in->live & which ? kind : K_DEAD);
   f.a    = f.b = GONE;
   f.d    = (uint8_t) d;
   f.imm  = 0;
   f.id   = in->count;
   return f;
}

static Flag flag_const(const Ins* in, uint32_t which, uint32_t value)
{
   Flag f = flag(in, which, K_CONST, GONE);
   f.imm = (uint16_t) value;
   return f;
}

/* Reads the byte in the ROM buffer */
static void rom_byte(uint32_t to)
{
   if (now.romsaved)
      LBU(to, OFS(vRomBuffer), HGSU);
   else
   {
      SRL(to, HR(14), 16);
      if (rec.dsp)
         LBUX(to, to, HROM);
      else
      {
         ADDU(to, to, HROM);
         LBU(to, 0, to);
      }
   }
}

/* Multiplies HT1 by a small constant */
static void multiply(uint32_t to, uint32_t n)
{
   uint32_t low, high;
   if (n == 0)
   {
      MOVE(to, HZERO);
      return;
   }
   for (low = 0; !(n >> low & 1); low++)
      ;
   if (n == 1u << low)
   {
      if (low)
         SLL(to, HT1, low);
      else
         MOVE(to, HT1);
      return;
   }
   for (high = 31; !(n >> high & 1); high--)
      ;
   if (n == (1u << high) + (1u << low) || n == (2u << high) - (1u << low))
   {
      int sum = n == (1u << high) + (1u << low);
      SLL(HT2, HT1, sum ? high : high + 1);
      if (low)
         SLL(HT1, HT1, low);
      if (sum)
         ADDU(to, HT2, HT1);
      else
         SUBU(to, HT2, HT1);
      return;
   }
   ORI(HT2, HZERO, n);
   MUL(to, HT1, HT2);
}

/* Pixels that are in one byte of every plane, in two planes. HT1 is the
 * first two planes' address, HT3 has the pixels' bits, twice (in both bytes
 * of a halfword). Uses HT2, HT4. */
static void plot_two_planes(int32_t ofs, uint32_t planes)
{
   LHU(HT2, ofs, HT1);
   XOR(HT4, HT2, planes);
   AND(HT4, HT4, HT3);
   XOR(HT2, HT2, HT4);
   SH(HT2, ofs, HT1);
}

/* All planes. "low" has the first four and may be HT5. */
static void plot_planes(uint32_t mode, uint32_t low)
{
   plot_two_planes(0, low);
   if (mode == 0)
      return;
   SRL(HT5, low, 16);
   plot_two_planes(16, HT5);
   if (mode != 3)
      return;
   LW(HT5, OFS(vRecPlanes[1]), HGSU);
   plot_two_planes(32, HT5);
   SRL(HT5, HT5, 16);
   plot_two_planes(48, HT5);
}

/* HT1 = where the first two planes of the pixel at x (a host register), R2
 * are. Uses HT2. */
static void plot_address(uint32_t x)
{
   EXT(HT1, HR(2), 19, 5);
   SLL(HT1, HT1, 2);
   ADDU(HT1, HT1, HGSU);
   LW(HT1, OFS(apvScreen), HT1);
   EXT(HT2, x, 19, 5);
   SLL(HT2, HT2, 2);
   ADDU(HT2, HT2, HGSU);
   LW(HT2, OFS(x), HT2);
   ADDU(HT1, HT1, HT2);
   EXT(HT2, HR(2), 16, 3);
   SLL(HT2, HT2, 1);
   ADDU(HT1, HT1, HT2);
}

/* PLOT, several at once if n > 1 (they are next to each other) */
static void emit_plot(uint32_t n)
{
   uint32_t mode   = HOW_MODE(rec.how);
   uint32_t por    = HOW_POR(rec.how);
   uint32_t planes = HPL;
   uint32_t* skip  = NULL;
   uint32_t* wide  = NULL;
   Cond c;

   if ((por & 2) && mode != 3)      /* dither: every other pixel is the high nibble */
   {
      XOR(HT1, HR(1), HR(2));
      AND(HT1, HT1, HONE);
      LW(HT5, OFS(vRecPlanes[1]), HGSU);
      MOVZ(HT5, HPL, HT1);
      planes = HT5;
   }
   if (!(por & 1))                  /* color 0 is transparent */
   {
      c.op = B_EQ;
      c.rs = (uint8_t) planes;
      c.rt = HZERO;
      if (mode == 3 && (por & 0x10))
      {
         LW(HT1, OFS(vRecPlanes[1]), HGSU);
         OR(HT1, HT1, planes);
         c.rs = HT1;
      }
      skip = emit_branch(&c);
   }

   plot_address(HR(1));
   EXT(HT3, HR(1), 16, 3);
   if (n == 1)
   {
      ORI(HT2, HZERO, 0x8080);
      SRLV(HT3, HT2, HT3);
   }
   else
   {
      /* The pixels' bits in this byte and, if they do not all fit, the next */
      ORI(HT2, HZERO, ((0xff00u >> n) & 0xff) << 8);
      SRLV(HT3, HT2, HT3);
      ANDI(HT4, HT3, 0xff);
      c.op = B_NE;
      c.rs = HT4;
      c.rt = HZERO;
      SRL(HT2, HT3, 8);
      wide = emit_branch(&c);
      OR(HT3, HT3, HT2);
   }
   plot_planes(mode, planes);
   if (n > 1)
   {
      Leave* l = new_leave(L_LINK, &ins[0].before, 0, 0, -1);
      l->reg   = (uint8_t) n;       /* emit_tail finishes the two bytes */
      l->from  = wide;
      l->back  = cp;
      l->known = now;
      fill_from = cp;
   }
   if (skip)
      bind_here(skip);
   if (n == 1)
      ADDU(HR(1), HR(1), HONE);
   else
   {
      LUI(HT1, n);
      ADDU(HR(1), HR(1), HT1);
   }
}

/* The rest of a PLOT of n pixels that go into two bytes. HT1 is the first
 * one's address, HT2 the bits in that byte. */
static void emit_wide_plot(uint32_t n)
{
   uint32_t mode = HOW_MODE(rec.how);
   SLL(HT3, HT2, 8);
   OR(HT3, HT3, HT2);
   plot_planes(mode, HPL);
   LUI(HT2, 8);
   ADDU(HT2, HT2, HR(1));
   plot_address(HT2);
   EXT(HT3, HR(1), 16, 3);
   ORI(HT2, HZERO, ((0xff00u >> n) & 0xff) << 8);
   SRLV(HT3, HT2, HT3);
   ANDI(HT3, HT3, 0xff);
   SLL(HT2, HT3, 8);
   OR(HT3, HT3, HT2);
   plot_planes(mode, HPL);
}

/* Puts the color in "from" into the color register. Uses HT1 - HT3. */
static void emit_color(uint32_t from)
{
   uint32_t por = HOW_POR(rec.how);
   if (por & 4)
   {
      SRL(HT2, from, 4);
      INS(from, HT2, 0, 4);
   }
   if (por & 8)
   {
      LW(HT2, OFS(vColorReg), HGSU);
      INS(HT2, from, 0, 4);
      from = HT2;
   }
   SW(from, OFS(vColorReg), HGSU);
   ANDI(HT3, from, 15);
   SLL(HT3, HT3, 2);
   ADDU(HT3, HT3, HGSU);
   LW(HPL, OFS(vRecNibble), HT3);
   if (HOW_MODE(rec.how) == 3 || (por & 2))
   {
      SRL(HT3, from, 4);
      SLL(HT3, HT3, 2);
      ADDU(HT3, HT3, HGSU);
      LW(HT3, OFS(vRecNibble), HT3);
      SW(HT3, OFS(vRecPlanes[1]), HGSU);
   }
}

/* The base register and offset for a fixed RAM address */
static uint32_t fixed_address(uint32_t at, int32_t* ofs)
{
   if (at < 0x8000)
   {
      *ofs = (int32_t) at;
      return HRAM;
   }
   ADDU(HT1, HRAM, HONE);
   *ofs = (int32_t) at - 0x10000;
   return HT1;
}

/* Loads or stores the word at the address in HT1. If it is odd, the two
 * bytes are the other way round, and the address is that of the first. */
static void emit_word(const Ins* in, int odd)
{
   if (odd)
      XORI(HT1, HT1, 1);
   if (in->op == I_LDW)
   {
      if (rec.dsp && !odd)
         LHX(HR(in->d), HT1, HRAM);
      else
      {
         ADDU(HT1, HT1, HRAM);
         LHU(HR(in->d), 0, HT1);
         if (odd)
            WSBH(HR(in->d), HR(in->d));
      }
      SLL(HR(in->d), HR(in->d), 16);
   }
   else
   {
      uint32_t hs = source(in->s, in->pc, HT4);
      ADDU(HT1, HT1, HRAM);
      if (hs != HZERO)
      {
         SRL(HT2, hs, 16);
         hs = HT2;
      }
      if (odd && hs != HZERO)
         WSBH(HT2, HT2);
      SH(hs, 0, HT1);
   }
}

/* What a word access leaves behind */
static void finish_word(const Ins* in, uint32_t reg)
{
   if (in->op == I_LDW)
      forget(1u << in->d);
   if (in->op != I_SBK)
      now.lr = (uint8_t) (!(in->live & F_LR) ? LR_DEAD : in->op == I_LDW && in->d == reg ? LR_HOME : reg);
}

/* LDW, STW and SBK with the address in a register */
static void emit_word_access(const Ins* in, uint32_t reg)
{
   uint32_t bit = 1u << reg;
   Leave* l = NULL;

   if (in->op == I_LDW)
   {
      save_flags(1u << in->d, in->live & ~(uint32_t) in->def);
      if (in->d == reg && (in->live & F_LR))
      {
         /* The address is about to be lost */
         SRL(HT1, HR(reg), 16);
         SW(HT1, OFS(vLastRamAdr), HGSU);
      }
   }
   if (now.odd & bit)
   {
      SRL(HT1, HR(reg), 16);
      emit_word(in, 1);
      finish_word(in, reg);
      return;
   }
   if (!(now.even & bit))
   {
      Cond c;
      c.op = B_NE;
      c.rs = HT2;
      c.rt = HZERO;
      AND(HT2, HR(reg), HONE);
      SRL(HT1, HR(reg), 16);
      l = new_leave(L_LINK, &in->after, in->live, in->count, in->r13);
      l->odd   = in;
      l->reg   = (uint8_t) reg;
      l->known = now;
      l->from  = emit_branch(&c);
      if (!in->joined)
         now.even |= (uint16_t) bit;
   }
   else
      SRL(HT1, HR(reg), 16);
   emit_word(in, 0);
   if (l && in->joined)
   {
      l->back   = cp;
      fill_from = cp;
   }
   finish_word(in, reg);
}

/* The flags of hs + hn or hs - hn that are needed, right away. The result
 * is in HT2. Uses HT1, HT3. */
static void flags_now(const Ins* in, int subtract, uint32_t hs, uint32_t hn)
{
   if (in->live & F_C)
   {
      if (subtract)
      {
         SLTU(HT1, hs, hn);
         XORI(HT1, HT1, 1);
      }
      else
         SLTU(HT1, HT2, hn);
      SLL(HCY, HT1, 16);
   }
   if (in->live & F_OV)
   {
      XOR(HT1, hs, HT2);
      if (subtract)
         XOR(HT3, hs, hn);
      else
         XOR(HT3, hn, HT2);
      AND(HT1, HT1, HT3);
      SW(HT1, OFS(vRecOV), HGSU);
   }
}

/* Emits the instruction, and maybe the next one with it. Returns how many. */
static int emit_ins(const Ins* in)
{
   uint32_t hd   = HR(in->d);
   uint32_t regs = registers_written(in);
   uint32_t keep = in->live & ~(uint32_t) in->def;
   uint32_t hs, hn, hc;
   int      done = 1;

   switch (in->op)
   {
      case I_CACHE:
         ORI(HT1, HZERO, in->imm);
         SW(HT1, OFS(vCacheBaseReg), HGSU);
         ORI(HT1, HZERO, 1);
         SB(HT1, OFS(bCacheActive), HGSU);
         break;

      case I_CONST:
         save_flags(regs, keep);
         hs = upper(in->imm, hd);
         MOVE(hd, hs);
         forget(regs);
         if (in->imm & 1)
            now.odd |= (uint16_t) regs;
         else
            now.even |= (uint16_t) regs;
         break;

      case I_MOVE:
      case I_MOVES:
      {
         uint32_t even = now.even >> in->s & 1, odd = now.odd >> in->s & 1;
         save_flags(regs, keep);
         if (in->s != in->d)
         {
            hs = source(in->s, in->pc, hd);
            MOVE(hd, hs);
            forget(regs);
            if (even)
               now.even |= (uint16_t) regs;
            if (odd)
               now.odd |= (uint16_t) regs;
         }
         else if (in->d == 14)
            now.romsaved = 0;       /* the ROM buffer is filled again */
         if (in->op == I_MOVES)
         {
            now.sz = flag(in, F_SZ, K_VALUE, in->d);
            now.ov = flag(in, F_OV, K_BIT7, in->d);
         }
         break;
      }

      case I_INC:
      case I_DEC:
      {
         uint32_t even = now.even & regs, odd = now.odd & regs;
         save_flags(regs, keep);
         if (in->op == I_INC)
            ADDU(hd, hd, HONE);
         else
            SUBU(hd, hd, HONE);
         forget(regs);
         now.even |= (uint16_t) odd;
         now.odd  |= (uint16_t) even;
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         break;
      }

      case I_ADD:
      case I_SUB:
      {
         uint32_t kind = in->op == I_ADD ? K_ADD : K_SUB;
         uint32_t even = 0, odd = 0;
         Flag f = flag(in, F_C | F_OV, kind, in->d);
         if (in->s != 15)
         {
            uint32_t s_even = now.even >> in->s & 1, s_odd = now.odd >> in->s & 1;
            uint32_t n_even = in->n == N_IMM ? !(in->imm & 1) : now.even >> in->n & 1;
            uint32_t n_odd  = in->n == N_IMM ? in->imm & 1 : now.odd >> in->n & 1;
            even = (s_even & n_even) | (s_odd & n_odd) | (in->n == in->s);
            odd  = (s_even & n_odd) | (s_odd & n_even);
         }
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         hn = in->n == N_IMM ? upper(in->imm, HT5) : HR(in->n);
         if (in->op == I_SUB && in->n == in->s)
         {
            MOVE(hd, HZERO);
            forget(regs);
            now.sz = flag_const(in, F_SZ, 0);
            now.c  = flag_const(in, F_C, 1);
            now.ov = flag_const(in, F_OV, 0);
         }
         else
         {
            f.a = in->s != 15 && in->s != in->d ? in->s : GONE;
            f.b = in->n != in->d ? in->n : GONE;
            f.imm = in->imm;
            if (registers_left(&f) < 2 && (in->live & (F_C | F_OV)))
            {
               if (in->op == I_ADD)
                  ADDU(HT2, hs, hn);
               else
                  SUBU(HT2, hs, hn);
               flags_now(in, in->op == I_SUB, hs, hn);
               MOVE(hd, HT2);
               forget(regs);
               now.c  = flag(in, F_C, K_HOME, 0);
               now.ov = flag(in, F_OV, K_HOME, 0);
            }
            else
            {
               if (hn == HZERO)
                  MOVE(hd, hs);
               else if (in->op == I_ADD)
                  ADDU(hd, hs, hn);
               else
                  SUBU(hd, hs, hn);
               forget(regs);
               now.c = now.ov = f;
               if (!(in->live & F_C))
                  now.c.kind = K_DEAD;
               if (!(in->live & F_OV))
                  now.ov.kind = K_DEAD;
            }
            now.sz = flag(in, F_SZ, K_VALUE, in->d);
         }
         if (even)
            now.even |= (uint16_t) regs;
         else if (odd)
            now.odd |= (uint16_t) regs;
         break;
      }

      case I_CMP:
         if (in->n == in->s || (in->s == 15 && in->n == N_IMM))
         {
            now.sz = flag_const(in, F_SZ, 0);
            now.c  = flag_const(in, F_C, 1);
            now.ov = flag_const(in, F_OV, 0);
            break;
         }
         if (in->s == 15)
         {
            hs = upper(in->pc, HT4);
            hn = HR(in->n);
            SUBU(HT2, hs, hn);
            flags_now(in, 1, hs, hn);
            if (in->live & F_SZ)
            {
               SRA(HT1, HT2, 1);
               SW(HT1, OFS(vRecSZ), HGSU);
            }
            now.sz = flag(in, F_SZ, K_HOME, 0);
            now.c  = flag(in, F_C, K_HOME, 0);
            now.ov = flag(in, F_OV, K_HOME, 0);
            break;
         }
         now.sz = flag(in, F_SZ, K_SUB, GONE);
         now.sz.a   = in->s;
         now.sz.b   = in->n;
         now.sz.imm = in->imm;
         now.c = now.ov = now.sz;
         now.c.kind  = in->live & F_C ? K_SUB : K_DEAD;
         now.ov.kind = in->live & F_OV ? K_SUB : K_DEAD;
         break;

      case I_ADC:
      case I_SBC:
         save_flags(regs, keep);
         hc = carry_value(HT3);
         hs = source(in->s, in->pc, HT4);
         hn = in->n == N_IMM ? upper(in->imm, HT5) : HR(in->n);
         if (in->op == I_SBC)
         {
            /* s - n - 1 + carry */
            SUBU(HT3, HONE, hc);
            SUBU(HT1, hs, hn);
            SUBU(HT2, HT1, HT3);
            if (in->live & F_C)
            {
               SLTU(HT3, HT1, HT3);
               SLTU(HT1, hs, hn);
               OR(HT1, HT1, HT3);
               XORI(HT1, HT1, 1);
               SLL(HCY, HT1, 16);
            }
            if (in->live & F_OV)
            {
               XOR(HT1, hs, hn);
               XOR(HT3, hs, HT2);
               AND(HT1, HT1, HT3);
               SW(HT1, OFS(vRecOV), HGSU);
            }
            MOVE(hd, HT2);
         }
         else if (!(in->live & (F_C | F_OV)))
         {
            if (hn != HZERO)
            {
               ADDU(HT1, hs, hn);
               hs = HT1;
            }
            ADDU(hd, hs, hc);
         }
         else
         {
            ADDU(HT1, hs, hn);
            ADDU(HT2, HT1, hc);
            if (in->live & F_C)
            {
               SLTU(HT3, HT2, HT1);
               SLTU(HT1, HT1, hn);
               OR(HT1, HT1, HT3);
               SLL(HCY, HT1, 16);
            }
            if (in->live & F_OV)
            {
               XOR(HT1, hs, HT2);
               XOR(HT3, hn, HT2);
               AND(HT1, HT1, HT3);
               SW(HT1, OFS(vRecOV), HGSU);
            }
            MOVE(hd, HT2);
         }
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         now.c  = flag(in, F_C, K_HOME, 0);
         now.ov = flag(in, F_OV, K_HOME, 0);
         break;

      case I_AND:
      case I_BIC:
      case I_OR:
      case I_XOR:
      {
         uint32_t even = in->n == N_IMM && (in->op == I_AND ? !(in->imm & 1) : in->op == I_BIC && (in->imm & 1));
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         if (in->op == I_BIC)
         {
            if (in->n == N_IMM)
               hn = upper(~(uint32_t) in->imm, HT5);
            else
            {
               NOR(HT5, HR(in->n), HZERO);
               hn = HT5;
            }
            AND(hd, hs, hn);
         }
         else
         {
            hn = in->n == N_IMM ? upper(in->imm, HT5) : HR(in->n);
            if (in->op == I_AND)
               AND(hd, hs, hn);
            else if (in->op == I_OR)
               OR(hd, hs, hn);
            else
               XOR(hd, hs, hn);
         }
         forget(regs);
         if (even)
            now.even |= (uint16_t) regs;
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         break;
      }

      case I_NOT:
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         LUI(HT1, 0xffff);
         XOR(hd, hs, HT1);
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         break;

      case I_MULT:
      case I_UMULT:
         /* With both bytes at the top of a word, the upper half of the
          * product has the result where it belongs */
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         SLL(HT1, hs, 8);
         if (in->n == N_IMM)
         {
            uint32_t value = in->op == I_MULT ? (uint32_t) SEX8(in->imm) : USEX8(in->imm);
            if (in->op == I_MULT)
               SRA(HT1, HT1, 8);
            else
               SRL(HT1, HT1, 8);
            if (value < 0x8000)
               multiply(hd, value);
            else
            {
               ADDIU(HT2, HZERO, value);
               MUL(hd, HT1, HT2);
            }
         }
         else
         {
            hn = HT1;
            if (in->n != in->s)
            {
               SLL(HT2, HR(in->n), 8);
               hn = HT2;
            }
            if (in->op == I_MULT)
               MULT(HT1, hn);
            else
               MULTU(HT1, hn);
            MFHI(hd);
         }
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         break;

      case I_FMULT:
      {
         /* The upper word of the product of two upper halves is the product.
          * FMULT, ROL is how programs multiply by a fraction: one shift. */
         const Ins* next = in + 1;
         int rol = in->leave < 0 && next->op == I_ROL && next->s == in->d;
         if (rol)
         {
            regs |= 1u << next->d;
            keep  = next->live & ~(uint32_t) (in->def | next->def);
         }
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         MULT(hs, HR(6));
         if (rol)
         {
            MFHI(HT1);
            if (next->live & F_C)
            {
               SRL(HT2, HT1, 31);
               SLL(HCY, HT2, 16);
            }
            if (next->d != in->d)
            {
               SRL(HT2, HT1, 16);
               SLL(hd, HT2, 16);
            }
            SLL(HR(next->d), HT1, 1);
            INS(HR(next->d), HZERO, 0, 16);
            in   = next;
            done = 2;
         }
         else if (in->live & F_C)
         {
            MFHI(HT1);
            SLL(HT2, HT1, 1);
            AND(HCY, HT2, HONE);
            SRL(HT1, HT1, 16);
            SLL(hd, HT1, 16);
         }
         else
         {
            MFHI(hd);
            INS(hd, HZERO, 0, 16);
         }
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         now.c  = flag(in, F_C, K_HOME, 0);
         break;
      }

      case I_LMULT:
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         MULT(hs, HR(6));
         MFHI(HT1);
         if (in->d != 4)
            SLL(HR(4), HT1, 16);
         SRL(HT1, HT1, 16);
         SLL(hd, HT1, 16);
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         now.c  = flag(in, F_C, K_BIT15, 4);
         break;

      case I_LSR:
      case I_ASR:
      case I_DIV2:
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         if (in->live & F_C)
            AND(HCY, hs, HONE);
         if (in->op == I_DIV2)      /* -1 / 2 is 0 */
         {
            SRA(HT1, hs, 16);
            ADDIU(HT2, HT1, 1);
            SLTIU(HT2, HT2, 1);
            ADDU(HT1, HT1, HT2);
            SRA(HT1, HT1, 1);
            SLL(hd, HT1, 16);
         }
         else if (rec.dsp)
         {
            if (in->op == I_LSR)
               SHRLPH(hd, hs, 1);
            else
               SHRAPH(hd, hs, 1);
         }
         else
         {
            if (in->op == I_LSR)
               SRL(HT1, hs, 17);
            else
               SRA(HT1, hs, 17);
            SLL(hd, HT1, 16);
         }
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         now.c  = flag(in, F_C, K_HOME, 0);
         break;

      case I_ROL:
         save_flags(regs, keep);
         hc = carry_value(HT3);
         hs = source(in->s, in->pc, HT4);
         SLL(HT1, hs, 1);
         if (in->live & F_C)
            SRL(HT2, hs, 31);
         OR(hd, HT1, hc);
         if (in->live & F_C)
            SLL(HCY, HT2, 16);
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         now.c  = flag(in, F_C, K_HOME, 0);
         break;

      case I_ROR:
         save_flags(regs, keep);
         hc = carry_value(HT3);
         hs = source(in->s, in->pc, HT4);
         SLL(HT2, hc, 15);
         if (in->live & F_C)
            AND(HCY, hs, HONE);
         if (rec.dsp)
            SHRLPH(HT1, hs, 1);
         else
         {
            SRL(HT1, hs, 17);
            SLL(HT1, HT1, 16);
         }
         OR(hd, HT1, HT2);
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         now.c  = flag(in, F_C, K_HOME, 0);
         break;

      case I_SWAP:
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         WSBH(hd, hs);
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         break;

      case I_SEX:
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         SLL(HT1, hs, 8);
         SRA(hd, HT1, 8);
         forget(regs);
         now.sz = flag(in, F_SZ, K_VALUE, in->d);
         break;

      case I_LOB:
      case I_HIB:
         save_flags(regs, keep);
         hs = source(in->s, in->pc, HT4);
         if (in->op == I_LOB)
         {
            SLL(HT1, hs, 8);
            SRL(hd, HT1, 8);
         }
         else
         {
            SRL(HT1, hs, 24);
            SLL(hd, HT1, 16);
         }
         forget(regs);
         now.sz = flag(in, F_SZ, K_BYTE, in->d);
         break;

      case I_MERGE:
         save_flags(regs, keep);
         if (rec.dsp)
         {
            PRECRQPHW(HT1, HR(7), HR(8));
            PRECRQQBPH(hd, HT1, HZERO);
         }
         else
         {
            SRL(HT1, HR(8), 24);
            SRL(HT2, HR(7), 24);
            INS(HT1, HT2, 8, 8);
            SLL(hd, HT1, 16);
         }
         forget(regs);
         now.sz = flag(in, F_SZ, K_MERGE, in->d);
         now.c  = flag(in, F_C, K_MERGE, in->d);
         now.ov = flag(in, F_OV, K_MERGE, in->d);
         break;

      case I_LDW:
      case I_STW:
         emit_word_access(in, in->n);
         break;

      case I_LDB:
         save_flags(regs, keep);
         SRL(HT1, HR(in->n), 16);
         if (in->d == in->n && (in->live & F_LR))
            SW(HT1, OFS(vLastRamAdr), HGSU);
         if (rec.dsp)
            LBUX(HT1, HT1, HRAM);
         else
         {
            ADDU(HT1, HT1, HRAM);
            LBU(HT1, 0, HT1);
         }
         SLL(hd, HT1, 16);
         forget(regs);
         now.lr = (uint8_t) (!(in->live & F_LR) ? LR_DEAD : in->d == in->n ? LR_HOME : in->n);
         break;

      case I_STB:
         hs = source(in->s, in->pc, HT4);
         SRL(HT1, HR(in->n), 16);
         ADDU(HT1, HT1, HRAM);
         if (hs != HZERO)
         {
            SRL(HT2, hs, 16);
            hs = HT2;
         }
         SB(hs, 0, HT1);
         now.lr = (uint8_t) (in->live & F_LR ? in->n : LR_DEAD);
         break;

      case I_SBK:
         if (now.lr < 15)
         {
            emit_word_access(in, now.lr);
            break;
         }
         if (now.lr == LR_HOME)
         {
            hs = source(in->s, in->pc, HT4);
            LW(HT1, OFS(vLastRamAdr), HGSU);
            SRL(HT2, hs, 16);
            ANDI(HT1, HT1, 0xffff);
            ADDU(HT3, HT1, HRAM);
            SB(HT2, 0, HT3);
            XORI(HT1, HT1, 1);
            ADDU(HT3, HT1, HRAM);
            SRL(HT2, HT2, 8);
            SB(HT2, 0, HT3);
            break;
         }
         if (now.lr == LR_DEAD)
            bug("the last RAM address is lost");
         /* a fixed address */
         /* fall through */
      case I_LM:
      case I_SM:
      {
         uint32_t at = in->op == I_SBK ? now.lr_at : in->imm;
         uint32_t base;
         int32_t  ofs;
         save_flags(regs, keep);
         base = fixed_address(at & ~1u, &ofs);
         if (in->op == I_LM)
         {
            LHU(HT2, ofs, base);
            if (at & 1)
               WSBH(HT2, HT2);
            SLL(hd, HT2, 16);
            forget(regs);
         }
         else
         {
            hs = source(in->s, in->pc, HT4);
            if (hs != HZERO)
            {
               SRL(HT2, hs, 16);
               if (at & 1)
                  WSBH(HT2, HT2);
               hs = HT2;
            }
            SH(hs, ofs, base);
         }
         if (in->op != I_SBK)
         {
            now.lr    = in->live & F_LR ? LR_CONST : LR_DEAD;
            now.lr_at = in->imm;
         }
         break;
      }

      case I_GETB:
      case I_GETBS:
         save_flags(regs, keep);
         rom_byte(HT1);
         if (in->op == I_GETBS)
            SEB(HT1, HT1);
         SLL(hd, HT1, 16);
         forget(regs);
         break;

      case I_GETBH:
      case I_GETBL:
         save_flags(regs, keep);
         rom_byte(HT1);
         hs = source(in->s, in->pc, hd);
         MOVE(hd, hs);
         INS(hd, HT1, in->op == I_GETBH ? 24 : 16, 8);
         forget(regs);
         break;

      case I_GETC:
         rom_byte(HT1);
         emit_color(HT1);
         break;

      case I_COLOR:
         hs = source(in->s, in->pc, HT4);
         EXT(HT1, hs, 16, 8);
         emit_color(HT1);
         break;

      case I_PLOT:
         save_flags(regs, keep);
         if (!((HOW_POR(rec.how) & 2) && HOW_MODE(rec.how) != 3))
         {
            /* Several in a row with nothing between them */
            while (done < 8 && in->leave < 0 && in[1].op == I_PLOT && !in[1].joined)
            {
               in++;
               done++;
            }
            if (done > 1)
               save_flags(regs, in->live);
         }
         emit_plot((uint32_t) done);
         forget(regs);
         break;

      case I_RAMB:
         hs = source(in->s, in->pc, HT4);
         EXT(HT1, hs, 16, 2);
         SW(HT1, OFS(vRamBankReg), HGSU);
         SLL(HT1, HT1, 2);
         ADDU(HT1, HT1, HGSU);
         LW(HRAM, OFS(apvRamBank), HT1);
         SW(HRAM, OFS(pvRamBank), HGSU);
         break;

      case I_ROMB:
      {
         /* The interpreter handles a ROM bank that is in RAM */
         Leave* l;
         Cond c;
         c.op = B_EQ;
         c.rs = HT2;
         c.rt = HZERO;
         hs = source(in->s, in->pc, HT4);
         EXT(HT1, hs, 16, 7);
         SRL(HT2, HT1, 2);
         XORI(HT2, HT2, 0x1c);
         l = new_leave(L_SLOW, &in->before, in->live, in->count - 1u, in->r13);
         l->from  = emit_branch(&c);
         l->known = now;
         if ((in->live & F_RB) && !now.romsaved)
         {
            rom_byte(HT3);
            SB(HT3, OFS(vRomBuffer), HGSU);
            now.romsaved = 1;
         }
         SW(HT1, OFS(vRomBankReg), HGSU);
         SLL(HT1, HT1, 2);
         ADDU(HT1, HT1, HGSU);
         LW(HROM, OFS(apvRomBank), HT1);
         SW(HROM, OFS(pvRomBank), HGSU);
         break;
      }

      default:
         bug("no code for this instruction");
         break;
   }
   return done;
}

/* What is done out of the way, behind the block */
static void emit_tail(Leave* l)
{
   if (!l->from)
      return;
   now = l->known;
   if (l->odd)
   {
      bind_here(l->from);
      emit_word(l->odd, 1);
      if (l->back)
      {
         emit_jump(jump_word(l->back), 0, 0);
         return;
      }
      l->from = NULL;
      finish_word(l->odd, l->reg);
   }
   else if (l->back)
   {
      bind_here(l->from);
      emit_wide_plot(l->reg);
      emit_jump(jump_word(l->back), 0, 0);
      return;
   }
   else
      bind_here(l->from);
   emit_leave(l);
}

/* ------------------------------------------------------------------ */
/* Blocks */

static void flush_all(void)
{
   rec.num_blocks = 0;
   rec.num_exits  = 0;
   rec.flushes++;
   memset(rec.hash, 0, sizeof(rec.hash));
   memset(rec.jumps, 0xff, sizeof(rec.jumps));
   cp = rec.first_block;
}

/* Compiles the block that starts at st, in the context "how" */
static Block* compile(const State* start, uint32_t how)
{
   uint32_t  careful  = how & HOW_CAREFUL;
   int       n        = 0;          /* instructions */
   uint32_t  count    = 0;          /* ... with prefixes */
   State     st       = *start;
   int32_t   r13      = -1;
   int32_t   check13  = -1;
   int       r13_lost = 0;          /* R13 is not the one from the start any more */
   int       end      = -1;         /* the last way out */
   uint32_t  even     = 0;
   uint32_t  same     = 0x7fff;     /* registers that have not changed yet */
   uint32_t  live;
   uint32_t* code;
   Block*    block;
   int       i;

   if (rec.num_blocks == MAX_BLOCKS || rec.num_exits + MAX_LEAVES > MAX_EXITS
         || (rec.code + CODE_BYTES / 4) - cp < BLOCK_BYTES / 4)
      flush_all();

   prg        = GSU.apvRomBank[HOW_BANK(how)];
   rec.how    = how;
   num_leaves = 0;

   /* 1. Follow the program */
   while (end < 0)
   {
      Ins* in = &ins[n];
      Ins* x  = &ins[n + 1];

      if (n >= MAX_INS - 2 || count >= (rec.counting ? LIMIT_COUNT : MAX_COUNT)
            || (count && is_clean(&st) && st.r15 == (uint16_t) (st.at + 1)
                && (find_block(place_of(&st), how & HOW_CONTEXT) || !memcmp(&st, start, sizeof(st)))))
      {
         end = num_leaves;
         new_leave(L_LINK, &st, 0, count, r13);
         break;
      }

      decode(&st, in);
      FX_REC_TRACE(((uint32_t) st.alt << 8) | prg[st.at]);
      in->count = (uint16_t) ++count;
      in->r13   = r13;
      if (in->op == I_NONE)
      {
         st = in->after;
         continue;
      }

      if (in->op == I_BRANCH || in->op == I_LOOP || in->op == I_JUMP)
      {
         int known = 1;             /* whether it is known where it goes */
         if (in->op == I_LOOP)
         {
            if (r13 < 0 && !r13_lost && !careful)
               r13 = check13 = (int32_t) (GSU.avReg[13] & 0xffff);
            known        = r13 >= 0;
            in->taken    = in->after;
            in->taken.r15 = (uint16_t) r13;
            in->r13      = r13;
         }
         else if (in->op == I_JUMP)
            known = 0;

         /* The instruction in the delay slot. If it does the same with and
          * without the jump, it goes in front of the host's branch. */
         decode(&in->after, x);
         FX_REC_TRACE(((uint32_t) in->after.alt << 8) | prg[in->after.at]);
         x->count = (uint16_t) (count + 1);
         if (x->fixed && x->op != I_ROMB && (known || (is_clean(&x->after) && !(registers_written(x) & (1u << 13)))))
         {
            State to = x->after;
            Ins*  last = in;
            to.at  = in->taken.r15;
            to.r15 = (uint16_t) (to.at + 1);
            count++;
            if (x->op != I_NONE)
            {
               x->joined = 1;
               x->r13    = r13 = r13_after(x, r13);
               if (registers_written(x) & (1u << 13))
                  r13_lost = 1;
               last = x;
               n++;
            }
            if (in->op == I_JUMP)
            {
               end = num_leaves;
               new_leave(L_JUMP, &to, 0, count, -1);
            }
            else
            {
               last->leave = (int16_t) num_leaves;
               new_leave(known ? L_LINK : L_JUMP, &to, 0, count, r13)->is_loop = !known;
               st = x->after;
            }
            n++;
            continue;
         }
         if (known)
         {
            in->leave = (int16_t) num_leaves;
            new_leave(L_LINK, &in->taken, 0, count, r13);
            st = in->after;
            n++;
            continue;
         }
         /* Too odd for a jump by register */
         in->op    = I_SLOW;
         in->use   = F_ALL;
         in->def   = 0;
         in->leave = -1;
      }

      if (in->op == I_STOP || in->op == I_SLOW)
      {
         end = num_leaves;
         if (in->op == I_STOP)
            new_leave(L_STOP, &in->after, 0, count, -1);
         else
            new_leave(L_SLOW, &in->before, 0, count - 1, -1);
         n++;
         break;
      }

      r13 = in->r13 = r13_after(in, r13);
      if (registers_written(in) & (1u << 13))
         r13_lost = 1;
      st = in->after;
      n++;
   }

   ins[n].op = I_NONE;              /* emit_ins() looks at the next one */

   /* 2. Which flags are needed where? */
   for (i = 0; i < num_leaves; i++)
   {
      Leave* l = &leaves[i];
      if (l->kind == L_LINK)
         l->live = (uint8_t) look_ahead(&l->to, l->r13);
      else if (l->kind == L_JUMP)
         l->live = F_ALL;
   }
   live = leaves[end].live;
   for (i = n - 1; i >= 0; i--)
   {
      if (ins[i].leave >= 0)
         live |= leaves[ins[i].leave].live;
      ins[i].live = (uint8_t) live;
      live = (live & ~(uint32_t) ins[i].def) | ins[i].use;
   }
   if (leaves[end].kind == L_STOP || leaves[end].kind == L_SLOW)
      leaves[end].live = ins[n - 1].use;

   /* 3. Which registers can be relied on to be even? */
   if (!careful)
   {
      for (i = 0; i < n; i++)
      {
         if ((ins[i].op == I_LDW || ins[i].op == I_STW) && (same >> ins[i].n & 1) && !(GSU.avReg[ins[i].n] & 1))
            even |= 1u << ins[i].n;
         same &= ~registers_written(&ins[i]);
      }
   }

   /* 4. The code */
   while ((uintptr_t) cp & 15)
      NOP();
   code = fill_from = cp;
   block = &rec.blocks[rec.num_blocks];
   block->place = place_of(start);
   block->how   = how;
   block->entry = cp;
   block->r13   = check13;
   block->even  = (uint16_t) even;
   block->next  = rec.hash[hash_of(block->place, how)];
   rec.hash[hash_of(block->place, how)] = (uint16_t) ++rec.num_blocks;

   memset(&now, 0, sizeof(now));
   now.sz.kind = now.c.kind = now.ov.kind = K_HOME;
   now.lr      = LR_HOME;
   now.romsaved = (how & HOW_ROMSAVED) != 0;
   if (rec.counting)
   {
      Cond c;
      Leave* l = new_leave(L_BUDGET, start, F_ALL, 0, -1);
      LW(HC1, OFS(vRecCount), HGSU);
      ADDIU(HC1, HC1, -(int32_t) count);
      c.op = B_LTZ;
      c.rs = HC1;
      c.rt = HZERO;
      l->from  = emit_branch(&c);
      l->known = now;
   }
   if (check13 >= 0 || even)
   {
      State again = *start;
      Cond c;
      Leave* l;
      if (check13 >= 0)
      {
         c.op = B_NE;
         c.rs = HR(13);
         c.rt = (uint8_t) upper((uint32_t) check13, HT1);
         l = new_leave(L_LINK, &again, F_ALL, 0, -1);
         l->from    = emit_branch(&c);
         l->known   = now;
         l->is_loop = 1;            /* marks it as the way to the careful version */
      }
      if (even)
      {
         uint32_t from = 0;
         for (i = 0; i < 15; i++)
         {
            if (even >> i & 1)
            {
               if (from)
               {
                  OR(HT1, from, HR(i));
                  from = HT1;
               }
               else
                  from = HR(i);
            }
         }
         AND(HT1, from, HONE);
         c.op = B_NE;
         c.rs = HT1;
         c.rt = HZERO;
         l = new_leave(L_LINK, &again, F_ALL, 0, -1);
         l->from    = emit_branch(&c);
         l->known   = now;
         l->is_loop = 1;
      }
   }
   block->body = rec.counting ? block->entry : cp;
   fill_from = cp;
   now.even  = (uint16_t) even;

   for (i = 0; i < n; )
   {
      const Ins* in = &ins[i];
      const Ins* x  = i + 1 < n && in[1].joined ? in + 1 : NULL;
      if (in->op == I_STOP || in->op == I_SLOW)
         break;
      if (in->op == I_BRANCH || in->op == I_LOOP || in->op == I_JUMP)
      {
         const Ins* last = x ? x : in;
         Cond c;
         if (in->op == I_JUMP)
         {
            MOVE(HC1, HR(in->n));
            if (x)
               emit_ins(x);
            break;
         }
         if (in->op == I_LOOP)
         {
            save_flags(1u << 12, in->live & ~(uint32_t) in->def);
            SUBU(HR(12), HR(12), HONE);
            forget(1u << 12);
            now.sz = flag(in, F_SZ, K_VALUE, 12);
            c.op = B_NE;
            c.rs = HR(12);
            c.rt = HZERO;
         }
         else
         {
            c = flag_set(in->cond);
            if (!(in->cond & 1))
               c.op ^= 1;
         }
         if (!(in->live & F_SZ))
            now.sz.kind = K_DEAD;
         if (x)
         {
            /* What the branch compares must survive the delay slot */
            uint32_t w = (registers_written(x) << HR0) | ((2u << HT5) - (1u << HT1))
                         | (x->def & F_C ? 1u << HCY : 0);
            if (w >> c.rs & 1)
            {
               MOVE(HC1, c.rs);
               c.rs = HC1;
            }
            if (w >> c.rt & 1)
            {
               MOVE(HC2, c.rt);
               c.rt = HC2;
            }
            emit_ins(x);
         }
         leaves[last->leave].known = now;
         leaves[last->leave].from  = emit_branch(&c);
         i += x ? 2 : 1;
         continue;
      }
      i += emit_ins(in);
   }
   emit_leave(&leaves[end]);
   for (i = 0; i < num_leaves; i++)
   {
      if (i == end)
         continue;
      if (leaves[i].kind == L_LINK && leaves[i].is_loop)
      {
         /* A check failed: on to the version without checks */
         Exit* e = &rec.exits[rec.num_exits];
         bind_here(leaves[i].from);
         e->place  = block->place;
         e->how    = how | HOW_CAREFUL;
         e->kind   = L_LINK;
         e->r13    = -1;
         e->even   = 0;
         e->jump   = cp;
         e->branch = leaves[i].from;
         *cp++ = jump_word(rec.leave);
         ORI(2, HZERO, rec.num_exits);
         fill_from = cp;
         rec.num_exits++;
         continue;
      }
      emit_tail(&leaves[i]);
   }

   if ((uint32_t) (cp - code) > BLOCK_BYTES / 4)
      bug("a block is too big");
#ifdef FX_REC_DUMP                  /* for debugging: print the block */
   FX_REC_DUMP();
#endif
   __builtin___clear_cache((char*) code, (char*) cp);
   return block;
}

static Block* get_block(const State* st, uint32_t how)
{
   Block* b = find_block(place_of(st), how);
   return b ? b : compile(st, how);
}

/* ------------------------------------------------------------------ */
/* Running compiled code */

#define NO_BLOCK_YET 0xffff         /* what dispatch leaves with if it does not know the address */

static int has_dsp(void)
{
#if defined(FX_REC_DSP)
   return FX_REC_DSP;
#elif defined(__mips_dspr2)
   return 1;
#else
   int found = 0;
   FILE* f = fopen("/proc/cpuinfo", "r");
   if (f)
   {
      char line[256];
      while (fgets(line, sizeof(line), f))
         if (!strncmp(line, "ASEs", 4) && strstr(line, " dsp2"))
            found = 1;
      fclose(f);
   }
   return found;
#endif
}

/* The code every block shares */
static void make_glue(void)
{
   uint32_t* miss;
   Cond c;
   int i;

   cp = fill_from = rec.code;

   /* uint32_t enter(const uint32_t* code, FxRegs_s* gsu) */
   memcpy(&rec.enter, &cp, sizeof(cp));
   ADDIU(HSP, HSP, -48);
   for (i = 0; i < 8; i++)
      SW(16 + i, i * 4, HSP);
   SW(28, 32, HSP);
   SW(30, 36, HSP);
   SW(31, 40, HSP);
   MOVE(HGSU, 5);
   MOVE(2, 4);
   for (i = 0; i < 15; i++)
      LW(HR(i), OFS(avReg) + i * 4, HGSU);
   for (i = 0; i < 15; i++)
      SLL(HR(i), HR(i), 16);
   LW(HRAM, OFS(pvRamBank), HGSU);
   LW(HROM, OFS(pvRomBank), HGSU);
   LW(HCY, OFS(vCarry), HGSU);
   LW(HPL, OFS(vRecPlanes[0]), HGSU);
   SLL(HCY, HCY, 16);
   LUI(HONE, 1);
   EMIT_R(2, 0, 0, 0, 0x08);        /* jr $2 */
   NOP();

   rec.leave = cp;
   for (i = 0; i < 15; i++)
      SRL(HR(i), HR(i), 16);
   for (i = 0; i < 15; i++)
      SW(HR(i), OFS(avReg) + i * 4, HGSU);
   SRL(HCY, HCY, 16);
   SW(HCY, OFS(vCarry), HGSU);
   SW(HPL, OFS(vRecPlanes[0]), HGSU);
   for (i = 0; i < 8; i++)
      LW(16 + i, i * 4, HSP);
   LW(28, 32, HSP);
   LW(30, 36, HSP);
   LW(31, 40, HSP);
   EMIT_R(31, 0, 0, 0, 0x08);       /* jr $31 */
   ADDIU(HSP, HSP, 48);

   rec.dispatch = cp;
   {
      uint32_t table = (uint32_t) (uintptr_t) rec.jumps;
      SRL(HT1, HC1, 16);
      ANDI(HT3, HT1, JUMPS_SIZE - 1);
      SLL(HT3, HT3, 3);
      OR(HT1, HT1, HT2);
      LUI(HT4, table >> 16);
      ORI(HT4, HT4, table & 0xffff);
      ADDU(HT3, HT3, HT4);
      LW(HT5, 0, HT3);
      LW(HT4, 4, HT3);
      c.op = B_NE;
      c.rs = HT5;
      c.rt = HT1;
      fill_from = cp;
      miss = emit_branch(&c);
      EMIT_R(HT4, 0, 0, 0, 0x08);   /* jr */
      NOP();
      bind_here(miss);
      SW(HT1, OFS(vRecTag), HGSU);
      *cp++ = jump_word(rec.leave);
      ORI(2, HZERO, NO_BLOCK_YET);
   }

   while ((uintptr_t) cp & 31)
      NOP();
   fill_from = rec.first_block = cp;
   __builtin___clear_cache((char*) rec.code, (char*) cp);
}

int fx_recompiler_ready(void)
{
   if (!rec.tried)
   {
      void* p;
      rec.tried = 1;
      p = mmap(NULL, CODE_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      /* Jumps cannot leave their 256 MB */
      if (p != MAP_FAILED && ((uintptr_t) p >> 28) != (((uintptr_t) p + CODE_BYTES - 1) >> 28))
      {
         munmap(p, CODE_BYTES);
         p = MAP_FAILED;
      }
      if (p != MAP_FAILED)
      {
         rec.code = (uint32_t*) p;
         rec.dsp  = (uint8_t) has_dsp();
         make_glue();
         flush_all();
      }
   }
   return rec.code != NULL;
}

void fx_recompiler_flush(void)
{
   if (rec.code)
      flush_all();
}

/* The GSU's state, from compiled code's form to the interpreter's */
static void state_to_gsu(uint32_t place, uint32_t how)
{
   uint32_t sz = GSU.vRecSZ;
   GSU.vSign     = sz >> 16 & 0x8000;
   GSU.vZero     = sz << 1 != 0;
   GSU.vOverflow = GSU.vRecOV >> 31 << 16;
   R15           = place >> 16;
   GSU.vPipe     = GSU.pvPrgBank[place & 0xffff];
   SFR &= ~(uint32_t) (FLG_ALT1 | FLG_ALT2 | FLG_B);
   if (how & (1u << 14))
      SF(ALT1);
   if (how & (1u << 15))
      SF(ALT2);
   if (how & (1u << 16))
      SF(B);
   GSU.pvSreg = &GSU.avReg[how >> 17 & 15];
   GSU.pvDreg = &GSU.avReg[how >> 21 & 15];
   if (!(how & HOW_ROMSAVED))
      GSU.vRomBuffer = ROM(R14);
}

/* ... and back. The GSU has to be between two instructions, not behind a jump. */
static uint32_t state_from_gsu(State* st)
{
   uint32_t mode = GSU.vMode & 3;
   uint32_t how;
   GSU.vRecSZ = (GSU.vSign & 0x8000) << 16;
   if (USEX16(GSU.vZero) != 0)
      GSU.vRecSZ |= 0x40000000;
   GSU.vRecOV = GSU.vOverflow >= 0x8000 || GSU.vOverflow < -0x8000 ? 0x80000000 : 0;
   GSU.vCarry &= 1;
   GSU.vRecPlanes[0] = GSU.vRecNibble[COLR & 15];
   GSU.vRecPlanes[1] = GSU.vRecNibble[COLR >> 4 & 15];
   st->at  = (uint16_t) (R15 - 1);
   st->r15 = (uint16_t) R15;
   st->alt = (uint8_t) ((TF(ALT1) ? 1 : 0) | (TF(ALT2) ? 2 : 0));
   st->b   = TF(B) ? 1 : 0;
   st->s   = (uint8_t) (GSU.pvSreg - GSU.avReg);
   st->d   = (uint8_t) (GSU.pvDreg - GSU.avReg);
   how = PBR << 7 | (POR & 0x1f) << 2 | (mode == 2 ? 1 : mode) | how_of(st);
   if (GSU.vRomBuffer != ROM(R14))
      how |= HOW_ROMSAVED;
   return how;
}

/* Lets the interpreter run "steps" instructions, and on until compiled code
 * can take over. False if the GSU is done before that. */
static int interpret(uint32_t steps)
{
   for (;; steps = 0)
   {
      uint32_t n = steps ? steps : 1;
      if (PBR >= 0x60 || (ROMBR & ~3u) == 0x70)
         n = 256;                   /* code or data in RAM: may take a while */
      else if (steps == 0 && GSU.vPipe == PRGBANK(R15 - 1))
         return 1;
      if (rec.counting)
      {
         if (GSU.vRecCount <= 0)
         {
            GSU.vCounter = ~(uint32_t) 0;
            return 0;
         }
         if (n > (uint32_t) GSU.vRecCount)
            n = (uint32_t) GSU.vRecCount;
         GSU.vRecCount -= (int32_t) n;
      }
      fx_interpret(n);
      if (!TF(G))
         return 0;
   }
}

/* How many instructions it is to the next jump or branch and the one behind
 * it. A wrong number does no harm, only that a block begins at another place:
 * this doesn't look at what registers are written. */
static uint32_t steps_to_jump(void)
{
   uint32_t at = R15 - 1;
   uint32_t n;

   for (n = 0; n < LIMIT_COUNT; n++)
   {
      uint32_t op = GSU.pvPrgBank[at & 0xffff];
      if (op == 0x00)
         break;
      if ((op >= 0x05 && op <= 0x0f) || op == 0x3c || (op >= 0x98 && op <= 0x9d) || op == 0xaf || op == 0xff)
         return n + 2;
      at += op >= 0xf0 ? 3 : (op & 0xf0) == 0xa0 ? 2 : 1;
   }
   return n;
}

uint32_t fx_run_recompiled(uint32_t nInstructions)
{
#ifdef FX_REC_COUNT
   const uint8_t counting = 1;
#else
   const uint8_t counting = nInstructions != ~(uint32_t) 0;
#endif
   const uint32_t* code;
   uint32_t how, i;
   static State st HOT; /* on the stack, the compiler would check that each time */

   if (!TF(G))
      return fx_interpret(nInstructions);
   if (rec.counting != counting)
   {
      flush_all();
      rec.counting = counting;
   }

   for (i = 0; i < 16; i++)
      GSU.vRecNibble[i] = (i & 1 ? 0xff : 0) | (i & 2 ? 0xff00 : 0) | (i & 4 ? 0xff0000 : 0) | (i & 8 ? 0xff000000 : 0);
   GSU.vRecCount = (int32_t) nInstructions;
#ifdef FX_REC_COUNT
   i = 0;                           /* blocks from everywhere */
#else
   i = counting ? steps_to_jump() : 0;
#endif
   if (!interpret(i))
      return nInstructions - GSU.vInstCount;
   how  = state_from_gsu(&st);
   code = get_block(&st, how)->entry;

   for (;;)
   {
      const Exit* x;
      uint32_t n = rec.enter(code, &GSU);

      if (n == NO_BLOCK_YET)
      {
         uint32_t tag = GSU.vRecTag;
         memset(&st, 0, sizeof(st));
         st.at  = (uint16_t) tag;
         st.r15 = (uint16_t) (tag + 1);
         how    = tag >> 16 & HOW_CONTEXT;
         if (tag >> 16 & TAG_ROMSAVED)
            how |= HOW_ROMSAVED;
         R15  = st.r15;
         code = get_block(&st, how)->entry;
         rec.jumps[tag & (JUMPS_SIZE - 1)].tag  = tag;
         rec.jumps[tag & (JUMPS_SIZE - 1)].code = (uint32_t*) code;
         continue;
      }

      x = &rec.exits[n];
      switch (x->kind)
      {
         case L_LINK:
         {
            uint32_t flushes = rec.flushes;
            const Block* b;
            st.at  = (uint16_t) x->place;
            st.r15 = (uint16_t) (x->place >> 16);
            st.alt = x->how >> 14 & 3;
            st.b   = x->how >> 16 & 1;
            st.s   = x->how >> 17 & 15;
            st.d   = x->how >> 21 & 15;
            b = get_block(&st, x->how);
            if (rec.flushes == flushes)
            {
               uint32_t* to = way_in(b, x->r13, x->even);
               *x->jump = jump_word(to);
               __builtin___clear_cache((char*) x->jump, (char*) (x->jump + 1));
               if (!rec.counting && x->branch && aim(x->branch, to))
                  __builtin___clear_cache((char*) x->branch, (char*) (x->branch + 1));
            }
            code = b->entry;
            break;
         }

         case L_STOP:
            state_to_gsu(x->place, 0);
            SFR &= ~(uint32_t) FLG_G;
            if (!(CFGR & 0x80))
               SF(IRQ);
            GSU.vPipe      = 1;
            GSU.vInstCount = 0;
            GSU.vCounter   = 0;
            POR            = 0;
            return nInstructions;

         case L_SLOW:
            state_to_gsu(x->place, x->how);
            if (!interpret(1))
               return nInstructions - GSU.vInstCount;
            how  = state_from_gsu(&st);
            code = get_block(&st, how)->entry;
            break;

         default:                   /* L_BUDGET */
            state_to_gsu(x->place, x->how);
            fx_interpret((uint32_t) GSU.vRecCount);
            return nInstructions - GSU.vInstCount;
      }
   }
}

#endif /* FX_RECOMPILER */
