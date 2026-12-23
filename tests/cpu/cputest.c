/*
 * cputest: runs random programs on two builds of the core and compares the
 * CPUs' registers, the clocks and all the memory after each frame.
 *
 *    cputest NEW.so REF.so [options]
 *
 * NEW.so and REF.so are whole cores built with access.c in them (see run.sh).
 *
 * Options:
 *    --seed N      the first case's number (default 1)
 *    --cases N     how many cases to run (default 2000)
 *    --frames N    how many frames of each case to run (default 8)
 *    --jobs N      how many cases to run at the same time (default 1)
 *    --keep-going  do not stop at the first difference
 *    --quiet       print only the summary line
 *    --rom FILE    write the first case's cartridge to FILE and stop
 *    --trace N     print the last N instructions that REF.so ran before a
 *                  difference: CPU, address, mode (the M and X flags, or 4 for
 *                  emulation), code, P, A, X, Y, S, D, DB, cycles and line
 *    --stats       print which instructions the CPUs ran
 *
 * A case is a cartridge: LoROM, HiROM or one with the SA-1, with a program for
 * the main CPU, handlers for its interrupts and, for the SA-1, the same again.
 * The programs are made of all the instructions in all their modes, at
 * addresses in every kind of memory and often at the edges between them. They
 * have loops, subroutines, jumps of all kinds, code in RAM, block moves, DMA
 * and HDMA, interrupts at random points of the picture, and the loops in which
 * games wait: for a line, a flag, an interrupt, the sound CPU or the SA-1. The
 * sound CPU runs a program that counts and answers. Both CPUs write to the
 * memory that they share as they please, so that the results depend on the
 * order of nearly everything.
 *
 * There are two things that the programs with an SA-1 avoid. What is read
 * where nothing is mapped is the last byte on the bus. In the original core
 * that's one byte for both CPUs, but not in cpuloop.c and sa1loop.c. So only
 * an instruction that puts it there itself may read such a place, and no pull
 * or H-DMA. And the SA-1 leaves alone what only the main CPU should touch: WRAM
 * and $2201.
 *
 * A case depends on nothing but its number: --seed N --cases 1 runs case N
 * again.
 *
 * Exit status: 0 if everything matched, 1 if not, 2 on a usage or loading
 * error, or if more than one program in a hundred lost its way: that means
 * that it ran something that was not meant as an instruction, and the case is
 * over then.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- random numbers ---- */

static uint32_t rng_state;

static uint32_t rnd(void)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 17;
   rng_state ^= rng_state << 5;
   return rng_state * 0x9e3779b1u;
}

static uint32_t below(uint32_t n)
{
   return (uint32_t) (((uint64_t) rnd() * n) >> 32);
}

/* true in percent of the cases */
static bool chance(uint32_t percent)
{
   return below(100) < percent;
}

static uint8_t byte(void)
{
   return (uint8_t) (rnd() >> 24);
}

/* ---- the cartridge ---- */

enum { LOROM, HIROM, SA1 };

#define CHUNKS     16
#define CHUNK_SIZE 0x8000
#define ROM_SIZE   (CHUNKS * CHUNK_SIZE)

static int      kind;
static uint8_t  rom[ROM_SIZE];
static uint32_t used[CHUNKS];     /* bytes of each chunk that are taken */
static int      zero_chunk;       /* the one that is at $8000 in bank 0 */

/* A piece of the cartridge, or of RAM, to write code into */
typedef struct
{
   uint8_t* p;        /* the next byte, */
   uint32_t at;       /* and its address when it runs */
   int      left;     /* bytes that are left */
   int      chunk;    /* where it is */
   uint32_t base;     /* the chunk's address */
} Piece;

static Piece as;

/* What the generator knows about the CPU at the current point */
typedef struct
{
   bool     sa1;      /* it's the SA-1's program */
   bool     handler;  /* of an interrupt */
   bool     quiet;    /* leave the I flag alone */
   bool     emulation;
   bool     wraps;    /* the stack goes over the edge, or is where there's no
                       * memory: things get lost */
   bool     m8, x8;
   int32_t  x, y;     /* their values, or -1 */
   uint32_t db;
   uint16_t d;
   int      locked;   /* this may be skipped or repeated, so the flags above
                       * and the stack have to stay as they are */
   int      loops;
   int      depth;    /* of subroutines */
   int      pushed;   /* bytes on the stack that may be overwritten */
   uint16_t s;        /* where the stack starts, for the main program */
   uint8_t  nmitimen; /* what's in $4200 */
} Context;

static Context c;

static bool     sound_program;    /* the sound CPU answers */
static bool     late_nmi;         /* see nmi_on() */
static uint32_t ram_code;         /* the next free place for code in RAM, */
static uint32_t ram_code_end;
static uint32_t sa1_code;         /* and the SA-1's */
static uint32_t sa1_code_end;
static bool     shared_stack;     /* the main CPU's stack is in the I-RAM */
static bool     bank_switch;      /* the NMI changes what's in bank $f0 */
static uint32_t window_code[2];   /* see wait_window() */
static uint8_t* marks;            /* a bit for each address with an instruction */

static void fail(const char* what)
{
   fprintf(stderr, "cputest: %s\n", what);
   _exit(2);
}

static void b1(uint32_t value)
{
   if (as.left <= 0)
      fail("the generator ran out of a piece");
   *as.p++ = (uint8_t) value;
   as.at = (as.at & 0xff0000) | ((as.at + 1) & 0xffff);
   as.left--;
}

static void mark(uint32_t address)
{
   marks[address >> 3] |= (uint8_t) (1 << (address & 7));
}

static void op0(uint8_t op)
{
   mark(as.at);
   b1(op);
}

static void op1(uint8_t op, uint32_t value)
{
   op0(op);
   b1(value);
}

static void op2(uint8_t op, uint32_t value)
{
   op1(op, value);
   b1(value >> 8);
}

static void op3(uint8_t op, uint32_t value)
{
   op2(op, value);
   b1(value >> 16);
}

/* One of the addresses at which a chunk is */
static uint32_t chunk_address(int chunk)
{
   uint32_t fast = chance(40) ? 0x800000 : 0;

   if (kind == HIROM)
   {
      if ((chunk & 1) && chance(60))
         return fast | (uint32_t) (chunk >> 1) << 16 | 0x8000;
      return (chance(70) ? 0xc00000 : 0x400000) | (uint32_t) (chunk >> 1) << 16 | (uint32_t) (chunk & 1) << 15;
   }
   if (kind == SA1 && chance(30))
      return 0xc00000 | (uint32_t) (chunk >> 1) << 16 | (uint32_t) (chunk & 1) << 15;
   return fast | (uint32_t) chunk << 16 | 0x8000;
}

static bool fits(int chunk, uint32_t size)
{
   return used[chunk] + size <= (chunk == zero_chunk ? 0x7f00 : CHUNK_SIZE);
}

static Piece piece(int chunk, uint32_t size, uint32_t base)
{
   Piece p;

   if (!fits(chunk, size))
      fail("the cartridge is full");
   p.p = rom + chunk * CHUNK_SIZE + used[chunk];
   p.base = base;
   p.at = base + used[chunk];
   p.left = (int) size;
   p.chunk = chunk;
   used[chunk] += size;
   return p;
}

static int any_chunk(uint32_t size)
{
   int i, chunk = (int) below(CHUNKS);

   for (i = 0; i < CHUNKS; i++, chunk = (chunk + 1) % CHUNKS)
      if (fits(chunk, size))
         return chunk;
   fail("the cartridge is full");
   return 0;
}

/* A pointer in bank 0 of the cartridge: returns its address */
static uint32_t pointer_in_bank_0(uint32_t value)
{
   Piece p = piece(zero_chunk, 3, 0x8000);

   p.p[0] = (uint8_t) value;
   p.p[1] = (uint8_t) (value >> 8);
   p.p[2] = (uint8_t) (value >> 16);
   return p.at;
}

/* ---- registers and flags ---- */

static void load(uint8_t op, uint32_t value, bool wide)
{
   op1(op, value);
   if (wide)
      b1(value >> 8);
}

static void lda(uint32_t value)
{
   load(0xa9, value, !c.m8);
}

/* All 16 bits of A */
static void lda_16(uint32_t value)
{
   if (c.m8)
   {
      lda(value >> 8);
      op0(0xeb);
   }
   lda(value);
}

static void ldx(uint32_t value)
{
   load(0xa2, value, !c.x8);
   c.x = (int32_t) (value & (c.x8 ? 0xff : 0xffff));
}

static void ldy(uint32_t value)
{
   load(0xa0, value, !c.x8);
   c.y = (int32_t) (value & (c.x8 ? 0xff : 0xffff));
}

static void new_modes(bool m8, bool x8);

/* Load all the flags from the stack, with these set */
static void load_flags(uint32_t set)
{
   uint32_t p = (c.m8 ? 0x20 : 0) | (c.x8 ? 0x10 : 0) | (c.quiet || chance(30) ? 0x04 : 0) | (byte() & 0xc3) | set;

   if (c.emulation || c.wraps)
      return;
   if (c.m8 && chance(50))
   {
      lda(p);
      op0(0x48);
      op0(0x28);
   }
   else
   {
      op2(0xf4, p << 8 | p); /* PEA */
      op0(0x28);
      op0(0x28);
   }
}

static void new_modes(bool m8, bool x8)
{
   c.m8 = m8;
   c.x8 = x8;
   if (x8)
   {
      c.x = c.x < 0 ? -1 : c.x & 0xff;
      c.y = c.y < 0 ? -1 : c.y & 0xff;
   }
}

static void set_modes(bool m8, bool x8)
{
   uint32_t set = (m8 && !c.m8 ? 0x20 : 0) | (x8 && !c.x8 ? 0x10 : 0);
   uint32_t clear = (!m8 && c.m8 ? 0x20 : 0) | (!x8 && c.x8 ? 0x10 : 0);
   uint32_t others = chance(30) ? byte() & (c.quiet ? 0xc3 : 0xc7) : 0;

   if (c.emulation) /* they can't change */
      return;
   if (set)
      op1(0xe2, set | (clear ? 0 : others));
   if (clear)
      op1(0xc2, clear | others);
   new_modes(m8, x8);
}

/* Make sure that an index register has a known value up to max */
static uint32_t known(bool want_x, uint32_t max)
{
   int32_t value = want_x ? c.x : c.y;

   if (value < 0 || (uint32_t) value > max || chance(20))
   {
      if (c.x8 && max > 0xff)
         max = 0xff;
      value = (int32_t) (chance(20) ? max : below(max + 1));
      if (want_x)
         ldx((uint32_t) value);
      else
         ldy((uint32_t) value);
   }
   return (uint32_t) value;
}

/* ---- memory ---- */

enum { READ, WRITE, CHANGE };

#define R 1 /* may be read, */
#define W 2 /* written, */
#define M 4 /* read and written by one instruction: it's real memory */

typedef struct
{
   uint8_t  first, last;  /* banks */
   uint16_t start, end;
   uint8_t  flags;
   uint8_t  weight;
} Region;

#define SYSTEM(start, end, flags, weight) {0x00, 0x3f, start, end, flags, weight}, {0x80, 0xbf, start, end, flags, weight}

static const Region main_regions[] =
{
   SYSTEM(0x0800, 0x17ff, R | W | M, 40),
   SYSTEM(0x0000, 0x1fff, R, 8),
   SYSTEM(0x2134, 0x2143, R, 6),
   SYSTEM(0x4210, 0x421f, R, 6),
   SYSTEM(0x4300, 0x437f, R, 2),
   SYSTEM(0x2000, 0x5fff, R, 1),
   SYSTEM(0x8000, 0xffff, R, 12),
   SYSTEM(0x8000, 0xffff, W, 1),
   {0x7e, 0x7e, 0x0800, 0x17ff, R | W | M, 10},
   {0x7e, 0x7e, 0x4000, 0xbfff, R | W | M, 60},
   {0x7e, 0x7e, 0x0000, 0xffff, R, 6},
   {0x7f, 0x7f, 0x0000, 0xffff, R | W | M, 80},
   {0xc0, 0xff, 0x0000, 0xffff, R, 3},
   {0, 0, 0, 0, 0, 0}
};
static const Region lorom_regions[] =
{
   SYSTEM(0x6000, 0x7fff, R | W | M, 12),
   {0x70, 0x7d, 0x0000, 0xffff, R | W | M, 60},
   {0, 0, 0, 0, 0, 0}
};
static const Region hirom_regions[] =
{
   {0x30, 0x3f, 0x6000, 0x7fff, R | W | M, 60},
   {0xb0, 0xbf, 0x6000, 0x7fff, R | W | M, 60},
   {0x40, 0x47, 0x0000, 0xffff, R, 10},
   {0, 0, 0, 0, 0, 0}
};
/* The I-RAM: $3000 to $30ff is the SA-1's direct page, $3301 to $3500 the
 * other ones, up to $367f it's for code, and the rest for the SA-1's stack.
 * In emulation mode the stack is from $31ff down. Both write to what is below
 * and above that, and $32f0 to $32ff are flags. The main CPU's stack may be
 * from $31bf down. */
