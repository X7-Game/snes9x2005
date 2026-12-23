#include "../copyright"

#include "snes9x.h"
#include "memmap.h"
#include "ppu.h"
#include "cpuexec.h"
#include "dma.h"
#include "apu.h"
#include "sa1.h"
#include "sdd1emu.h"
#include "spc7110.h"
#include "spc7110dec.h"
#include "cpuidle.h"

static uint8_t sdd1_decode_buffer[0x10000];

extern int32_t HDMA_ModeByteCounts [8];
extern uint8_t* HDMAMemPointers [8];
extern uint8_t* HDMABasePointers [8];

/*
 * Most of what games copy goes to the video memory, the sprites, the palette or
 * the RAM, from the lowest address up. These do that in larger pieces than a
 * byte at a time, with the same result. They return how many bytes they have
 * done: S9xDoDMA() does the others in its own way.
 */
#ifdef __GNUC__
typedef struct { uint32_t v; } __attribute__((packed, may_alias)) any_word;
#define SAME_4(a, b) (((const any_word*) (a))->v == ((const any_word*) (b))->v)
#else
#define SAME_4(a, b) (!memcmp(a, b, 4))
#endif

static INLINE void clear_bytes(uint8_t* p, uint32_t n)
{
   if (n > 32)
      memset(p, 0, n);
   else
   {
      do
      {
         *p++ = 0;
         STAY_A_LOOP();
      } while (--n);
   }
}

/* Tiles with new data have to be converted again */
static void forget_tiles(uint32_t address, uint32_t bytes)
{
   const uint32_t last = address + bytes - 1;

   clear_bytes(&IPPU.TileCached [TILE_2BIT][address >> 4], (last >> 4) - (address >> 4) + 1);
   clear_bytes(&IPPU.TileCached [TILE_4BIT][address >> 5], (last >> 5) - (address >> 5) + 1);
   clear_bytes(&IPPU.TileCached [TILE_8BIT][address >> 6], (last >> 6) - (address >> 6) + 1);
}

/* $2118 and $2119 by turns */
static uint32_t copy_to_vram(const uint8_t* from, uint32_t count)
{
   uint8_t* const vram = Memory.VRAM;
   const uint32_t increment = PPU.VMA.Increment;
   uint32_t to = PPU.VMA.Address;
   uint32_t left = count & ~1u;

   if (!PPU.VMA.High || PPU.VMA.FullGraphicCount || !left)
      return 0;
   IPPU.FirstVRAMRead = true;
   if (increment == 1)
   {
      do
      {
         const uint32_t address = (to << 1) & 0xffff;
         const uint32_t n = left < 0x10000 - address ? left : 0x10000 - address;

         memcpy(vram + address, from, n);
         forget_tiles(address, n);
         from += n;
         to += n >> 1;
         left -= n;
      } while (left);
   }
   else
   {
      uint8_t* const tiles2 = IPPU.TileCached [TILE_2BIT];
      uint8_t* const tiles4 = IPPU.TileCached [TILE_4BIT];
      uint8_t* const tiles8 = IPPU.TileCached [TILE_8BIT];

      do
      {
         const uint32_t address = (to << 1) & 0xffff;

         vram [address] = from [0];
         vram [address + 1] = from [1];
         tiles2 [address >> 4] = 0;
         tiles4 [address >> 5] = 0;
         tiles8 [address >> 6] = 0;
         from += 2;
         to += increment;
         left -= 2;
      } while (left);
   }
   PPU.VMA.Address = (uint16_t) to;
   return count & ~1u;
}

/* $2104, if it is all 544 bytes from the first one on: that is what games do
 * on every frame. Few sprites are different from the last time. */
