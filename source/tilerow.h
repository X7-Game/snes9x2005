#include "../copyright"

/* tilerow.h: the 256-pixel-wide tile renderers. Included by tile.c.
 *
 * Every way of drawing a tile (plain, or one of six kinds of colour math)
 * draws 8 pixels of one line like this:
 *
 *  - It works on 4 pixels at a time. The depth test and the test for
 *    transparent pixels are done on whole words, so 4 pixels that are
 *    transparent or hidden, and 4 that are all drawn, take one branch
 *    between them instead of one or two each.
 *  - Colour math looks at what is behind the 4 pixels first. Most of the
 *    time that is nothing at all, or black, and there is nothing to work
 *    out.
 *  - The colour math itself does 2 pixels at a time in one 32-bit word.
 *
 * DrawTileLines does that for the lines of a tile. On top of it are the
 * functions that draw one tile (for sprites, and for backgrounds with an
 * offset for each tile) and the ones that draw a row of tiles. Many games
 * change a scroll register on every line, so that each call draws a single
 * line of each tile: then it is the work around the 8 pixels that counts, and
 * a row does most of it once.
 *
 * All of this gives exactly the pixels and depths of the code it replaced
 * (tests/render checks it against that code). Little-endian only. */

#if defined(__GNUC__)
#define TILE_INLINE static inline __attribute__((always_inline))
#define TILE_NOINLINE static __attribute__((noinline))
#define TILE_LIKELY(x) __builtin_expect(!!(x), 1)
#define TILE_UNLIKELY(x) __builtin_expect(!!(x), 0)
typedef uint32_t __attribute__((may_alias)) tile_u32;
typedef struct { uint32_t v; } __attribute__((packed, may_alias)) tile_u32u;
#define LOADW(p)      (*(const tile_u32*)(p))
#define STOREW(p, x)  (*(tile_u32*)(p) = (x))
#define LOADU(p)      (((const tile_u32u*)(p))->v)
#define STOREU(p, x)  (((tile_u32u*)(p))->v = (x))
#else
#define TILE_INLINE static INLINE
#define TILE_NOINLINE static
#define TILE_LIKELY(x) (x)
#define TILE_UNLIKELY(x) (x)
TILE_INLINE uint32_t LOADU(const void* p)
{
   uint32_t v;
   memcpy(&v, p, 4);
   return v;
}
#define LOADW(p)      LOADU(p)
#define STOREU(p, x)  do { uint32_t x_ = (x); memcpy((p), &x_, 4); } while (0)
#define STOREW(p, x)  STOREU(p, x)
#endif

/* The colour math of a tile, as in $2131: add or subtract, and halve the
 * result ("1_2") where the sub-screen has a pixel. FADD1_2 and FSUB1_2 are for
 * when the sub-screen is not used: they halve with the fixed colour. */
enum
{
   TILE_PLAIN   = 0,
   TILE_ADD     = BACKDROP_ADD,
   TILE_ADD1_2  = BACKDROP_ADD1_2,
   TILE_SUB     = BACKDROP_SUB,
   TILE_SUB1_2  = BACKDROP_SUB1_2,
   TILE_FADD1_2 = BACKDROP_SUB1_2 + 1,
   TILE_FSUB1_2
};

#define X4(b) ((uint32_t) (b) * 0x01010101u)
#define HIGHS 0x80808080u

/* Bit 7 of each byte: that byte of p (a pixel) is not 0. */
#if defined(__mips_dsp)
typedef signed char tile_v4 __attribute__((vector_size(4)));
typedef short tile_v2 __attribute__((vector_size(4)));
#define OPAQUE4(p) ((uint32_t) __builtin_mips_addu_s_qb((tile_v4) (uint32_t) (p), (tile_v4) 0x7f7f7f7fu))
#else
#define OPAQUE4(p) ((((p) & 0x7f7f7f7fu) + 0x7f7f7f7fu) | (p))
#endif

#if defined(__GNUC__)
#define SWAP4(p) __builtin_bswap32(p)
#else
#define SWAP4(p) (((p) << 24) | (((p) & 0xff00) << 8) | (((p) >> 8) & 0xff00) | ((p) >> 24))
#endif

/* Colour math on two RGB565 pixels at once: a and b hold one in each half.
 * Green has 5 bits, like the others, and the one below them is 0 in every
 * colour; only halving leaves half a step in it.
 *
 * (a & b) + ((a ^ b) >> 1), without each field's lowest bit in the shift, is
 * half the sum of every field, and no field can spill into the next one. The
 * top bit of a half sum says that the sum itself did not fit. */
#if GREEN_SHIFT_BITS != 6
#error "tilerow.h is written for RGB565"
#endif

TILE_INLINE uint32_t ADD2(uint32_t a, uint32_t b)
{
   uint32_t x = a ^ b;
   uint32_t half = (a & b) + ((x & 0xf79ef79eu) >> 1);
   uint32_t over = half & 0x84108410u;
   uint32_t sum = ((half ^ over) << 1) | (x & 0x08410841u);
   return sum | ((over << 1) - (over >> 4));
}

TILE_INLINE uint32_t ADDHALF2(uint32_t a, uint32_t b)
{
   return (a & b) + (((a ^ b) & 0xf7def7deu) >> 1);
}

/* a - b as a + (31 - b) + 1: half of that, rounded up, has its top bit set
 * where a >= b. */
TILE_INLINE uint32_t SUB2(uint32_t a, uint32_t b)
{
   uint32_t x = a ^ b;
   uint32_t half = (a | ~b) - ((~x & 0xf7def7deu) >> 1);
   uint32_t fits = half & 0x84108410u;
   uint32_t diff = ((half ^ fits) << 1) | (x & 0x08010801u);
   return diff & ((fits << 1) - (fits >> 4));
}

TILE_INLINE uint32_t SUBHALF2(uint32_t a, uint32_t b)
{
   uint32_t t = (((a >> 1) & 0x7bef7befu) | 0x84108410u) - ((b >> 1) & 0x7bef7befu);
   uint32_t fits = t & 0x84108410u;
   return t & ((fits - (fits >> 4)) | ((fits >> 5) & 0x00200020u));
}

TILE_INLINE uint32_t MathFixed2(const int kind, uint32_t c, uint32_t fixed)
{
   switch (kind)
   {
   case TILE_ADD:
   case TILE_ADD1_2:  return ADD2(c, fixed);
   case TILE_SUB:
   case TILE_SUB1_2:  return SUB2(c, fixed);
   case TILE_FADD1_2: return ADDHALF2(c, fixed);
   case TILE_FSUB1_2: return SUBHALF2(c, fixed);
   default:           return c;
   }
}

TILE_INLINE uint32_t MathSub2(const int kind, uint32_t c, uint32_t sub)
{
   switch (kind)
   {
   case TILE_ADD:     return ADD2(c, sub);
   case TILE_ADD1_2:  return ADDHALF2(c, sub);
   case TILE_SUB:     return SUB2(c, sub);
   case TILE_SUB1_2:  return SUBHALF2(c, sub);
   default:           return c;
   }
}

/* in most games it's black if there is anything on the sub-screen */
#define FIXED_CHANGES(kind, fixed) ((fixed) != 0 || (kind) == TILE_FADD1_2 || (kind) == TILE_FSUB1_2)

/* two pixels whose sub-screen depths (sd, one byte each) are not alike:
 * 0 = nothing behind, 1 = the fixed colour, more = the sub-screen's pixel */
TILE_INLINE uint32_t MathMixed2(const int kind, uint32_t c, uint32_t sd, uint32_t fixed, uint32_t sub)
{
   uint32_t f = FIXED_CHANGES(kind, fixed) ? MathFixed2(kind, c, fixed) : c;
   uint32_t s = MathSub2(kind, c, sub);
   uint32_t lo = (sd & 0xff) == 0 ? c : (sd & 0xff) == 1 ? f : s;
   uint32_t hi = (sd & 0xff00) == 0 ? c : (sd & 0xff00) == 0x100 ? f : s;
   return (lo & 0xffff) | (hi & 0xffff0000u);
}

/* What the line functions need to know that does not change from tile to
 * tile. */
typedef struct
{
   int32_t  Delta;               /* from a screen pixel to its sub-screen pixel */
   int32_t  SubDepth;            /* from a depth to its sub-screen depth */
   const uint8_t*  FirstLine;    /* see FIXED_COLOUR */
   const uint32_t* FixedColours;
   uint32_t FixedColourMask;
} TileMath;