static const Region sa1_main_regions[] =
{
   SYSTEM(0x3100, 0x31bf, R | W | M, 10),
   SYSTEM(0x3200, 0x32ef, R | W | M, 15),
   SYSTEM(0x3000, 0x37ff, R, 6),
   SYSTEM(0x6000, 0x7fff, R | W | M, 25),
   SYSTEM(0x2300, 0x230f, R, 4),
   {0x40, 0x41, 0x0000, 0xbfff, R | W | M, 60},
   {0, 0, 0, 0, 0, 0}
};
static const Region sa1_regions[] =
{
   SYSTEM(0x0100, 0x01bf, R | W | M, 10),
   SYSTEM(0x0200, 0x02ef, R | W | M, 20),
   SYSTEM(0x3100, 0x31bf, R | W | M, 10),
   SYSTEM(0x3200, 0x32ef, R | W | M, 20),
   SYSTEM(0x0000, 0x07ff, R, 5),
   SYSTEM(0x3000, 0x37ff, R, 5),
   SYSTEM(0x6000, 0x7fff, R | W | M, 40),
   SYSTEM(0x2300, 0x230b, R, 5),
   SYSTEM(0x1000, 0x5fff, R, 1),
   SYSTEM(0x8000, 0xffff, R, 12),
   SYSTEM(0x8000, 0xffff, W, 1),
   {0x40, 0x41, 0x0000, 0xbfff, R | W | M, 60},
   {0x60, 0x6f, 0x0000, 0xffff, R | W | M, 5},
   {0xc0, 0xff, 0x0000, 0xffff, R, 8},
   {0, 0, 0, 0, 0, 0}
};

/* The regions of the CPU that the code is for */
static const Region* region(int i)
{
   const Region* lists[2];
   int list;

   lists[0] = c.sa1 ? sa1_regions : main_regions;
   lists[1] = c.sa1 ? NULL : kind == LOROM ? lorom_regions : kind == HIROM ? hirom_regions : sa1_main_regions;
   for (list = 0; list < 2 && lists[list]; list++)
   {
      const Region* r = lists[list];
      for (; r->weight; r++)
         if (i-- == 0)
            return r;
   }
   return NULL;
}

/* What may be done there */
static int flags_of(const Region* r)
{
   return shared_stack && (r->start == 0x3100 || r->start == 0x0100) ? R : r->flags;
}

static int need(int access)
{
   return access == READ ? R : access == WRITE ? W : W | M;
}

static bool allowed(uint32_t address, int size, int access)
{
   uint32_t bank = address >> 16, offset = address & 0xffff;
   const Region* r;
   int i, flags = need(access);

   for (i = 0; (r = region(i)); i++)
      if (bank >= r->first && bank <= r->last && offset >= r->start && offset + size - 1 <= r->end &&
          (flags_of(r) & flags) == flags)
         return true;
   return false;
}

/* Registers that anything may be written to */
static const uint16_t registers[] =
{
   0x2100, 0x2101, 0x2102, 0x2103, 0x2104, 0x2105, 0x2106, 0x2107, 0x2108, 0x2109, 0x210a, 0x210b, 0x210c, 0x210d,
   0x210e, 0x210f, 0x2110, 0x2111, 0x2112, 0x2113, 0x2114, 0x2115, 0x2116, 0x2117, 0x2118, 0x2119, 0x211a, 0x211b,
   0x211c, 0x211d, 0x211e, 0x211f, 0x2120, 0x2121, 0x2122, 0x2123, 0x2124, 0x2125, 0x2126, 0x2127, 0x2128, 0x2129,
   0x212a, 0x212b, 0x212c, 0x212d, 0x212e, 0x212f, 0x2130, 0x2131, 0x2132, 0x2133, 0x2141, 0x2142, 0x2143, 0x2181,
   0x2182, 0x2183, 0x4201, 0x4202, 0x4203, 0x4204, 0x4205, 0x4206, 0x4207, 0x4208, 0x4209, 0x420a, 0x420d
};
#define REGISTERS (sizeof(registers) / sizeof(registers[0]))

/* An address for an access of so many bytes, in one bank or in any (-1) */
static bool pick(int access, int size, int32_t bank, uint32_t* address)
{
   const Region* r;
   uint32_t total = 0, n, start, end, offset;
   int i, flags = need(access);

   if (access == WRITE && !c.sa1 && (bank < 0 || (bank & 0x7f) < 0x40) && chance(8))
   {
      i = (int) below(REGISTERS - 1);
      if (size == 1 || registers[i + 1] == registers[i] + 1)
      {
         *address = (bank < 0 ? 0 : (uint32_t) bank << 16) | registers[i];
         return true;
      }
   }

   for (i = 0; (r = region(i)); i++)
      if ((flags_of(r) & flags) == flags && (bank < 0 || (bank >= r->first && bank <= r->last)))
         total += r->weight;
   if (!total)
      return false;
   n = below(total);
   for (i = 0; (r = region(i)); i++)
      if ((flags_of(r) & flags) == flags && (bank < 0 || (bank >= r->first && bank <= r->last)))
      {
         if (n < r->weight)
            break;
         n -= r->weight;
      }

   start = r->start;
   end = (uint32_t) r->end - (uint32_t) size + 1;
   offset = start + below(end - start + 1);
   if (chance(25)) /* close to the end of a block of 4 KB */
      offset = (offset | 0xfff) + 2 - below(4);
   if (chance(5))
      offset = end;
   if (offset < start || offset > end)
      offset = end;
   if (bank < 0)
      bank = (int32_t) (r->first + below(chance(50) ? 1 : (uint32_t) (r->last - r->first + 1)));
   *address = (uint32_t) bank << 16 | offset;
   return true;
}

/*
 * The direct pages. $c0 to $ef has 16 pointers of three bytes, and above
 * them are the counters for loops ($f0 to $f7) and flags.
 */
typedef struct
{
   uint16_t d;
   uint32_t pointer[16];
} DirectPage;

#define MAIN_PAGES 4
#define SA1_PAGES  3
static DirectPage main_pages[MAIN_PAGES] = {{0x0000, {0}}, {0x0200, {0}}, {0x0433, {0}}, {0x0600, {0}}};
static DirectPage sa1_pages[SA1_PAGES] = {{0x3000, {0}}, {0x0301, {0}}, {0x3401, {0}}};
/* The last one of each is for interrupts */

static const DirectPage* direct_page(void)
{
   DirectPage* pages = c.sa1 ? sa1_pages : main_pages;
   int i, n = c.sa1 ? SA1_PAGES : MAIN_PAGES;

   for (i = 0; i < n; i++)
      if (pages[i].d == c.d)
         return &pages[i];
   return NULL;
}

/* The offset for an access in the direct page, or -1 */
static int direct(int access, int size)
{
   if (direct_page())
      return (int) (chance(10) ? 0xc0 - (uint32_t) size : below(0xc0 - (uint32_t) size + 1));
   if (c.d != 0x0f00 && (access == CHANGE || (c.d == 0x1f00 && access != READ)))
      return -1;
   if (c.d == 0x0f00 || c.d == 0x1f00) /* up to the end of a block of 4 KB, and the last one is that of the RAM */
      return (int) (chance(60) ? 0x101 - (uint32_t) size - below(4) : below(0x100 - (uint32_t) size));
   if (c.d == 0x2100)
   {
      if (access == READ)
         return (int) (0x34 + below(0x10 - (uint32_t) size + 1));
      return (int) (0x05 + below(0x2f - (uint32_t) size));
   }
   /* 0xff80: from the end of the cartridge to the start of the RAM */
   return (int) below(0x100 - (uint32_t) size);
}

enum
{
   IMMEDIATE, DP, DPX, DPY, IN_DP, IN_DPX, IN_DP_Y, LONG_DP, LONG_DP_Y, STACK, IN_STACK_Y, ABS, ABSX, ABSY, LONG,
   LONGX, MODES
};

/* An instruction with an operand in memory. Returns false if that mode
 * is no good here. */
static bool memory(uint8_t op, int mode, int access, int size)
{
   const DirectPage* page = direct_page();
   uint32_t ea = 0, index = 0, base;
   int offset, i, tries;

   switch (mode)
   {
   case DP:
      offset = direct(access, size);
      if (offset < 0)
         return false;
      op1(op, (uint32_t) offset);
      return true;

   case DPX:
   case DPY:
      if (access == READ && chance(page ? 15 : 100))
      {
         op1(op, byte()); /* anywhere in bank 0 */
         return true;
      }
      if (!page)
         return false;
      index = known(mode == DPX, 0xa0);
      op1(op, below(0xc0 - (uint32_t) size - index + 1));
      return true;

   case IN_DP:
   case IN_DPX:
   case IN_DP_Y:
   case LONG_DP:
   case LONG_DP_Y:
      if ((c.d == 0x0f00 || c.d == 0x1f00) && access == READ)
      {
         offset = 0xff - (int) below(4);
         if (mode == IN_DPX)
            offset -= (int) known(true, 0xc0);
         op1(op, (uint32_t) offset);
         return true;
      }
      if (!page)
         return false;
      for (tries = 0;; tries++)
      {
         bool y = mode == IN_DP_Y || mode == LONG_DP_Y;

         if (tries == 12)
            return false;
         i = (int) below(16);
         ea = page->pointer[i];
         if (mode == IN_DP || mode == IN_DPX || mode == IN_DP_Y)
            ea = c.db << 16 | (ea & 0xffff);
         if (access == READ && (!y || c.y < 0 || chance(50)))
            break;
         if (y)
            ea = (ea + known(false, chance(50) ? 0xff : 0x1fff)) & 0xffffff;
         if (allowed(ea, size, access))
            break;
      }
      offset = 0xc0 + i * 3;
      if (mode == IN_DPX)
         offset -= (int) known(true, 0xc0);
      op1(op, (uint32_t) offset);
      return true;

   case STACK:
      if (access == READ)
         op1(op, 1 + below(chance(80) ? 24 : 255));
      else if (c.pushed < size)
         return false;
      else
         op1(op, 1 + below((uint32_t) (c.pushed - size + 1)));
      return true;

   case IN_STACK_Y:
      if (access == READ)
      {
         op1(op, 1 + below(16));
         return true;
      }
      if (c.locked && c.x8 && c.m8)
         return false;
      index = known(false, 0xff);
      for (tries = 0; tries < 12; tries++)
         if (pick(access, size, (int32_t) c.db, &ea) && (ea & 0xffff) >= index)
         {
            op2(0xf4, ea - index); /* PEA */
            op1(op, 1);
            if (!c.x8)
            {
               op0(0xfa); /* PLX */
               c.x = -1;
            }
            else
            {
               op0(0x68); /* PLA */
               if (c.m8)
                  op0(0x68);
            }
            return true;
         }
      return false;

   case ABS:
      if (!pick(access, size, (int32_t) c.db, &ea))
         return false;
      op2(op, ea);
      return true;

   case ABSX:
   case ABSY:
      if (access == READ && chance(30))
      {
         op2(op, rnd() >> 16);
         return true;
      }
      index = known(mode == ABSX, chance(50) ? 0xff : 0xffff);
      for (tries = 0; tries < 12; tries++)
      {
         if (!pick(access, size, (int32_t) (chance(80) ? c.db : (c.db + 1) & 0xff), &ea))
            continue;
         base = (ea - index) & 0xffffff;
         if (base >> 16 != c.db)
            continue;
         op2(op, base);
         return true;
      }
      return false;

   case LONG:
      if (!pick(access, size, -1, &ea))
         return false;
      op3(op, ea);
      return true;

   case LONGX:
      if (access == READ && chance(30))
      {
         op3(op, chance(20) ? 0xffff00 | byte() : rnd() >> 8);
         return true;
      }
      index = known(true, chance(50) ? 0xff : 0xffff);
      if (!pick(access, size, -1, &ea))
         return false;
      op3(op, (ea - index) & 0xffffff);
      return true;
   }
   return false;
}

/* ---- simple instructions: they need no more than 16 bytes, and leave the
 * modes, the bank, the direct page and the stack as they are ---- */

static void alu(void)
{
   static const uint8_t low[MODES] =
      {0x09, 0x05, 0x15, 0, 0x12, 0x01, 0x11, 0x07, 0x17, 0x03, 0x13, 0x0d, 0x1d, 0x19, 0x0f, 0x1f};
   int size = c.m8 ? 1 : 2;

   for (;;)
   {
      uint32_t what = below(8) << 5; /* ORA AND EOR ADC STA LDA CMP SBC */
      int mode = (int) below(MODES);

      if (mode == DPY)
         continue;
      if (mode == IMMEDIATE) /* and BIT instead of STA */
      {
         load((uint8_t) (what | low[mode]), rnd() >> 16, !c.m8);
         return;
      }
      if (memory((uint8_t) (what | low[mode]), mode, what == 0x80 ? WRITE : READ, size))
         return;
   }
}

