#include "../copyright"

#ifndef USE_BLARGG_APU

#ifndef _SPC700_H_
#define _SPC700_H_

#define Carry       1
#define Zero        2
#define Interrupt   4
#define HalfCarry   8
#define BreakFlag  16
#define DirectPageFlag 32
#define Overflow   64
#define Negative  128

#define APUClearCarry() (IAPU._Carry = 0)
#define APUSetCarry() (IAPU._Carry = 1)
#define APUSetInterrupt() (IAPU.Registers.P |= Interrupt)
#define APUClearInterrupt() (IAPU.Registers.P &= ~Interrupt)
#define APUSetHalfCarry() (IAPU.Registers.P |= HalfCarry)
#define APUClearHalfCarry() (IAPU.Registers.P &= ~HalfCarry)
#define APUSetBreak() (IAPU.Registers.P |= BreakFlag)
#define APUClearBreak() (IAPU.Registers.P &= ~BreakFlag)
#define APUSetDirectPage() (IAPU.Registers.P |= DirectPageFlag)
#define APUClearDirectPage() (IAPU.Registers.P &= ~DirectPageFlag)
#define APUSetOverflow() (IAPU._Overflow = 1)
#define APUClearOverflow() (IAPU._Overflow = 0)

#define APUCheckZero() (IAPU._Zero == 0)
#define APUCheckCarry() (IAPU._Carry)
#define APUCheckInterrupt() (IAPU.Registers.P & Interrupt)
#define APUCheckHalfCarry() (IAPU.Registers.P & HalfCarry)
#define APUCheckBreak() (IAPU.Registers.P & BreakFlag)
#define APUCheckDirectPage() (IAPU.Registers.P & DirectPageFlag)
#define APUCheckOverflow() (IAPU._Overflow)
#define APUCheckNegative() (IAPU._Zero & 0x80)

typedef union
{
   struct
   {
#ifdef MSB_FIRST
      uint8_t Y, A;
#else
      uint8_t A, Y;
#endif
   } B;

   uint16_t W;
} YAndA;

typedef struct
{
   uint8_t   P;
   YAndA     YA;
   uint8_t   X;
   uint8_t   S;
   uint16_t  PC;
} SAPURegisters;

/* Needed by ILLUSION OF GAIA */
#define ONE_APU_CYCLE 21

/* The APU is one function if the compiler knows labels as values: apuloop.c.
 * NO_APU_LOOP builds the one with a function for each instruction, spc700.c. */
#if defined(__GNUC__) && !defined(NO_APU_LOOP)
#define APU_LOOP
#endif

/* Run the APU's instructions that begin at "last" or before that: "last" can't
 * be before APU.Cycles. There are two that end this in any case: one that makes
 * the APU stop, so that IAPU.APUExecuting isn't true any more (S9xAPUStopped is
 * the time when it began), and one after which the APU waits just like the main
 * CPU does. Then the clock goes to the next event. */
void S9xAPULoop(int32_t last);
extern int32_t S9xAPUStopped;

#define APU_EXECUTE() \
if (IAPU.APUExecuting) \
    while (APU.Cycles <= CPU.Cycles) \
       S9xAPULoop(CPU.Cycles);

/* The main CPU waits for its next event. The APU has at least one turn. */
#define APU_EXECUTE_TO_EVENT() \
if (IAPU.APUExecuting) \
{ \
    ICPU.CPUExecuting = false; \
    do \
       S9xAPULoop(APU.Cycles < CPU.NextEvent ? CPU.NextEvent - 1 : APU.Cycles); \
    while (APU.Cycles < CPU.NextEvent); \
    ICPU.CPUExecuting = true; \
}

#endif
#endif