/* The fixed colour (twice) on the line that the depth at dp is for. A tile can
 * begin up to 7 pixels to the left of the screen, on the line before. */
#define FIXED_COLOUR(m, dp) \
   ((m)->FixedColours[((uint32_t) ((dp) - (m)->FirstLine) / (IMAGE_WIDTH)) & (m)->FixedColourMask])

TILE_INLINE uint8_t* GetTileMath(const int kind, TileMath* m)
{
   if (kind == TILE_PLAIN)
      return GFX.DB;
   m->Delta = GFX.Delta;
   m->SubDepth = (int32_t) (GFX.SubZBuffer - GFX.ZBuffer);
   m->FirstLine = GFX.ZBuffer - 8;
   m->FixedColours = GFX.FixedColours;
   m->FixedColourMask = GFX.FixedColourMask;
   return GFX.ZBuffer;
}

/* The colour o bytes into a palette. With an address in two parts a pixel takes
 * three instructions: its byte, its colour, and the store. That load leaves
 * anything in the upper half. */
#if defined(__mips_dsp)
#define COLOUR_AT(pal, o) ((uint32_t) __builtin_mips_lhx((void*) (pal), (int32_t) (o)))
#else
#define COLOUR_AT(pal, o) ((uint32_t) *(const uint16_t*) ((const uint8_t*) (pal) + (o)))
#endif

/* Where the colour of pixel n of 4 is, in bytes. In a tile with up to 16
 * colours (Many is false) all four pixels can be doubled in one go. */
#define COLOUR_PLACES(Many, p) ((Many) ? (p) : (p) << 1)
#define COLOUR_PLACE(Many, q, n) ((Many) ? (((q) >> (8 * (n))) & 0xff) << 1 : ((q) >> (8 * (n))) & 0xff)
#define PIXEL_COLOUR(Many, pal, q, n) COLOUR_AT(pal, COLOUR_PLACE(Many, q, n))

TILE_INLINE uint32_t TwoColours(uint32_t First, uint32_t Second)
{
#if defined(__mips_isa_rev) && __mips_isa_rev >= 2
   union { uint32_t Both; struct { uint32_t First : 16, Second : 16; } Half; } c;
   c.Both = First;
   c.Half.Second = Second;
   return c.Both;
#else
   return (First & 0xffff) | (Second << 16);
#endif
}

/* The colours of 4 pixels, two in each word. */
#define PIXEL_COLOURS(Many, p, pal, c01, c23) \
   do { \
      const uint32_t q_ = COLOUR_PLACES(Many, p); \
      c01 = TwoColours(PIXEL_COLOUR(Many, pal, q_, 0), PIXEL_COLOUR(Many, pal, q_, 1)); \
      c23 = TwoColours(PIXEL_COLOUR(Many, pal, q_, 2), PIXEL_COLOUR(Many, pal, q_, 3)); \
   } while (0)

TILE_INLINE void MathLine4(const int kind, uint32_t* c01, uint32_t* c23, const uint16_t* sp, const uint8_t* dp, const TileMath* m)
{
   uint32_t sd = LOADU(dp + m->SubDepth);

   if (sd == 0)
      return;
   if (sd == X4(1))
   {
      uint32_t fixed = FIXED_COLOUR(m, dp);
      if (FIXED_CHANGES(kind, fixed))
      {
         *c01 = MathFixed2(kind, *c01, fixed);
         *c23 = MathFixed2(kind, *c23, fixed);
      }
      return;
   }
   if (kind == TILE_FADD1_2 || kind == TILE_FSUB1_2)
   {
      uint32_t fixed = FIXED_COLOUR(m, dp);
      *c01 = MathMixed2(kind, *c01, sd, fixed, 0);
      *c23 = MathMixed2(kind, *c23, sd >> 16, fixed, 0);
   }
   else
   {
      uint32_t s01 = LOADU(sp + m->Delta);
      uint32_t s23 = LOADU(sp + m->Delta + 2);
      if (((sd + X4(0x7e)) & HIGHS) == HIGHS)
      {
         *c01 = MathSub2(kind, *c01, s01);
         *c23 = MathSub2(kind, *c23, s23);
      }
      else
      {
         uint32_t fixed = FIXED_COLOUR(m, dp);
         *c01 = MathMixed2(kind, *c01, sd, fixed, s01);
         *c23 = MathMixed2(kind, *c23, sd >> 16, fixed, s23);
      }
   }
}

/* the two lower and the two upper bytes of a word, each in a half of its own */
#if defined(__mips_dsp)
#define LOWER_BYTES(x) ((uint32_t) __builtin_mips_preceu_ph_qbr((tile_v4) (uint32_t) (x)))
#define UPPER_BYTES(x) ((uint32_t) __builtin_mips_preceu_ph_qbl((tile_v4) (uint32_t) (x)))
#else
#define LOWER_BYTES(x) (((x) & 0xff) | (((x) & 0xff00) << 8))
#define UPPER_BYTES(x) ((((x) >> 16) & 0xff) | (((x) >> 8) & 0xff0000))
#endif

/* Stores those of 4 pixels that have their byte of mask set (to 0xff). Which
 * ones is anybody's guess, and a branch that is guessed wrong takes as long as
 * all of this. */
TILE_INLINE void StoreSome4(uint16_t* sp, uint32_t c01, uint32_t c23, uint32_t mask)
{
   uint32_t m01 = LOWER_BYTES(mask);
   uint32_t m23 = UPPER_BYTES(mask);
   uint32_t s01 = LOADU(sp);
   uint32_t s23 = LOADU(sp + 2);

   m01 |= m01 << 8;
   m23 |= m23 << 8;
   STOREU(sp, s01 ^ ((s01 ^ c01) & m01));
   STOREU(sp + 2, s23 ^ ((s23 ^ c23) & m23));
}

/* 4 pixels: those with bit 7 of their byte set in v are drawn */
TILE_INLINE void DrawSome4(const int kind, const bool Many, uint32_t p, uint32_t v, uint32_t d, uint16_t* sp, uint8_t* dp, const uint16_t* pal, uint32_t z2, const TileMath* m)
{
   uint32_t c01, c23;

   PIXEL_COLOURS(Many, p, pal, c01, c23);
   if (kind != TILE_PLAIN)
      MathLine4(kind, &c01, &c23, sp, dp, m);
   if (v == HIGHS)
   {
      STOREU(dp, z2);
      sp[0] = (uint16_t) c01;
      sp[1] = (uint16_t) (c01 >> 16);
      sp[2] = (uint16_t) c23;
      sp[3] = (uint16_t) (c23 >> 16);
   }
   else
   {
      uint32_t mask = (v << 1) - (v >> 7);
      STOREU(dp, d ^ ((d ^ z2) & mask));
      StoreSome4(sp, c01, c23, mask);
   }
}

/* 8 pixels of one line: p0 and p1 are their palette indexes, leftmost in the
 * lowest byte. z1 is ZTEST(depth to compare with), z2 the new depth in every
 * byte. Depths are far below 128, so the subtraction below cannot borrow from
 * the next byte, and leaves bit 7 set where the pixel is in front. */
#define ZTEST(z) (X4(z) + 0x7f7f7f7fu)

TILE_INLINE void DrawLine8(const int kind, const bool Many, uint32_t p0, uint32_t p1, uint16_t* sp, uint8_t* dp, const uint16_t* pal, uint32_t z1, uint32_t z2, const TileMath* m)
{
   uint32_t d0 = LOADU(dp);
   uint32_t d1 = LOADU(dp + 4);
   uint32_t v0 = OPAQUE4(p0) & (z1 - d0) & HIGHS;
   uint32_t v1 = OPAQUE4(p1) & (z1 - d1) & HIGHS;

   if (v0)
      DrawSome4(kind, Many, p0, v0, d0, sp, dp, pal, z2, m);
   if (v1)
      DrawSome4(kind, Many, p1, v1, d1, sp + 4, dp + 4, pal, z2, m);
}

