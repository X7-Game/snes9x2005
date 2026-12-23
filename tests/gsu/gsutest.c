/*
 * gsutest: runs two builds of the GSU (Super FX) emulation side by side on
 * random programs and compares everything they leave behind.
 *
 *    gsutest NEW.so REF.so [options]
 *
 * NEW.so and REF.so are shared objects that export the GSU emulation's
 * entry points (FxReset, FxEmulate, FxFlushCache, fx_dirtySCBR,
 * fx_updateRamBank) and its state (GSU). They can be the small libraries
 * run.sh builds from source/ and from tests/gsu/ref/, or two whole builds
 * of the libretro core.
 *
 * Options:
 *    --seed N        the random seed (default 1)
 *    --cases N       how many cases to run (default 20000)
 *    --programs N    how many cases in a hundred run programs that look like
 *                    a game's (loops, branches, plotting, ...) instead of
 *                    random bytes (default 40)
 *    --compiled      NEW.so is a build of the recompiler. Its registers have
 *                    nothing above bit 15 and its flags another form, so
 *                    only what a program can see is compared.
 *    --unlimited     run NEW.so without an instruction limit, as games do.
 *                    Only programs that stop by themselves are compared.
 *    --pieces        run each program in pieces of random length until it
 *                    stops, as Winter Gold does. In between, only the flags
 *                    and buffers that something still reads have to be right,
 *                    so what differs in them is made the same.
 *    --same-layout   REF.so has the same GSU structure as NEW.so (two
 *                    builds of the same source), not the reference's
 *    --all-opcodes   fail unless every entry of the opcode table ran (or,
 *                    with --compiled, was compiled). NEW.so has to be a test
 *                    build that counts them, see trace.h.
 *    --find          run the case that fails again to find the first
 *                    instruction after which there is a difference (not
 *                    with --unlimited or --pieces)
 *    --dump          print the programs of the case that fails
 *    --quiet         print only the summary line
 *
 * A case resets both emulations, gives them the same registers, ROM and
 * RAM, and then makes a series of FxEmulate calls, changing registers
 * between the calls the way a game's 65c816 side could. After every call
 * the return value, the register space, all of the RAM (and the unused
 * memory around it) and the internal state are compared.
 *
 * The cases build on each other (the ROM and RAM carry over), so a failure
 * is looked at again by running the same seed again.
 *
 * Exit status: 0 if every case matched, 1 on the first difference, 2 on a
 * usage or loading error.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gsusnap.h"

/* The same as FxInit_s in fxemu.h */
typedef struct
{
   uint8_t*  pvRegisters;
   uint32_t  nRamBanks;
   uint8_t*  pvRam;
   uint32_t  nRomBanks;
   uint8_t*  pvRom;
} FxInit;

/* The register space, as in fxinst.h */
#define REG_SFR   0x030
#define REG_PBR   0x034
#define REG_ROMBR 0x036
#define REG_CFGR  0x037
#define REG_SCBR  0x038
#define REG_CLSR  0x039
#define REG_SCMR  0x03a
#define REG_RAMBR 0x03c
#define REG_CBR   0x03e
#define SFR_G     0x20
#define SFR_FLAGS 0x1e      /* overflow, sign, carry, zero */

/* The memory block each emulation works in. The ROM table of the GSU
 * reaches 2 MB + 64 KB * 2 * ROM_BANKS into the ROM; the screen pointers
 * can reach 64 KB past the end of the RAM, so the RAM has unused memory on
 * both sides, which is compared as well. */
#define ROM_BANKS 8
#define RAM_BANKS 2
#define ROM_SIZE  (0x200000 + ROM_BANKS * 2 * 0x10000)
#define RAM_SIZE  (RAM_BANKS * 0x10000)
#define GUARD     0x40000
#define REG_SIZE  0x300
#define ROM_AT    GUARD
#define RAM_AT    (ROM_AT + ROM_SIZE + GUARD)
#define REG_AT    (RAM_AT + RAM_SIZE + GUARD)
#define BLOCK_SIZE (REG_AT + REG_SIZE + GUARD)
/* RAM, with the unused memory around it and the registers after it */
#define CMP_AT    (RAM_AT - GUARD)
#define CMP_SIZE  (BLOCK_SIZE - CMP_AT)

typedef struct
{
   const char* path;
   void     (*reset)(FxInit*);
   int32_t  (*emulate)(uint32_t);
   void     (*flush_cache)(void);
   void     (*dirty_scbr)(void);
   void     (*update_ram_bank)(uint8_t);
   void*    gsu;
   void     (*snap)(const void*, const uint8_t*, GsuSnap*);
   uint8_t* block;
   const unsigned long long* hits;  /* per opcode table entry, or NULL */
   const unsigned long long* compiled; /* the same: how often it was compiled */
} Side;

static Side side[2];
static int compiled, unlimited, pieces, find, dump;
static uint32_t programs = 40;

/* xorshift64* */
static uint64_t rng_state;

static uint64_t rnd64(void)
{
   uint64_t x = rng_state;
   x ^= x >> 12;
   x ^= x << 25;
   x ^= x >> 27;
   rng_state = x;
   return x * 0x2545F4914F6CDD1DULL;
}

