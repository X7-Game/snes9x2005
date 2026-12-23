/*
 * rendertest: draws random frames with two builds of the core side by side and
 * compares every pixel.
 *
 *    rendertest NEW.so REF.so [options]
 *
 * NEW.so and REF.so are whole cores built with access.c in them (see run.sh).
 *
 * Options:
 *    --seed N      the first case's number (default 1)
 *    --cases N     how many cases to run (default 3000)
 *    --mode N      only background mode N (0-7)
 *    --keep-going  do not stop at the first difference
 *    --quiet       print only the summary line
 *    --dump        print what is written to the registers, line by line, for
 *                  a case that differs
 *    --time        draw each case 20 times with each core and print how
 *                  long the two took
 *    --fill A B    fill the buffers of the first core with the byte A and
 *                  those of the second with B before each case: a picture
 *                  that depends on what an earlier one left there shows
 *
 * A case is one frame. It gives both cores the same random video memory,
 * colours, sprites and registers through the ports a game uses, then draws
 * the frame line by line and changes some registers on the way: scroll
 * registers (often on every line, as games do with HDMA), windows, colour
 * math, the fixed and backdrop colours, the mode 7 matrix, now and then the
 * mode itself. Some of them come by H-DMA, from random tables, and there is DMA to all kinds of places.
 * Some frames are skipped. What $213E says about too many sprites
 * has to be the same too, read at the end and now and then before.
 *
 * A case depends on nothing but its number: --seed N --cases 1 runs case N
 * again.
 *
 * Exit status: 0 if every pixel matched, 1 if not, 2 on a usage or loading
 * error.
 */
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct
{
   const char* name;
   bool (*start)(void);
   void (*vram)(const uint8_t*);
   void (*write)(uint16_t, uint8_t);
   uint8_t (*read)(uint16_t);
   void (*cpu_write)(uint16_t, uint8_t);
   void (*ram)(const uint8_t*);
   void (*dma)(uint8_t);
   void (*start_hdma)(void);
   void (*hdma)(void);
   const uint8_t* (*state)(size_t*);
   void (*begin_frame)(bool);
   int (*height)(void);
   void (*line)(int);
   void (*end_frame)(void);
   const uint8_t* (*picture)(int*, int*, int*);
   void (*fill)(uint8_t);
   uint32_t flags;             /* what was read during the frame */
   int next_line;
   bool begun;
   double seconds;
} Core;

static Core core[2];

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

/* ---- what a frame is made of ---- */

/* Everything a frame does is put on this list first, so that both cores get
 * exactly the same and a frame can be drawn again. */
enum { OP_WRITE, OP_LINE, OP_READ, OP_CPU_WRITE, OP_DMA };

typedef struct
{
   uint8_t  op;
   uint8_t  value;
   uint16_t address;
} Op;

#define MAX_OPS 400000
static Op ops[MAX_OPS];
static int op_count;
static uint8_t vram[0x10000];
static uint8_t ram[0x10000];   /* the tables for H-DMA, and what DMA copies */
static bool hdma, dma;
static uint8_t hdma_channels;
static int mode;               /* the frame's first mode */
static bool usual;             /* more like the pictures of games */
static bool skipped;           /* nothing is drawn */
static uint8_t brightness;     /* the last value for $2100 */

static void w(uint16_t address, uint8_t value)
{
   if (op_count == MAX_OPS)
   {
      fprintf(stderr, "rendertest: too many operations in a frame\n");
      exit(2);
   }
   ops[op_count].op = OP_WRITE;
   ops[op_count].address = address;
   ops[op_count++].value = value;
}

static void set_brightness(uint8_t value)
{
   brightness = value;
   w(0x2100, value);
}

static void cpu_write(uint16_t address, uint8_t value)
{
   w(address, value);
   ops[op_count - 1].op = OP_CPU_WRITE;
}

static void line(void)
{
   ops[op_count].op = OP_LINE;
   op_count++;
}

/* Video memory in pieces of 256 bytes (eight 16-colour tiles, or 128 tile map
 * entries): empty, a few pixels, full, one colour, or tile map entries that
 * use few tiles. */
