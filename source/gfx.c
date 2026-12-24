#include "../copyright"

#include "snes9x.h"

#include "memmap.h"
#include "ppu.h"
#include "cpuexec.h"
#include "display.h"
#include "gfx.h"
#include "apu.h"
#include "cheats.h"

#include <retro_inline.h>

#define M7 19

void ComputeClipWindows(ClipData* Clip, uint32_t Window);

extern uint8_t BitShifts    [8][4];
extern uint8_t TileShifts   [8][4];
extern uint8_t PaletteShifts[8][4];
extern uint8_t PaletteMasks [8][4];
extern uint8_t Depths       [8][4];
extern uint8_t BGSizes      [2];

extern NormalTileRenderer  DrawTilePtr;
extern ClippedTileRenderer DrawClippedTilePtr;
extern NormalTileRenderer  DrawHiResTilePtr;
extern ClippedTileRenderer DrawHiResClippedTilePtr;
extern LargePixelRenderer  DrawLargePixelPtr;
extern TileRowRenderer     DrawTileRowPtr;

extern SBG BG;

extern SLineData LineData[240];
extern SLineMatrixData LineMatrixData [240];

extern uint8_t  Mode7Depths [2];

extern bool reduce_sprite_flicker;

#define CLIP_10_BIT_SIGNED(a) \
   ((a) & ((1 << 10) - 1)) + (((((a) & (1 << 13)) ^ (1 << 13)) - (1 << 13)) >> 3)

#define ON_MAIN(N) \
(GFX.r212c & (1 << (N)))

#define SUB_OR_ADD(N) \
(GFX.r2131 & (1 << (N)))

#define ON_SUB(N) \
((GFX.r2130 & 0x30) != 0x30 && \
 (GFX.r2130 & 2) && \
 (GFX.r212d & (1 << N)))

#define ANYTHING_ON_SUB \
((GFX.r2130 & 0x30) != 0x30 && \
 (GFX.r2130 & 2) && \
 (GFX.r212d & 0x1f))

#define ADD_OR_SUB_ON_ANYTHING \
(GFX.r2131 & 0x3f)

#define FIX_INTERLACE(SCREEN, DO_DEPTH, DEPTH) \
    { \
    uint32_t y; \
    if (IPPU.DoubleHeightPixels && ((PPU.BGMode != 5 && PPU.BGMode != 6) || !IPPU.Interlace)) \
    { \
        for (y = GFX.StartY; y <= GFX.EndY; y++) \
        { \
            /* memmove converted: Same malloc, non-overlapping addresses [Neb] */ \
            memcpy (SCREEN + (y * 2 + 1) * GFX.Pitch2, \
                    SCREEN + y * 2 * GFX.Pitch2, \
                    GFX.Pitch2); \
            if(DO_DEPTH){ \
                /* memmove required: Same malloc, potentially overlapping addresses [Neb] */ \
                memmove (DEPTH + (y * 2 + 1) * (GFX.PPLx2>>1), \
                         DEPTH + y * GFX.PPL, \
                         GFX.PPLx2>>1); \
            } \
        } \
    } \
    }

#define BLACK BUILD_PIXEL(0,0,0)