static uint32_t rnd(uint32_t n) /* 0 .. n-1 */
{
   return (uint32_t) ((rnd64() >> 32) % n);
}

static int chance(uint32_t percent)
{
   return rnd(100) < percent;
}

static void seed_rng(uint64_t seed, uint64_t n)
{
   int i;
   rng_state = (seed + 1) * 0x9E3779B97F4A7C15ULL ^ (n + 1) * 0xD1B54A32D192ED03ULL;
   if (!rng_state)
      rng_state = 1;
   for (i = 0; i < 8; i++)
      rnd64();
}

static void fill_random(uint8_t* p, size_t n)
{
   size_t i;
   for (i = 0; i + 8 <= n; i += 8)
   {
      uint64_t v = rnd64();
      memcpy(p + i, &v, 8);
   }
   for (; i < n; i++)
      p[i] = (uint8_t) rnd64();
}

/* Random bytes that look more like GSU code than plain noise does: more
 * ALT, TO, WITH and FROM prefixes, and fewer STOPs, so that runs get long
 * and the rarer forms of each instruction are reached. */
static void fill_code(uint8_t* p, size_t n, uint32_t stop_percent)
{
   size_t i = 0;
   while (i < n)
   {
      uint32_t r = rnd(100);
      uint8_t op;
      if (r < 18)
         p[i++] = (uint8_t) (0x3d + rnd(3));            /* alt1, alt2, alt3 */
      else if (r < 28)
         p[i++] = (uint8_t) (0x10 + rnd(0x20));         /* to, with */
      else if (r < 33)
         p[i++] = (uint8_t) (0xb0 + rnd(0x10));         /* from */
      if (i >= n)
         break;
      op = (uint8_t) rnd(256);
      if (op == 0 && !chance(stop_percent))
         op = (uint8_t) (1 + rnd(255));
      p[i++] = op;
   }
}

static void put16(uint8_t* p, uint32_t v)
{
   p[0] = (uint8_t) v;
   p[1] = (uint8_t) (v >> 8);
}

/* ------------------------------------------------------------------ */
/* Programs that look like a game's */

#define MAX_PROGRAMS 4
#define PROGRAM_SIZE 0x400

typedef struct
{
   uint8_t  bank;
   uint16_t at;                     /* where it starts in the bank */
   uint32_t n;                      /* bytes so far */
   uint8_t  code[PROGRAM_SIZE + 64];
} Program;

static Program program[MAX_PROGRAMS];
static int num_programs;

static void put(Program* p, uint32_t b)
{
   if (p->n < PROGRAM_SIZE + 32)
      p->code[p->n++] = (uint8_t) b;
}

static uint32_t here(const Program* p)
{
   return (p->at + p->n) & 0xffff;
}

/* A register for a result: seldom one that a loop needs, or R15 */
static uint32_t any_reg(void)
{
   uint32_t r = rnd(16);
   if (r >= 11 && r != 14 && !chance(4))
      r = rnd(11);
   return r;
}

/* Prefixes: which registers the next instruction reads and writes */
static void put_prefix(Program* p)
{
   uint32_t r = rnd(100);
   if (r < 30)
      put(p, 0x20 + any_reg());                       /* with */
   else if (r < 75)
   {
      if (chance(60))
         put(p, 0xb0 + rnd(16));                      /* from */
      if (chance(60))
         put(p, 0x10 + any_reg());                    /* to */
   }
}

static void put_alt(Program* p, uint32_t percent)
{
   if (chance(percent))
      put(p, 0x3d + rnd(3));
}

/* One instruction without more bytes: it can go behind a branch */
static void put_short(Program* p)
{
   static const uint8_t ops[] =
   {
      0x03, 0x04, 0x4d, 0x4f, 0x95, 0x96, 0x97, 0x9e, 0xc0, 0x70, 0x9f, 0x4e, 0xef, 0xdf, 0x90, 0x01
   };
   uint32_t r = rnd(100);
   if (r < 12)
      put(p, 0xd0 + any_reg() % 15);                  /* inc */
   else if (r < 24)
      put(p, 0xe0 + any_reg() % 15);                  /* dec */
   else if (r < 34)
      put(p, 0x4c);                                   /* plot */
   else if (r < 46)
      put(p, 0x50 + rnd(0x20));                       /* add, sub, ... */
   else if (r < 54)
      put(p, 0x71 + rnd(0x1f));                       /* and, mult, ... */
   else if (r < 58)
      put(p, 0xc1 + rnd(15));                         /* or, xor */
   else if (r < 66)
      put(p, (chance(50) ? 0x30 : 0x40) + rnd(12));   /* stw, ldw */
   else if (r < 74)
      put(p, chance(50) ? 0x20 + rnd(16) : 0xb0 + rnd(16)); /* with, from */
   else if (r < 78)
      put(p, 0x3d + rnd(3));                          /* alt1 - alt3 */
   else
      put(p, ops[rnd(sizeof(ops))]);
}

static void put_items(Program* p, uint32_t n, int depth);

