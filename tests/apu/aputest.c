/*
 * aputest: runs random programs on the sound CPUs of two builds of the core
 * and compares everything after each turn that the main CPU gives them.
 *
 *    aputest NEW.so REF.so [options]
 *
 * NEW.so and REF.so are whole cores built with access.c in them (see run.sh).
 *
 * Options:
 *    --seed N      the first case's number (default 1)
 *    --cases N     how many cases to run (default 20000)
 *    --turns N     how many turns each case has (default 24)
 *    --keep-going  do not stop at the first difference
 *    --trace N     print the last N instructions before a difference
 *                  (default 12): address, code, registers, flags, clock
 *    --stats       print how often each instruction ran
 *
 * A case is 64 KB of memory with a program in it, and what the main CPU does
 * between the turns: it writes to the ports, lines end, timers tick. Any byte
 * is an instruction for this CPU, so a program can't get lost. Some are just
 * random bytes. The others are made of all the instructions, with the
 * operands that matter: the registers from $f0 to $ff, the edges of the pages,
 * the ROM's place at the end, the program itself. And they have the loops in
 * which games wait for a port or a timer.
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

#include "access.h"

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

/* ---- the program ---- */

#define ROOM 0x1000 /* after the memory, see access.c */

static uint8_t  ram[0x10000 + ROOM];
static uint32_t starts[4096]; /* where instructions begin */
static int      count;

/* What follows an instruction:
 *    d a direct page address, D two of them, m a constant and one of them
 *    c a direct page address and a branch, r a branch, i a constant
 *    a an address, b one with the number of a bit, j one to jump to
 *    J one where the address to jump to is, p an address in page $ff */
static const char operands[257] =
   "..dcda.diDbda.a." "r.dcdaadm.dd..aJ" "..dcda.diDbda.cr" "r.dcdaadm.dd..dj"
   "..dcda.diDbda.ap" "r.dcdaadm.dd..aj" "..dcda.diDbda.c." "r.dcdaadm.dd..d."
   "..dcda.diDbdai.m" "r.dcdaadm.dd...." "..dcda.diDbdai.." "r.dcdaadm.dd...."
   "..dcda.diabdai.." "r.dcdaaddddd..c." "..dcda.diabda..." "r.dcdaadddDd..r.";

static int length(uint8_t op)
{
   switch (operands[op])
   {
   case '.':
      return 1;
   case 'd':
   case 'i':
   case 'r':
   case 'p':
      return 2;
   }
   return 3;
}

static uint8_t direct(void)
{
   static const uint8_t edges[] = {0x00, 0xef, 0xf0, 0xff};

   if (chance(35))
      return 0xf0 + below(16);
   if (chance(12))
      return edges[below(4)];
   return byte();
}

static uint32_t somewhere(void)
{
   return count ? starts[below(count)] : below(0x10000);
}

static uint32_t address(void)
{
   static const uint16_t edges[] = {0x0000, 0x00ef, 0x0100, 0x01ff, 0xffbf, 0xffc0, 0xffff};

   switch (below(8))
   {
   case 0:
   case 1:
      return 0xf0 + below(16);
   case 2:
      return 0xffc0 + below(0x40);
   case 3:
      return edges[below(7)];
   case 4:
      return below(0x200);
   case 5:
      return (somewhere() + below(3)) & 0xffff;
   }
   return below(0x10000);
}

/* A branch's offset from "from" to an instruction, if there's one near */
static uint8_t branch(uint32_t from)
{
   int i;

   if (chance(4))
      return byte();
   if (chance(4))
      return 0xfe - below(2);
   for (i = 0; i < 12; i++)
   {
      int32_t offset = (int32_t) (starts[count - 1 - below(count < 24 ? count : 24)] - from);

      if (offset >= -128 && offset < 128)
         return offset;
   }
   return below(12);
}

static uint32_t put(uint32_t at, uint8_t value)
{
   ram[at & 0xffff] = value;
   return at + 1;
}

static uint32_t instruction(uint32_t at, uint8_t op)
{
   uint32_t a;

   if (count < 4096)
      starts[count++] = at & 0xffff;
   at = put(at, op);
   switch (operands[op])
   {
   case 'd':
      return put(at, direct());
   case 'D':
      at = put(at, direct());
      return put(at, direct());
   case 'm':
      at = put(at, byte());
      return put(at, direct());
   case 'i':
      return put(at, chance(30) ? below(4) : byte());
   case 'p':
      return put(at, byte());
   case 'c':
      at = put(at, direct());
      return put(at, branch(at + 1));
   case 'r':
      return put(at, branch(at + 1));
   case 'a':
   case 'J':
      a = address();
      break;
   case 'b':
      a = (address() & 0x1fff) | below(8) << 13;
      break;
   case 'j':
      a = chance(90) ? somewhere() : address();
      break;
   default:
      return at;
   }
   at = put(at, a);
   return put(at, a >> 8);
}