void DrawTile16(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16HalfWidth(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16HalfWidth(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16x2(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16x2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16x2x2(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16x2x2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawLargePixel16(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Pixels, uint32_t StartLine, uint32_t LineCount);
void DrawLargePixel16HalfWidth(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Pixels, uint32_t StartLine, uint32_t LineCount);
void DrawTile16Add(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16Add(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16Add1_2(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16Add1_2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16FixedAdd1_2(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16FixedAdd1_2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16Sub(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16Sub(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16Sub1_2(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16Sub1_2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawTile16FixedSub1_2(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
void DrawClippedTile16FixedSub1_2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
void DrawLargePixel16Add(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Pixels, uint32_t StartLine, uint32_t LineCount);
void DrawLargePixel16Add1_2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Pixels, uint32_t StartLine, uint32_t LineCount);
void DrawLargePixel16Sub(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Pixels, uint32_t StartLine, uint32_t LineCount);
void DrawLargePixel16Sub1_2(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Pixels, uint32_t StartLine, uint32_t LineCount);
#ifdef TILE_ROWS
#define DECLARE_ROW_RENDERERS(NAME) \
void DrawTileRow16##NAME(const TileSpan* Spans, uint32_t SpanCount, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint8_t* Depths); \
void DrawOBJTiles16##NAME(OBJTile* Tiles, OBJTile* End)
DECLARE_ROW_RENDERERS();
DECLARE_ROW_RENDERERS(Add);
DECLARE_ROW_RENDERERS(Add1_2);
DECLARE_ROW_RENDERERS(FixedAdd1_2);
DECLARE_ROW_RENDERERS(Sub);
DECLARE_ROW_RENDERERS(Sub1_2);
DECLARE_ROW_RENDERERS(FixedSub1_2);
static OBJTileRenderer DrawOBJTilesPtr HOT;
#define SET_ROW_RENDERERS(NAME) (DrawTileRowPtr = DrawTileRow16##NAME, DrawOBJTilesPtr = DrawOBJTiles16##NAME)
#define SET_TILE_ROW_RENDERER(f) DrawTileRowPtr = (f)
#else
#define SET_ROW_RENDERERS(NAME)
#define SET_TILE_ROW_RENDERER(f)
#endif

bool S9xInitGFX(void)
{
   uint32_t r, g, b;
   uint32_t PixelOdd = 1;
   uint32_t PixelEven = 2;
   uint8_t bitshift;
   for (bitshift = 0; bitshift < 4; bitshift++)
   {
      int32_t i;
      for (i = 0; i < 16; i++)
      {
         uint32_t h = 0;
         uint32_t l = 0;

#if defined(MSB_FIRST)
         if (i & 8)
            h |= (PixelOdd << 24);
         if (i & 4)
            h |= (PixelOdd << 16);
         if (i & 2)
            h |= (PixelOdd << 8);
         if (i & 1)
            h |= PixelOdd;
         if (i & 8)
            l |= (PixelOdd << 24);
         if (i & 4)
            l |= (PixelOdd << 16);
         if (i & 2)
            l |= (PixelOdd << 8);
         if (i & 1)
            l |= PixelOdd;
#else
         if (i & 8)
            h |= PixelOdd;
         if (i & 4)
            h |= PixelOdd << 8;
         if (i & 2)
            h |= PixelOdd << 16;
         if (i & 1)
            h |= PixelOdd << 24;
         if (i & 8)
            l |= PixelOdd;
         if (i & 4)
            l |= PixelOdd << 8;
         if (i & 2)
            l |= PixelOdd << 16;
         if (i & 1)
            l |= PixelOdd << 24;
#endif

         odd_high[bitshift][i] = h;
         odd_low[bitshift][i] = l;
         h = l = 0;

#if defined(MSB_FIRST)
         if (i & 8)
            h |= (PixelEven << 24);
         if (i & 4)
            h |= (PixelEven << 16);
         if (i & 2)
            h |= (PixelEven << 8);
         if (i & 1)
            h |= PixelEven;
         if (i & 8)
            l |= (PixelEven << 24);
         if (i & 4)
            l |= (PixelEven << 16);
         if (i & 2)
            l |= (PixelEven << 8);
         if (i & 1)
            l |= PixelEven;
#else
         if (i & 8)
            h |= PixelEven;
         if (i & 4)
            h |= PixelEven << 8;
         if (i & 2)
            h |= PixelEven << 16;
         if (i & 1)
            h |= PixelEven << 24;
         if (i & 8)
            l |= PixelEven;
         if (i & 4)
            l |= PixelEven << 8;
         if (i & 2)
            l |= PixelEven << 16;
         if (i & 1)
            l |= PixelEven << 24;
#endif

         even_high[bitshift][i] = h;
         even_low[bitshift][i] = l;
      }
      PixelEven <<= 2;
      PixelOdd <<= 2;
   }

   GFX.RealPitch = GFX.Pitch2 = GFX.Pitch;
   GFX.ZPitch = GFX.Pitch;
   GFX.ZPitch >>= 1;
   GFX.Delta = (GFX.SubScreen - GFX.Screen) >> 1;
   GFX.DepthDelta = GFX.SubZBuffer - GFX.ZBuffer;

   IPPU.OBJChanged = true;

   IPPU.DirectColourMapsNeedRebuild = true;
   GFX.PixSize = 1;
   DrawTilePtr = DrawTile16;
   DrawClippedTilePtr = DrawClippedTile16;
   DrawLargePixelPtr = DrawLargePixel16;
   DrawHiResTilePtr = DrawTile16;
   DrawHiResClippedTilePtr = DrawClippedTile16;
   GFX.PPL = GFX.Pitch >> 1;
   GFX.PPLx2 = GFX.Pitch;
   S9xFixColourBrightness();

#if defined(USE_OLD_COLOUR_OPS)
   /* Pre-1.60 colour operations */
   if (!(GFX.X2 = (uint16_t*) malloc(sizeof(uint16_t) * 0x10000)))
      return false;

   if (!(GFX.ZERO_OR_X2 = (uint16_t*) malloc(sizeof(uint16_t) * 0x10000)) || !(GFX.ZERO = (uint16_t*) malloc(sizeof(uint16_t) * 0x10000)))
   {
      if (GFX.ZERO_OR_X2)
      {
         free(GFX.ZERO_OR_X2);
         GFX.ZERO_OR_X2 = NULL;
      }
      if (GFX.X2)
      {
         free(GFX.X2);
         GFX.X2 = NULL;
      }
      return false;
   }

   /* Build a lookup table that multiplies a packed RGB value by 2 with
    * saturation. */
   for (r = 0; r <= MAX_RED; r++)
   {
      uint32_t r2 = r << 1;
      if (r2 > MAX_RED)
         r2 = MAX_RED;
      for (g = 0; g <= MAX_GREEN; g++)
      {
         uint32_t g2 = g << 1;
         if (g2 > MAX_GREEN)
            g2 = MAX_GREEN;
         for (b = 0; b <= MAX_BLUE; b++)
         {
            uint32_t b2 = b << 1;
            if (b2 > MAX_BLUE)
               b2 = MAX_BLUE;
            GFX.X2 [BUILD_PIXEL2(r, g, b)] = BUILD_PIXEL2(r2, g2, b2);
            GFX.X2 [BUILD_PIXEL2(r, g, b) & ~ALPHA_BITS_MASK] = BUILD_PIXEL2(r2, g2, b2);
         }
      }
   }
   memset(GFX.ZERO, 0, 0x10000 * sizeof(uint16_t));
   memset(GFX.ZERO_OR_X2, 0, 0x10000 * sizeof(uint16_t));
   /* Build a lookup table that if the top bit of the color value is zero
    * then the value is zero, otherwise multiply the value by 2. Used by
    * the color subtraction code. */
   for (r = 0; r <= MAX_RED; r++)
   {
      uint32_t r2 = r;
      if ((r2 & 0x10) == 0)
         r2 = 0;
      else
         r2 = (r2 << 1) & MAX_RED;

      for (g = 0; g <= MAX_GREEN; g++)
      {
         uint32_t g2 = g;
         if ((g2 & GREEN_HI_BIT) == 0)
            g2 = 0;
         else
            g2 = (g2 << 1) & MAX_GREEN;

         for (b = 0; b <= MAX_BLUE; b++)
         {
            uint32_t b2 = b;
            if ((b2 & 0x10) == 0)
               b2 = 0;
            else
               b2 = (b2 << 1) & MAX_BLUE;

            GFX.ZERO_OR_X2 [BUILD_PIXEL2(r, g, b)] = BUILD_PIXEL2(r2, g2, b2);
            GFX.ZERO_OR_X2 [BUILD_PIXEL2(r, g, b) & ~ALPHA_BITS_MASK] = BUILD_PIXEL2(MAX(1, r2), MAX(1, g2), MAX(1, b2));
         }
      }
   }
#else
   if (!(GFX.ZERO = (uint16_t*) malloc(sizeof(uint16_t) * 0x10000)))
      return false;
#endif

   /* Build a lookup table that if the top bit of the color value is zero
    * then the value is zero, otherwise its just the value. */
   for (r = 0; r <= MAX_RED; r++)
   {
      uint32_t r2 = r;
      if ((r2 & 0x10) == 0)
         r2 = 0;
      else
         r2 &= ~0x10;

      for (g = 0; g <= MAX_GREEN; g++)
      {
         uint32_t g2 = g;
         if ((g2 & GREEN_HI_BIT) == 0)
            g2 = 0;
         else
            g2 &= ~GREEN_HI_BIT;
         for (b = 0; b <= MAX_BLUE; b++)
         {
            uint32_t b2 = b;
            if ((b2 & 0x10) == 0)
               b2 = 0;
            else
               b2 &= ~0x10;

            GFX.ZERO [BUILD_PIXEL2(r, g, b)] = BUILD_PIXEL2(r2, g2, b2);
            GFX.ZERO [BUILD_PIXEL2(r, g, b) & ~ALPHA_BITS_MASK] = BUILD_PIXEL2(r2, g2, b2);
         }
      }
   }
   return true;
}

void S9xDeinitGFX(void)
{
   /* Free any memory allocated in S9xInitGFX */
#if defined(USE_OLD_COLOUR_OPS)
   /* Pre-1.60 colour operations */
   if (GFX.X2)
   {
      free(GFX.X2);
      GFX.X2 = NULL;
   }
   if (GFX.ZERO_OR_X2)
   {
      free(GFX.ZERO_OR_X2);
      GFX.ZERO_OR_X2 = NULL;
   }
#endif
   if (GFX.ZERO)
   {
      free(GFX.ZERO);
      GFX.ZERO = NULL;
   }
}

void S9xBuildDirectColourMaps(void)
{
   uint32_t p, c;
   for (p = 0; p < 8; p++)
      for (c = 0; c < 256; c++)
         DirectColourMaps [p][c] = BUILD_PIXEL(((c & 7) << 2) | ((p & 1) << 1), ((c & 0x38) >> 1) | (p & 2), ((c & 0xc0) >> 3) | (p & 4)); /* XXX: Brightness */
   IPPU.DirectColourMapsNeedRebuild = false;
}

/* The colours that have changed while lines were waiting to be drawn, except for
 * colour 0, which is only for the backdrop and in GFX.LineBackColour. Colour
 * Index is Colour from line Line on. Palettes [0] is what the colours were
 * before change number ColoursDone; those before it are in there.
 *
 * Games fade a colour from line to line for a sunset or for water, and before
 * this there was a piece of the picture to draw for each of these lines. */
#define COLOUR_CHANGES 1024
static struct
{
   uint8_t  Line;
   uint8_t  Index;
   uint16_t Colour;
} ColourChange [COLOUR_CHANGES] HOT;
static uint32_t ColourChanges HOT;
static uint32_t ColoursDone HOT;
static uint16_t Palettes [UPDATE_SCREEN_BAND][256] HOT;
static uint32_t LastPalette HOT;   /* the band's last one, if it had several */

/* Colour Index is about to change. The lines so far have the old one. */
void S9xKeepColours(uint8_t Index, uint16_t Colour)
{
   if (Index)
   {
      const uint32_t n = ColourChanges;

      if (n && ColourChange [n - 1].Index == Index && ColourChange [n - 1].Line == IPPU.CurrentLine)
         ColourChange [n - 1].Colour = Colour;    /* its other half */
      else if (n == COLOUR_CHANGES)
      {
         S9xUpdateScreen();
         return;
      }
      else
      {
         if (!n)
            memcpy(Palettes [0], IPPU.ScreenColors, sizeof(Palettes [0]));
         ColourChange [n].Line = IPPU.CurrentLine;
         ColourChange [n].Index = Index;
         ColourChange [n].Colour = Colour;
         ColourChanges = n + 1;
      }
   }
   KEEP_LINES();
}

/* Makes GFX.Colours those of line Line. Returns the first line after it that has
 * others, if there is one. */
static uint32_t SetLineColours(uint32_t Line)
{
   GFX.ColourStep = 0;
   if (ColoursDone < ColourChanges)
   {
      if (LastPalette)
         memcpy(Palettes [0], Palettes [LastPalette], sizeof(Palettes [0]));
      for (; ColoursDone < ColourChanges && ColourChange [ColoursDone].Line <= Line; ColoursDone++)
         Palettes [0][ColourChange [ColoursDone].Index] = ColourChange [ColoursDone].Colour;
   }
   LastPalette = 0;
   if (ColoursDone == ColourChanges)
   {
      GFX.Colours = GFX.RowColours = IPPU.ScreenColors;
      return ~0u;
   }
   GFX.Colours = GFX.RowColours = Palettes [0];
   return ColourChange [ColoursDone].Line;
}

static void StartPicture(void)
{
   IPPU.PreviousLine = IPPU.CurrentLine = IPPU.KeptLine = 0;
   /* There can be some from a picture that was begun and then left out */
   ColourChanges = ColoursDone = LastPalette = 0;

   if (PPU.BGMode == 5 || PPU.BGMode == 6)
      IPPU.Interlace = (Memory.FillRAM[0x2133] & 1);
   if (PPU.BGMode == 5 || PPU.BGMode == 6 || IPPU.Interlace)
   {
      IPPU.RenderedScreenWidth = 512;
      IPPU.DoubleWidthPixels = true;
      IPPU.HalfWidthPixels = false;

      if (IPPU.Interlace)
      {
         IPPU.RenderedScreenHeight = PPU.ScreenHeight << 1;
         IPPU.DoubleHeightPixels = true;
         GFX.Pitch2 = GFX.RealPitch;
         GFX.Pitch = GFX.RealPitch * 2;
         GFX.PPL = GFX.PPLx2 = GFX.RealPitch;
      }
      else
      {
         IPPU.RenderedScreenHeight = PPU.ScreenHeight;
         GFX.Pitch2 = GFX.Pitch = GFX.RealPitch;
         IPPU.DoubleHeightPixels = false;
         GFX.PPL = GFX.Pitch >> 1;
         GFX.PPLx2 = GFX.PPL << 1;
      }
   }
   else
   {
      IPPU.RenderedScreenWidth = 256;
      IPPU.RenderedScreenHeight = PPU.ScreenHeight;
      IPPU.DoubleWidthPixels = false;
      IPPU.HalfWidthPixels = false;
      IPPU.DoubleHeightPixels = false;
      {
         GFX.Pitch2 = GFX.Pitch = GFX.RealPitch;
         GFX.PPL = GFX.PPLx2 >> 1;
         GFX.ZPitch = GFX.RealPitch;
         GFX.ZPitch >>= 1;
      }
   }

   PPU.RecomputeClipWindows = true;
   GFX.DepthDelta = GFX.SubZBuffer - GFX.ZBuffer;
   GFX.Delta = (GFX.SubScreen - GFX.Screen) >> 1;
}

void S9xStartScreenRefresh(void)
{
   IPPU.Started = IPPU.RenderThisFrame;
   if (IPPU.RenderThisFrame)
      StartPicture();

   if (++IPPU.FrameCount == (uint32_t)Memory.ROMFramesPerSecond)
      IPPU.FrameCount = 0;
}

/* The sprites on each line, if GFX.OBJLinesReady */
static struct
{
   uint8_t   RTOFlags;  /* on all lines down to this one, from the first that has too many on */
   int16_t   Tiles;     /* below 0: that many are too many, and not drawn */
   OBJOnLine OBJ[33];   /* 32 at most, and then one with Sprite = -1 */
} OBJLines [SNES_HEIGHT_EXTENDED];

/* The flags in $213E for too many sprites or tiles on the lines down to Line */
static uint8_t GetOBJLinesFlags(uint32_t Line);
#define OBJ_RTO_FLAGS(Line) ((Line) < GFX.OBJGoodLines [0] ? 0 : GetOBJLinesFlags(Line))

void RenderLine(uint8_t C)
{
   if (IPPU.RenderThisFrame)
   {
      GFX.LineFixedColour[C] = BUILD_PIXEL(IPPU.XB [PPU.FixedColourRed], IPPU.XB [PPU.FixedColourGreen], IPPU.XB [PPU.FixedColourBlue]) * 0x10001u;
      GFX.LineBackColour[C] = IPPU.ScreenColors [0];
      GFX.LineWindow[C] = PPU.Window1Left | PPU.Window1Right << 8 | PPU.Window2Left << 16 | (uint32_t) PPU.Window2Right << 24;

      LineData[C].BG[0].VOffset = PPU.BG[0].VOffset + 1;
      LineData[C].BG[0].HOffset = PPU.BG[0].HOffset;
      LineData[C].BG[1].VOffset = PPU.BG[1].VOffset + 1;
      LineData[C].BG[1].HOffset = PPU.BG[1].HOffset;

      if (PPU.BGMode == 7)
      {
         SLineMatrixData* p = &LineMatrixData [C];
         p->MatrixA = PPU.MatrixA;
         p->MatrixB = PPU.MatrixB;
         p->MatrixC = PPU.MatrixC;
         p->MatrixD = PPU.MatrixD;
         p->CentreX = PPU.CentreX;
         p->CentreY = PPU.CentreY;
      }
      else
      {
         if (Settings.StarfoxHack && PPU.BG[2].VOffset == 0 && PPU.BG[2].HOffset == 0xe000)
         {
            LineData[C].BG[2].VOffset = 0xe1;
            LineData[C].BG[2].HOffset = 0;
         }
         else
         {
            LineData[C].BG[2].VOffset = PPU.BG[2].VOffset + 1;
            LineData[C].BG[2].HOffset = PPU.BG[2].HOffset;
            LineData[C].BG[3].VOffset = PPU.BG[3].VOffset + 1;
            LineData[C].BG[3].HOffset = PPU.BG[3].HOffset;
         }
      }
      IPPU.CurrentLine = C + 1;
   }
   else
   {
      /* if we're not rendering this frame, we still need to update this */
      /* XXX: Check ForceBlank? Or anything else? */
      if (IPPU.OBJChanged)
         S9xSetupOBJ();
      PPU.RangeTimeOver |= OBJ_RTO_FLAGS(C);
   }
}

/* A DMA can go on into the next picture, and all of that is still in the same
 * retro_run(). If that one leaves out its picture, but the next one doesn't:
 * start the picture now. Its first lines get what is there now. */
void S9xStartScreenRefreshLate(void)
{
   int32_t Line;

   if (!IPPU.RenderThisFrame || IPPU.Started || CPU.V_Counter < FIRST_VISIBLE_LINE || CPU.V_Counter >= PPU.ScreenHeight + FIRST_VISIBLE_LINE)
      return;
   IPPU.Started = true;
   StartPicture();
   for (Line = 0; Line <= CPU.V_Counter - FIRST_VISIBLE_LINE; Line++)
      RenderLine(Line);
}

void S9xEndScreenRefresh(void)
{
   if (IPPU.RenderThisFrame)
   {
      FLUSH_REDRAW();
      if (IPPU.ColorsChanged)
      {
         uint32_t saved = PPU.CGDATA[0];
         IPPU.ColorsChanged = false;
         PPU.CGDATA[0] = saved;
      }

      GFX.Pitch = GFX.Pitch2 = GFX.RealPitch;
      GFX.PPL = GFX.PPLx2 >> 1;
   }
#ifdef LAGFIX
   finishedFrame = true;
#endif

   S9xApplyCheats();

   if (CPU.SRAMModified)
      CPU.SRAMModified = false;
}

static INLINE void SelectTileRenderer(bool normal)
{
   if (normal)
   {
      if (IPPU.HalfWidthPixels)
      {
         DrawTilePtr = DrawTile16HalfWidth;
         DrawClippedTilePtr = DrawClippedTile16HalfWidth;
         DrawLargePixelPtr = DrawLargePixel16HalfWidth;
         SET_TILE_ROW_RENDERER(NULL);
      }
      else
      {
         DrawTilePtr = DrawTile16;
         DrawClippedTilePtr = DrawClippedTile16;
         DrawLargePixelPtr = DrawLargePixel16;
         SET_ROW_RENDERERS();
      }
   }
   else
   {
      switch (GFX.r2131 & 0xC0)
      {
         case 0x00:
            DrawTilePtr = DrawTile16Add;
            DrawClippedTilePtr = DrawClippedTile16Add;
            SET_ROW_RENDERERS(Add);
            DrawLargePixelPtr = DrawLargePixel16Add;
            break;
         case 0x40:
            if (GFX.r2130 & 2)
            {
               DrawTilePtr = DrawTile16Add1_2;
               DrawClippedTilePtr = DrawClippedTile16Add1_2;
               SET_ROW_RENDERERS(Add1_2);
            }
            else
            {
               /* Fixed colour addition */
               DrawTilePtr = DrawTile16FixedAdd1_2;
               DrawClippedTilePtr = DrawClippedTile16FixedAdd1_2;
               SET_ROW_RENDERERS(FixedAdd1_2);
            }
            DrawLargePixelPtr = DrawLargePixel16Add1_2;
            break;
         case 0x80:
            DrawTilePtr = DrawTile16Sub;
            DrawClippedTilePtr = DrawClippedTile16Sub;
            SET_ROW_RENDERERS(Sub);
            DrawLargePixelPtr = DrawLargePixel16Sub;
            break;
         case 0xC0:
            if (GFX.r2130 & 2)
            {
               DrawTilePtr = DrawTile16Sub1_2;
               DrawClippedTilePtr = DrawClippedTile16Sub1_2;
               SET_ROW_RENDERERS(Sub1_2);
            }
            else
            {
               /* Fixed colour substraction */
               DrawTilePtr = DrawTile16FixedSub1_2;
               DrawClippedTilePtr = DrawClippedTile16FixedSub1_2;
               SET_ROW_RENDERERS(FixedSub1_2);
            }
            DrawLargePixelPtr = DrawLargePixel16Sub1_2;
            break;
      }
   }
}

/* The tiles that a line can have before some are dropped, from the last sprite's
 * on */
#define OBJ_TILES_MAX (reduce_sprite_flicker ? 60 : 34)

/* Which sprites are on the picture, and where, and on which lines there are too
 * many */
static void SetOBJShapes(void)
{
   /* width and height of the small sprites, and of the large ones */
   static const uint8_t Sizes [8][2][2] =
   {
      {{ 8,  8}, {16, 16}},
      {{ 8,  8}, {32, 32}},
      {{ 8,  8}, {64, 64}},
      {{16, 16}, {32, 32}},
      {{16, 16}, {64, 64}},
      {{32, 32}, {64, 64}},
      {{16, 32}, {32, 64}},
      {{16, 32}, {32, 32}}
   };
   const uint8_t (* const Size) [2] = Sizes [PPU.OBJSizeSelect & 7];
   const uint8_t First = PPU.FirstSprite;
   /* From line to line, how many more tiles there are, and from bit 16 on how
    * many more sprites. The sum has bit 15 or bit 31 set if it is too many. */
   uint32_t Change [SNES_HEIGHT_EXTENDED + 1];
   uint32_t Sum = ((0x7fff - 32) << 16) | (0x7fff - OBJ_TILES_MAX);
   uint32_t Good = 0;
   uint32_t n = 0;
   uint32_t i;

   memset(Change, 0, sizeof(Change));
   memset(GFX.OBJGroups, 0, sizeof(GFX.OBJGroups));
   GFX.OBJBehind = 0;
   for (i = 0; i < 128; i++)
   {
      const uint32_t S = (First + i) & 0x7f;
      const SOBJ* const o = &PPU.OBJ [S];
      const uint32_t Width = Size [o->Size != 0][0];
      const uint32_t Height = Size [o->Size != 0][1];
      const uint32_t Y = o->VPos & 0xff;
      const uint32_t End = Y + Height;
      int32_t X = o->HPos;
      uint32_t Tiles, Group;
      OBJShape* Shape;

      if (Y >= SNES_HEIGHT_EXTENDED && End <= 256)
         continue;
      if (X == -256)
         X = 256;
      if (X <= -(int32_t) Width || X > 256)
         continue;

      if (X < 0)
         Tiles = (Width + X + 7) >> 3;
      else if (X + Width >= 257)
         Tiles = (257 - X + 7) >> 3;
      else
         Tiles = Width >> 3;
      GFX.OBJVisibleTiles [S] = Tiles;
      GFX.OBJList [n++] = S;
      Shape = &GFX.OBJShapes [S];
      Shape->X = X;
      Shape->Tile = (o->Name & 0x1ff) | (o->Palette << 10) | (o->HFlip ? H_FLIP : 0) | (o->VFlip ? V_FLIP : 0);
      Shape->Y = Y;
      Shape->Width = Width;
      Shape->Height = Height;
      Shape->Depth = (o->Priority + 1) * 4;

      Tiles |= 1 << 16;
      if (Y < SNES_HEIGHT_EXTENDED)
      {
         Change [Y] += Tiles;
         Change [End < SNES_HEIGHT_EXTENDED ? End : SNES_HEIGHT_EXTENDED] -= Tiles;
      }
      if (End > 256)
      {
         Change [0] += Tiles;
         Change [End - 256] -= Tiles;
      }
      if (X == 256)
         continue;    /* it counts, but there is nothing to see */
      for (Group = Y >> 3; Group <= (End - 1) >> 3; Group++)
      {
         GFX.OBJGroups [Group & 31][i >> 5] |= 0x80000000u >> (i & 31);
         if (o->Priority == 0)
            GFX.OBJBehind |= 1u << (Group & 31);
      }
   }

   GFX.OBJCount = n;
   GFX.OBJFirst = First;

   /* from the last line to the first one */
   for (i = 0; i < SNES_HEIGHT_EXTENDED; i++)
      Sum += Change [i];
   for (i = SNES_HEIGHT_EXTENDED; i-- > 0;)
   {
      Good = (Sum & 0x80008000u) ? 0 : Good + 1;
      GFX.OBJGoodLines [i] = Good;
      Sum -= Change [i];
   }
}

/* The sprite's line that is on line "line" of its shape: yes, Width not Height.
 * It so happens that the sprites with H = 2 * W flip as two W * W sprites. */
#define OBJ_LINE(Shape, line) (((Shape)->Tile & V_FLIP) ? (line) ^ ((Shape)->Width - 1) : (line))

/* OBJLines, if the same sprite is the first one on all lines */
static void SetOBJLines(void)
{
   uint8_t LineOBJ [SNES_HEIGHT_EXTENDED];
   uint32_t Y, i;

   for (Y = 0; Y < SNES_HEIGHT_EXTENDED; Y++)
   {
      LineOBJ [Y] = 0;
      OBJLines [Y].RTOFlags = 0;
      OBJLines [Y].Tiles = OBJ_TILES_MAX;
   }
   for (i = 0; i < GFX.OBJCount; i++)
   {
      const uint8_t S = GFX.OBJList [i];
      const OBJShape* const Shape = &GFX.OBJShapes [S];
      uint8_t line;

      for (line = 0, Y = Shape->Y; line < Shape->Height; Y = (Y + 1) & 0xff, line++)
      {
         if (Y >= SNES_HEIGHT_EXTENDED || GFX.OBJGoodLines [Y])
            continue;
         if (LineOBJ [Y] >= 32)
         {
            OBJLines [Y].RTOFlags |= 0x40;
            continue;
         }
         OBJLines [Y].Tiles -= GFX.OBJVisibleTiles [S];
         if (OBJLines [Y].Tiles < 0)
            OBJLines [Y].RTOFlags |= 0x80;
         OBJLines [Y].OBJ [LineOBJ [Y]].Sprite = S;
         OBJLines [Y].OBJ [LineOBJ [Y]].Line = OBJ_LINE(Shape, line);
         LineOBJ [Y]++;
      }
   }
   for (Y = 0; Y < SNES_HEIGHT_EXTENDED; Y++) /* Add the sentinel */
      OBJLines [Y].OBJ [LineOBJ [Y]].Sprite = -1;
}

/* The same if the first one is OBJFirst + Y on line Y */
static void SetOBJLinesByLine(void)
{
   /* First, find out which sprites are on which lines */
   uint8_t OBJOnLine [SNES_HEIGHT_EXTENDED][128];
   /* We only initialise this per line, as needed. [Neb]
    * Bonus: We can quickly avoid looping if a line has no OBJs. */
   bool AnyOBJOnLine [SNES_HEIGHT_EXTENDED];
   uint32_t Y, i;

   memset(AnyOBJOnLine, false, sizeof(AnyOBJOnLine));
   for (i = 0; i < GFX.OBJCount; i++)
   {
      const uint8_t S = GFX.OBJList [i];
      const OBJShape* const Shape = &GFX.OBJShapes [S];
      uint8_t line;

      for (line = 0, Y = Shape->Y; line < Shape->Height; Y = (Y + 1) & 0xff, line++)
      {
         if (Y >= SNES_HEIGHT_EXTENDED)
            continue;
         if (!AnyOBJOnLine [Y])
         {
            memset(OBJOnLine [Y], 0, 128);
            AnyOBJOnLine [Y] = true;
         }
         OBJOnLine [Y][S] = OBJ_LINE(Shape, line) | 0x80;
      }
   }

   /* Now go through and pull out those OBJ that are actually visible. */
   for (Y = 0; Y < SNES_HEIGHT_EXTENDED; Y++)
   {
      uint32_t j = 0;

      OBJLines [Y].RTOFlags = 0;
      OBJLines [Y].Tiles = OBJ_TILES_MAX;
      if (AnyOBJOnLine [Y])
      {
         uint8_t FirstSprite = (GFX.OBJFirst + Y) & 0x7F;
         uint8_t S = FirstSprite;
         do
         {
            if (OBJOnLine [Y][S])
            {
               if (j >= 32)
               {
                  OBJLines [Y].RTOFlags |= 0x40;
                  break;
               }
               OBJLines [Y].Tiles -= GFX.OBJVisibleTiles [S];
               if (OBJLines [Y].Tiles < 0)
                  OBJLines [Y].RTOFlags |= 0x80;
               OBJLines [Y].OBJ [j].Sprite = S;
               OBJLines [Y].OBJ [j++].Line = OBJOnLine [Y][S] & ~0x80;
            }
            S = (S + 1) & 0x7F;
         } while (S != FirstSprite);
      }
      OBJLines [Y].OBJ [j].Sprite = -1;
   }
}

/* For lines with too many: they are rare, and often out of sight below the
 * picture, where games put the sprites that they don't need. So this waits
 * until one of them is drawn. */
static void PrepareOBJLines(void)
{
   uint32_t Y;

   if (GFX.OBJLinesReady)
      return;
   GFX.OBJLinesReady = true;
   if (GFX.OBJFirstByLine)
      SetOBJLinesByLine();
   else
      SetOBJLines();
   for (Y = 1; Y < SNES_HEIGHT_EXTENDED; Y++)
      OBJLines [Y].RTOFlags |= OBJLines [Y - 1].RTOFlags;
}

static uint8_t GetOBJLinesFlags(uint32_t Line)
{
   PrepareOBJLines();
   return OBJLines [Line].RTOFlags;
}

/* OK, we have three cases here. Either there's no priority, priority is normal
 * FirstSprite, or priority is FirstSprite+Y. The first two are easy, the last
 * is somewhat more ... interesting. */
void S9xSetupOBJ(void)
{
   SetOBJShapes();
   GFX.OBJFirstByLine = PPU.OAMPriorityRotation && (PPU.OAMFlip & PPU.OAMAddr & 1);
   if (GFX.OBJFirstByLine)
      memset(GFX.OBJGoodLines, 0, sizeof(GFX.OBJGoodLines));
   GFX.OBJLinesReady = false;
   IPPU.OBJChanged = false;
}

/* Where sprites are drawn or not, from Pos up to the next one's Pos */
typedef struct
{
   uint16_t Pos;
   bool     Value;
} OBJWindow;

static void GetOBJWindows(const ClipData* Clip, OBJWindow Windows [7])
{
   int32_t clipcount = Clip->Count [4];

   if (!clipcount)
   {
      Windows[0].Pos = 0;
      Windows[0].Value = true;
      Windows[1].Pos = 256;
      Windows[1].Value = false;
      Windows[2].Pos = 1000;
      Windows[2].Value = false;
   }
   else
   {
      int32_t clip, i;
      Windows[0].Pos = 1000;
      Windows[0].Value = false;
      for (clip = 0, i = 1; clip < clipcount; clip++)
      {
         int32_t j, n;
         if (Clip->Right[clip][4] <= Clip->Left[clip][4])
            continue;
         for (j = 0; j < i && Windows[j].Pos < Clip->Left[clip][4]; j++);
         if (j < i && Windows[j].Pos == Clip->Left[clip][4])
            Windows[j].Value = true;
         else
         {
            for (n = i; n > j; n--)
               Windows[n] = Windows[n - 1];
            Windows[j].Pos = Clip->Left[clip][4];
            Windows[j].Value = true;
            i++;
         }
         for (j = 0; j < i && Windows[j].Pos < Clip->Right[clip][4]; j++);
         if (j >= i || Windows[j].Pos != Clip->Right[clip][4])
         {
            for (n = i; n > j; n--)
               Windows[n] = Windows[n - 1];
            Windows[j].Pos = Clip->Right[clip][4];
            Windows[j].Value = false;
            i++;
         }
      }
   }
}

/* What is drawn next begins at row y */
#define SET_ROW_COLOURS(y) (GFX.RowColours = GFX.Colours + ((y) - GFX.StartY) * GFX.ColourStep)

/* A part of the picture where sprites are drawn */
typedef struct
{
   int32_t Left, Right;
} OBJRange;

/* What it takes to draw some of the tiles of a sprite */
typedef struct
{
   int32_t  Offset;              /* of the first line in the picture, in pixels */
   uint32_t Ranges;
   OBJRange Range [4];
#ifdef TILE_ROWS
   /* the tiles for DrawOBJTiles16 and the like, and which one it is for: the
    * sprites of the first four palettes have no colour math */
   OBJTile* Next;                /* NULL if they are drawn one by one */
   OBJTileRenderer Renderer, ByPalette [2];
   OBJTile  List [OBJ_TILES_LIST + 2];
#endif
} OBJState;

/* Where the windows let sprites through */
static void GetOBJRanges(OBJState* d)
{
   OBJWindow Windows [7];
   uint32_t i, n = 0;
   bool Inside = false;

   GetOBJWindows(GFX.pCurrentClip, Windows);
   for (i = 0; i < 7; i++)
   {
      if (Windows [i].Value && !Inside)
      {
         d->Range [n].Left = Windows [i].Pos;
         Inside = true;
      }
      else if (!Windows [i].Value && Inside)
      {
         d->Range [n++].Right = Windows [i].Pos;
         Inside = false;
      }
      if (Windows [i].Pos == 1000)
         break;
   }
   d->Ranges = n;
}

#ifdef TILE_ROWS
static void DrawOBJList(OBJState* d)
{
   if (d->Next != d->List)
      (*d->Renderer)(d->List, d->Next);
   d->Next = d->List;
}
#endif

/* One sprite's tiles, on Count lines from line Y of the picture on. Line is
 * which of the sprite's lines comes first; all of them are in the same row of
 * tiles. No more than MaxTiles tiles are drawn. */
static INLINE void DrawOBJTiles(OBJState* d, const OBJShape* Shape, uint32_t Line, uint32_t Count, uint32_t Y, int32_t MaxTiles, uint8_t D)
{
   const uint32_t Tile = Shape->Tile;
   const int32_t TileInc = (Tile & H_FLIP) ? -1 : 1;
   uint32_t TileX = Tile & 0x0f;
   int32_t X = Shape->X;
   int32_t End = X + Shape->Width;

   if (Tile & H_FLIP)
      TileX += (Shape->Width >> 3) - 1;
   if (X < -7)
   {
      const int32_t Outside = -X >> 3;
      X += Outside * 8;
      TileX += Outside * TileInc;
   }
   if (End > 256)
      End = 256;
   if (End - X > MaxTiles * 8)
      End = X + MaxTiles * 8;

#ifdef TILE_ROWS
   if (d->Next)
   {
      const uint32_t Bits = (Tile & (H_FLIP | V_FLIP)) | Count | ((uint32_t) (Shape->Depth + D) << 16);
      const uint16_t* const Colours = GFX.Colours + ((Y << GFX.TwoRows) - GFX.StartY) * GFX.ColourStep + 128 + ((Tile >> 10) & 7) * 16;
      const uint32_t Row = ((BG.TileAddress + ((Tile & 0x100) ? BG.NameSelect : 0)) >> 5) + (((Line << 1) + (Tile & 0xf0)) & 0xf0) + (Tile & 0x100);
      const OBJTileRenderer Renderer = d->ByPalette [(Tile >> 12) & 1];
      int32_t Offset = d->Offset + X;
      OBJTile* t;

      if (Renderer != d->Renderer || d->Next > d->List + OBJ_TILES_LIST - 32)
      {
         DrawOBJList(d);
         d->Renderer = Renderer;
      }
      t = d->Next;
      for (; X < End; X += 8, Offset += 8, TileX += TileInc)
      {
         const uint32_t Number = (Row + (TileX & 0x0f)) & 0x7ff;
         uint8_t* const Cache = BG.Buffer + (Number << 6);
         uint32_t State = BG.Buffered [Number];

         if (!State)
            State = BG.Buffered [Number] = ConvertTile(Cache, Number << 5);
         if (State == BLANK_TILE)
            continue;
         t->Lines = Cache + (Line & 7) * 8;
         t->Colours = Colours;
         t->Offset = Offset;
         t->Bits = Bits;
         if (X >= d->Range [0].Left && X + 8 <= d->Range [0].Right)
            t++;
         else
         {
            uint32_t i;

            for (i = 0; i < d->Ranges; i++)
            {
               const int32_t Start = d->Range [i].Left > X ? d->Range [i].Left - X : 0;
               const int32_t Stop = d->Range [i].Right < X + 8 ? d->Range [i].Right - X : 8;

               if (Start >= Stop)
                  continue;
               t->Lines = Cache + (Line & 7) * 8;
               t->Colours = Colours;
               t->Offset = Offset;
               t->Bits = Bits | OBJ_TILE_CLIP(Start, Stop);
               t++;
            }
         }
      }
      d->Next = t;
      return;
   }
#endif
   {
      const uint32_t BaseTile = (((Line << 1) + (Tile & 0xf0)) & 0xf0) | (Tile & ~0xffu);
      /* This counts from the tile's last line if it's upside down */
      const uint32_t TileLine = (Tile & V_FLIP) ? 56 - (Line & 7) * 8 : (Line & 7) * 8;
      int32_t Offset = d->Offset + X * (int32_t) GFX.PixSize;

      GFX.Z2 = Shape->Depth + D;
      for (; X < End; X += 8, Offset += 8 * GFX.PixSize, TileX += TileInc)
      {
         uint32_t i;

         for (i = 0; i < d->Ranges; i++)
         {
            const int32_t Start = d->Range [i].Left > X ? d->Range [i].Left - X : 0;
            const int32_t Stop = d->Range [i].Right < X + 8 ? d->Range [i].Right - X : 8;

            if (Start >= Stop)
               continue;
            if (Stop - Start == 8)
               (*DrawTilePtr)(BaseTile | (TileX & 0x0f), Offset, TileLine, Count);
            else
               (*DrawClippedTilePtr)(BaseTile | (TileX & 0x0f), Offset, Start, Stop - Start, TileLine, Count);
         }
      }
   }
}

/* The lines whose sprites DrawOBJS draws together. More would do no harm, but
 * no good either: it's what a row of tiles has. */
#define OBJ_LINES 8

/* The renderers for a sprite, if they aren't drawn from a list */
#define SELECT_OBJ_RENDERER(Shape) \
   do { \
      if (OnMain && SUB_OR_ADD(4)) \
         SelectTileRenderer(!GFX.Pseudo && !((Shape)->Tile & 0x1000)); \
   } while (0)

/* The sprites on lines Y to EndY if they have too many or OBJFirstByLine is set. A
 * line where some tiles are left out, or with an order of its own, is drawn alone. */
static void DrawOBJSByLine(OBJState* d, bool OnMain, uint32_t Y, uint32_t EndY, uint32_t Pitch, uint8_t D)
{
   const int32_t Offset = d->Offset;
   const uint32_t StartY = Y;
   uint32_t Lines, i, n;

   PrepareOBJLines();
   for (; Y <= EndY; Y += Lines)
   {
      const OBJOnLine* Next [OBJ_LINES];     /* on each line */
      int32_t Tiles = OBJLines [Y].Tiles;

      Next [0] = OBJLines [Y].OBJ;
      Lines = 1;
      if (Tiles >= 0)
      {
         Tiles = 1000;
         if (!GFX.OBJFirstByLine)
            for (; Lines < OBJ_LINES && Y + Lines <= EndY && OBJLines [Y + Lines].Tiles >= 0; Lines++)
               Next [Lines] = OBJLines [Y + Lines].OBJ;
      }

      for (;;)
      {
         uint32_t First = 128;
         const OBJShape* Shape;
         int32_t S;

         for (i = 0; i < Lines; i++)
            if (Next [i]->Sprite >= 0)
            {
               uint32_t Order = (Next [i]->Sprite - GFX.OBJFirst) & 0x7f;
               if (Order < First)
                  First = Order;
            }
         if (First == 128)
            break;
         S = (First + GFX.OBJFirst) & 0x7f;
         Shape = &GFX.OBJShapes [S];

         Tiles += GFX.OBJVisibleTiles [S];
         if (Tiles > 0)
            SELECT_OBJ_RENDERER(Shape);
         for (i = 0; i < Lines; i += n)
         {
            uint32_t Line = Next [i]->Line;

            n = 1;
            if (Next [i]->Sprite != S)
               continue;
            Next [i]++;
            /* the lines after that in the same row of tiles */
            for (; i + n < Lines && Next [i + n]->Sprite == S && (Next [i + n]->Line ^ Line) < 8
                 && Next [i + n]->Line == ((Shape->Tile & V_FLIP) ? Line - n : Line + n); n++)
               Next [i + n]++;
            if (Tiles > 0)
            {
               SET_ROW_COLOURS((Y + i) << GFX.TwoRows);
               d->Offset = Offset + (Y + i - StartY) * Pitch;
               DrawOBJTiles(d, Shape, Line, n, Y + i, Tiles, D);
            }
         }
      }
   }
}

#if defined(__GNUC__)
#define FIRST_BIT(v) ((uint32_t) __builtin_clz(v))
#else
static INLINE uint32_t FIRST_BIT(uint32_t v)
{
   uint32_t n = 0;
   for (; !(v & 0x80000000u); v <<= 1)
      n++;
   return n;
}
#endif

/* The sprites on lines Y to Last, no more than OBJ_LINES, that all are good */
static void DrawOBJSBySprite(OBJState* d, bool OnMain, uint32_t Y, uint32_t Last, uint32_t Pitch, uint8_t D)
{
   const int32_t Offset = d->Offset;
   uint32_t w;

   for (w = 0; w < 4; w++)
   {
      uint32_t Bits = GFX.OBJGroups [Y >> 3][w] | GFX.OBJGroups [Last >> 3][w];

      while (Bits)
      {
         const uint32_t Bit = FIRST_BIT(Bits);
         const OBJShape* const Shape = &GFX.OBJShapes [(GFX.OBJFirst + w * 32 + Bit) & 0x7f];
         uint32_t Line = (Y - Shape->Y) & 0xff;
         uint32_t From = Y;
         uint32_t Count;

         Bits &= ~(0x80000000u >> Bit);
         if (Line >= Shape->Height)
         {
            /* it's not on the first line */
            From = Shape->Y;
            Line = 0;
            if (From - Y > Last - Y)
               continue;
         }
         Count = Shape->Height - Line;
         if (Count > Last + 1 - From)
            Count = Last + 1 - From;
         SELECT_OBJ_RENDERER(Shape);
         do
         {
            const uint32_t n = MIN(Count, 8 - (Line & 7));

            d->Offset = Offset + (From - Y) * Pitch;
            SET_ROW_COLOURS(From << GFX.TwoRows);
            DrawOBJTiles(d, Shape, OBJ_LINE(Shape, Line), n, From, 1000, D);
            Line += n;
            From += n;
            Count -= n;
         } while (Count);
      }
   }
}

static void DrawOBJS(bool OnMain, uint8_t D)
{
   OBJState d;
   const uint32_t Pitch = GFX.PPL << GFX.TwoRows;
   const uint32_t EndY = GFX.EndY >> GFX.TwoRows;
   uint32_t Y = GFX.StartY >> GFX.TwoRows;
   uint32_t Last;

   GetOBJRanges(&d);
   if (!d.Ranges)
      return;

   BG.BitShift = 4;
   BG.TileShift = 5;
   BG.TileAddress = PPU.OBJNameBase;
   BG.StartPalette = 128;
   BG.PaletteShift = 4;
   BG.PaletteMask = 7;
   BG.Buffer = IPPU.TileCache [TILE_4BIT];
   BG.Buffered = IPPU.TileCached [TILE_4BIT];
   BG.NameSelect = PPU.OBJNameSelect;
   BG.DirectColourMode = false;
   GFX.PixSize = 1;
   GFX.Z1 = D + 2;

#ifdef TILE_ROWS
   d.Next = NULL;
#endif
   if (PPU.BGMode == 5 || PPU.BGMode == 6)
   {
      /* Bah, OnMain is never used except to determine if calling
       * SelectTileRenderer is necessary. So let's hack it to false here
       * to stop SelectTileRenderer from being called when it causes
       * problems. */
      OnMain = false;
      GFX.PixSize = 2;
      if (IPPU.DoubleHeightPixels)
      {
         DrawTilePtr = DrawTile16x2x2;
         DrawClippedTilePtr = DrawClippedTile16x2x2;
      }
      else
      {
         DrawTilePtr = DrawTile16x2;
         DrawClippedTilePtr = DrawClippedTile16x2;
      }
   }
   else
   {
      DrawTilePtr = DrawTile16;
      DrawClippedTilePtr = DrawClippedTile16;
#ifdef TILE_ROWS
      if (!IPPU.HalfWidthPixels)
      {
         d.Next = d.List;
         d.ByPalette [0] = d.ByPalette [1] = DrawOBJTiles16;
         if (OnMain && SUB_OR_ADD(4))
         {
            SelectTileRenderer(false);
            d.ByPalette [1] = DrawOBJTilesPtr;
            if (GFX.Pseudo)
               d.ByPalette [0] = DrawOBJTilesPtr;
         }
         d.Renderer = d.ByPalette [0];
         OnMain = false;
      }
#endif
   }

   for (; Y <= EndY; Y = Last + 1)
   {
      const uint32_t Good = GFX.OBJGoodLines [Y];

      d.Offset = (Y << GFX.TwoRows) * GFX.PPL;
      if (Good)
      {
         Last = MIN(EndY, Y + MIN(Good, OBJ_LINES) - 1);
         DrawOBJSBySprite(&d, OnMain, Y, Last, Pitch, D);
      }
      else
      {
         for (Last = Y; Last < EndY && !GFX.OBJGoodLines [Last + 1]; Last++);
         DrawOBJSByLine(&d, OnMain, Y, Last, Pitch, D);
      }
   }
#ifdef TILE_ROWS
   if (d.Next)
      DrawOBJList(&d);
#endif
}

/* A background's tile map is made of one, two or four maps of 32x32 tiles. At
 * the end of the video memory they go on at its beginning. */
static void FindTileMaps(uint16_t* Screens [4], uint32_t bg)
{
   uint32_t right = PPU.BG[bg].SCSize & 1 ? 1024 : 0;
   uint32_t below = PPU.BG[bg].SCSize & 2 ? right + 1024 : 0;
   int32_t i;

   for (i = 0; i < 4; i++)
      Screens [i] = (uint16_t*) Memory.VRAM + ((PPU.BG[bg].SCBase + (i & 1 ? right : 0) + (i & 2 ? below : 0)) & 0x7fff);
}

static void DrawBackgroundMosaic(uint32_t BGMode, uint32_t bg, uint8_t Z1, uint8_t Z2)
{
   uint32_t Lines;
   uint32_t OffsetMask;
   uint32_t OffsetShift;
   uint32_t Y;
   int32_t m5;
   uint32_t Tile;
   uint16_t* SC [4];
   uint8_t depths [2];
   depths[0] = Z1;
   depths[1] = Z2;

   if (BGMode == 0)
      BG.StartPalette = bg << 5;
   else
      BG.StartPalette = 0;

   FindTileMaps(SC, bg);

   if (BG.TileSize == 16)
   {
      OffsetMask = 0x3ff;
      OffsetShift = 4;
   }
   else
   {
      OffsetMask = 0x1ff;
      OffsetShift = 3;
   }

   m5 = (BGMode == 5 || BGMode == 6) ? 1 : 0;

   for (Y = GFX.StartY; Y <= GFX.EndY; Y += Lines)
   {
      uint16_t* b1;
      uint16_t* b2;
      uint32_t MosaicLine;
      uint32_t VirtAlign;
      uint32_t ScreenLine, Rem16;
      uint16_t* t;
      uint32_t Left = 0;
      uint32_t Right;
      uint32_t clip;
      uint32_t ClipCount, HPos, PixWidth;
      uint32_t VOffset = LineData [Y].BG[bg].VOffset;
      uint32_t HOffset = LineData [Y].BG[bg].HOffset;
      uint32_t MosaicOffset = Y % PPU.Mosaic;

      for (Lines = 1; Lines < PPU.Mosaic - MosaicOffset; Lines++)
         if ((VOffset != LineData [Y + Lines].BG[bg].VOffset) || (HOffset != LineData [Y + Lines].BG[bg].HOffset))
            break;

      MosaicLine = VOffset + Y - MosaicOffset;

      if (Y + Lines > GFX.EndY)
         Lines = GFX.EndY + 1 - Y;

      VirtAlign = (MosaicLine & 7) << 3;
      ScreenLine = MosaicLine >> OffsetShift;
      Rem16 = MosaicLine & 15;

      if (ScreenLine & 0x20)
         b1 = SC [2], b2 = SC [3];
      else
         b1 = SC [0], b2 = SC [1];

      b1 += (ScreenLine & 0x1f) << 5;
      b2 += (ScreenLine & 0x1f) << 5;
      Right = 256 << m5;

      HOffset <<= m5;

      ClipCount = GFX.pCurrentClip->Count [bg];
      HPos = HOffset;
      PixWidth = (PPU.Mosaic << m5);

      if (!ClipCount)
         ClipCount = 1;

      for (clip = 0; clip < ClipCount; clip++)
      {
         uint32_t s, x;
         if (GFX.pCurrentClip->Count [bg])
         {
            uint32_t r;
            Left = GFX.pCurrentClip->Left [clip][bg] << m5;
            Right = GFX.pCurrentClip->Right [clip][bg] << m5;

            r    = Left % (PPU.Mosaic << m5);
            HPos = HOffset + Left;
            PixWidth = (PPU.Mosaic << m5) - r;
         }
         s = Y * GFX.PPL + Left * GFX.PixSize;
         for (x = Left; x < Right; x += PixWidth, s += (IPPU.HalfWidthPixels ? PixWidth >> 1 : PixWidth) * GFX.PixSize, HPos += PixWidth, PixWidth = (PPU.Mosaic << m5))
         {
            uint32_t Quot = (HPos & OffsetMask) >> 3;

            if (x + PixWidth >= Right)
               PixWidth = Right - x;

            if (BG.TileSize == 8 && !m5)
            {
               if (Quot > 31)
                  t = b2 + (Quot & 0x1f);
               else
                  t = b1 + Quot;
            }
            else
            {
               if (Quot > 63)
                  t = b2 + ((Quot >> 1) & 0x1f);
               else
                  t = b1 + (Quot >> 1);
            }

            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];

            /* Draw tile... */
            if (BG.TileSize != 8)
            {
               if (Tile & H_FLIP)
               {
                  /* Horizontal flip, but what about vertical flip ? */
                  if (Tile & V_FLIP)
                  {
                     /* Both horzontal & vertical flip */
                     if (Rem16 < 8)
                        (*DrawLargePixelPtr)(Tile + 17 - (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                     else
                        (*DrawLargePixelPtr)(Tile + 1 - (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                  }
                  else
                  {
                     /* Horizontal flip only */
                     if (Rem16 > 7)
                        (*DrawLargePixelPtr)(Tile + 17 - (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                     else
                        (*DrawLargePixelPtr)(Tile + 1 - (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                  }
               }
               else
               {
                  /* No horizontal flip, but is there a vertical flip ? */
                  if (Tile & V_FLIP)
                  {
                     /* Vertical flip only */
                     if (Rem16 < 8)
                        (*DrawLargePixelPtr)(Tile + 16 + (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                     else
                        (*DrawLargePixelPtr)(Tile + (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                  }
                  else
                  {
                     /* Normal unflipped */
                     if (Rem16 > 7)
                        (*DrawLargePixelPtr)(Tile + 16 + (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                     else
                        (*DrawLargePixelPtr)(Tile + (Quot & 1), s, HPos & 7, PixWidth, VirtAlign, Lines);
                  }
               }
            }
            else
               (*DrawLargePixelPtr)(Tile + (Quot & 1) * m5, s, HPos & 7, PixWidth, VirtAlign, Lines);
         }
      }
   }
}

#ifdef TILE_ROWS
extern uint32_t HeadMask [4];
extern uint32_t TailMask [5];

/* A background's tile map, for DrawTileMap */
typedef struct
{
   const uint16_t* Screens [4];
   const uint8_t*  Depths;      /* for tiles without and with priority */

   /* 16 pixels wide tiles only: the 8x8 tiles of one row, and where they are
    * from */
   const uint16_t* RowMap;
   uint32_t        RowColumn;
   uint32_t        RowCount;
   uint32_t        RowHalf;
   uint16_t        Row [66];
} TileMap;

/* A TileSpan's Mask for the pixels from Start up to End - 1 */
static INLINE void SetTileMask(uint32_t* Mask, uint32_t Start, uint32_t End)
{
   Mask[0] = Start < 4 ? HeadMask [Start] : 0;
   if (End < 4)
      Mask[0] &= TailMask [End];
   Mask[1] = End > 4 ? TailMask [End - 4] : 0;
   if (Start > 4)
      Mask[1] &= HeadMask [Start - 4];
}

/* Splits a row of 16x16 tiles into 8x8 ones, Count of them from the 8-pixel
 * column Column of the map on. Half is 8 in the lower half of the tiles, and
 * ONE_HIGH for those of 16x8 pixels. */
#define ONE_HIGH 16
static void SplitTileRow(TileMap* Map, const uint16_t* b1, const uint16_t* b2, uint32_t Column, uint32_t Count, uint32_t Half)
{
   uint32_t i;

   if (Map->RowMap == b1 && Map->RowColumn == Column && Map->RowCount == Count && Map->RowHalf == Half)
      return;
   Map->RowMap = b1;
   Map->RowColumn = Column;
   Map->RowCount = Count;
   Map->RowHalf = Half;

   for (i = 0; i < Count; i++, Column++)
   {
      uint32_t Tile = ((Column & 64) ? b2 : b1) [(Column >> 1) & 31];
      uint32_t Part = Tile;
      Part += ((Tile & H_FLIP) ? 1 : 0) ^ (Column & 1);
      if (Half != ONE_HIGH)
         Part += ((Tile & V_FLIP) ? 8 - Half : Half) * 2;
      /* The number of the tile can overflow into the bits above it, but the
       * priority is always the one in the map. */
      Map->Row [i] = (uint16_t) ((Part & ~0x2000) | (Tile & 0x2000));
   }
}

/* Draws the background from column Left up to column Right - 1 of the picture,
 * on Lines rows from row Y on, all with the same offsets. In hi-res, all tiles
 * are 16 pixels wide. */
static void DrawTileMap(TileMap* Map, uint32_t VOffset, uint32_t HOffset, uint32_t Left, uint32_t Right, uint32_t Y, uint32_t Lines)
{
   const bool Large = BG.TileSize == 16;
   const bool Wide = Large || GFX.HiRes;
   const uint32_t HPos = (HOffset + Left) & (Wide ? 0x3ff : 0x1ff);
   const uint32_t Start = HPos & 7;                /* in the first tile */
   const uint32_t End = Start + Right - Left;      /* from its left edge */
   const uint32_t Count = (End + 7) >> 3;
   int32_t Offset = Y * GFX.PPL + Left - Start;
   uint32_t MapLine = VOffset + Y;

   while (Lines)
   {
      const uint32_t MapRow = MapLine >> (Large ? 4 : 3);
      const uint16_t* b1 = Map->Screens [(MapRow & 0x20) ? 2 : 0] + ((MapRow & 0x1f) << 5);
      const uint16_t* b2 = Map->Screens [(MapRow & 0x20) ? 3 : 1] + ((MapRow & 0x1f) << 5);
      const uint32_t StartLine = MapLine & 7;
      uint32_t LineCount = 8 - StartLine;
      uint32_t Column = HPos >> 3;
      uint32_t Middle = Count;
      static TileSpan Span [4] HOT; /* not on the stack: no check of it at the end */
      TileSpan* s = Span;

      if (LineCount > Lines)
         LineCount = Lines;

      if (Wide)
      {
         SplitTileRow(Map, b1, b2, Column, Count, Large ? MapLine & 8 : ONE_HIGH);
         b1 = b2 = Map->Row;
         Column = 0;
      }

/* Where the tile in a column is. Split tiles are at most 65, all in b1. */
#define TILE_AT(Column) (Wide ? b1 + (Column) : (((Column) & 32) ? b2 : b1) + ((Column) & 31))

      if (Start || End < 8)
      {
         s->Tiles = TILE_AT(Column);
         s->Count = 1;
         SetTileMask(s->Mask, Start, End < 8 ? End : 8);
         s++;
         Column++;
         Middle--;
      }
      if (Middle && (End & 7))
         Middle--;
      while (Middle)
      {
         uint32_t Run = Wide ? Middle : 32 - (Column & 31);
         if (Run > Middle)
            Run = Middle;
         s->Tiles = TILE_AT(Column);
         s->Count = Run;
         s->Mask[0] = s->Mask[1] = 0xffffffff;
         s++;
         Column += Run;
         Middle -= Run;
      }
      if (Count > 1 && (End & 7))
      {
         s->Tiles = TILE_AT(Column);
         s->Count = 1;
         SetTileMask(s->Mask, 0, End & 7);
         s++;
      }
      SET_ROW_COLOURS(Y);
      (*DrawTileRowPtr)(Span, s - Span, Offset, StartLine << 3, LineCount, Map->Depths);

      Y += LineCount;
      MapLine += LineCount;
      Offset += LineCount * GFX.PPL;
      Lines -= LineCount;
   }
}
#undef TILE_AT

/* How many lines from line Y on, of those to draw, have the same offsets */
static INLINE uint32_t LinesWithSameOffsets(uint32_t bg, uint32_t Y)
{
   uint32_t End = Y + 1;
   while (End <= GFX.EndY >> GFX.TwoRows && LineData [End].BG[bg].VOffset == LineData [Y].BG[bg].VOffset
                          && LineData [End].BG[bg].HOffset == LineData [Y].BG[bg].HOffset)
      End++;
   return End - Y;
}

/* The windows of a row of the band, and the layers (a bit for each, on the main
 * screen and on the sub-screen) that these are not the same for on all of its
 * rows: see SetBandWindows. */
#define ROW_CLIP(y) (GFX.RowClips [(y) % UPDATE_SCREEN_BAND])
static uint32_t HiddenLayers [2] HOT;

/* The parts of a row that a background is drawn on: Left and Right of
 * window number Clip. False if there is nothing to draw in it. */
static INLINE bool GetTileWindow(const ClipData* pClip, uint32_t bg, uint32_t Clip, uint32_t* Left, uint32_t* Right)
{
   *Left = 0;
   *Right = 256 << GFX.HiRes;
   if (pClip->Count [bg])
   {
      *Left = pClip->Left [Clip][bg] << GFX.HiRes;
      *Right = pClip->Right [Clip][bg] << GFX.HiRes;
   }
   return *Left < *Right;
}

static void DrawBackgroundRows(TileMap* Map, uint32_t bg)
{
   uint32_t ClipCount = GFX.pCurrentClip->Count [bg] ? GFX.pCurrentClip->Count [bg] : 1;
   uint32_t Y, Lines, Clip, Left, Right;

   for (Y = GFX.StartY; Y <= GFX.EndY; Y += Lines)
   {
      const uint32_t Line = Y >> GFX.TwoRows;
      Lines = LinesWithSameOffsets(bg, Line) << GFX.TwoRows;
      for (Clip = 0; Clip < ClipCount; Clip++)
         if (GetTileWindow(GFX.pCurrentClip, bg, Clip, &Left, &Right))
            DrawTileMap(Map, LineData [Line].BG[bg].VOffset, LineData [Line].BG[bg].HOffset << GFX.HiRes, Left, Right, Y, Lines);
   }
}

/* The same with offsets for each tile, which background 3's tile map
 * (OffsetMap) holds instead of tiles. Neighbouring tiles that have the same
 * offsets are drawn together. Where the tiles begin depends on the left edge
 * of a window, so each row needs its own one here. */
static void DrawBackgroundOffsetRows(TileMap* Map, uint16_t* const* OffsetMap, uint32_t BGMode, uint32_t bg)
{
   const uint32_t Screen = GFX.pCurrentClip - IPPU.Clip;
   const bool RowWindows = HiddenLayers [Screen] >> bg & 1;
   const ClipData* pClip = GFX.pCurrentClip;
   uint32_t ClipCount;
   uint32_t OffsetMask = BG.TileSize == 16 ? 0x3ff : 0x1ff;
   uint32_t OffsetEnableMask = 1 << (bg + 13);
   uint32_t Y, Lines, Clip, Left, Right;

   for (Y = GFX.StartY; Y <= GFX.EndY; Y += Lines)
   {
      const uint32_t LineVOffset = LineData [Y].BG[bg].VOffset;
      const uint32_t LineHOffset = LineData [Y].BG[bg].HOffset;
      const uint32_t HOff = LineData [Y].BG[2].HOffset;
      const int32_t OffsetLine = (int32_t) (LineData [Y].BG[2].VOffset - 1) >> 3;
      const uint32_t OffsetRow = (OffsetLine & 0x1f) << 5;
      const uint16_t* s1 = OffsetMap [(OffsetLine & 0x20) ? 2 : 0] + OffsetRow;
      const uint16_t* s2 = OffsetMap [(OffsetLine & 0x20) ? 3 : 1] + OffsetRow;
      const uint16_t* v1 = s1 + 32;                /* the row after that */
      const uint16_t* v2 = s2 + 32;
      uint32_t OtherLines = LinesWithSameOffsets(2, Y);

      Lines = LinesWithSameOffsets(bg, Y);
      if (Lines > OtherLines)
         Lines = OtherLines;
      if (RowWindows)
      {
         for (OtherLines = 1; OtherLines < Lines && ROW_CLIP(Y + OtherLines) == ROW_CLIP(Y); OtherLines++)
            ;
         Lines = OtherLines;
         pClip = ROW_CLIP(Y) + Screen;
      }
      ClipCount = pClip->Count [bg] ? pClip->Count [bg] : 1;
      if ((OffsetLine & 0x1f) == 0x1f)
      {
         v1 = OffsetMap [(OffsetLine & 0x20) ? 0 : 2];
         v2 = OffsetMap [(OffsetLine & 0x20) ? 1 : 3];
      }

      for (Clip = 0; Clip < ClipCount; Clip++)
      {
         uint32_t VOffset = 0, HOffset = 0;        /* of the tiles from Left to X */
         uint32_t X;

         if (!GetTileWindow(pClip, bg, Clip, &Left, &Right))
            continue;

         for (X = Left; X < Right;)
         {
            /* The SNES offset-per-tile background mode has a hardware
             * limitation that the offsets cannot be set for the tile at the
             * left-hand edge of the screen. */
            uint32_t TileVOffset = LineVOffset;
            uint32_t TileHOffset = LineHOffset;
            uint32_t Count = 8;

            if (X != 0)
            {
               /* All subsequent offset tile data is shifted left by one,
                * hence the - 1 below. */
               uint32_t Column = ((HOff + X - 1) & OffsetMask) >> 3;
               uint32_t HCellOffset = (Column > 31 ? s2 : s1) [Column & 0x1f];

               if (BGMode == 4)
               {
                  if (HCellOffset & OffsetEnableMask)
                  {
                     if (HCellOffset & 0x8000)
                        TileVOffset = HCellOffset + 1;
                     else
                        TileHOffset = HCellOffset;
                  }
               }
               else
               {
                  uint32_t VCellOffset = (Column > 31 ? v2 : v1) [Column & 0x1f];
                  if (VCellOffset & OffsetEnableMask)
                     TileVOffset = VCellOffset + 1;
                  /* MKendora Strike Gunner fix */
                  if (HCellOffset & OffsetEnableMask)
                     TileHOffset = (HCellOffset & ~7) | (LineHOffset & 7);
                  /* end MK */
               }
            }
            TileVOffset &= 0x3ff;
            TileHOffset &= 0x3ff;

            if (X == Left)
            {
               Count = 8 - (X & 7);
               VOffset = TileVOffset;
               HOffset = TileHOffset;
            }
            else if (TileVOffset != VOffset || TileHOffset != HOffset)
            {
               DrawTileMap(Map, VOffset, HOffset, Left, X, Y, Lines);
               Left = X;
               VOffset = TileVOffset;
               HOffset = TileHOffset;
            }
            if (Count > 8 - ((HOffset + X) & 7))
               Count = 8 - ((HOffset + X) & 7);
            X += Count;
         }
         DrawTileMap(Map, VOffset, HOffset, Left, Right, Y, Lines);
      }
   }
}
#endif

static void DrawBackgroundOffset(uint32_t BGMode, uint32_t bg, uint8_t Z1, uint8_t Z2)
{
   uint32_t Tile;
   uint16_t* SC [4];
   uint16_t* BPS [4];
   uint32_t Width;
   uint32_t Y;
   int32_t OffsetEnableMask;
   static const int32_t Lines = 1;
   int32_t OffsetMask;
   int32_t OffsetShift;
   uint8_t depths [2];

   depths[0] = Z1;
   depths[1] = Z2;
   BG.StartPalette = 0;
   FindTileMaps(BPS, 2);

   FindTileMaps(SC, bg);

#ifdef TILE_ROWS
   if (DrawTileRowPtr)
   {
      TileMap Map;
      Map.Screens [0] = SC [0];
      Map.Screens [1] = SC [1];
      Map.Screens [2] = SC [2];
      Map.Screens [3] = SC [3];
      Map.Depths = depths;
      Map.RowMap = NULL;
      DrawBackgroundOffsetRows(&Map, BPS, BGMode, bg);
      return;
   }
#endif

   OffsetEnableMask = 1 << (bg + 13);

   if (BG.TileSize == 16)
   {
      OffsetMask = 0x3ff;
      OffsetShift = 4;
   }
   else
   {
      OffsetMask = 0x1ff;
      OffsetShift = 3;
   }

   for (Y = GFX.StartY; Y <= GFX.EndY; Y++)
   {
      uint32_t VOff = LineData [Y].BG[2].VOffset - 1;
      uint32_t HOff = LineData [Y].BG[2].HOffset;
      int32_t VirtAlign;
      int32_t ScreenLine = VOff >> 3;
      int32_t t1;
      int32_t t2;
      uint16_t* s0;
      uint16_t* s1;
      uint16_t* s2;
      uint16_t* v1;
      uint16_t* v2;
      int32_t clipcount;
      int32_t clip;

      if (ScreenLine & 0x20)
         s1 = BPS [2], s2 = BPS [3];
      else
         s1 = BPS [0], s2 = BPS [1];

      s1 += (ScreenLine & 0x1f) << 5;
      s2 += (ScreenLine & 0x1f) << 5;

      /* The row after that has the vertical offsets, but for mode 4 */
      if ((ScreenLine & 0x1f) == 0x1f)
      {
         v1 = BPS [(ScreenLine & 0x20) ? 0 : 2];
         v2 = BPS [(ScreenLine & 0x20) ? 1 : 3];
      }
      else
      {
         v1 = s1 + 32;
         v2 = s2 + 32;
      }

      clipcount = GFX.pCurrentClip->Count [bg];
      if (!clipcount)
         clipcount = 1;

      for (clip = 0; clip < clipcount; clip++)
      {
         uint32_t Left;
         uint32_t Right;
         uint32_t VOffset;
         uint32_t HOffset;
         uint32_t Offset;
         uint32_t HPos;
         uint32_t Quot;
         uint32_t Count;
         uint16_t* t;
         uint32_t Quot2;
         uint32_t VCellOffset;
         uint32_t HCellOffset;
         uint16_t* b1;
         uint16_t* b2;
         uint32_t TotalCount = 0;
         uint32_t MaxCount = 8;
         uint32_t LineHOffset, s;
         bool left_hand_edge;

         if (!GFX.pCurrentClip->Count [bg])
         {
            Left = 0;
            Right = 256;
         }
         else
         {
            Left = GFX.pCurrentClip->Left [clip][bg];
            Right = GFX.pCurrentClip->Right [clip][bg];

            if (Right <= Left)
               continue;
         }


         LineHOffset    = LineData [Y].BG[bg].HOffset;
         s              = Left * GFX.PixSize + Y * GFX.PPL;
         left_hand_edge = (Left == 0);
         Width          = Right - Left;

         if (Left & 7)
            MaxCount = 8 - (Left & 7);

         while (Left < Right)
         {
            if (left_hand_edge)
            {
               /* The SNES offset-per-tile background mode has a
                * hardware limitation that the offsets cannot be set
                * for the tile at the left-hand edge of the screen. */
               VOffset = LineData [Y].BG[bg].VOffset;
               HOffset = LineHOffset;
               left_hand_edge = false;
            }
            else
            {
               /* All subsequent offset tile data is shifted left by one,
                * hence the - 1 below. */
               Quot2 = ((HOff + Left - 1) & OffsetMask) >> 3;

               if (Quot2 > 31)
                  s0 = s2 + (Quot2 & 0x1f);
               else
                  s0 = s1 + Quot2;

               HCellOffset = READ_2BYTES(s0);

               if (BGMode == 4)
               {
                  VOffset = LineData [Y].BG[bg].VOffset;
                  HOffset = LineHOffset;
                  if ((HCellOffset & OffsetEnableMask))
                  {
                     if (HCellOffset & 0x8000)
                        VOffset = HCellOffset + 1;
                     else
                        HOffset = HCellOffset;
                  }
               }
               else
               {
                  VCellOffset = READ_2BYTES((Quot2 > 31 ? v2 : v1) + (Quot2 & 0x1f));
                  if ((VCellOffset & OffsetEnableMask))
                     VOffset = VCellOffset + 1;
                  else
                     VOffset = LineData [Y].BG[bg].VOffset;

                  /* MKendora Strike Gunner fix */
                  if ((HCellOffset & OffsetEnableMask))
                     HOffset = (HCellOffset & ~7) | (LineHOffset & 7);
                  else
                     HOffset = LineHOffset;
                  /* end MK */
               }
            }
            VirtAlign = ((Y + VOffset) & 7) << 3;
            ScreenLine = (VOffset + Y) >> OffsetShift;

            if (((VOffset + Y) & 15) > 7)
            {
               t1 = 16;
               t2 = 0;
            }
            else
            {
               t1 = 0;
               t2 = 16;
            }

            if (ScreenLine & 0x20)
               b1 = SC [2], b2 = SC [3];
            else
               b1 = SC [0], b2 = SC [1];

            b1 += (ScreenLine & 0x1f) << 5;
            b2 += (ScreenLine & 0x1f) << 5;

            HPos = (HOffset + Left) & OffsetMask;

            Quot = HPos >> 3;

            if (BG.TileSize == 8)
            {
               if (Quot > 31)
                  t = b2 + (Quot & 0x1f);
               else
                  t = b1 + Quot;
            }
            else
            {
               if (Quot > 63)
                  t = b2 + ((Quot >> 1) & 0x1f);
               else
                  t = b1 + (Quot >> 1);
            }

            if (MaxCount + TotalCount > Width)
               MaxCount = Width - TotalCount;

            Offset = HPos & 7;

            Count = 8 - Offset;
            if (Count > MaxCount)
               Count = MaxCount;

            s -= (IPPU.HalfWidthPixels ? Offset >> 1 : Offset) * GFX.PixSize;
            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];

            if (BG.TileSize == 8)
               (*DrawClippedTilePtr)(Tile, s, Offset, Count, VirtAlign, Lines);
            else
            {
               if (!(Tile & (V_FLIP | H_FLIP))) /* Normal, unflipped */
                  (*DrawClippedTilePtr)(Tile + t1 + (Quot & 1), s, Offset, Count, VirtAlign, Lines);
               else if (Tile & H_FLIP)
               {
                  if (Tile & V_FLIP) /* H & V flip */
                     (*DrawClippedTilePtr)(Tile + t2 + 1 - (Quot & 1), s, Offset, Count, VirtAlign, Lines);
                  else /* H flip only */
                     (*DrawClippedTilePtr)(Tile + t1 + 1 - (Quot & 1), s, Offset, Count, VirtAlign, Lines);
               }
               else /* V flip only */
                  (*DrawClippedTilePtr)(Tile + t2 + (Quot & 1), s, Offset, Count, VirtAlign, Lines);
            }

            Left += Count;
            TotalCount += Count;
            s += (IPPU.HalfWidthPixels ? (Offset + Count) >> 1 : (Offset + Count)) * GFX.PixSize;
            MaxCount = 8;
         }
      }
   }
}

static void DrawBackgroundMode5(uint32_t bg, uint8_t Z1, uint8_t Z2)
{
   uint32_t Tile;
   uint16_t* SC [4];
   uint32_t Width;
   int32_t Lines;
   int32_t VOffsetShift;
   int32_t Y;
   int32_t endy;
   uint8_t depths[2];

   if (IPPU.Interlace)
   {
      GFX.Pitch = GFX.RealPitch;
      GFX.PPL = GFX.PPLx2 >> 1;
   }

   GFX.PixSize = 1;
   depths[0]       = Z1;
   depths[1]       = Z2;
   BG.StartPalette = 0;

   FindTileMaps(SC, bg);

   if (BG.TileSize == 16)
      VOffsetShift = 4;
   else
      VOffsetShift = 3;

   endy = IPPU.Interlace ? 1 + (GFX.EndY << 1) : GFX.EndY;

   for (Y = IPPU.Interlace ? GFX.StartY << 1 : GFX.StartY; Y <= endy; Y += Lines)
   {
      int32_t ScreenLine;
      int32_t t1;
      int32_t t2;
      uint16_t* b1;
      uint16_t* b2;
      int32_t clipcount;
      int32_t clip;
      int32_t y = IPPU.Interlace ? (Y >> 1) : Y;
      uint32_t VOffset = LineData [y].BG[bg].VOffset;
      uint32_t HOffset = LineData [y].BG[bg].HOffset;
      int32_t VirtAlign = (Y + VOffset) & 7;

      for (Lines = 1; Lines < 8 - VirtAlign; Lines++)
         if ((VOffset != LineData [y + Lines].BG[bg].VOffset) || (HOffset != LineData [y + Lines].BG[bg].HOffset))
            break;

      HOffset <<= 1;
      if (Y + Lines > endy)
         Lines = endy + 1 - Y;
      VirtAlign <<= 3;
      ScreenLine = (VOffset + Y) >> VOffsetShift;

      if (((VOffset + Y) & 15) > 7)
      {
         t1 = 16;
         t2 = 0;
      }
      else
      {
         t1 = 0;
         t2 = 16;
      }

      if (ScreenLine & 0x20)
         b1 = SC [2], b2 = SC [3];
      else
         b1 = SC [0], b2 = SC [1];

      b1 += (ScreenLine & 0x1f) << 5;
      b2 += (ScreenLine & 0x1f) << 5;

      clipcount = GFX.pCurrentClip->Count [bg];
      if (!clipcount)
         clipcount = 1;

      for (clip = 0; clip < clipcount; clip++)
      {
         int32_t C;
         uint32_t Count = 0;
         uint16_t* t;
         int32_t Left;
         int32_t Right;
         uint32_t s;
         int32_t Middle;
         uint32_t HPos, Quot;

         if (!GFX.pCurrentClip->Count [bg])
         {
            Left = 0;
            Right = 512;
         }
         else
         {
            Left = GFX.pCurrentClip->Left [clip][bg] * 2;
            Right = GFX.pCurrentClip->Right [clip][bg] * 2;

            if (Right <= Left)
               continue;
         }

         s = (IPPU.HalfWidthPixels ? Left >> 1 : Left) * GFX.PixSize + Y * GFX.PPL;
         HPos = (HOffset + Left * GFX.PixSize) & 0x3ff;
         Quot = HPos >> 3;

         if (Quot > 63)
            t = b2 + ((Quot >> 1) & 0x1f);
         else
            t = b1 + (Quot >> 1);

         Width = Right - Left;
         /* Left hand edge clipped tile */
         if (HPos & 7)
         {
            int32_t Offset = (HPos & 7);
            Count = 8 - Offset;
            if (Count > Width)
               Count = Width;
            s -= (IPPU.HalfWidthPixels ? Offset >> 1 : Offset);
            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];

            if (BG.TileSize == 8)
            {
               if (!(Tile & H_FLIP)) /* Normal, unflipped */
                  (*DrawHiResClippedTilePtr)(Tile + (Quot & 1), s, Offset, Count, VirtAlign, Lines);
               else /* H flip */
                  (*DrawHiResClippedTilePtr)(Tile + 1 - (Quot & 1), s, Offset, Count, VirtAlign, Lines);
            }
            else
            {
               if (!(Tile & (V_FLIP | H_FLIP))) /* Normal, unflipped */
                  (*DrawHiResClippedTilePtr)(Tile + t1 + (Quot & 1), s, Offset, Count, VirtAlign, Lines);
               else if (Tile & H_FLIP)
               {
                  if (Tile & V_FLIP) /* H & V flip */
                     (*DrawHiResClippedTilePtr)(Tile + t2 + 1 - (Quot & 1), s, Offset, Count, VirtAlign, Lines);
                  else /* H flip only */
                     (*DrawHiResClippedTilePtr)(Tile + t1 + 1 - (Quot & 1), s, Offset, Count, VirtAlign, Lines);
               }
               else /* V flip only */
                  (*DrawHiResClippedTilePtr)(Tile + t2 + (Quot & 1), s, Offset, Count, VirtAlign, Lines);
            }

            t += Quot & 1;
            if (Quot == 63)
               t = b2;
            else if (Quot == 127)
               t = b1;
            Quot++;
            s += (IPPU.HalfWidthPixels ? 4 : 8);
         }

         /* Middle, unclipped tiles */
         Count = Width - Count;
         Middle = Count >> 3;
         Count &= 7;

         for (C = Middle; C > 0; s += (IPPU.HalfWidthPixels ? 4 : 8), Quot++, C--)
         {
            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];
            if (BG.TileSize == 8)
            {
               if (!(Tile & H_FLIP)) /* Normal, unflipped */
                  (*DrawHiResTilePtr)(Tile + (Quot & 1), s, VirtAlign, Lines);
               else /* H flip */
                  (*DrawHiResTilePtr)(Tile + 1 - (Quot & 1), s, VirtAlign, Lines);
            }
            else
            {
               if (!(Tile & (V_FLIP | H_FLIP))) /* Normal, unflipped */
                  (*DrawHiResTilePtr)(Tile + t1 + (Quot & 1), s, VirtAlign, Lines);
               else if (Tile & H_FLIP)
               {
                  if (Tile & V_FLIP) /* H & V flip */
                     (*DrawHiResTilePtr)(Tile + t2 + 1 - (Quot & 1), s, VirtAlign, Lines);
                  else /* H flip only */
                     (*DrawHiResTilePtr)(Tile + t1 + 1 - (Quot & 1), s, VirtAlign, Lines);
               }
               else /* V flip only */
                  (*DrawHiResTilePtr)(Tile + t2 + (Quot & 1), s, VirtAlign, Lines);
            }

            t += Quot & 1;
            if (Quot == 63)
               t = b2;
            else if (Quot == 127)
               t = b1;
         }

         /* Right-hand edge clipped tiles */
         if (Count)
         {
            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];
            if (BG.TileSize == 8)
            {
               if (!(Tile & H_FLIP)) /* Normal, unflipped */
                  (*DrawHiResClippedTilePtr)(Tile + (Quot & 1), s, 0, Count, VirtAlign, Lines);
               else /* H flip */
                  (*DrawHiResClippedTilePtr)(Tile + 1 - (Quot & 1), s, 0, Count, VirtAlign, Lines);
            }
            else
            {
               if (!(Tile & (V_FLIP | H_FLIP))) /* Normal, unflipped */
                  (*DrawHiResClippedTilePtr)(Tile + t1 + (Quot & 1), s, 0, Count, VirtAlign, Lines);
               else if (Tile & H_FLIP)
               {
                  if (Tile & V_FLIP) /* H & V flip */
                     (*DrawHiResClippedTilePtr)(Tile + t2 + 1 - (Quot & 1), s, 0, Count, VirtAlign, Lines);
                  else /* H flip only */
                     (*DrawHiResClippedTilePtr)(Tile + t1 + 1 - (Quot & 1), s, 0, Count, VirtAlign, Lines);
               }
               else /* V flip only */
                  (*DrawHiResClippedTilePtr)(Tile + t2 + (Quot & 1), s, 0, Count, VirtAlign, Lines);
            }
         }
      }
   }
   GFX.Pitch = IPPU.DoubleHeightPixels ? GFX.RealPitch * 2 : GFX.RealPitch;
   GFX.PPL = IPPU.DoubleHeightPixels ? GFX.PPLx2 : (GFX.PPLx2 >> 1);
}

#ifdef TILE_ROWS
/* Mode 7 is drawn from copies of video memory (CopyMode7). These say whether
 * they are up to date, and whether the flags for 256-colour tiles have that of
 * the copies in them, which nothing else that uses the flags knows. */
static bool Mode7Ready;
static bool Mode7Copied;

static void ForgetMode7(void)
{
   uint8_t* const Copied = IPPU.TileCached [TILE_8BIT];
   uint32_t n;

   for (n = 0; n < 512; n++)
      if (Copied [n] == MODE7_COPIED)
         Copied [n] = 0;
   Mode7Copied = false;
   Mode7Ready = false;
}
#endif

static void DrawBackground(uint32_t BGMode, uint32_t bg, uint8_t Z1, uint8_t Z2)
{
   uint32_t Tile;
   uint16_t* SC [4];
   uint32_t Width;
   uint8_t depths[2];
   uint32_t Y;
   int32_t Lines;
   int32_t OffsetMask;
   int32_t OffsetShift;
   GFX.PixSize = 1;

   BG.TileSize = BGSizes [PPU.BG[bg].BGSize];
   BG.BitShift = BitShifts[BGMode][bg];
#ifdef TILE_ROWS
   if (BG.BitShift == 8 && Mode7Copied)
      ForgetMode7();
#endif
   BG.TileShift = TileShifts[BGMode][bg];
   BG.TileAddress = PPU.BG[bg].NameBase << 1;
   BG.NameSelect = 0;
   BG.Buffer = IPPU.TileCache [Depths [BGMode][bg]];
   BG.Buffered = IPPU.TileCached [Depths [BGMode][bg]];
   BG.PaletteShift = PaletteShifts[BGMode][bg];
   BG.PaletteMask = PaletteMasks[BGMode][bg];
   BG.DirectColourMode = (BGMode == 3 || BGMode == 4) && bg == 0 && (GFX.r2130 & 1);

   if (PPU.BGMosaic [bg] && PPU.Mosaic > 1)
   {
      DrawBackgroundMosaic(BGMode, bg, Z1, Z2);
      return;
   }
   switch (BGMode)
   {
      case 2:
      case 4: /* Used by Puzzle Bobble */
         DrawBackgroundOffset(BGMode, bg, Z1, Z2);
         return;

      case 5:
      case 6: /* XXX: is also offset per tile. */
#ifdef TILE_ROWS
         if (GFX.HiRes)
         {
            /* never with colour math, like DrawBackgroundMode5 */
            SET_TILE_ROW_RENDERER(DrawTileRow16);
            break;
         }
#endif
         DrawBackgroundMode5(bg, Z1, Z2);
         return;
   }

   depths [0] = Z1;
   depths [1] = Z2;

   if (BGMode == 0)
      BG.StartPalette = bg << 5;
   else
      BG.StartPalette = 0;

   FindTileMaps(SC, bg);

#ifdef TILE_ROWS
   if (DrawTileRowPtr)
   {
      TileMap Map;
      Map.Screens [0] = SC [0];
      Map.Screens [1] = SC [1];
      Map.Screens [2] = SC [2];
      Map.Screens [3] = SC [3];
      Map.Depths = depths;
      Map.RowMap = NULL;
      DrawBackgroundRows(&Map, bg);
      return;
   }
#endif

   if (BG.TileSize == 16)
   {
      OffsetMask = 0x3ff;
      OffsetShift = 4;
   }
   else
   {
      OffsetMask = 0x1ff;
      OffsetShift = 3;
   }

   for (Y = GFX.StartY; Y <= GFX.EndY; Y += Lines)
   {
      uint32_t ScreenLine;
      uint32_t t1;
      uint32_t t2;
      uint16_t* b1;
      uint16_t* b2;
      int32_t clip;
      int32_t clipcount;
      uint32_t VOffset = LineData [Y].BG[bg].VOffset;
      uint32_t HOffset = LineData [Y].BG[bg].HOffset;
      int32_t VirtAlign = (Y + VOffset) & 7;

      for (Lines = 1; Lines < 8 - VirtAlign; Lines++)
         if ((VOffset != LineData [Y + Lines].BG[bg].VOffset) || (HOffset != LineData [Y + Lines].BG[bg].HOffset))
            break;

      if (Y + Lines > GFX.EndY)
         Lines = GFX.EndY + 1 - Y;

      VirtAlign <<= 3;
      ScreenLine = (VOffset + Y) >> OffsetShift;

      if (((VOffset + Y) & 15) > 7)
      {
         t1 = 16;
         t2 = 0;
      }
      else
      {
         t1 = 0;
         t2 = 16;
      }

      if (ScreenLine & 0x20)
         b1 = SC [2], b2 = SC [3];
      else
         b1 = SC [0], b2 = SC [1];

      b1 += (ScreenLine & 0x1f) << 5;
      b2 += (ScreenLine & 0x1f) << 5;

      clipcount = GFX.pCurrentClip->Count [bg];
      if (!clipcount)
         clipcount = 1;
      for (clip = 0; clip < clipcount; clip++)
      {
         uint32_t Left;
         uint32_t Right;
         uint32_t Count = 0;
         uint16_t* t;
         uint32_t s, HPos, Quot;
         int32_t C;
         int32_t Middle;

         if (!GFX.pCurrentClip->Count [bg])
         {
            Left = 0;
            Right = 256;
         }
         else
         {
            Left = GFX.pCurrentClip->Left [clip][bg];
            Right = GFX.pCurrentClip->Right [clip][bg];

            if (Right <= Left)
               continue;
         }

         s = Left * GFX.PixSize + Y * GFX.PPL;
         HPos = (HOffset + Left) & OffsetMask;
         Quot = HPos >> 3;

         if (BG.TileSize == 8)
         {
            if (Quot > 31)
               t = b2 + (Quot & 0x1f);
            else
               t = b1 + Quot;
         }
         else
         {
            if (Quot > 63)
               t = b2 + ((Quot >> 1) & 0x1f);
            else
               t = b1 + (Quot >> 1);
         }

         Width = Right - Left;
         /* Left hand edge clipped tile */
         if (HPos & 7)
         {
            uint32_t Offset = (HPos & 7);
            Count = 8 - Offset;
            if (Count > Width)
               Count = Width;
            s -= Offset * GFX.PixSize;
            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];

            if (BG.TileSize == 8)
               (*DrawClippedTilePtr)(Tile, s, Offset, Count, VirtAlign, Lines);
            else if (!(Tile & (V_FLIP | H_FLIP))) /* Normal, unflipped */
               (*DrawClippedTilePtr)(Tile + t1 + (Quot & 1), s, Offset, Count, VirtAlign, Lines);
            else if (Tile & H_FLIP)
            {
               if (Tile & V_FLIP) /* H & V flip */
                  (*DrawClippedTilePtr)(Tile + t2 + 1 - (Quot & 1), s, Offset, Count, VirtAlign, Lines);
               else /* H flip only */
                  (*DrawClippedTilePtr)(Tile + t1 + 1 - (Quot & 1), s, Offset, Count, VirtAlign, Lines);
            }
            else /* V flip only */
               (*DrawClippedTilePtr)(Tile + t2 + (Quot & 1), s, Offset, Count, VirtAlign, Lines);

            if (BG.TileSize == 8)
            {
               t++;
               if (Quot == 31)
                  t = b2;
               else if (Quot == 63)
                  t = b1;
            }
            else
            {
               t += Quot & 1;
               if (Quot == 63)
                  t = b2;
               else if (Quot == 127)
                  t = b1;
            }
            Quot++;
            s += (IPPU.HalfWidthPixels ? 4 : 8) * GFX.PixSize;
         }

         /* Middle, unclipped tiles */
         Count = Width - Count;
         Middle = Count >> 3;
         Count &= 7;

         for (C = Middle; C > 0; s += (IPPU.HalfWidthPixels ? 4 : 8) * GFX.PixSize, Quot++, C--)
         {
            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];

            if (BG.TileSize != 8)
            {
               if (Tile & H_FLIP) /* Horizontal flip, but what about vertical flip? */
               {
                  if (Tile & V_FLIP) /* Both horzontal & vertical flip */
                     (*DrawTilePtr)(Tile + t2 + 1 - (Quot & 1), s, VirtAlign, Lines);
                  else /* Horizontal flip only */
                     (*DrawTilePtr)(Tile + t1 + 1 - (Quot & 1), s, VirtAlign, Lines);
               }
               else if (Tile & V_FLIP) /* Vertical flip only */
                  (*DrawTilePtr)(Tile + t2 + (Quot & 1), s, VirtAlign, Lines);
               else /* Normal unflipped */
                  (*DrawTilePtr)(Tile + t1 + (Quot & 1), s, VirtAlign, Lines);
            }
            else
               (*DrawTilePtr)(Tile, s, VirtAlign, Lines);

            if (BG.TileSize == 8)
            {
               t++;
               if (Quot == 31)
                  t = b2;
               else if (Quot == 63)
                  t = b1;
            }
            else
            {
               t += Quot & 1;
               if (Quot == 63)
                  t = b2;
               else if (Quot == 127)
                  t = b1;
            }
         }
         /* Right-hand edge clipped tiles */
         if (Count)
         {
            Tile = READ_2BYTES(t);
            GFX.Z1 = GFX.Z2 = depths [(Tile & 0x2000) >> 13];

            if (BG.TileSize == 8)
               (*DrawClippedTilePtr)(Tile, s, 0, Count, VirtAlign, Lines);
            else
            {
               if (!(Tile & (V_FLIP | H_FLIP))) /* Normal, unflipped */
                  (*DrawClippedTilePtr)(Tile + t1 + (Quot & 1), s, 0, Count, VirtAlign, Lines);
               else if (Tile & H_FLIP)
               {
                  if (Tile & V_FLIP) /* H & V flip */
                     (*DrawClippedTilePtr)(Tile + t2 + 1 - (Quot & 1), s, 0, Count, VirtAlign, Lines);
                  else /* H flip only */
                     (*DrawClippedTilePtr)(Tile + t1 + 1 - (Quot & 1), s, 0, Count, VirtAlign, Lines);
               }
               else /* V flip only */
                  (*DrawClippedTilePtr)(Tile + t2 + (Quot & 1), s, 0, Count, VirtAlign, Lines);
            }
         }
      }
   }
}

#define RENDER_BACKGROUND_MODE7(TYPE,FUNC) \
    uint32_t clip; \
    int32_t aa, cc; \
    int32_t dir; \
    int32_t startx, endx; \
    uint32_t Left = 0; \
    uint32_t Right = 256; \
    uint32_t ClipCount; \
    uint16_t* ScreenColors = GFX.Colours; \
    uint8_t* VRAM1; \
    uint32_t Line; \
    uint8_t* Depth; \
    SLineMatrixData* l; \
    (void)ScreenColors; \
\
    VRAM1 = Memory.VRAM + 1; \
    if (GFX.r2130 & 1) \
    { \
    if (IPPU.DirectColourMapsNeedRebuild) \
       S9xBuildDirectColourMaps (); \
    ScreenColors = DirectColourMaps [0]; \
    } \
\
    ClipCount = GFX.pCurrentClip->Count [bg]; \
\
    if (!ClipCount) \
   ClipCount = 1; \
\
    Screen += GFX.StartY * GFX.Pitch; \
    Depth = GFX.DB + GFX.StartY * GFX.PPL; \
    l = &LineMatrixData [GFX.StartY]; \
\
    for (Line = GFX.StartY; Line <= GFX.EndY; Line++, Screen += GFX.Pitch, Depth += GFX.PPL, l++) \
    { \
    int32_t yy; \
    int32_t BB,DD; \
\
    int32_t HOffset = ((int32_t) LineData [Line].BG[0].HOffset << M7) >> M7; \
    int32_t VOffset = ((int32_t) LineData [Line].BG[0].VOffset << M7) >> M7; \
\
    int32_t CentreX = ((int32_t) l->CentreX << M7) >> M7; \
    int32_t CentreY = ((int32_t) l->CentreY << M7) >> M7; \
\
    GFX.FixedColour = GFX.LineFixedColour [Line] & 0xffff; \
\
    if (PPU.Mode7VFlip) \
       yy = 255 - (int32_t) Line; \
    else \
       yy = Line; \
\
    yy += CLIP_10_BIT_SIGNED(VOffset - CentreY); \
\
    BB = l->MatrixB * yy + (CentreX << 8); \
    DD = l->MatrixD * yy + (CentreY << 8); \
\
    for (clip = 0; clip < ClipCount; clip++) \
    { \
       TYPE *p; \
       uint8_t *d; \
       int32_t xx, AA, CC; \
       if (GFX.pCurrentClip->Count [bg]) \
       { \
      Left = GFX.pCurrentClip->Left [clip][bg]; \
      Right = GFX.pCurrentClip->Right [clip][bg]; \
      if (Right <= Left) \
          continue; \
       } \
       p = (TYPE *) Screen + Left; \
       d = Depth + Left; \
\
       if (PPU.Mode7HFlip) \
       { \
      startx = Right - 1; \
      endx = Left - 1; \
      dir = -1; \
      aa = -l->MatrixA; \
      cc = -l->MatrixC; \
       } \
       else \
       { \
      startx = Left; \
      endx = Right; \
      dir = 1; \
      aa = l->MatrixA; \
      cc = l->MatrixC; \
       } \
\
   xx = startx + CLIP_10_BIT_SIGNED(HOffset - CentreX); \
       AA = l->MatrixA * xx; \
       CC = l->MatrixC * xx; \
\
       if (!PPU.Mode7Repeat) \
       { \
      int32_t x; \
      for (x = startx; x != endx; x += dir, AA += aa, CC += cc, p++, d++) \
      { \
          int32_t X = ((AA + BB) >> 8) & 0x3ff; \
          int32_t Y = ((CC + DD) >> 8) & 0x3ff; \
          uint8_t *TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
          uint32_t b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
          GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
          if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
          { \
         *p = (FUNC); \
         *d = GFX.Z1; \
          } \
      } \
       } \
       else \
       { \
      int32_t x; \
      for (x = startx; x != endx; x += dir, AA += aa, CC += cc, p++, d++) \
      { \
          int32_t X = ((AA + BB) >> 8); \
          int32_t Y = ((CC + DD) >> 8); \
\
          if (((X | Y) & ~0x3ff) == 0) \
          { \
         uint8_t *TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
         uint32_t b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
         GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
         if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
         { \
             *p = (FUNC); \
             *d = GFX.Z1; \
         } \
          } \
          else \
          { \
         if (PPU.Mode7Repeat == 3) \
         { \
             uint32_t b; \
             X = (x + HOffset) & 7; \
             Y = (yy + CentreY) & 7; \
             b = VRAM1[((Y & 7) << 4) + ((X & 7) << 1)]; \
             GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
             if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
             { \
            *p = (FUNC); \
            *d = GFX.Z1; \
             } \
         } \
          } \
      } \
       } \
   } \
    }

static void DrawBGMode7Background(uint8_t* Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7(uint8_t, (uint8_t) (b & GFX.Mode7Mask))
}

#ifdef TILE_ROWS
/* the low 13 bits of a mode 7 scroll or centre register, which has a sign */
#define MODE7_SIGNED(v) ((int32_t) ((uint32_t) (v) << M7) >> M7)

/* Mode 7: what is the same for all lines */
static void SetMode7(Mode7Line* m)
{
   if (!Mode7Ready)
   {
      CopyMode7();
      Mode7Ready = Mode7Copied = true;
   }
   m->Colours = GFX.Colours;
   if (GFX.r2130 & 1)
   {
      if (IPPU.DirectColourMapsNeedRebuild)
         S9xBuildDirectColourMaps();
      m->Colours = DirectColourMaps [0];
   }
   m->PriorityMask = GFX.Mode7PriorityMask;
   m->Depths [0] = Mode7Depths [0];
   m->Depths [1] = Mode7Depths [1];
   m->Repeat = PPU.Mode7Repeat;
   m->OutsideStep = PPU.Mode7HFlip ? -1 : 1;
}

/* and what is different: line Line, from column Left to Right - 1 */
static INLINE void SetMode7Line(Mode7Line* m, uint32_t Line, int32_t Left, int32_t Right)
{
   const SLineMatrixData* const l = &LineMatrixData [Line];
   const int32_t HOffset = MODE7_SIGNED(LineData [Line].BG[0].HOffset);
   const int32_t VOffset = MODE7_SIGNED(LineData [Line].BG[0].VOffset);
   const int32_t CentreX = MODE7_SIGNED(l->CentreX);
   const int32_t CentreY = MODE7_SIGNED(l->CentreY);
   const int32_t x = PPU.Mode7HFlip ? Right - 1 : Left;
   const int32_t xx = x + CLIP_10_BIT_SIGNED(HOffset - CentreX);
   const int32_t yy = (PPU.Mode7VFlip ? 255 - (int32_t) Line : (int32_t) Line) + CLIP_10_BIT_SIGNED(VOffset - CentreY);

   m->DX = (uint32_t) (l->MatrixA * m->OutsideStep);
   m->DY = (uint32_t) (l->MatrixC * m->OutsideStep);
   m->OutsideLine = (yy + CentreY) & 7;
   m->X = (uint32_t) (l->MatrixA * xx + l->MatrixB * yy + CentreX * 256);
   m->Y = (uint32_t) (l->MatrixC * xx + l->MatrixD * yy + CentreY * 256);
   m->OutsideX = x + HOffset;
}

static void DrawMode7Background(int32_t bg, int Math)
{
   const uint32_t Screen = GFX.pCurrentClip - IPPU.Clip;
   const bool RowWindows = HiddenLayers [Screen] >> bg & 1;
   const uint32_t ColourStep = (GFX.r2130 & 1) ? 0 : GFX.ColourStep;
   const ClipData* pClip = GFX.pCurrentClip;
   Mode7Line m;
   uint32_t Line;

   SetMode7(&m);
   for (Line = GFX.StartY; Line <= GFX.EndY; Line++, m.Colours += ColourStep)
   {
      uint32_t clip = 0;

      if (RowWindows)
         pClip = ROW_CLIP(Line) + Screen;
      do
      {
         int32_t Left = 0;
         int32_t Right = SNES_WIDTH;

         if (pClip->Count [bg])
         {
            Left = pClip->Left [clip][bg];
            Right = pClip->Right [clip][bg];
            if (Right <= Left)
               continue;
         }
         SetMode7Line(&m, Line, Left, Right);
         DrawMode7Line16(Math, &m, Line, Left, Right);
      } while (++clip < pClip->Count [bg]);
   }
}
#else
static void DrawBGMode7Background16(uint8_t* Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7(uint16_t, ScreenColors [b & GFX.Mode7Mask]);
}

static void DrawBGMode7Background16Add(uint8_t * Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? COLOR_ADD(ScreenColors[b & GFX.Mode7Mask], p[GFX.Delta]) : COLOR_ADD(ScreenColors[b & GFX.Mode7Mask], GFX.FixedColour)) : ScreenColors[b & GFX.Mode7Mask]);
}

static void DrawBGMode7Background16Add1_2(uint8_t * Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? COLOR_ADD1_2(ScreenColors[b & GFX.Mode7Mask], p[GFX.Delta]) : COLOR_ADD(ScreenColors[b & GFX.Mode7Mask], GFX.FixedColour)) : ScreenColors[b & GFX.Mode7Mask]);
}

static void DrawBGMode7Background16Sub(uint8_t * Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? COLOR_SUB(ScreenColors[b & GFX.Mode7Mask], p[GFX.Delta]) : COLOR_SUB(ScreenColors[b & GFX.Mode7Mask], GFX.FixedColour)) : ScreenColors[b & GFX.Mode7Mask]);
}

static void DrawBGMode7Background16Sub1_2(uint8_t * Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? COLOR_SUB1_2(ScreenColors[b & GFX.Mode7Mask], p[GFX.Delta]) : COLOR_SUB(ScreenColors[b & GFX.Mode7Mask], GFX.FixedColour)) : ScreenColors[b & GFX.Mode7Mask]);
}

#endif

#define RENDER_BACKGROUND_MODE7_i(TYPE,FUNC,COLORFUNC) \
    int32_t aa, cc; \
    uint32_t clip; \
    int32_t dir; \
    int32_t startx, endx; \
    uint32_t ClipCount; \
    uint16_t *ScreenColors; \
    uint8_t *Depth; \
    uint32_t Line; \
    SLineMatrixData *l; \
    uint32_t Left = 0; \
    uint32_t Right = 256; \
    bool allowSimpleCase = false; \
    uint8_t *VRAM1 = Memory.VRAM + 1; \
    uint32_t b; \
    if (GFX.r2130 & 1) \
    { \
        if (IPPU.DirectColourMapsNeedRebuild) \
            S9xBuildDirectColourMaps (); \
        ScreenColors = DirectColourMaps [0]; \
    } \
    else \
        ScreenColors = GFX.Colours; \
    \
    ClipCount = GFX.pCurrentClip->Count [bg]; \
    \
    if (!ClipCount) \
        ClipCount = 1; \
    \
    Screen += GFX.StartY * GFX.Pitch; \
    Depth = GFX.DB + GFX.StartY * GFX.PPL; \
    l = &LineMatrixData [GFX.StartY]; \
    if (!l->MatrixB && !l->MatrixC && (l->MatrixA == 0x0100) && (l->MatrixD == 0x0100) \
        && !LineMatrixData[GFX.EndY].MatrixB && !LineMatrixData[GFX.EndY].MatrixC \
        && (LineMatrixData[GFX.EndY].MatrixA == 0x0100) && (LineMatrixData[GFX.EndY].MatrixD == 0x0100) \
        ) \
        allowSimpleCase = true;  \
    \
    for (Line = GFX.StartY; Line <= GFX.EndY; Line++, Screen += GFX.Pitch, Depth += GFX.PPL, l++) \
    { \
        bool simpleCase = false; \
        int32_t BB; \
        int32_t DD; \
        int32_t yy; \
        \
        int32_t HOffset = ((int32_t) LineData [Line].BG[0].HOffset << M7) >> M7; \
        int32_t VOffset = ((int32_t) LineData [Line].BG[0].VOffset << M7) >> M7; \
        \
        int32_t CentreX = ((int32_t) l->CentreX << M7) >> M7; \
        int32_t CentreY = ((int32_t) l->CentreY << M7) >> M7; \
        \
        GFX.FixedColour = GFX.LineFixedColour [Line] & 0xffff; \
        \
        if (PPU.Mode7VFlip) \
            yy = 255 - (int32_t) Line; \
        else \
            yy = Line; \
        \
   \
       yy += CLIP_10_BIT_SIGNED(VOffset - CentreY); \
        /* Make a special case for the identity matrix, since it's a common case and */ \
        /* can be done much more quickly without special effects */ \
        if (allowSimpleCase && !l->MatrixB && !l->MatrixC && (l->MatrixA == 0x0100) && (l->MatrixD == 0x0100)) \
        { \
            BB = CentreX << 8; \
            DD = (yy + CentreY) << 8; \
            simpleCase = true; \
        } \
        else \
        { \
            BB = l->MatrixB * yy + (CentreX << 8); \
            DD = l->MatrixD * yy + (CentreY << 8); \
        } \
        \
        for (clip = 0; clip < ClipCount; clip++) \
        { \
           TYPE *p; \
           uint8_t *d; \
            int32_t xx; \
            int32_t AA, CC = 0; \
            if (GFX.pCurrentClip->Count [bg]) \
            { \
                Left = GFX.pCurrentClip->Left [clip][bg]; \
                Right = GFX.pCurrentClip->Right [clip][bg]; \
                if (Right <= Left) \
                    continue; \
            } \
            p = (TYPE *) Screen + Left; \
            d = Depth + Left; \
            \
            if (PPU.Mode7HFlip) \
            { \
                startx = Right - 1; \
                endx = Left - 1; \
                dir = -1; \
                aa = -l->MatrixA; \
                cc = -l->MatrixC; \
            } \
            else \
            { \
                startx = Left; \
                endx = Right; \
                dir = 1; \
                aa = l->MatrixA; \
                cc = l->MatrixC; \
            } \
   \
         xx = startx + CLIP_10_BIT_SIGNED(HOffset - CentreX); \
            if (simpleCase) \
            { \
                AA = xx << 8; \
            } \
            else \
            { \
                AA = l->MatrixA * xx; \
                CC = l->MatrixC * xx; \
            } \
            if (simpleCase) \
            { \
                if (!PPU.Mode7Repeat) \
                { \
                    int32_t x = startx; \
                    do \
                    { \
                        int32_t X = ((AA + BB) >> 8) & 0x3ff; \
                        int32_t Y = (DD >> 8) & 0x3ff; \
                        uint8_t *TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
                        b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
         GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
                        if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
                        { \
                            TYPE theColor = COLORFUNC; \
                            *p = (FUNC) | ALPHA_BITS_MASK; \
                            *d = GFX.Z1; \
                        } \
                        AA += aa, p++, d++; \
         x += dir; \
                    } while (x != endx); \
                } \
                else \
                { \
                    int32_t x = startx; \
                    do { \
                        int32_t X = (AA + BB) >> 8; \
                        int32_t Y = DD >> 8; \
\
                        if (((X | Y) & ~0x3ff) == 0) \
                        { \
                            uint8_t *TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
             b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
             GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
                            if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
                            { \
                                TYPE theColor = COLORFUNC; \
                                *p = (FUNC) | ALPHA_BITS_MASK; \
                                *d = GFX.Z1; \
                            } \
                        } \
                        else if (PPU.Mode7Repeat == 3) \
                        { \
                           uint8_t *TileData; \
                           uint32_t b; \
                            X = (x + HOffset) & 7; \
                            Y = (yy + CentreY) & 7; \
             TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
             b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
             GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
                            if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
                            { \
                                TYPE theColor = COLORFUNC; \
                                *p = (FUNC) | ALPHA_BITS_MASK; \
                                *d = GFX.Z1; \
                            } \
                        } \
                        AA += aa; p++; d++; \
         x += dir; \
                    } while (x != endx); \
                } \
            } \
            else if (!PPU.Mode7Repeat) \
            { \
                /* The bilinear interpolator: get the colors at the four points surrounding */ \
                /* the location of one point in the _sampled_ image, and weight them according */ \
                /* to their (city block) distance.  It's very smooth, but blurry with "close up" */ \
                /* points. */ \
                \
                /* 460 (slightly less than 2 source pixels per displayed pixel) is an educated */ \
                /* guess for where bilinear filtering will become a poor method for averaging. */ \
                /* (When reducing the image, the weighting used by a bilinear filter becomes */ \
                /* arbitrary, and a simple mean is a better way to represent the source image.) */ \
                /* You can think of this as a kind of mipmapping. */ \
                if ((aa < 460 && aa > -460) && (cc < 460 && cc > -460)) \
                {\
                    int32_t x; \
                    for (x = startx; x != endx; x += dir, AA += aa, CC += cc, p++, d++) \
                    { \
                        uint32_t xPos = AA + BB; \
                        uint32_t xPix = xPos >> 8; \
                        uint32_t yPos = CC + DD; \
                        uint32_t yPix = yPos >> 8; \
                        uint32_t X = xPix & 0x3ff; \
                        uint32_t Y = yPix & 0x3ff; \
                        uint8_t *TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
         b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
         GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
                        if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
                        { \
                           TYPE theColor; \
                           uint32_t p1, p2, p3, p4; \
                           uint32_t Xdel, Ydel, XY, area1, area2, area3, area4, tempColor; \
                            /* X10 and Y01 are the X and Y coordinates of the next source point over. */ \
                            uint32_t X10 = (xPix + dir) & 0x3ff; \
                            uint32_t Y01 = (yPix + (PPU.Mode7VFlip?-1:1)) & 0x3ff; \
                            uint8_t *TileData10 = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X10 >> 2) & ~1)] << 7); \
                            uint8_t *TileData11 = VRAM1 + (Memory.VRAM[((Y01 & ~7) << 5) + ((X10 >> 2) & ~1)] << 7); \
                            uint8_t *TileData01 = VRAM1 + (Memory.VRAM[((Y01 & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
                            p1 = COLORFUNC; \
                            p1 = (p1 & FIRST_THIRD_COLOR_MASK) | ((p1 & SECOND_COLOR_MASK) << 16); \
                            b = TileData10[((Y & 7) << 4) + ((X10 & 7) << 1)]; \
                            p2 = COLORFUNC; \
                            p2 = (p2 & FIRST_THIRD_COLOR_MASK) | ((p2 & SECOND_COLOR_MASK) << 16); \
                            b = TileData11[((Y01 & 7) << 4) + ((X10 & 7) << 1)]; \
                            p4 = COLORFUNC; \
                            p4 = (p4 & FIRST_THIRD_COLOR_MASK) | ((p4 & SECOND_COLOR_MASK) << 16); \
                            b = TileData01[((Y01 & 7) << 4) + ((X & 7) << 1)]; \
                            p3 = COLORFUNC; \
                            p3 = (p3 & FIRST_THIRD_COLOR_MASK) | ((p3 & SECOND_COLOR_MASK) << 16); \
                            /* Xdel, Ydel: position (in 1/32nds) between the points */ \
                            Xdel = (xPos >> 3) & 0x1F; \
                            Ydel = (yPos >> 3) & 0x1F; \
                            XY = (Xdel*Ydel) >> 5; \
                            area1 = 0x20 + XY - Xdel - Ydel; \
                            area2 = Xdel - XY; \
                            area3 = Ydel - XY; \
                            area4 = XY; \
                            if(PPU.Mode7HFlip){ \
                                uint32_t tmp=area1; area1=area2; area2=tmp; \
                                tmp=area3; area3=area4; area4=tmp; \
                            } \
                            if(PPU.Mode7VFlip){ \
                                uint32_t tmp=area1; area1=area3; area3=tmp; \
                                tmp=area2; area2=area4; area4=tmp; \
                            } \
                            tempColor = ((area1 * p1) + \
                                                (area2 * p2) + \
                                                (area3 * p3) + \
                                                (area4 * p4)) >> 5; \
                            theColor  = (tempColor & FIRST_THIRD_COLOR_MASK) | ((tempColor >> 16) & SECOND_COLOR_MASK); \
                            *p        = (FUNC) | ALPHA_BITS_MASK; \
                            *d = GFX.Z1; \
                        } \
                    } \
                } \
                else \
                    /* The oversampling method: get the colors at four corners of a square */ \
                    /* in the _displayed_ image, and average them.  It's sharp and clean, but */ \
                    /* gives the usual huge pixels when the source image gets "close." */ \
                { \
                   uint32_t BB10, BB01, BB11, DD10, DD01, DD11; \
                   int32_t x; \
                    /* Find the dimensions of the square in the source image whose corners will be examined. */ \
                    uint32_t aaDelX = aa >> 1; \
                    uint32_t ccDelX = cc >> 1; \
                    uint32_t bbDelY = l->MatrixB >> 1; \
                    uint32_t ddDelY = l->MatrixD >> 1; \
                    /* Offset the location within the source image so that the four sampled points */ \
                    /* center around where the single point would otherwise have been drawn. */ \
                    BB -= (bbDelY >> 1); \
                    DD -= (ddDelY >> 1); \
                    AA -= (aaDelX >> 1); \
                    CC -= (ccDelX >> 1); \
                    BB10 = BB + aaDelX; \
                    BB01 = BB + bbDelY; \
                    BB11 = BB + aaDelX + bbDelY; \
                    DD10 = DD + ccDelX; \
                    DD01 = DD + ddDelY; \
                    DD11 = DD + ccDelX + ddDelY; \
                    for (x = startx; x != endx; x += dir, AA += aa, CC += cc, p++, d++) \
                    { \
                        uint32_t X = ((AA + BB) >> 8) & 0x3ff; \
                        uint32_t Y = ((CC + DD) >> 8) & 0x3ff; \
                        uint8_t *TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
         b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
         GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
                        if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
                        { \
                           TYPE p1, p2, p3, p4, theColor; \
                            /* X, Y, X10, Y10, etc. are the coordinates of the four pixels within the */ \
                            /* source image that we're going to examine. */ \
                            uint32_t X10 = ((AA + BB10) >> 8) & 0x3ff; \
                            uint32_t Y10 = ((CC + DD10) >> 8) & 0x3ff; \
                            uint32_t X01 = ((AA + BB01) >> 8) & 0x3ff; \
                            uint32_t Y01 = ((CC + DD01) >> 8) & 0x3ff; \
                            uint32_t X11 = ((AA + BB11) >> 8) & 0x3ff; \
                            uint32_t Y11 = ((CC + DD11) >> 8) & 0x3ff; \
                            uint8_t *TileData10 = VRAM1 + (Memory.VRAM[((Y10 & ~7) << 5) + ((X10 >> 2) & ~1)] << 7); \
                            uint8_t *TileData01 = VRAM1 + (Memory.VRAM[((Y01 & ~7) << 5) + ((X01 >> 2) & ~1)] << 7); \
                            uint8_t *TileData11 = VRAM1 + (Memory.VRAM[((Y11 & ~7) << 5) + ((X11 >> 2) & ~1)] << 7); \
                            p1 = COLORFUNC; \
                            b = TileData10[((Y10 & 7) << 4) + ((X10 & 7) << 1)]; \
                            p2 = COLORFUNC; \
                            b = TileData01[((Y01 & 7) << 4) + ((X01 & 7) << 1)]; \
                            p3 = COLORFUNC; \
                            b = TileData11[((Y11 & 7) << 4) + ((X11 & 7) << 1)]; \
                            p4 = COLORFUNC; \
                            theColor = Q_INTERPOLATE(p1, p2, p3, p4); \
                            *p = (FUNC) | ALPHA_BITS_MASK; \
                            *d = GFX.Z1; \
                        } \
                    } \
                } \
            } \
            else \
            { \
                int32_t x; \
                for (x = startx; x != endx; x += dir, AA += aa, CC += cc, p++, d++) \
                { \
                    uint32_t xPos = AA + BB; \
                    uint32_t xPix = xPos >> 8; \
                    uint32_t yPos = CC + DD; \
                    uint32_t yPix = yPos >> 8; \
                    uint32_t X = xPix; \
                    uint32_t Y = yPix; \
                    \
\
                    if (((X | Y) & ~0x3ff) == 0) \
                    { \
                        uint8_t *TileData = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
         b = TileData[((Y & 7) << 4) + ((X & 7) << 1)]; \
         GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
                        if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
                        { \
                           uint32_t p1, p2, p4, p3; \
                           uint32_t Xdel, Ydel, XY, area1, area2, area3, area4; \
                           uint32_t tempColor; \
                           TYPE theColor; \
                            /* X10 and Y01 are the X and Y coordinates of the next source point over. */ \
                            uint32_t X10 = (xPix + dir) & 0x3ff; \
                            uint32_t Y01 = (yPix + dir) & 0x3ff; \
                            uint8_t *TileData10 = VRAM1 + (Memory.VRAM[((Y & ~7) << 5) + ((X10 >> 2) & ~1)] << 7); \
                            uint8_t *TileData11 = VRAM1 + (Memory.VRAM[((Y01 & ~7) << 5) + ((X10 >> 2) & ~1)] << 7); \
                            uint8_t *TileData01 = VRAM1 + (Memory.VRAM[((Y01 & ~7) << 5) + ((X >> 2) & ~1)] << 7); \
                            p1 = COLORFUNC; \
                            p1 = (p1 & FIRST_THIRD_COLOR_MASK) | ((p1 & SECOND_COLOR_MASK) << 16); \
                            b = TileData10[((Y & 7) << 4) + ((X10 & 7) << 1)]; \
                            p2 = COLORFUNC; \
                            p2 = (p2 & FIRST_THIRD_COLOR_MASK) | ((p2 & SECOND_COLOR_MASK) << 16); \
                            b = TileData11[((Y01 & 7) << 4) + ((X10 & 7) << 1)]; \
                            p4 = COLORFUNC; \
                            p4 = (p4 & FIRST_THIRD_COLOR_MASK) | ((p4 & SECOND_COLOR_MASK) << 16); \
                            b = TileData01[((Y01 & 7) << 4) + ((X & 7) << 1)]; \
                            p3 = COLORFUNC; \
                            p3 = (p3 & FIRST_THIRD_COLOR_MASK) | ((p3 & SECOND_COLOR_MASK) << 16); \
                            /* Xdel, Ydel: position (in 1/32nds) between the points */ \
                           Xdel = (xPos >> 3) & 0x1F; \
                           Ydel = (yPos >> 3) & 0x1F; \
                           XY = (Xdel*Ydel) >> 5; \
                           area1 = 0x20 + XY - Xdel - Ydel; \
                           area2 = Xdel - XY; \
                           area3 = Ydel - XY; \
                           area4 = XY; \
                           tempColor = ((area1 * p1) + \
                                                (area2 * p2) + \
                                                (area3 * p3) + \
                                                (area4 * p4)) >> 5; \
                            theColor = (tempColor & FIRST_THIRD_COLOR_MASK) | ((tempColor >> 16) & SECOND_COLOR_MASK); \
                            *p = (FUNC) | ALPHA_BITS_MASK; \
                            *d = GFX.Z1; \
                        } \
                    } \
                    else \
                    { \
                        if (PPU.Mode7Repeat == 3) \
                        { \
                            X = (x + HOffset) & 7; \
                            Y = (yy + CentreY) & 7; \
             b = VRAM1[((Y & 7) << 4) + ((X & 7) << 1)]; \
             GFX.Z1 = Mode7Depths [(b & GFX.Mode7PriorityMask) >> 7]; \
                            if (GFX.Z1 > *d && (b & GFX.Mode7Mask) ) \
                            { \
                                TYPE theColor = COLORFUNC; \
                                *p = (FUNC) | ALPHA_BITS_MASK; \
                                *d = GFX.Z1; \
                            } \
                        } \
                    } \
                } \
            } \
        } \
    }

static uint32_t Q_INTERPOLATE(uint32_t A, uint32_t B, uint32_t C, uint32_t D)
{
   uint32_t x = ((A >> 2) & HIGH_BITS_SHIFTED_TWO_MASK) + ((B >> 2) & HIGH_BITS_SHIFTED_TWO_MASK) + ((C >> 2) & HIGH_BITS_SHIFTED_TWO_MASK) + ((D >> 2) & HIGH_BITS_SHIFTED_TWO_MASK);
   uint32_t y = (A & TWO_LOW_BITS_MASK) + (B & TWO_LOW_BITS_MASK) + (C & TWO_LOW_BITS_MASK) + (D & TWO_LOW_BITS_MASK);
   y = (y >> 2) & TWO_LOW_BITS_MASK;
   return x + y;
}

static void DrawBGMode7Background16_i(uint8_t* Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7_i(uint16_t, theColor, (ScreenColors[b & GFX.Mode7Mask]));
}

static void DrawBGMode7Background16Add_i(uint8_t* Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7_i(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? (COLOR_ADD(theColor, p[GFX.Delta])) : (COLOR_ADD(theColor, GFX.FixedColour))) : theColor, (ScreenColors[b & GFX.Mode7Mask]));
}

static void DrawBGMode7Background16Add1_2_i(uint8_t* Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7_i(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? COLOR_ADD1_2(theColor, p[GFX.Delta]) : COLOR_ADD(theColor, GFX.FixedColour)) : theColor, (ScreenColors[b & GFX.Mode7Mask]));
}

static void DrawBGMode7Background16Sub_i(uint8_t* Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7_i(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? COLOR_SUB(theColor, p[GFX.Delta]) : COLOR_SUB(theColor, GFX.FixedColour)) : theColor, (ScreenColors[b & GFX.Mode7Mask]));
}

static void DrawBGMode7Background16Sub1_2_i(uint8_t* Screen, int32_t bg)
{
   RENDER_BACKGROUND_MODE7_i(uint16_t, *(d + GFX.DepthDelta) ? (*(d + GFX.DepthDelta) != 1 ? COLOR_SUB1_2(theColor, p[GFX.Delta]) : COLOR_SUB(theColor, GFX.FixedColour)) : theColor, (ScreenColors[b & GFX.Mode7Mask]));
}

/* IPPU.Clip is right for lines whose windows are at ClipWindow, or for all
 * lines if nothing that is drawn depends on it. */
static bool     ClipValid HOT;
static bool     ClipDepends HOT;
static uint32_t ClipWindow HOT;

/* Whether the windows' positions make a difference to anything */
static bool WindowsInUse(void)
{
   const uint32_t MainMode = Memory.FillRAM [0x2130] & 0xc0;
   const uint32_t SubMode = Memory.FillRAM [0x2130] & 0x30;
   uint32_t Layers = ((Memory.FillRAM [0x212c] & Memory.FillRAM [0x212e]) | (Memory.FillRAM [0x212d] & Memory.FillRAM [0x212f])) & 0x1f;
   uint32_t w;

   if ((MainMode && MainMode != 0xc0) || (SubMode && SubMode != 0x30))
      Layers |= 1 << 5;
   for (w = 0; w < 6; w++)
      if ((Layers >> w & 1) && (PPU.ClipWindow1Enable [w] || PPU.ClipWindow2Enable [w]))
         return true;
   return false;
}

/* Makes IPPU.Clip right for a line */
static void SetClipWindows(uint32_t Line)
{
   if (ClipValid && (!ClipDepends || ClipWindow == GFX.LineWindow [Line]))
      return;
   ClipWindow = GFX.LineWindow [Line];
   ClipValid = true;
   ComputeClipWindows(IPPU.Clip, ClipWindow);
}

#ifdef TILE_ROWS
/* What the windows leave of a band's rows, where they are not at the same
 * place on all of its lines. ROW_CLIP(y) is what IPPU.Clip would be for a row.
 * Of IPPU.Clip itself, the parts for the colour windows then only tell whether
 * there are any, and a layer that has the same parts on all lines has them
 * there as well. HiddenLayers has a bit for each of the others, which are drawn
 * from the leftmost to the rightmost pixel seen on any line, with HideLayer
 * around that. */
static ClipData BandClips [UPDATE_SCREEN_BAND] [2] HOT;

static bool SameClip(const ClipData* a, const ClipData* b, uint32_t Layer)
{
   uint32_t i;

   if (a->Count [Layer] != b->Count [Layer])
      return false;
   for (i = 0; i < a->Count [Layer]; i++)
      if (a->Left [i][Layer] != b->Left [i][Layer] || a->Right [i][Layer] != b->Right [i][Layer])
         return false;
   return true;
}

/* Finds out about the windows of rows GFX.StartY to GFX.EndY. May make the band
 * smaller: whether there is a colour window is the same on all of it. */
static void SetBandWindows(void)
{
   const uint32_t First = GFX.StartY >> GFX.TwoRows;
   uint32_t Last = GFX.EndY >> GFX.TwoRows;
   uint32_t Line = First;
   uint32_t c, w, y, i;

   HiddenLayers [0] = HiddenLayers [1] = 0;
   if (ClipDepends)
      while (Line < Last && GFX.LineWindow [Line + 1] == GFX.LineWindow [First])
         Line++;
   if (!ClipDepends || Line == Last)
   {
      SetClipWindows(First);
      for (i = 0; i < UPDATE_SCREEN_BAND; i++)
         GFX.RowClips [i] = IPPU.Clip;
      return;
   }

   ClipValid = false;
   for (Line = First; Line <= Last; Line++)
   {
      const ClipData* Clip = BandClips [Line - First];

      if (Line > First && GFX.LineWindow [Line] == GFX.LineWindow [Line - 1])
         Clip = ROW_CLIP((Line - 1) << GFX.TwoRows);
      else
         ComputeClipWindows(BandClips [Line - First], GFX.LineWindow [Line]);
      if (!Clip [0].Count [5] != !BandClips [0][0].Count [5] || !Clip [1].Count [5] != !BandClips [0][1].Count [5])
      {
         Last = Line - 1;
         GFX.EndY = (Line << GFX.TwoRows) - 1;
         break;
      }
      ROW_CLIP(Line << GFX.TwoRows) = Clip;
      ROW_CLIP((Line << GFX.TwoRows) | GFX.TwoRows) = Clip;
   }

   for (c = 0; c < 2; c++)
   {
      const ClipData* All = &BandClips [0][c];
      ClipData* Clip = &IPPU.Clip [c];

      Clip->Count [5] = All->Count [5];
      for (w = 0; w < 5; w++)
      {
         uint32_t Left = SNES_WIDTH;
         uint32_t Right = 0;

         if (!((c ? GFX.r212d : GFX.r212c) >> w & 1))
            continue;
         for (y = GFX.StartY; y <= GFX.EndY && SameClip(ROW_CLIP(y) + c, All, w); y++)
            ;
         if (y > GFX.EndY)
         {
            Clip->Count [w] = All->Count [w];
            for (i = 0; i < All->Count [w]; i++)
            {
               Clip->Left [i][w] = All->Left [i][w];
               Clip->Right [i][w] = All->Right [i][w];
            }
            continue;
         }

         for (y = GFX.StartY; y <= GFX.EndY; y++)
         {
            const ClipData* p = ROW_CLIP(y) + c;
            for (i = 0; i < p->Count [w]; i++)
               if (p->Left [i][w] < p->Right [i][w])
               {
                  Left = MIN(Left, p->Left [i][w]);
                  Right = MAX(Right, p->Right [i][w]);
               }
            if (!p->Count [w])
            {
               Left = 0;
               Right = SNES_WIDTH;
            }
         }
         Clip->Count [w] = 1;
         Clip->Left [0][w] = Left;
         Clip->Right [0][w] = Right;
         if (Left < Right)
            HiddenLayers [c] |= 1 << w;
      }
   }
}

/* The colours of rows GFX.StartY to GFX.EndY. Next is the first line that has
 * others than row StartY. */
static void SetBandColours(uint32_t Next)
{
   uint32_t Line = GFX.StartY;
   uint16_t* Palette = Palettes [0];

   /* two rows for a line: UpdateInBands ends the band there */
   if (GFX.TwoRows || Next > GFX.EndY)
      return;
   while (++Line <= GFX.EndY)
   {
      Palette += 256;
      LastPalette++;
      memcpy(Palette, Palette - 256, sizeof(Palettes [0]));
      for (; ColoursDone < ColourChanges && ColourChange [ColoursDone].Line == Line; ColoursDone++)
         Palette [ColourChange [ColoursDone].Index] = ColourChange [ColoursDone].Colour;
   }
   GFX.ColourStep = 256;
}

/* All depths are below this. A pixel with this bit in its depth looks as if
 * something was drawn there that is in front of everything. */
#define HIDDEN 0x40404040

/* Hides the pixels of a row from Left up to Right - 1, or shows them again */
static void HidePixels(uint8_t* Depths, uint32_t Left, uint32_t Right, bool Hide)
{
   uint32_t* d = (uint32_t*) (Depths + (Left & ~3));
   uint32_t* End = (uint32_t*) (Depths + (Right & ~3));

   if (Left >= Right)
      return;
   if (Left & 3)
   {
      uint32_t Mask = HIDDEN & HeadMask [Left & 3];
      if (d == End)
         Mask &= TailMask [Right & 3];
      *d = Hide ? *d | Mask : *d & ~Mask;
      if (d++ == End)
         return;
   }
   if (Hide)
      for (; d < End; d++)
         *d |= HIDDEN;
   else
      for (; d < End; d++)
         *d &= ~HIDDEN;
   if (Right & 3)
   {
      uint32_t Mask = HIDDEN & TailMask [Right & 3];
      *d = Hide ? *d | Mask : *d & ~Mask;
   }
}

/* Shows those pixels of a row that the windows leave of the sprites. In a
 * function of its own, because the compiler checks the stack at the end of one
 * that has an array there: HideLayer() mostly has nothing to do. */
static void NO_INLINE ShowOBJWindows(uint8_t* Depths, const ClipData* Clip)
{
   OBJWindow Windows [7];
   uint32_t i;

   GetOBJWindows(Clip, Windows);
   for (i = 0; Windows [i].Pos < SNES_WIDTH; i++)
      if (Windows [i].Value)
         HidePixels(Depths, Windows [i].Pos << GFX.HiRes, MIN(Windows [i + 1].Pos, SNES_WIDTH) << GFX.HiRes, false);
}

/* Before a layer is drawn: hides the pixels that it is not to be drawn on, if
 * they are not the same on every row of the band. After it: shows them again. */
static void HideLayer(uint32_t Layer, bool Hide)
{
   const uint32_t c = GFX.pCurrentClip - IPPU.Clip;
   uint32_t y, i;

   if (!(HiddenLayers [c] >> Layer & 1))
      return;
   for (y = GFX.StartY; y <= GFX.EndY; y++)
   {
      const ClipData* p = ROW_CLIP(y) + c;
      uint8_t* Depths = GFX.DB + y * GFX.ZPitch;

      if (!p->Count [Layer])
         continue;
      HidePixels(Depths, GFX.pCurrentClip->Left [0][Layer] << GFX.HiRes, GFX.pCurrentClip->Right [0][Layer] << GFX.HiRes, Hide);
      if (Hide && Layer == 4)
         ShowOBJWindows(Depths, p);
      else if (Hide)
         for (i = 0; i < p->Count [Layer]; i++)
            HidePixels(Depths, p->Left [i][Layer] << GFX.HiRes, p->Right [i][Layer] << GFX.HiRes, false);
   }
}
#else
#define HideLayer(Layer, Hide) ((void) 0)
#endif

static void RenderScreen(uint8_t* Screen, bool sub, bool force_no_add, uint8_t D)
{
   bool BG0;
   bool BG1;
   bool BG2;
   bool BG3;
   bool OB;

   GFX.S = Screen;

   if (!sub)
   {
      GFX.pCurrentClip = &IPPU.Clip [0];
      BG0 = ON_MAIN(0);
      BG1 = ON_MAIN(1);
      BG2 = ON_MAIN(2);
      BG3 = ON_MAIN(3);
      OB  = ON_MAIN(4);
   }
   else
   {
      GFX.pCurrentClip = &IPPU.Clip [1];
      BG0 = ON_SUB(0);
      BG1 = ON_SUB(1);
      BG2 = ON_SUB(2);
      BG3 = ON_SUB(3);
      OB  = ON_SUB(4);
   }

   sub |= force_no_add;

   switch (PPU.BGMode)
   {
      case 0:
      case 1:
         if (OB)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(4));
            HideLayer(4, true);
            DrawOBJS(!sub, D);
            HideLayer(4, false);
         }
         if (BG0)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(0));
            HideLayer(0, true);
            DrawBackground(PPU.BGMode, 0, D + 10, D + 14);
            HideLayer(0, false);
         }
         if (BG1)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(1));
            HideLayer(1, true);
            DrawBackground(PPU.BGMode, 1, D + 9, D + 13);
            HideLayer(1, false);
         }
         if (BG2)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(2));
            HideLayer(2, true);
            DrawBackground(PPU.BGMode, 2, D + 3, PPU.BG3Priority ? D + 17 : D + 6);
            HideLayer(2, false);
         }
         if (BG3 && PPU.BGMode == 0)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(3));
            HideLayer(3, true);
            DrawBackground(PPU.BGMode, 3, D + 2, D + 5);
            HideLayer(3, false);
         }
         break;
      case 2:
      case 3:
      case 4:
      case 5:
      case 6:
         if (OB)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(4));
            HideLayer(4, true);
            DrawOBJS(!sub, D);
            HideLayer(4, false);
         }
         if (BG0)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(0));
            HideLayer(0, true);
            DrawBackground(PPU.BGMode, 0, D + 5, D + 13);
            HideLayer(0, false);
         }
         if (BG1 && PPU.BGMode != 6)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(1));
            HideLayer(1, true);
            DrawBackground(PPU.BGMode, 1, D + 2, D + 9);
            HideLayer(1, false);
         }
         break;
      case 7:
         if (OB)
         {
            SelectTileRenderer(sub || !SUB_OR_ADD(4));
            HideLayer(4, true);
            DrawOBJS(!sub, D);
            HideLayer(4, false);
         }
         if (BG0 || ((Memory.FillRAM [0x2133] & 0x40) && BG1))
         {
            int32_t bg;

            if ((Memory.FillRAM [0x2133] & 0x40) && BG1)
            {
               GFX.Mode7Mask = 0x7f;
               GFX.Mode7PriorityMask = 0x80;
               Mode7Depths [0] = (BG0 ? 5 : 1) + D;
               Mode7Depths [1] = 9 + D;
               bg = 1;
            }
            else
            {
               GFX.Mode7Mask = 0xff;
               GFX.Mode7PriorityMask = 0;
               Mode7Depths [0] = 5 + D;
               Mode7Depths [1] = 5 + D;
               bg = 0;
            }
#ifdef TILE_ROWS
            if (sub || !SUB_OR_ADD(0))
               DrawMode7Background(bg, 0);
            else if (GFX.r2131 & 0x80)
               DrawMode7Background(bg, (GFX.r2131 & 0x40) ? BACKDROP_SUB1_2 : BACKDROP_SUB);
            else
               DrawMode7Background(bg, (GFX.r2131 & 0x40) ? BACKDROP_ADD1_2 : BACKDROP_ADD);
#else
            if (sub || !SUB_OR_ADD(0))
               DrawBGMode7Background16(Screen, bg);
            else
            {
               if (GFX.r2131 & 0x80)
               {
                  if (GFX.r2131 & 0x40)
                     DrawBGMode7Background16Sub1_2(Screen, bg);
                  else
                     DrawBGMode7Background16Sub(Screen, bg);
               }
               else
               {
                  if (GFX.r2131 & 0x40)
                     DrawBGMode7Background16Add1_2(Screen, bg);
                  else
                     DrawBGMode7Background16Add(Screen, bg);
               }
            }
#endif
         }
         break;
      default:
         break;
   }
}

