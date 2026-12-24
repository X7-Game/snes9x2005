#include "../copyright"

#ifndef USE_BLARGG_APU

#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <retro_inline.h>

#include "snes9x.h"
#include "soundux.h"
#include "apu.h"
#include "memmap.h"
#include "cpuexec.h"

#define CLIP16(v) \
(v) = (((v) <= -32768) ? -32768 : (((v) >= 32767) ? 32767 : (v)))

#define CLIP8(v) \
(v) = (((v) <= -128) ? -128 : (((v) >= 127) ? 127 : (v)))

extern int32_t Echo [24000];
extern int32_t MixBuffer [SOUND_BUFFER_SIZE];
extern int32_t EchoBuffer [SOUND_BUFFER_SIZE];
extern int32_t FilterTaps [8];
static uint8_t FilterTapDefinitionBitfield HOT;
/* In the above, bit I is set if FilterTaps[I] is non-zero. */
extern uint32_t Z;
extern int32_t Loop [16];

extern int32_t FilterValues[4][2];
extern int32_t NoiseFreq [32];
uint32_t AttackRate [16] =
{
   4100, 2600, 1500, 1000, 640, 380, 260, 160,
   96,   64,   40,   24,   16,  10,  6,   1
};

uint32_t DecayRate [8] =
{
   1200, 740, 440, 290, 180, 110, 74, 37
};

uint32_t DecreaseRateExp [32] =
{
   0xFFFFFFFF, 38000, 28000, 24000, 19000, 14000, 12000, 9400,
   7100,       5900,  4700,  3500,  2900,  2400,  1800,  1500,
   1200,       880,   740,   590,   440,   370,   290,   220,
   180,        150,   110,   92,    74,    55,    37,    18
};

uint32_t IncreaseRate [32] =
{
   0xFFFFFFFF, 4100, 3100, 2600, 2000, 1500, 1300, 1000,
   770,        640,  510,  380,  320,  260,  190,  160,
   130,        96,   80,   64,   48,   40,   32,   24,
   20,         16,   12,   10,   8,    6,    4,    2
};

#define SustainRate DecreaseRateExp

/* precalculated env rates for S9xSetEnvRate */
uint32_t AttackERate     [16][10];
uint32_t DecayERate       [8][10];
uint32_t SustainERate    [32][10];
uint32_t IncreaseERate   [32][10];
uint32_t DecreaseERateExp[32][10];
uint32_t KeyOffERate         [10];

#define FIXED_POINT 0x10000UL
#define FIXED_POINT_REMAINDER 0xffffUL
#define FIXED_POINT_SHIFT 16

#define ENVX_SHIFT 24

#if defined(__GNUC__)
#define SOUND_INLINE static inline __attribute__((always_inline))
#define SOUND_NOINLINE __attribute__((noinline))
#define SOUND_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define SOUND_INLINE static INLINE
#define SOUND_NOINLINE
#define SOUND_UNLIKELY(x) (x)
#endif

/* F is channel's current frequency and M is the 16-bit modulation waveform
 * from the previous channel multiplied by the current envelope volume level. */
#define PITCH_MOD(F,M) ((F) * ((((uint32_t) (M)) + 0x800000) >> 16) >> 7)

#define LAST_SAMPLE 0xffffff
#define JUST_PLAYED_LAST_SAMPLE(c) ((c)->sample_pointer >= LAST_SAMPLE)

/* Used by S9xMixSamplesLowPass() to store the
 * last output samples for the next iteration
 * of the low pass filter. This should go in
 * the SSoundData struct, but doing so would
 * break compatibility with existing save
 * states (with little in the way of tangible
 * benefits) */
static int32_t MixOutputPrev[2] HOT;

static INLINE uint8_t* S9xGetSampleAddress(int32_t sample_number)
{
   uint32_t addr = (((APU.DSP[APU_DIR] << 8) + (sample_number << 2)) & 0xffff);
   return (IAPU.RAM + addr);
}

void S9xAPUSetEndOfSample(int32_t i, Channel* ch)
{
   ch->state = SOUND_SILENT;
   ch->mode = MODE_NONE;
   APU.DSP [APU_ENDX] |= 1 << i;
   APU.DSP [APU_KON] &= ~(1 << i);
   APU.DSP [APU_KOFF] &= ~(1 << i);
   APU.KeyedChannels &= ~(1 << i);
}

void S9xAPUSetEndX(int32_t ch)
{
   APU.DSP [APU_ENDX] |= 1 << ch;
}

void S9xSetEnvRate(Channel* ch, uint32_t rate, int32_t direction, int32_t target, uint32_t mode)
{
   ch->envx_target = target;

   if (rate == ~((uint32_t) 0u))
   {
      ch->direction = 0;
      rate = 0;
   }
   else
      ch->direction = direction;

   if (rate == 0 || so.playback_rate == 0)
      ch->erate = 0;
   else
   {
      switch (mode >> 28)
      {
      case 0: /* Attack */
         ch->erate = AttackERate[ch->env_ind_attack][ch->state];
         break;
      case 1: /* Decay */
         ch->erate = DecayERate[ch->env_ind_decay][ch->state];
         break;
      case 2: /* Sustain */
         ch->erate = SustainERate[ch->env_ind_sustain][ch->state];
         break;
      case 3: /* Increase */
         ch->erate = IncreaseERate[mode & 0x1f][ch->state];
         break;
      case 4: /* DecreaseExp */
         ch->erate = DecreaseERateExp[mode & 0x1f][ch->state];
         break;
      case 5: /* KeyOff */
         ch->erate = KeyOffERate[ch->state];
         break;
      }
   }
}

void S9xSetEnvelopeRate(int32_t channel, uint32_t rate, int32_t direction, int32_t target, uint32_t  mode)
{
   S9xSetEnvRate(&SoundData.channels [channel], rate, direction, target, mode);
}

