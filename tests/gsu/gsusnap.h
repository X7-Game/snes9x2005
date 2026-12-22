/* What gsutest compares of the GSU's internal state after every run. */
#ifndef GSUSNAP_H
#define GSUSNAP_H

#include <stdint.h>

#define GSUSNAP_NO_POINTER INT64_MIN

typedef struct
{
   uint32_t reg[16];
   uint32_t color, plot_option, status;
   uint32_t prg_bank, rom_bank, ram_bank, cache_base, last_ram;
   int32_t  dreg, sreg;          /* register numbers */
   uint32_t rom_buffer, pipe;
   uint32_t sign, zero, carry;
   int32_t  overflow;
   uint32_t cache_active;
   uint32_t mode, prev_mode;
   uint32_t height, real_height, prev_height, screen_size, scbr_dirty;
   uint32_t counter, inst_count;
   /* pointers, as offsets from the start of the test's memory block */
   int64_t  screen_base, ram_bank_ptr, rom_bank_ptr, prg_bank_ptr;
   int64_t  screen[32];
   int32_t  x[32];
} GsuSnap;

/* One of these per build of the emulation: the two builds may lay the
 * GSU structure out differently. */
void gsusnap_new(const void* gsu, const uint8_t* block, GsuSnap* out);
void gsusnap_ref(const void* gsu, const uint8_t* block, GsuSnap* out);

#endif
