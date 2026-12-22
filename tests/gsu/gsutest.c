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
 *    --same-layout   REF.so has the same GSU structure as NEW.so (two
 *                    builds of the same source), not the reference's
 *    --all-opcodes   fail unless every entry of the opcode table ran (NEW.so
 *                    has to be a test build that counts them, see trace.h)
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
} Side;

static Side side[2];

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

   r = rnd(100);
   if (r < 30)
      s->count = 1 + rnd(64);
   else if (r < 70)
      s->count = 64 + rnd(4096);
   else
      s->count = 4096 + rnd(61440);
}

static int32_t run_step(Side* sd, const Step* s)
{
   memcpy(sd->block + REG_AT, s->regs, REG_SIZE);
   if (s->flush_cache)
      sd->flush_cache();
   if (s->dirty_scbr)
      sd->dirty_scbr();
   if (s->update_ram_bank)
      sd->update_ram_bank(s->regs[REG_RAMBR]);
   return sd->emulate(s->count);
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

/* Runs one case. Returns the number of calls made, or -1 on a difference. */
static int run_case(uint64_t seed, uint64_t n, int quiet)
{
   FxInit init[2];
   Step step;
   int calls, i, k;

   seed_rng(seed, n);

   /* Now and then all new ROM, otherwise a few new stretches of code */
   if (n == 0 || rnd(256) == 0)
   {
      fill_code(side[0].block + ROM_AT, ROM_SIZE, 1 + rnd(6));
      memcpy(side[1].block + ROM_AT, side[0].block + ROM_AT, ROM_SIZE);
   }
   else
   {
      for (i = 0; i < 16; i++)
      {
         uint32_t at = rnd(ROM_SIZE - 0x200);
         fill_code(side[0].block + ROM_AT + at, 0x200, rnd(12));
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
   for (i = 0; i < calls; i++)
   {
      GsuSnap snap[2];
      int32_t ret[2];
      int bad;

      make_step(&step, side[0].block + REG_AT, i == 0);
      for (k = 0; k < 2; k++)
      {
         ret[k] = run_step(&side[k], &step);
         side[k].snap(side[k].gsu, side[k].block, &snap[k]);
      }

      bad = ret[0] != ret[1];
      bad |= memcmp(&snap[0], &snap[1], sizeof(GsuSnap)) != 0;
      bad |= memcmp(side[0].block + CMP_AT, side[1].block + CMP_AT, CMP_SIZE) != 0;
      if (bad)
      {
         if (!quiet)
         {
            printf("DIFFERENT: seed %llu case %llu call %d (count %u, PBR %02x, R15 %04x, SFR %04x)\n",
                  (unsigned long long) seed, (unsigned long long) n, i, step.count, step.regs[REG_PBR],
                  step.regs[30] | (step.regs[31] << 8), step.regs[REG_SFR] | (step.regs[REG_SFR + 1] << 8));
            if (ret[0] != ret[1])
               printf("   return value   new %d  ref %d\n", ret[0], ret[1]);
            print_snap_diff(&snap[0], &snap[1]);
            print_memory_diff();
         }
         return -1;
      }
   }
   return calls;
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
      "usage: gsutest NEW.so REF.so [--seed N] [--cases N] [--same-layout] [--all-opcodes] [--quiet]\n";
   uint64_t seed = 1, cases = 20000, n, calls = 0;
   int same_layout = 0, all_opcodes = 0, quiet = 0, i;
   const char* paths[2] = { NULL, NULL };
   int npaths = 0;

   for (i = 1; i < argc; i++)
   {
      if (!strcmp(argv[i], "--seed") && i + 1 < argc)
         seed = strtoull(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--cases") && i + 1 < argc)
         cases = strtoull(argv[++i], NULL, 0);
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

   for (n = 0; n < cases; n++)
   {
      int c = run_case(seed, n, quiet);
      if (c < 0)
      {
         printf("gsutest: FAILED at case %llu of seed %llu (%s against %s)\n",
               (unsigned long long) n, (unsigned long long) seed, paths[0], paths[1]);
         return 1;
      }
      calls += (uint64_t) c;
   }
   if (side[0].hits)
   {
      /* ALT0, ALT1, ALT2, ALT3: the table index is these two flags and the opcode */
      unsigned long long total = 0;
      int missing = 0;
      for (i = 0; i < 1024; i++)
      {
         total += side[0].hits[i];
         if (!side[0].hits[i])
         {
            if (!quiet)
               printf("   never run: opcode %02x with ALT%d\n", i & 0xff, i >> 8);
            missing++;
         }
      }
      printf("gsutest: %llu instructions run, %d of 1024 opcode table entries reached\n", total, 1024 - missing);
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
