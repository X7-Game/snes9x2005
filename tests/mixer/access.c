/* access.c: what mixtest needs from a core, as plain functions. run.sh compiles
 * it into both of the cores, each time with that core's own headers. */
#include <stdlib.h>
#include <string.h>

#include "snes9x.h"
#include "memmap.h"
#include "cpuexec.h"
#include "apu.h"
#include "soundux.h"

extern int32_t  Echo[24000];
extern int32_t  Loop[16];
extern int32_t  FilterTaps[8];
extern uint32_t Z;

static uint8_t* memory;

/* Start a case: "ram" is the APU's memory */
void mt_start(const uint8_t* ram, uint32_t rate, bool interpolate)
{
   if (!memory)
   {
      memory = malloc(0x10000);
      if (!memory)
         abort();
      S9xInitSound();
   }
   IAPU.RAM = memory;
   IAPU.OneCycle = 21;
   Settings.APUEnabled = true;
   Settings.InterpolatedSound = interpolate;
   S9xResetSound(true);
   memset(&SoundData, 0, sizeof(SoundData));
   S9xResetAPU();
   memcpy(memory, ram, 0x10000);
   memset(Echo, 0, sizeof(Echo));
   memset(Loop, 0, sizeof(Loop));
   Z = 0;
   S9xSetPlaybackRate(rate);
   so.mute_sound = false;
}

/* The sound CPU writes to one of the DSP's registers, */
void mt_write(uint8_t reg, uint8_t value)
{
   IAPU.RAM[0xf2] = reg;
   S9xSetAPUDSP(value);
}

/* or to the memory */
void mt_poke(uint32_t address, uint8_t value)
{
   IAPU.RAM[address] = value;
}

/* A state is saved and loaded */
void mt_reload(void)
{
   S9xFixSoundAfterSnapshotLoad();
}

/* The next samples, both sides counted. The low-pass filter is on if its range
 * isn't 0. */
void mt_mix(int16_t* buffer, int32_t samples, int32_t low_pass)
{
   if (low_pass)
      S9xMixSamplesLowPass(buffer, samples, low_pass);
   else
      S9xMixSamples(buffer, samples);
}

/* All that there is to compare in a channel, by name. Returns how many values
 * there are. */
int mt_channel(int which, const char** names, uint32_t* values)
{
   const Channel* ch = &SoundData.channels[which];
   int            n = 0;

#define VALUE(name) names[n] = #name; values[n++] = (uint32_t) ch->name;
   VALUE(state)
   VALUE(type)
   VALUE(volume_left)
   VALUE(volume_right)
   VALUE(hertz)
   VALUE(frequency)
   VALUE(count)
   VALUE(loop)
   VALUE(envx)
   VALUE(left_vol_level)
   VALUE(right_vol_level)
   VALUE(envx_target)
   VALUE(env_error)
   VALUE(erate)
   VALUE(direction)
   VALUE(sustain_level)
   VALUE(sample)
   VALUE(sample_number)
   VALUE(last_block)
   VALUE(needs_decode)
   VALUE(block_pointer)
   VALUE(sample_pointer)
   VALUE(mode)
   VALUE(envxx)
   VALUE(next_sample)
   VALUE(interpolate)
   VALUE(previous[0])
   VALUE(previous[1])
#undef VALUE
   names[n] = "echo";
   values[n++] = ch->echo_buf_ptr != NULL;
   return n;
}

/* and in the rest of the sound hardware */
int mt_values(const char** names, uint32_t* values)
{
   int n = 0;

#define VALUE(name) names[n] = #name; values[n++] = (uint32_t) (name);
   VALUE(so.noise_gen)
   VALUE(SoundData.echo_enable)
   VALUE(SoundData.echo_feedback)
   VALUE(SoundData.echo_ptr)
   VALUE(SoundData.echo_buffer_size)
   VALUE(SoundData.pitch_mod)
   VALUE(SoundData.master_volume[0])
   VALUE(SoundData.master_volume[1])
   VALUE(SoundData.echo_volume[0])
   VALUE(SoundData.echo_volume[1])
   VALUE(APU.KeyedChannels)
   VALUE(Z)
#undef VALUE
   return n;
}

/* Block "which" of the memory, or NULL after the last one */
const uint8_t* mt_memory(int which, const char** name, uint32_t* size)
{
   static int16_t decoded[NUM_CHANNELS][16];
   int            i;

   switch (which)
   {
   case 0:
      *name = "the DSP's registers";
      *size = sizeof(APU.DSP);
      return APU.DSP;
   case 1:
      *name = "the echo";
      *size = sizeof(Echo);
      return (const uint8_t*) Echo;
   case 2:
      *name = "the filter";
      *size = sizeof(Loop);
      return (const uint8_t*) Loop;
   case 3:
      *name = "the decoded samples";
      *size = sizeof(decoded);
      for (i = 0; i < NUM_CHANNELS; i++)
         memcpy(decoded[i], SoundData.channels[i].decoded, sizeof(decoded[i]));
      return (const uint8_t*) decoded;
   }
   return NULL;
}
