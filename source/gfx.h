#include "../copyright"

#ifndef _GFX_H_
#define _GFX_H_

#include "port.h"
#include "ppu.h"
#include "snes9x.h"

#include <retro_inline.h>

void S9xStartScreenRefresh(void);
void S9xStartScreenRefreshLate(void);
void S9xDrawScanLine(uint8_t Line);
void S9xEndScreenRefresh(void);
void S9xSetupOBJ(void);
void S9xUpdateScreen(void);
void RenderLine(uint8_t line);
void S9xBuildDirectColourMaps(void);

uint8_t ConvertTile(uint8_t* pCache, uint32_t TileAddr);

bool S9xInitGFX(void);
void S9xDeinitGFX(void);

/* The rows of the picture that S9xUpdateScreen draws in one go (a power of 2),
 * see UpdateInBands in gfx.c */
#ifndef UPDATE_SCREEN_BAND
#define UPDATE_SCREEN_BAND 8
#endif

/* A sprite that is on a line, and which of its lines is there */
typedef struct
{
   int8_t  Sprite;
   uint8_t Line;
} OBJOnLine;

/* A sprite as it is on the picture, with the size that $2101 gives it */
typedef struct
{
   int16_t  X;             /* its left edge, from -63 on */
   uint16_t Tile;          /* like in a tile map: the first tile, palette, flips */
   uint8_t  Y;             /* its first line. Line 0 comes after line 255. */
   uint8_t  Width;
   uint8_t  Height;
   uint8_t  Depth;
} OBJShape;

typedef struct
{
   uint8_t*    Screen_buffer;
   uint8_t*    SubScreen_buffer;
   uint8_t*    ZBuffer_buffer;
   uint8_t*    SubZBuffer_buffer;
   uint8_t*    Screen;
   uint8_t*    SubScreen;
   uint8_t*    ZBuffer;
   uint8_t*    SubZBuffer;
   uint8_t*    BandBuffer;    /* part of SubScreen_buffer, see UpdateInBands */

   /* While UpdateInBands draws: 1 if there are 512 pixels in a row of the
    * picture, and 1 if two rows make a line. Else both are 0. */
   uint32_t    HiRes;
   uint32_t    TwoRows;

   /* What the renderers of tilerow.h find the fixed colour in: the one for the
    * line that begins at ZBuffer [n * IMAGE_WIDTH] is
    * FixedColours [n & FixedColourMask]. All of these have it twice, for two
    * pixels at once. */
   const uint32_t* FixedColours;
   uint32_t    FixedColourMask;

   /* The fixed colour and the colour of the backdrop on every line. Many games
    * change them on the way down the screen, for a sky with a gradient, so
    * RenderLine takes them down as it does the scroll registers. */
   uint32_t    LineFixedColour [SNES_HEIGHT_EXTENDED + 1];
   uint16_t    LineBackColour [SNES_HEIGHT_EXTENDED + 1];
   /* And where the windows are on every line: from the lowest byte on, window
    * 1's left and right end, and window 2's */
   uint32_t    LineWindow [SNES_HEIGHT_EXTENDED + 1];
   /* What the windows leave of each row of a band, on the main screen and on
    * the sub-screen: row y's are RowClips [y % UPDATE_SCREEN_BAND] */
   const ClipData* RowClips [UPDATE_SCREEN_BAND];

   /* The colours of row StartY. The next row has its own at Colours +
    * ColourStep, and so on: that is 0 if all rows being drawn have the same.
    * The renderers begin with RowColours, those of the first row that they are
    * to draw: see SET_ROW_COLOURS. */
   uint16_t*   Colours;
   uint16_t*   RowColours;
   uint32_t    ColourStep;
   uint32_t    Pitch;

   int32_t     Delta;
#if defined(USE_OLD_COLOUR_OPS)
   /* Pre-1.60 colour operations */
   uint16_t*   X2;
   uint16_t*   ZERO_OR_X2;
#endif
   uint16_t*   ZERO;
   uint32_t    RealPitch;  /* True pitch of Screen buffer. */
   uint32_t    Pitch2;     /* Same as RealPitch except while using speed up hack for Glide. */
   uint32_t    ZPitch;     /* Pitch of ZBuffer */
   uint32_t    PPL;        /* Number of pixels on each of Screen buffer */
   uint32_t    PPLx2;
   uint32_t    PixSize;
   uint8_t*    S;
   uint8_t*    DB;
   ptrdiff_t   DepthDelta;
   uint8_t     Z1;         /* Depth for comparison */
   uint8_t     Z2;         /* Depth to save */
   uint32_t    FixedColour;
   uint32_t    StartY;
   uint32_t    EndY;
   ClipData*   pCurrentClip;
   uint32_t    Mode7Mask;
   uint32_t    Mode7PriorityMask;
   /* The sprites that are on the picture, by their numbers, and those numbers in
    * the order from front to back. That is from OBJFirst on, and after 127 comes
    * 0. OBJGroups has a bit for every one that is in a group of eight lines: from
    * the highest one of the first word on, in the same order. */
   OBJShape    OBJShapes [128];
   uint8_t     OBJVisibleTiles [128];
   uint8_t     OBJList [128];
   uint32_t    OBJCount;
   uint32_t    OBJGroups [32][4];
   uint32_t    OBJBehind;     /* those groups with sprites of the lowest priority */
   uint8_t     OBJFirst;

   /* How many lines there are from each one on which have no more sprites and
    * tiles than they can have. Those that have too many, or all if the first
    * sprite is another one on every line (OBJFirstByLine), are in OBJLines, once
    * OBJLinesReady is set. */
   bool        OBJFirstByLine;
   bool        OBJLinesReady;
   uint8_t     OBJGoodLines [SNES_HEIGHT_EXTENDED];
   struct
   {
      uint8_t   RTOFlags;  /* on all lines down to this one, from the first that has too many on */
      int16_t   Tiles;     /* below 0: that many are too many, and not drawn */
      OBJOnLine OBJ[33];   /* 32 at most, and then one with Sprite = -1 */
   } OBJLines [SNES_HEIGHT_EXTENDED];

   uint8_t     r212c;
   uint8_t     r212d;
   uint8_t     r2130;
   uint8_t     r2131;
   bool        Pseudo;
} SGFX;