void S9xSetSoundVolume(int32_t channel, int16_t volume_left, int16_t volume_right)
{
   Channel* ch = &SoundData.channels[channel];
   ch->volume_left = volume_left;
   ch->volume_right = volume_right;
   ch-> left_vol_level = (ch->envx * volume_left) / 128;
   ch->right_vol_level = (ch->envx * volume_right) / 128;
}

void S9xSetMasterVolume(int16_t volume_left, int16_t volume_right)
{
   if (Settings.DisableMasterVolume)
      SoundData.master_volume [0] = SoundData.master_volume [1] = 127;
   else
   {
      SoundData.master_volume [0] = volume_left;
      SoundData.master_volume [1] = volume_right;
   }
}

void S9xSetEchoVolume(int16_t volume_left, int16_t volume_right)
{
   SoundData.echo_volume [0] = volume_left;
   SoundData.echo_volume [1] = volume_right;
}

void S9xSetEchoEnable(uint8_t byte)
{
   int32_t i;

   if (!SoundData.echo_write_enabled || Settings.DisableSoundEcho)
      byte = 0;
   if (byte && !SoundData.echo_enable)
   {
      memset(Echo, 0, sizeof(Echo));
      memset(Loop, 0, sizeof(Loop));
   }

   SoundData.echo_enable = byte;
   for (i = 0; i < NUM_CHANNELS; i++)
   {
      if (byte & (1 << i))
         SoundData.channels [i].echo_buf_ptr = EchoBuffer;
      else
         SoundData.channels [i].echo_buf_ptr = NULL;
   }
}

void S9xSetEchoFeedback(int32_t feedback)
{
   CLIP8(feedback);
   SoundData.echo_feedback = feedback;
}

void S9xSetEchoDelay(int32_t delay)
{
   SoundData.echo_buffer_size = (512 * delay * so.playback_rate) / 32040;
   SoundData.echo_buffer_size <<= 1;
   if (SoundData.echo_buffer_size)
      SoundData.echo_ptr %= SoundData.echo_buffer_size;
   else
      SoundData.echo_ptr = 0;
   S9xSetEchoEnable(APU.DSP [APU_EON]);
}

void S9xSetEchoWriteEnable(uint8_t byte)
{
   SoundData.echo_write_enabled = byte;
   S9xSetEchoDelay(APU.DSP [APU_EDL] & 15);
}

void S9xSetFrequencyModulationEnable(uint8_t byte)
{
   SoundData.pitch_mod = byte & 0xFE;
}

void S9xSetSoundKeyOff(int32_t channel)
{
   Channel* ch = &SoundData.channels[channel];

   if (ch->state != SOUND_SILENT)
   {
      ch->state = SOUND_RELEASE;
      ch->mode = MODE_RELEASE;
      S9xSetEnvRate(ch, 8, -1, 0, 5 << 28);
   }
}

void S9xFixSoundAfterSnapshotLoad()
{
   int32_t i;

   SoundData.echo_write_enabled = !(APU.DSP [APU_FLG] & 0x20);
   S9xSetEchoDelay(APU.DSP [APU_EDL] & 0xf);
   S9xSetEchoFeedback((int8_t) APU.DSP [APU_EFB]);

   S9xSetFilterCoefficient(0, (int8_t) APU.DSP [APU_C0]);
   S9xSetFilterCoefficient(1, (int8_t) APU.DSP [APU_C1]);
   S9xSetFilterCoefficient(2, (int8_t) APU.DSP [APU_C2]);
   S9xSetFilterCoefficient(3, (int8_t) APU.DSP [APU_C3]);
   S9xSetFilterCoefficient(4, (int8_t) APU.DSP [APU_C4]);
   S9xSetFilterCoefficient(5, (int8_t) APU.DSP [APU_C5]);
   S9xSetFilterCoefficient(6, (int8_t) APU.DSP [APU_C6]);
   S9xSetFilterCoefficient(7, (int8_t) APU.DSP [APU_C7]);
   for (i = 0; i < 8; i++)
   {
      SoundData.channels[i].needs_decode = true;
      S9xSetSoundFrequency(i, SoundData.channels[i].hertz);
      SoundData.channels [i].envxx = SoundData.channels [i].envx << ENVX_SHIFT;
   }
}

void S9xSetFilterCoefficient(int32_t tap, int32_t value)
{
   FilterTaps [tap & 7] = value;
   if (value == 0 || (tap == 0 && value == 127))
      FilterTapDefinitionBitfield &= ~(1 << (tap & 7));
   else
      FilterTapDefinitionBitfield |= 1 << (tap & 7);
}

void S9xSetSoundADSR(int32_t channel, int32_t attack_ind, int32_t decay_ind, int32_t sustain_ind, int32_t sustain_level, int32_t release_rate)
{
   Channel *ch;
   int32_t attack_rate  = AttackRate [attack_ind];
   int32_t decay_rate   = DecayRate [decay_ind];
   int32_t sustain_rate = SustainRate [sustain_ind];

   /* Hack for ROMs that use a very short attack rate, key on a
      channel, then switch to decay mode. e.g. Final Fantasy II. */
   if(attack_rate == 1)
      attack_rate = 0;


   ch = &SoundData.channels[channel];
   ch->env_ind_attack = attack_ind;
   ch->env_ind_decay = decay_ind;
   ch->env_ind_sustain = sustain_ind;
   ch->attack_rate = attack_rate;
   ch->decay_rate = decay_rate;
   ch->sustain_rate = sustain_rate;
   ch->release_rate = release_rate;
   ch->sustain_level = sustain_level + 1;

   switch (SoundData.channels[channel].state)
   {
   case SOUND_ATTACK:
      S9xSetEnvRate(ch, attack_rate, 1, 127, 0);
      break;
   case SOUND_DECAY:
      S9xSetEnvRate(ch, decay_rate, -1, (MAX_ENVELOPE_HEIGHT * (sustain_level + 1)) >> 3, 1 << 28);
      break;
   case SOUND_SUSTAIN:
      S9xSetEnvRate(ch, sustain_rate, -1, 0, 2 << 28);
      break;
   }
}