/* 8 pixels that are all drawn */
TILE_INLINE void DrawAll8(const bool Many, uint32_t p0, uint32_t p1, uint16_t* sp, const uint16_t* pal)
{
   p0 = COLOUR_PLACES(Many, p0);
   p1 = COLOUR_PLACES(Many, p1);
   sp[0] = (uint16_t) PIXEL_COLOUR(Many, pal, p0, 0);
   sp[1] = (uint16_t) PIXEL_COLOUR(Many, pal, p0, 1);
   sp[2] = (uint16_t) PIXEL_COLOUR(Many, pal, p0, 2);
   sp[3] = (uint16_t) PIXEL_COLOUR(Many, pal, p0, 3);
   sp[4] = (uint16_t) PIXEL_COLOUR(Many, pal, p1, 0);
   sp[5] = (uint16_t) PIXEL_COLOUR(Many, pal, p1, 1);
   sp[6] = (uint16_t) PIXEL_COLOUR(Many, pal, p1, 2);
   sp[7] = (uint16_t) PIXEL_COLOUR(Many, pal, p1, 3);
}

/* Hardly any game has more than one palette for the lines that are drawn
 * together, so there are functions for these, and others that need not look. */
#define PALETTE_LINES 256

/* LineCount lines of one tile: bp is the first one in the tile cache. Mask, if
 * it is not NULL, has a byte for each of the 8 pixels: 0xff to draw it. PalStep
 * is from a line's colours to the next one's (0 or PALETTE_LINES), and z1 and
 * z2 are as in DrawLine8.
 *
 * This is where most games spend more time than anywhere else, and it needs
 * every register that there is. */
TILE_INLINE void DrawTileLines(const int kind, const bool Many, const uint32_t PalStep, uint32_t Tile, const uint8_t* bp, uint16_t* sp, uint8_t* dp, uint32_t LineCount, const uint16_t* pal, uint32_t z1, uint32_t z2, const uint32_t* Mask, const TileMath* m)
{
   const uint32_t ppl = GFX.PPL;
   const int32_t step = (Tile & V_FLIP) ? -8 : 8;

   for (;;)
   {
      uint32_t a0 = LOADW(bp);
      uint32_t a1 = LOADW(bp + 4);
      uint32_t d0 = LOADU(dp);
      uint32_t d1 = LOADU(dp + 4);
      uint32_t p0, p1, v0, v1;

again:
      p0 = a0;
      p1 = a1;
      if (Tile & H_FLIP)
      {
         p0 = SWAP4(a1);
         p1 = SWAP4(a0);
      }
      if (Mask)
      {
         p0 &= Mask [0];
         p1 &= Mask [1];
      }
      v0 = OPAQUE4(p0) & (z1 - d0);
      v1 = OPAQUE4(p1) & (z1 - d1);

      if (kind == TILE_PLAIN && (v0 & v1 & HIGHS) == HIGHS)
      {
         STOREU(dp, z2);
         STOREU(dp + 4, z2);
         if (--LineCount == 0)
         {
            DrawAll8(Many, p0, p1, sp, pal);
            return;
         }
         /* The next line can do nothing until these are here. */
         bp += step;
         dp += ppl;
         a0 = LOADW(bp);
         a1 = LOADW(bp + 4);
         d0 = LOADU(dp);
         d1 = LOADU(dp + 4);
         DrawAll8(Many, p0, p1, sp, pal);
         sp += ppl;
         pal += PalStep;
         goto again;
      }
      v0 &= HIGHS;
      v1 &= HIGHS;
      if (v0)
         DrawSome4(kind, Many, p0, v0, d0, sp, dp, pal, z2, m);
      if (v1)
         DrawSome4(kind, Many, p1, v1, d1, sp + 4, dp + 4, pal, z2, m);
      if (--LineCount == 0)
         return;
      bp += step;
      dp += ppl;
      sp += ppl;
      pal += PalStep;
   }
}

/* a background or sprite tile with more than 16 colours */
#define MANY_COLOURS (BG.BitShift == 8)

/* one tile, for DrawTilePtr and DrawClippedTilePtr */
TILE_INLINE void DrawOneTile(const int kind, const bool Many, const uint32_t PalStep, uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint32_t* Mask)
{
   TILE_PREAMBLE_VARS();
   uint8_t* depth;
   TileMath m;
   (void) l;
   if (!LineCount)
      return;
   TILE_PREAMBLE_CODE();
   depth = GetTileMath(kind, &m);
   DrawTileLines(kind, Many, PalStep, Tile, pCache + ((Tile & V_FLIP) ? 56 - StartLine : StartLine),
                 (uint16_t*) GFX.S + Offset, depth + Offset, LineCount, ScreenColors,
                 ZTEST(GFX.Z1), X4(GFX.Z2), Mask, &m);
}

/* A tile of a sprite in hi-res: each pixel is two columns wide, and two rows
 * high if two rows of the picture make a line. Sprites are drawn before the
 * backgrounds, so what is in front of what is the same for all of these. */
#define WIDE4(p) ((((p) & 0xff) | (((p) & 0xff00) << 8)) * 0x0101u)

TILE_INLINE void DrawWideTile(const bool TwoRows, uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount, uint32_t m0, uint32_t m1)
{
   TILE_PREAMBLE_VARS();
   const uint8_t* bp;
   uint16_t* sp = (uint16_t*) GFX.S + Offset;
   uint8_t* dp = GFX.DB + Offset;
   const uint32_t z1 = ZTEST(GFX.Z1);
   const uint32_t z2 = X4(GFX.Z2);
   const uint32_t next = GFX.RealPitch >> 1;
   const uint32_t line = GFX.PPL << GFX.TwoRows;
   const uint32_t PalStep = BG.DirectColourMode ? 0 : GFX.ColourStep;
   (void) l;
   if (!LineCount)
      return;
   TILE_PREAMBLE_CODE();
   bp = pCache + ((Tile & V_FLIP) ? 56 - StartLine : StartLine);

   for (; LineCount; LineCount--, bp += (Tile & V_FLIP) ? -8 : 8, sp += line, dp += line, ScreenColors += PalStep)
   {
      uint32_t p0 = LOADW(bp), p1 = LOADW(bp + 4);

      if (Tile & H_FLIP)
      {
         uint32_t p = SWAP4(p1);
         p1 = SWAP4(p0);
         p0 = p;
      }
      p0 &= m0;
      p1 &= m1;
      if (p0)
      {
         DrawLine8(TILE_PLAIN, true, WIDE4(p0), WIDE4(p0 >> 16), sp, dp, ScreenColors, z1, z2, NULL);
         if (TwoRows)
            DrawLine8(TILE_PLAIN, true, WIDE4(p0), WIDE4(p0 >> 16), sp + next, dp + next, ScreenColors, z1, z2, NULL);
      }
      if (p1)
      {
         DrawLine8(TILE_PLAIN, true, WIDE4(p1), WIDE4(p1 >> 16), sp + 8, dp + 8, ScreenColors, z1, z2, NULL);
         if (TwoRows)
            DrawLine8(TILE_PLAIN, true, WIDE4(p1), WIDE4(p1 >> 16), sp + 8 + next, dp + 8 + next, ScreenColors, z1, z2, NULL);
      }
   }
}

#define WIDE_TILE_FUNCTIONS(NAME, TWO_ROWS) \
void DrawTile16##NAME(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount) \
{ \
   DrawWideTile(TWO_ROWS, Tile, Offset, StartLine, LineCount, ~0u, ~0u); \
} \
void DrawClippedTile16##NAME(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount) \
{ \
   TILE_CLIP_PREAMBLE_VARS(); \
   TILE_CLIP_PREAMBLE_CODE(); \
   DrawWideTile(TWO_ROWS, Tile, Offset, StartLine, LineCount, d1, d2); \
}

WIDE_TILE_FUNCTIONS(x2, false)
WIDE_TILE_FUNCTIONS(x2x2, true)

/* A tile of a row that has something to draw */
typedef struct
{
   const uint8_t* Lines;         /* the first one to draw, in the tile cache */
   uint32_t       Tile;          /* from the tile map; from bit 16 on, its column */
} RowTile;
#define ROW_TILES 66

/* draws those at the left and right end of the row that are partly outside */
typedef void (*MaskedTileRenderer)(uint32_t Tile, const uint8_t* bp, uint16_t* sp, uint8_t* dp, uint32_t LineCount, const uint16_t* pal, uint32_t z2, const uint32_t* Mask, const TileMath* m);

/* Tiles side by side, from the pixel at Offset on: LineCount lines of each,
 * from line StartLine / 8. A tile's priority bit picks its depth from
 * Depths.
 *
 * The first loop finds the tiles that there is something of to draw. A tile
 * takes longer to draw than its pixels take to come from memory, so the second
 * one asks for them two tiles ahead. */
