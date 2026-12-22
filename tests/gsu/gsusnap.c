/* Copies the GSU's internal state into a GsuSnap. Built twice: against the
 * emulator's own fxinst.h (gsusnap_new) and against the reference's
 * (gsusnap_ref). */
#include <string.h>

#include "fxemu.h"
#include "fxinst.h"
#include "gsusnap.h"

static int64_t offset_of(const uint8_t* p, const uint8_t* block)
{
   return p ? (int64_t) (p - block) : GSUSNAP_NO_POINTER;
}

void SNAP_NAME(const void* gsu, const uint8_t* block, GsuSnap* o)
{
   const FxRegs_s* g = (const FxRegs_s*) gsu;
   int i;

   memset(o, 0, sizeof(*o));
   for (i = 0; i < 16; i++)
      o->reg[i] = g->avReg[i];
   o->color        = g->vColorReg;
   o->plot_option  = g->vPlotOptionReg;
   o->status       = g->vStatusReg;
   o->prg_bank     = g->vPrgBankReg;
   o->rom_bank     = g->vRomBankReg;
   o->ram_bank     = g->vRamBankReg;
   o->cache_base   = g->vCacheBaseReg;
   o->last_ram     = g->vLastRamAdr;
   o->dreg         = (int32_t) (g->pvDreg - g->avReg);
   o->sreg         = (int32_t) (g->pvSreg - g->avReg);
   o->rom_buffer   = g->vRomBuffer;
   o->pipe         = g->vPipe;
   o->sign         = g->vSign;
   o->zero         = g->vZero;
   o->carry        = g->vCarry;
   o->overflow     = g->vOverflow;
   o->cache_active = g->bCacheActive;
   o->mode         = g->vMode;
   o->prev_mode    = g->vPrevMode;
   o->height       = g->vScreenHeight;
   o->real_height  = g->vScreenRealHeight;
   o->prev_height  = g->vPrevScreenHeight;
   o->screen_size  = g->vScreenSize;
   o->scbr_dirty   = g->vSCBRDirty;
   o->counter      = g->vCounter;
   o->inst_count   = g->vInstCount;
   o->screen_base  = offset_of(g->pvScreenBase, block);
   o->ram_bank_ptr = offset_of(g->pvRamBank, block);
   o->rom_bank_ptr = offset_of(g->pvRomBank, block);
   o->prg_bank_ptr = offset_of(g->pvPrgBank, block);
   for (i = 0; i < 32; i++)
   {
      o->screen[i] = offset_of(g->apvScreen[i], block);
      o->x[i] = g->x[i];
   }
}
