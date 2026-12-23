/* access.h: what a case of aputest starts with */
#ifndef AT_ACCESS_H
#define AT_ACCESS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
   uint32_t pc;
   uint8_t  a, x, y, s, p;
   bool     direct_page;  /* normally the same as the flag in P */
   int32_t  wait1, wait2; /* addresses, or -1 */
   uint32_t wait_counter;
   bool     executing;
   bool     show_rom;
   uint8_t  timers;       /* the ones that are on */
   bool     shutdown;     /* Settings.Shutdown */
   int32_t  one_cycle;    /* of the APU, in the main CPU's */
   int32_t  cycles;       /* the clock */
} AState;

#endif