void S9xSetEnvelopeHeight(int32_t channel, int32_t level)
{
   Channel* ch = &SoundData.channels[channel];

   ch->envx = level;
   ch->envxx = level << ENVX_SHIFT;

   ch->left_vol_level = (level * ch->volume_left) / 128;
   ch->right_vol_level = (level * ch->volume_right) / 128;

   if (ch->envx == 0 && ch->state != SOUND_SILENT && ch->state != SOUND_GAIN)
      S9xAPUSetEndOfSample(channel, ch);
}

void S9xSetSoundFrequency(int32_t channel, int32_t hertz) /* hertz [0~64K<<1] */
{
   if (SoundData.channels[channel].type == SOUND_NOISE)
      hertz = NoiseFreq [APU.DSP [APU_FLG] & 0x1f];
   SoundData.channels[channel].frequency = (hertz * so.freqbase) >> 11;
}

void S9xSetSoundHertz(int32_t channel, int32_t hertz)
{
   SoundData.channels[channel].hertz = hertz;
   S9xSetSoundFrequency(channel, hertz);
}

void S9xSetSoundType(int32_t channel, int32_t type_of_sound)
{
   SoundData.channels[channel].type = type_of_sound;
}

void DecodeBlock(Channel* ch)
{
   int32_t out;
   uint8_t filter;
   uint8_t shift;
   int8_t sample1, sample2;
   int8_t *compressed;
   int16_t *raw;
   uint32_t i;
   int32_t prev0, prev1;

   if (ch->block_pointer > 0x10000 - 9)
   {
      ch->last_block = true;
      ch->loop = false;
      ch->block = ch->decoded;
      return;
   }

   compressed = (int8_t*) &IAPU.RAM [ch->block_pointer];

   filter = *compressed;
   if ((ch->last_block = (bool) (filter & 1)))
      ch->loop = (bool) (filter & 2);

   raw = ch->block = ch->decoded;

   compressed++;

   prev0 = ch->previous [0];
   prev1 = ch->previous [1];
   shift = filter >> 4;

   switch ((filter >> 2) & 3)
   {
   case 0:
      for (i = 8; i != 0; i--)
      {
         sample1 = *compressed++;
         sample2 = sample1 << 4;
         sample2 >>= 4;
         sample1 >>= 4;
         *raw++ = ((int32_t) sample1 << shift);
         *raw++ = ((int32_t) sample2 << shift);
      }
      prev1 = raw[-2];
      prev0 = raw[-1];
      break;
   case 1:
      for (i = 8; i != 0; i--)
      {
         sample1 = *compressed++;
         sample2 = sample1 << 4;
         sample2 >>= 4;
         sample1 >>= 4;
         prev0 = (int16_t) prev0;
         *raw++ = prev1 = ((int32_t) sample1 << shift) + prev0 - (prev0 >> 4);
         prev1 = (int16_t) prev1;
         *raw++ = prev0 = ((int32_t) sample2 << shift) + prev1 - (prev1 >> 4);
      }
      break;
   case 2:
      for (i = 8; i != 0; i--)
      {
         sample1 = *compressed++;
         sample2 = sample1 << 4;
         sample2 >>= 4;
         sample1 >>= 4;
         out = (sample1 << shift) - prev1 + (prev1 >> 4);
         prev1 = (int16_t) prev0;
         prev0 &= ~3;
         *raw++ = prev0 = out + (prev0 << 1) - (prev0 >> 5) - (prev0 >> 4);
         out = (sample2 << shift) - prev1 + (prev1 >> 4);
         prev1 = (int16_t) prev0;
         prev0 &= ~3;
         *raw++ = prev0 = out + (prev0 << 1) - (prev0 >> 5) - (prev0 >> 4);
      }
      break;
   case 3:
      for (i = 8; i != 0; i--)
      {
         sample1 = *compressed++;
         sample2 = sample1 << 4;
         sample2 >>= 4;
         sample1 >>= 4;
         out = (sample1 << shift);
         out = out - prev1 + (prev1 >> 3) + (prev1 >> 4);
         prev1 = (int16_t) prev0;
         prev0 &= ~3;
         *raw++ = prev0 = out + (prev0 << 1) - (prev0 >> 3) - (prev0 >> 4) - (prev1 >> 6);
         out = (sample2 << shift);
         out = out - prev1 + (prev1 >> 3) + (prev1 >> 4);
         prev1 = (int16_t) prev0;
         prev0 &= ~3;
         *raw++ = prev0 = out + (prev0 << 1) - (prev0 >> 3) - (prev0 >> 4) - (prev1 >> 6);
      }
      break;
   }
   ch->previous [0] = prev0;
   ch->previous [1] = prev1;
   ch->block_pointer += 9;
}

/* The waveform of each channel that modulates the pitch of the next one */
static int32_t Wave[SOUND_BUFFER_SIZE];

/* value / 2^shift, rounded towards 0. The compiler would test the sign for that,
 * and a waveform's sign is hard to predict. */
static INLINE int32_t Divide(int32_t value, int32_t shift)
{
   return (value + (int32_t) ((uint32_t) (value >> 31) >> (32 - shift))) >> shift;
}

/* A sample at a volume from -128 to 127 */
#define LEVEL(sample, level)  Divide((sample) * (level), 7)