static void make_vram(void)
{
   uint32_t kinds = 1 + below(5), i, j;
   uint8_t kind_of[5];

   for (i = 0; i < 5; i++)
      kind_of[i] = (uint8_t) below(6);
   for (i = 0; i < 0x10000; i += 256)
   {
      uint32_t kind = kind_of[below(kinds)];
      uint16_t bits = (uint16_t) rnd(), base = (uint16_t) rnd();
      for (j = 0; j < 256; j += 2)
      {
         uint16_t v = 0;
         switch (kind)
         {
         case 1:
            v = (uint16_t) (rnd() & rnd() & rnd());
            break;
         case 2:
            v = (uint16_t) (rnd() >> 8);
            break;
         case 3:
            v = (bits >> (j >> 4)) & 1 ? 0xffff : 0;
            break;
         case 4:
            v = (uint16_t) (base ^ (rnd() & 0xe01f));
            break;
         case 5:
            v = (uint16_t) (rnd() | rnd());
            break;
         }
         vram[i + j] = (uint8_t) v;
         vram[i + j + 1] = (uint8_t) (v >> 8);
      }
   }
}

static void make_colours(void)
{
   uint32_t kind = below(4), i;
   w(0x2121, 0);
   for (i = 0; i < 256; i++)
   {
      uint32_t c = rnd() >> 12;
      if (kind == 1 && chance(50))
         c = 0;
      if (kind == 2)
         c |= 0x4210;
      if (kind == 3)
         c = (c & 1 ? 0x1f : 0) | (c & 2 ? 0x3e0 : 0) | (c & 4 ? 0x7c00 : 0);
      w(0x2122, (uint8_t) c);
      w(0x2122, (uint8_t) ((c >> 8) & 0x7f));
   }
}

static void make_sprites(void)
{
   uint32_t kind = below(5), i;
   /* kind 4 are small ones: 32 of them on a line, and not too many tiles */
   w(0x2101, kind == 4 ? byte() & 0x3f : byte());
   w(0x2102, 0);
   w(0x2103, 0);
   for (i = 0; i < 128; i++)
   {
      uint32_t y = kind == 0 ? 240 : kind == 1 ? below(256) : kind == 4 ? below(28) + 60 : below(40) + 60;
      w(0x2104, byte());
      w(0x2104, (uint8_t) y);
      w(0x2104, byte());
      w(0x2104, usual ? byte() | 0x10 : byte());
   }
   for (i = 0; i < 32; i++)
      w(0x2104, kind == 3 ? byte() : kind == 4 ? 0 : byte() & byte());
   if (chance(20))
   {
      w(0x2102, byte());
      w(0x2103, 0x80 | (byte() & 1));
   }
}

static void set_scroll(uint32_t which, uint32_t v)
{
   w((uint16_t) (0x210d + which), (uint8_t) v);
   w((uint16_t) (0x210d + which), (uint8_t) (v >> 8));
}

static void set_map(uint32_t bg)
{
   w((uint16_t) (0x2107 + bg), byte());
}

static uint8_t window[4];      /* the last values for $2126 to $2129 */

static void set_window_end(uint32_t which, uint32_t v)
{
   window[which] = (uint8_t) v;
   w((uint16_t) (0x2126 + which), window[which]);
}

static void set_window(void)
{
   uint32_t a = byte(), b = byte(), i;
   if (chance(70) && a > b)
   {
      uint32_t t = a;
      a = b;
      b = t;
   }
   if (chance(usual ? 30 : 10))
      a = 0;
   if (chance(usual ? 30 : 10))
      b = 255 - chance(50);
   if (usual && chance(30))
      b = a + below(16) - 3u;
   i = chance(50) ? 2 : 0;
   set_window_end(i, a);
   set_window_end(i + 1, b);
}

/* one or both ends of a window a little further on, as for a circle */
static void move_window(void)
{
   uint32_t i = chance(50) ? 2 : 0;
   if (chance(80))
      set_window_end(i, window[i] + below(7) - 3u);
   if (chance(80))
      set_window_end(i + 1, window[i + 1] + below(7) - 3u);
}

static void set_math(void)
{
   if (usual)
   {
      /* the backdrop and most layers, in a part of the lines or in all */
      w(0x2130, (uint8_t) (below(4) << 4 | (chance(20) ? 2 : 0) | (chance(5) ? byte() : 0)));
      w(0x2131, byte() | (chance(70) ? 0x21 : 0));
   }
   else
   {
      w(0x2130, chance(60) ? (uint8_t) (byte() & 0x03) : byte());
      w(0x2131, byte());
   }
   if (chance(30))
      w(0x2132, 0xe0);
   if (chance(70))
      w(0x2132, (uint8_t) (0x20 | (byte() & 0xff)));
   if (chance(70))
      w(0x2132, (uint8_t) (0x40 | (byte() & 0xdf)));
   if (chance(70))
      w(0x2132, (uint8_t) (0x80 | (byte() & 0xbf)));
}