/* External port interface which must be implemented or initialised for each port. */
extern SGFX GFX;

typedef struct
{
   struct
   {
      uint16_t VOffset;
      uint16_t HOffset;
   } BG [4];
} SLineData;

#define H_FLIP 0x4000
#define V_FLIP 0x8000
#define BLANK_TILE 2
#define MODE7_COPIED 3    /* in the flags for 256-colour tiles: see CopyMode7 */

typedef struct
{
   uint32_t TileSize;
   uint32_t BitShift;
   uint32_t TileShift;
   uint32_t TileAddress;
   uint32_t NameSelect;
   uint32_t SCBase;
   uint32_t StartPalette;
   uint32_t PaletteShift;
   uint32_t PaletteMask;
   uint8_t* Buffer;
   uint8_t* Buffered;
   bool     DirectColourMode;
} SBG;

typedef struct
{
   int16_t MatrixA;
   int16_t MatrixB;
   int16_t MatrixC;
   int16_t MatrixD;
   int16_t CentreX;
   int16_t CentreY;
} SLineMatrixData;

extern uint32_t even_high [4][16];
extern uint32_t even_low  [4][16];
extern uint32_t odd_high  [4][16];
extern uint32_t odd_low   [4][16];
extern SBG BG;
extern uint16_t DirectColourMaps [8][256];

extern uint8_t mul_brightness [16][32];

/* Could use BSWAP instruction on Intel port... */
#define SWAP_DWORD(dword) dword = ((((dword) & 0x000000ff) << 24) \
                                |  (((dword) & 0x0000ff00) <<  8) \
                                |  (((dword) & 0x00ff0000) >>  8) \
                                |  (((dword) & 0xff000000) >> 24))

#ifdef FAST_LSB_WORD_ACCESS
#define READ_2BYTES(s)     (*(uint16_t *) (s))
#define WRITE_2BYTES(s, d)  *(uint16_t *) (s) = (d)
#elif defined(MSB_FIRST)
#define READ_2BYTES(s)     (*(uint8_t *) (s) | (*((uint8_t *) (s) + 1) << 8))
#define WRITE_2BYTES(s, d)  *(uint8_t *) (s) = (d), *((uint8_t *) (s) + 1) = (d) >> 8
#else
#define READ_2BYTES(s)     (*(uint16_t *) (s))
#define WRITE_2BYTES(s, d)  *(uint16_t *) (s) = (d)
#endif