/* A loop that waits for a port or a timer */
static uint32_t wait_loop(uint32_t at)
{
   static const uint8_t reads[][2] = {
      {0xe4, 2}, {0xeb, 2}, {0xf8, 2}, {0x64, 2}, {0x7e, 2}, {0x3e, 2}, {0xe5, 3}, {0xec, 3}, {0xe9, 3}, {0x24, 2}, {0xba, 2}
   };
   static const uint8_t branches[] = {0xf0, 0xd0, 0x10, 0x30, 0x90, 0xb0};
   uint8_t  which = chance(60) ? 0xf4 + below(4) : 0xfd + below(3);
   uint32_t start = at;
   int      i = below(12);

   if (i == 11) /* CBNE dp,rel to itself */
   {
      starts[count < 4096 ? count++ : 4095] = at & 0xffff;
      at = put(at, chance(80) ? 0x2e : 0xde);
      at = put(at, which);
      return put(at, 0xfd);
   }
   starts[count < 4096 ? count++ : 4095] = at & 0xffff;
   at = put(at, reads[i][0]);
   at = put(at, which);
   if (reads[i][1] == 3)
      at = put(at, 0);
   if (chance(30)) /* something in between that doesn't matter, or does */
      at = instruction(at, chance(50) ? 0x64 : chance(50) ? 0x3d : 0x68);
   starts[count < 4096 ? count++ : 4095] = at & 0xffff;
   at = put(at, branches[below(6)]);
   return put(at, start - (at + 1));
}

static void make_program(void)
{
   uint32_t at, size;
   int      i, pieces;

   for (i = 0; i < 0x10000 + ROOM; i += 4)
   {
      uint32_t value = rnd();

      memcpy(ram + i, &value, 4);
   }
   memset(ram + 0x10000 + ROOM - 0x40, 0x2f, 0x40); /* BRA: back into the memory */
   count = 0;
   if (chance(12))
      return;

   pieces = 1 + below(3);
   for (i = 0; i < pieces; i++)
   {
      switch (below(10))
      {
      case 0:
         at = below(0x200); /* the direct pages and the stack */
         break;
      case 1:
         at = 0xff00 + below(0xc0);
         break;
      case 2:
         at = 0xffc0 - below(0x20);
         break;
      default:
         at = 0x200 + below(0xfc00);
         break;
      }
      size = 1 + below(chance(70) ? 24 : 200);
      while (size--)
      {
         uint8_t op;

         if (chance(12))
         {
            at = wait_loop(at);
            continue;
         }
         do
            op = byte();
         while ((op == 0xef || op == 0xff) && chance(90));
         at = instruction(at, op);
      }
      if (chance(80))
      {
         at = put(at, 0x5f);
         size = somewhere();
         at = put(at, size);
         put(at, size >> 8);
      }
   }
   /* the vectors of TCALL and BRK, and the stack */
   for (i = 0xffc0; i < 0xffe0 && chance(95); i += 2)
   {
      at = somewhere();
      ram[i] = at;
      ram[i + 1] = at >> 8;
   }
   for (i = 0x100 + below(2); i < 0x1ff && chance(98); i += 2)
   {
      at = somewhere();
      ram[i] = at;
      ram[i + 1] = at >> 8;
   }
}

static void make_state(AState* state)
{
   static const int32_t clocks[] = {21, 21, 21, 13, 15, 20};

   memset(state, 0, sizeof(*state));
   state->pc = somewhere();
   state->a = byte();
   state->x = chance(30) ? below(4) : byte();
   state->y = chance(30) ? below(4) : byte();
   state->s = chance(15) ? below(4) : chance(10) ? 0xfc + below(4) : byte();
   state->p = byte();
   if (chance(70))
      state->p &= ~0x20;
   state->direct_page = chance(97) ? state->p >> 5 & 1 : chance(50);
   state->wait1 = chance(50) ? -1 : (int32_t) somewhere();
   state->wait2 = chance(50) ? -1 : (int32_t) somewhere();
   state->wait_counter = below(4);
   state->executing = chance(90);
   state->show_rom = chance(50);
   state->timers = below(8);
   state->shutdown = chance(85);
   state->one_cycle = clocks[below(6)];
   state->cycles = (int32_t) below(3000) - 200;
}

/* ---- the two cores ---- */