#ifdef __GNUC__
typedef uint32_t __attribute__((may_alias)) wide_pixel;
#else
typedef uint32_t wide_pixel;
#endif

/* Makes two pixels of each of the 256 in a row, from the last one on. The row
 * was drawn a while ago, and so was the next one, Next bytes further: it's
 * fetched meanwhile. */
static void WidenRow(uint16_t* Row, uint32_t Next)
{
   int32_t x;

   for (x = 256 - 8; x >= 0; x -= 8)
   {
      const uint16_t* const p = Row + x;
      wide_pixel* const q = (wide_pixel*) Row + x;
      const uint32_t p7 = p [7], p6 = p [6], p5 = p [5], p4 = p [4], p3 = p [3], p2 = p [2], p1 = p [1], p0 = p [0];

      if (x >= 128)
         NEW_LINE(q);
      PREFETCH((const uint8_t*) p + Next);
      q [7] = p7 | p7 << 16;
      q [6] = p6 | p6 << 16;
      q [5] = p5 | p5 << 16;
      q [4] = p4 | p4 << 16;
      q [3] = p3 | p3 << 16;
      q [2] = p2 | p2 << 16;
      q [1] = p1 | p1 << 16;
      q [0] = p0 | p0 << 16;
   }
}

/* Makes the picture one of 512 columns, or of twice the rows, if the lines from
 * GFX.StartY on need that and those before didn't */