static void set_layers(void)
{
   if (usual)
   {
      w(0x212c, (uint8_t) (byte() | 0x11));
      w(0x212d, chance(80) ? 0 : byte());
      w(0x212e, chance(50) ? 0 : 0x10);
      return;
   }
   w(0x212c, (uint8_t) (byte() | (chance(50) ? 0x1f : 0)));
   w(0x212d, byte());
   if (chance(50))
   {
      w(0x212e, byte());
      w(0x212f, byte());
   }
}

static void set_mode7_value(uint16_t address, uint32_t v)
{
   w(address, (uint8_t) v);
   w(address, (uint8_t) (v >> 8));
}

static void set_mode7(void)
{
   uint32_t scale = chance(50) ? 0x100 : 0x40 + below(0x300);
   set_mode7_value(0x211b, scale + below(16));
   set_mode7_value(0x211c, chance(50) ? 0 : (uint32_t) -(int32_t) below(0x100) + below(0x200));
   set_mode7_value(0x211d, chance(50) ? 0 : (uint32_t) -(int32_t) below(0x100) + below(0x200));
   set_mode7_value(0x211e, scale + below(16));
   if (chance(30))
   {
      set_mode7_value(0x211f, rnd() >> 8);
      set_mode7_value(0x2120, rnd() >> 8);
   }
}

static uint8_t make_mode(int only)
{
   static const uint8_t modes[16] = { 0, 0, 1, 1, 1, 1, 2, 2, 2, 3, 4, 4, 5, 6, 7, 7 };
   uint32_t m = only >= 0 ? (uint32_t) only : usual && chance(40) ? 7 : modes[below(16)];
   return (uint8_t) (m | (chance(40) ? byte() & 0xf0 : 0) | (chance(50) ? 8 : 0));
}

/* Often the same comes again after 2 or 4 bytes */
static void make_ram(void)
{
   uint32_t i, same = below(100), n = 2 << below(2);

   for (i = 0; i < 0x10000; i++)
      ram[i] = i >= n && chance(same) ? ram[i - n] : byte();
}

/* A DMA as games use it, or any other */
static void make_dma(bool small)
{
   uint32_t kind = below(100), d = below(8) << 4, flags = 0, bank = chance(90) ? 0x7e : 0x7f;
   uint32_t from = byte() | byte() << 8, mode = chance(80) ? 0 : chance(50) ? 2 : 6, reg, i;
   uint32_t count = small ? 1 + below(300) : chance(80) ? 1 + below(3000) : (uint32_t) (byte() | byte() << 8);

   /* Not a channel that H-DMA is using: with new registers, but an old pointer,
    * that ends with an address in this process in its registers */
   if (small && (hdma_channels & 1u << (d >> 4)))
      return;

   if (kind < 45)
   {
      mode = chance(90) ? 1 : 5;
      reg = 0x18;
   }
   else if (kind < 62)
   {
      reg = 0x04;
      if (chance(85))
         count = 544;
      w(0x2102, chance(80) ? 0 : byte());
      w(0x2103, chance(75) ? 0 : chance(60) ? 0x80 : byte() & 0x81);
      if (chance(6))
         w(0x2104, byte());
   }
   else if (kind < 74)
   {
      reg = 0x22;
      if (chance(60))
         count = small ? 2 * (1 + below(16)) : 512;
      w(0x2121, chance(60) ? 0 : byte());
      if (chance(6))
         w(0x2122, byte());
   }
   else if (kind < 82)
   {
      uint32_t to = chance(70) ? byte() | byte() << 8 | below(2) << 16 : (from + byte() - 128) & 0x1ffff;

      reg = 0x80;
      if (chance(90))
         bank = 0;
      if (chance(80))
         from &= 0x1fff;
      w(0x2181, (uint8_t) to);
      w(0x2182, (uint8_t) (to >> 8));
      w(0x2183, (uint8_t) (to >> 16));
   }
   else if (kind < 90)
      reg = 0x18 + below(2);
   else
   {
      mode = below(8);
      reg = below(0x34);
   }
   if (reg == 0x18 || reg == 0x19)
   {
      w(0x2115, chance(75) ? 0x80 : chance(50) ? 0x80 | byte() : byte());
      w(0x2116, byte());
      w(0x2117, byte());
   }
   if (chance(7))
      flags |= 0x08;                         /* always from the same address */
   if (chance(5))
      flags |= 0x10;                         /* downwards */
   if (chance(4) && reg != 0x80)
   {
      flags |= 0x80;                         /* from the registers to the RAM */
      reg = 0x34 + below(9);                 /* not the ports of the sound CPU */
   }
   else if (chance(8))
      bank = 0;                              /* RAM, registers or ROM */
   if (chance(5))
      from = 0x10000 - 1 - below(count < 0x10000 ? count + 1 : 0x10000);
   if (!bank && (from & 0xe000) == 0x6000)
      from -= 0x6000;                        /* there the original can leave its memory */
   cpu_write((uint16_t) (0x4300 + d), (uint8_t) (mode | flags));
   cpu_write((uint16_t) (0x4301 + d), (uint8_t) reg);
   cpu_write((uint16_t) (0x4302 + d), (uint8_t) from);
   cpu_write((uint16_t) (0x4303 + d), (uint8_t) (from >> 8));
   cpu_write((uint16_t) (0x4304 + d), (uint8_t) bank);
   cpu_write((uint16_t) (0x4305 + d), (uint8_t) count);
   cpu_write((uint16_t) (0x4306 + d), (uint8_t) (count >> 8));
   i = op_count++;
   ops[i].op = OP_DMA;
   ops[i].value = (uint8_t) (d >> 4);
}

