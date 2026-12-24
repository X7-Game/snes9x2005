#include "../copyright"

#ifndef _PORT_H_
#define _PORT_H_

#include <limits.h>
#include <string.h>
#include <sys/types.h>
#include <retro_inline.h>

#ifdef PSP
#define PIXEL_FORMAT BGR555
#else
#define PIXEL_FORMAT RGB565
#endif
/* The above is used to disable the 16-bit graphics mode checks sprinkled
 * throughout the code, if the pixel format is always 16-bit. */

#include "pixform.h"

#ifndef _WIN32

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

#ifndef _MAX_DIR
#define _MAX_DIR   PATH_MAX
#endif

#ifndef _MAX_DRIVE
#define _MAX_DRIVE 1
#endif

#ifndef _MAX_FNAME
#define _MAX_FNAME PATH_MAX
#endif

#ifndef _MAX_EXT
#define _MAX_EXT   PATH_MAX
#endif

#ifndef _MAX_PATH
#define _MAX_PATH  PATH_MAX
#endif
#else /* _WIN32 */
#define strcasecmp  stricmp
#define strncasecmp strnicmp
#endif

#define SLASH_STR "/"
#define SLASH_CHAR '/'

#if defined(__i386__)  || defined(__i486__) || defined(__i586__) || defined(_XBOX1) || defined(__alpha__)
#define FAST_LSB_WORD_ACCESS
#elif defined(__MIPSEL__)
/* On little-endian MIPS, a 16-bit word can be read directly from an address
 * only if it's aligned. */
#define FAST_ALIGNED_LSB_WORD_ACCESS
#endif

#include <libretro.h>

#define ABS(X)   ((X) <  0  ? -(X) : (X))
#define MIN(A,B) ((A) < (B) ?  (A) : (B))
#define MAX(A,B) ((A) > (B) ?  (A) : (B))

/* Integer square root by Halleck's method, with Legalize's speedup */
static INLINE int32_t _isqrt(int32_t val)
{
   int32_t squaredbit, remainder, root;

   if (val < 1)
      return 0;

   squaredbit  = 1 << 30;
   remainder = val;
   root = 0;

   while (squaredbit > 0)
   {
      if (remainder >= (squaredbit | root))
      {
         remainder -= (squaredbit | root);
         root >>= 1;
         root |= squaredbit;
      }
      else
         root >>= 1;
      squaredbit >>= 2;
   }

   return root;
}
/* A loop that sets or copies a few bytes, with this in it, doesn't become a
 * call of memset() or memcpy(), which only pay for more than that. */
#ifdef __GNUC__
#define STAY_A_LOOP() __asm__ volatile("")
#else
#define STAY_A_LOOP() ((void) 0)
#endif

/* For the rare part of a function that is called often */
#ifdef __GNUC__
#define NO_INLINE __attribute__((noinline))
#else
#define NO_INLINE
#endif

/* PREFETCH(p): what is at p will be read soon */
#ifdef __GNUC__
#define PREFETCH(p) __builtin_prefetch(p, 0, 1)
#else
#define PREFETCH(p) ((void) 0)
#endif

/* Where a variable is in memory.
 *
 * The R36SX's CPU knows where 32 pieces of memory are, 32 KB each. For any other
 * it has to look into a table first, and that takes as long as two cache misses.
 * A frame needs the code, the game's memory, the picture and the stack, so there
 * aren't many pieces left for the emulator's own variables.
 *
 * HOT and HOT_TABLE are for what is used all through a frame, without and with a
 * value to begin with: the linker puts these two sections behind the addresses
 * that all code needs (.got), and behind each other. OWN_PIECE is for a large
 * table, so that it doesn't begin at the end of one piece. */
#ifdef __GNUC__
#define PIECE_OF_MEMORY 32768
#define OWN_PIECE __attribute__((aligned(PIECE_OF_MEMORY)))
#else
#define OWN_PIECE
#endif
#if defined(__GNUC__) && defined(__ELF__) && defined(__mips__)
#define HOT __attribute__((section(".sbss.hot")))
#define HOT_TABLE __attribute__((section(".sdata.hot")))
#else
#define HOT
#define HOT_TABLE
#endif

/* NEW_LINE(p): the 32 bytes at p, which begin on a line of the data cache, are
 * all about to be written, so there is no need to read them from memory first.
 * Filling a picture takes a third of the time then. The line has anything in
 * it afterwards. As this would wipe out more than 32 bytes on a CPU with longer
 * lines, it is only for the one that it was tried on. TEST_NEW_LINES is for the
 * tests, on any CPU: it puts rubbish there. */
#if defined(TEST_NEW_LINES)
#define NEW_LINE(p) memset((void*) (p), 0x5a, 32)
#elif defined(_MIPS_TUNE_74KC) || defined(_MIPS_TUNE_74KF) || defined(_MIPS_TUNE_74KF2_1) || defined(_MIPS_TUNE_74KF1_1) || defined(_MIPS_TUNE_74KF3_2)
#define NEW_LINE(p) __asm__ volatile("pref 30, 0(%0)" : : "r" (p) : "memory")
#else
#define NEW_LINE(p) ((void) 0)
#endif

#endif