/* Something a program does: a few instructions */
static void put_item(Program* p, int depth)
{
   uint32_t r = rnd(100), k, i, at;

   if (r < 4)                       /* multiply by a fraction */
   {
      k = any_reg();
      if (chance(70))
         put(p, 0x10 + k);                            /* to */
      else
         k = 0;
      put(p, 0x9f);                                   /* fmult */
      if (chance(50))
         put(p, 0x20 + k);                            /* with */
      else
      {
         put(p, 0xb0 + k);                            /* from */
         if (chance(50))
            put(p, 0x10 + any_reg());                 /* to */
      }
      put(p, 0x04);                                   /* rol */
   }
   else if (r < 34)                 /* arithmetic */
   {
      put_prefix(p);
      put_alt(p, 30);
      put_short(p);
   }
   else if (r < 40)                 /* a constant */
   {
      k = any_reg();
      if (k == 15 || k == 13)
         k = 0;
      put(p, 0xf0 + k);
      put(p, rnd(256));
      put(p, rnd(256));
   }
   else if (r < 44)
   {
      k = any_reg();
      put(p, 0xa0 + (k == 15 ? 0 : k));
      put(p, rnd(256));
   }
   else if (r < 52)                 /* memory, with the pointer moving on */
   {
      k = rnd(12);
      if (chance(50))
         put(p, 0x10 + any_reg());
      put_alt(p, 25);
      put(p, (chance(50) ? 0x30 : 0x40) + k);
      for (i = rnd(3); i; i--)
         put(p, 0xd0 + k);
      if (chance(20))
         put(p, 0x90);                                /* sbk */
   }
   else if (r < 58)                 /* lms, sms, lm, sm */
   {
      k = any_reg();
      put(p, 0x3d + rnd(3));
      i = chance(50) ? 0xa0 : 0xf0;
      put(p, i + (k == 15 && p->code[p->n - 1] != 0x3e ? 0 : k));
      put(p, rnd(256));
      if (i == 0xf0)
         put(p, rnd(256));
   }
   else if (r < 66)                 /* read the ROM */
   {
      if (chance(70))
      {
         put(p, 0x2e);                                /* with r14 */
         put(p, 0x50 + rnd(12));
      }
      else if (chance(50))
         put(p, 0xde);                                /* inc r14 */
      if (chance(12))
      {
         put(p, 0xb0 + rnd(16));
         put(p, 0x3f);
         put(p, 0xdf);                                /* romb */
      }
      if (chance(40))
         put(p, 0xdf);                                /* getc */
      else
      {
         put_prefix(p);
         put_alt(p, 40);
         put(p, 0xef);
      }
   }
   else if (r < 78)                 /* draw */
   {
      if (chance(30))
      {
         put(p, 0xb0 + rnd(16));
         put(p, 0x4e);                                /* color */
      }
      for (i = 1 + (chance(50) ? rnd(12) : 0); i; i--)
         put(p, 0x4c);
      if (chance(30))
         put(p, chance(50) ? 0xd2 : 0xe2);            /* inc r2, dec r2 */
      if (chance(8))
      {
         put(p, 0x3d);
         put(p, 0x4c);                                /* rpix */
      }
      if (chance(6))
      {
         put(p, 0xb0 + rnd(16));
         put(p, 0x3d);
         put(p, 0x4e);                                /* cmode */
      }
      if (chance(4))
      {
         put(p, 0xb0 + rnd(16));
         put(p, 0x3e);
         put(p, 0xdf);                                /* ramb */
      }
   }
   else if (r < 90)                 /* compare and skip something */
   {
      if (chance(70))
      {
         put(p, 0xb0 + rnd(16));
         put(p, chance(50) ? 0x3f : 0x3e);
         put(p, 0x60 + rnd(16));
      }
      put(p, 0x05 + rnd(11));
      at = p->n;
      put(p, 0);
      put_short(p);                                   /* always runs */
      put_items(p, 1 + rnd(3), depth + 1);
      if (p->n - at - 1 < 128)
         p->code[at] = (uint8_t) (p->n - at - 1);
   }
   else if (depth < 2)              /* a loop */
   {
      if (chance(60))
      {
         put(p, 0xfc);                                /* iwt r12 */
         put(p, 1 + rnd(12));
         put(p, 0);
         if (chance(50))
            put(p, 0x02);                             /* cache */
         if (chance(50))
         {
            put(p, 0x2f);
            put(p, 0x1d);                             /* move r13,r15 */
         }
         else
         {
            put(p, 0xfd);                             /* iwt r13 */
            k = here(p) + 2;
            put(p, k & 0xff);
            put(p, k >> 8);
         }
         put_items(p, 1 + rnd(5), depth + 1);
         put(p, 0x3c);
         put_short(p);
      }
      else
      {
         k = 9 + rnd(3);
         put(p, 0xa0 + k);
         put(p, 1 + rnd(10));
         at = p->n;
         put_items(p, 1 + rnd(4), depth + 1);
         put(p, 0xe0 + k);
         put(p, 0x08);                                /* bne */
         k = at - (p->n + 1);
         if ((int32_t) k >= -128)
            put(p, k & 0xff);
         else
            put(p, 1);
         put_short(p);
      }
   }
}