static void change(void)
{
   static const uint8_t base[] = {0x00, 0x20, 0x40, 0x60, 0xc0, 0xe0}; /* ASL ROL LSR ROR DEC INC */
   int size = c.m8 ? 1 : 2;

   for (;;)
   {
      uint8_t op = base[below(6)];

      switch (below(8))
      {
      case 0: /* A */
      {
         static const uint8_t on_a[] = {0x0a, 0x2a, 0x4a, 0x6a, 0x1a, 0x3a};
         op0(on_a[below(6)]);
         return;
      }
      case 1:
         if (memory(op | 0x06, DP, CHANGE, size))
            return;
         break;
      case 2:
         if (memory(op | 0x0e, ABS, CHANGE, size))
            return;
         break;
      case 3:
         if (memory(op | 0x16, DPX, CHANGE, size))
            return;
         break;
      case 4:
         if (memory(op | 0x1e, ABSX, CHANGE, size))
            return;
         break;
      case 5: /* TSB, TRB */
         if (memory(chance(50) ? 0x04 : 0x14, DP, CHANGE, size))
            return;
         break;
      case 6:
         if (memory(chance(50) ? 0x0c : 0x1c, ABS, CHANGE, size))
            return;
         break;
      }
   }
}

static void index_registers(void)
{
   static const struct { uint8_t op, mode, access, x; } list[] =
   {
      {0xa2, IMMEDIATE, READ, 1}, {0xa6, DP, READ, 1}, {0xb6, DPY, READ, 1}, {0xae, ABS, READ, 1}, {0xbe, ABSY, READ, 1},
      {0xa0, IMMEDIATE, READ, 2}, {0xa4, DP, READ, 2}, {0xb4, DPX, READ, 2}, {0xac, ABS, READ, 2}, {0xbc, ABSX, READ, 2},
      {0xe0, IMMEDIATE, READ, 3}, {0xe4, DP, READ, 3}, {0xec, ABS, READ, 3},
      {0xc0, IMMEDIATE, READ, 3}, {0xc4, DP, READ, 3}, {0xcc, ABS, READ, 3},
      {0x86, DP, WRITE, 3}, {0x96, DPY, WRITE, 3}, {0x8e, ABS, WRITE, 3},
      {0x84, DP, WRITE, 3}, {0x94, DPX, WRITE, 3}, {0x8c, ABS, WRITE, 3},
      {0x24, DP, READ, 0}, {0x34, DPX, READ, 0}, {0x2c, ABS, READ, 0}, {0x3c, ABSX, READ, 0},
      {0x64, DP, WRITE, 0}, {0x74, DPX, WRITE, 0}, {0x9c, ABS, WRITE, 0}, {0x9e, ABSX, WRITE, 0}
   };

   for (;;)
   {
      uint32_t i = below(sizeof(list) / sizeof(list[0]));
      bool narrow = list[i].x ? c.x8 : c.m8;

      if (list[i].mode == IMMEDIATE)
      {
         uint32_t value = chance(50) ? byte() : rnd() >> 16;

         if (list[i].x == 1)
            ldx(value);
         else if (list[i].x == 2)
            ldy(value);
         else
            load(list[i].op, value, !narrow);
         return;
      }
      if (memory(list[i].op, list[i].mode, list[i].access, narrow ? 1 : 2))
      {
         if (list[i].x == 1)
            c.x = -1;
         else if (list[i].x == 2)
            c.y = -1;
         return;
      }
   }
}

static void step(int32_t* index, int32_t by)
{
   if (*index >= 0)
      *index = (*index + by) & (c.x8 ? 0xff : 0xffff);
}

/* CLI and SEI, or what else does that */
static void allow_irq(void)
{
   if (chance(60))
      op0(0x58);
   else
      op1(0xc2, 0x04);
}

static void forbid_irq(void)
{
   if (chance(60))
      op0(0x78);
   else
      op1(0xe2, 0x04);
}

static void one_byte(void)
{
   static const uint8_t ops[] =
   {
      0xaa, 0xa8, 0x8a, 0x98, 0x9b, 0xbb, 0xba, 0x3b, 0x7b, 0xeb, 0xe8, 0xc8, 0xca, 0x88, 0xea, 0x18, 0x38, 0xb8, 0xd8,
      0x58, 0x78
   };
   uint8_t op;

   do
      op = ops[below(sizeof(ops))];
   while (c.quiet && (op == 0x58 || op == 0x78));
   if (op == 0x58 || op == 0x78)
   {
      op == 0x58 ? allow_irq() : forbid_irq();
      return;
   }
   op0(op);
   switch (op)
   {
   case 0xaa: /* TAX */
   case 0xba: /* TSX */
      c.x = -1;
      break;
   case 0xa8: /* TAY */
      c.y = -1;
      break;
   case 0x9b: /* TXY */
      c.y = c.x;
      break;
   case 0xbb: /* TYX */
      c.x = c.y;
      break;
   case 0xe8:
      step(&c.x, 1);
      break;
   case 0xc8:
      step(&c.y, 1);
      break;
   case 0xca:
      step(&c.x, -1);
      break;
   case 0x88:
      step(&c.y, -1);
      break;
   }
}

static void simple(void)
{
   uint32_t n = below(100);

   if (n < 50)
      alu();
   else if (n < 62)
      change();
   else if (n < 80)
      index_registers();
   else if (n < 96)
      one_byte();
   else if (n < 97 && chance(30))
      load_flags(0);
   else if (n < 97) /* XCE: stay in the same mode */
   {
      op0(c.emulation ? 0x38 : 0x18);
      op0(0xfb);
   }
   else /* REP, SEP: only the other flags */
      op1(chance(50) ? 0xc2 : 0xe2, byte() & (c.quiet ? 0xc3 : 0xc7));
}

static void some(int n)
{
   while (n-- > 0)
      simple();
}

/* ---- writing to registers ---- */

static bool system_bank(void)
{
   return (c.db & 0x7f) < 0x40;
}

/* A byte for a register. It may leave A with 8 bits. */
static void poke(uint32_t address, uint32_t value)
{
   bool wide = !c.m8;

   if (wide && c.locked)
   {
      op0(0x08);
      op1(0xe2, 0x20);
      c.m8 = true;
   }
   else if (wide)
      set_modes(true, c.x8);
   lda(value);
   if (system_bank() && chance(80))
      op2(0x8d, address);
   else
      op3(0x8f, address);
   if (wide && c.locked)
   {
      op0(0x28);
      c.m8 = false;
   }
}

/* The same for an instruction that reads one */
static void peek(uint32_t address)
{
   if (system_bank() && chance(80))
      op2(0xad, address);
   else
      op3(0xaf, address);
}

static void arithmetic(void)
{
   if (c.sa1)
   {
      uint32_t what = below(3);

      poke(0x2250, what);
      poke(0x2251, byte());
      poke(0x2252, byte());
      poke(0x2253, byte());
      if (chance(70))
         some(1);
      poke(0x2254, byte());
      peek(0x2306 + below(3) * 2);
   }
   else if (chance(50))
   {
      poke(0x4202, byte());
      poke(0x4203, byte());
      if (chance(50))
         some(1);
      peek(0x4216);
   }
   else
   {
      poke(0x4204, byte());
      poke(0x4205, byte());
      poke(0x4206, byte());
      if (chance(50))
         some(1);
      peek(chance(50) ? 0x4214 : 0x4216);
   }
}

/* ---- going elsewhere ---- */

/* Jump to a piece, and go on there. Takes up to 14 bytes. */
static void go(Piece next)
{
   for (;;)
   {
      uint32_t how = below(8);
      bool same_bank = (next.at ^ as.at) < 0x10000;

      if (how < 5 && !same_bank)
         continue;
      switch (how)
      {
      case 0:
         op2(0x4c, next.at);
         break;
      case 1: /* BRL */
         op2(0x82, next.at - (as.at + 3));
         break;
      case 2:
         op2(0x6c, pointer_in_bank_0(next.at));
         break;
      case 3: /* JMP (a,X) */
      {
         Piece table;
         uint32_t x;

         if (as.at >= 0x7e0000 && as.at < 0x800000)
            continue; /* it's code in RAM */
         if (!fits(as.chunk, 2))
            continue;
         table = piece(as.chunk, 2, as.base);
         table.p[0] = (uint8_t) next.at;
         table.p[1] = (uint8_t) (next.at >> 8);
         x = known(true, chance(50) ? 0xff : 0xffff);
         op2(0x7c, table.at - x);
         break;
      }
      case 4: /* PEA, RTS */
         op2(0xf4, next.at - 1);
         op0(0x60);
         break;
      case 5:
         if (!c.m8 || c.locked)
            continue;
         lda(next.at >> 16); /* PHA, PEA, RTL */
         op0(0x48);
         op2(0xf4, next.at - 1);
         op0(0x6b);
         break;
      case 6:
         op3(0x5c, next.at);
         break;
      case 7:
         op2(0xdc, pointer_in_bank_0(next.at));
         break;
      }
      break;
   }
   as = next;
}

/* Make sure that there are so many bytes left */
static void room(int size)
{
   int chunk;

   if (as.left >= size + 16)
      return;
   if (c.locked)
      fail("no room in a locked piece");
   size = size + 16 < 700 ? 700 : size + 16;
   chunk = chance(40) && fits(as.chunk, (uint32_t) size) ? as.chunk : any_chunk((uint32_t) size);
   go(piece(chunk, (uint32_t) size, chunk == as.chunk ? as.base : chunk_address(chunk)));
}

/* Skip a few instructions if a condition is true, whatever it is */
static void maybe(void)
{
   static const uint8_t branch[] = {0x10, 0x30, 0x50, 0x70, 0x80, 0x90, 0xb0, 0xd0, 0xf0};
   int32_t x = c.x, y = c.y;
   uint8_t op = branch[below(9)];
   uint8_t* offset;
   int n = 1 + (int) below(5);

   if (chance(10)) /* BRL */
   {
      op2(0x82, 0);
      offset = as.p;
      c.locked++;
      some(n);
      c.locked--;
      offset[-2] = (uint8_t) (as.p - offset);
      offset[-1] = (uint8_t) ((as.p - offset) >> 8);
   }
   else
   {
      op1(op, 0);
      offset = as.p;
      c.locked++;
      some(n);
      c.locked--;
      offset[-1] = (uint8_t) (as.p - offset);
   }
   if (c.x != x)
      c.x = -1;
   if (c.y != y)
      c.y = -1;
}

/* Branch back to a place, with a condition */
static void back(uint8_t op, uint32_t to)
{
   int32_t offset = (int32_t) ((to & 0xffff) - ((as.at + 2) & 0xffff));

   /* Some cartridges have had their wait loops patched with these: they wait for
    * the next event, and then they branch */
   if (!c.sa1 && offset >= -64 && (op == 0xd0 || op == 0xf0) && chance(5))
      op1(0xdb, (op == 0xf0 ? 0x80 : 0) | (offset & 0x7f));
   else if (!c.sa1 && offset >= -16 && chance(8))
      op1(0x42, (op & 0xf0) | (offset & 0x0f));
   else if (offset >= -128)
      op1(op, (uint32_t) offset);
   else
   {
      op1(op ^ 0x20, 3);
      if (chance(50))
         op2(0x4c, to);
      else
         op2(0x82, to - (as.at + 3));
   }
}

static void block(int n);

/* The smallest loop: read something and count with a register */
static void count(void)
{
   static const uint8_t ops[] = {0xe8, 0xca, 0xc8, 0x88}; /* INX, DEX, INY, DEY */
   uint8_t op = ops[below(4)];
   uint32_t n = 1 + below(40), start;

   if (op == 0xe8 || op == 0xc8)
      n = (c.x8 ? 0x100 : 0x10000) - n;
   op == 0xe8 || op == 0xca ? ldx(n) : ldy(n);
   start = as.at;
   op3(0xaf, (c.sa1 ? 0x400000 : 0x7e4000) + below(0x7fff));
   op0(op);
   back(0xd0, start);
   *(op == 0xe8 || op == 0xca ? &c.x : &c.y) = 0;
}

static void loop(void)
{
   const DirectPage* page = direct_page();
   uint32_t counter = 0xf0 + (uint32_t) c.loops * 2, start;
   int32_t x, y;

   if (chance(20))
   {
      count();
      return;
   }
   if (!page || c.loops >= 4)
      return;
   lda(1 + below(chance(80) ? 6 : 60));
   op1(0x85, counter);
   c.x = c.y = -1;
   c.loops++;
   c.locked++;
   start = as.at;
   if (chance(30))
   {
      x = c.x;
      y = c.y;
      maybe();
      if (c.x != x)
         c.x = -1;
      if (c.y != y)
         c.y = -1;
   }
   some(1 + (int) below(8));
   op1(0xc6, counter); /* DEC */
   back(0xd0, start);
   c.locked--;
   c.loops--;
}