/* a * b, where b has 16 bits after the point: what doesn't fit in 32 bits is lost */
#define MUL_FIXED(a, b)  Divide((int32_t) ((uint32_t) (a) * (uint32_t) (b)), FIXED_POINT_SHIFT)

/* The next step or steps of a channel's envelope. Returns false if that was
 * the end of the sound. */
static SOUND_NOINLINE bool NextEnvelope(int32_t J, Channel* ch)
{
   uint32_t step = ch->env_error >> FIXED_POINT_SHIFT;

   switch (ch->state)
   {
   case SOUND_ATTACK:
      ch->env_error &= FIXED_POINT_REMAINDER;
      ch->envx += step << 1;
      ch->envxx = ch->envx << ENVX_SHIFT;

      if (ch->envx >= 126)
      {
         ch->envx = 127;
         ch->envxx = 127 << ENVX_SHIFT;
         ch->state = SOUND_DECAY;
         if (ch->sustain_level != 8)
         {
            S9xSetEnvRate(ch, ch->decay_rate, -1,
                          (MAX_ENVELOPE_HEIGHT * ch->sustain_level) >> 3, 1 << 28);
            break;
         }
         ch->state = SOUND_SUSTAIN;
         S9xSetEnvRate(ch, ch->sustain_rate, -1, 0, 2 << 28);
      }
      break;
   case SOUND_DECAY:
      while (ch->env_error >= FIXED_POINT)
      {
         ch->envxx = (ch->envxx >> 8) * 255;
         ch->env_error -= FIXED_POINT;
      }
      ch->envx = ch->envxx >> ENVX_SHIFT;
      if (ch->envx <= ch->envx_target)
      {
         if (ch->envx <= 0)
         {
            S9xAPUSetEndOfSample(J, ch);
            return false;
         }
         ch->state = SOUND_SUSTAIN;
         S9xSetEnvRate(ch, ch->sustain_rate, -1, 0, 2 << 28);
      }
      break;
   case SOUND_SUSTAIN:
   case SOUND_DECREASE_EXPONENTIAL:
      while (ch->env_error >= FIXED_POINT)
      {
         ch->envxx = (ch->envxx >> 8) * 255;
         ch->env_error -= FIXED_POINT;
      }
      ch->envx = ch->envxx >> ENVX_SHIFT;
      if (ch->envx <= 0)
      {
         S9xAPUSetEndOfSample(J, ch);
         return false;
      }
      break;
   case SOUND_RELEASE:
      while (ch->env_error >= FIXED_POINT)
      {
         ch->envxx -= (MAX_ENVELOPE_HEIGHT << ENVX_SHIFT) / 256;
         ch->env_error -= FIXED_POINT;
      }
      ch->envx = ch->envxx >> ENVX_SHIFT;
      if (ch->envx <= 0)
      {
         S9xAPUSetEndOfSample(J, ch);
         return false;
      }
      break;
   case SOUND_INCREASE_LINEAR:
      ch->env_error &= FIXED_POINT_REMAINDER;
      ch->envx += step << 1;
      ch->envxx = ch->envx << ENVX_SHIFT;

      if (ch->envx >= 126)
      {
         ch->envx = 127;
         ch->envxx = 127 << ENVX_SHIFT;
         ch->state = SOUND_GAIN;
         ch->mode = MODE_GAIN;
         S9xSetEnvRate(ch, 0, -1, 0, 0);
      }
      break;
   case SOUND_INCREASE_BENT_LINE:
      if (ch->envx >= (MAX_ENVELOPE_HEIGHT * 3) / 4)
      {
         while (ch->env_error >= FIXED_POINT)
         {
            ch->envxx += (MAX_ENVELOPE_HEIGHT << ENVX_SHIFT) / 256;
            ch->env_error -= FIXED_POINT;
         }
         ch->envx = ch->envxx >> ENVX_SHIFT;
      }
      else
      {
         ch->env_error &= FIXED_POINT_REMAINDER;
         ch->envx += step << 1;
         ch->envxx = ch->envx << ENVX_SHIFT;
      }

      if (ch->envx >= 126)
      {
         ch->envx = 127;
         ch->envxx = 127 << ENVX_SHIFT;
         ch->state = SOUND_GAIN;
         ch->mode = MODE_GAIN;
         S9xSetEnvRate(ch, 0, -1, 0, 0);
      }
      break;
   case SOUND_DECREASE_LINEAR:
      ch->env_error &= FIXED_POINT_REMAINDER;
      ch->envx -= step << 1;
      ch->envxx = ch->envx << ENVX_SHIFT;
      if (ch->envx <= 0)
      {
         S9xAPUSetEndOfSample(J, ch);
         return false;
      }
      break;
   case SOUND_GAIN:
      S9xSetEnvRate(ch, 0, -1, 0, 0);
      break;
   }
   ch-> left_vol_level = (ch->envx * ch->volume_left) / 128;
   ch->right_vol_level = (ch->envx * ch->volume_right) / 128;
   return true;
}

/* A channel has come to the end of its block: on to the next one. Returns
 * false if that was the end of the sound. */
static SOUND_NOINLINE bool NextBlock(int32_t J, Channel* ch)
{
   if (JUST_PLAYED_LAST_SAMPLE(ch))
   {
      S9xAPUSetEndOfSample(J, ch);
      return false;
   }
   do
   {
      ch->sample_pointer -= SOUND_DECODE_LENGTH;
      if (ch->last_block)
      {
         if (!ch->loop)
         {
            ch->sample_pointer = LAST_SAMPLE;
            ch->next_sample = ch->sample;
            break;
         }
         else
         {
            uint8_t *dir;

            S9xAPUSetEndX(J);
            ch->last_block = false;
            dir = S9xGetSampleAddress(ch->sample_number);
            ch->block_pointer = READ_WORD(dir + 2);
         }
      }
      DecodeBlock(ch);
   }
   while (ch->sample_pointer >= SOUND_DECODE_LENGTH);
   if (!JUST_PLAYED_LAST_SAMPLE(ch))
      ch->next_sample = ch->block [ch->sample_pointer];
   return true;
}