/* H-DMA on some channels: what games use most, or anything */
static void make_hdma(void)
{
   static const uint8_t common[][2] =     /* mode and first register */
   {
      {1, 0x28}, {1, 0x2c}, {1, 0x30}, {2, 0x32}, {3, 0x0d}, {3, 0x11}, {4, 0x06}, {0, 0x00}, {1, 0x26}, {3, 0x21},
      {2, 0x1b}, {2, 0x1c}, {2, 0x1d}, {2, 0x1e}, {4, 0x26}, {0, 0x05}, {0, 0x2c}, {0, 0x32}, {2, 0x0f}, {0, 0x21},
      {2, 0x22}, {1, 0x31}, {3, 0x1b}, {3, 0x1d}, {4, 0x2e}, {2, 0x10}, {4, 0x07}, {3, 0x1f}, {2, 0x11}, {0, 0x27}
   };
   static const uint8_t bytes[8] = {1, 2, 2, 4, 4, 4, 2, 4};
   uint32_t channels = chance(30) ? byte() : 1u << below(8) | 1u << below(8) | 1u << below(8);
   uint32_t at = 0x8000, d;                  /* the lower half is for indirect addressing */

   for (d = 0; d < 8; d++)
   {
      const uint8_t* c = common[below(sizeof(common) / sizeof(common[0]))];
      uint32_t mode = c[0], reg = c[1], lines = 0, from = below(0x8000);
      uint16_t start = (uint16_t) at;
      bool indirect = chance(30);

      if (!(channels & (1u << d)))
         continue;
      if (chance(40))
      {
         mode = below(8);
         reg = chance(2) ? 0xfd + below(3) : below(0x34);
      }
      while (lines < 240 && at < 0xfc00)
      {
         uint32_t n = chance(3) ? 0x80 : 1 + below(chance(50) ? 8 : 100), k;

         if (chance(2))
            break;
         if (n < 0x80 && chance(50))
            n |= 0x80;                       /* new data on every line */
         ram[at++] = (uint8_t) n;
         lines += n & 0x7f ? n & 0x7f : 128;
         k = (n > 0x80 ? n & 0x7f : 1) * bytes[mode];
         if (indirect)
         {
            uint32_t a = below(0x7c00);
            ram[at++] = (uint8_t) a;
            ram[at++] = (uint8_t) (a >> 8);
         }
         else
            for (; k && at < 0xfff0; k--)
               ram[at++] = ram[from++ & 0x7fff];
      }
      ram[at++] = 0;
      cpu_write((uint16_t) (0x4300 + d * 16), (uint8_t) (mode | (indirect ? 0x40 : 0)));
      cpu_write((uint16_t) (0x4301 + d * 16), (uint8_t) reg);
      cpu_write((uint16_t) (0x4302 + d * 16), (uint8_t) start);
      cpu_write((uint16_t) (0x4303 + d * 16), (uint8_t) (start >> 8));
      cpu_write((uint16_t) (0x4304 + d * 16), 0x7e);
      cpu_write((uint16_t) (0x4307 + d * 16), 0x7e);
   }
   cpu_write(0x420c, (uint8_t) channels);
   hdma_channels = (uint8_t) channels;
}