TILE_INLINE void DrawTileRow(const int kind, const bool Many, const uint32_t PalStep, MaskedTileRenderer DrawMasked, const TileSpan* Spans, uint32_t SpanCount, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint8_t* Depths)
{
   RowTile List [ROW_TILES + 2];
   RowTile* n = List;
   RowTile* End [4];
   uint32_t s;

   {
      uint8_t* const buffer = BG.Buffer;
      uint8_t* const buffered = BG.Buffered;
      const uint32_t shift = BG.TileShift;
      const uint32_t base = BG.TileAddress >> shift;
      const uint32_t mask = 0xffff >> shift;
      uint32_t Column = 0;

      for (s = 0; s != SpanCount; s++)
      {
         const uint16_t* t = Spans [s].Tiles;
         const uint16_t* const end = t + Spans [s].Count;
         uint32_t blank = ~0u;      /* the last one was, and often all others are the same */

         /* the next row of the tile map: two lines of the data cache */
         PREFETCH(t + 32);
         PREFETCH((const uint8_t*) ((uintptr_t) (t + 32) ^ 32));

         for (; t != end; t++, Column += 1 << 16)
         {
            const uint32_t Tile = *t;
            uint32_t number, state;
            if (Tile == blank)
               continue;
            number = (base + (Tile & 0x3ff)) & mask;
            state = buffered [number];
            if (TILE_UNLIKELY(!state))
               state = buffered [number] = ConvertTile(buffer + (number << 6), number << shift);
            if (state == BLANK_TILE)
            {
               blank = Tile;
               continue;
            }
            n->Lines = buffer + (number << 6) + (StartLine ^ ((0u - (Tile >> 15)) & 56));
            n->Tile = Tile | Column;
            n++;
         }
         End [s] = n;
      }
   }

   if (n != List)
   {
      const uint32_t palmask = BG.PaletteMask;
      uint32_t palshift = BG.PaletteShift;
      const uint16_t* colours;
      uint16_t* const sp = (uint16_t*) GFX.S + Offset;
      uint8_t* dp;
      const RowTile* t = List;
      /* to the other half of a tile, if the lines are in both */
      const uint32_t Half = (StartLine ^ (StartLine + ((LineCount - 1) << 3))) & 32;
      uint32_t z[2];
      TileMath m;

      if (BG.DirectColourMode)
      {
         if (IPPU.DirectColourMapsNeedRebuild)
            S9xBuildDirectColourMaps();
         colours = DirectColourMaps[0];
         palshift = 8;
      }
      else
         colours = &GFX.RowColours[BG.StartPalette];
      dp = GetTileMath(kind, &m) + Offset;
      z[0] = X4(Depths[0]);
      z[1] = X4(Depths[1]);
      n[0].Lines = n[1].Lines = n[-1].Lines;
      PREFETCH(List[0].Lines);
      PREFETCH(List[1].Lines);

      for (s = 0; s != SpanCount; s++)
      {
         const uint32_t* const Mask = Spans [s].Mask;
         const bool Masked = (Mask [0] & Mask [1]) != 0xffffffff;
         for (; t != End [s]; t++)
         {
            const uint32_t Tile = t->Tile;
            const uint32_t x = (Tile >> 16) << 3;
            const uint32_t z2 = z[(Tile >> 13) & 1];
            const uint16_t* const pal = colours + (((Tile >> 10) & palmask) << palshift);
            PREFETCH(t[2].Lines);
            PREFETCH((const uint8_t*) ((uintptr_t) t[2].Lines ^ Half));
            if (TILE_UNLIKELY(Masked))
               (*DrawMasked)(Tile, t->Lines, sp + x, dp + x, LineCount, pal, z2, Mask, &m);
            else
               DrawTileLines(kind, Many, PalStep, Tile, t->Lines, sp + x, dp + x, LineCount, pal, z2 + 0x7f7f7f7fu, z2, NULL, &m);
         }
      }
   }
}

/* The tiles of sprites, from Tiles up to End. After that there has to be room
 * for two more. They were chosen to be on the picture and to have something to
 * draw, and each one has its own place, number of lines, palette and depth. */
typedef void (*MaskedOBJRenderer)(const OBJTile* t, uint16_t* sp, uint8_t* dp, uint32_t z1, const TileMath* m);

TILE_INLINE void DrawOBJTiles(const int kind, const uint32_t PalStep, MaskedOBJRenderer DrawMasked, const OBJTile* t, OBJTile* End)
{
   uint16_t* const sp = (uint16_t*) GFX.S;
   const uint32_t z1 = ZTEST(GFX.Z1);
   uint8_t* dp;
   TileMath m;

   dp = GetTileMath(kind, &m);
   End[0].Lines = End[1].Lines = End[-1].Lines;
   PREFETCH(t[0].Lines);
   PREFETCH(t[1].Lines);
   do
   {
      const uint32_t Bits = t->Bits;

      PREFETCH(t[2].Lines);
      if (TILE_UNLIKELY(Bits >> 24))
         (*DrawMasked)(t, sp, dp, z1, &m);
      else
         DrawTileLines(kind, false, PalStep, Bits, t->Lines, sp + t->Offset, dp + t->Offset, Bits & 0xff, t->Colours, z1, X4(Bits >> 16), NULL, &m);
   } while (++t != End);
}

TILE_INLINE void DrawOBJPart(const int kind, const OBJTile* t, uint16_t* sp, uint8_t* dp, uint32_t z1, const TileMath* m)
{
   const uint32_t StartPixel = t->Bits >> 28;
   const uint32_t Width = ((t->Bits >> 24) & 15) - StartPixel;
   uint32_t Mask [2];
   TILE_CLIP_PREAMBLE_VARS();
   TILE_CLIP_PREAMBLE_CODE();
   Mask [0] = d1;
   Mask [1] = d2;
   DrawTileLines(kind, false, GFX.ColourStep, t->Bits, t->Lines, sp + t->Offset, dp + t->Offset, t->Bits & 0xff, t->Colours, z1, X4((t->Bits >> 16) & 0xff), Mask, m);
}

/* Mode 7: columns Left to Right - 1 of line Line. The background is a map of
 * 128 x 128 tiles, stretched and turned: the first pixel is at X, Y in it and
 * every next one DX, DY further, all in 1/256 pixels.
 *
 * In video memory every even byte is a tile's number in the map, and every odd
 * one a pixel of a tile. Here they have been copied to a place of their own
 * each: that is half as much memory to go through, and a place in it is found
 * with less work. That work is what takes the time, so there is a loop for
 * lines that are not turned (DY is 0), and one for those that are not stretched
 * either. */
#define MODE7_BITS 18
#define MODE7_SIZE (1 << MODE7_BITS)      /* of the map, in 1/256 pixels */

static uint8_t Mode7Map [0x4000] __attribute__((aligned(64)));
static uint8_t Mode7Tiles [0x4000] __attribute__((aligned(64)));

/* the pixels of a line, before they are drawn */
static uint8_t Mode7Row [8 + SNES_WIDTH + 8] __attribute__((aligned(8)));

/* The Size lowest bits of From, in place of those at Pos in To */
#if defined(__mips_isa_rev) && __mips_isa_rev >= 2
#define INSERT_BITS(To, From, Pos, Size) __asm__("ins\t%0,%1," #Pos "," #Size : "+d" (To) : "d" (From))
#else
#define INSERT_BITS(To, From, Pos, Size) \
   ((To) = ((To) & ~((0xffffffffu >> (32 - (Size))) << (Pos))) | (((From) & (0xffffffffu >> (32 - (Size)))) << (Pos)))
#endif

/* SHIFT_IN: the Size highest bits of To become its lowest ones, with From in
 * front. EVEN_BYTES: the even bytes of two words. */
#if defined(__mips_dspr2)
#define SHIFT_IN(To, From, Size) ((To) = (uint32_t) __builtin_mips_prepend((int32_t) (To), (int32_t) (From), 32 - (Size)))
#define EVEN_BYTES(a, b) ((uint32_t) __builtin_mips_precr_qb_ph((tile_v2) (uint32_t) (b), (tile_v2) (uint32_t) (a)))
#else
#define SHIFT_IN(To, From, Size) ((To) = ((From) << (Size)) | ((To) >> (32 - (Size))))
#define EVEN_BYTES(a, b) \
   (((a) & 0xff) | (((a) >> 8) & 0xff00) | (((b) << 16) & 0xff0000) | (((b) << 8) & 0xff000000u))