/* Add a channel to the mix, and to the echo if it has one. All that changes
 * from one sample to the next is in local variables. "simple" is a channel
 * that isn't noise and has nothing to do with pitch modulation. */
SOUND_INLINE void MixChannel(int32_t J, int32_t sample_count, int32_t pitch_mod, const bool simple, const bool echo)
{
   Channel* const ch = &SoundData.channels[J];
   const uint32_t freq0 = ch->frequency;
   const bool     mod = !simple && (pitch_mod & (1 << J));
   const bool     smooth = Settings.InterpolatedSound && freq0 < FIXED_POINT && !mod;
   uint32_t       erate = ch->erate;
   uint32_t       env_error = ch->env_error;
   uint32_t       count = ch->count;
   uint32_t       pointer = ch->sample_pointer;
   int32_t        sample = ch->sample;
   int32_t        next_sample = ch->next_sample;
   int32_t        interpolate = ch->interpolate;
   int32_t        level_left = ch->left_vol_level;
   int32_t        level_right = ch->right_vol_level;
   int32_t        VL = LEVEL(sample, level_left);
   int32_t        VR = LEVEL(sample, level_right);
   int32_t        I;

   for (I = 0; I < sample_count; I += 2)
   {
      uint32_t freq = freq0;

      if (mod)
         freq = PITCH_MOD(freq, Wave [I / 2]);

      env_error += erate;
      if (SOUND_UNLIKELY(env_error >= FIXED_POINT))
      {
         bool plays;

         ch->env_error = env_error;
         plays = NextEnvelope(J, ch);
         env_error = ch->env_error;
         if (!plays)
            break;
         erate = ch->erate;
         level_left = ch->left_vol_level;
         level_right = ch->right_vol_level;
         VL = LEVEL(sample, level_left);
         VR = LEVEL(sample, level_right);
      }

      count += freq;
      if (count >= FIXED_POINT)
      {
         pointer += count >> FIXED_POINT_SHIFT;
         count &= FIXED_POINT_REMAINDER;
         sample = next_sample;
         if (SOUND_UNLIKELY(pointer >= SOUND_DECODE_LENGTH))
         {
            bool plays;

            ch->sample_pointer = pointer;
            ch->sample = sample;
            plays = NextBlock(J, ch);
            pointer = ch->sample_pointer;
            next_sample = ch->next_sample;
            if (!plays)
               break;
         }
         else
            next_sample = ch->block [pointer];

         if (simple || ch->type == SOUND_SAMPLE)
         {
            interpolate = 0;
            if (smooth)
            {
               interpolate = MUL_FIXED(next_sample - sample, freq);
               sample = (int16_t) (sample + MUL_FIXED(next_sample - sample, count));
            }
         }
         else
         {
            /* Snes9x 1.53's SPC_DSP.cpp, by blargg */
            int32_t feedback = (so.noise_gen << 13) ^ (so.noise_gen << 14);
            so.noise_gen = (feedback & 0x4000) ^ (so.noise_gen >> 1);
            sample = (int16_t) ((so.noise_gen << 17) >> 17);
            interpolate = 0;
         }

         VL = LEVEL(sample, level_left);
         VR = LEVEL(sample, level_right);
      }
      else if (interpolate)
      {
         sample += interpolate;
         CLIP16(sample);
         VL = LEVEL(sample, level_left);
         VR = LEVEL(sample, level_right);
      }

      if (!simple && (pitch_mod & (1 << (J + 1))))
         Wave [I / 2] = sample * ch->envx;

      MixBuffer [I    ] += VL;
      MixBuffer [I + 1] += VR;
      if (echo)
      {
         EchoBuffer [I    ] += VL;
         EchoBuffer [I + 1] += VR;
      }
   }

   ch->env_error = env_error;
   ch->count = count;
   ch->sample_pointer = pointer;
   ch->sample = sample;
   ch->next_sample = next_sample;
   ch->interpolate = interpolate;
}

static SOUND_NOINLINE void MixSimple(int32_t J, int32_t sample_count)
{
   MixChannel(J, sample_count, 0, true, false);
}

static SOUND_NOINLINE void MixSimpleEcho(int32_t J, int32_t sample_count)
{
   MixChannel(J, sample_count, 0, true, true);
}

static SOUND_NOINLINE void MixOther(int32_t J, int32_t sample_count, int32_t pitch_mod)
{
   MixChannel(J, sample_count, pitch_mod, false, SoundData.channels[J].echo_buf_ptr != NULL);
}

static void MixStereo(int32_t sample_count)
{
   int32_t pitch_mod = SoundData.pitch_mod & ~APU.DSP[APU_NON];
   int32_t J;

   for (J = 0; J < NUM_CHANNELS; J++)
   {
      Channel* ch = &SoundData.channels[J];

      if (ch->state == SOUND_SILENT)
         continue;

      if (ch->needs_decode)
      {
         uint32_t freq0 = ch->frequency;

         DecodeBlock(ch);
         ch->needs_decode = false;
         ch->sample = ch->block[0];
         ch->sample_pointer = freq0 >> FIXED_POINT_SHIFT;
         if (ch->sample_pointer == 0)
            ch->sample_pointer = 1;
         if (ch->sample_pointer > SOUND_DECODE_LENGTH)
            ch->sample_pointer = SOUND_DECODE_LENGTH - 1;

         ch->next_sample = ch->block[ch->sample_pointer];
         ch->interpolate = 0;

         if (Settings.InterpolatedSound && freq0 < FIXED_POINT && !(pitch_mod & (1 << J)))
            ch->interpolate = MUL_FIXED(ch->next_sample - ch->sample, freq0);
      }

      if (ch->type != SOUND_SAMPLE || (pitch_mod & (3 << J)))
         MixOther(J, sample_count, pitch_mod);
      else if (ch->echo_buf_ptr)
         MixSimpleEcho(J, sample_count);
      else
         MixSimple(J, sample_count);
   }
}