static void EnlargePicture(void)
{
   uint32_t starty = GFX.StartY;

   if (PPU.BGMode == 5 || PPU.BGMode == 6 || IPPU.Interlace || IPPU.DoubleHeightPixels)
   {
      if (PPU.BGMode == 5 || PPU.BGMode == 6 || IPPU.Interlace)
         IPPU.RenderedScreenWidth = 512;

      if (IPPU.DoubleHeightPixels)
         starty = GFX.StartY * 2;

      if ((PPU.BGMode == 5 || PPU.BGMode == 6) && !IPPU.DoubleWidthPixels)
      {
         /* The game has switched from lo-res to hi-res mode part way down
          * the screen. Scale any existing lo-res pixels on screen */
         uint32_t y;
         for (y = 0; y < starty; y++)
            WidenRow((uint16_t*) (GFX.Screen + y * GFX.Pitch2), y + 1 < starty ? GFX.Pitch2 : 0);
         IPPU.DoubleWidthPixels = true;
         IPPU.HalfWidthPixels = false;
      }
      /* BJ: And we have to change the height if Interlace gets set,
       *     too. */
      if (IPPU.Interlace && !IPPU.DoubleHeightPixels)
      {
         int32_t y;

         IPPU.RenderedScreenHeight = PPU.ScreenHeight << 1;
         IPPU.DoubleHeightPixels   = true;
         GFX.Pitch2                = GFX.RealPitch;
         GFX.Pitch                 = GFX.RealPitch * 2;
         GFX.PPL                   = GFX.RealPitch;
         GFX.PPLx2                 = GFX.RealPitch;

         /* The game has switched from non-interlaced to interlaced mode
          * part way down the screen. Scale everything. */
         for (y = (int32_t) GFX.StartY - 1; y >= 0; y--)
         {
            /* memmove converted: Same malloc, different addresses, and identical addresses at line 0 [Neb]
             * DS2 DMA notes: This code path is unused [Neb] */
            memcpy(GFX.Screen + y * 2 * GFX.Pitch2, GFX.Screen + y * GFX.Pitch2, GFX.Pitch2);
            /* memmove converted: Same malloc, different addresses [Neb] */
            memcpy(GFX.Screen + (y * 2 + 1) * GFX.Pitch2, GFX.Screen + y * GFX.Pitch2, GFX.Pitch2);
         }
      }
   }
}