/* The changes on the way down the screen. each[] says how often (in percent
 * of the lines) every kind of them comes. */
enum { EV_SCROLL, EV_SCROLL_ALL, EV_WINDOW, EV_MATH, EV_LAYERS, EV_MODE7, EV_MODE, EV_MAP,
       EV_COLOUR, EV_VRAM, EV_SPRITES, EV_OAM, EV_MOSAIC, EV_BLANK, EV_SKY, EV_SETINI, EV_FLAGS, EVENTS };

static void make_frame(uint32_t number, int only_mode)
{
   uint8_t each[EVENTS];
   uint32_t i, y, small, colours, few, in_picture;
   uint8_t m, setini, first_colour;
   bool move;

   rng_state = number * 0x2545f491u + 0x1234567u;
   if (!rng_state)
      rng_state = 1;
   for (i = 0; i < 8; i++)
      rnd();
   op_count = 0;
   memset(window, 0, sizeof(window));
   small = below(3);
   move = chance(50);
   colours = chance(50) ? 0 : below(100);
   few = chance(50) ? 0 : 1 + below(8);
   first_colour = byte();
   skipped = chance(4);
   usual = chance(25);

   make_vram();
   m = make_mode(only_mode);
   mode = m & 7;

   w(0x2100, 0x80);
   /* overscan, and now and then interlace, pseudo hi-res and EXTBG */
   setini = chance(80) ? 0 : byte() & 0x4d;
   if (mode == 7 && chance(usual ? 5 : 40))
      setini |= 0x40;
   w(0x2133, setini);
   w(0x2105, m);
   w(0x2106, chance(85) ? 0 : byte());
   for (i = 0; i < 4; i++)
      set_map(i);
   w(0x210b, byte());
   w(0x210c, byte());
   for (i = 0; i < 8; i++)
      set_scroll(i, rnd() >> 8);
   w(0x211a, byte());
   set_mode7();
   w(0x2123, usual || chance(50) ? 0 : byte());
   w(0x2124, usual || chance(50) ? 0 : byte());
   w(0x2125, usual ? byte() & (chance(70) ? 0xf0 : 0xff) : chance(50) ? 0 : byte());
   w(0x212a, byte());
   w(0x212b, byte());
   w(0x212e, 0);
   w(0x212f, 0);
   for (i = 0; i < 4; i++)
      set_window();
   set_layers();
   if (chance(35))
   {
      w(0x2130, 0);
      w(0x2131, 0);
   }
   else
      set_math();
   make_colours();
   make_sprites();
   set_brightness(chance(90) ? 15 : byte());
   hdma = chance(30);
   hdma_channels = 0;
   dma = chance(30);
   if (hdma || dma)
      make_ram();
   if (dma)
      for (i = 1 + below(4); i; i--)
         make_dma(false);
   if (hdma)
      make_hdma();

   memset(each, 0, sizeof(each));
   if (chance(75))
   {
      /* one or two kinds of change, often on every line */
      each[below(2)] = (uint8_t) (chance(50) ? 100 : below(50));
      if (chance(50))
         each[below(EVENTS)] = (uint8_t) (chance(30) ? 100 : below(20));
      if (chance(25))
         each[EV_SKY] = (uint8_t) (chance(50) ? 100 : below(50));
      if (chance(25))
         each[EV_WINDOW] = (uint8_t) (chance(50) ? 100 : below(50));
      if (chance(25))
         each[EV_COLOUR] = (uint8_t) (chance(50) ? 100 : below(50));
   }
   if (chance(30))
      for (i = 0; i < EVENTS; i++)
         each[i] |= (uint8_t) below(3);

   in_picture = dma && chance(30) ? 1 + below(5) : 0;
   for (y = 0; y < ((setini & 4) ? 239 : 224); y++)
   {
      line();
      if (chance(in_picture))
         make_dma(true);
      if (chance(each[EV_SCROLL]))
         set_scroll(below(8), small ? below(1 << (small * 4)) : rnd() >> 8);
      if (chance(each[EV_SCROLL_ALL]))
         for (i = 0; i < 8; i++)
            if (chance(70))
               set_scroll(i, small ? below(1 << (small * 4)) : rnd() >> 8);
      if (chance(each[EV_WINDOW]))
      {
         if (move && chance(98))
            move_window();
         else
            set_window();
      }
      if (chance(each[EV_MATH]))
         set_math();
      if (chance(each[EV_LAYERS]))
         set_layers();
      if (chance(each[EV_MODE7]))
         set_mode7();
      if (chance(each[EV_MODE]))
         w(0x2105, make_mode(only_mode));
      if (chance(each[EV_MAP]))
      {
         set_map(below(4));
         w(0x210b, byte());
      }
      if (chance(each[EV_COLOUR]))
      {
         /* one colour, some, or many that follow each other */
         uint32_t n = chance(colours) ? 1 + below(chance(5) ? 200 : 8) : 1;
         w(0x2121, few ? (uint8_t) (first_colour + below(few)) : byte());
         for (; n; n--)
         {
            w(0x2122, byte());
            if (n > 1 || chance(95))
               w(0x2122, byte() & 0x7f);
         }
      }
      if (chance(each[EV_VRAM]))
      {
         /* the SNES only allows it while the screen is blanked, the cores
          * always do */
         bool blank = chance(50);
         if (blank)
            w(0x2100, 0x80);
         w(0x2115, 0x80);
         w(0x2116, byte());
         w(0x2117, byte());
         w(0x2118, byte());
         if (chance(80))
            w(0x2119, byte());
         if (blank)
            w(0x2100, brightness);
      }
      if (chance(each[EV_SPRITES]))
         w(0x2101, byte());
      if (chance(each[EV_OAM]))
      {
         /* which sprite comes first, and now and then a part of one */
         if (chance(70))
         {
            w(0x2102, byte());
            w(0x2103, (uint8_t) ((chance(70) ? 0x80 : 0) | (byte() & 1)));
         }
         for (i = chance(50) ? below(4) : 0; i; i--)
            w(0x2104, byte());
      }
      if (chance(each[EV_MOSAIC]))
         w(0x2106, chance(60) ? 0 : byte());
      if (chance(each[EV_BLANK]))
         set_brightness(chance(60) ? 15 : byte());
      if (chance(each[EV_SETINI]))
      {
         /* interlace, pseudo hi-res and EXTBG, and now and then the height */
         setini ^= byte() & (chance(15) ? 0x4d : 0x49);
         w(0x2133, setini);
      }
      if (chance(each[EV_FLAGS]) && op_count < MAX_OPS)
      {
         ops[op_count].op = OP_READ;
         ops[op_count].address = chance(70) ? 0x213e : 0x2138;
         ops[op_count++].value = 0;
      }
      if (chance(each[EV_SKY]))
      {
         /* the fixed colour, the backdrop's, or both */
         uint32_t which = 1 + below(3);
         if (which & 1)
            w(0x2132, chance(10) ? 0xe0 : byte());
         if (which & 2)
         {
            uint32_t c = chance(20) ? 0 : rnd() >> 12;
            w(0x2121, 0);
            w(0x2122, (uint8_t) c);
            w(0x2122, (uint8_t) ((c >> 8) & 0x7f));
         }
      }
   }
}