/* The echo's buffer goes round in up to 60 KB, so what the mixer needs of it
 * is never in the data cache */
#if defined(__GNUC__)
#define MIX_PREFETCH(p) __builtin_prefetch(p, 1, 0)
#else
#define MIX_PREFETCH(p) ((void) 0)
#endif

/* The samples of both sides, divided by 128 (towards 0) and clipped to 16 bits */
#ifdef __mips_dsp
SOUND_INLINE int32_t MixDivideClip(int32_t v)
{
   return __builtin_mips_shll_s_w(v + (int32_t) ((uint32_t) (v >> 31) >> 25), 9);
}

SOUND_INLINE void MixOutput(int16_t* buffer, int32_t L, int32_t R)
{
   typedef int32_t __attribute__((may_alias)) pair_t;
   *(pair_t*) buffer = (int32_t) __builtin_mips_precrq_ph_w(MixDivideClip(R), MixDivideClip(L));
}
#else
SOUND_INLINE void MixOutput(int16_t* buffer, int32_t L, int32_t R)
{
   L = Divide(L, 7);
   R = Divide(R, 7);
   CLIP16(L);
   CLIP16(R);
   buffer [0] = L;
   buffer [1] = R;
}
#endif

/* The sound is made a part at a time: at most this many samples */
#define MIX_PART 64

/* Get the data cache ready for "count" samples from "buffer" on, where more
 * will follow up to "end" */
SOUND_INLINE void NewOutput(int16_t* buffer, int32_t count, const int16_t* end)
{
   uint8_t* p = (uint8_t*) (((uintptr_t) buffer + 31) & ~(uintptr_t) 31);

   for (; p < (uint8_t*) (buffer + count) && p + 32 <= (const uint8_t*) end; p += 32)
      NEW_LINE(p);
}

/* What comes out of the echo's filter: from "in" on, the last 16 samples of
 * both sides, and then "count" new ones from "echo" are added to them */
#ifdef __mips_dsp
#define FILTER_SUM            long long
#define FILTER_FIRST(a, b)    __builtin_mips_mult(a, b)
#define FILTER_ADD(sum, a, b) __builtin_mips_madd(sum, a, b)
/* Loads cost nothing next to the multiplications. Keeping what they load in
 * registers for later rounds, as the compiler would, does. */
#define FILTER_LOAD_AGAIN()   __asm__ volatile("" : : : "memory")
#else
#define FILTER_SUM            int32_t
#define FILTER_FIRST(a, b)    ((a) * (b))
#define FILTER_ADD(sum, a, b) ((sum) + (a) * (b))
#define FILTER_LOAD_AGAIN()   ((void) 0)
#endif

static void FilterEcho(int32_t* out, int32_t* in, const int32_t* echo, int32_t count)
{
   const int32_t t0 = FilterTaps [0], t1 = FilterTaps [1], t2 = FilterTaps [2], t3 = FilterTaps [3];
   const int32_t t4 = FilterTaps [4], t5 = FilterTaps [5], t6 = FilterTaps [6], t7 = FilterTaps [7];
   const int32_t* end = out + count;

   do
   {
      const int32_t E = *echo++;
      FILTER_SUM    sum = FILTER_FIRST(E, t0);

      in [16] = E;
      sum = FILTER_ADD(sum, in [14], t1);
      sum = FILTER_ADD(sum, in [12], t2);
      sum = FILTER_ADD(sum, in [10], t3);
      sum = FILTER_ADD(sum, in [ 8], t4);
      sum = FILTER_ADD(sum, in [ 6], t5);
      sum = FILTER_ADD(sum, in [ 4], t6);
      sum = FILTER_ADD(sum, in [ 2], t7);
      *out = Divide((int32_t) sum, 7);
      in++;
      FILTER_LOAD_AGAIN();
   } while (++out != end);
}

/* 16-bit stereo sound with the echo. The echo's buffer always has room for both
 * sides: its size is even, except for the 1 from S9xResetSound(), which leaves
 * the echo off. */
static void MixEcho(int16_t* buffer, int32_t sample_count, const bool filter)
{
   const int32_t feedback = SoundData.echo_feedback;
   const int32_t size = SoundData.echo_buffer_size;
   const int32_t volumeL = SoundData.master_volume [0], volumeR = SoundData.master_volume [1];
   const int32_t echo_volumeL = SoundData.echo_volume [0], echo_volumeR = SoundData.echo_volume [1];
   const int32_t* mix = MixBuffer;
   const int32_t* add = EchoBuffer;
   int32_t       ptr = SoundData.echo_ptr & ~1;
   int32_t       in [16 + MIX_PART], out [MIX_PART];
   int32_t       J;

   if (filter)
      for (J = 0; J < 16; J++)
         in [J] = Loop [(Z + J) & 15];

   while (sample_count > 0)
   {
      int32_t        count = size - ptr;
      int32_t*       echo = Echo + ptr;
      const int32_t* E = echo;
      const int32_t* end;

      if (count > sample_count)
         count = sample_count;
      if (count > MIX_PART)
         count = MIX_PART;
      NewOutput(buffer, count, buffer + sample_count);
      if (filter)
      {
         FilterEcho(out, in, echo, count);
         for (J = 0; J < 16; J++)
            in [J] = in [count + J];
         Z += count;
         E = out;
      }

      end = E + count;
      do
      {
         const int32_t L = E [0], R = E [1];

         echo [0] = Divide(L * feedback, 7) + add [0];
         echo [1] = Divide(R * feedback, 7) + add [1];
         MixOutput(buffer, mix [0] * volumeL + L * echo_volumeL, mix [1] * volumeR + R * echo_volumeR);
         MIX_PREFETCH(echo + MIX_PART);
         E += 2;
         echo += 2;
         add += 2;
         mix += 2;
         buffer += 2;
      } while (E < end);

      sample_count -= count;
      ptr += count;
      if (ptr >= size)
         ptr = 0;
   }

   SoundData.echo_ptr = ptr;
   if (filter)
      for (J = 0; J < 16; J++)
         Loop [(Z + J) & 15] = in [J];
}