#endif

#if defined(__mips_dsp)
#define BYTE_AT(p, i) ((uint32_t) __builtin_mips_lbux((void*) (p), (int32_t) (i)))
#define ODD_BYTES(a, b) ((uint32_t) __builtin_mips_precrq_qb_ph((tile_v2) (uint32_t) (b), (tile_v2) (uint32_t) (a)))
#else
#define BYTE_AT(p, i) ((uint32_t) (p)[i])
#define ODD_BYTES(a, b) \
   ((((a) >> 8) & 0xff) | (((a) >> 16) & 0xff00) | (((b) << 8) & 0xff0000) | ((b) & 0xff000000u))
#endif

/* Brings the copies up to date. For every 64 bytes of video memory there is a
 * flag of the cache for 256-colour tiles, which is 0 after they were changed. */
void CopyMode7(void)
{
   uint8_t* const Copied = IPPU.TileCached [TILE_8BIT];
   uint32_t n, i;

   for (n = 0; n < 512; n++)
   {
      const uint8_t* from = Memory.VRAM + n * 64;
      uint8_t* map = Mode7Map + n * 32;
      uint8_t* tile = Mode7Tiles + n * 32;

      if (!(n & 3) && LOADW(Copied + n) == X4(MODE7_COPIED))
      {
         n += 3;
         continue;
      }
      if (Copied [n] == MODE7_COPIED)
         continue;
      Copied [n] = MODE7_COPIED;
      /* changes come in large pieces, most of them */
      PREFETCH(from + 128);
      PREFETCH(from + 160);
      NEW_LINE(map);
      NEW_LINE(tile);
      for (i = 0; i < 32; i += 4, from += 8)
      {
         uint32_t w0 = LOADW(from);
         uint32_t w1 = LOADW(from + 4);
         STOREW(map + i, EVEN_BYTES(w0, w1));
         STOREW(tile + i, ODD_BYTES(w0, w1));
      }
   }
}

/* All loops can put palette indexes in p, or if it is NULL colours in sp. X and
 * Y are shifted up here, so that the map begins again where they overflow. */
#define MODE7_PUT(n, Pixel) \
   do { \
      if (p) \
         p [n] = (uint8_t) (Pixel); \
      else \
         sp [n] = (uint16_t) COLOUR_AT(pal, (Pixel) << 1); \
   } while (0)

#define MODE7_TURNED_PIXEL(n) \
   do { \
      uint32_t place = X; \
      uint32_t pixel = X >> 22; \
      const uint32_t line = Y >> 22; \
      const uint32_t row = Y >> 25; \
      X += DX; \
      Y += DY; \
      SHIFT_IN(place, row, 7); \
      INSERT_BITS(pixel, line, 3, 3); \
      place = BYTE_AT(Mode7Map, place); \
      INSERT_BITS(pixel, place, 6, 26); \
      pixel = BYTE_AT(Mode7Tiles, pixel); \
      MODE7_PUT(n, pixel); \
   } while (0)

TILE_INLINE void Mode7Turned(uint8_t* p, uint16_t* sp, const uint16_t* pal, uint32_t X, uint32_t Y, uint32_t DX, uint32_t DY, int32_t n)
{
   X <<= 32 - MODE7_BITS;
   Y <<= 32 - MODE7_BITS;
   DX <<= 32 - MODE7_BITS;
   DY <<= 32 - MODE7_BITS;
   do
   {
      MODE7_TURNED_PIXEL(0);
      MODE7_TURNED_PIXEL(1);
      MODE7_TURNED_PIXEL(2);
      MODE7_TURNED_PIXEL(3);
      if (p)
         p += 4;
      else
         sp += 4;
   } while ((n -= 4) > 0);
}

#define MODE7_STRAIGHT_PIXEL(n) \
   do { \
      uint32_t pixel = BYTE_AT(map, X >> 25) << 6; \
      const uint32_t column = X >> 22; \
      X += DX; \
      INSERT_BITS(pixel, column, 0, 3); \
      pixel = BYTE_AT(tile0, pixel); \
      MODE7_PUT(n, pixel); \
   } while (0)

TILE_INLINE void Mode7Straight(uint8_t* p, uint16_t* sp, const uint16_t* pal, uint32_t X, uint32_t Y, uint32_t DX, int32_t n)
{
   /* the row of the map, and in tile 0 the row that these pixels are in */
   const uint8_t* map = Mode7Map + ((Y >> 4) & 0x3f80);
   const uint8_t* tile0 = Mode7Tiles + ((Y >> 5) & 0x38);

   X <<= 32 - MODE7_BITS;
   DX <<= 32 - MODE7_BITS;
   do
   {
      MODE7_STRAIGHT_PIXEL(0);
      MODE7_STRAIGHT_PIXEL(1);
      MODE7_STRAIGHT_PIXEL(2);
      MODE7_STRAIGHT_PIXEL(3);
      if (p)
         p += 4;
      else
         sp += 4;
   } while ((n -= 4) > 0);
}

/* Neither turned nor stretched: whole tiles, and the first one can begin up to
 * 7 pixels in front of p. */
TILE_NOINLINE void Mode7Unscaled(uint8_t* p, uint32_t X, uint32_t Y, int32_t n)
{
   const uint8_t* map = Mode7Map + ((Y >> 4) & 0x3f80);
   const uint8_t* tile0 = Mode7Tiles + ((Y >> 5) & 0x38);
   uint32_t place = (X >> 11) & 0x7f;

   X = (X >> 8) & 7;
   p -= X;
   n += X;
   do
   {
      const uint8_t* tile = tile0 + (map[place] << 6);
      uint32_t p0 = LOADW(tile);
      uint32_t p1 = LOADW(tile + 4);

      place = (place + 1) & 0x7f;
      STOREU(p, p0);
      STOREU(p + 4, p1);
      p += 8;
   } while ((n -= 8) > 0);
}

TILE_NOINLINE void Mode7TurnedRow(uint8_t* p, uint32_t X, uint32_t Y, uint32_t DX, uint32_t DY, int32_t n)
{
   Mode7Turned(p, NULL, NULL, X, Y, DX, DY, n);
}

TILE_NOINLINE void Mode7StraightRow(uint8_t* p, uint32_t X, uint32_t Y, uint32_t DX, int32_t n)
{
   Mode7Straight(p, NULL, NULL, X, Y, DX, n);
}

/* What is around the map, if it is not the map again: nothing, or tile 0
 * everywhere. Pixels From to To - 1 of the row. Returns whether there is
 * anything. */
static bool Mode7Outside(const Mode7Line* l, uint8_t* p, int32_t From, int32_t To)
{
   uint32_t p0 = 0, p1 = 0;
   int32_t i;

   if (l->Repeat == 3)
   {
      const uint8_t* tile = Mode7Tiles + l->OutsideLine * 8;
      const int32_t step = l->OutsideStep;
      int32_t at = l->OutsideX + From * step;
      for (i = 0; i < 4; i++, at += step)
      {
         p0 = p0 >> 8 | (uint32_t) tile[at & 7] << 24;
         p1 = p1 >> 8 | (uint32_t) tile[(at + 4 * step) & 7] << 24;
      }
   }
   for (i = From; i < To; i += 8)
   {
      STOREU(p + i, p0);
      STOREU(p + i + 4, p1);
   }
   return p0 || p1;
}

/* Which of the pixels have 0 <= At + n * Step < MODE7_SIZE: First to End - 1 */
TILE_INLINE void Mode7Inside(int32_t At, int32_t Step, int32_t* First, int32_t* End)
{
   int32_t n;

   if (Step < 0)
   {
      At = MODE7_SIZE - 1 - At;
      Step = -Step;
   }
   if (Step == 0)
   {
      if (At < 0 || At >= MODE7_SIZE)
         *End = 0;
      return;
   }
   if (At < 0 && *First < (n = (-At + Step - 1) / Step))
      *First = n;
   if (*End > (n = At >= MODE7_SIZE ? 0 : (MODE7_SIZE - At + Step - 1) / Step))
      *End = n;
}

/* whether there are pixels outside of the map, of n */
#define MODE7_ANY_OUTSIDE(l, n) \
   ((l)->Repeat && (((l)->X | (l)->Y | ((l)->X + ((n) - 1) * (l)->DX) | ((l)->Y + ((n) - 1) * (l)->DY)) >> MODE7_BITS))