/* Draws lines GFX.StartY to GFX.EndY in any mode, all of them in one go. They
 * all have the same fixed colour, and the same colour 0. */
static void UpdateWholeScreen(void)
{
   const int32_t x2 = (PPU.BGMode == 5 || PPU.BGMode == 6 || IPPU.Interlace) ? 2 : 1;
   const uint32_t starty = IPPU.DoubleHeightPixels ? GFX.StartY * 2 : GFX.StartY;
   const uint32_t endy = IPPU.DoubleHeightPixels ? GFX.EndY * 2 + 1 : GFX.EndY;
   const uint32_t black = BLACK | (BLACK << 16);

   if (!PPU.ForcedBlanking && ADD_OR_SUB_ON_ANYTHING && (GFX.r2130 & 0x30) != 0x30 && !((GFX.r2130 & 0x30) == 0x10 && IPPU.Clip[1].Count[5] == 0))
   {
      ClipData* pClip;

      /* Clear the z-buffer, marking areas 'covered' by the fixed
       * colour as depth 1. */
      pClip = &IPPU.Clip [1];

      /* Clear the z-buffer */
      if (pClip->Count [5])
      {
         /* Colour window enabled. */
         uint32_t y;
         for (y = starty; y <= endy; y++)
         {
            uint32_t c;

            memset(GFX.SubZBuffer + y * GFX.ZPitch, 0, IPPU.RenderedScreenWidth);
            memset(GFX.ZBuffer + y * GFX.ZPitch, 0, IPPU.RenderedScreenWidth);

            if (IPPU.Clip [0].Count [5])
            {
               uint32_t* p = (uint32_t*)(GFX.SubScreen + y * GFX.Pitch2);
               uint32_t* q = (uint32_t*)((uint16_t*) p + IPPU.RenderedScreenWidth);
               while (p < q)
                  *p++ = black;
            }

            for (c = 0; c < pClip->Count [5]; c++)
            {
               if (pClip->Right [c][5] > pClip->Left [c][5])
               {
                  memset(GFX.SubZBuffer + y * GFX.ZPitch + pClip->Left [c][5] * x2, 1, (pClip->Right [c][5] - pClip->Left [c][5]) * x2);

                  if (IPPU.Clip [0].Count [5])
                  {
                     /* Blast, have to clear the sub-screen to the fixed-colour
                      * because there is a colour window in effect clipping
                      * the main screen that will allow the sub-screen
                      * 'underneath' to show through. */

                     uint16_t* p = (uint16_t*)(GFX.SubScreen + y * GFX.Pitch2);
                     uint16_t* q = p + pClip->Right [c][5] * x2;
                     p += pClip->Left [c][5] * x2;

                     while (p < q)
                        *p++ = (uint16_t) GFX.FixedColour;
                  }
               }
            }
         }
      }
      else
      {
         uint32_t y;
         for (y = starty; y <= endy; y++)
         {
            memset(GFX.ZBuffer + y * GFX.ZPitch, 0, IPPU.RenderedScreenWidth);
            memset(GFX.SubZBuffer + y * GFX.ZPitch, 1, IPPU.RenderedScreenWidth);

            if (IPPU.Clip [0].Count [5])
            {
               /* Blast, have to clear the sub-screen to the fixed-colour
                * because there is a colour window in effect clipping
                * the main screen that will allow the sub-screen
                * 'underneath' to show through. */
               uint32_t b = GFX.FixedColour | (GFX.FixedColour << 16);
               uint32_t* p = (uint32_t*)(GFX.SubScreen + y * GFX.Pitch2);
               uint32_t* q = (uint32_t*)((uint16_t*) p + IPPU.RenderedScreenWidth);

               while (p < q)
                  *p++ = b;
            }
         }
      }

      if (ANYTHING_ON_SUB)
      {
         GFX.DB = GFX.SubZBuffer;
         RenderScreen(GFX.SubScreen, true, true, SUB_SCREEN_DEPTH);
      }

      if (IPPU.Clip [0].Count [5])
      {
         uint32_t y;
         for (y = starty; y <= endy; y++)
         {
            uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2);
            uint8_t* d = GFX.SubZBuffer + y * GFX.ZPitch;
            uint8_t* e = d + IPPU.RenderedScreenWidth;

            while (d < e)
            {
               if (*d > 1)
                  *p = *(p + GFX.Delta);
               else
                  *p = BLACK;
               d++;
               p++;
            }
         }
      }

      GFX.DB = GFX.ZBuffer;
      RenderScreen(GFX.Screen, false, false, MAIN_SCREEN_DEPTH);

      if (SUB_OR_ADD(5))
      {
         uint32_t y;
         uint32_t back = IPPU.ScreenColors [0];
         uint32_t Left = 0;
         uint32_t Right = 256;
         uint32_t Count;

         pClip = &IPPU.Clip [0];
         for (y = starty; y <= endy; y++)
         {
            uint32_t b;
            if (!(Count = pClip->Count [5]))
            {
               Left = 0;
               Right = 256 * x2;
               Count = 1;
            }

            for (b = 0; b < Count; b++)
            {
               if (pClip->Count [5])
               {
                  Left = pClip->Left [b][5] * x2;
                  Right = pClip->Right [b][5] * x2;
                  if (Right <= Left)
                     continue;
               }

               if (GFX.r2131 & 0x80)
               {
                  if (GFX.r2131 & 0x40)
                  {
                     /* Subtract, halving the result. */
                     uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2) + Left;
                     uint8_t* d = GFX.ZBuffer + y * GFX.ZPitch;
                     uint8_t* s = GFX.SubZBuffer + y * GFX.ZPitch + Left;
                     uint8_t* e = d + Right;
                     uint16_t back_fixed = COLOR_SUB(back, GFX.FixedColour);

                     d += Left;
                     while (d < e)
                     {
                        if (*d == 0)
                        {
                           if (*s)
                           {
                              if (*s != 1)
                                 *p = COLOR_SUB1_2(back, *(p + GFX.Delta));
                              else
                                 *p = back_fixed;
                           }
                           else
                              *p = (uint16_t) back;
                        }
                        d++;
                        p++;
                        s++;
                     }
                  }
                  else
                  {
                     /* Subtract */
                     uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2) + Left;
                     uint8_t* s = GFX.SubZBuffer + y * GFX.ZPitch + Left;
                     uint8_t* d = GFX.ZBuffer + y * GFX.ZPitch;
                     uint8_t* e = d + Right;
                     uint16_t back_fixed = COLOR_SUB(back, GFX.FixedColour);

                     d += Left;
                     while (d < e)
                     {
                        if (*d == 0)
                        {
                           if (*s)
                           {
                              if (*s != 1)
                                 *p = COLOR_SUB(back, *(p + GFX.Delta));
                              else
                                 *p = back_fixed;
                           }
                           else
                              *p = (uint16_t) back;
                        }
                        d++;
                        p++;
                        s++;
                     }
                  }
               }
               else if (GFX.r2131 & 0x40)
               {
                  uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2) + Left;
                  uint8_t* d = GFX.ZBuffer + y * GFX.ZPitch;
                  uint8_t* s = GFX.SubZBuffer + y * GFX.ZPitch + Left;
                  uint8_t* e = d + Right;
                  uint16_t back_fixed = COLOR_ADD(back, GFX.FixedColour);
                  d += Left;
                  while (d < e)
                  {
                     if (*d == 0)
                     {
                        if (*s)
                        {
                           if (*s != 1)
                              *p = COLOR_ADD1_2(back, *(p + GFX.Delta));
                           else
                              *p = back_fixed;
                        }
                        else
                           *p = (uint16_t) back;
                     }
                     d++;
                     p++;
                     s++;
                  }
               }
               else if (back != 0)
               {
                  uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2) + Left;
                  uint8_t* d = GFX.ZBuffer + y * GFX.ZPitch;
                  uint8_t* s = GFX.SubZBuffer + y * GFX.ZPitch + Left;
                  uint8_t* e = d + Right;
                  uint16_t back_fixed = COLOR_ADD(back, GFX.FixedColour);
                  d += Left;
                  while (d < e)
                  {
                     if (*d == 0)
                     {
                        if (*s)
                        {
                           if (*s != 1)
                              *p = COLOR_ADD(back, *(p + GFX.Delta));
                           else
                              *p = back_fixed;
                        }
                        else
                           *p = (uint16_t) back;
                     }
                     d++;
                     p++;
                     s++;
                  }
               }
               else
               {
                  if (!pClip->Count [5])
                  {
                     /* The backdrop has not been cleared yet - so
                      * copy the sub-screen to the main screen
                      * or fill it with the back-drop colour if the
                      * sub-screen is clear. */
                     uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2) + Left;
                     uint8_t* d = GFX.ZBuffer + y * GFX.ZPitch;
                     uint8_t* s = GFX.SubZBuffer + y * GFX.ZPitch + Left;
                     uint8_t* e = d + Right;
                     d += Left;
                     while (d < e)
                     {
                        if (*d == 0)
                        {
                           if (*s)
                           {
                              if (*s != 1)
                                 *p = *(p + GFX.Delta);
                              else
                                 *p = GFX.FixedColour;
                           }
                           else
                              *p = (uint16_t) back;
                        }
                        d++;
                        p++;
                        s++;
                     }
                  }
               }
            }
         }
      } /* --if (SUB_OR_ADD(5)) */
      else
      {
         uint32_t y;
         /* Subscreen not being added to back */
         uint32_t back = IPPU.ScreenColors [0] | (IPPU.ScreenColors [0] << 16);
         pClip = &IPPU.Clip [0];

         if (pClip->Count [5])
         {
            for (y = starty; y <= endy; y++)
            {
               uint32_t b;
               for (b = 0; b < pClip->Count [5]; b++)
               {
                  uint32_t Left = pClip->Left [b][5] * x2;
                  uint32_t Right = pClip->Right [b][5] * x2;
                  uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2) + Left;
                  uint8_t* d = GFX.ZBuffer + y * GFX.ZPitch;
                  uint8_t* e = d + Right;
                  d += Left;

                  while (d < e)
                  {
                     if (*d == 0)
                        *p = (int16_t) back;
                     d++;
                     p++;
                  }
               }
            }
         }
         else
         {
            for (y = starty; y <= endy; y++)
            {
               uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2);
               uint8_t* d = GFX.ZBuffer + y * GFX.ZPitch;
               uint8_t* e = d + 256 * x2;

               while (d < e)
               {
                  if (*d == 0)
                     *p = (int16_t) back;
                  d++;
                  p++;
               }
            }
         }
      }
   } /* force blanking */
   else
   {
      /* 16bit and transparency but currently no transparency effects in
       * operation. */

      uint32_t back = IPPU.ScreenColors [0] | (IPPU.ScreenColors [0] << 16);

      if (PPU.ForcedBlanking)
         back = black;

      if (IPPU.Clip [0].Count[5])
      {
         uint32_t y;
         for (y = starty; y <= endy; y++)
         {
            uint32_t c;
            uint32_t* p = (uint32_t*)(GFX.Screen + y * GFX.Pitch2);
            uint32_t* q = (uint32_t*)((uint16_t*) p + IPPU.RenderedScreenWidth);

            while (p < q)
               *p++ = black;

            for (c = 0; c < IPPU.Clip [0].Count [5]; c++)
            {
               if (IPPU.Clip [0].Right [c][5] > IPPU.Clip [0].Left [c][5])
               {
                  uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2);
                  uint16_t* q = p + IPPU.Clip [0].Right [c][5] * x2;
                  p += IPPU.Clip [0].Left [c][5] * x2;

                  while (p < q)
                     *p++ = (uint16_t) back;
               }
            }
         }
      }
      else
      {
         uint32_t y;
         for (y = starty; y <= endy; y++)
         {
            uint32_t* p = (uint32_t*)(GFX.Screen + y * GFX.Pitch2);
            uint32_t* q = (uint32_t*)((uint16_t*) p + IPPU.RenderedScreenWidth);
            while (p < q)
               *p++ = back;
         }
      }

      if (!PPU.ForcedBlanking)
      {
         uint32_t y;
         for (y = starty; y <= endy; y++)
            memset(GFX.ZBuffer + y * GFX.ZPitch, 0, IPPU.RenderedScreenWidth);
         GFX.DB = GFX.ZBuffer;
         RenderScreen(GFX.Screen, false, true, SUB_SCREEN_DEPTH);
      }
   }

   if (PPU.BGMode != 5 && PPU.BGMode != 6 && IPPU.DoubleWidthPixels)
   {
      /* Mixture of background modes used on screen - scale width
       * of all non-mode 5 and 6 pixels. */
      uint32_t y;
      for (y = starty; y <= endy; y++)
      {
         int32_t x;
         uint16_t* p = (uint16_t*)(GFX.Screen + y * GFX.Pitch2) + 255;
         uint16_t* q = p + 255;
         for (x = 255; x >= 0; x--, p--, q -= 2)
            q[0] = q[1] = p[0];
      }
   }

   /* Double the height of the pixels just drawn */
   FIX_INTERLACE(GFX.Screen, false, GFX.ZBuffer);
}