static void put_items(Program* p, uint32_t n, int depth)
{
   while (n-- && p->n < PROGRAM_SIZE - 100)
      put_item(p, depth);
}

static size_t rom_offset(uint32_t bank, uint32_t at)
{
   bank &= 0x7f;
   if (bank >= 0x40)
      return ((size_t) (bank % ROM_BANKS) << 16) + at;
   return ((size_t) (bank % (ROM_BANKS * 2)) << 16) + 0x200000 + at;
}

static void make_program(Program* p)
{
   uint32_t call = 0;

   p->bank = (uint8_t) rnd(0x60);
   p->at   = (uint16_t) rnd(0x10000 - PROGRAM_SIZE - 64);
   p->n    = 0;
   put_items(p, 1 + rnd(14), 0);
   if (chance(30))                  /* call a subroutine behind the end */
   {
      put(p, 0x94);                                   /* link #4 */
      put(p, 0xff);                                   /* iwt r15 */
      call = p->n;
      put(p, 0);
      put(p, 0);
      put_short(p);
      put_items(p, 1 + rnd(4), 0);
   }
   put(p, 0x00);                                      /* stop */
   put_short(p);
   if (call)
   {
      p->code[call]     = (uint8_t) here(p);
      p->code[call + 1] = (uint8_t) (here(p) >> 8);
      put_items(p, 1 + rnd(4), 1);
      put(p, 0x9b);                                   /* jmp r11 */
      put_short(p);
   }
   put(p, 0x00);
   put(p, 0x01);
   memcpy(side[0].block + ROM_AT + rom_offset(p->bank, p->at), p->code, p->n);
   memcpy(side[1].block + ROM_AT + rom_offset(p->bank, p->at), p->code, p->n);
}

/* ------------------------------------------------------------------ */

/* What both emulations are told to do before the next FxEmulate call */
typedef struct
{
   uint8_t  regs[REG_SIZE];
   int      flush_cache, dirty_scbr, update_ram_bank;
   uint32_t count;
} Step;

static uint8_t random_pbr(void)
{
   uint32_t r = rnd(100);
   if (r < 60)
      return (uint8_t) rnd(0x60);            /* ROM */
   if (r < 85)
      return (uint8_t) (0x70 + rnd(4));      /* RAM */
   return (uint8_t) rnd(256);                /* anything, valid or not */
}

/* Changes the registers the way the 65c816 side could between two runs.
 * "first" gives every register a new value. */
static void make_step(Step* s, const uint8_t* regs_now, int first)
{
   uint32_t r;
   int i;

   memcpy(s->regs, regs_now, REG_SIZE);
   s->flush_cache = s->dirty_scbr = s->update_ram_bank = 0;

   if (first)
   {
      fill_random(s->regs, 0x40);
      s->regs[REG_PBR] = random_pbr();
      s->regs[REG_SCMR] |= 0x18;
      s->dirty_scbr = 1;
      s->update_ram_bank = 1;
   }
   if (chance(70))
      put16(&s->regs[30], rnd(0x10000));                 /* R15 */
   if (chance(30))
      for (i = rnd(8); i >= 0; i--)
         s->regs[rnd(30)] = (uint8_t) rnd(256);         /* R0 - R14 */
   if (chance(15))
      put16(&s->regs[REG_SFR], rnd(0x10000));
   if (chance(95))
      s->regs[REG_SFR] |= SFR_G;
   if (chance(10))
      s->regs[REG_PBR] = random_pbr();
   if (chance(10))
      s->regs[REG_ROMBR] = (uint8_t) rnd(256);
   if (chance(10))
   {
      s->regs[REG_RAMBR] = (uint8_t) rnd(256);
      s->update_ram_bank = 1;
   }
   if (chance(10))
   {
      s->regs[REG_SCBR] = (uint8_t) rnd(256);
      s->dirty_scbr = chance(90);
   }
   if (chance(10))
   {
      s->regs[REG_SCMR] = (uint8_t) rnd(256);
      if (chance(90))
         s->regs[REG_SCMR] |= 0x18;
   }
   if (chance(5))
      s->regs[REG_CFGR] = (uint8_t) rnd(256);
   if (chance(5))
      s->regs[REG_CLSR] = (uint8_t) rnd(256);
   if (chance(5))
      put16(&s->regs[REG_CBR], rnd(0x10000));
   if (chance(5))
      s->flush_cache = 1;

   if (num_programs)
   {
      const Program* p = &program[rnd((uint32_t) num_programs)];
      if (first || chance(60))
      {
         /* The registers a program would get: what is random here is
          * whether they are even, and small */
         for (i = 0; i < 15; i++)
            put16(&s->regs[i * 2], chance(30) ? rnd(256) : chance(50) ? rnd(0x10000) : rnd(0x8000) * 2);
         put16(&s->regs[REG_SFR], rnd(16) << 1);
      }
      s->regs[REG_PBR] = p->bank;
      put16(&s->regs[30], p->at + (chance(10) ? rnd(p->n) : 0));
      s->regs[REG_SCMR] |= 0x18;
      s->regs[REG_SFR] |= SFR_G;
      if (first && chance(90))
         s->regs[REG_ROMBR] = (uint8_t) rnd(0x60);
   }

   r = rnd(100);
   if (num_programs && r < 70)
      s->count = 65536;
   else if (r < 30)
      s->count = 1 + rnd(64);
   else if (r < 70)
      s->count = 64 + rnd(4096);
   else
      s->count = 4096 + rnd(61440);
}