/* Returns false if there is nothing to draw, and the row is all 0. */
static bool GetMode7Row(const Mode7Line* l, uint8_t* p, int32_t n)
{
   int32_t First = 0, End = n;

   if (MODE7_ANY_OUTSIDE(l, n))
   {
      Mode7Inside((int32_t) l->X, (int32_t) l->DX, &First, &End);
      Mode7Inside((int32_t) l->Y, (int32_t) l->DY, &First, &End);
      if (First >= End)
         return Mode7Outside(l, p, 0, n);
      if (First > 0)
         Mode7Outside(l, p, 0, First);
   }
   if (l->DY)
      Mode7TurnedRow(p + First, l->X + First * l->DX, l->Y + First * l->DY, l->DX, l->DY, End - First);
   else if (l->DX == 0x100 && First == 0)
      Mode7Unscaled(p, l->X, l->Y, End);
   else
      Mode7StraightRow(p + First, l->X + First * l->DX, l->Y, l->DX, End - First);
   if (End < n)
      Mode7Outside(l, p, End, n);
   return true;
}

/* Then they are drawn, 4 at a time. An index has its pixel's depth (one of
 * two) in the bit that PriorityMask has. */
TILE_INLINE void DrawMode7Line(const int kind, const Mode7Line* l, uint32_t Line, uint32_t Left, uint32_t Right)
{
   const uint8_t* p = Mode7Row + 8;
   const uint16_t* pal = l->Colours;
   const uint32_t priority = X4(l->PriorityMask);
   const uint32_t z = X4(l->Depths[0]);
   const uint32_t zmore = l->Depths[1] - l->Depths[0];
   uint32_t offset = Line * GFX.PPL + Left;
   uint16_t* sp = (uint16_t*) GFX.S + offset;
   int32_t n = Right - Left;
   uint8_t* dp;
   TileMath m;

   dp = GetTileMath(kind, &m) + offset;
   if (kind == TILE_PLAIN && !priority)
   {
      const uint32_t z1 = z + 0x7f7f7f7fu;

      for (; n >= 8; n -= 8, p += 8, sp += 8, dp += 8)
      {
         uint32_t p0 = LOADU(p);
         uint32_t p1 = LOADU(p + 4);
         uint32_t d0 = LOADU(dp);
         uint32_t d1 = LOADU(dp + 4);
         uint32_t v0 = OPAQUE4(p0) & (z1 - d0);
         uint32_t v1 = OPAQUE4(p1) & (z1 - d1);

         if ((v0 & v1 & HIGHS) == HIGHS)
         {
            STOREU(dp, z);
            STOREU(dp + 4, z);
            DrawAll8(true, p0, p1, sp, pal);
            continue;
         }
         v0 &= HIGHS;
         v1 &= HIGHS;
         if (v0)
            DrawSome4(kind, true, p0, v0, d0, sp, dp, pal, z, &m);
         if (v1)
            DrawSome4(kind, true, p1, v1, d1, sp + 4, dp + 4, pal, z, &m);
      }
   }
   for (; n > 0; n -= 4, p += 4, sp += 4, dp += 4)
   {
      uint32_t d = LOADU(dp);
      uint32_t p4 = LOADU(p);
      uint32_t z2 = z;
      uint32_t v;

      if (priority)
      {
         z2 += ((p4 & priority) >> 7) * zmore;
         p4 &= ~priority;
      }
      v = OPAQUE4(p4) & (z2 + 0x7f7f7f7fu - d) & HIGHS;
      if (n < 4)
         v &= TailMask[n];
      if (v)
         DrawSome4(kind, true, p4, v, d, sp, dp, pal, z2, &m);
   }
}

/* direct colour (of a background in modes 3 and 4) has no palette */
#define PALETTE_STEP (GFX.ColourStep && LineCount > 1 && !BG.DirectColourMode)

/* Three of each: for tiles of up to 16 colours, for those with more, and for
 * all of them if the colours change from line to line. */