void S9xMixSamples(int16_t* buffer, int32_t sample_count)
{
   if (SoundData.echo_enable)
      memset(EchoBuffer, 0, sample_count * sizeof(EchoBuffer [0]));
   memset(MixBuffer, 0, sample_count * sizeof(MixBuffer [0]));
   MixStereo(sample_count);

   /* Mix and convert waveforms */
   if (SoundData.echo_enable && SoundData.echo_buffer_size > 1)
      MixEcho(buffer, sample_count, FilterTapDefinitionBitfield != 0);
   else
   {
      /* 16-bit stereo sound, no echo */
      const int32_t  volumeL = SoundData.master_volume [0], volumeR = SoundData.master_volume [1];
      const int32_t* mix = MixBuffer;

      while (sample_count > 0)
      {
         const int32_t  count = sample_count < MIX_PART ? sample_count : MIX_PART;
         const int32_t* end = mix + count;

         NewOutput(buffer, count, buffer + sample_count);
         for (; mix < end; mix += 2, buffer += 2)
            MixOutput(buffer, mix [0] * volumeL, mix [1] * volumeR);
         sample_count -= count;
      }
   }
}

void S9xMixSamplesLowPass(int16_t* buffer, int32_t sample_count, int32_t low_pass_range)
{
   int32_t J;

   /* Single-pole low-pass filter (6 dB/octave) */
   int32_t low_pass_factor_a = low_pass_range;
   int32_t low_pass_factor_b = 0x10000 - low_pass_factor_a;

   S9xMixSamples(buffer, sample_count);

   for (J = 0; J < sample_count; J++)
   {
      int32_t *low_pass_sample = &MixOutputPrev[J & 0x1];

      /* Apply low-pass filter */
      (*low_pass_sample) = ((*low_pass_sample) * low_pass_factor_a) + (buffer[J] * low_pass_factor_b);
      /* 16.16 fixed point */
      (*low_pass_sample) >>= 16;

      buffer[J] = (int16_t)(*low_pass_sample);
   }
}

void S9xResetSound(bool full)
{
   int32_t i;
   for (i = 0; i < 8; i++)
   {
      SoundData.channels[i].state = SOUND_SILENT;
      SoundData.channels[i].mode = MODE_NONE;
      SoundData.channels[i].type = SOUND_SAMPLE;
      SoundData.channels[i].volume_left = 0;
      SoundData.channels[i].volume_right = 0;
      SoundData.channels[i].hertz = 0;
      SoundData.channels[i].count = 0;
      SoundData.channels[i].loop = false;
      SoundData.channels[i].envx_target = 0;
      SoundData.channels[i].env_error = 0;
      SoundData.channels[i].erate = 0;
      SoundData.channels[i].envx = 0;
      SoundData.channels[i].envxx = 0;
      SoundData.channels[i].left_vol_level = 0;
      SoundData.channels[i].right_vol_level = 0;
      SoundData.channels[i].direction = 0;
      SoundData.channels[i].attack_rate = 0;
      SoundData.channels[i].decay_rate = 0;
      SoundData.channels[i].sustain_rate = 0;
      SoundData.channels[i].release_rate = 0;
      SoundData.channels[i].sustain_level = 0;
      /* notaz */
      SoundData.channels[i].env_ind_attack = 0;
      SoundData.channels[i].env_ind_decay = 0;
      SoundData.channels[i].env_ind_sustain = 0;
      SoundData.echo_ptr = 0;
      SoundData.echo_feedback = 0;
      SoundData.echo_buffer_size = 1;
   }
   FilterTaps [0] = 127;
   FilterTaps [1] = 0;
   FilterTaps [2] = 0;
   FilterTaps [3] = 0;
   FilterTaps [4] = 0;
   FilterTaps [5] = 0;
   FilterTaps [6] = 0;
   FilterTaps [7] = 0;
   FilterTapDefinitionBitfield = 0;
   so.noise_gen = 1;

   if (full)
   {
      SoundData.echo_enable = 0;
      SoundData.echo_write_enabled = 0;
      SoundData.pitch_mod = 0;
      SoundData.master_volume[0] = 0;
      SoundData.master_volume[1] = 0;
      SoundData.echo_volume[0] = 0;
      SoundData.echo_volume[1] = 0;
      SoundData.noise_hertz = 0;
   }

   SoundData.master_volume [0] = SoundData.master_volume [1] = 127;
   so.mute_sound = true;

   memset(MixOutputPrev, 0, sizeof(MixOutputPrev));
}