static uint32_t copy_to_oam(const uint8_t* from, uint32_t count)
{
   bool changed = false;
   uint32_t i;

   if (count != 512 + 32 || PPU.OAMAddr || (PPU.OAMFlip & 1))
      return 0;
   if (PPU.OAMPriorityRotation)
   {
      /* The first sprite changes on the way: see that no line needs it */
      if (IPPU.PreviousLine != IPPU.CurrentLine)
         return 0;
   }

   for (i = 0; i < 128; i++)
   {
      const uint8_t* const now = from + i * 4;
      uint8_t* const before = PPU.OAMData + i * 4;
      SOBJ* obj;

      if (SAME_4(now, before))
         continue;
      if (!changed)
      {
         FLUSH_REDRAW();
         changed = true;
      }
      obj = &PPU.OBJ [i];
      if (now [0] != before [0] || now [1] != before [1])
      {
         obj->HPos = (obj->HPos & 0xFF00) | now [0];
         obj->VPos = now [1];
      }
      if (now [2] != before [2] || now [3] != before [3])
      {
         obj->Name = now [2] | (now [3] & 1) << 8;
         obj->Palette = (now [3] >> 1) & 7;
         obj->Priority = (now [3] >> 4) & 3;
         obj->HFlip = (now [3] >> 6) & 1;
         obj->VFlip = (now [3] >> 7) & 1;
      }
      memcpy(before, now, 4);
   }
   for (i = 512; i < 512 + 32; i++)
   {
      const uint8_t byte = from [i];
      SOBJ* obj;

      if (!(i & 3) && SAME_4(from + i, PPU.OAMData + i))
      {
         i += 3;
         continue;
      }
      if (byte == PPU.OAMData [i])
         continue;
      if (!changed)
      {
         FLUSH_REDRAW();
         changed = true;
      }
      PPU.OAMData [i] = byte;
      /* X position high bit, and sprite size (x4) */
      obj = &PPU.OBJ [(i & 0x1f) * 4];
      obj->HPos = (obj->HPos & 0xFF) | SignExtend [(byte >> 0) & 1];
      obj++->Size = byte & 2;
      obj->HPos = (obj->HPos & 0xFF) | SignExtend [(byte >> 2) & 1];
      obj++->Size = byte & 8;
      obj->HPos = (obj->HPos & 0xFF) | SignExtend [(byte >> 4) & 1];
      obj++->Size = byte & 32;
      obj->HPos = (obj->HPos & 0xFF) | SignExtend [(byte >> 6) & 1];
      obj->Size = byte & 128;
   }

   PPU.OAMWriteRegister = from [510] | from [511] << 8;
   PPU.OAMAddr = 0x110;
   if (PPU.OAMPriorityRotation)
   {
      PPU.FirstSprite = 8;
      changed = true;
   }
   if (changed)
      IPPU.OBJChanged = true;
   Memory.FillRAM [0x2104] = from [543];
   return count;
}

/* $2122, whole colours */
static uint32_t copy_to_palette(const uint8_t* from, uint32_t count)
{
   uint32_t i;

   if (PPU.CGFLIP)
      return 0;
   for (i = 0; i + 1 < count; i += 2)
   {
      const uint32_t colour = from [i] | (from [i + 1] & 0x7f) << 8;

      if (PPU.CGDATA [PPU.CGADD] != colour)
      {
         PPU.CGDATA [PPU.CGADD] = colour;
         CHANGE_COLOUR();
      }
      PPU.CGADD++;
   }
   return i;
}

/* $2180 */
static uint32_t copy_to_ram(const uint8_t* from, uint32_t count)
{
   uint8_t* const to = Memory.RAM + PPU.WRAM;

   if (PPU.WRAM + count > 0x20000 || (from < to + count && to < from + count))
      return 0;
   memcpy(to, from, count);
   PPU.WRAM = (PPU.WRAM + count) & 0x1FFFF;
   Memory.FillRAM [0x2180] = from [count - 1];
   return count;
}

static uint32_t copy_at_once(uint32_t mode, uint32_t reg, const uint8_t* base, uint32_t p, uint32_t count)
{
   /* The source starts again at the end of its bank. And what the registers
    * were set to could itself be the source. */
   if (p + count > 0x10000 || base == Memory.FillRAM)
      return 0;
   if (reg == 0x18)
      return (mode & 3) == 1 ? copy_to_vram(base + p, count) : 0;
   if (mode & 1 || mode == 4)
      return 0;
   if (reg == 0x04)
      return copy_to_oam(base + p, count);
   if (reg == 0x22)
      return copy_to_palette(base + p, count);
   if (reg == 0x80)
      return copy_to_ram(base + p, count);
   return 0;
}