static void play(Core* c, const Op* op)
{
   if (op->op == OP_WRITE)
      c->write(op->address, op->value);
   else if (op->op == OP_READ)
      c->flags = c->flags * 31 + c->read(op->address);
   else if (op->op == OP_CPU_WRITE)
      c->cpu_write(op->address, op->value);
   else if (op->op == OP_DMA)
      c->dma(op->value);
   else
   {
      if (!c->begun)
      {
         if (hdma)
            c->start_hdma();
         c->begin_frame(!skipped);
         c->begun = true;
      }
      if (c->next_line < c->height())
      {
         if (hdma)
            c->hdma();
         c->line(c->next_line++);
      }
   }
}

static void start_frame(Core* c)
{
   c->flags = 0;
   c->next_line = 0;
   c->begun = false;
   c->vram(vram);
   if (hdma || dma)
      c->ram(ram);
}

static void finish_frame(Core* c)
{
   c->flags = c->flags * 31 + c->read(0x213e);
   c->end_frame();
}

static void draw_frame(Core* c)
{
   int i;

   start_frame(c);
   for (i = 0; i < op_count; i++)
      play(c, &ops[i]);
   finish_frame(c);
}

/* What counts of a pixel: green has five bits like the others, but the original
 * also sets the one below them in bright colours that went through colour math */
