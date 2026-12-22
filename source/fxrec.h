#include "../copyright"

#ifndef _FXREC_H_
#define _FXREC_H_ 1

#include <stdint.h>

/* The GSU recompiler makes code for little-endian MIPS32 release 2 to 5
 * under Linux (o32). Everywhere else, and with FX_NO_RECOMPILER, the
 * interpreter in fxinst.c runs everything. */
#if defined(__mips__) && defined(__linux__) && defined(_MIPSEL) && defined(_ABIO32) \
   && _MIPS_SIM == _ABIO32 && __mips_isa_rev >= 2 && __mips_isa_rev < 6 && !defined(__mips16) \
   && !defined(FX_NO_RECOMPILER)
#define FX_RECOMPILER 1
#endif

#ifdef FX_RECOMPILER
/* Compiled code does not count instructions, so it only runs programs that
 * go on until they stop. Test builds (FX_REC_COUNT) make it count, to be
 * able to compare it with the interpreter anywhere in a program. */
#ifdef FX_REC_COUNT
#define FX_REC_CAN_RUN(n) 1
#else
#define FX_REC_CAN_RUN(n) ((n) == ~(uint32_t) 0)
#endif

/* False if there is no memory for the code: the interpreter has to do it */
int fx_recompiler_ready(void);
/* fx_run with compiled code. The ROM buffer has to be filled. */
uint32_t fx_run_recompiled(uint32_t nInstructions);
/* Forget all compiled code: the ROM has changed */
void fx_recompiler_flush(void);
#else
#define fx_recompiler_flush() ((void) 0)
#endif

#endif
