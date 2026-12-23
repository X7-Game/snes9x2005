#include "../copyright"

#ifndef _CPULOOP_H_
#define _CPULOOP_H_

/*
 * The main CPU and the SA-1 in one function each: see cpuloop.c and sa1loop.c.
 * They need GCC's labels as values. NO_CPU_LOOP builds the old loops only.
 */
#if defined(__GNUC__) && defined(LAGFIX) && !defined(USE_BLARGG_APU) && !defined(NO_CPU_LOOP)
#define CPU_LOOP

void S9xCPULoop(void);

/* To be called when entries of Memory.Map, WriteMap, MemorySpeed or
 * BlockIsRAM have changed */
void S9xCPUMapChanged(uint32_t first, uint32_t count);

/* The same for the SA-1's window to the BW-RAM: MAP_BWRAM in SA1.Map, and
 * SA1.BWRAM. (The rest of SA1.Map only changes with Memory.Map.) */
void S9xSA1WindowChanged(void);

/* To be called before anything but the SA-1 itself changes its registers or
 * the memory that both CPUs can see: the SA-1 may be asleep in a wait loop */
struct SIdle;
extern const struct SIdle* S9xSA1Asleep; /* the loop, or NULL */
void S9xSA1WakeUp(void);
static INLINE void S9xSA1Wake(void)
{
   if (S9xSA1Asleep)
      S9xSA1WakeUp();
}

/* dma.c: will HDMA read memory on this line that the SA-1 can write to, or
 * write to the SA-1's registers? */
bool S9xHDMAShares(void);

/* While the loops find out what a wait loop does, the memory functions have
 * to tell them about each byte: "value" is -1 for a read */
extern bool S9xCPULoopRecording;
extern bool S9xSA1LoopRecording;
void S9xCPULoopAccess(uint32_t address, int32_t value);
void S9xSA1LoopAccess(uint32_t address, int32_t value);
#define CPU_LOOP_ACCESS(address, value) \
   if (S9xCPULoopRecording) \
      S9xCPULoopAccess(address, value)
#define SA1_LOOP_ACCESS(address, value) \
   if (S9xSA1LoopRecording) \
      S9xSA1LoopAccess(address, value)
#else
#define S9xCPUMapChanged(first, count) ((void) 0)
#define S9xSA1WindowChanged() ((void) 0)
#define S9xSA1Wake() ((void) 0)
#define CPU_LOOP_ACCESS(address, value) ((void) 0)
#define SA1_LOOP_ACCESS(address, value) ((void) 0)
#endif

#endif