#define PIXEL_BITS 0xffdf

/* Both cores side by side, to find what makes their registers different */
static void trace_frame(void)
{
   static const char* const names[] = {"write", "line", "read", "write", "DMA"};
   int i, k;

   start_frame(&core[0]);
   start_frame(&core[1]);
   for (i = 0; i < op_count; i++)
   {
      size_t size[2];
      const uint8_t* state[2];

      for (k = 0; k < 2; k++)
      {
         play(&core[k], &ops[i]);
         state[k] = core[k].state(&size[k]);
      }
      if (size[0] != size[1] || memcmp(state[0], state[1], size[0]))
      {
         printf("different after operation %d, line %d:", i, core[0].next_line);
         for (k = i < 14 ? 0 : i - 14; k <= i; k++)
            printf(" %s %04x %02x;", names[ops[k].op], ops[k].address, ops[k].value);
         printf("\n");
         break;
      }
   }
   for (; i < op_count - 1; i++)
      for (k = 0; k < 2; k++)
         play(&core[k], &ops[i + 1]);
   finish_frame(&core[0]);
   finish_frame(&core[1]);
}

/* the register writes of a frame, by line, without the colours and sprites */
static void print_frame(void)
{
   int i, y = 0, printed = -1;
   for (i = 0; i < op_count; i++)
   {
      if (ops[i].op == OP_LINE)
         y++;
      else if (y || (ops[i].address != 0x2104 && ops[i].address != 0x2122))
      {
         if (printed != y)
            printf("\nline %d:", y);
         if (ops[i].op == OP_READ)
            printf(" read %04x", ops[i].address);
         else if (ops[i].op == OP_DMA)
            printf(" DMA %d", ops[i].value);
         else
            printf(" %04x=%02x", ops[i].address, ops[i].value);
         printed = y;
      }
   }
   printf("\n");
}

static bool compare(uint32_t number, bool quiet)
{
   int width[2], height[2], pitch[2], x, y, different = 0, fx = -1, fy = -1;
   const uint8_t* p0 = core[0].picture(&width[0], &height[0], &pitch[0]);
   const uint8_t* p1 = core[1].picture(&width[1], &height[1], &pitch[1]);

   if (width[0] != width[1] || height[0] != height[1])
   {
      if (!quiet)
         printf("case %u (mode %d): the picture is %dx%d, not %dx%d\n", number, mode, width[0], height[0], width[1], height[1]);
      return false;
   }
   for (y = 0; y < height[0]; y++)
   {
      const uint16_t* a = (const uint16_t*) (p0 + y * pitch[0]);
      const uint16_t* b = (const uint16_t*) (p1 + y * pitch[1]);
      if (!memcmp(a, b, (size_t) width[0] * 2))
         continue;
      for (x = 0; x < width[0]; x++)
         if ((a[x] ^ b[x]) & PIXEL_BITS)
         {
            if (!different++)
               fx = x, fy = y;
         }
   }
   if (different && !quiet)
      printf("case %u (mode %d): %d pixels differ, the first at %d,%d: %04x, not %04x\n", number, mode, different, fx, fy,
             ((const uint16_t*) (p0 + fy * pitch[0]))[fx], ((const uint16_t*) (p1 + fy * pitch[1]))[fx]);
   if (core[0].flags != core[1].flags)
   {
      if (!quiet)
         printf("case %u (mode %d%s): $213E is different\n", number, mode, skipped ? ", skipped" : "");
      return false;
   }
   {
      size_t size[2], at;
      const uint8_t* a = core[0].state(&size[0]);
      const uint8_t* b = core[1].state(&size[1]);

      for (at = 0; at < size[0] && a[at] == b[at]; at++);
      if (size[0] != size[1] || at < size[0])
      {
         if (!quiet)
            printf("case %u (mode %d%s): the registers are different in the end, at %u: %02x, not %02x\n", number, mode, hdma && dma ? ", H-DMA, DMA" : hdma ? ", H-DMA" : dma ? ", DMA" : "",
                   (unsigned) at, a[at], b[at]);
         return false;
      }
   }
   return !different;
}

static void* find(void* so, const char* file, const char* name)
{
   void* p = dlsym(so, name);
   if (!p)
   {
      fprintf(stderr, "rendertest: %s has no %s\n", file, name);
      exit(2);
   }
   return p;
}