typedef struct
{
   void (*start)(const uint8_t*, const AState*);
   void (*port)(int, uint8_t);
   void (*look)(void);
   void (*line)(int32_t, int);
   void (*wait_counter)(uint32_t);
   int32_t (*clock)(void);
   bool (*executing)(void);
   void (*run)(int32_t, bool, int32_t, bool);
   void (*jump)(uint32_t);
   const uint8_t* (*code)(uint32_t*);
   int (*values)(const char**, uint32_t*);
   const uint8_t* (*memory)(int, const char**, uint32_t*);
} Core;

static Core     core[2]; /* the new one, and the reference */
static int      running;  /* the one that has its turn */
static uint32_t current;  /* the case */

/* A turn that doesn't end is a difference, too */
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
      fprintf(stderr, "aputest: %s\n", dlerror());
      exit(2);
   }
#define FIND(member) \
   *(void**) &c->member = dlsym(so, "at_" #member); \
   if (!c->member) \
   { \
      fprintf(stderr, "aputest: no at_" #member " in %s\n", file); \
      exit(2); \
   }
   FIND(start)
   FIND(port)
   FIND(look)
   FIND(line)
   FIND(wait_counter)
   FIND(clock)
   FIND(executing)
   FIND(run)
   FIND(jump)
   FIND(code)
   FIND(values)
   FIND(memory)
}

/* Print what's not the same, if "print" is set. Returns true if all is. */
static bool same(bool print)
{
   const char* names[64];
   uint32_t    values[2][64];
   bool        equal = true;
   int         n = core[0].values(names, values[0]);
   int         i, j;

   core[1].values(names, values[1]);
   if (memcmp(values[0], values[1], n * sizeof(uint32_t)))
   {
      equal = false;
      for (i = 0; i < n && print; i++)
         if (values[0][i] != values[1][i])
            printf("  %s: %x, should be %x\n", names[i], values[0][i], values[1][i]);
   }
   for (i = 0;; i++)
   {
      const char*    name;
      uint32_t       size;
      const uint8_t* a = core[0].memory(i, &name, &size);
      const uint8_t* b = core[1].memory(i, &name, &size);
      int            shown = 0;

      if (!a)
         return equal;
      if (!memcmp(a, b, size))
         continue;
      equal = false;
      for (j = 0; j < (int) size && print; j++)
         if (a[j] != b[j] && shown++ < 8)
            printf("  %s at %04x: %02x, should be %02x\n", name, j, a[j], b[j]);
      if (shown > 8)
         printf("  and %d more\n", shown - 8);
   }
}

static uint32_t ran[256];
static bool     stats;

/* Does the turn go on? The callers' rule: if the main CPU waits it ends at the
 * event, and the APU may have skipped the rest of the time. */
static bool goes_on(int32_t last, bool main, int32_t next_event)
{
   return main ? core[1].clock() <= last : core[1].clock() < next_event;
}

/* One turn on both cores */
static bool turn(int32_t last, bool main, int32_t next_event)
{
   if (stats)
   {
      /* One instruction at a time: it's all the same to the reference */
      bool     executing = core[1].executing();
      uint32_t at;

      do
      {
         ran[*core[1].code(&at)]++;
         core[1].run(last, main, next_event, true);
      } while (goes_on(last, main, next_event) && core[1].executing() == executing);
   }
   else
   {
      running = 1;
      core[1].run(last, main, next_event, false);
   }
   running = 0;
   core[0].run(last, main, next_event, false);
   return same(false);
}

/* A turn has gone wrong. Does it go wrong one instruction at a time, too? */
static void single_steps(int32_t last, bool main, int32_t next_event)
{
   bool     executing = core[1].executing();
   uint32_t at;
   int      n = 0;

   do
   {
      uint8_t op = *core[1].code(&at);

      core[1].run(last, main, next_event, true);
      core[0].run(last, main, next_event, true);
      n++;
      if (!same(false))
      {
         printf("instruction %d of the turn goes wrong: %02x at %04x\n", n, op, at);
         return;
      }
   } while (goes_on(last, main, next_event) && core[1].executing() == executing);
   printf("none of the instructions goes wrong alone\n");
}

/* Print the last instructions of the turn, and what's wrong after it */
static void trace(int32_t last, bool main, int32_t next_event, int lines)
{
   static char text[256][128];
   bool        executing = core[1].executing(), more;
   int         n = 0, i;

   do
   {
      const char*    names[64];
      uint32_t       v[64], at;
      const uint8_t* code = core[1].code(&at);
      char*          t = text[n & 255];

      core[1].values(names, v);
      t += sprintf(t, "  %04x: ", at);
      for (i = 0; i < 3; i++)
         t += sprintf(t, i < length(*code) ? "%02x " : "   ", code[i]);
      sprintf(t, " A %02x  Y %02x  X %02x  S %02x  P %02x  clock %d", v[1], v[2], v[3], v[4], v[5], core[1].clock());
      more = !n || (goes_on(last, main, next_event) && core[1].executing() == executing);
      if (more)
         core[1].run(last, main, next_event, true);
      n++;
   } while (more);
   for (i = n > lines ? n - lines : 0; i < n; i++)
      printf("%s\n", text[i & 255]);
   printf("the main CPU %s, the turn goes to %d, the next event is at %d\n", main ? "runs" : "waits", last, next_event);
   core[0].run(last, main, next_event, false);
   same(true);
}

/* ---- a case ---- */

/* Where a case went wrong */
typedef struct
{
   int turn;
   int part; /* it may have two: see below */
} Failure;

enum { COMPARE, STEP, TRACE };

/* Run a case. COMPARE returns false when it goes wrong, and fills in
 * "failure". The other two modes stop there and take a closer look. */
static bool play(uint32_t seed, int turns, int mode, Failure* failure, int lines)
{
   AState state;
   int    t, part;

   rng_state = seed * 2654435761u ^ 0x5bd1e995u;
   if (!rng_state)
      rng_state = 1;
   for (t = 0; t < 8; t++)
      rnd();
   make_program();
   make_state(&state);
   core[0].start(ram, &state);
   core[1].start(ram, &state);

   for (t = 0; t < turns; t++)
   {
      int32_t clock = core[1].clock();
      int32_t cycles = chance(20) ? 0 : below((chance(70) ? 200 : 2000) * state.one_cycle);
      int32_t last = clock + cycles;
      bool    main = chance(85);
      int32_t next_event = main ? last + (int32_t) below(100) : cycles ? last + 1 : last - (int32_t) below(50);

      /* If the APU stops itself, it goes on after that: until some time before
       * "last", or to the event if the main CPU waits for that */
      for (part = 0; part < 2 && (!part || goes_on(last, main, next_event)); part++)
      {
         if (part && main)
            last = core[1].clock() + below(last - core[1].clock() + 1);
         if (mode != COMPARE && failure->turn == t && failure->part == part)
         {
            if (mode == STEP)
               single_steps(last, main, next_event);
            else
               trace(last, main, next_event, lines);
            return false;
         }
         if (!turn(last, main, next_event))
         {
            failure->turn = t;
            failure->part = part;
            return false;
         }
      }

      /* What the main CPU does now */
      if (chance(40))
      {
         int     port = below(4);
         uint8_t value = chance(50) ? below(3) : byte();

         core[0].port(port, value);
         core[1].port(port, value);
      }
      if (chance(40))
      {
         int32_t length_of_line = chance(80) ? 1364 : below(3000);
         int     ticks = below(8);

         core[0].line(length_of_line, ticks);
         core[1].line(length_of_line, ticks);
      }
      if (chance(10))
      {
         core[0].look();
         core[1].look();
      }
      if (chance(25))
      {
         uint32_t value = below(4);

         core[0].wait_counter(value);
         core[1].wait_counter(value);
      }
      if (chance(15))
      {
         uint32_t to = somewhere();

         core[0].jump(to);
         core[1].jump(to);
      }
   }
   return true;
}

int main(int argc, char** argv)
{
   uint32_t seed = 1, cases = 20000, n, failures = 0;
   int      turns = 24, lines = 12, i;
   bool     keep_going = false;

   if (argc < 3)
   {
      fprintf(stderr, "usage: aputest NEW.so REF.so [options]\n");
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
      else if (!strcmp(argv[i], "--trace") && i + 1 < argc)
         lines = atoi(argv[++i]);
      else if (!strcmp(argv[i], "--keep-going"))
         keep_going = true;
      else if (!strcmp(argv[i], "--stats"))
         stats = true;
      else
      {
         fprintf(stderr, "aputest: what is %s?\n", argv[i]);
         return 2;
      }
   }
   signal(SIGALRM, too_long);
   open_core(&core[0], argv[1]);
   open_core(&core[1], argv[2]);

   for (n = 0; n < cases; n++)
   {
      Failure failure;

      current = seed + n;
      alarm(5);
      if (play(seed + n, turns, COMPARE, &failure, 0))
         continue;
      failures++;
      printf("case %u goes wrong in turn %d\n", seed + n, failure.turn);
      play(seed + n, turns, STEP, &failure, 0);
      play(seed + n, turns, TRACE, &failure, lines);
      if (!keep_going)
      {
         n++;
         break;
      }
   }
   if (stats)
      for (i = 0; i < 256; i++)
         printf("%02x %10u%s", i, ran[i], (i & 7) == 7 ? "\n" : "  ");
   printf("%u cases from %u, %u different\n", n, seed, failures);
   return failures ? 1 : 0;
}
