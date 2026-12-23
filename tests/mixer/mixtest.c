/*
 * mixtest: plays random sounds on the mixers of two builds of the core and
 * compares every sample, and the sound hardware's state after it.
 *
 *    mixtest NEW.so REF.so [options]
 *
 * NEW.so and REF.so are whole cores built with access.c in them (see run.sh).
 *
 * Options:
 *    --seed N      the first case's number (default 1)
 *    --cases N     how many cases to run (default 2000)
 *    --turns N     how many times each case mixes (default 40)
 *    --keep-going  do not stop at the first difference
 *    --stats       print what the channels did
 *
 * A case is 64 KB of memory with random samples in it, and random writes to
 * the DSP's registers: channels start and stop, change their pitch, volume and
 * envelope, use the noise, the pitch modulation, the echo and its filter. After
 * each few of them both mixers fill a buffer.
 *
 * A case depends on nothing but its number: --seed N --cases 1 runs case N
 * again.
 *
 * Exit status: 0 if everything matched, 1 if not, 2 on a usage or loading
 * error.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- random numbers ---- */

static uint32_t rng_state;

static uint32_t rnd(void)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 17;
   rng_state ^= rng_state << 5;
   return rng_state * 0x9e3779b1u;
}

static uint32_t below(uint32_t n)
{
   return (uint32_t) (((uint64_t) rnd() * n) >> 32);
}

/* true in percent of the cases */
static bool chance(uint32_t percent)
{
   return below(100) < percent;
}

static uint8_t byte(void)
{
   return (uint8_t) (rnd() >> 24);
}

/* ---- the two cores ---- */

typedef struct
{
   void (*start)(const uint8_t*, uint32_t, bool);
   void (*write)(uint8_t, uint8_t);
   void (*poke)(uint32_t, uint8_t);
   void (*reload)(void);
   void (*mix)(int16_t*, int32_t, int32_t);
   int (*channel)(int, const char**, uint32_t*);
   int (*values)(const char**, uint32_t*);
   const uint8_t* (*memory)(int, const char**, uint32_t*);
} Core;

#define SAMPLES (2 * 44100 / 50) /* the most that the mixers can do at once */

static Core     core[2]; /* the new one, and the reference */
static int      running;  /* the one that has its turn */
static uint32_t current;  /* the case */
static int16_t  sound[2][SAMPLES + 16];

static void too_long(int signal)
{
   (void) signal;
   printf("case %u doesn't end: %s\n", current, running ? "the reference" : "the new one");
   fflush(stdout);
   _exit(1);
}