/* Push a few things, look at them and pull them again, in other sizes */
static void on_the_stack(void)
{
   int n = 0, i, before = c.pushed;

   for (i = 1 + (int) below(4); i > 0; i--)
      switch (below(8))
      {
      case 0:
      case 1:
         op0(0x48);
         n += c.m8 ? 1 : 2;
         break;
      case 2:
         op0(0xda);
         n += c.x8 ? 1 : 2;
         break;
      case 3:
         op0(0x5a);
         n += c.x8 ? 1 : 2;
         break;
      case 4:
         op2(0xf4, rnd() >> 16);
         n += 2;
         break;
      case 5:
         op1(0xd4, (uint32_t) direct(READ, 2));
         n += 2;
         break;
      case 6:
         op2(0x62, rnd() >> 16);
         n += 2;
         break;
      case 7:
      {
         static const uint8_t other[] = {0x08, 0x8b, 0x4b, 0x0b};
         uint8_t op = other[below(4)];
         op0(op);
         n += op == 0x0b ? 2 : 1;
         break;
      }
      }
   c.pushed = n;
   some((int) below(5));
   while (n > 0)
   {
      int m = c.m8 ? 1 : 2, x = c.x8 ? 1 : 2;
      uint32_t which = below(3);

      if (n < m && n < x)
      {
         op0(0x3b); /* TSC, INC A, TCS: both are 16 bits here */
         op0(0x1a);
         op0(0x1b);
         n--;
      }
      else if (which == 0 && n >= m)
      {
         op0(0x68);
         n -= m;
      }
      else if (which == 1 && n >= x)
      {
         op0(0xfa);
         c.x = -1;
         n -= x;
      }
      else if (which == 2 && n >= x)
      {
         op0(0x7a);
         c.y = -1;
         n -= x;
      }
      c.pushed = n;
      if (chance(20) && n > 0)
         some(1);
   }
   c.pushed = before;
}

/* Save a register on the stack, do something, and restore it */
static void saved(void)
{
   uint32_t what = below(3);
   int before = c.pushed;

   c.pushed = 0;
   if (what == 0)
   {
      op0(0x8b);
      some(1 + (int) below(3));
      op0(0xab);
   }
   else if (what == 1)
   {
      op0(0x0b);
      some(1 + (int) below(3));
      op0(0x2b);
   }
   else
   {
      bool m8 = c.m8, x8 = c.x8, m = chance(50), x = chance(50);

      op0(0x08);
      op1(0xe2, (m ? 0x20 : 0) | (x ? 0x10 : 0));
      op1(0xc2, (m ? 0 : 0x20) | (x ? 0 : 0x10));
      c.locked++;
      new_modes(m, x);
      some(1 + (int) below(5));
      op0(0x28);
      c.locked--;
      if (x && !x8)
         c.x = c.y = -1;
      new_modes(m8, x8);
      if (x8 && !x)
         c.x = c.y = -1;
   }
   c.pushed = before;
}

static void decimal(void)
{
   switch (below(3))
   {
   case 0:
      op0(0xf8);
      break;
   case 1:
      op1(0xe2, 0x08 | (byte() & (c.quiet ? 0xc3 : 0xc7)));
      break;
   case 2:
      load_flags(0x08);
      break;
   }
   some(1 + (int) below(4));
   if (chance(50))
      op0(0xd8);
   else
      op1(0xc2, 0x08);
}

static uint32_t some_bank(void)
{
   for (;;)
      switch (below(10))
      {
      case 0:
      case 1:
      case 2:
         return below(chance(70) ? 1 : 0x40) | (chance(30) ? 0x80 : 0);
      case 3:
      case 4:
         if (c.sa1)
            continue;
         return 0x7e;
      case 5:
         if (c.sa1)
            continue;
         return 0x7f;
      case 6:
      case 7:
         return kind == LOROM ? 0x70 + below(14) : kind == HIROM ? 0x30 + below(16) : 0x40 + below(2);
      case 8:
         return kind == HIROM ? 0xc0 + below(8) : below(16);
      case 9:
         if (c.sa1)
            return 0x60;
      }
}

static void data_bank(void)
{
   uint32_t bank = some_bank();

   switch (below(3))
   {
   case 0:
      if (c.m8)
      {
         lda(bank);
         op0(0x48);
         op0(0xab);
         break;
      }
      /* fall through */
   case 1:
      op2(0xf4, bank << 8 | byte());
      op0(0xab);
      op0(0xab);
      break;
   case 2:
      op0(0x4b);
      op0(0xab);
      bank = as.at >> 16;
      break;
   }
   c.db = bank;
}

static void set_direct_page(uint16_t d)
{
   if (chance(50))
   {
      op2(0xf4, d);
      op0(0x2b);
   }
   else
   {
      lda_16(d);
      op0(0x5b);
   }
   c.d = d;
}

static void other_direct_page(void)
{
   if (c.sa1)
      set_direct_page(sa1_pages[below(SA1_PAGES - 1)].d);
   else if (chance(25))
   {
      static const uint16_t special[] = {0x2100, 0xff80, 0x1f00, 0x0f00};
      set_direct_page(special[below(4)]);
   }
   else
      set_direct_page(main_pages[below(MAIN_PAGES - 1)].d);
}

static void block_move(void)
{
   uint32_t from = 0, to = 0, n;
   bool down = chance(50);
   int tries;

   set_modes(chance(20), chance(20));
   n = 1 + below(chance(80) ? 40 : 700);
   if (c.x8 && n > 200)
      n = 200;
   for (tries = 0;; tries++)
   {
      if (tries == 200)
         return;
      if (!pick(CHANGE, 1, -1, &to) || !pick(READ, 1, -1, &from))
         return;
      if (c.x8)
      {
         to &= 0xff00ff;
         from &= 0xff00ff;
      }
      /* the first and the last one, and nothing with side effects */
      if ((from & 0xffff) < 0x8000 && (from >> 16 & 0x7f) < 0x40 && !allowed(from, (int) n, CHANGE))
         continue;
      if (allowed(to, (int) n, CHANGE) && allowed(from, (int) n, READ))
         break;
   }
   if (down)
   {
      from += n - 1;
      to += n - 1;
   }
   ldx(from);
   ldy(to);
   lda_16(n - 1);
   op2(down ? 0x44 : 0x54, (from >> 16) << 8 | to >> 16);
   step(&c.x, down ? -(int32_t) n : (int32_t) n);
   step(&c.y, down ? -(int32_t) n : (int32_t) n);
   c.db = to >> 16;
}

static void subroutine(void)
{
   Piece here, body;
   Context caller = c;
   uint32_t how = below(3), size = 420;
   int chunk = as.chunk;

   if (how == 2)
      chunk = any_chunk(size);
   else if (!fits(chunk, size + 2 + 24))
      return;
   if (how == 1)
   {
      Piece table = piece(chunk, 2, as.base);
      uint32_t x = known(true, chance(50) ? 0xff : 0xffff);

      body = piece(chunk, size, as.base);
      table.p[0] = (uint8_t) body.at;
      table.p[1] = (uint8_t) (body.at >> 8);
      op2(0xfc, table.at - x);
      caller = c;
   }
   else
   {
      body = piece(chunk, size, chunk == as.chunk ? as.base : chunk_address(chunk));
      if (how == 0)
         op2(0x20, body.at);
      else
         op3(0x22, body.at);
   }
   here = as;
   as = body;
   c.pushed = 0;
   c.depth++;
   if (c.locked)
      some((int) below(5));
   else
   {
      block((int) below(5));
      if ((as.at ^ body.at) >> 16 && how != 2)
      {
         /* It went to another bank: RTS has to come from the first one */
         go(piece(chunk, 24, body.base));
      }
   }
   op0(how == 2 ? 0x6b : 0x60);
   as = here;
   /* The modes, the bank and the direct page are what the subroutine left */
   c.pushed = caller.pushed;
   c.depth = caller.depth;
}

/* ---- DMA and the picture ---- */

static void dma_channel(uint32_t channel, uint32_t control, uint32_t reg, uint32_t address, uint32_t count)
{
   uint32_t base = 0x4300 | channel << 4;

   poke(base, control);
   poke(base + 1, reg);
   poke(base + 2, address);
   poke(base + 3, address >> 8);
   poke(base + 4, address >> 16);
   poke(base + 5, count);
   poke(base + 6, count >> 8);
}

static void dma(void)
{
   uint32_t channel = below(4), n = 1 + below(chance(80) ? 0x80 : 0x500), address = 0, to = 0;
   uint32_t control = below(8) | (chance(15) ? 0x08 : 0) | (chance(15) ? 0x10 : 0);
   int tries;

   room(120);
   if (chance(70)) /* to the PPU or the port to the WRAM */
   {
      static const uint8_t regs[] = {0x18, 0x18, 0x19, 0x04, 0x22, 0x80, 0x0d, 0x11, 0x80};
      uint32_t reg = regs[below(sizeof(regs))];

      for (tries = 0;; tries++)
      {
         if (tries == 100 || !pick(READ, 1, -1, &address))
            return;
         if (((address >> 16) & 0x7f) < 0x40 && (address & 0xffff) < 0x8000 && !allowed(address, 1, CHANGE))
            continue; /* registers */
         if (reg == 0x80 && (((address >> 16) & 0x7e) == 0x7e || (((address >> 16) & 0x7f) < 0x40 && (address & 0xffff) < 0x2000)))
            continue;
         if (allowed(address, (int) n, READ) && (!(control & 0x10) || allowed(address - n, (int) n, READ)))
            break;
      }
      if (reg == 0x80)
      {
         do
            to = 0x4000 + below(0x1c000 - n);
         while (to >= 0xc000 - n && to < 0x10000);
         poke(0x2181, to);
         poke(0x2182, to >> 8);
         poke(0x2183, to >> 16);
         control &= 0x18;
      }
      dma_channel(channel, control, reg, address, n);
   }
   else /* back from there */
   {
      static const uint8_t regs[] = {0x39, 0x3b, 0x38, 0x3a};

      for (tries = 0;; tries++)
      {
         if (tries == 100 || !pick(CHANGE, 1, -1, &address))
            return;
         if (allowed(address, (int) n, CHANGE) && (!(control & 0x10) || allowed(address - n, (int) n, CHANGE)))
            break;
      }
      dma_channel(channel, control | 0x80, regs[below(4)], address, n);
   }
   poke(0x420b, 1u << channel);
}

static uint32_t hdma_table(void)
{
   Piece table = piece(any_chunk(200), 200, 0);
   int i;

   for (i = 0; i < 196; i++)
      table.p[i] = i > 1 && chance(25) ? table.p[i - 1 - below(2)] : chance(30) ? byte() : (uint8_t) below(32);
   return chunk_address(table.chunk) + (uint32_t) (table.p - rom) % CHUNK_SIZE;
}

/* H-DMA has channels 4 to 7. It may be switched on in the middle of a picture,
 * so the registers with its state need to have good values too. And the bank
 * of its table may change then, so tables are only where all of the banks have
 * memory. */
static void hdma(void)
{
   static const uint8_t regs[] = {0x00, 0x05, 0x07, 0x0b, 0x0d, 0x0d, 0x0f, 0x11, 0x13, 0x1a, 0x1b, 0x1c, 0x1d, 0x1f, 0x21, 0x23, 0x26, 0x28, 0x2a, 0x2c, 0x2e, 0x31, 0x32, 0x32, 0x80, 0xff};
   static const uint8_t reach[] = {1, 2, 1, 2, 4, 2, 1, 2};
   uint32_t channel = 4 + below(4), base = 0x4300 | channel << 4, control, reg, address = 0, bank;

   room(160);
   if (chance(25))
   {
      poke(0x420c, chance(50) ? 0 : byte() & 0xf0);
      return;
   }
   if (chance(70))
      address = hdma_table();
   else if (kind != SA1 && chance(50)) /* registers, or nothing at all */
      address = below(0x40) << 16 | (0x2000 + below(0x4000));
   else if (pick(CHANGE, 1, chance(50) ? 0x7e : 0x7f, &address))
      address |= 0x8000;
   else
      return;
   do /* not $2133: if the height of the picture changes all the time, it may
       * have no end. With $21ff, it can get to the SA-1's registers. */
   {
      control = below(8);
      reg = regs[below(sizeof(regs))];
   } while ((reg <= 0x33 && reg + reach[control] > 0x33) || (reg == 0x80 && control) || (reg == 0xff && kind != SA1));
   if (chance(40))
   {
      control |= 0x40;
      bank = chance(50) ? 0x7e + below(2) : kind == HIROM ? 0xc0 + below(8) : 0x7e;
      poke(base + 7, bank);
   }
   if (kind == SA1)
      poke(0x420c, 0); /* or else it could see half of the new address, and nothing may be there */
   poke(base, control);
   poke(base + 1, reg);
   poke(base + 2, address);
   poke(base + 3, address >> 8);
   poke(base + 4, address >> 16);
   poke(base + 8, address);
   poke(base + 9, address >> 8);
   poke(0x420c, 1u << channel | (chance(30) ? byte() & 0xf0 : 0));
}

/* If $4200 allows the NMI in the middle of the V-blank, the core lets it come
 * hundreds of instructions later: also if it's forbidden again by then. Only
 * some cartridges have that, because it's no good where an NMI does harm.
 * For the others the V-blank's flag gets cleared first. */