void S9xSetPlaybackRate(uint32_t playback_rate)
{
   int32_t i;

   so.playback_rate = playback_rate;

   if (playback_rate)
   {
      static int32_t steps [] =
      {
         0, 64, 619, 619, 128, 1, 64, 55, 64, 619
      };
      int32_t i, u;

      /* notaz: calculate a value (let's call it freqbase) to simplify channel freq calculations later. */
      so.freqbase = (FIXED_POINT << 11) / (playback_rate * 33 / 32);
      /* now precalculate env rates for S9xSetEnvRate */

      for (u = 0 ; u < 10 ; u++)
      {
         int64_t fp1000su = ((int64_t) FIXED_POINT * 1000 * steps[u]);

         for (i = 0 ; i < 16 ; i++)
            AttackERate[i][u] = (uint32_t) (fp1000su / (AttackRate[i] * playback_rate));

         for (i = 0 ; i < 8 ; i++)
            DecayERate[i][u]  = (uint32_t) (fp1000su / (DecayRate[i]  * playback_rate));

         for (i = 0 ; i < 32 ; i++)
         {
            SustainERate[i][u] = (uint32_t) (fp1000su / (SustainRate[i] * playback_rate));
            IncreaseERate[i][u] = (uint32_t) (fp1000su / (IncreaseRate[i] * playback_rate));
            DecreaseERateExp[i][u] = (uint32_t) (fp1000su / (DecreaseRateExp[i] / 2 * playback_rate));
         }

         KeyOffERate[u] = (uint32_t) (fp1000su / (8 * playback_rate));
      }
   }

   S9xSetEchoDelay(APU.DSP [APU_EDL] & 0xf);
   for (i = 0; i < 8; i++)
      S9xSetSoundFrequency(i, SoundData.channels [i].hertz);
}

bool S9xInitSound()
{
   so.playback_rate = 0;
   S9xResetSound(true);
   return true;
}

bool S9xSetSoundMode(int32_t channel, int32_t mode)
{
   Channel* ch = &SoundData.channels[channel];

   switch (mode)
   {
   case MODE_RELEASE:
      if (ch->mode != MODE_NONE)
      {
         ch->mode = MODE_RELEASE;
         return true;
      }
      break;
   case MODE_DECREASE_LINEAR:
   case MODE_DECREASE_EXPONENTIAL:
   case MODE_GAIN:
   case MODE_INCREASE_LINEAR:
   case MODE_INCREASE_BENT_LINE:
      if (ch->mode != MODE_RELEASE)
      {
         ch->mode = mode;
         if (ch->state != SOUND_SILENT)
            ch->state = mode;
         return true;
      }
      break;
   case MODE_ADSR:
      if (ch->mode == MODE_NONE || ch->mode == MODE_ADSR)
      {
         ch->mode = mode;
         return true;
      }
   }

   return false;
}

void S9xPlaySample(int32_t channel)
{
   uint8_t *dir;
   Channel* ch = &SoundData.channels[channel];

   ch->state = SOUND_SILENT;
   ch->mode = MODE_NONE;
   ch->envx = 0;
   ch->envxx = 0;

   S9xFixEnvelope(channel,
                  APU.DSP [APU_GAIN  + (channel << 4)],
                  APU.DSP [APU_ADSR1 + (channel << 4)],
                  APU.DSP [APU_ADSR2 + (channel << 4)]);

   ch->sample_number = APU.DSP [APU_SRCN + channel * 0x10];
   if (APU.DSP [APU_NON] & (1 << channel))
      ch->type = SOUND_NOISE;
   else
      ch->type = SOUND_SAMPLE;


   S9xSetSoundFrequency(channel, ch->hertz);
   ch->loop = false;
   ch->needs_decode = true;
   ch->last_block = false;
   ch->previous [0] = ch->previous[1] = 0;
   dir = S9xGetSampleAddress(ch->sample_number);
   ch->block_pointer = READ_WORD(dir);
   ch->sample_pointer = 0;
   ch->env_error = 0;
   ch->next_sample = 0;
   ch->interpolate = 0;
   switch (ch->mode)
   {
   case MODE_ADSR:
      if (ch->attack_rate == 0)
      {
         if (ch->decay_rate == 0 || ch->sustain_level == 8)
         {
            ch->state = SOUND_SUSTAIN;
            ch->envx = (MAX_ENVELOPE_HEIGHT * ch->sustain_level) >> 3;
            S9xSetEnvRate(ch, ch->sustain_rate, -1, 0, 2 << 28);
         }
         else
         {
            ch->state = SOUND_DECAY;
            ch->envx = MAX_ENVELOPE_HEIGHT;
            S9xSetEnvRate(ch, ch->decay_rate, -1,
                          (MAX_ENVELOPE_HEIGHT * ch->sustain_level) >> 3, 1 << 28);
         }
         ch-> left_vol_level = (ch->envx * ch->volume_left) / 128;
         ch->right_vol_level = (ch->envx * ch->volume_right) / 128;
      }
      else
      {
         ch->state = SOUND_ATTACK;
         ch->envx = 0;
         ch->left_vol_level = 0;
         ch->right_vol_level = 0;
         S9xSetEnvRate(ch, ch->attack_rate, 1, MAX_ENVELOPE_HEIGHT, 0);
      }
      ch->envxx = ch->envx << ENVX_SHIFT;
      break;
   case MODE_GAIN:
      ch->state = SOUND_GAIN;
      break;
   case MODE_INCREASE_LINEAR:
      ch->state = SOUND_INCREASE_LINEAR;
      break;
   case MODE_INCREASE_BENT_LINE:
      ch->state = SOUND_INCREASE_BENT_LINE;
      break;
   case MODE_DECREASE_LINEAR:
      ch->state = SOUND_DECREASE_LINEAR;
      break;
   case MODE_DECREASE_EXPONENTIAL:
      ch->state = SOUND_DECREASE_EXPONENTIAL;
      break;
   default:
      break;
   }

   S9xFixEnvelope(channel,
                  APU.DSP [APU_GAIN  + (channel << 4)],
                  APU.DSP [APU_ADSR1 + (channel << 4)],
                  APU.DSP [APU_ADSR2 + (channel << 4)]);
}

#endif