#define SUB_SCREEN_DEPTH 0
#define MAIN_SCREEN_DEPTH 32

static INLINE uint16_t COLOR_ADD(uint16_t C1, uint16_t C2)
{
#if defined(USE_OLD_COLOUR_OPS)
   /* Pre-1.60 colour operations */
   if (C1 == 0)
      return C2;
   else if (C2 == 0)
      return C1;
   else
      return GFX.X2[(((C1 & RGB_REMOVE_LOW_BITS_MASK) + (C2 & RGB_REMOVE_LOW_BITS_MASK)) >> 1) + (C1 & C2 & RGB_LOW_BITS_MASK)] | ((C1 ^ C2) & RGB_LOW_BITS_MASK);
#else
	const int RED_MASK   = 0x1F << RED_SHIFT_BITS;
	const int GREEN_MASK = 0x1F << GREEN_SHIFT_BITS;
	const int BLUE_MASK  = 0x1F;

	int rb          = (C1 & (RED_MASK | BLUE_MASK)) + (C2 & (RED_MASK | BLUE_MASK));
	int rbcarry     = rb & ((0x20 << RED_SHIFT_BITS) | (0x20 << 0));
	int g           = (C1 & (GREEN_MASK)) + (C2 & (GREEN_MASK));
	int rgbsaturate = (((g & (0x20 << GREEN_SHIFT_BITS)) | rbcarry) >> 5) * 0x1f;
	uint16_t retval = (rb & (RED_MASK | BLUE_MASK)) | (g & GREEN_MASK) | rgbsaturate;

	return retval;
#endif
}

#define COLOR_ADD1_2(C1, C2) \
(((((C1) & RGB_REMOVE_LOW_BITS_MASK) + \
          ((C2) & RGB_REMOVE_LOW_BITS_MASK)) >> 1) + \
         (((C1) & (C2) & RGB_LOW_BITS_MASK) | ALPHA_BITS_MASK))

#if defined(USE_OLD_COLOUR_OPS)
/* Pre-1.60 colour operations */
#define COLOR_SUB(C1, C2) \
(GFX.ZERO_OR_X2 [(((C1) | RGB_HI_BITS_MASKx2) - \
                  ((C2) & RGB_REMOVE_LOW_BITS_MASK)) >> 1] + \
                  ((C1) & RGB_LOW_BITS_MASK) - \
                  ((C2) & RGB_LOW_BITS_MASK))
#else
static INLINE uint16_t COLOR_SUB(uint16_t C1, uint16_t C2)
{
	int rb1         = (C1 & (THIRD_COLOR_MASK | FIRST_COLOR_MASK)) | ((0x20 << 0) | (0x20 << RED_SHIFT_BITS));
	int rb2         = C2 & (THIRD_COLOR_MASK | FIRST_COLOR_MASK);
	int rb          = rb1 - rb2;
	int rbcarry     = rb & ((0x20 << RED_SHIFT_BITS) | (0x20 << 0));
	int g           = ((C1 & (SECOND_COLOR_MASK)) | (0x20 << GREEN_SHIFT_BITS)) - (C2 & (SECOND_COLOR_MASK));
	int rgbsaturate = (((g & (0x20 << GREEN_SHIFT_BITS)) | rbcarry) >> 5) * 0x1f;
	uint16_t retval = ((rb & (THIRD_COLOR_MASK | FIRST_COLOR_MASK)) | (g & SECOND_COLOR_MASK)) & rgbsaturate;

	return retval;
}
#endif

#define COLOR_SUB1_2(C1, C2) \
GFX.ZERO [(((C1) | RGB_HI_BITS_MASKx2) - \
           ((C2) & RGB_REMOVE_LOW_BITS_MASK)) >> 1]

typedef void (*NormalTileRenderer)(uint32_t Tile, int32_t Offset, uint32_t StartLine, uint32_t LineCount);
typedef void (*ClippedTileRenderer)(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Width, uint32_t StartLine, uint32_t LineCount);
typedef void (*LargePixelRenderer)(uint32_t Tile, int32_t Offset, uint32_t StartPixel, uint32_t Pixels, uint32_t StartLine, uint32_t LineCount);

/* Tiles side by side, from tile map entries that follow each other. Mask has a
 * byte for each of the 8 pixels of a tile's lines: 0xff to draw it, else 0. */