static void nmi_on(void)
{
   if (!late_nmi && (c.nmitimen & 0x80))
      peek(0x4210);
   poke(0x4200, c.nmitimen);
}

/* When the interrupts come */
static void interrupts(void)
{
   uint32_t h = below(chance(90) ? 341 : 512), v = below(chance(90) ? 262 : 512);

   room(80);
   poke(0x4207, h);
   poke(0x4208, h >> 8);
   poke(0x4209, v);
   poke(0x420a, v >> 8);
   c.nmitimen = (uint8_t) ((chance(85) ? 0x80 : 0) | (chance(50) ? below(4) << 4 : 0) | below(2));
   nmi_on();
}

static void registers_and_ports(void)
{
   switch (below(c.handler ? 6 : 8))
   {
   case 0: /* the sound CPU's ports */
      poke(0x2141 + below(3), byte());
      break;
   case 1:
      peek(0x2140 + below(3));
      break;
   case 2: /* the port to the WRAM */
   {
      uint32_t to = 0x14000 + below(0x8000);
      int n = 1 + (int) below(4);

      poke(0x2181, to);
      poke(0x2182, to >> 8);
      poke(0x2183, to >> 16);
      while (n-- > 0)
         if (chance(50))
            peek(0x2180);
         else
            poke(0x2180, byte());
      break;
   }
   case 3: /* where the picture is */
      peek(0x2137);
      peek(0x213c + below(2));
      peek(0x213f);
      break;
   case 4:
      peek(0x4210 + below(3));
      break;
   case 5: /* video memory */
      poke(0x2116, byte());
      poke(0x2118, byte());
      peek(0x2139);
      break;
   case 6: /* the speed of the ROM */
      poke(0x420d, below(2));
      break;
   case 7:
      interrupts();
      break;
   }
}

/* ---- waiting ---- */

/* Where the interrupts tell the main program that they have been there. The
 * other flags are between the CPUs. */
#define NMI_FLAG_AT   0x00f8
#define ROUNDS_AT     0x00fa /* how often the main program went through */
#define TO_MAIN       0x32f0
#define TO_SA1        0x32f2
/* Subroutines that wait until a byte in their own code is not zero anymore:
 * the operand of LDA #0 */
#define WRAM_WAIT     0x0740 /* an NMI does that, */
#define IRAM_WAIT     0x3501 /* the SA-1, */
#define SA1_WAIT      0x3507 /* and the main CPU */
/* What's in bank $f0, if the NMI switches between two */
#define BANK_AT       0x0746
/* Flags in the BW-RAM, for a CPU that looks at them through its window: one in
 * block 6 and one in block 7, and what the window's address is */
#define IN_WINDOW(sa1)          (0x7ff0 + (sa1) * 2)
#define WINDOW_FLAG(sa1, block) (0x40c000 + ((block) - 6) * 0x2000 + 0x1ff0 + (sa1) * 2)

static void self_wait_code(uint32_t at)
{
   static const uint8_t code[] = {0xa9, 0x00, 0xf0, 0xfc, 0x6b}; /* LDA #0, BEQ, RTL */
   uint32_t i;

   for (i = 0; i < sizeof(code); i++)
      poke(at + i, code[i]);
   mark(at);
   mark(at + 2);
   mark(at + 4);
}

/* The main CPU may ask the SA-1 for what it's about to wait for */
static void ask(void)
{
   if (kind == SA1 && !c.sa1 && chance(50))
      poke(TO_SA1, 1 + below(255));
}

/* With the same registers as always, a loop is a known one */
static void set_direct_page(uint16_t d);

static void same_registers(void)
{
   if (chance(40))
      return;
   if (!c.wraps && !c.locked && chance(50))
   {
      op2(0xf4, 0); /* PEA, and PLB twice */
      op0(0xab);
      op0(0xab);
      c.db = 0;
      set_direct_page(c.sa1 ? sa1_pages[0].d : main_pages[0].d);
   }
   set_modes(false, false);
   lda(0);
   ldx(0);
   ldy(0);
   op1(0xc2, 0xc3); /* REP: N, V, Z and C */
}

static void self_wait(uint32_t at)
{
   same_registers();
   set_modes(true, c.x8);
   poke(at + 1, 0);
   if (at == IRAM_WAIT)
      ask();
   op3(0x22, at);
}

/* The same loop looks at one block of the BW-RAM or at another */
static void wait_window(void)
{
   uint32_t block = 6 + below(2);

   if (!window_code[c.sa1])
   {
      Piece sub = piece(any_chunk(7), 7, 0x8000), here = as;

      sub.at = chunk_address(sub.chunk) + (uint32_t) (sub.p - rom) % CHUNK_SIZE;
      window_code[c.sa1] = sub.at;
      as = sub;
      op3(0xaf, IN_WINDOW(c.sa1));
      op1(0xf0, 0xfa);
      op0(0x6b);
      as = here;
   }
   same_registers();
   set_modes(true, c.x8);
   poke(c.sa1 ? 0x2225 : 0x2224, block);
   if (chance(70))
      poke(WINDOW_FLAG(c.sa1, block), 0);
   if (chance(50))
      poke(WINDOW_FLAG(c.sa1, 13 - block), 0);
   ask();
   op3(0x22, window_code[c.sa1]);
}

/* Read a flag, so that the Z flag tells if it's zero */
static void look(uint32_t flag, bool shorter)
{
   if (shorter && !c.m8)
      op3(0xaf, flag);
   else if (system_bank() && chance(80))
      op2(chance(80) ? 0xad : 0x2c, flag);
   else
      op3(0xaf, flag);
}

static void filler(int n)
{
   while (n-- > 0)
      switch (below(8))
      {
      case 7:
         op0(0x08);
         op0(0x28);
         break;
      case 0:
         op0(0xea);
         break;
      case 1:
         op0(0xb8);
         break;
      case 2:
         load(0x29, 0xffff, !c.m8);
         break;
      case 3:
         load(0x09, 0, !c.m8);
         break;
      case 4:
         op0(0xeb);
         op0(0xeb);
         break;
      case 5:
         op1(0xd0, 0);
         break;
      case 6:
         load(0x49, 0, !c.m8);
         break;
      }
}

/* A loop until a byte is different */
static void wait_for_change(uint32_t at)
{
   uint32_t start;
   bool near_ = system_bank() && chance(80);

   near_ ? op2(0xad, at) : op3(0xaf, at);
   start = as.at;
   near_ ? op2(0xcd, at) : op3(0xcf, at);
   back(0xf0, start);
}

/* A loop until a flag is set */
static void wait_for_flag(uint32_t flag, bool clear)
{
   uint32_t start;
   uint32_t how = below(12);
   int long_loop = chance(10) ? 14 : (int) below(4), i;

   set_modes(chance(70), chance(50));
   if (clear)
   {
      if (system_bank())
         op2(0x9c, flag);
      else
      {
         lda(0);
         op3(0x8f, flag);
      }
   }
   if (flag == TO_MAIN)
      ask();
   if (how == 6)
   {
      wait_for_change(flag);
      return;
   }
   start = as.at;
   if (how == 1 && direct_page())
      op1(0xe6, 0xf6); /* INC: so it's no wait loop */
   if (how == 7 && direct_page()) /* INC, DEC: this isn't either */
   {
      op1(0xe6, 0xf6);
      op1(0xc6, 0xf6);
   }
   if (how == 8) /* it looks at more than 12 bytes */
      for (i = c.m8 ? 13 : 7; i > 0; i--)
         op3(0xaf, (c.sa1 ? 0x400000 : 0x7e4000) + below(0x7fff));
   if (how == 9 && kind == SA1) /* at one that changes */
      peek(0x3100 + below(0xf0));
   if (how >= 10 && !c.quiet)
      forbid_irq();
   if (how == 2)
   {
      /* a subroutine that does nothing */
      Piece sub = fits(as.chunk, 2) ? piece(as.chunk, 2, as.base) : as;
      if (sub.p != as.p)
      {
         sub.p[0] = chance(50) ? 0x60 : 0xea;
         sub.p[1] = 0x60;
         mark(sub.at);
         mark(sub.at + 1);
         op2(0x20, sub.at);
      }
   }
   if (how == 3 && !c.sa1 && (c.nmitimen & 0x80))
      op0(0xcb);
   if (how == 4) /* the value it has already */
   {
      peek(0x4212);
      if (c.sa1)
         op0(0xea);
   }
   look(flag, true);
   if (how >= 10 && !c.quiet)
      allow_irq();
   filler(how == 8 ? 0 : long_loop);
   if (how == 5 && !c.sa1)
      op1(chance(50) ? 0x42 : 0xdb, 0); /* these wait for the next event here */
   if (how == 5 && !c.sa1)
      look(flag, true);
   back(0xf0, start);
}

static void interrupts_off(void);
static void interrupts_on(void);

/* Count a few lines by the H-blank's flag, while the timer's events come in
 * between: they're no interrupts now */
static void count_lines(void)
{
   uint32_t first, start;
   bool in_blank = chance(50);

   if (!system_bank())
      return;
   interrupts_off();
   poke(0x4207, 30 + below(230));
   poke(0x4208, 0);
   poke(0x4200, 0x10);
   set_modes(true, c.x8);
   ldx(2 + below(20));
   first = as.at;
   op2(0x2c, 0x4212);
   back(in_blank ? 0x50 : 0x70, first);
   if (chance(30))
      some(1);
   start = as.at;
   op2(0x2c, 0x4212);
   filler((int) below(2));
   back(in_blank ? 0x70 : 0x50, start);
   op0(0xca);
   back(0xd0, first);
   c.x = 0;
   peek(0x4211);
   interrupts_on();
}

static void wait_main(void)
{
   uint32_t start;

   room(300);
   switch (below(kind == SA1 ? 20 : 10))
   {
   case 0: /* for a line or the vertical blank */
   case 17:
   case 18:
   case 19:
   {
      static const uint8_t bits[] = {0x80, 0x40, 0x80, 0xc0};
      uint8_t bit = bits[below(4)];

      set_modes(true, c.x8);
      ask();
      start = as.at;
      if (bit == 0x80 && system_bank() && chance(50))
      {
         op2(0x2c, 0x4212);
         back(chance(50) ? 0x10 : 0x30, start);
      }
      else if (bit == 0x40 && system_bank() && chance(50))
      {
         op2(0x2c, 0x4212);
         back(chance(50) ? 0x50 : 0x70, start);
      }
      else
      {
         peek(0x4212);
         op1(0x29, bit);
         back(chance(50) ? 0xd0 : 0xf0, start);
      }
      break;
   }
   case 1:
   case 2:
      if (!(c.nmitimen & 0x80))
         break;
      wait_for_flag(NMI_FLAG_AT, true);
      break;
   case 3: /* the NMI's own flag, with the interrupt off */
   {
      poke(0x4200, c.nmitimen & 0x31);
      start = as.at;
      peek(0x4210);
      back(0x10, start);
      poke(0x4200, c.nmitimen);
      break;
   }
   case 4: /* an interrupt */
      if (c.nmitimen & 0xb0)
         op0(0xcb);
      break;
   case 5: /* the IRQ's flag, with the interrupt masked */
      if (!(c.nmitimen & 0x30))
         break;
      set_modes(true, c.x8);
      forbid_irq();
      start = as.at;
      peek(0x4211);
      back(0x10, start);
      if (chance(70))
         allow_irq();
      break;
   case 6: /* the sound CPU's answer */
   {
      uint32_t value = byte();

      if (!sound_program)
         break;
      poke(0x2140, value);
      if (!system_bank())
         break;
      start = as.at;
      if (chance(50))
         op2(0xcd, 0x2140);
      else
      {
         op2(0xad, 0x2140);
         op1(0xc9, value);
      }
      back(0xd0, start);
      break;
   }
   case 7:
      op1(chance(50) ? 0x42 : 0xdb, 0);
      break;
   case 8:
      count_lines();
      break;
   case 9:
      if (c.nmitimen & 0x80)
         self_wait(WRAM_WAIT);
      break;
   case 10:
   case 11:
   case 12: /* the SA-1 */
      wait_for_flag(TO_MAIN, true);
      break;
   case 13:
      self_wait(IRAM_WAIT);
      break;
   case 14:
      wait_window();
      break;
   case 15: /* another bank of the ROM */
   {
      uint32_t at;

      if (!bank_switch || !(c.nmitimen & 0x80))
         break;
      do
         at = below(0x10000);
      while (!rom[at]);
      set_modes(true, c.x8);
      op3(0xaf, 0xf00000 | at);
      start = as.at;
      op3(0xcf, 0xf00000 | at);
      back(0xf0, start);
      break;
   }
   case 16: /* a message from it */
      set_modes(true, c.x8);
      poke(0x2202, 0x80);
      ask();
      start = as.at;
      if (system_bank() && chance(50))
         op2(0x2c, 0x2300);
      else
         peek(0x2300);
      filler((int) below(3));
      if (chance(50))
         back(0x10, start);
      else
      {
         op0(0xea);
         peek(0x2300);
         back(0x10, start);
      }
      break;
   }
}