static int32_t run_step(Side* sd, const Step* s, uint32_t count)
{
   memcpy(sd->block + REG_AT, s->regs, REG_SIZE);
   if (s->flush_cache)
      sd->flush_cache();
   if (s->dirty_scbr)
      sd->dirty_scbr();
   if (s->update_ram_bank)
      sd->update_ram_bank(s->regs[REG_RAMBR]);
   return sd->emulate(count);
}

/* What a program cannot see does not have to be the same */
static void only_visible(GsuSnap* s)
{
   int i;
   for (i = 0; i < 16; i++)
      s->reg[i] &= 0xffff;
   s->color       &= 0xff;
   s->plot_option &= 0xffff;
   s->last_ram    &= 0xffff;
   s->sign        &= 0x8000;
   s->zero         = (s->zero & 0xffff) != 0;
   s->carry       &= 1;
   s->overflow     = s->overflow >= 0x8000 || s->overflow < -0x8000;
   if (!(s->status & SFR_G))
      s->rom_buffer = 0;            /* read again when the GSU starts */
   if (unlimited)
      s->counter = 0;
}

/* The state after a piece of a run without what may be old because nothing
 * reads it any more (dead flags, and the like) */
static void only_live(GsuSnap* s)
{
   s->status &= ~(uint32_t) SFR_FLAGS;
   s->sign = s->zero = s->carry = 0;
   s->overflow = 0;
   s->last_ram = 0;
   s->rom_buffer = 0;
}

