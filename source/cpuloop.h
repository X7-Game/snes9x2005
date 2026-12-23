#include "../copyright"

#ifndef _CPULOOP_H_
#define _CPULOOP_H_

/*
 * The main CPU in one function: see cpuloop.c.
 * It needs GCC's labels as values. NO_CPU_LOOP builds the old loops only.
 */
#if defined(__GNUC__) && defined(LAGFIX) && !defined(USE_BLARGG_APU) && !defined(NO_CPU_LOOP)
#define CPU_LOOP

void S9xCPULoop(void);

/* To be called when entries of Memory.Map, WriteMap, MemorySpeed or
 * BlockIsRAM have changed */
void S9xCPUMapChanged(uint32_t first, uint32_t count);
#else
#define S9xCPUMapChanged(first, count) ((void) 0)
#endif

#endif