/**********************************************************************************************/
/* S9xDoDMA()                                                                                 */
/* This function preforms the general dma transfer                                            */
/**********************************************************************************************/
void S9xDoDMA(uint8_t Channel)
{
   uint8_t Work;
   int32_t count;
   int32_t inc;
   SDMA* d;
   bool in_sa1_dma = false;
   uint8_t* in_sdd1_dma = NULL;
   uint8_t* spc7110_dma = NULL;
   bool s7_wrap = false;

   if (Channel > 7 || CPU.InDMA)
      return;

   CPU.InDMA = true;
   d = &DMA[Channel];
   count = d->TransferBytes;

   /* Prepare for custom chip DMA */
   if (count == 0)
      count = 0x10000;

   inc = d->AAddressFixed ? 0 : (!d->AAddressDecrement ? 1 : -1);

   if ((d->ABank == 0x7E || d->ABank == 0x7F) && d->BAddress == 0x80 && !d->TransferDirection)
   {
      d->AAddress += d->TransferBytes;
      /* Does an invalid DMA actually take time?
       * I'd say yes, since 'invalid' is probably just the WRAM chip
       * not being able to read and write itself at the same time */
      CPU.Cycles += (d->TransferBytes + 1) * SLOW_ONE_CYCLE;
      goto update_address;
   }
   switch (d->BAddress)
   {
      case 0x04:
         FLUSH_KEPT_LINES();
         break;
      case 0x18:
      case 0x19:
         if (IPPU.RenderThisFrame)
            FLUSH_REDRAW();
         break;
   }
   if (Settings.SDD1)
   {
      if (d->AAddressFixed && Memory.FillRAM [0x4801] > 0)
      {
         uint8_t* in_ptr;
         /* XXX: Should probably verify that we're DMAing from ROM?
          * And somewhere we should make sure we're not running across a mapping boundary too. */
         inc = !d->AAddressDecrement ? 1 : -1;

         in_ptr = GetBasePointer(((d->ABank << 16) | d->AAddress));
         if (in_ptr)
         {
            in_ptr += d->AAddress;
            SDD1_decompress(sdd1_decode_buffer, in_ptr, d->TransferBytes);
         }
         in_sdd1_dma = sdd1_decode_buffer;
      }

      Memory.FillRAM [0x4801] = 0;
   }
   if (Settings.SPC7110 && (d->AAddress == 0x4800 || d->ABank == 0x50))
   {
      int32_t c, icount;
      spc7110_dma = &s7r.bank50[0];

      for(c = 0; c < count; c++)
         s7r.bank50[c] = spc7110dec_read();

      icount       = (s7r.reg4809 | (s7r.reg480A << 8)) - count;
      s7r.reg4809  = 0x00ff & icount;
      s7r.reg480A  = (0xff00 & icount) >> 8;
      inc          = 1;
      d->AAddress -= count;
   }
   if (d->BAddress == 0x18 && SA1.in_char_dma && (d->ABank & 0xf0) == 0x40)
   {
      /* Perform packed bitmap to PPU character format conversion on the
       * data before transmitting it to V-RAM via-DMA. */
      int32_t i;
      int32_t num_chars = 1 << ((Memory.FillRAM [0x2231] >> 2) & 7);
      int32_t depth = (Memory.FillRAM [0x2231] & 3) == 0 ? 8 : (Memory.FillRAM [0x2231] & 3) == 1 ? 4 : 2;
      int32_t bytes_per_char = 8 * depth;
      int32_t bytes_per_line = depth * num_chars;
      int32_t char_line_bytes = bytes_per_char * num_chars;
      uint32_t addr = (d->AAddress / char_line_bytes) * char_line_bytes;
      uint8_t* base = GetBasePointer((d->ABank << 16) + addr) + addr;
      uint8_t* buffer = &Memory.ROM [MAX_ROM_SIZE - 0x10000];
      uint8_t* p = buffer;
      uint32_t inc = char_line_bytes - (d->AAddress % char_line_bytes);
      uint32_t char_count = inc / bytes_per_char;
      in_sa1_dma = true;

      switch (depth)
      {
         case 2:
            for (i = 0 ; i < count ; i += inc, base += char_line_bytes, inc = char_line_bytes, char_count = num_chars)
            {
               uint32_t j;
               uint8_t* line = base + (num_chars - char_count) * 2;
               for (j = 0 ; j < char_count && p - buffer < count ; j++, line += 2)
               {
                  int32_t b, l;
                  uint8_t* q = line;
                  for (l = 0; l < 8; l++, q += bytes_per_line)
                  {
                     for (b = 0; b < 2; b++)
                     {
                        uint8_t r = *(q + b);
                        p[0] = (p[0] << 1) | ((r >> 0) & 1);
                        p[1] = (p[1] << 1) | ((r >> 1) & 1);
                        p[0] = (p[0] << 1) | ((r >> 2) & 1);
                        p[1] = (p[1] << 1) | ((r >> 3) & 1);
                        p[0] = (p[0] << 1) | ((r >> 4) & 1);
                        p[1] = (p[1] << 1) | ((r >> 5) & 1);
                        p[0] = (p[0] << 1) | ((r >> 6) & 1);
                        p[1] = (p[1] << 1) | ((r >> 7) & 1);
                     }
                     p += 2;
                  }
               }
            }
            break;
         case 4:
            for (i = 0 ; i < count ; i += inc, base += char_line_bytes, inc = char_line_bytes, char_count = num_chars)
            {
               uint32_t j;
               uint8_t* line = base + (num_chars - char_count) * 4;
               for (j = 0 ; j < char_count && p - buffer < count ; j++, line += 4)
               {
                  uint8_t* q = line;
                  int32_t b, l;
                  for (l = 0; l < 8; l++, q += bytes_per_line)
                  {
                     for (b = 0; b < 4; b++)
                     {
                        uint8_t r = *(q + b);
                        p[0]  = (p[0]  << 1) | ((r >> 0) & 1);
                        p[1]  = (p[1]  << 1) | ((r >> 1) & 1);
                        p[16] = (p[16] << 1) | ((r >> 2) & 1);
                        p[17] = (p[17] << 1) | ((r >> 3) & 1);
                        p[0]  = (p[0]  << 1) | ((r >> 4) & 1);
                        p[1]  = (p[1]  << 1) | ((r >> 5) & 1);
                        p[16] = (p[16] << 1) | ((r >> 6) & 1);
                        p[17] = (p[17] << 1) | ((r >> 7) & 1);
                     }
                     p += 2;
                  }
                  p += 32 - 16;
               }
            }
            break;
         case 8:
            for(i = 0 ; i < count ; i += inc, base += char_line_bytes, inc = char_line_bytes, char_count = num_chars)
            {
               uint8_t* line = base + (num_chars - char_count) * 8;
               uint32_t j;
               for(j = 0 ; j < char_count && p - buffer < count ; j++, line += 8)
               {
                  uint8_t* q = line;
                  int32_t b, l;
                  for (l = 0; l < 8; l++, q += bytes_per_line)
                  {
                     for (b = 0; b < 8; b++)
                     {
                        uint8_t r = *(q + b);
                        p[0]  = (p[0]  << 1) | ((r >> 0) & 1);
                        p[1]  = (p[1]  << 1) | ((r >> 1) & 1);
                        p[16] = (p[16] << 1) | ((r >> 2) & 1);
                        p[17] = (p[17] << 1) | ((r >> 3) & 1);
                        p[32] = (p[32] << 1) | ((r >> 4) & 1);
                        p[33] = (p[33] << 1) | ((r >> 5) & 1);
                        p[48] = (p[48] << 1) | ((r >> 6) & 1);
                        p[49] = (p[49] << 1) | ((r >> 7) & 1);
                     }
                     p += 2;
                  }
                  p += 64 - 16;
               }
            }
            break;
      }
   }

   if (!d->TransferDirection)
   {
      uint8_t* base;
      uint16_t p;
      /* XXX: DMA is potentially broken here for cases where we DMA across
       * XXX: memmap boundries. A possible solution would be to re-call
       * XXX: GetBasePointer whenever we cross a boundry, and when
       * XXX: GetBasePointer returns (0) to take the 'slow path' and use
       * XXX: S9xGetByte instead of *base. GetBasePointer() would want to
       * XXX: return 0 for MAP_PPU and whatever else is a register range
       * XXX: rather than a RAM/ROM block, and we'd want to detect MAP_PPU
       * XXX: (or specifically, Address Bus B addresses $2100-$21FF in
       * XXX: banks $00-$3F) specially and treat it as MAP_NONE (since
       * XXX: PPU->PPU transfers don't work).
       */

      /* reflects extra cycle used by DMA */
      CPU.Cycles += SLOW_ONE_CYCLE * (count + 1);

      base = GetBasePointer((d->ABank << 16) + d->AAddress);
      p    = d->AAddress;

      if (!base)
         base = Memory.ROM;

      if (in_sa1_dma)
      {
         base = &Memory.ROM [MAX_ROM_SIZE - 0x10000];
         p = 0;
      }
      if (in_sdd1_dma)
      {
         base = in_sdd1_dma;
         p = 0;
      }
      if (spc7110_dma)
      {
         base = spc7110_dma;
         p = 0;
      }
      if (inc > 0)
         d->AAddress += count;
      else if (inc < 0)
         d->AAddress -= count;

      if (inc > 0)
      {
         const uint32_t done = copy_at_once(d->TransferMode, d->BAddress, base, p, count);

         p += done;
         count -= done;
      }

      if (!count)
      {
         /* that was all of it */
      }
      else if (d->TransferMode == 0 || d->TransferMode == 2 || d->TransferMode == 6)
      {
         switch (d->BAddress)
         {
            case 0x04:
               do
               {
                  Work = *(base + p);
                  REGISTER_2104(Work);
                  p += inc;
               } while (--count > 0);
               break;
            case 0x18:
               IPPU.FirstVRAMRead = true;
               if (!PPU.VMA.FullGraphicCount)
               {
                  do
                  {
                     Work = *(base + p);
                     REGISTER_2118_linear(Work);
                     p += inc;
                  } while (--count > 0);
               }
               else
               {
                  do
                  {
                     Work = *(base + p);
                     REGISTER_2118_tile(Work);
                     p += inc;
                  } while (--count > 0);
               }
               break;
            case 0x19:
               IPPU.FirstVRAMRead = true;
               if (!PPU.VMA.FullGraphicCount)
               {
                  do
                  {
                     Work = *(base + p);
                     REGISTER_2119_linear(Work);
                     p += inc;
                  } while (--count > 0);
               }
               else
               {
                  do
                  {
                     Work = *(base + p);
                     REGISTER_2119_tile(Work);
                     p += inc;
                  } while (--count > 0);
               }
               break;
            case 0x22:
               do
               {
                  Work = *(base + p);
                  REGISTER_2122(Work);
                  p += inc;
               } while (--count > 0);
               break;
            case 0x80:
               do
               {
                  Work = *(base + p);
                  REGISTER_2180(Work);
                  p += inc;
               } while (--count > 0);
               break;
            default:
               do
               {
                  Work = *(base + p);
                  S9xSetPPU(Work, 0x2100 + d->BAddress);
                  p += inc;
               } while (--count > 0);
               break;
         }
      }
      else if (d->TransferMode == 1 || d->TransferMode == 5)
      {
         if (d->BAddress == 0x18)
         {
            /* Write to V-RAM */
            IPPU.FirstVRAMRead = true;
            if (!PPU.VMA.FullGraphicCount)
            {
               while (count > 1)
               {
                  Work = *(base + p);
                  REGISTER_2118_linear(Work);
                  p += inc;

                  Work = *(base + p);
                  REGISTER_2119_linear(Work);
                  p += inc;
                  count -= 2;
               }
               if (count == 1)
               {
                  Work = *(base + p);
                  REGISTER_2118_linear(Work);
               }
            }
            else
            {
               while (count > 1)
               {
                  Work = *(base + p);
                  REGISTER_2118_tile(Work);
                  p += inc;

                  Work = *(base + p);
                  REGISTER_2119_tile(Work);
                  p += inc;
                  count -= 2;
               }
               if (count == 1)
               {
                  Work = *(base + p);
                  REGISTER_2118_tile(Work);
               }
            }
         }
         else
         {
            /* DMA mode 1 general case */
            while (count > 1)
            {
               Work = *(base + p);
               S9xSetPPU(Work, 0x2100 + d->BAddress);
               p += inc;

               Work = *(base + p);
               S9xSetPPU(Work, 0x2101 + d->BAddress);
               p += inc;
               count -= 2;
            }
            if (count == 1)
            {
               Work = *(base + p);
               S9xSetPPU(Work, 0x2100 + d->BAddress);
            }
         }
      }
      else if (d->TransferMode == 3 || d->TransferMode == 7)
      {
         do
         {
            Work = *(base + p);
            S9xSetPPU(Work, 0x2100 + d->BAddress);
            p += inc;
            if (count <= 1)
               break;

            Work = *(base + p);
            S9xSetPPU(Work, 0x2100 + d->BAddress);
            p += inc;
            if (count <= 2)
               break;

            Work = *(base + p);
            S9xSetPPU(Work, 0x2101 + d->BAddress);
            p += inc;
            if (count <= 3)
               break;

            Work = *(base + p);
            S9xSetPPU(Work, 0x2101 + d->BAddress);
            p += inc;
            count -= 4;
         } while (count > 0);
      }
      else if (d->TransferMode == 4)
      {
         do
         {
            Work = *(base + p);
            S9xSetPPU(Work, 0x2100 + d->BAddress);
            p += inc;
            if (count <= 1)
               break;

            Work = *(base + p);
            S9xSetPPU(Work, 0x2101 + d->BAddress);
            p += inc;
            if (count <= 2)
               break;

            Work = *(base + p);
            S9xSetPPU(Work, 0x2102 + d->BAddress);
            p += inc;
            if (count <= 3)
               break;

            Work = *(base + p);
            S9xSetPPU(Work, 0x2103 + d->BAddress);
            p += inc;
            count -= 4;
         } while (count > 0);
      }
   }
   else
   {
      /* XXX: DMA is potentially broken here for cases where the dest is
       * XXX: in the Address Bus B range. Note that this bad dest may not
       * XXX: cover the whole range of the DMA though, if we transfer
       * XXX: 65536 bytes only 256 of them may be Address Bus B.
       */
      do
      {
         switch (d->TransferMode)
         {
            case 0:
            case 2:
            case 6:
               Work = S9xGetPPU(0x2100 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               --count;
               break;
            case 1:
            case 5:
               Work = S9xGetPPU(0x2100 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               if (!--count)
                  break;

               Work = S9xGetPPU(0x2101 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               count--;
               break;
            case 3:
            case 7:
               Work = S9xGetPPU(0x2100 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               if (!--count)
                  break;

               Work = S9xGetPPU(0x2100 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               if (!--count)
                  break;

               Work = S9xGetPPU(0x2101 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               if (!--count)
                  break;

               Work = S9xGetPPU(0x2101 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               count--;
               break;
            case 4:
               Work = S9xGetPPU(0x2100 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               if (!--count)
                  break;

               Work = S9xGetPPU(0x2101 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               if (!--count)
                  break;

               Work = S9xGetPPU(0x2102 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               if (!--count)
                  break;

               Work = S9xGetPPU(0x2103 + d->BAddress);
               S9xSetByte(Work, (d->ABank << 16) + d->AAddress);
               d->AAddress += inc;
               count--;
               break;
            default:
               count = 0;
               break;
         }
      } while (count);
   }
#ifndef USE_BLARGG_APU
   IAPU.APUExecuting = Settings.APUEnabled;
   APU_EXECUTE();
#endif
   if (Settings.SuperFX)
      while (CPU.Cycles > CPU.NextEvent)
         S9xDoHBlankProcessing_SFX();
   else
      while (CPU.Cycles > CPU.NextEvent)
         S9xDoHBlankProcessing_NoSFX();

   if (Settings.SPC7110 && spc7110_dma && s7_wrap)
      free(spc7110_dma);

update_address:
   /* Super Punch-Out requires that the A-BUS address be updated after the DMA transfer. */
   Memory.FillRAM[0x4302 + (Channel << 4)] = (uint8_t) d->AAddress;
   Memory.FillRAM[0x4303 + (Channel << 4)] = d->AAddress >> 8;

   /* Secret of Mana requires that the DMA bytes transfer count be set to zero when DMA has completed. */
   Memory.FillRAM [0x4305 + (Channel << 4)] = 0;
   Memory.FillRAM [0x4306 + (Channel << 4)] = 0;

   DMA[Channel].IndirectAddress = 0;
   d->TransferBytes = 0;

   CPU.InDMA = false;
}

void S9xStartHDMA(void)
{
   uint8_t i;
   IPPU.HDMA = Memory.FillRAM [0x420c];

   if (IPPU.HDMA != 0)
      CPU.Cycles += ONE_CYCLE * 3;

   for (i = 0; i < 8; i++)
   {
      if (IPPU.HDMA & (1 << i))
      {
         CPU.Cycles += SLOW_ONE_CYCLE;
         DMA [i].LineCount = 0;
         DMA [i].FirstLine = true;
         DMA [i].Address = DMA [i].AAddress;
         if (DMA[i].HDMAIndirectAddressing)
            CPU.Cycles += (SLOW_ONE_CYCLE << 2);
      }
      HDMAMemPointers [i] = NULL;
   }
}

/* What S9xSetPPU() does with the registers from $2100 on that H-DMA mostly
 * writes to */
enum
{
   OTHER,   /* something else */
   CHANGE,  /* nothing if it's the value that is there already */
   SCROLL,  /* it takes two bytes, and all of these share the first one */
   MATRIX,  /* it takes two bytes */
   WINDOW,  /* one end of a window */
   COLOUR   /* the fixed colour */
};

static const uint8_t register_kinds[0x34] =
{
   CHANGE, CHANGE, OTHER,  OTHER,  OTHER,  CHANGE, CHANGE, CHANGE, /* $2100 */
   CHANGE, CHANGE, CHANGE, CHANGE, CHANGE, SCROLL, SCROLL, SCROLL,
   SCROLL, SCROLL, SCROLL, SCROLL, SCROLL, OTHER,  OTHER,  OTHER,  /* $2110 */
   OTHER,  OTHER,  CHANGE, MATRIX, MATRIX, MATRIX, MATRIX, MATRIX,
   MATRIX, OTHER,  OTHER,  CHANGE, CHANGE, CHANGE, WINDOW, WINDOW, /* $2120 */
   WINDOW, WINDOW, CHANGE, CHANGE, CHANGE, CHANGE, CHANGE, CHANGE,
   CHANGE, CHANGE, COLOUR, CHANGE                                  /* $2130 */
};

/* What a channel does on a line. Its mode and its first register say so. The
 * order is what S9xDoHDMA() goes by. */
enum
{
   UNKNOWN,
   ANYTHING,               /* byte by byte, whatever the registers are */
   CHANGES,                /* a byte each for one, two or four registers */
   WINDOWS,
   FIXED_COLOUR,           /* one byte or two for the fixed colour */
   SCROLL_1, SCROLL_2,     /* one register or two, both bytes for each */
   MATRIX_1, MATRIX_2,
   PALETTE_INDEX,          /* $2121 */
   PALETTE_COLOUR,         /* $2122, both bytes */
   PALETTE_ENTRY           /* and both, with twice the same for $2121 */
};

static uint8_t channel_kinds[8][256];

static uint32_t find_channel_kind(uint32_t mode, uint32_t reg)
{
   static const uint8_t registers[8] = {1, 2, 1, 2, 4, 2, 1, 2};
   const uint32_t n = registers[mode];
   uint32_t kind = reg < sizeof(register_kinds) ? register_kinds[reg] : OTHER;
   uint32_t i;

   for (i = 1; i < n; i++)
      if (reg + i >= sizeof(register_kinds) || register_kinds[reg + i] != kind)
         kind = OTHER;

   switch (mode)
   {
      case 0:
         return kind == CHANGE ? CHANGES : kind == WINDOW ? WINDOWS : kind == COLOUR ? FIXED_COLOUR : reg == 0x21 ? PALETTE_INDEX : ANYTHING;
      case 1:
      case 4:
         return kind == CHANGE ? CHANGES : kind == WINDOW ? WINDOWS : ANYTHING;
      case 2:
      case 6:
         return kind == COLOUR ? FIXED_COLOUR : kind == SCROLL ? SCROLL_1 : kind == MATRIX ? MATRIX_1 : reg == 0x22 ? PALETTE_COLOUR : ANYTHING;
      case 3:
      case 7:
         return kind == SCROLL ? SCROLL_2 : kind == MATRIX ? MATRIX_2 : reg == 0x21 ? PALETTE_ENTRY : ANYTHING;
   }
   return ANYTHING;
}

/* A scroll register, from both of its bytes */
static INLINE void write_scroll(uint32_t reg, uint8_t* now, const uint8_t* from)
{
   const uint32_t n = reg - 0x0d;
   const uint16_t offset = from[0] | from[1] << 8;

   if (n & 1)
      PPU.BG[n >> 1].VOffset = offset;
   else
      PPU.BG[n >> 1].HOffset = offset;
   PPU.BGnxOFSbyte = *now = from[1];
}

/* One for mode 7, too. These six are next to each other. */
static INLINE void write_matrix(uint32_t reg, uint8_t* now, const uint8_t* from)
{
   (&PPU.MatrixA)[reg - 0x1b] = (int16_t) (from[0] | from[1] << 8);
   if (reg <= 0x1c)
      PPU.Need16x8Multiply = true;
   *now = from[1];
}

static void write_palette(uint32_t kind, const uint8_t* from)
{
   if (kind != PALETTE_COLOUR)
   {
      if (kind == PALETTE_ENTRY)
         from++;
      PPU.CGFLIP = false;
      PPU.CGFLIPRead = false;
      PPU.CGADD = Memory.FillRAM[0x2121] = *from++;
      if (kind == PALETTE_INDEX)
         return;
   }

   Memory.FillRAM[0x2122] = from[1];
   if (PPU.CGFLIP)
   {
      REGISTER_2122(from[0]);
      REGISTER_2122(from[1]);
   }
   else
   {
      const uint16_t colour = from[0] | (from[1] & 0x7f) << 8;

      if (PPU.CGDATA[PPU.CGADD] != colour)
      {
         PPU.CGDATA[PPU.CGADD] = colour;
         CHANGE_COLOUR();
      }
      PPU.CGADD++;
   }
}

static void write_anything(uint32_t mode, uint32_t reg, const uint8_t* from)
{
   /* Which of the registers each byte is for. Mode 5 does what mode 1 does,
    * twice. */
   static const uint8_t offsets[8][4] =
   {
      {0}, {0, 1}, {0, 0}, {0, 0, 1, 1}, {0, 1, 2, 3}, {0, 1, 0, 1}, {0, 0}, {0, 0, 1, 1}
   };
   const uint32_t count = HDMA_ModeByteCounts [mode];
   uint32_t i;

   if (mode == 5)
      CPU.Cycles -= 2 * SLOW_ONE_CYCLE;
   for (i = 0; i < count; i++)
   {
      if (mode == 5 && i == 2)
         CPU.Cycles += 2 * SLOW_ONE_CYCLE;
      S9xSetPPU(from[i], 0x2100 + reg + offsets[mode][i]);
   }
}

/* The next entry of a channel's table, or if it had to stop and goes on, what is
 * at its address now. Returns false if the channel is done for this frame. */
static bool next_hdma_entry(uint32_t d)
{
   SDMA* p = &DMA [d];

   if (!p->LineCount)
   {
      /* remember, InDMA is set.
       * Get/Set incur no charges! */
      uint8_t line = S9xGetByte((p->ABank << 16) + p->Address);

      if (line == 0x80)
      {
         p->Repeat = true;
         p->LineCount = 128;
      }
      else
      {
         p->Repeat = !(line & 0x80);
         p->LineCount = line & 0x7f;
      }

      /* Disable H-DMA'ing into V-RAM (register 2118) for Hook
       * XXX: instead of p->BAddress == 0x18, make S9xSetPPU fail
       * XXX: writes to $2118/9 when appropriate
       */
      if (!p->LineCount || p->BAddress == 0x18)
      {
         p->IndirectAddress += HDMAMemPointers [d] - HDMABasePointers [d];
         Memory.FillRAM [0x4305 + (d << 4)] = (uint8_t) p->IndirectAddress;
         Memory.FillRAM [0x4306 + (d << 4)] = p->IndirectAddress >> 8;
         return false;
      }

      p->Address++;
      p->FirstLine = true;
      if (p->HDMAIndirectAddressing)
      {
         p->IndirectBank = Memory.FillRAM [0x4307 + (d << 4)];
         /* again, no cycle charges while InDMA is set! */
         CPU.Cycles += SLOW_ONE_CYCLE << 2;
         p->IndirectAddress = S9xGetWord((p->ABank << 16) + p->Address);
         p->Address += 2;
      }
      else
      {
         p->IndirectBank = p->ABank;
         p->IndirectAddress = p->Address;
      }
      HDMABasePointers [d] = HDMAMemPointers [d] = S9xGetMemPointer((p->IndirectBank << 16) + p->IndirectAddress);
   }

   if (!HDMAMemPointers [d])
   {
      if (!p->HDMAIndirectAddressing)
      {
         p->IndirectBank = p->ABank;
         p->IndirectAddress = p->Address;
      }

      /* XXX: Instead of this, goto a slow path that first
       * XXX: verifies src!=Address Bus B, then uses
       * XXX: S9xGetByte(). Or make S9xGetByte return OpenBus
       * XXX: (probably?) for Address Bus B while inDMA.
       */
      HDMABasePointers [d] = HDMAMemPointers [d] = S9xGetMemPointer((p->IndirectBank << 16) + p->IndirectAddress);
   }
   return HDMAMemPointers [d] != NULL;
}

#ifdef CPU_LOOP
/* See cpuloop.h */
bool S9xHDMAShares(void)
{
   uint32_t left = IPPU.HDMA;
   uint32_t d;

   if (CPU.V_Counter > PPU.ScreenHeight)
      return false;
   for (d = 0; left; left >>= 1, d++)
   {
      const SDMA* p = &DMA [d];

      if (!(left & 1))
         continue;
      if (p->BAddress > 0xfb)
         return true;
      if (!p->LineCount || !HDMAMemPointers [d])
      {
         /* It reads its table, and the data that may be behind it */
         const uint8_t* table = Memory.Map [(p->ABank << 4) + (p->Address >> MEMMAP_SHIFT)];

         if (p->HDMAIndirectAddressing || table < (uint8_t*) MAP_LAST || in_shared_memory(table) ||
             (p->Address & 0xfff) > 0xff0)
            return true;
      }
      else if ((!p->Repeat || p->FirstLine) && in_shared_memory(HDMAMemPointers [d]))
         return true;
   }
   return false;
}
#endif

uint8_t S9xDoHDMA(uint8_t byte)
{
   /* What a byte is written to could be anything for the compiler: so these are
    * read just once */
   const int32_t slow_cycle = SLOW_ONE_CYCLE;
   uint8_t* const registers = &Memory.FillRAM[0x2100];
   int32_t cycles = CPU.Cycles + ONE_CYCLE * 3;
   uint32_t left = byte;
   uint32_t d = 0;
   SDMA* p = &DMA [0];

   CPU.InDMA = true;
   for (; left; left >>= 1, d++, p++)
   {
      const uint8_t* from;
      uint8_t* now;
      uint32_t mode, reg, count, kind, lines;

      if (!(left & 1))
         continue;
      lines = p->LineCount;
      from = HDMAMemPointers [d];
      cycles += slow_cycle;
      if (!lines || !from)
      {
         bool more;

         CPU.Cycles = cycles;
         more = next_hdma_entry(d);
         cycles = CPU.Cycles;
         if (!more)
         {
            byte &= ~(1 << d);
            continue;
         }
         lines = p->LineCount;
         from = HDMAMemPointers [d];
      }

      p->LineCount = lines - 1;
      if (p->Repeat && !p->FirstLine)
         continue;

      mode = p->TransferMode;
      reg = p->BAddress;
      count = HDMA_ModeByteCounts [mode];
      kind = channel_kinds[mode][reg];
      if (!p->HDMAIndirectAddressing)
         p->Address += count;
      /* XXX: Check for p->IndirectAddress crossing a mapping boundary,
       * XXX: and invalidate HDMAMemPointers[d]
       */
      p->IndirectAddress += count;
      p->FirstLine = false;
      HDMAMemPointers [d] = (uint8_t*) from + count;
      cycles += count * slow_cycle;
      now = &registers [reg];

      /* The CPU can foresee the way through these, as it's the same on most
       * lines, but not where a switch goes */
      if (kind >= SCROLL_1)
      {
         if (kind <= SCROLL_2)
         {
            write_scroll(reg, now, from);
            if (kind == SCROLL_2)
               write_scroll(reg + 1, now + 1, from + 2);
         }
         else if (kind <= MATRIX_2)
         {
            write_matrix(reg, now, from);
            if (kind == MATRIX_2)
               write_matrix(reg + 1, now + 1, from + 2);
         }
         else
            write_palette(kind, from);
      }
      else if (kind == WINDOWS)
      {
         /* these four are next to each other */
         uint8_t* const window = &PPU.Window1Left + (reg - 0x26);
         uint32_t i = 0;

         do
         {
            const uint8_t value = from[i];

            if (now[i] != value)
            {
               KEEP_LINES();
               window[i] = value;
               now[i] = value;
            }
         } while (++i < count);
      }
      else if (kind == FIXED_COLOUR)
      {
         do
         {
            const uint32_t value = *from++;

            if (*now != value)
            {
               KEEP_LINES();
               if (value & 0x80)
                  PPU.FixedColourBlue = value & 0x1f;
               if (value & 0x40)
                  PPU.FixedColourGreen = value & 0x1f;
               if (value & 0x20)
                  PPU.FixedColourRed = value & 0x1f;
               *now = value;
            }
         } while (--count);
      }
      else if (kind == CHANGES)
      {
         do
         {
            if (*now != *from)
            {
               CPU.Cycles = cycles;
               S9xSetPPU(*from, 0x2100 + reg);
            }
            reg++;
            now++;
            from++;
         } while (--count);
      }
      else
      {
         if (kind == UNKNOWN)
         {
            /* This mode with this register is new. This time it goes the long
             * way: the result is the same. */
            channel_kinds[mode][reg] = find_channel_kind(mode, reg);
         }
         CPU.Cycles = cycles;
         write_anything(mode, reg, from);
         cycles = CPU.Cycles;
      }
   }
   CPU.Cycles = cycles;
   CPU.InDMA = false;
   return byte;
}

void S9xResetDMA(void)
{
   int32_t c, d;
   for (d = 0; d < 8; d++)
   {
      DMA [d].TransferDirection = false;
      DMA [d].HDMAIndirectAddressing = false;
      DMA [d].AAddressFixed = true;
      DMA [d].AAddressDecrement = false;
      DMA [d].TransferMode = 7;
      DMA [d].ABank = 0xff;
      DMA [d].AAddress = 0xffff;
      DMA [d].Address = 0xffff;
      DMA [d].BAddress = 0xff;
      DMA [d].TransferBytes = 0xffff;
      DMA [d].IndirectAddress = 0xffff;
   }
}