#ifdef TILE_ROWS
/* The backdrop on rows StartY to EndY, which all have the colour Back in it,
 * and their windows at the same place: on all of a row, or where the colour
 * window lets the main screen through. "Last" is if it comes after everything
 * else. */
static void DrawBackdropWindows(bool Last, int Kind, uint32_t StartY, uint32_t EndY, uint32_t Back)
{
   const ClipData* pClip = ROW_CLIP(StartY);
   uint32_t c = 0;

   do
   {
      uint32_t Left = (pClip->Count [5] ? pClip->Left [c][5] : 0) << GFX.HiRes;
      uint32_t Right = (pClip->Count [5] ? pClip->Right [c][5] : SNES_WIDTH) << GFX.HiRes;

      if (Last)
         DrawBackdrop16(Kind, StartY, EndY, Left, Right, Back);
      else
         FillBackdrop16(GFX.Screen, Kind, StartY, EndY, Left, Right, Back);
   } while (++c < pClip->Count [5]);
}

/* Part of a row of depths, in words of four and a multiple of 32. They are in
 * the data cache, where a call of memset() for each takes twice as long. */
static INLINE void FillDepths(uint8_t* Depths, uint32_t Value, uint32_t Count)
{
   uint32_t* d = (uint32_t*) Depths;
   const uint32_t* End = (const uint32_t*) (Depths + Count);

   do
   {
      d [0] = Value;
      d [1] = Value;
      d [2] = Value;
      d [3] = Value;
      d [4] = Value;
      d [5] = Value;
      d [6] = Value;
      d [7] = Value;
      d += 8;
   } while (d != End);
}