static void open_core(Core* c, const char* file)
{
   void* so = dlopen(file, RTLD_NOW | RTLD_LOCAL);

   if (!so)
   {
      fprintf(stderr, "mixtest: %s\n", dlerror());
      exit(2);
   }
#define FIND(member) \
   *(void**) &c->member = dlsym(so, "mt_" #member); \
   if (!c->member) \
   { \
      fprintf(stderr, "mixtest: no mt_" #member " in %s\n", file); \
      exit(2); \
   }
   FIND(start)
   FIND(write)
   FIND(poke)
   FIND(reload)
   FIND(mix)
   FIND(channel)
   FIND(values)
   FIND(memory)
}

/* Print what's not the same, if "print" is set. Returns true if all is. */
static bool same(bool print)
{
   const char* names[64];
   uint32_t    values[2][64];
   bool        equal = true;
   int         i, j, n;

   for (i = 0; i < 9; i++)
   {
      if (i < 8)
      {
         n = core[0].channel(i, names, values[0]);
         core[1].channel(i, names, values[1]);
      }
      else
      {
         n = core[0].values(names, values[0]);
         core[1].values(names, values[1]);
      }
      if (!memcmp(values[0], values[1], n * sizeof(uint32_t)))
         continue;
      equal = false;
      for (j = 0; j < n && print; j++)
         if (values[0][j] != values[1][j])
         {
            if (i < 8)
               printf("  channel %d's ", i);
            else
               printf("  ");
            printf("%s: %x, should be %x\n", names[j], values[0][j], values[1][j]);
         }
   }
   for (i = 0;; i++)
   {
      const char*    name;
      uint32_t       size;
      const uint8_t* a = core[0].memory(i, &name, &size);
      const uint8_t* b = core[1].memory(i, &name, &size);
      int            shown = 0;

      if (!a)
         break;
      if (!memcmp(a, b, size))
         continue;
      equal = false;
      for (j = 0; j < (int) size && print; j++)
         if (a[j] != b[j] && shown++ < 4)
            printf("  %s at %04x: %02x, should be %02x\n", name, j, a[j], b[j]);
      if (shown > 4)
         printf("  and %d more\n", shown - 4);
   }
   if (memcmp(sound[0], sound[1], sizeof(sound[0])))
   {
      int shown = 0;

      equal = false;
      for (j = 0; j < SAMPLES + 16 && print; j++)
         if (sound[0][j] != sound[1][j] && shown++ < 4)
            printf("  sample %d: %d, should be %d\n", j, sound[0][j], sound[1][j]);
      if (shown > 4)
         printf("  and %d more\n", shown - 4);
   }
   return equal;
}

/* ---- a case ---- */

static uint8_t  ram[0x10000];
static uint32_t directory;      /* where the table of samples is */
static uint32_t states[10];     /* how often a channel was in each state */
static uint32_t mixed;

static void poke(uint32_t address, uint8_t value)
{
   core[0].poke(address & 0xffff, value);
   core[1].poke(address & 0xffff, value);
}

static void set(uint8_t reg, uint8_t value)
{
   core[0].write(reg, value);
   core[1].write(reg, value);
}

/* The first byte of a block: its volume, how it's predicted, whether it's the
 * last one and if the sound goes on from the start then */
static uint8_t header(void)
{
   uint8_t volume = chance(5) ? 13 + below(3) : chance(60) ? 8 + below(5) : below(13);

   return volume << 4 | below(4) << 2 | (chance(75) ? 0 : chance(60) ? 3 : 1 + below(2));
}

static void make_memory(void)
{
   int i, j;

   for (i = 0; i < 0x10000; i += 4)
   {
      uint32_t value = rnd();

      memcpy(ram + i, &value, 4);
   }
   directory = byte() << 8;
   for (i = 0; i < 64; i++)
   {
      uint32_t at = chance(95) ? 0x200 + below(0xf000) : 0xff00 + byte();
      uint32_t again = at + 9 * below(12);
      uint32_t entry = (directory + 4 * i) & 0xffff;

      ram[entry] = at;
      ram[(entry + 1) & 0xffff] = at >> 8;
      ram[(entry + 2) & 0xffff] = again;
      ram[(entry + 3) & 0xffff] = again >> 8;
      for (j = 0; j < 16; j++)
         ram[(at + 9 * j) & 0xffff] = header();
      if (chance(10)) /* a square wave, as loud as it gets */
         for (j = 0; j < 9 * 16; j++)
            if (j % 9)
               ram[(at + j) & 0xffff] = j & 4 ? 0x77 : 0x88;
   }
}

static uint8_t volume(void)
{
   static const uint8_t edges[] = {0x00, 0x7f, 0x80, 0xff};

   return chance(20) ? edges[below(4)] : chance(75) ? below(0x80) : byte();
}

static uint8_t channels(uint32_t percent)
{
   return chance(percent) ? byte() & byte() : 0;
}

/* Something for a channel to play */
static void set_channel(int channel)
{
   uint32_t reg = channel << 4;
   uint32_t pitch = chance(8) ? below(4) : chance(10) ? 0x3ffc + below(4) : below(chance(70) ? 0x1200 : 0x4000);

   if (chance(70))
   {
      set(reg | 0x00, volume());
      set(reg | 0x01, volume());
   }
   if (chance(80))
   {
      set(reg | 0x02, pitch);
      set(reg | 0x03, pitch >> 8);
   }
   if (chance(70))
      set(reg | 0x04, below(64));
   if (chance(70))
   {
      set(reg | 0x05, chance(75) ? 0x80 | below(8) << 4 | (chance(80) ? 8 + below(8) : below(8)) : byte() & 0x7f);
      set(reg | 0x06, byte());
      set(reg | 0x07, chance(40) ? byte() & 0x7f : 0x80 | below(4) << 5 | (chance(60) ? 16 + below(16) : below(32)));
   }
}

static void set_echo(void)
{
   static const uint8_t taps[] = {0x0f, 0x1f, 0x2f, 0x3f, 0x4f, 0x5f, 0x6f, 0x7f};
   int                  i;

   if (chance(70))
      set(0x4d, channels(85));
   if (chance(50))
      set(0x7d, below(16));
   if (chance(50))
      set(0x0d, volume());
   if (chance(50))
   {
      set(0x2c, volume());
      set(0x3c, volume());
   }
   if (chance(60))
   {
      int kind = below(4);

      for (i = 0; i < 8; i++)
         set(taps[i], kind == 0 ? (i ? 0 : 0x7f) : kind == 1 && i ? 0 : chance(30) ? 0 : byte());
   }
}

static void set_something(void)
{
   switch (below(12))
   {
   case 0:
   case 1:
      set(0x4c, byte()); /* key on */
      break;
   case 2:
      set(0x5c, channels(50)); /* key off */
      break;
   case 3:
      set(0x0c, volume());
      set(0x1c, volume());
      break;
   case 4:
      set(0x2d, channels(40)); /* pitch modulation */
      break;
   case 5:
      set(0x3d, channels(40)); /* noise */
      break;
   case 6:
      set(0x6c, (chance(10) ? byte() & 0xe0 : chance(25) ? 0x20 : 0) | below(32));
      break;
   case 7:
      set_echo();
      break;
   case 8:
      if (chance(10))
         set(0x5d, chance(70) ? directory >> 8 : byte());
      else if (chance(10))
      {
         core[0].reload();
         core[1].reload();
      }
      break;
   case 9:
      set(below(0x80), byte());
      break;
   default:
      set_channel(below(8));
      break;
   }
}

/* Run a case. Returns false if it goes wrong; "last" is the last turn then, or
 * the one to print it for. */
static bool play(uint32_t seed, int turns, int* last, bool print, bool stats)
{
   static const uint32_t rates[] = {32040, 32040, 32000, 44100, 22050};
   int                   t, i;

   rng_state = seed * 2654435761u ^ 0x5bd1e995u;
   if (!rng_state)
      rng_state = 1;
   for (t = 0; t < 8; t++)
      rnd();
   make_memory();
   {
      uint32_t rate = rates[below(5)];
      bool     interpolate = chance(85);

      core[0].start(ram, rate, interpolate);
      core[1].start(ram, rate, interpolate);
   }
   memset(sound, 0, sizeof(sound));
   set(0x5d, directory >> 8);
   set(0x6c, chance(75) ? below(32) : 0x20 | below(32));
   set(0x0c, volume());
   set(0x1c, volume());
   for (i = 0; i < 8; i++)
      set_channel(i);
   set(0x4c, byte());

   for (t = 0; t < turns; t++)
   {
      int32_t samples = 2 * (chance(70) ? 1 + below(40) : 1 + below(SAMPLES / 2));
      int32_t low_pass = chance(10) ? (int32_t) below(0x10000) : 0;

      for (i = below(4); i > 0; i--)
         set_something();
      if (chance(10)) /* new data for the sound that's playing */
         for (i = below(60); i > 0; i--)
            poke(below(0x10000), byte());

      running = 1;
      core[1].mix(sound[1], samples, low_pass);
      running = 0;
      core[0].mix(sound[0], samples, low_pass);
      if (stats)
         for (i = 0; i < 8; i++)
         {
            const char* names[64];
            uint32_t    values[64];

            core[1].channel(i, names, values);
            states[values[0] % 10]++;
            mixed++;
         }
      if (print && t == *last)
      {
         printf("%d samples%s\n", (int) samples, low_pass ? " with the low-pass filter" : "");
         same(true);
         return false;
      }
      if (!print && !same(false))
      {
         *last = t;
         return false;
      }
   }
   return true;
}

int main(int argc, char** argv)
{
   uint32_t seed = 1, cases = 2000, n, failures = 0;
   int      turns = 40, i;
   bool     keep_going = false, stats = false;

   if (argc < 3)
   {
      fprintf(stderr, "usage: mixtest NEW.so REF.so [options]\n");
      return 2;
   }
   for (i = 3; i < argc; i++)
   {
      if (!strcmp(argv[i], "--seed") && i + 1 < argc)
         seed = (uint32_t) strtoul(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--cases") && i + 1 < argc)
         cases = (uint32_t) strtoul(argv[++i], NULL, 0);
      else if (!strcmp(argv[i], "--turns") && i + 1 < argc)
         turns = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--keep-going"))
         keep_going = true;
      else if (!strcmp(argv[i], "--stats"))
         stats = true;
      else
      {
         fprintf(stderr, "mixtest: what is %s?\n", argv[i]);
         return 2;
      }
   }
   signal(SIGALRM, too_long);
   open_core(&core[0], argv[1]);
   open_core(&core[1], argv[2]);

   for (n = 0; n < cases; n++)
   {
      int turn = 0;

      current = seed + n;
      alarm(20);
      if (play(seed + n, turns, &turn, false, stats))
         continue;
      failures++;
      printf("case %u goes wrong in turn %d: ", seed + n, turn);
      play(seed + n, turns, &turn, true, false);
      if (!keep_going)
      {
         n++;
         break;
      }
   }
   if (stats)
   {
      static const char* const names[10] = {
         "silent", "attack", "decay", "sustain", "release", "gain", "up", "up, bent", "down", "down, curved"
      };

      for (i = 0; i < 10; i++)
         printf("%-14s %5.1f%%\n", names[i], mixed ? 100.0 * states[i] / mixed : 0);
   }
   printf("%u cases from %u, %u different\n", n, seed, failures);
   return failures ? 1 : 0;
}