typedef struct
{
   const uint16_t* Tiles;
   uint32_t        Count;
   uint32_t        Mask [2];
} TileSpan;

/* A tile of a sprite, on some lines of the picture */
typedef struct
{
   const uint8_t*  Lines;        /* the first one to draw, in the tile cache */
   const uint16_t* Colours;      /* its palette, for the first line */
   int32_t         Offset;       /* where it goes in the picture, in pixels */
   uint32_t        Bits;         /* how many lines, H_FLIP and V_FLIP, from bit
                                  * 16 on its depth, and OBJ_TILE_CLIP */
} OBJTile;

/* Only the pixels from Start up to Stop - 1 of the 8 are drawn */
#define OBJ_TILE_CLIP(Start, Stop) ((uint32_t) (Start) << 28 | (uint32_t) (Stop) << 24)

/* So many can be drawn together. There has to be room for two more after them. */
#define OBJ_TILES_LIST 96

typedef void (*OBJTileRenderer)(OBJTile* Tiles, OBJTile* End);
typedef void (*TileRowRenderer)(const TileSpan* Spans, uint32_t SpanCount, int32_t Offset, uint32_t StartLine, uint32_t LineCount, const uint8_t* Depths);

/* The faster tile renderers (tilerow.h) are for little-endian CPUs and RGB565.
 * Define NO_TILE_ROWS to do without them. */
#if !defined(MSB_FIRST) && !defined(USE_OLD_COLOUR_OPS) && !defined(NO_TILE_ROWS) && GREEN_SHIFT_BITS == 6
#define TILE_ROWS
#endif

/* How the backdrop is drawn: with its colour alone, or with what is behind it
 * on the sub-screen: added, subtracted, the same halved ("1_2"), or in its
 * place (COPY: adding to black). */
enum Backdrop
{
   BACKDROP_ADD = 1,
   BACKDROP_ADD1_2,
   BACKDROP_SUB,
   BACKDROP_SUB1_2,
   BACKDROP_COPY = 16,
   BACKDROP_FILL
};

/* StartY to EndY and Row are rows of the picture, Left and Right pixels in it */
void FillBackdrop16(uint8_t* Screen, int Kind, uint32_t StartY, uint32_t EndY, uint32_t Left, uint32_t Right, uint32_t Back);
void DrawBackdrop16(int Kind, uint32_t StartY, uint32_t EndY, uint32_t Left, uint32_t Right, uint32_t Back);
void CopySubScreen16(uint32_t Row);

/* A line of the mode 7 background, see DrawMode7Line in tilerow.h */
typedef struct
{
   uint32_t X, Y;                /* where its first pixel is in the map */
   uint32_t DX, DY;              /* from one pixel to the next */
   const uint16_t* Colours;
   uint32_t PriorityMask;        /* 0x80 for the second background, or 0 */
   uint8_t  Depths [2];
   uint8_t  Repeat;              /* outside of the map is: 0 = the map again,
                                  * 2 = nothing, 3 = tile 0, with these: */
   uint8_t  OutsideLine;         /* the line of that tile */
   int32_t  OutsideX;            /* and the column for the first pixel */
   int32_t  OutsideStep;         /* 1, or -1 if flipped */
} Mode7Line;

/* Math is one of BACKDROP_ADD to BACKDROP_SUB1_2, or 0 for none. */
void DrawMode7Line16(int Math, const Mode7Line* l, uint32_t Line, uint32_t Left, uint32_t Right);
void DrawMode7WholeLine16(const Mode7Line* l, uint32_t Line, const uint16_t* MathColours, const ClipData* pClip);
void AddFixedColour16(uint16_t* To, const uint16_t* From, uint32_t Fixed, bool Subtract);
void CopyMode7(void);

/* The memory for a band in GFX.BandBuffer: the sub-screen, the depths of the
 * main screen, and those of the sub-screen. There is a gap in front of the
 * depths, and one after them, which stay 0. */
#define BAND_SUBSCREEN_SIZE (UPDATE_SCREEN_BAND * IMAGE_WIDTH * 2)
#define BAND_DEPTH_SIZE     (UPDATE_SCREEN_BAND * IMAGE_WIDTH)
#define BAND_GAP            32
#define BAND_BUFFER_SIZE    (BAND_SUBSCREEN_SIZE + BAND_GAP + 2 * BAND_DEPTH_SIZE + BAND_GAP)
#endif