/* The colour of the backdrop on a row of the picture */
#define BACK_COLOUR(y) (GFX.LineBackColour [(y) >> GFX.TwoRows])

/* One band without colour math */
/* If the background of mode 7 has no window (a colour window that clips the main
 * screen counts as one), and none of the sprites here is behind it, it covers
 * all of the band: what is there already does not matter, and where it has no
 * pixels its colour 0 is that of the backdrop. */
static bool Mode7CoversBand(void)
{
   uint32_t y;

   if (PPU.BGMode != 7 || PPU.ForcedBlanking || !ON_MAIN(0) || ((Memory.FillRAM [0x2133] & 0x40) && ON_MAIN(1))
       || (GFX.r2130 & 1) || IPPU.Clip [0].Count [0])
      return false;
   if (ON_MAIN(4) && ((GFX.OBJBehind >> (GFX.StartY >> 3) | GFX.OBJBehind >> (GFX.EndY >> 3)) & 1))
      return false;
   for (y = GFX.StartY; y <= GFX.EndY; y++)
      if (GFX.Colours [(y - GFX.StartY) * GFX.ColourStep] != BACK_COLOUR(y))
         return false;
   return true;
}

/* The depths of a row before anything is drawn: that of the sub-screen is 1
 * where the fixed colour is behind what will be drawn, and 0 where nothing is. */