static void load(Core* c, const char* file)
{
   void* so = dlopen(file, RTLD_NOW | RTLD_LOCAL);
   if (!so)
   {
      fprintf(stderr, "rendertest: %s\n", dlerror());
      exit(2);
   }
   c->name = file;
   *(void**) &c->start = find(so, file, "rt_start");
   *(void**) &c->vram = find(so, file, "rt_vram");
   *(void**) &c->write = find(so, file, "rt_write");
   *(void**) &c->read = find(so, file, "rt_read");
   *(void**) &c->cpu_write = find(so, file, "rt_cpu_write");
   *(void**) &c->ram = find(so, file, "rt_ram");
   *(void**) &c->dma = find(so, file, "rt_dma");
   *(void**) &c->start_hdma = find(so, file, "rt_start_hdma");
   *(void**) &c->hdma = find(so, file, "rt_hdma");
   *(void**) &c->state = find(so, file, "rt_state");
   *(void**) &c->begin_frame = find(so, file, "rt_begin_frame");
   *(void**) &c->height = find(so, file, "rt_height");
   *(void**) &c->line = find(so, file, "rt_line");
   *(void**) &c->end_frame = find(so, file, "rt_end_frame");
   *(void**) &c->picture = find(so, file, "rt_picture");
   *(void**) &c->fill = find(so, file, "rt_fill");
   if (!c->start())
   {
      fprintf(stderr, "rendertest: %s does not start\n", file);
      exit(2);
   }
}

static double now(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (double) t.tv_sec + (double) t.tv_nsec * 1e-9;
}

int main(int argc, char** argv)
{
   uint32_t seed = 1, cases = 3000, n, failed = 0;
   int only_mode = -1, i, modes[8] = { 0 };
   bool keep_going = false, quiet = false, timed = false, dump = false, trace = false;
   int fill[2] = { -1, -1 };

   if (argc < 3)
   {
      fprintf(stderr, "usage: rendertest NEW.so REF.so [--seed N] [--cases N] [--mode N] [--keep-going] [--quiet] [--time] [--dump] [--trace]\n");
      return 2;
   }
   for (i = 3; i < argc; i++)
   {
      if (!strcmp(argv[i], "--seed") && i + 1 < argc)
         seed = (uint32_t) strtoul(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--cases") && i + 1 < argc)
         cases = (uint32_t) strtoul(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--mode") && i + 1 < argc)
         only_mode = atoi(argv[++i]) & 7;
      else if (!strcmp(argv[i], "--keep-going"))
         keep_going = true;
      else if (!strcmp(argv[i], "--quiet"))
         quiet = true;
      else if (!strcmp(argv[i], "--time"))
         timed = true;
      else if (!strcmp(argv[i], "--dump"))
         dump = true;
      else if (!strcmp(argv[i], "--trace"))
         trace = true;
      else if (!strcmp(argv[i], "--fill") && i + 2 < argc)
      {
         fill[0] = (int) strtol(argv[++i], NULL, 0);
         fill[1] = (int) strtol(argv[++i], NULL, 0);
      }
      else
      {
         fprintf(stderr, "rendertest: unknown option %s\n", argv[i]);
         return 2;
      }
   }
   load(&core[0], argv[1]);
   load(&core[1], argv[2]);

   for (n = 0; n < cases; n++)
   {
      int k, r;
      make_frame(seed + n, only_mode);
      modes[mode]++;
      if (trace)
         trace_frame();
      for (k = trace ? 2 : 0; k < 2; k++)
      {
         double t = now();
         if (fill[k] >= 0)
            core[k].fill((uint8_t) fill[k]);
         for (r = 0; r < (timed ? 20 : 1); r++)
            draw_frame(&core[k]);
         core[k].seconds += now() - t;
      }
      if (!compare(seed + n, quiet))
      {
         failed++;
         if (dump)
            print_frame();
         if (!keep_going)
         {
            n++;
            break;
         }
      }
   }
   printf("%u cases, %u differ (modes:", n, failed);
   for (i = 0; i < 8; i++)
      printf(" %d", modes[i]);
   printf(")\n");
   if (timed)
      printf("time: %.2f s, reference %.2f s (%.2f times as fast)\n", core[0].seconds, core[1].seconds, core[1].seconds / core[0].seconds);
   return failed ? 1 : 0;
}
