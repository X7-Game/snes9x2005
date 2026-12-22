/* Put in front of the emulator's GSU sources when run.sh builds them for the
 * test: counts how often each entry of the opcode table runs. */
#ifndef GSU_TEST_TRACE_H
#define GSU_TEST_TRACE_H

extern unsigned long long gsu_test_hits[1024];
#define FX_TRACE(index) (gsu_test_hits[index]++)

#endif