/* The SA-1 has been asked for something. The answer may take a while. */
static void answer(void)
{
   uint32_t start;

   if (chance(50))
      some((int) below(6));
   if (chance(50))
   {
      set_modes(c.m8, true);
      ldx(1 + below(255));
      start = as.at;
      if (chance(50))
         op0(0xea);
      op0(0xca);
      back(0xd0, start);
      c.x = 0;
   }
   switch (below(5))
   {
   case 0:
      poke(TO_MAIN, 1 + below(255));
      break;
   case 1:
      poke(IRAM_WAIT + 1, 1 + below(255));
      break;
   case 2:
      poke(WINDOW_FLAG(false, 6 + below(2)), 1 + below(255));
      break;
   default:
      poke(0x2209, 0x80 | below(8) << 4 | below(16));
      break;
   }
}

static void wait_sa1(void)
{
   uint32_t start;

   room(300);
   switch (below(shared_stack ? 8 : 6))
   {
   case 6:
   case 7: /* the main CPU's stack: only an interrupt or a subroutine changes it */
      set_modes(true, c.x8);
      wait_for_change(chance(70) ? 0x31b8 + below(8) : 0x3180 + below(0x40));
      break;
   case 4:
      self_wait(SA1_WAIT);
      break;
   case 5:
      wait_window();
      break;
   case 0:
   case 1: /* the main CPU */
      wait_for_flag(TO_SA1, true);
      if (chance(70))
         answer();
      break;
   case 2: /* a message */
      set_modes(true, c.x8);
      forbid_irq();
      poke(0x220b, 0x80);
      start = as.at;
      peek(0x2301);
      back(0x10, start);
      allow_irq();
      break;
   case 3:
      if (chance(90))
         op0(0xcb);
      else /* these stop it: only an interrupt can start it again */
         op1(chance(50) ? 0x42 : 0xdb, 0);
      break;
   }
}

/* What the CPUs do for each other */
static void tell(void)
{
   room(60);
   if (c.sa1)
      switch (below(7))
      {
      case 0:
         poke(TO_MAIN, 1 + below(255));
         break;
      case 1:
         switch (below(3))
         {
         case 0: /* as the second byte of a word */
            if (c.locked)
               break;
            set_modes(false, c.x8);
            lda((1 + below(255)) << 8 | byte());
            op3(0x8f, TO_MAIN - 1);
            break;
         case 1:
            poke(IRAM_WAIT + 1, 1 + below(255));
            break;
         case 2:
            poke(WINDOW_FLAG(false, 6 + below(2)), 1 + below(255));
            break;
         }
         break;
      case 2: /* a message, maybe with an interrupt */
         poke(0x2209, 0x80 | below(8) << 4 | below(16));
         break;
      case 3: /* bits 4 to 6: which vectors the main CPU takes */
         poke(0x2209, below(128));
         break;
      case 4:
         poke(0x2225, chance(15) ? 0x80 | below(8) : below(8));
         break;
      case 5: /* its DMA: from BW-RAM to I-RAM, or back, or from ROM */
      {
         static const uint8_t modes[] = {0x80, 0x81, 0x84, 0x85};
         uint32_t mode = modes[below(4)], from = 0x400000 + below(0x8000), to = 0x3200 + below(0x50);
         uint32_t n = 1 + below(0xa0);

         room(120);
         if (!(mode & 1))
            from = chunk_address((int) below(CHUNKS)) + below(0x4000);
         if (mode & 4)
            to = 0x400000 + below(0x8000);
         poke(0x2230, mode);
         poke(0x2238, n);
         poke(0x2239, n >> 8);
         poke(0x2232, from);
         poke(0x2233, from >> 8);
         poke(0x2234, from >> 16);
         poke(0x2235, to);
         if (mode & 4)
         {
            poke(0x2236, to >> 8);
            poke(0x2237, to >> 16);
         }
         else
            poke(0x2236, to >> 8);
         break;
      }
      case 6:
         poke(0x2258, byte() & 0x8f);
         poke(0x2259, byte());
         poke(0x225a, 0x80 | byte());
         poke(0x225b, chance(50) ? 0xc0 : below(CHUNKS));
         peek(0x230c);
         break;
      }
   else
      switch (below(7))
      {
      case 0:
         poke(TO_SA1, 1 + below(255));
         break;
      case 1:
         if (chance(50))
            poke(SA1_WAIT + 1, 1 + below(255));
         else
            poke(WINDOW_FLAG(true, 6 + below(2)), 1 + below(255));
         break;
      case 2:
         poke(0x2200, 0x80 | below(16));
         break;
      case 3:
         poke(0x2201, chance(50) ? 0x80 : 0);
         break;
      case 4:
         poke(0x2224, below(8));
         break;
      case 5:
         poke(0x2202, 0x80);
         break;
      case 6: /* what's in banks $20 to $3f or $a0 to $bf: no code */
         poke(chance(50) ? 0x2221 : 0x2223, chance(50) ? 0x80 | below(4) : below(4));
         break;
      }
}

/* ---- special places ---- */

/* Copy a subroutine to RAM and call it */
static void code_in_ram(void)
{
   uint32_t* next = c.sa1 || (kind == SA1 && chance(50)) ? &sa1_code : &ram_code;
   uint32_t end = next == &sa1_code ? sa1_code_end : ram_code_end;
   uint32_t from, n, to = *next;
   Piece here, body;
   int chunk;

   if (*next + 170 > end)
      return;
   chunk = any_chunk(170);
   body = piece(chunk, 170, chunk_address(chunk));
   from = body.at;
   set_modes(chance(50), chance(50));

   /* the subroutine */
   {
      Context caller = c;

      here = as;
      as = body;
      as.at = to;
      c.pushed = 0;
      c.locked++;
      c.x = c.y = -1;
      c.db = to >> 16;
      if (!c.sa1 && chance(40) && !c.handler)
      {
         /* a wait loop there: only for what's sure to come */
         uint32_t start = as.at;

         if (c.m8)
         {
            peek(0x4212);
            back(chance(50) ? 0x10 : 0x30, start);
         }
      }
      some(1 + (int) below(6));
      if (chance(30))
         maybe();
      op0(0x6b);
      n = (uint32_t) (170 - as.left);
      body = as;
      as = here;
      c = caller;
   }
   *next += n;

   room(60);
   {
      bool m8 = c.m8, x8 = c.x8;

      set_modes(false, false);
      ldx(from);
      ldy(to);
      lda(n - 1);
      op2(0x54, (from >> 16) << 8 | to >> 16);
      c.db = to >> 16;
      c.x = c.y = -1;
      set_modes(m8, x8);
      c.x = c.y = -1;
   }
   op3(0x22, to);
}

/* No interrupts for a while. The last one may still be on its way. */
static void interrupts_off(void)
{
   if (!c.sa1)
      poke(0x4200, 0);
   op0(0x78);
   op0(0xea);
   op0(0xea);
   op0(0xea);
   op0(0xea);
   c.quiet = true;
}

static void interrupts_on(void)
{
   c.quiet = false;
   allow_irq();
   if (!c.sa1)
      nmi_on();
}

static void set_stack(uint16_t s)
{
   if (chance(50))
   {
      if (c.x8 && s > 0xff)
         set_modes(c.m8, false);
      ldx(s);
      op0(0x9a);
   }
   else
   {
      lda_16(s);
      op0(0x1b);
   }
}

/* Another place for the stack. Around the start of the RAM there's no room
 * for an interrupt, in the direct page neither, and where there's no memory
 * even less. */
static void other_stack(void)
{
   if (c.depth || c.handler)
      return;
   room(120);
   if (!c.sa1 && !late_nmi && chance(50))
   {
      interrupts_off();
      set_modes(chance(50), chance(50));
      if (kind != SA1 && chance(40))
         set_stack((uint16_t) ((chance(50) ? 0x4410 : 0x5010) + below(0x3e0)));
      else
         set_stack((uint16_t) (chance(50) ? below(5) : 0x20 + below(0x90)));
      c.wraps = true;
      on_the_stack();
      c.wraps = false;
      set_stack(c.s);
      interrupts_on();
      return;
   }
   c.s = c.sa1 ? (uint16_t) (0x37ff - below(0x40)) : shared_stack ? (uint16_t) (0x31bf - below(16)) : (uint16_t) (0x1fff - below(0x300));
   set_stack(c.s);
}

/* Writes through a pointer that's across the end of a block of 4 KB */
static void pointer_at_the_edge(void)
{
   static const uint8_t ops[] = {0x92, 0x91, 0x87, 0x97, 0x81, 0xd4};
   uint32_t op = ops[below(6)], ea, y = 0;
   int size = c.m8 ? 1 : 2, i, x = 0;

   if (c.depth || c.handler || c.sa1 || late_nmi || !pick(CHANGE, size, op == 0x87 || op == 0x97 ? -1 : (int32_t) c.db, &ea))
      return;
   room(140);
   interrupts_off(); /* the handlers write there, too */
   set_direct_page(0x0f00);
   if (op == 0x91 || op == 0x97)
      y = known(false, (ea & 0xffff) < 0xff ? ea & 0xffff : 0xff);
   if (op == 0x81)
      x = (int) known(true, 0xc0);
   for (i = 0; i < 3; i++)
      poke(0x0fff + (uint32_t) i, (ea - y) >> i * 8);
   set_modes(size == 1, c.x8);
   op1((uint8_t) op, (uint32_t) (0xff - x));
   if (op == 0xd4)
   {
      if (c.x8)
         op0(0xfa);
      op0(0xfa); /* PLX */
      c.x = -1;
   }
   if (kind != SA1 && chance(50))
      peek(0x4380 + below(0x80)); /* there's nothing */
   set_direct_page(main_pages[below(MAIN_PAGES - 1)].d);
   interrupts_on();
}

static void software_interrupt(void)
{
   op0(chance(50) ? 0x00 : 0x02);
   op0(0xea); /* in emulation mode the core comes back to this byte */
}

/* The 8-bit CPU's mode: the flags M and X stay set, and the stack in page 1.
 * An interrupt doesn't save the program bank there, so there are none or it
 * all stays in bank 0. The SA-1's vectors are for both modes, but the handlers
 * aren't. */
static void emulation_mode(void)
{
   int n = 1 + (int) below(12);
   bool quiet;

   if (c.depth || c.handler)
      return;
   room(420);
   quiet = chance(70) || kind == SA1 || (as.at >> 16) != 0;
   if (quiet && late_nmi && !c.sa1)
      return;
   if (quiet)
      interrupts_off();
   set_modes(chance(50), chance(50));
   set_stack((uint16_t) (c.sa1 ? 0x1ff - below(8) : 0x1ff - below(0x80)));
   op0(0x38);
   op0(0xfb);
   new_modes(true, true);
   c.x = c.y = -1;
   c.emulation = true;
   c.locked++;
   while (n-- > 0 && as.left > 240)
   {
      uint32_t what = below(100);

      if (what < 60)
         simple();
      else if (what < 70)
         maybe();
      else if (what < 77)
         loop();
      else if (what < 84)
         on_the_stack();
      else if (what < 88)
         block_move();
      else if (what < 91)
         data_bank();
      else if (what < 94)
         other_direct_page();
      else if (what < 97)
      {
         if ((as.at >> 16) == 0)
            software_interrupt();
      }
      else if (quiet)
         subroutine();
   }
   c.locked--;
   c.emulation = false;
   op0(0x18);
   op0(0xfb);
   set_modes(false, false);
   set_stack(c.s);
   if (quiet)
      interrupts_on();
}

/* ---- programs ---- */

static void anything(void)
{
   uint32_t n = below(100);

   room(100);
   if (n < 45)
      some(1 + (int) below(6));
   else if (n < 53)
      maybe();
   else if (n < 58)
      loop();
   else if (n < 63)
      on_the_stack();
   else if (n < 67)
      saved();
   else if (n < 72)
      set_modes(chance(50), chance(50));
   else if (n < 74)
      data_bank();
   else if (n < 76)
      other_direct_page();
   else if (n < 78)
      block_move();
   else if (n < 82)
   {
      if (c.depth < 3)
         subroutine();
   }
   else if (n < 84)
      arithmetic();
   else if (n < 85)
      decimal();
   else if (n < 86)
      software_interrupt();
   else if (n < 89)
   {
      if (!c.sa1)
         registers_and_ports();
   }
   else if (n < 91)
   {
      if (kind == SA1)
         tell();
   }
   else if (c.handler)
      return;
   else if (n < 92)
   {
      if (!c.sa1)
         dma();
   }
   else if (n < 93)
   {
      if (!c.sa1)
         hdma();
   }
   else if (n < 95)
      code_in_ram();
   else if (n < 96)
      emulation_mode();
   else if (n < 97)
   {
      if (chance(70))
         other_stack();
      else
         pointer_at_the_edge();
   }
   else if (n < 98)
   {
      if (!c.sa1)
         interrupts();
   }
   else if (c.sa1)
      wait_sa1();
   else
      wait_main();
}