#define TILE_FUNCTIONS(NAME, KIND) \
static void DrawMasked##NAME(uint32_t Tile, const uint8_t* bp, uint16_t* sp, uint8_t* dp, uint32_t LineCount, const uint16_t* pal, uint32_t z2, const uint32_t* Mask, const TileMath* m) \
{ \
   if (PALETTE_STEP) \
      DrawTileLines(KIND, true, PALETTE_LINES, Tile, bp, sp, dp, LineCount, pal, z2 + 0x7f7f7f7fu, z2, Mask, m); \
   else \
      DrawTileLines(KIND, true, 0, Tile, bp, sp, dp, LineCount, pal, z2 + 0x7f7f7f7fu, z2, Mask, m); \
} \
TILE_NOINLINE void DrawTileLineColours##NAME(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint32_t* Mask) \
{ \
   DrawOneTile(KIND, true, PALETTE_LINES, Tile, Offset, StartLine, LineCount, Mask); \
} \
TILE_NOINLINE void DrawRowLineColours##NAME(const TileSpan* Spans, uint32_t SpanCount, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint8_t* Depths) \
{ \
   DrawTileRow(KIND, true, PALETTE_LINES, DrawMasked##NAME, Spans, SpanCount, Offset, StartLine, LineCount, Depths); \
} \
TILE_NOINLINE void DrawRowManyColours##NAME(const TileSpan* Spans, uint32_t SpanCount, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint8_t* Depths) \
{ \
   DrawTileRow(KIND, true, 0, DrawMasked##NAME, Spans, SpanCount, Offset, StartLine, LineCount, Depths); \
} \
static const uint32_t NoMask##NAME [2] = {~0u, ~0u}; \
void DrawTile16##NAME(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount) \
{ \
   if (TILE_UNLIKELY(PALETTE_STEP)) \
      DrawTileLineColours##NAME(Tile, Offset, StartLine, LineCount, NoMask##NAME); \
   else if (TILE_UNLIKELY(MANY_COLOURS)) \
      DrawOneTile(KIND, true, 0, Tile, Offset, StartLine, LineCount, NULL); \
   else \
      DrawOneTile(KIND, false, 0, Tile, Offset, StartLine, LineCount, NULL); \
} \
void DrawClippedTile16##NAME(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount) \
{ \
   uint32_t Mask [2]; \
   TILE_CLIP_PREAMBLE_VARS(); \
   TILE_CLIP_PREAMBLE_CODE(); \
   Mask [0] = d1; \
   Mask [1] = d2; \
   if (TILE_UNLIKELY(PALETTE_STEP)) \
      DrawTileLineColours##NAME(Tile, Offset, StartLine, LineCount, Mask); \
   else \
      DrawOneTile(KIND, true, 0, Tile, Offset, StartLine, LineCount, Mask); \
} \
void DrawTileRow16##NAME(const TileSpan* Spans, uint32_t SpanCount, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint8_t* Depths) \
{ \
   if (TILE_UNLIKELY(PALETTE_STEP)) \
      DrawRowLineColours##NAME(Spans, SpanCount, Offset, StartLine, LineCount, Depths); \
   else if (TILE_UNLIKELY(MANY_COLOURS)) \
      DrawRowManyColours##NAME(Spans, SpanCount, Offset, StartLine, LineCount, Depths); \
   else \
      DrawTileRow(KIND, false, 0, DrawMasked##NAME, Spans, SpanCount, Offset, StartLine, LineCount, Depths); \
} \
static void DrawMaskedOBJ##NAME(const OBJTile* t, uint16_t* sp, uint8_t* dp, uint32_t z1, const TileMath* m) \
{ \
   DrawOBJPart(KIND, t, sp, dp, z1, m); \
} \
TILE_NOINLINE void DrawOBJLineColours##NAME(const OBJTile* Tiles, OBJTile* End) \
{ \
   DrawOBJTiles(KIND, PALETTE_LINES, DrawMaskedOBJ##NAME, Tiles, End); \
} \
void DrawOBJTiles16##NAME(OBJTile* Tiles, OBJTile* End) \
{ \
   if (TILE_UNLIKELY(GFX.ColourStep)) \
      DrawOBJLineColours##NAME(Tiles, End); \
   else \
      DrawOBJTiles(KIND, 0, DrawMaskedOBJ##NAME, Tiles, End); \
}

TILE_FUNCTIONS(, TILE_PLAIN)
TILE_FUNCTIONS(Add, TILE_ADD)
TILE_FUNCTIONS(Add1_2, TILE_ADD1_2)
TILE_FUNCTIONS(Sub, TILE_SUB)
TILE_FUNCTIONS(Sub1_2, TILE_SUB1_2)
TILE_FUNCTIONS(FixedAdd1_2, TILE_FADD1_2)
TILE_FUNCTIONS(FixedSub1_2, TILE_FSUB1_2)

void DrawMode7Line16(int Math, const Mode7Line* l, uint32_t Line, uint32_t Left, uint32_t Right)
{
   if (!GetMode7Row(l, Mode7Row + 8, Right - Left))
      return;
   switch (Math)
   {
   case 0:               DrawMode7Line(TILE_PLAIN, l, Line, Left, Right); break;
   case BACKDROP_ADD:    DrawMode7Line(TILE_ADD, l, Line, Left, Right); break;
   case BACKDROP_ADD1_2: DrawMode7Line(TILE_ADD1_2, l, Line, Left, Right); break;
   case BACKDROP_SUB:    DrawMode7Line(TILE_SUB, l, Line, Left, Right); break;
   case BACKDROP_SUB1_2: DrawMode7Line(TILE_SUB1_2, l, Line, Left, Right); break;
   }
}

/* Whole lines, straight to the picture. What was there does not matter: 16
 * pixels are a line of the data cache. */
TILE_NOINLINE void Mode7TurnedColours(uint16_t* sp, const uint16_t* pal, uint32_t X, uint32_t Y, uint32_t DX, uint32_t DY)
{
   uint32_t n;

   for (n = SNES_WIDTH / 16; n != 0; n--, sp += 16, X += 16 * DX, Y += 16 * DY)
   {
      NEW_LINE(sp);
      Mode7Turned(NULL, sp, pal, X, Y, DX, DY, 16);
   }
}

TILE_NOINLINE void Mode7StraightColours(uint16_t* sp, const uint16_t* pal, uint32_t X, uint32_t Y, uint32_t DX)
{
   uint32_t n;

   for (n = SNES_WIDTH / 16; n != 0; n--, sp += 16, X += 16 * DX)
   {
      NEW_LINE(sp);
      Mode7Straight(NULL, sp, pal, X, Y, DX, 16);
   }
}

/* the pixels of the row buffer from Left to Right - 1, colour 0 as well */
TILE_INLINE void Mode7PartColours(uint16_t* sp, const uint8_t* p, const uint16_t* pal, uint32_t Left, uint32_t Right)
{
   for (; Left < Right && (Left & 3); Left++)
      sp[Left] = pal[p[Left]];
   for (; Left + 4 <= Right; Left += 4)
   {
      uint32_t pix = LOADU(p + Left);
      sp[Left] = pal[pix & 0xff];
      sp[Left + 1] = pal[(pix >> 8) & 0xff];
      sp[Left + 2] = pal[(pix >> 16) & 0xff];
      sp[Left + 3] = pal[pix >> 24];
      STAY_A_LOOP();
   }
   for (; Left < Right; Left++)
      sp[Left] = pal[p[Left]];
}

/* A line that covers all that is there, with the backdrop where it has no
 * pixels: colour 0 has to be the backdrop's. With MathColours it has these
 * where the window pClip->...[5] lets colour math happen. */
void DrawMode7WholeLine16(const Mode7Line* l, uint32_t Line, const uint16_t* MathColours, const ClipData* pClip)
{
   const uint16_t* pal = l->Colours;
   uint16_t* sp = (uint16_t*) GFX.S + Line * GFX.PPL;
   uint8_t* p = Mode7Row + 8;
   uint32_t Parts = 0;
   uint32_t x, c;

   if (MathColours)
   {
      uint32_t First = SNES_WIDTH;
      uint32_t Done = 0;

      Parts = pClip->Count [5];
      for (c = 0; c < Parts; c++)
      {
         if (pClip->Right [c][5] > pClip->Left [c][5] && pClip->Left [c][5] < First)
            First = pClip->Left [c][5];
         if (pClip->Left [c][5] <= Done && pClip->Right [c][5] > Done)
            Done = pClip->Right [c][5];
      }
      if (!Parts || Done >= SNES_WIDTH)
      {
         pal = MathColours;            /* everywhere */
         Parts = 0;
      }
      else if (First == SNES_WIDTH)
         Parts = 0;                    /* nowhere */
   }

   if (!Parts && !MODE7_ANY_OUTSIDE(l, SNES_WIDTH))
   {
      if (l->DY)
      {
         Mode7TurnedColours(sp, pal, l->X, l->Y, l->DX, l->DY);
         return;
      }
      if (l->DX != 0x100)
      {
         Mode7StraightColours(sp, pal, l->X, l->Y, l->DX);
         return;
      }
   }
   if (GetMode7Row(l, p, SNES_WIDTH))
      for (x = 0; x < SNES_WIDTH; x += 16)
      {
         NEW_LINE(sp + x);
         DrawAll8(true, LOADU(p + x), LOADU(p + x + 4), sp + x, pal);
         DrawAll8(true, LOADU(p + x + 8), LOADU(p + x + 12), sp + x + 8, pal);
      }
   else
      FillBackdrop16((uint8_t*) GFX.S, BACKDROP_FILL, Line, Line, 0, SNES_WIDTH, pal[0]);
   for (c = 0; c < Parts; c++)
      Mode7PartColours(sp, p, MathColours, pClip->Left [c][5], pClip->Right [c][5]);
}

/* A palette with the fixed colour (twice in Fixed) added to all colours, or
 * subtracted from them */
void AddFixedColour16(uint16_t* To, const uint16_t* From, uint32_t Fixed, bool Subtract)
{
   uint32_t n;

   if (Subtract)
      for (n = 0; n < 256; n += 2)
         STOREU(To + n, SUB2(LOADU(From + n), Fixed));
   else
      for (n = 0; n < 256; n += 2)
         STOREU(To + n, ADD2(LOADU(From + n), Fixed));
}

/* The backdrop. What is behind it counts as for tiles: see enum Backdrop in
 * gfx.h. There are two ways to draw it. */

TILE_INLINE void FillPixels(uint16_t* p, const uint16_t* end, uint32_t c)
{
   if (p >= end)
      return;
   if ((uintptr_t) p & 2)
      *p++ = (uint16_t) c;
   for (; ((uintptr_t) p & 28) && end - p >= 2; p += 2)
      STOREW(p, c);
   for (; end - p >= 16; p += 16)
   {
      NEW_LINE(p);
      STOREW(p, c);
      STOREW(p + 2, c);
      STOREW(p + 4, c);
      STOREW(p + 6, c);
      STOREW(p + 8, c);
      STOREW(p + 10, c);
      STOREW(p + 12, c);
      STOREW(p + 14, c);
   }
   for (; end - p >= 2; p += 2)
      STOREW(p, c);
   if (p < end)
      *p = (uint16_t) c;
}

/* Before anything else is drawn, and if there is nothing on the sub-screen
 * either, or for what will be behind it: that leaves one colour, and the fixed
 * colour's math where the sub-screen's colour window lets it through. */
void FillBackdrop16(uint8_t* Screen, int Kind, uint32_t StartY, uint32_t EndY, uint32_t Left, uint32_t Right, uint32_t Back)
{
   uint32_t back = (Back & 0xffff) * 0x10001u;
   uint32_t y, c;

   for (y = StartY; y <= EndY; y++)
   {
      const ClipData* pClip = GFX.RowClips [y % UPDATE_SCREEN_BAND] + 1;
      uint16_t* p = (uint16_t*) Screen + y * GFX.PPL;
      uint32_t fixed;

      if (Kind == BACKDROP_FILL || pClip->Count [5])
         FillPixels(p + Left, p + Right, back);
      if (Kind == BACKDROP_FILL)
         continue;

      fixed = GFX.FixedColours [y & GFX.FixedColourMask];
      if (Kind != BACKDROP_COPY)
         fixed = MathFixed2(Kind, back, fixed);
      if (!pClip->Count [5])
         FillPixels(p + Left, p + Right, fixed);
      for (c = 0; c < pClip->Count [5]; c++)
      {
         uint32_t l = pClip->Left [c][5] << GFX.HiRes;
         uint32_t r = pClip->Right [c][5] << GFX.HiRes;
         if (l < Left)
            l = Left;
         if (r > Right)
            r = Right;
         if (l < r)
            FillPixels(p + l, p + r, fixed);
      }
   }
}

/* The main screen's row is what's on the sub-screen, and nothing else yet */
void CopySubScreen16(uint32_t Row)
{
   const uint8_t* s = GFX.SubScreen + Row * GFX.PPL * 2;
   const uint8_t* end = s + ((SNES_WIDTH * 2) << GFX.HiRes);
   uint8_t* p = GFX.Screen + Row * GFX.PPL * 2;

   for (; s < end; s += 32, p += 32)
   {
      uint32_t a = LOADW(s);
      uint32_t b = LOADW(s + 4);
      uint32_t c = LOADW(s + 8);
      uint32_t d = LOADW(s + 12);
      NEW_LINE(p);
      STOREW(p, a);
      STOREW(p + 4, b);
      STOREW(p + 8, c);
      STOREW(p + 12, d);
      a = LOADW(s + 16);
      b = LOADW(s + 20);
      c = LOADW(s + 24);
      d = LOADW(s + 28);
      STOREW(p + 16, a);
      STOREW(p + 20, b);
      STOREW(p + 24, c);
      STOREW(p + 28, d);
   }
}

/* After everything else: draws the pixels from Left up to Right - 1 that
 * nothing was drawn on (their depth is 0). */
TILE_INLINE void BackdropColours(const int kind, uint32_t* c01, uint32_t* c23, uint32_t sd, const uint16_t* sub, uint32_t back, uint32_t fixed)
{
   if (sd == X4(1))
      *c01 = *c23 = fixed;
   else
   {
      uint32_t s01 = LOADW(sub);
      uint32_t s23 = LOADW(sub + 2);
      if (kind != BACKDROP_COPY)
      {
         s01 = MathSub2(kind, back, s01);
         s23 = MathSub2(kind, back, s23);
      }
      if ((((sd & 0x7e7e7e7eu) + 0x7f7f7f7fu) & HIGHS) != HIGHS)     /* not all > 1 */
      {
#if defined(__mips_dsp)
         /* A branch for each pixel would often go the wrong way. */
         typedef int16_t v2 __attribute__((vector_size(4)));
         const v2 zero = {0, 0}, one = {1, 1};
         const v2 d01 = (v2) LOWER_BYTES(sd), d23 = (v2) UPPER_BYTES(sd);
         __builtin_mips_cmp_lt_ph(one, d01);
         s01 = (uint32_t) __builtin_mips_pick_ph((v2) s01, (v2) fixed);
         __builtin_mips_cmp_eq_ph(d01, zero);
         s01 = (uint32_t) __builtin_mips_pick_ph((v2) back, (v2) s01);
         __builtin_mips_cmp_lt_ph(one, d23);
         s23 = (uint32_t) __builtin_mips_pick_ph((v2) s23, (v2) fixed);
         __builtin_mips_cmp_eq_ph(d23, zero);
         s23 = (uint32_t) __builtin_mips_pick_ph((v2) back, (v2) s23);
#else
#define PICK(d, s) ((d) == 0 ? back : (d) == 1 ? fixed : (s))
         s01 = (PICK(sd & 0xff, s01) & 0xffff) | (PICK((sd >> 8) & 0xff, s01) & 0xffff0000u);
         s23 = (PICK((sd >> 16) & 0xff, s23) & 0xffff) | (PICK(sd >> 24, s23) & 0xffff0000u);
#undef PICK
#endif
      }
      *c01 = s01;
      *c23 = s23;
   }
}

/* Those of 4 pixels that have bit 7 of their byte set in v */
TILE_INLINE void DrawBackdrop4(const int kind, uint32_t v, uint32_t sd, uint16_t* sp, uint32_t back, uint32_t fixed)
{
   uint32_t c01, c23;

   BackdropColours(kind, &c01, &c23, sd, sp + GFX.Delta, back, fixed);
   if (v == HIGHS)
   {
      STOREW(sp, c01);
      STOREW(sp + 2, c23);
   }
   else
      StoreSome4(sp, c01, c23, (v << 1) - (v >> 7));
}

TILE_INLINE void DrawBackdropLines(const int kind, uint32_t StartY, uint32_t EndY, uint32_t Left, uint32_t Right, uint32_t Back)
{
   uint32_t back = (Back & 0xffff) * 0x10001u;
   uint32_t y;

   for (y = StartY; y <= EndY; y++)
   {
      const uint32_t fixed = kind == BACKDROP_COPY ? GFX.FixedColours[y & GFX.FixedColourMask] :
                             MathFixed2(kind, back, GFX.FixedColours[y & GFX.FixedColourMask]);
      const uint32_t offset = y * GFX.PPL;
      const uint8_t* dp = GFX.ZBuffer + offset;
      const uint8_t* sdp = GFX.SubZBuffer + offset;
      uint16_t* sp = (uint16_t*) GFX.Screen + offset;
      uint32_t x = Left & ~3u;

      while (x < Right)
      {
         if ((x & 15) || x < Left || Right - x < 16)
         {
            /* bit 7 of each byte: that depth is 0 */
            uint32_t v = ~OPAQUE4(LOADW(dp + x)) & HIGHS;
            if (x < Left)
               v &= HeadMask [Left & 3];
            if (Right - x < 4)
               v &= TailMask [Right & 3];
            if (v)
               DrawBackdrop4(kind, v, LOADW(sdp + x), sp + x, back, fixed);
            x += 4;
         }
         else
         {
            /* 16 pixels: a line of the data cache */
            const uint32_t d0 = LOADW(dp + x);
            const uint32_t d1 = LOADW(dp + x + 4);
            const uint32_t d2 = LOADW(dp + x + 8);
            const uint32_t d3 = LOADW(dp + x + 12);
            const uint32_t s0 = LOADW(sdp + x);
            const uint32_t s1 = LOADW(sdp + x + 4);
            const uint32_t s2 = LOADW(sdp + x + 8);
            const uint32_t s3 = LOADW(sdp + x + 12);
            uint16_t* p = sp + x;

            x += 16;
            /* nothing in front, and nothing on the sub-screen */
            if (!(d0 | d1 | d2 | d3 | (s0 ^ X4(1)) | (s1 ^ X4(1)) | (s2 ^ X4(1)) | (s3 ^ X4(1))))
            {
               NEW_LINE(p);
               STOREW(p, fixed);
               STOREW(p + 2, fixed);
               STOREW(p + 4, fixed);
               STOREW(p + 6, fixed);
               STOREW(p + 8, fixed);
               STOREW(p + 10, fixed);
               STOREW(p + 12, fixed);
               STOREW(p + 14, fixed);
            }
            else
            {
               const uint32_t v0 = ~OPAQUE4(d0) & HIGHS;
               const uint32_t v1 = ~OPAQUE4(d1) & HIGHS;
               const uint32_t v2 = ~OPAQUE4(d2) & HIGHS;
               const uint32_t v3 = ~OPAQUE4(d3) & HIGHS;
               if (v0)
                  DrawBackdrop4(kind, v0, s0, p, back, fixed);
               if (v1)
                  DrawBackdrop4(kind, v1, s1, p + 4, back, fixed);
               if (v2)
                  DrawBackdrop4(kind, v2, s2, p + 8, back, fixed);
               if (v3)
                  DrawBackdrop4(kind, v3, s3, p + 12, back, fixed);
            }
         }
      }
   }
}

void DrawBackdrop16(int Kind, uint32_t StartY, uint32_t EndY, uint32_t Left, uint32_t Right, uint32_t Back)
{
   if (Right <= Left)
      return;
   switch (Kind)
   {
   case BACKDROP_COPY:   DrawBackdropLines(BACKDROP_COPY, StartY, EndY, Left, Right, Back); break;
   case BACKDROP_ADD:    DrawBackdropLines(BACKDROP_ADD, StartY, EndY, Left, Right, Back); break;
   case BACKDROP_ADD1_2: DrawBackdropLines(BACKDROP_ADD1_2, StartY, EndY, Left, Right, Back); break;
   case BACKDROP_SUB:    DrawBackdropLines(BACKDROP_SUB, StartY, EndY, Left, Right, Back); break;
   case BACKDROP_SUB1_2: DrawBackdropLines(BACKDROP_SUB1_2, StartY, EndY, Left, Right, Back); break;
   }
}
