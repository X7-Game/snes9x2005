/* Put in front of the emulator's GSU sources when run.sh builds them for the
 * test: counts how often each entry of the opcode table runs, and how often
 * the recompiler translates it. */
#ifndef GSU_TEST_TRACE_H
#define GSU_TEST_TRACE_H

extern unsigned long long gsu_test_hits[1024];
extern unsigned long long gsu_test_compiled[1024];
#define FX_TRACE(index) (gsu_test_hits[index]++)
#define FX_REC_TRACE(index) (gsu_test_compiled[index]++)

#endif