#define SNAP_DIFF(field, fmt) \
   do { \
      if (a->field != b->field) \
         printf("   %-14s new " fmt "  ref " fmt "\n", #field, a->field, b->field); \
   } while (0)

#define SNAP_DIFF_PTR(field) \
   do { \
      if (a->field != b->field) \
         printf("   %-14s new %lld  ref %lld\n", #field, (long long) a->field, (long long) b->field); \
   } while (0)

static void print_snap_diff(const GsuSnap* a, const GsuSnap* b)
{
   int i;
   for (i = 0; i < 16; i++)
      if (a->reg[i] != b->reg[i])
         printf("   r%-13d new %08x  ref %08x\n", i, a->reg[i], b->reg[i]);
   SNAP_DIFF(color, "%08x");
   SNAP_DIFF(plot_option, "%08x");
   SNAP_DIFF(status, "%08x");
   SNAP_DIFF(prg_bank, "%08x");
   SNAP_DIFF(rom_bank, "%08x");
   SNAP_DIFF(ram_bank, "%08x");
   SNAP_DIFF(cache_base, "%08x");
   SNAP_DIFF(last_ram, "%08x");
   SNAP_DIFF(dreg, "%d");
   SNAP_DIFF(sreg, "%d");
   SNAP_DIFF(rom_buffer, "%08x");
   SNAP_DIFF(pipe, "%08x");
   SNAP_DIFF(sign, "%08x");
   SNAP_DIFF(zero, "%08x");
   SNAP_DIFF(carry, "%08x");
   SNAP_DIFF(overflow, "%d");
   SNAP_DIFF(cache_active, "%u");
   SNAP_DIFF(mode, "%u");
   SNAP_DIFF(prev_mode, "%u");
   SNAP_DIFF(height, "%u");
   SNAP_DIFF(real_height, "%u");
   SNAP_DIFF(prev_height, "%u");
   SNAP_DIFF(screen_size, "%u");
   SNAP_DIFF(scbr_dirty, "%u");
   SNAP_DIFF(counter, "%08x");
   SNAP_DIFF(inst_count, "%08x");
   SNAP_DIFF_PTR(screen_base);
   SNAP_DIFF_PTR(ram_bank_ptr);
   SNAP_DIFF_PTR(rom_bank_ptr);
   SNAP_DIFF_PTR(prg_bank_ptr);
   for (i = 0; i < 32; i++)
   {
      if (a->screen[i] != b->screen[i])
         printf("   screen[%d]      new %lld  ref %lld\n", i, (long long) a->screen[i], (long long) b->screen[i]);
      if (a->x[i] != b->x[i])
         printf("   x[%d]           new %d  ref %d\n", i, a->x[i], b->x[i]);
   }
}

/* ... all but the flags, see only_live() */
static int same_memory(void)
{
   const uint8_t* a = side[0].block;
   const uint8_t* b = side[1].block;
   const size_t at = REG_AT + REG_SFR;
   return !memcmp(a + CMP_AT, b + CMP_AT, at - CMP_AT) && !((a[at] ^ b[at]) & ~SFR_FLAGS)
          && !memcmp(a + at + 1, b + at + 1, BLOCK_SIZE - at - 1);
}

static void print_memory_diff(void)
{
   const uint8_t* a = side[0].block + CMP_AT;
   const uint8_t* b = side[1].block + CMP_AT;
   size_t i;
   int shown = 0;
   for (i = 0; i < CMP_SIZE && shown < 16; i++)
   {
      if (a[i] != b[i])
      {
         size_t at = CMP_AT + i;
         if (at >= REG_AT && at < REG_AT + REG_SIZE)
            printf("   register %03x   new %02x  ref %02x\n", (unsigned) (at - REG_AT), a[i], b[i]);
         else if (at >= RAM_AT && at < RAM_AT + RAM_SIZE)
            printf("   RAM %05x       new %02x  ref %02x\n", (unsigned) (at - RAM_AT), a[i], b[i]);
         else
            printf("   memory %+ld from the RAM   new %02x  ref %02x\n", (long) at - (long) RAM_AT, a[i], b[i]);
         shown++;
      }
   }
}

/* The call that showed a difference */
static int bad_call;
static uint32_t bad_count;
static int show_path;

/* Runs one case. Returns the number of calls made, or -1 on a difference.
 * If last_call is not -1, the case ends with that call, with this count. */
static int run_case(uint64_t seed, uint64_t n, int quiet, int last_call, uint32_t last_count)
{
   FxInit init[2];
   Step step;
   int calls, i, k;

   seed_rng(seed, n);

   /* Now and then all new ROM, otherwise a few new stretches of code. A run
    * without a limit has to meet a STOP soon. */
   if (n == 0 || rnd(256) == 0)
   {
      fill_code(side[0].block + ROM_AT, ROM_SIZE, unlimited || pieces ? 100 : 1 + rnd(6));
      memcpy(side[1].block + ROM_AT, side[0].block + ROM_AT, ROM_SIZE);
   }
   else
   {
      for (i = 0; i < 16; i++)
      {
         uint32_t at = rnd(ROM_SIZE - 0x200);
         fill_code(side[0].block + ROM_AT + at, 0x200, unlimited || pieces ? 100 : rnd(12));
         memcpy(side[1].block + ROM_AT + at, side[0].block + ROM_AT + at, 0x200);
      }
   }
   /* RAM can hold code too */
   if (n == 0 || chance(25))
   {
      if (chance(50))
         fill_random(side[0].block + CMP_AT, CMP_SIZE);
      else
      {
         fill_random(side[0].block + CMP_AT, GUARD);
         fill_code(side[0].block + RAM_AT, RAM_SIZE, rnd(6));
         fill_random(side[0].block + RAM_AT + RAM_SIZE, CMP_SIZE - GUARD - RAM_SIZE);
      }
      memcpy(side[1].block + CMP_AT, side[0].block + CMP_AT, CMP_SIZE);
   }

   num_programs = 0;
   if (chance(programs))
      for (num_programs = 1 + (int) rnd(MAX_PROGRAMS), i = 0; i < num_programs; i++)
         make_program(&program[i]);

   for (k = 0; k < 2; k++)
   {
      init[k].pvRegisters = side[k].block + REG_AT;
      init[k].nRamBanks   = RAM_BANKS;
      init[k].pvRam       = side[k].block + RAM_AT;
      init[k].nRomBanks   = ROM_BANKS;
      init[k].pvRom       = side[k].block + ROM_AT;
      side[k].reset(&init[k]);
   }

   calls = 1 + rnd(12);
   if (last_call >= 0)
      calls = last_call + 1;
   for (i = 0; i < calls; i++)
   {
      GsuSnap snap[2];
      int32_t ret[2];
      uint32_t longest = 0;
      int bad;

      make_step(&step, side[0].block + REG_AT, i == 0);
      if (pieces)
      {
         longest    = 1u << (1 + rnd(11));
         step.count = 1 + rnd(longest);
      }
      if (i == last_call)
         step.count = last_count;
      if (unlimited)
      {
         /* Does it stop at all? */
         ret[1] = run_step(&side[1], &step, 100000);
         if (side[1].block[REG_AT + REG_SFR] & SFR_G)
         {
            memcpy(side[0].block + CMP_AT, side[1].block + CMP_AT, CMP_SIZE);
            return i;
         }
         run_step(&side[0], &step, ~(uint32_t) 0);
         ret[0] = ret[1];
      }
      else
         for (k = 0; k < 2; k++)
            ret[k] = run_step(&side[k], &step, step.count);
      if (pieces)
      {
         uint32_t total = step.count, num = 0;
         while (side[1].block[REG_AT + REG_SFR] & SFR_G)
         {
            uint32_t count = 1 + rnd(longest);
            for (k = 0; k < 2; k++)
            {
               side[k].snap(side[k].gsu, side[k].block, &snap[k]);
               only_visible(&snap[k]);
               only_live(&snap[k]);
            }
            if (memcmp(&snap[0], &snap[1], sizeof(GsuSnap)) || (num % 64 == 63 && !same_memory()))
               break;
            if ((total += count) > 100000 || ++num == 2000)
            {
               /* it doesn't stop */
               memcpy(side[0].block + CMP_AT, side[1].block + CMP_AT, CMP_SIZE);
               return i;
            }
            for (k = 0; k < 2; k++)
               ret[k] = side[k].emulate(count);
         }
      }
      for (k = 0; k < 2; k++)
      {
         side[k].snap(side[k].gsu, side[k].block, &snap[k]);
         if (compiled)
            only_visible(&snap[k]);
      }

      if (show_path && i == last_call)
      {
         printf("   %5u  %04x: %02x  ", last_count, (snap[1].reg[15] - 1) & 0xffff, snap[1].pipe);
         for (k = 0; k < 15; k++)
            printf(" %04x", snap[1].reg[k] & 0xffff);
         printf("  %c%c%c%c\n", snap[1].sign & 0x8000 ? 'S' : '-', snap[1].zero & 0xffff ? '-' : 'Z',
               snap[1].carry & 1 ? 'C' : '-', snap[1].overflow >= 0x8000 || snap[1].overflow < -0x8000 ? 'V' : '-');
         return 0;
      }

      bad = ret[0] != ret[1];
      bad |= memcmp(&snap[0], &snap[1], sizeof(GsuSnap)) != 0;
      bad |= memcmp(side[0].block + CMP_AT, side[1].block + CMP_AT, CMP_SIZE) != 0;
      if (last_call >= 0 && i == last_call && !quiet && !bad)
      {
         /* Where the GSU is before the instruction that goes wrong */
         uint32_t at = (snap[1].reg[15] - 1) & 0xffff, bank = snap[1].prg_bank;
         const uint8_t* code = bank >= 0x70 && bank < 0x74
            ? side[1].block + RAM_AT + ((bank % RAM_BANKS) << 16) : side[1].block + ROM_AT + rom_offset(bank, 0);
         printf("   before it: PBR %02x R15 %04x pipe %02x, from %04x:", bank, snap[1].reg[15] & 0xffff,
               snap[1].pipe, (at - 12) & 0xffff);
         for (k = -12; k < 8; k++)
            printf(k == 0 ? " [%02x]" : " %02x", code[(at + (uint32_t) k) & 0xffff]);
         printf("\n   SFR %04x s r%d d r%d sign %04x zero %d carry %d overflow %d last RAM %04x\n",
               snap[1].status & 0xffff, snap[1].sreg, snap[1].dreg, snap[1].sign & 0x8000, !(snap[1].zero & 0xffff),
               snap[1].carry, snap[1].overflow != 0, snap[1].last_ram & 0xffff);
         for (k = 0; k < 16; k++)
            printf("%s%04x", k ? " " : "   registers ", snap[1].reg[k] & 0xffff);
         printf("\n");
      }
      if (bad)
      {
         bad_call  = i;
         bad_count = step.count;
         if (!quiet)
         {
            printf("DIFFERENT: seed %llu case %llu call %d (count %u, PBR %02x, R15 %04x, SFR %04x)\n",
                  (unsigned long long) seed, (unsigned long long) n, i, step.count, step.regs[REG_PBR],
                  step.regs[30] | (step.regs[31] << 8), step.regs[REG_SFR] | (step.regs[REG_SFR + 1] << 8));
            if (ret[0] != ret[1])
               printf("   return value   new %d  ref %d\n", ret[0], ret[1]);
            print_snap_diff(&snap[0], &snap[1]);
            print_memory_diff();
            for (k = 0; dump && k < num_programs; k++)
            {
               uint32_t j;
               printf("program %d at %02x:%04x, %u bytes\n", k, program[k].bank, program[k].at, program[k].n);
               for (j = 0; j < program[k].n; j++)
                  printf("%02x%s", program[k].code[j], j % 32 == 31 || j == program[k].n - 1 ? "\n" : " ");
            }
         }
         return -1;
      }
   }
   return calls;
}

/* After a failure: looks for the smallest count that shows it */
static void find_first(uint64_t seed, uint64_t n, const uint8_t* saved)
{
   uint32_t good = 0, bad = bad_count;
   int call = bad_call, k;

   while (bad - good > 1)
   {
      uint32_t mid = good + (bad - good) / 2;
      for (k = 0; k < 2; k++)
         memcpy(side[k].block + CMP_AT, saved, CMP_SIZE);
      if (run_case(seed, n, 1, call, mid) < 0 && bad_call == call)
         bad = mid;
      else
         good = mid;
   }
   if (dump)
   {
      uint32_t c;
      printf("the way there (count, address: instruction, r0 - r14, flags):\n");
      show_path = 1;
      for (c = bad > 100 ? bad - 100 : 0; c <= bad; c++)
      {
         for (k = 0; k < 2; k++)
            memcpy(side[k].block + CMP_AT, saved, CMP_SIZE);
         run_case(seed, n, 1, call, c);
      }
      show_path = 0;
   }
   printf("first different after %u instructions of call %d:\n", bad, call);
   for (k = 0; k < 2; k++)
      memcpy(side[k].block + CMP_AT, saved, CMP_SIZE);
   run_case(seed, n, 0, call, good);
   for (k = 0; k < 2; k++)
      memcpy(side[k].block + CMP_AT, saved, CMP_SIZE);
   dump = 0;
   run_case(seed, n, 0, call, bad);
}

static void* need(void* lib, const char* path, const char* name)
{
   void* p = dlsym(lib, name);
   if (!p)
   {
      fprintf(stderr, "gsutest: %s has no %s\n", path, name);
      exit(2);
   }
   return p;
}

static void load(Side* sd, const char* path)
{
   void* lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
   if (!lib)
   {
      fprintf(stderr, "gsutest: %s\n", dlerror());
      exit(2);
   }
   sd->path            = path;
   sd->reset           = (void (*)(FxInit*)) need(lib, path, "FxReset");
   sd->emulate         = (int32_t (*)(uint32_t)) need(lib, path, "FxEmulate");
   sd->flush_cache     = (void (*)(void)) need(lib, path, "FxFlushCache");
   sd->dirty_scbr      = (void (*)(void)) need(lib, path, "fx_dirtySCBR");
   sd->update_ram_bank = (void (*)(uint8_t)) need(lib, path, "fx_updateRamBank");
   sd->gsu             = need(lib, path, "GSU");
   sd->hits            = (const unsigned long long*) dlsym(lib, "gsu_test_hits");
   sd->compiled        = (const unsigned long long*) dlsym(lib, "gsu_test_compiled");
   sd->block           = (uint8_t*) malloc(BLOCK_SIZE);
   if (!sd->block)
   {
      fprintf(stderr, "gsutest: out of memory\n");
      exit(2);
   }
   memset(sd->block, 0, BLOCK_SIZE);
}

int main(int argc, char** argv)
{
   static const char usage[] =
      "usage: gsutest NEW.so REF.so [--seed N] [--cases N] [--programs N] [--compiled] [--unlimited] [--pieces]\n"
      "               [--same-layout] [--all-opcodes] [--find] [--dump] [--quiet]\n";
   uint64_t seed = 1, cases = 20000, n, calls = 0;
   int same_layout = 0, all_opcodes = 0, quiet = 0, i;
   const char* paths[2] = { NULL, NULL };
   int npaths = 0;
   uint8_t* saved = NULL;

   for (i = 1; i < argc; i++)
   {
      if (!strcmp(argv[i], "--seed") && i + 1 < argc)
         seed = strtoull(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--cases") && i + 1 < argc)
         cases = strtoull(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--programs") && i + 1 < argc)
         programs = (uint32_t) strtoul(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--compiled"))
         compiled = 1;
      else if (!strcmp(argv[i], "--unlimited"))
         unlimited = 1;
      else if (!strcmp(argv[i], "--pieces"))
         pieces = 1;
      else if (!strcmp(argv[i], "--find"))
         find = 1;
      else if (!strcmp(argv[i], "--dump"))
         dump = 1;
      else if (!strcmp(argv[i], "--same-layout"))
         same_layout = 1;
      else if (!strcmp(argv[i], "--all-opcodes"))
         all_opcodes = 1;
      else if (!strcmp(argv[i], "--quiet"))
         quiet = 1;
      else if (argv[i][0] != '-' && npaths < 2)
         paths[npaths++] = argv[i];
      else
      {
         fputs(usage, stderr);
         return 2;
      }
   }
   if (npaths != 2)
   {
      fputs(usage, stderr);
      return 2;
   }

   load(&side[0], paths[0]);
   load(&side[1], paths[1]);
   side[0].snap = gsusnap_new;
   side[1].snap = same_layout ? gsusnap_new : gsusnap_ref;

   if (find && !unlimited && !pieces)
      saved = (uint8_t*) malloc(CMP_SIZE);

   for (n = 0; n < cases; n++)
   {
      int c;
      if (saved)
         memcpy(saved, side[1].block + CMP_AT, CMP_SIZE);
      c = run_case(seed, n, quiet, -1, 0);
      if (c < 0)
      {
         if (saved)
            find_first(seed, n, saved);
         printf("gsutest: FAILED at case %llu of seed %llu (%s against %s)\n",
               (unsigned long long) n, (unsigned long long) seed, paths[0], paths[1]);
         return 1;
      }
      calls += (uint64_t) c;
   }
   if (side[0].hits)
   {
      /* ALT0, ALT1, ALT2, ALT3: the table index is these two flags and the opcode */
      const unsigned long long* hits = compiled ? side[0].compiled : side[0].hits;
      const char* what = compiled ? "compiled" : "run";
      unsigned long long total = 0;
      int missing = 0;
      for (i = 0; i < 1024; i++)
      {
         total += hits[i];
         if (!hits[i])
         {
            if (!quiet)
               printf("   never %s: opcode %02x with ALT%d\n", what, i & 0xff, i >> 8);
            missing++;
         }
      }
      printf("gsutest: %llu instructions %s, %d of 1024 opcode table entries reached\n", total, what, 1024 - missing);
      if (missing && all_opcodes)
      {
         printf("gsutest: FAILED, not every opcode was tested\n");
         return 1;
      }
   }
   else if (all_opcodes)
   {
      fprintf(stderr, "gsutest: --all-opcodes needs a test build of %s\n", paths[0]);
      return 2;
   }
   printf("gsutest: ok, %llu cases, %llu runs (seed %llu)\n",
         (unsigned long long) cases, (unsigned long long) calls, (unsigned long long) seed);
   return 0;
}