static void ClearDepths(uint32_t y)
{
   const uint32_t Width = SNES_WIDTH << GFX.HiRes;
   const ClipData* const pClip = ROW_CLIP(y) + 1;
   uint8_t* const SubDepth = GFX.SubZBuffer + y * GFX.ZPitch;
   uint32_t c;

   FillDepths(GFX.ZBuffer + y * GFX.ZPitch, 0, Width);
   FillDepths(SubDepth, pClip->Count [5] ? 0 : 0x01010101, Width);
   for (c = 0; c < pClip->Count [5]; c++)
      if (pClip->Right [c][5] > pClip->Left [c][5])
         memset(SubDepth + (pClip->Left [c][5] << GFX.HiRes), 1, (pClip->Right [c][5] - pClip->Left [c][5]) << GFX.HiRes);
}

/* That background is drawn first then, and the sprites over it. With Math,
 * nothing is on the sub-screen: then the colours with the fixed colour added to
 * them are worked out once, and not for each pixel. (Mode 7 does not halve the
 * result, and neither does the backdrop.) */
static void DrawMode7Band(bool Math)
{
   static uint16_t MathColours [256];
   const uint32_t* const a = GFX.OBJGroups [GFX.StartY >> 3];
   const uint32_t* const b = GFX.OBJGroups [GFX.EndY >> 3];
   const uint16_t* MathFrom = NULL;    /* what MathColours was made of */
   uint32_t MathFixed = 0;
   Mode7Line m;
   uint32_t y;

   GFX.S = GFX.Screen;
   GFX.pCurrentClip = &IPPU.Clip [0];
   GFX.Mode7Mask = 0xff;
   GFX.Mode7PriorityMask = 0;
   SetMode7(&m);

   for (y = GFX.StartY; y <= GFX.EndY; y++, m.Colours += GFX.ColourStep)
   {
      const uint32_t Fixed = Math && (GFX.r2131 & 0x21) ? GFX.FixedColours [y & GFX.FixedColourMask] : 0;

      SetMode7Line(&m, y, 0, SNES_WIDTH);
      if (Fixed && (Fixed != MathFixed || m.Colours != MathFrom))
      {
         MathFixed = Fixed;
         MathFrom = m.Colours;
         AddFixedColour16(MathColours, MathFrom, Fixed, (GFX.r2131 & 0x80) != 0);
         if (!(GFX.r2131 & 1))
         {
            uint16_t Back = MathColours [0];
            memcpy(MathColours, MathFrom, sizeof(MathColours));
            MathColours [0] = Back;
         }
         else if (!(GFX.r2131 & 0x20))
            MathColours [0] = MathFrom [0];
      }
      DrawMode7WholeLine16(&m, y, Fixed ? MathColours : NULL, ROW_CLIP(y) + 1);
   }

   if (!ON_MAIN(4) || !(a [0] | a [1] | a [2] | a [3] | b [0] | b [1] | b [2] | b [3]))
      return;
   for (y = GFX.StartY; y <= GFX.EndY; y++)
      if (Math)
         ClearDepths(y);
      else
         FillDepths(GFX.ZBuffer + y * GFX.ZPitch, 0, SNES_WIDTH);
   GFX.DB = GFX.ZBuffer;
   HideLayer(4, true);
   DrawOBJS(Math, Math ? MAIN_SCREEN_DEPTH : SUB_SCREEN_DEPTH);
   HideLayer(4, false);
}

static void DrawBand(void)
{
   const uint32_t Width = SNES_WIDTH << GFX.HiRes;
   uint32_t y;

   if (Mode7CoversBand())
   {
      DrawMode7Band(false);
      return;
   }

   if (IPPU.Clip [0].Count [5])
      FillBackdrop16(GFX.Screen, BACKDROP_FILL, GFX.StartY, GFX.EndY, 0, Width, BLACK);
   for (y = GFX.StartY; y <= GFX.EndY; y++)
   {
      DrawBackdropWindows(false, BACKDROP_FILL, y, y, PPU.ForcedBlanking ? BLACK : BACK_COLOUR(y));
      if (!PPU.ForcedBlanking)
         FillDepths(GFX.ZBuffer + y * GFX.ZPitch, 0, Width);
   }

   if (!PPU.ForcedBlanking)
   {
      GFX.DB = GFX.ZBuffer;
      RenderScreen(GFX.Screen, false, true, SUB_SCREEN_DEPTH);
   }
}

/* The kind of the backdrop with this colour, or 0 if it has been drawn before:
 * see the window below. */
static int BackdropKind(uint32_t Back)
{
   if (!SUB_OR_ADD(5))
      return BACKDROP_FILL;
   if (GFX.r2131 & 0x80)
      return (GFX.r2131 & 0x40) ? BACKDROP_SUB1_2 : BACKDROP_SUB;
   if (GFX.r2131 & 0x40)
      return BACKDROP_ADD1_2;
   if (Back != 0)
      return BACKDROP_ADD;
   return IPPU.Clip [0].Count [5] ? 0 : BACKDROP_COPY;
}

/* If colour math changes anything in this band. In many games it's switched on
 * and does nothing: the window keeps it out, or all that there is to add is
 * black, as nothing is on the sub-screen in these rows, or it's for sprites and
 * there are none. */
static bool MathInBand(void)
{
   const bool AnySub = ANYTHING_ON_SUB;
   uint32_t Main = GFX.HiRes ? 0x20 : PPU.BGMode == 7 ? 0x3f : 0x20 | (GFX.r212c & 0x1f);
   uint32_t Sub = AnySub ? GFX.r212d & 0x1f : 0;
   bool Changes;                 /* whatever the fixed colour is */
   uint32_t y, c;

   if ((Main | Sub) & 0x10)
   {
      const uint32_t* const a = GFX.OBJGroups [(GFX.StartY >> GFX.TwoRows) >> 3];
      const uint32_t* const b = GFX.OBJGroups [(GFX.EndY >> GFX.TwoRows) >> 3];
      if (!(a [0] | a [1] | a [2] | a [3] | b [0] | b [1] | b [2] | b [3]))
      {
         Main &= ~0x10;
         Sub &= ~0x10;
      }
   }
   /* what is on the sub-screen shows where a window clips the main screen */
   if (!(GFX.r2131 & Main) && !(Sub && IPPU.Clip [0].Count [5]))
      return false;

   Changes = Sub || (!AnySub && (GFX.r2131 & 0x40));
   for (y = GFX.StartY; y <= GFX.EndY; y++)
   {
      const ClipData* const pClip = ROW_CLIP(y) + 1;

      if (!Changes && !GFX.FixedColours [y & GFX.FixedColourMask])
         continue;
      if (!pClip->Count [5])
         return true;
      for (c = 0; c < pClip->Count [5]; c++)
         if (pClip->Right [c][5] > pClip->Left [c][5])
            return true;
   }
   return false;
}

/* One band with colour math. The backdrop is the last thing on the main screen
 * that gets its colour math, but most games have it so that its colours are
 * known before: then it's drawn first, and doesn't have to look for the pixels
 * where nothing else was drawn. */
static void DrawBandWithMath(void)
{
   const bool Window = IPPU.Clip [0].Count [5] != 0;
   const bool Sub = ANYTHING_ON_SUB;
   /* the main screen's layers with colour math. In mode 7, the second one goes
    * by the first one's bit. None have it in hi-res. */
   const bool Layers = !GFX.HiRes && (GFX.r2131 & (PPU.BGMode == 7 ? 0x1f : GFX.r212c & 0x1f)) != 0;
   const uint32_t Width = SNES_WIDTH << GFX.HiRes;
   uint8_t* SubScreen = GFX.SubScreen;
   bool Copy = false;            /* any lines where the sub-screen is just seen */
   bool Last = false;            /* any where the backdrop has to wait */
   uint32_t y, end;

   if (!Sub && Mode7CoversBand())
   {
      DrawMode7Band(true);
      return;
   }

   for (y = GFX.StartY; y <= GFX.EndY; y++)
      ClearDepths(y);

   if (Sub)
   {
      bool Only = !Layers;

      for (y = GFX.StartY; y <= GFX.EndY; y++)
         if (BackdropKind(BACK_COLOUR(y)) == BACKDROP_COPY)
            Copy = true;
         else
            Only = false;
      if (Copy)
      {
         /* If nothing else needs the sub-screen, it can be drawn right where
          * it will be seen */
         if (Only)
            SubScreen = GFX.Screen;
         FillBackdrop16(SubScreen, BACKDROP_COPY, GFX.StartY, GFX.EndY, 0, Width, BLACK);
      }
      GFX.DB = GFX.SubZBuffer;
      RenderScreen(SubScreen, true, true, SUB_SCREEN_DEPTH);
   }

   if (Window)
   {
      /* A window clips the main screen: what is on the sub-screen shows there,
       * or else black. Nothing is drawn on the main screen yet, so all of it
       * counts as backdrop. */
      static const uint32_t Black = BLACK * 0x10001u;
      const uint32_t* FixedColours = GFX.FixedColours;
      const uint32_t FixedColourMask = GFX.FixedColourMask;
      GFX.FixedColours = &Black;
      GFX.FixedColourMask = 0;
      if (Sub)
         DrawBackdrop16(BACKDROP_COPY, GFX.StartY, GFX.EndY, 0, Width, BLACK);
      else
         FillBackdrop16(GFX.Screen, BACKDROP_FILL, GFX.StartY, GFX.EndY, 0, Width, BLACK);
      GFX.FixedColours = FixedColours;
      GFX.FixedColourMask = FixedColourMask;
   }

   for (y = GFX.StartY; y <= GFX.EndY; y++)
   {
      int Kind = BackdropKind(BACK_COLOUR(y));

      if (Kind && (!Sub || Kind == BACKDROP_FILL))
         DrawBackdropWindows(false, Kind, y, y, BACK_COLOUR(y));
      else if (Kind == BACKDROP_COPY && SubScreen != GFX.Screen)
         CopySubScreen16(y);
      else if (Kind && Kind != BACKDROP_COPY)
         Last = true;
   }

   GFX.DB = GFX.ZBuffer;
   RenderScreen(GFX.Screen, false, false, MAIN_SCREEN_DEPTH);

   /* rows with the same backdrop colour and windows together */
   for (y = GFX.StartY; Last && y <= GFX.EndY; y = end + 1)
   {
      const uint32_t Back = BACK_COLOUR(y);
      int Kind = BackdropKind(Back);

      for (end = y; end < GFX.EndY && BACK_COLOUR(end + 1) == Back && ROW_CLIP(end + 1) == ROW_CLIP(y); end++)
         ;
      if (Kind && Kind != BACKDROP_COPY)
         DrawBackdropWindows(true, Kind, y, end, Back);
   }
}

/* Draws lines GFX.StartY to GFX.EndY of a picture that is neither hi-res nor
 * interlaced, or that is all of it in modes 5 and 6: 512 pixels wide, and with
 * two rows for each line if it's interlaced.
 *
 * Every line is drawn in several passes: clear the depths, the sub-screen's
 * layers, the main screen's layers, the backdrop. With a whole frame pending,
 * every pass walks some 100 to 300 KB of pixels and depths, and a CPU with a
 * small data cache and no second-level cache (32 KB on the MIPS 74K this was
 * written for) has to get all of it from memory again for each of them.
 *
 * Drawing a few rows at a time, all of the passes for one band before the
 * next band, keeps a band in the cache from pass to pass. And as nobody looks
 * at the depths and the sub-screen once a band is done, all bands share one
 * small buffer for them, which is then always in the cache.
 *
 * The picture is the same: lines are drawn from the state as it is now,
 * however many there are at a time, which is what a game that writes to PPU
 * registers in the middle of a frame relies on. What changes on many lines in
 * many games, RenderLine takes down for each line: scrolling, mode 7's matrix,
 * two colours and the windows. S9xKeepColours does it for the other colours. */
static void UpdateInBands(void)
{
   const uint32_t StartY = GFX.StartY;
   const uint32_t EndY = GFX.EndY;
   const uint32_t PPL = GFX.PPL;
   uint8_t* const SubScreen = GFX.SubScreen;
   uint8_t* const ZBuffer = GFX.ZBuffer;
   uint8_t* const SubZBuffer = GFX.SubZBuffer;
   const bool Math = !PPU.ForcedBlanking && ADD_OR_SUB_ON_ANYTHING && (GFX.r2130 & 0x30) != 0x30;
   uint32_t RowColours [UPDATE_SCREEN_BAND];
   uint32_t y, i, LastRow, NextColours;

   GFX.HiRes = PPU.BGMode == 5 || PPU.BGMode == 6;
   GFX.TwoRows = GFX.HiRes && IPPU.Interlace;
   GFX.PPL = GFX.RealPitch >> 1;
   GFX.FixedColours = GFX.LineFixedColour;
   GFX.FixedColourMask = ~0u;
   LastRow = (EndY << GFX.TwoRows) | GFX.TwoRows;

   for (y = StartY << GFX.TwoRows; y <= LastRow; y = GFX.EndY + 1)
   {
      /* from here on, these are rows */
      GFX.StartY = y;
      GFX.EndY = LastRow - y < UPDATE_SCREEN_BAND ? LastRow : y + UPDATE_SCREEN_BAND - 1;
      NextColours = SetLineColours(y >> GFX.TwoRows);
      if (GFX.TwoRows && NextColours <= GFX.EndY >> 1)
         GFX.EndY = (NextColours << 1) - 1;
      SetBandWindows();
      SetBandColours(NextColours);

      if (GFX.TwoRows)
      {
         for (i = y; i <= GFX.EndY; i++)
            RowColours [i % UPDATE_SCREEN_BAND] = GFX.LineFixedColour [i >> 1];
         GFX.FixedColours = RowColours;
         GFX.FixedColourMask = UPDATE_SCREEN_BAND - 1;
      }

      /* Rows keep their numbers: row y is the first one in the buffer. In
       * lo-res, the sub-screen's depths are in the unused half of the main
       * screen's. */
      GFX.SubScreen = GFX.BandBuffer - y * GFX.Pitch2;
      GFX.ZBuffer = GFX.BandBuffer + BAND_SUBSCREEN_SIZE + BAND_GAP - y * GFX.ZPitch;
      GFX.SubZBuffer = GFX.ZBuffer + (GFX.HiRes ? BAND_DEPTH_SIZE : SNES_WIDTH);
      GFX.Delta = (GFX.SubScreen - GFX.Screen) >> 1;
      GFX.DepthDelta = GFX.SubZBuffer - GFX.ZBuffer;

      if (Math && !((GFX.r2130 & 0x30) == 0x10 && IPPU.Clip [1].Count [5] == 0) && MathInBand())
         DrawBandWithMath();
      else
         DrawBand();
   }

   HiddenLayers [0] = HiddenLayers [1] = 0;
   GFX.HiRes = 0;
   GFX.TwoRows = 0;
   GFX.PPL = PPL;
   GFX.StartY = StartY;
   GFX.EndY = EndY;
   GFX.SubScreen = SubScreen;
   GFX.ZBuffer = ZBuffer;
   GFX.SubZBuffer = SubZBuffer;
   GFX.Delta = (GFX.SubScreen - GFX.Screen) >> 1;
   GFX.DepthDelta = GFX.SubZBuffer - GFX.ZBuffer;
}
#endif

/* The renderers for mosaic take the fixed colour from GFX.FixedColour, and need
 * lines that all have the same. */
static bool NeedsOneColour(void)
{
   return PPU.Mosaic > 1 && (PPU.BGMosaic [0] || PPU.BGMosaic [1] || PPU.BGMosaic [2] || PPU.BGMosaic [3]);
}

#ifdef TILE_ROWS
/* Lines that are not hi-res or interlaced in a picture that is, and mosaic in
 * hi-res, are left to UpdateWholeScreen. */
static bool CanDrawInBands(void)
{
   if (!GFX.BandBuffer)
      return false;
   if (PPU.BGMode == 5 || PPU.BGMode == 6)
      return IPPU.DoubleHeightPixels == IPPU.Interlace && !NeedsOneColour();
   return !IPPU.Interlace && !IPPU.DoubleHeightPixels && !IPPU.DoubleWidthPixels;
}
#endif

/* Draws the lines from IPPU.PreviousLine up to IPPU.CurrentLine - 1. */
void S9xUpdateScreen(void)
{
#ifdef TILE_ROWS
   bool Bands;
   Mode7Ready = false;
#endif

   GFX.S = GFX.Screen;
   GFX.r2131 = Memory.FillRAM [0x2131];
   GFX.r212c = Memory.FillRAM [0x212c];
   GFX.r212d = Memory.FillRAM [0x212d];
   GFX.r2130 = Memory.FillRAM [0x2130];
   GFX.Pseudo = Memory.FillRAM [0x2133] & 8;

   if (IPPU.OBJChanged)
      S9xSetupOBJ();

   if (PPU.RecomputeClipWindows)
   {
      ClipValid = false;
      ClipDepends = WindowsInUse();
      PPU.RecomputeClipWindows = false;
   }

   GFX.StartY = IPPU.PreviousLine;
   if ((GFX.EndY = IPPU.CurrentLine - 1) >= PPU.ScreenHeight)
      GFX.EndY = PPU.ScreenHeight - 1;

   /* XXX: Check ForceBlank? Or anything else? */
   PPU.RangeTimeOver |= OBJ_RTO_FLAGS(GFX.EndY);

   if (GFX.Pseudo)
   {
      GFX.r2131 = 0x5f;
      GFX.r212c &= (Memory.FillRAM [0x212d] | 0xf0);
      GFX.r212d |= (Memory.FillRAM [0x212c] & 0x0f);
      GFX.r2130 |= 2;
   }

   EnlargePicture();

#ifdef TILE_ROWS
   Bands = CanDrawInBands();
   if (Bands && !NeedsOneColour())
      UpdateInBands();
   else
#endif
   {
      /* lines with the same colours and windows together */
      const uint32_t EndY = GFX.EndY;
      const uint16_t Colour0 = IPPU.ScreenColors [0];
      uint32_t y, end;

      GFX.FixedColourMask = 0;
      for (y = GFX.StartY; y <= EndY; y = end + 1)
      {
         const uint32_t NextColours = SetLineColours(y);

         for (end = y; end < EndY && end + 1 < NextColours
              && GFX.LineFixedColour [end + 1] == GFX.LineFixedColour [y]
              && GFX.LineBackColour [end + 1] == GFX.LineBackColour [y]
              && (!ClipDepends || GFX.LineWindow [end + 1] == GFX.LineWindow [y]); end++)
            ;
         GFX.StartY = y;
         GFX.EndY = end;
         SetClipWindows(y);
         GFX.FixedColours = &GFX.LineFixedColour [y];
         GFX.FixedColour = GFX.LineFixedColour [y] & 0xffff;
         IPPU.ScreenColors [0] = GFX.LineBackColour [y];
#ifdef TILE_ROWS
         if (Bands)
            UpdateInBands();
         else
#endif
            UpdateWholeScreen();
      }
      IPPU.ScreenColors [0] = Colour0;
   }

   /* The lines after these have the colours as they are now (S9xUpdateKeptLines
    * goes up to the last change) */
   ColourChanges = ColoursDone = LastPalette = 0;
   IPPU.PreviousLine = IPPU.CurrentLine;
}

/* The same for the lines up to IPPU.KeptLine - 1 (see KEEP_LINES()) */
void S9xUpdateKeptLines(void)
{
   int32_t CurrentLine = IPPU.CurrentLine;

   IPPU.CurrentLine = IPPU.KeptLine;
   S9xUpdateScreen();
   IPPU.CurrentLine = CurrentLine;
}