static void block(int n)
{
   while (n-- > 0)
      anything();
}

static void vector(uint32_t at, uint32_t address)
{
   uint8_t* p = rom + zero_chunk * CHUNK_SIZE + at - 0x8000;

   p[0] = (uint8_t) address;
   p[1] = (uint8_t) (address >> 8);
}

/* A new program in bank 0. Returns its address. */
static uint32_t start_program(int size)
{
   as = piece(zero_chunk, (uint32_t) size, 0x8000);
   return as.at;
}

/* The handler for an interrupt, with "n" things to do */
static uint32_t handler(bool nmi, int n)
{
   uint32_t address = start_program(500);
   Context before = c;

   c.handler = c.quiet = true;
   c.m8 = c.x8 = false;
   c.x = c.y = -1;
   c.depth = 1;
   c.pushed = 0;
   op1(0xc2, 0x30);
   op0(0x48);
   op0(0xda);
   op0(0x5a);
   op0(0x0b);
   op0(0x8b);
   set_direct_page(c.sa1 ? sa1_pages[SA1_PAGES - 1].d : main_pages[MAIN_PAGES - 1].d);
   op2(0xf4, 0);
   op0(0xab);
   op0(0xab);
   c.db = 0;
   if (c.sa1)
   {
      poke(0x220b, 0xf0);
      if (chance(70))
         poke(TO_MAIN, 1);
      if (chance(70))
         poke(IRAM_WAIT + 1, 1);
      if (chance(70))
         poke(WINDOW_FLAG(false, 6 + below(2)), 1);
      if (chance(40))
         poke(0x2209, 0x80 | below(8) << 4 | below(16));
   }
   else
   {
      peek(nmi ? 0x4210 : 0x4211);
      if (nmi)
      {
         op2(0xee, NMI_FLAG_AT);
         poke(WRAM_WAIT + 1, 1 + below(255));
         if (bank_switch)
         {
            op2(0xad, BANK_AT); /* A has 8 bits now */
            op1(0x49, 0x01);
            op2(0x8d, BANK_AT);
            op2(0x8d, 0x2223);
         }
         if (kind == SA1)
         {
            poke(TO_SA1, 1);
            poke(SA1_WAIT + 1, 1);
            poke(WINDOW_FLAG(true, 6), 1);
            poke(WINDOW_FLAG(true, 7), 1);
            if (chance(60))
               poke(0x2200, 0x80 | below(16));
         }
      }
      else if (kind == SA1)
         poke(0x2202, 0xa0);
   }
   block(n);
   room(20);
   op0(0xab);
   op0(0x2b);
   op1(0xc2, 0x30);
   op0(0x7a);
   op0(0xfa);
   op0(0x68);
   op0(0x40);
   c = before;
   return address;
}

/* For BRK and COP, and for emulation mode */
static uint32_t small_handler(bool native, uint32_t acknowledge)
{
   uint32_t address = start_program(40);
   Context before = c;

   c.m8 = c.x8 = true;
   if (native)
   {
      op0(0x08);
      op1(0xe2, 0x20);
   }
   op0(0x48);
   if (acknowledge)
      op3(0xaf, acknowledge);
   op3(0xaf, 0x7f0000 | rnd() >> 16);
   op0(0x68);
   if (native)
      op0(0x28);
   op0(0x40);
   c = before;
   return address;
}

/* The tables of pointers go to RAM first */
static void pointers(void)
{
   DirectPage* pages = c.sa1 ? sa1_pages : main_pages;
   int i, j, n = c.sa1 ? SA1_PAGES : MAIN_PAGES;

   for (i = 0; i < n; i++)
   {
      Piece table = piece(zero_chunk, 48, 0x8000);

      for (j = 0; j < 16; j++)
      {
         uint32_t address = 0;

         /* the start of a bank is good with any index */
         if (!pick(chance(80) ? CHANGE : READ, 2, -1, &address))
            address = 0x7f0000;
         if (!c.sa1 && chance(20))
            address = 0x7f0000 | (address & 0xff);
         pages[i].pointer[j] = address;
         table.p[j * 3] = (uint8_t) address;
         table.p[j * 3 + 1] = (uint8_t) (address >> 8);
         table.p[j * 3 + 2] = (uint8_t) (address >> 16);
      }
      ldx(table.at);
      ldy(pages[i].d + 0xc0u);
      lda(47);
      op2(0x54, 0);
   }
}

/* The first values of the DMA registers: H-DMA channels with good tables */
static void dma_registers(void)
{
   Piece values = piece(zero_chunk, 0x80, 0x8000);
   uint32_t i;

   memset(values.p, 0, 0x80);
   for (i = 4; i < 8; i++)
   {
      uint8_t* p = values.p + i * 16;
      uint32_t address = hdma_table();

      p[1] = 0x21;
      p[2] = p[8] = (uint8_t) address;
      p[3] = p[9] = (uint8_t) (address >> 8);
      p[4] = (uint8_t) (address >> 16);
      p[7] = 0x7e;
   }
   ldx(values.at);
   ldy(0x4300);
   lda(0x7f);
   op2(0x54, 0);
}

/* The usual way to give the sound CPU a program */
static void start_sound(void)
{
   uint8_t code[] =
   {
      0xcd, 0xef, 0xbd,             /* mov x,#$ef; mov sp,x */
      0x8f, 0, 0xfa, 0x8f, 0, 0xfb, 0x8f, 0, 0xfc, 0x8f, 0x07, 0xf1, /* the timers */
      0xe4, 0xf4, 0xc4, 0xf4,       /* loop: mov a,$f4; mov $f4,a */
      0xfc, 0xcb, 0xf5,             /* inc y; mov $f5,y */
      0xe4, 0xfd, 0x60, 0x84, 0x20, 0xc4, 0x20, 0xc4, 0xf6, /* count timer 0's ticks */
      0xe4, 0xf7, 0x48, 0x5a, 0xc4, 0xf7, /* mov a,$f7; eor a,#$5a; mov $f7,a */
      0, 0, 0, 0,                   /* maybe a loop that waits for a timer */
      0x2f, 0                       /* bra loop */
   };
   Piece data = piece(zero_chunk, sizeof(code), 0x8000);
   uint32_t start;

   code[4] = (uint8_t) (1 + below(40));
   code[7] = (uint8_t) (1 + below(40));
   code[10] = (uint8_t) (1 + below(40));
   if (chance(50))
   {
      code[37] = 0xe4; /* mov a,$ff; beq */
      code[38] = 0xff;
      code[39] = 0xf0;
      code[40] = 0xfc;
   }
   code[42] = (uint8_t) (15 - 43);
   memcpy(data.p, code, sizeof(code));

   start = as.at;
   op2(0xad, 0x2140); /* wait for $bbaa */
   op2(0xc9, 0xbbaa);
   back(0xd0, start);
   lda(0x0200);
   op2(0x8d, 0x2142);
   set_modes(true, false);
   lda(1);
   op2(0x8d, 0x2141);
   lda(0xcc);
   op2(0x8d, 0x2140);
   start = as.at;
   op2(0xcd, 0x2140);
   back(0xd0, start);
   ldx(0);
   {
      uint32_t next = as.at;

      op3(0xbf, data.at);
      op2(0x8d, 0x2141);
      op0(0x8a);
      op2(0x8d, 0x2140);
      start = as.at;
      op2(0xcd, 0x2140);
      back(0xd0, start);
      op0(0xe8);
      op2(0xe0, sizeof(code));
      back(0xd0, next);
   }
   lda(0);
   op2(0x8d, 0x2141);
   set_modes(false, false);
   lda(0x0200);
   op2(0x8d, 0x2142);
   set_modes(true, false);
   lda(sizeof(code) + 1);
   op2(0x8d, 0x2140);
   start = as.at;
   op2(0xcd, 0x2140);
   back(0xd0, start);
   set_modes(false, false);
   sound_program = true;
}

/* Give a register of 16 bits a value */
static void poke_word(uint32_t address, uint32_t value)
{
   poke(address, value);
   poke(address + 1, value >> 8);
}

/* The program for one of the CPUs. Returns its address. The vectors are for
 * the SA-1: where it starts, its interrupts, and two that it can give the main
 * CPU. */
static uint32_t program(bool sa1, int n, const uint32_t* vectors)
{
   uint32_t address, again;

   memset(&c, 0, sizeof(c));
   c.sa1 = sa1;
   c.m8 = c.x8 = true;
   c.quiet = true;
   c.x = c.y = -1;
   c.s = sa1 ? 0x37ff : shared_stack ? 0x31bf : 0x1fff;
   address = start_program(1700);
   op0(0x78);
   op0(0x18);
   op0(0xfb);
   set_modes(false, false);
   ldx(c.s);
   op0(0x9a);
   op2(0xf4, 0);
   op0(0xab);
   op0(0xab);
   pointers();
   if (!sa1)
      dma_registers();
   op2(0xf4, 0);
   op0(0xab);
   op0(0xab);
   c.db = 0;
   set_direct_page(sa1 ? sa1_pages[0].d : main_pages[0].d);
   if (sa1)
   {
      poke(0x2225, 0);
      poke(0x220a, chance(80) ? 0x80 : 0);
   }
   else
   {
      if (chance(60))
         start_sound();
      if (kind == SA1)
      {
         poke_word(0x2203, vectors[0]);
         poke(0x2200, 0x20);
         poke_word(0x2205, vectors[1]);
         poke_word(0x2207, vectors[1]);
         poke_word(0x220c, vectors[2]);
         poke_word(0x220e, vectors[3]);
         poke(0x2209, 0);
         poke(0x2201, chance(50) ? 0x80 : 0);
         poke(0x2224, 0);
         self_wait_code(IRAM_WAIT);
         self_wait_code(SA1_WAIT);
         poke(0x2200, 0);
      }
      self_wait_code(WRAM_WAIT);
      poke(BANK_AT, 0);
      poke(0x420d, below(2));
      poke(0x2100, chance(50) ? 0x0f : 0x8f);
      c.nmitimen = 0x81;
      poke(0x4200, 0x81);
   }
   if (chance(80))
      op0(0x58);
   c.quiet = false;
   set_modes(false, false);
   set_direct_page(sa1 ? sa1_pages[0].d : main_pages[0].d);
   op2(0xf4, 0);
   op0(0xab);
   op0(0xab);
   c.db = 0;
   c.x = c.y = -1;
   if (!sa1)
   {
      lda(0);
      op3(0x8f, ROUNDS_AT);
   }
   room(100);
   again = as.at;

   block(n);

   /* and all of it again */
   room(60);
   set_modes(false, false);
   op1(0xc2, 0x08);
   if (!sa1)
   {
      op3(0xaf, ROUNDS_AT);
      op0(0x1a);
      op3(0x8f, ROUNDS_AT);
   }
   set_direct_page(sa1 ? sa1_pages[0].d : main_pages[0].d);
   op2(0xf4, 0);
   op0(0xab);
   op0(0xab);
   if (!sa1)
   {
      poke(0x4200, 0x81);
      set_modes(false, false);
   }
   ldx(sa1 ? 0x37ff : shared_stack ? 0x31bf : 0x1fff);
   op0(0x9a);
   op3(0x5c, again);
   return address;
}

static void make_cartridge(uint32_t seed)
{
   uint8_t* header;
   uint32_t reset, nmi, irq, vectors[4];
   int i, n;

   rng_state = seed * 0x9e3779b1u ^ 0x5bd1e995u;
   if (!rng_state)
      rng_state = 1;
   for (i = 0; i < 8; i++)
      rnd();

   kind = (int) below(3);
   zero_chunk = kind == HIROM ? 1 : 0;
   sound_program = false;
   late_nmi = chance(40);
   ram_code = 0x7e2000;
   ram_code_end = 0x7e3fff;
   sa1_code = 0x003511;
   sa1_code_end = 0x00367f;
   shared_stack = kind == SA1 && chance(30);
   bank_switch = kind == SA1 && chance(40);
   window_code[0] = window_code[1] = 0;
   memset(used, 0, sizeof(used));
   marks = calloc(1, 0x1000000 / 8);
   if (!marks)
      fail("not enough memory");
   for (i = 0; i < ROM_SIZE; i++)
      rom[i] = byte();

   n = 60 + (int) below(200);
   if (kind == SA1)
   {
      vectors[0] = program(true, n, NULL);
      vectors[1] = handler(false, (int) below(4));
      c.sa1 = false;
      vectors[2] = handler(true, (int) below(4));
      vectors[3] = handler(false, (int) below(4));
   }
   reset = program(false, n, vectors);
   nmi = handler(true, (int) below(8));
   irq = handler(false, (int) below(4));

   header = rom + zero_chunk * CHUNK_SIZE + 0x7fb0;
   memset(header, 0, 0x30);
   memcpy(header, "X7CPU ", 6);
   memcpy(header + 0x10, "CPU TEST             ", 21);
   if (kind != SA1 && chance(20))
   {
      /* Games for which the core has other settings: these have no fast wait
       * loops, or their lines have another length */
      static const char names[][22] = {"PRIMAL RAGE          ", "MADDEN               ", "HOME IMPROVEMENT     ",
                                       "SUPER BATTLETANK 2   "};
      memcpy(header + 0x10, names[below(4)], 21);
   }
   if (kind == SA1 && chance(30))
   {
      /* and for these it knows a place where the SA-1 waits */
      static const char ids[][5] = {"AKFE", "ARWE", "AFJE", "A2DJ"};
      memcpy(header + 2, ids[below(4)], 4);
   }
   header[0x25] = (uint8_t) (kind == LOROM ? 0x20 : kind == HIROM ? 0x21 : 0x23);
   if (kind != SA1 && chance(50))
      header[0x25] |= 0x10;
   header[0x26] = kind == SA1 ? 0x35 : 0x02;
   header[0x27] = 0x09;
   header[0x28] = kind == SA1 ? 0x07 : (uint8_t) (1 + below(5));
   header[0x29] = chance(80) ? 0x01 : 0x02;
   header[0x2a] = 0x33;
   header[0x2c] = header[0x2d] = 0xff;
   vector(0xffe4, small_handler(true, 0)); /* COP */
   vector(0xffe6, small_handler(true, 0)); /* BRK */
   vector(0xffea, nmi);
   vector(0xffee, irq);
   vector(0xfff4, small_handler(false, 0));
   vector(0xfffa, small_handler(false, 0x4210));
   vector(0xfffc, reset);
   vector(0xfffe, small_handler(false, 0x4211));
}

/* ---- the two cores ---- */

typedef struct
{
   const char* name;
   bool (*start)(const uint8_t*, uint32_t);
   void (*frame)(uint32_t);
   int (*registers)(const char**, uint32_t*);
   const uint8_t* (*memory)(int, const char**, uint32_t*);
   void (*watch)(void (*)(int, int, uint32_t, const uint8_t*));
} Core;

static Core core[2]; /* the new one and the reference */
#define MAX_VALUES 96

static void* symbol(void* handle, const char* name)
{
   void* address = dlsym(handle, name);

   if (!address)
   {
      fprintf(stderr, "cputest: %s\n", dlerror());
      exit(2);
   }
   return address;
}

static void open_core(Core* k, const char* file)
{
   void* handle = dlopen(file, RTLD_NOW | RTLD_LOCAL);

   if (!handle)
   {
      fprintf(stderr, "cputest: %s\n", dlerror());
      exit(2);
   }
   k->name = file;
   *(void**) &k->start = symbol(handle, "ct_start");
   *(void**) &k->frame = symbol(handle, "ct_frame");
   *(void**) &k->registers = symbol(handle, "ct_registers");
   *(void**) &k->memory = symbol(handle, "ct_memory");
   *(void**) &k->watch = symbol(handle, "ct_watch");
}

/* What the cases tell the parent process */
typedef struct
{
   uint32_t rounds;          /* how often the main programs went through */
   uint32_t stuck;           /* cases in which they never did */
   uint32_t cases[3];
   uint32_t done[2][5][256]; /* instructions, by CPU and mode */
} Shared;

static Shared* shared;

/* What the reference is doing */
static uint32_t done[2][5][256];
static int      trace;        /* print this many instructions before the end */
static char     (*lines)[160];
static uint32_t line;
static uint32_t lost;         /* where the program was, and shouldn't have been */
static bool     is_lost;

static void print_trace(void)
{
   uint32_t i;

   for (i = line < (uint32_t) trace ? 0 : line - (uint32_t) trace; i < line; i++)
      puts(lines[i % (uint32_t) trace]);
}

static void instruction(int cpu, int mode, uint32_t address, const uint8_t* code)
{
   done[cpu][mode][*code]++;
   if (is_lost)
      return;
   if (trace)
   {
      static const char* wanted[2][9] =
      {
         {"P", "A", "X", "Y", "S", "D", "DB", "cycles", "line"},
         {"SA-1 P", "SA-1 A", "SA-1 X", "SA-1 Y", "SA-1 S", "SA-1 D", "SA-1 DB", "cycles", "line"}
      };
      const char* names[MAX_VALUES];
      uint32_t values[MAX_VALUES];
      int n = core[1].registers(names, values), i, j;
      char* text = lines[line++ % (uint32_t) trace];

      text += sprintf(text, "%s %02x:%04x %d %02x %02x %02x %02x ", cpu ? "sa1 " : "main", address >> 16, address & 0xffff, mode,
                      code[0], code[1], code[2], code[3]);
      for (i = 0; i < 9; i++)
         for (j = 0; j < n; j++)
            if (!strcmp(names[j], wanted[cpu][i]))
            {
               text += sprintf(text, i < 7 ? " %x" : " %d", values[j]);
               break;
            }
   }
   if (!(marks[(address & 0xffffff) >> 3] & 1 << (address & 7)))
   {
      is_lost = true;
      lost = address;
   }
}

/* Compare the two after a frame. Prints what's different. */
static bool same(uint32_t seed, int frame, bool quiet)
{
   static const char* kinds[] = {"LoROM", "HiROM", "SA-1"};
   const char* names[2][MAX_VALUES];
   uint32_t values[2][MAX_VALUES];
   int n = core[0].registers(names[0], values[0]), i, found = 0;
   char text[1024];
   size_t length = 0;

   text[0] = 0;
   if (n != core[1].registers(names[1], values[1]))
      fail("the two cores have different registers");
   for (i = 0; i < n; i++)
      if (values[0][i] != values[1][i] && found++ < 12)
         length += (size_t) snprintf(text + length, sizeof(text) - length, "   %s %x, not %x\n", names[0][i], values[0][i],
                                     values[1][i]);
   for (i = 0;; i++)
   {
      const char* name;
      uint32_t size, size1, j, count = 0, first = 0;
      const uint8_t* a = core[0].memory(i, &name, &size);
      const uint8_t* b = core[1].memory(i, &name, &size1);

      if (!a || !b)
         break;
      if (size != size1)
         fail("the two cores have different memory");
      if (!memcmp(a, b, size))
         continue;
      for (j = 0; j < size; j++)
         if (a[j] != b[j] && count++ == 0)
            first = j;
      if (found++ < 12)
         length += (size_t) snprintf(text + length, sizeof(text) - length, "   %s: %u bytes, the first at %x: %02x, not %02x\n",
                                     name, count, first, a[first], b[first]);
   }
   if (!found)
      return true;
   if (!quiet)
   {
      printf("case %u (%s) differs after frame %d:\n%s", seed, kinds[kind], frame, text);
      fflush(stdout);
   }
   return false;
}

/* The reference takes too long for a frame, or it has no end: that can happen
 * if H-DMA does strange things. There's nothing to compare. */
static void too_slow(int number)
{
   (void) number;
   _exit(0);
}

/* Run a case. Returns if the two are the same. */
static bool run_case(uint32_t seed, int frames, bool quiet)
{
   const char* name;
   const uint8_t* wram;
   uint32_t size, rounds;
   int i;

   make_cartridge(seed);
   for (i = 0; i < 2; i++)
      if (!core[i].start(rom, ROM_SIZE))
         fail("a core doesn't take the cartridge");
   core[1].watch(instruction);
   signal(SIGALRM, too_slow);
   if (trace)
      lines = calloc((size_t) trace, sizeof(*lines));
   for (i = 0; i < frames; i++)
   {
      uint32_t buttons = rnd();

      alarm(30);
      core[1].frame(buttons);
      signal(SIGALRM, SIG_DFL);
      if (is_lost)
      {
         printf("case %u lost its way in frame %d, at %02x:%04x. That's a mistake in cputest.\n", seed, i, lost >> 16,
                lost & 0xffff);
         print_trace();
         fflush(stdout);
         _exit(3);
      }
      alarm(30);
      core[0].frame(buttons);
      signal(SIGALRM, too_slow);
      if (!same(seed, i, quiet))
      {
         print_trace();
         fflush(stdout);
         return false;
      }
   }
   wram = core[1].memory(0, &name, &size);
   rounds = wram[0xfa] | (uint32_t) wram[0xfb] << 8;
   __sync_fetch_and_add(&shared->rounds, rounds);
   __sync_fetch_and_add(&shared->stuck, rounds == 0);
   __sync_fetch_and_add(&shared->cases[kind], 1);
   {
      int a, b, m;
      for (a = 0; a < 2; a++)
         for (b = 0; b < 256; b++)
            for (m = 0; m < 5; m++)
               if (done[a][m][b])
                  __sync_fetch_and_add(&shared->done[a][m][b], done[a][m][b]);
   }
   return true;
}

static void print_stats(uint32_t cases)
{
   static const char* cpus[] = {"main CPU", "SA-1"};
   static const char* modes[] = {"M0 X0", "M0 X1", "M1 X0", "M1 X1", "emulation"};
   int a, b, m;

   printf("%u LoROM, %u HiROM, %u SA-1; the main program went through %.1f times on average, never in %u\n", shared->cases[0],
          shared->cases[1], shared->cases[2], (double) shared->rounds / cases, shared->stuck);
   for (a = 0; a < 2; a++)
      for (m = 0; m < 5; m++)
      {
         int missing = 0, few = 0;
         uint64_t total = 0;

         for (b = 0; b < 256; b++)
         {
            total += shared->done[a][m][b];
            missing += !shared->done[a][m][b];
            few += shared->done[a][m][b] < 100;
         }
         printf("%s, %s: %llu instructions a case; %d of the 256 never", cpus[a], modes[m], (unsigned long long) (total / cases),
                missing);
         if (missing && missing < 50)
            for (b = 0; b < 256; b++)
               if (!shared->done[a][m][b])
                  printf(" %02x", b);
         printf(", %d less than 100 times\n", few);
      }
}

int main(int argc, char** argv)
{
   uint32_t seed = 1, cases = 2000, next = 0, finished = 0, failures = 0, mistakes = 0;
   int frames = 8, jobs = 1, running = 0, i, status;
   struct { pid_t pid; uint32_t seed; } job[64];
   bool keep_going = false, quiet = false, stats = false;
   const char* rom_file = NULL;

   if (argc < 3)
   {
      fprintf(stderr, "usage: cputest NEW.so REF.so [options]\n");
      return 2;
   }
   for (i = 3; i < argc; i++)
   {
      if (!strcmp(argv[i], "--seed") && i + 1 < argc)
         seed = (uint32_t) strtoul(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--cases") && i + 1 < argc)
         cases = (uint32_t) strtoul(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
         frames = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--jobs") && i + 1 < argc)
      {
         jobs = atoi(argv[++i]);
         if (jobs < 1 || jobs > 64)
            jobs = 64;
      }
      else if (!strcmp(argv[i], "--rom") && i + 1 < argc)
         rom_file = argv[++i];
      else if (!strcmp(argv[i], "--trace") && i + 1 < argc)
         trace = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--keep-going"))
         keep_going = true;
      else if (!strcmp(argv[i], "--quiet"))
         quiet = true;
      else if (!strcmp(argv[i], "--stats"))
         stats = true;
      else
      {
         fprintf(stderr, "cputest: what is %s?\n", argv[i]);
         return 2;
      }
   }
   if (rom_file)
   {
      FILE* f = fopen(rom_file, "wb");

      make_cartridge(seed);
      if (!f || fwrite(rom, ROM_SIZE, 1, f) != 1 || fclose(f))
      {
         perror(rom_file);
         return 2;
      }
      return 0;
   }
   open_core(&core[0], argv[1]);
   open_core(&core[1], argv[2]);
   shared = mmap(NULL, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
   if (shared == MAP_FAILED)
   {
      perror("cputest");
      return 2;
   }

   /* Each case has a process of its own, so it always starts from the same */
   while (next < cases || running)
   {
      if (next < cases && running < jobs)
      {
         pid_t pid;

         fflush(stdout);
         pid = fork();
         if (pid < 0)
         {
            perror("cputest");
            return 2;
         }
         if (pid == 0)
         {
            status = run_case(seed + next, frames, quiet) ? 0 : 1;
            _exit(status);
         }
         job[running].pid = pid;
         job[running++].seed = seed + next++;
         continue;
      }
      {
         pid_t pid = wait(&status);

         if (pid < 0)
            break;
         for (i = 0; job[i].pid != pid; i++);
         if (WIFSIGNALED(status) && !quiet)
            printf("case %u ended with signal %d (%s)\n", job[i].seed, WTERMSIG(status), strsignal(WTERMSIG(status)));
         job[i] = job[--running];
      }
      finished++;
      if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
         continue;
      if (WIFEXITED(status) && WEXITSTATUS(status) == 2)
         return 2;
      if (WIFEXITED(status) && WEXITSTATUS(status) == 3)
      {
         mistakes++;
         continue;
      }
      failures++;
      if (!keep_going)
         cases = next;
   }
   if (stats)
      print_stats(finished ? finished : 1);
   printf("%u cases from %u, %u different", finished, seed, failures);
   printf(mistakes ? ", %u lost\n" : "\n", mistakes);
   return failures ? 1 : mistakes > finished / 100 ? 2 : 0;
}
