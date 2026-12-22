#include "../copyright"

#include "fxemu.h"
#include "fxinst.h"
#include "fxrec.h"
#include <string.h>
#include <retro_inline.h>

extern FxRegs_s GSU;

/*
 * The GSU (Super FX) interpreter.
 *
 * Every instruction lives in the one function below. While it runs, the
 * parts of the GSU state that nearly every instruction touches (the status
 * flags, the source and destination register pointers, the pipeline byte,
 * the bank pointers, ...) are local variables, so the compiler keeps them
 * in CPU registers; they are copied back to the GSU structure when the run
 * ends. An instruction is reached with a jump through a table, not with a
 * function call, and each instruction ends by fetching and jumping to the
 * next one.
 *
 * The table is indexed by the two ALT flags and the opcode byte, as in the
 * original Snes9x interpreter, and the instructions themselves follow the
 * original line by line: statement order matters wherever the source or
 * destination register can be R14 or R15. tests/gsu/ runs this interpreter
 * against a copy of the original on random programs.
 *
 * Codes used:
 *
 * rn   = a GSU register (r0 - r15)
 * #n   = 4 bit immediate value
 * #pp  = 8 bit immediate value
 * (yy) = 8 bit word address (0x0000 - 0x01fe)
 * #xx  = 16 bit immediate value
 * (xx) = 16 bit address (0x0000 - 0xffff)
 */

/* Every opcode's instruction, for each of the four ALT flag settings
 * (the original interpreter's table, name for name) */
#define FX_OPCODES(X) \
   /* ALT0 */ \
   /* 00 */ X(stop) X(nop) X(cache) X(lsr) X(rol) X(bra) X(bge) X(blt) \
   /* 08 */ X(bne) X(beq) X(bpl) X(bmi) X(bcc) X(bcs) X(bvc) X(bvs) \
   /* 10 */ X(to_r0) X(to_r1) X(to_r2) X(to_r3) X(to_r4) X(to_r5) X(to_r6) X(to_r7) \
   /* 18 */ X(to_r8) X(to_r9) X(to_r10) X(to_r11) X(to_r12) X(to_r13) X(to_r14) X(to_r15) \
   /* 20 */ X(with_r0) X(with_r1) X(with_r2) X(with_r3) X(with_r4) X(with_r5) X(with_r6) X(with_r7) \
   /* 28 */ X(with_r8) X(with_r9) X(with_r10) X(with_r11) X(with_r12) X(with_r13) X(with_r14) X(with_r15) \
   /* 30 */ X(stw_r0) X(stw_r1) X(stw_r2) X(stw_r3) X(stw_r4) X(stw_r5) X(stw_r6) X(stw_r7) \
   /* 38 */ X(stw_r8) X(stw_r9) X(stw_r10) X(stw_r11) X(loop) X(alt1) X(alt2) X(alt3) \
   /* 40 */ X(ldw_r0) X(ldw_r1) X(ldw_r2) X(ldw_r3) X(ldw_r4) X(ldw_r5) X(ldw_r6) X(ldw_r7) \
   /* 48 */ X(ldw_r8) X(ldw_r9) X(ldw_r10) X(ldw_r11) X(plot_2bit) X(swap) X(color) X(not) \
   /* 50 */ X(add_r0) X(add_r1) X(add_r2) X(add_r3) X(add_r4) X(add_r5) X(add_r6) X(add_r7) \
   /* 58 */ X(add_r8) X(add_r9) X(add_r10) X(add_r11) X(add_r12) X(add_r13) X(add_r14) X(add_r15) \
   /* 60 */ X(sub_r0) X(sub_r1) X(sub_r2) X(sub_r3) X(sub_r4) X(sub_r5) X(sub_r6) X(sub_r7) \
   /* 68 */ X(sub_r8) X(sub_r9) X(sub_r10) X(sub_r11) X(sub_r12) X(sub_r13) X(sub_r14) X(sub_r15) \
   /* 70 */ X(merge) X(and_r1) X(and_r2) X(and_r3) X(and_r4) X(and_r5) X(and_r6) X(and_r7) \
   /* 78 */ X(and_r8) X(and_r9) X(and_r10) X(and_r11) X(and_r12) X(and_r13) X(and_r14) X(and_r15) \
   /* 80 */ X(mult_r0) X(mult_r1) X(mult_r2) X(mult_r3) X(mult_r4) X(mult_r5) X(mult_r6) X(mult_r7) \
   /* 88 */ X(mult_r8) X(mult_r9) X(mult_r10) X(mult_r11) X(mult_r12) X(mult_r13) X(mult_r14) X(mult_r15) \
   /* 90 */ X(sbk) X(link_i1) X(link_i2) X(link_i3) X(link_i4) X(sex) X(asr) X(ror) \
   /* 98 */ X(jmp_r8) X(jmp_r9) X(jmp_r10) X(jmp_r11) X(jmp_r12) X(jmp_r13) X(lob) X(fmult) \
   /* a0 */ X(ibt_r0) X(ibt_r1) X(ibt_r2) X(ibt_r3) X(ibt_r4) X(ibt_r5) X(ibt_r6) X(ibt_r7) \
   /* a8 */ X(ibt_r8) X(ibt_r9) X(ibt_r10) X(ibt_r11) X(ibt_r12) X(ibt_r13) X(ibt_r14) X(ibt_r15) \
   /* b0 */ X(from_r0) X(from_r1) X(from_r2) X(from_r3) X(from_r4) X(from_r5) X(from_r6) X(from_r7) \
   /* b8 */ X(from_r8) X(from_r9) X(from_r10) X(from_r11) X(from_r12) X(from_r13) X(from_r14) X(from_r15) \
   /* c0 */ X(hib) X(or_r1) X(or_r2) X(or_r3) X(or_r4) X(or_r5) X(or_r6) X(or_r7) \
   /* c8 */ X(or_r8) X(or_r9) X(or_r10) X(or_r11) X(or_r12) X(or_r13) X(or_r14) X(or_r15) \
   /* d0 */ X(inc_r0) X(inc_r1) X(inc_r2) X(inc_r3) X(inc_r4) X(inc_r5) X(inc_r6) X(inc_r7) \
   /* d8 */ X(inc_r8) X(inc_r9) X(inc_r10) X(inc_r11) X(inc_r12) X(inc_r13) X(inc_r14) X(getc) \
   /* e0 */ X(dec_r0) X(dec_r1) X(dec_r2) X(dec_r3) X(dec_r4) X(dec_r5) X(dec_r6) X(dec_r7) \
   /* e8 */ X(dec_r8) X(dec_r9) X(dec_r10) X(dec_r11) X(dec_r12) X(dec_r13) X(dec_r14) X(getb) \
   /* f0 */ X(iwt_r0) X(iwt_r1) X(iwt_r2) X(iwt_r3) X(iwt_r4) X(iwt_r5) X(iwt_r6) X(iwt_r7) \
   /* f8 */ X(iwt_r8) X(iwt_r9) X(iwt_r10) X(iwt_r11) X(iwt_r12) X(iwt_r13) X(iwt_r14) X(iwt_r15) \
   /* ALT1 */ \
   /* 00 */ X(stop) X(nop) X(cache) X(lsr) X(rol) X(bra) X(bge) X(blt) \
   /* 08 */ X(bne) X(beq) X(bpl) X(bmi) X(bcc) X(bcs) X(bvc) X(bvs) \
   /* 10 */ X(to_r0) X(to_r1) X(to_r2) X(to_r3) X(to_r4) X(to_r5) X(to_r6) X(to_r7) \
   /* 18 */ X(to_r8) X(to_r9) X(to_r10) X(to_r11) X(to_r12) X(to_r13) X(to_r14) X(to_r15) \
   /* 20 */ X(with_r0) X(with_r1) X(with_r2) X(with_r3) X(with_r4) X(with_r5) X(with_r6) X(with_r7) \
   /* 28 */ X(with_r8) X(with_r9) X(with_r10) X(with_r11) X(with_r12) X(with_r13) X(with_r14) X(with_r15) \
   /* 30 */ X(stb_r0) X(stb_r1) X(stb_r2) X(stb_r3) X(stb_r4) X(stb_r5) X(stb_r6) X(stb_r7) \
   /* 38 */ X(stb_r8) X(stb_r9) X(stb_r10) X(stb_r11) X(loop) X(alt1) X(alt2) X(alt3) \
   /* 40 */ X(ldb_r0) X(ldb_r1) X(ldb_r2) X(ldb_r3) X(ldb_r4) X(ldb_r5) X(ldb_r6) X(ldb_r7) \
   /* 48 */ X(ldb_r8) X(ldb_r9) X(ldb_r10) X(ldb_r11) X(rpix_2bit) X(swap) X(cmode) X(not) \
   /* 50 */ X(adc_r0) X(adc_r1) X(adc_r2) X(adc_r3) X(adc_r4) X(adc_r5) X(adc_r6) X(adc_r7) \
   /* 58 */ X(adc_r8) X(adc_r9) X(adc_r10) X(adc_r11) X(adc_r12) X(adc_r13) X(adc_r14) X(adc_r15) \
   /* 60 */ X(sbc_r0) X(sbc_r1) X(sbc_r2) X(sbc_r3) X(sbc_r4) X(sbc_r5) X(sbc_r6) X(sbc_r7) \
   /* 68 */ X(sbc_r8) X(sbc_r9) X(sbc_r10) X(sbc_r11) X(sbc_r12) X(sbc_r13) X(sbc_r14) X(sbc_r15) \
   /* 70 */ X(merge) X(bic_r1) X(bic_r2) X(bic_r3) X(bic_r4) X(bic_r5) X(bic_r6) X(bic_r7) \
   /* 78 */ X(bic_r8) X(bic_r9) X(bic_r10) X(bic_r11) X(bic_r12) X(bic_r13) X(bic_r14) X(bic_r15) \
   /* 80 */ X(umult_r0) X(umult_r1) X(umult_r2) X(umult_r3) X(umult_r4) X(umult_r5) X(umult_r6) X(umult_r7) \
   /* 88 */ X(umult_r8) X(umult_r9) X(umult_r10) X(umult_r11) X(umult_r12) X(umult_r13) X(umult_r14) X(umult_r15) \
   /* 90 */ X(sbk) X(link_i1) X(link_i2) X(link_i3) X(link_i4) X(sex) X(div2) X(ror) \
   /* 98 */ X(ljmp_r8) X(ljmp_r9) X(ljmp_r10) X(ljmp_r11) X(ljmp_r12) X(ljmp_r13) X(lob) X(lmult) \
   /* a0 */ X(lms_r0) X(lms_r1) X(lms_r2) X(lms_r3) X(lms_r4) X(lms_r5) X(lms_r6) X(lms_r7) \
   /* a8 */ X(lms_r8) X(lms_r9) X(lms_r10) X(lms_r11) X(lms_r12) X(lms_r13) X(lms_r14) X(lms_r15) \
   /* b0 */ X(from_r0) X(from_r1) X(from_r2) X(from_r3) X(from_r4) X(from_r5) X(from_r6) X(from_r7) \
   /* b8 */ X(from_r8) X(from_r9) X(from_r10) X(from_r11) X(from_r12) X(from_r13) X(from_r14) X(from_r15) \
   /* c0 */ X(hib) X(xor_r1) X(xor_r2) X(xor_r3) X(xor_r4) X(xor_r5) X(xor_r6) X(xor_r7) \
   /* c8 */ X(xor_r8) X(xor_r9) X(xor_r10) X(xor_r11) X(xor_r12) X(xor_r13) X(xor_r14) X(xor_r15) \
   /* d0 */ X(inc_r0) X(inc_r1) X(inc_r2) X(inc_r3) X(inc_r4) X(inc_r5) X(inc_r6) X(inc_r7) \
   /* d8 */ X(inc_r8) X(inc_r9) X(inc_r10) X(inc_r11) X(inc_r12) X(inc_r13) X(inc_r14) X(getc) \
   /* e0 */ X(dec_r0) X(dec_r1) X(dec_r2) X(dec_r3) X(dec_r4) X(dec_r5) X(dec_r6) X(dec_r7) \
   /* e8 */ X(dec_r8) X(dec_r9) X(dec_r10) X(dec_r11) X(dec_r12) X(dec_r13) X(dec_r14) X(getbh) \
   /* f0 */ X(lm_r0) X(lm_r1) X(lm_r2) X(lm_r3) X(lm_r4) X(lm_r5) X(lm_r6) X(lm_r7) \
   /* f8 */ X(lm_r8) X(lm_r9) X(lm_r10) X(lm_r11) X(lm_r12) X(lm_r13) X(lm_r14) X(lm_r15) \
   /* ALT2 */ \
   /* 00 */ X(stop) X(nop) X(cache) X(lsr) X(rol) X(bra) X(bge) X(blt) \
   /* 08 */ X(bne) X(beq) X(bpl) X(bmi) X(bcc) X(bcs) X(bvc) X(bvs) \
   /* 10 */ X(to_r0) X(to_r1) X(to_r2) X(to_r3) X(to_r4) X(to_r5) X(to_r6) X(to_r7) \
   /* 18 */ X(to_r8) X(to_r9) X(to_r10) X(to_r11) X(to_r12) X(to_r13) X(to_r14) X(to_r15) \
   /* 20 */ X(with_r0) X(with_r1) X(with_r2) X(with_r3) X(with_r4) X(with_r5) X(with_r6) X(with_r7) \
   /* 28 */ X(with_r8) X(with_r9) X(with_r10) X(with_r11) X(with_r12) X(with_r13) X(with_r14) X(with_r15) \
   /* 30 */ X(stw_r0) X(stw_r1) X(stw_r2) X(stw_r3) X(stw_r4) X(stw_r5) X(stw_r6) X(stw_r7) \
   /* 38 */ X(stw_r8) X(stw_r9) X(stw_r10) X(stw_r11) X(loop) X(alt1) X(alt2) X(alt3) \
   /* 40 */ X(ldw_r0) X(ldw_r1) X(ldw_r2) X(ldw_r3) X(ldw_r4) X(ldw_r5) X(ldw_r6) X(ldw_r7) \
   /* 48 */ X(ldw_r8) X(ldw_r9) X(ldw_r10) X(ldw_r11) X(plot_2bit) X(swap) X(color) X(not) \
   /* 50 */ X(add_i0) X(add_i1) X(add_i2) X(add_i3) X(add_i4) X(add_i5) X(add_i6) X(add_i7) \
   /* 58 */ X(add_i8) X(add_i9) X(add_i10) X(add_i11) X(add_i12) X(add_i13) X(add_i14) X(add_i15) \
   /* 60 */ X(sub_i0) X(sub_i1) X(sub_i2) X(sub_i3) X(sub_i4) X(sub_i5) X(sub_i6) X(sub_i7) \
   /* 68 */ X(sub_i8) X(sub_i9) X(sub_i10) X(sub_i11) X(sub_i12) X(sub_i13) X(sub_i14) X(sub_i15) \
   /* 70 */ X(merge) X(and_i1) X(and_i2) X(and_i3) X(and_i4) X(and_i5) X(and_i6) X(and_i7) \
   /* 78 */ X(and_i8) X(and_i9) X(and_i10) X(and_i11) X(and_i12) X(and_i13) X(and_i14) X(and_i15) \
   /* 80 */ X(mult_i0) X(mult_i1) X(mult_i2) X(mult_i3) X(mult_i4) X(mult_i5) X(mult_i6) X(mult_i7) \
   /* 88 */ X(mult_i8) X(mult_i9) X(mult_i10) X(mult_i11) X(mult_i12) X(mult_i13) X(mult_i14) X(mult_i15) \
   /* 90 */ X(sbk) X(link_i1) X(link_i2) X(link_i3) X(link_i4) X(sex) X(asr) X(ror) \
   /* 98 */ X(jmp_r8) X(jmp_r9) X(jmp_r10) X(jmp_r11) X(jmp_r12) X(jmp_r13) X(lob) X(fmult) \
   /* a0 */ X(sms_r0) X(sms_r1) X(sms_r2) X(sms_r3) X(sms_r4) X(sms_r5) X(sms_r6) X(sms_r7) \
   /* a8 */ X(sms_r8) X(sms_r9) X(sms_r10) X(sms_r11) X(sms_r12) X(sms_r13) X(sms_r14) X(sms_r15) \
   /* b0 */ X(from_r0) X(from_r1) X(from_r2) X(from_r3) X(from_r4) X(from_r5) X(from_r6) X(from_r7) \
   /* b8 */ X(from_r8) X(from_r9) X(from_r10) X(from_r11) X(from_r12) X(from_r13) X(from_r14) X(from_r15) \
   /* c0 */ X(hib) X(or_i1) X(or_i2) X(or_i3) X(or_i4) X(or_i5) X(or_i6) X(or_i7) \
   /* c8 */ X(or_i8) X(or_i9) X(or_i10) X(or_i11) X(or_i12) X(or_i13) X(or_i14) X(or_i15) \
   /* d0 */ X(inc_r0) X(inc_r1) X(inc_r2) X(inc_r3) X(inc_r4) X(inc_r5) X(inc_r6) X(inc_r7) \
   /* d8 */ X(inc_r8) X(inc_r9) X(inc_r10) X(inc_r11) X(inc_r12) X(inc_r13) X(inc_r14) X(ramb) \
   /* e0 */ X(dec_r0) X(dec_r1) X(dec_r2) X(dec_r3) X(dec_r4) X(dec_r5) X(dec_r6) X(dec_r7) \
   /* e8 */ X(dec_r8) X(dec_r9) X(dec_r10) X(dec_r11) X(dec_r12) X(dec_r13) X(dec_r14) X(getbl) \
   /* f0 */ X(sm_r0) X(sm_r1) X(sm_r2) X(sm_r3) X(sm_r4) X(sm_r5) X(sm_r6) X(sm_r7) \
   /* f8 */ X(sm_r8) X(sm_r9) X(sm_r10) X(sm_r11) X(sm_r12) X(sm_r13) X(sm_r14) X(sm_r15) \
   /* ALT3 */ \
   /* 00 */ X(stop) X(nop) X(cache) X(lsr) X(rol) X(bra) X(bge) X(blt) \
   /* 08 */ X(bne) X(beq) X(bpl) X(bmi) X(bcc) X(bcs) X(bvc) X(bvs) \
   /* 10 */ X(to_r0) X(to_r1) X(to_r2) X(to_r3) X(to_r4) X(to_r5) X(to_r6) X(to_r7) \
   /* 18 */ X(to_r8) X(to_r9) X(to_r10) X(to_r11) X(to_r12) X(to_r13) X(to_r14) X(to_r15) \
   /* 20 */ X(with_r0) X(with_r1) X(with_r2) X(with_r3) X(with_r4) X(with_r5) X(with_r6) X(with_r7) \
   /* 28 */ X(with_r8) X(with_r9) X(with_r10) X(with_r11) X(with_r12) X(with_r13) X(with_r14) X(with_r15) \
   /* 30 */ X(stb_r0) X(stb_r1) X(stb_r2) X(stb_r3) X(stb_r4) X(stb_r5) X(stb_r6) X(stb_r7) \
   /* 38 */ X(stb_r8) X(stb_r9) X(stb_r10) X(stb_r11) X(loop) X(alt1) X(alt2) X(alt3) \
   /* 40 */ X(ldb_r0) X(ldb_r1) X(ldb_r2) X(ldb_r3) X(ldb_r4) X(ldb_r5) X(ldb_r6) X(ldb_r7) \
   /* 48 */ X(ldb_r8) X(ldb_r9) X(ldb_r10) X(ldb_r11) X(rpix_2bit) X(swap) X(cmode) X(not) \
   /* 50 */ X(adc_i0) X(adc_i1) X(adc_i2) X(adc_i3) X(adc_i4) X(adc_i5) X(adc_i6) X(adc_i7) \
   /* 58 */ X(adc_i8) X(adc_i9) X(adc_i10) X(adc_i11) X(adc_i12) X(adc_i13) X(adc_i14) X(adc_i15) \
   /* 60 */ X(cmp_r0) X(cmp_r1) X(cmp_r2) X(cmp_r3) X(cmp_r4) X(cmp_r5) X(cmp_r6) X(cmp_r7) \
   /* 68 */ X(cmp_r8) X(cmp_r9) X(cmp_r10) X(cmp_r11) X(cmp_r12) X(cmp_r13) X(cmp_r14) X(cmp_r15) \
   /* 70 */ X(merge) X(bic_i1) X(bic_i2) X(bic_i3) X(bic_i4) X(bic_i5) X(bic_i6) X(bic_i7) \
   /* 78 */ X(bic_i8) X(bic_i9) X(bic_i10) X(bic_i11) X(bic_i12) X(bic_i13) X(bic_i14) X(bic_i15) \
   /* 80 */ X(umult_i0) X(umult_i1) X(umult_i2) X(umult_i3) X(umult_i4) X(umult_i5) X(umult_i6) X(umult_i7) \
   /* 88 */ X(umult_i8) X(umult_i9) X(umult_i10) X(umult_i11) X(umult_i12) X(umult_i13) X(umult_i14) X(umult_i15) \
   /* 90 */ X(sbk) X(link_i1) X(link_i2) X(link_i3) X(link_i4) X(sex) X(div2) X(ror) \
   /* 98 */ X(ljmp_r8) X(ljmp_r9) X(ljmp_r10) X(ljmp_r11) X(ljmp_r12) X(ljmp_r13) X(lob) X(lmult) \
   /* a0 */ X(lms_r0) X(lms_r1) X(lms_r2) X(lms_r3) X(lms_r4) X(lms_r5) X(lms_r6) X(lms_r7) \
   /* a8 */ X(lms_r8) X(lms_r9) X(lms_r10) X(lms_r11) X(lms_r12) X(lms_r13) X(lms_r14) X(lms_r15) \
   /* b0 */ X(from_r0) X(from_r1) X(from_r2) X(from_r3) X(from_r4) X(from_r5) X(from_r6) X(from_r7) \
   /* b8 */ X(from_r8) X(from_r9) X(from_r10) X(from_r11) X(from_r12) X(from_r13) X(from_r14) X(from_r15) \
   /* c0 */ X(hib) X(xor_i1) X(xor_i2) X(xor_i3) X(xor_i4) X(xor_i5) X(xor_i6) X(xor_i7) \
   /* c8 */ X(xor_i8) X(xor_i9) X(xor_i10) X(xor_i11) X(xor_i12) X(xor_i13) X(xor_i14) X(xor_i15) \
   /* d0 */ X(inc_r0) X(inc_r1) X(inc_r2) X(inc_r3) X(inc_r4) X(inc_r5) X(inc_r6) X(inc_r7) \
   /* d8 */ X(inc_r8) X(inc_r9) X(inc_r10) X(inc_r11) X(inc_r12) X(inc_r13) X(inc_r14) X(romb) \
   /* e0 */ X(dec_r0) X(dec_r1) X(dec_r2) X(dec_r3) X(dec_r4) X(dec_r5) X(dec_r6) X(dec_r7) \
   /* e8 */ X(dec_r8) X(dec_r9) X(dec_r10) X(dec_r11) X(dec_r12) X(dec_r13) X(dec_r14) X(getbs) \
   /* f0 */ X(lm_r0) X(lm_r1) X(lm_r2) X(lm_r3) X(lm_r4) X(lm_r5) X(lm_r6) X(lm_r7) \
   /* f8 */ X(lm_r8) X(lm_r9) X(lm_r10) X(lm_r11) X(lm_r12) X(lm_r13) X(lm_r14) X(lm_r15)

/* Each instruction once */
#define FX_HANDLERS(X) \
   X(stop) X(nop) X(cache) X(lsr) X(rol) X(bra) X(bge) X(blt) \
   X(bne) X(beq) X(bpl) X(bmi) X(bcc) X(bcs) X(bvc) X(bvs) \
   X(to_r0) X(to_r1) X(to_r2) X(to_r3) X(to_r4) X(to_r5) X(to_r6) X(to_r7) \
   X(to_r8) X(to_r9) X(to_r10) X(to_r11) X(to_r12) X(to_r13) X(to_r14) X(to_r15) \
   X(with_r0) X(with_r1) X(with_r2) X(with_r3) X(with_r4) X(with_r5) X(with_r6) X(with_r7) \
   X(with_r8) X(with_r9) X(with_r10) X(with_r11) X(with_r12) X(with_r13) X(with_r14) X(with_r15) \
   X(stw_r0) X(stw_r1) X(stw_r2) X(stw_r3) X(stw_r4) X(stw_r5) X(stw_r6) X(stw_r7) \
   X(stw_r8) X(stw_r9) X(stw_r10) X(stw_r11) X(loop) X(alt1) X(alt2) X(alt3) \
   X(ldw_r0) X(ldw_r1) X(ldw_r2) X(ldw_r3) X(ldw_r4) X(ldw_r5) X(ldw_r6) X(ldw_r7) \
   X(ldw_r8) X(ldw_r9) X(ldw_r10) X(ldw_r11) X(plot_2bit) X(swap) X(color) X(not) \
   X(add_r0) X(add_r1) X(add_r2) X(add_r3) X(add_r4) X(add_r5) X(add_r6) X(add_r7) \
   X(add_r8) X(add_r9) X(add_r10) X(add_r11) X(add_r12) X(add_r13) X(add_r14) X(add_r15) \
   X(sub_r0) X(sub_r1) X(sub_r2) X(sub_r3) X(sub_r4) X(sub_r5) X(sub_r6) X(sub_r7) \
   X(sub_r8) X(sub_r9) X(sub_r10) X(sub_r11) X(sub_r12) X(sub_r13) X(sub_r14) X(sub_r15) \
   X(merge) X(and_r1) X(and_r2) X(and_r3) X(and_r4) X(and_r5) X(and_r6) X(and_r7) \
   X(and_r8) X(and_r9) X(and_r10) X(and_r11) X(and_r12) X(and_r13) X(and_r14) X(and_r15) \
   X(mult_r0) X(mult_r1) X(mult_r2) X(mult_r3) X(mult_r4) X(mult_r5) X(mult_r6) X(mult_r7) \
   X(mult_r8) X(mult_r9) X(mult_r10) X(mult_r11) X(mult_r12) X(mult_r13) X(mult_r14) X(mult_r15) \
   X(sbk) X(link_i1) X(link_i2) X(link_i3) X(link_i4) X(sex) X(asr) X(ror) \
   X(jmp_r8) X(jmp_r9) X(jmp_r10) X(jmp_r11) X(jmp_r12) X(jmp_r13) X(lob) X(fmult) \
   X(ibt_r0) X(ibt_r1) X(ibt_r2) X(ibt_r3) X(ibt_r4) X(ibt_r5) X(ibt_r6) X(ibt_r7) \
   X(ibt_r8) X(ibt_r9) X(ibt_r10) X(ibt_r11) X(ibt_r12) X(ibt_r13) X(ibt_r14) X(ibt_r15) \
   X(from_r0) X(from_r1) X(from_r2) X(from_r3) X(from_r4) X(from_r5) X(from_r6) X(from_r7) \
   X(from_r8) X(from_r9) X(from_r10) X(from_r11) X(from_r12) X(from_r13) X(from_r14) X(from_r15) \
   X(hib) X(or_r1) X(or_r2) X(or_r3) X(or_r4) X(or_r5) X(or_r6) X(or_r7) \
   X(or_r8) X(or_r9) X(or_r10) X(or_r11) X(or_r12) X(or_r13) X(or_r14) X(or_r15) \
   X(inc_r0) X(inc_r1) X(inc_r2) X(inc_r3) X(inc_r4) X(inc_r5) X(inc_r6) X(inc_r7) \
   X(inc_r8) X(inc_r9) X(inc_r10) X(inc_r11) X(inc_r12) X(inc_r13) X(inc_r14) X(getc) \
   X(dec_r0) X(dec_r1) X(dec_r2) X(dec_r3) X(dec_r4) X(dec_r5) X(dec_r6) X(dec_r7) \
   X(dec_r8) X(dec_r9) X(dec_r10) X(dec_r11) X(dec_r12) X(dec_r13) X(dec_r14) X(getb) \
   X(iwt_r0) X(iwt_r1) X(iwt_r2) X(iwt_r3) X(iwt_r4) X(iwt_r5) X(iwt_r6) X(iwt_r7) \
   X(iwt_r8) X(iwt_r9) X(iwt_r10) X(iwt_r11) X(iwt_r12) X(iwt_r13) X(iwt_r14) X(iwt_r15) \
   X(stb_r0) X(stb_r1) X(stb_r2) X(stb_r3) X(stb_r4) X(stb_r5) X(stb_r6) X(stb_r7) \
   X(stb_r8) X(stb_r9) X(stb_r10) X(stb_r11) X(ldb_r0) X(ldb_r1) X(ldb_r2) X(ldb_r3) \
   X(ldb_r4) X(ldb_r5) X(ldb_r6) X(ldb_r7) X(ldb_r8) X(ldb_r9) X(ldb_r10) X(ldb_r11) \
   X(rpix_2bit) X(cmode) X(adc_r0) X(adc_r1) X(adc_r2) X(adc_r3) X(adc_r4) X(adc_r5) \
   X(adc_r6) X(adc_r7) X(adc_r8) X(adc_r9) X(adc_r10) X(adc_r11) X(adc_r12) X(adc_r13) \
   X(adc_r14) X(adc_r15) X(sbc_r0) X(sbc_r1) X(sbc_r2) X(sbc_r3) X(sbc_r4) X(sbc_r5) \
   X(sbc_r6) X(sbc_r7) X(sbc_r8) X(sbc_r9) X(sbc_r10) X(sbc_r11) X(sbc_r12) X(sbc_r13) \
   X(sbc_r14) X(sbc_r15) X(bic_r1) X(bic_r2) X(bic_r3) X(bic_r4) X(bic_r5) X(bic_r6) \
   X(bic_r7) X(bic_r8) X(bic_r9) X(bic_r10) X(bic_r11) X(bic_r12) X(bic_r13) X(bic_r14) \
   X(bic_r15) X(umult_r0) X(umult_r1) X(umult_r2) X(umult_r3) X(umult_r4) X(umult_r5) X(umult_r6) \
   X(umult_r7) X(umult_r8) X(umult_r9) X(umult_r10) X(umult_r11) X(umult_r12) X(umult_r13) X(umult_r14) \
   X(umult_r15) X(div2) X(ljmp_r8) X(ljmp_r9) X(ljmp_r10) X(ljmp_r11) X(ljmp_r12) X(ljmp_r13) \
   X(lmult) X(lms_r0) X(lms_r1) X(lms_r2) X(lms_r3) X(lms_r4) X(lms_r5) X(lms_r6) \
   X(lms_r7) X(lms_r8) X(lms_r9) X(lms_r10) X(lms_r11) X(lms_r12) X(lms_r13) X(lms_r14) \
   X(lms_r15) X(xor_r1) X(xor_r2) X(xor_r3) X(xor_r4) X(xor_r5) X(xor_r6) X(xor_r7) \
   X(xor_r8) X(xor_r9) X(xor_r10) X(xor_r11) X(xor_r12) X(xor_r13) X(xor_r14) X(xor_r15) \
   X(getbh) X(lm_r0) X(lm_r1) X(lm_r2) X(lm_r3) X(lm_r4) X(lm_r5) X(lm_r6) \
   X(lm_r7) X(lm_r8) X(lm_r9) X(lm_r10) X(lm_r11) X(lm_r12) X(lm_r13) X(lm_r14) \
   X(lm_r15) X(add_i0) X(add_i1) X(add_i2) X(add_i3) X(add_i4) X(add_i5) X(add_i6) \
   X(add_i7) X(add_i8) X(add_i9) X(add_i10) X(add_i11) X(add_i12) X(add_i13) X(add_i14) \
   X(add_i15) X(sub_i0) X(sub_i1) X(sub_i2) X(sub_i3) X(sub_i4) X(sub_i5) X(sub_i6) \
   X(sub_i7) X(sub_i8) X(sub_i9) X(sub_i10) X(sub_i11) X(sub_i12) X(sub_i13) X(sub_i14) \
   X(sub_i15) X(and_i1) X(and_i2) X(and_i3) X(and_i4) X(and_i5) X(and_i6) X(and_i7) \
   X(and_i8) X(and_i9) X(and_i10) X(and_i11) X(and_i12) X(and_i13) X(and_i14) X(and_i15) \
   X(mult_i0) X(mult_i1) X(mult_i2) X(mult_i3) X(mult_i4) X(mult_i5) X(mult_i6) X(mult_i7) \
   X(mult_i8) X(mult_i9) X(mult_i10) X(mult_i11) X(mult_i12) X(mult_i13) X(mult_i14) X(mult_i15) \
   X(sms_r0) X(sms_r1) X(sms_r2) X(sms_r3) X(sms_r4) X(sms_r5) X(sms_r6) X(sms_r7) \
   X(sms_r8) X(sms_r9) X(sms_r10) X(sms_r11) X(sms_r12) X(sms_r13) X(sms_r14) X(sms_r15) \
   X(or_i1) X(or_i2) X(or_i3) X(or_i4) X(or_i5) X(or_i6) X(or_i7) X(or_i8) \
   X(or_i9) X(or_i10) X(or_i11) X(or_i12) X(or_i13) X(or_i14) X(or_i15) X(ramb) \
   X(getbl) X(sm_r0) X(sm_r1) X(sm_r2) X(sm_r3) X(sm_r4) X(sm_r5) X(sm_r6) \
   X(sm_r7) X(sm_r8) X(sm_r9) X(sm_r10) X(sm_r11) X(sm_r12) X(sm_r13) X(sm_r14) \
   X(sm_r15) X(adc_i0) X(adc_i1) X(adc_i2) X(adc_i3) X(adc_i4) X(adc_i5) X(adc_i6) \
   X(adc_i7) X(adc_i8) X(adc_i9) X(adc_i10) X(adc_i11) X(adc_i12) X(adc_i13) X(adc_i14) \
   X(adc_i15) X(cmp_r0) X(cmp_r1) X(cmp_r2) X(cmp_r3) X(cmp_r4) X(cmp_r5) X(cmp_r6) \
   X(cmp_r7) X(cmp_r8) X(cmp_r9) X(cmp_r10) X(cmp_r11) X(cmp_r12) X(cmp_r13) X(cmp_r14) \
   X(cmp_r15) X(bic_i1) X(bic_i2) X(bic_i3) X(bic_i4) X(bic_i5) X(bic_i6) X(bic_i7) \
   X(bic_i8) X(bic_i9) X(bic_i10) X(bic_i11) X(bic_i12) X(bic_i13) X(bic_i14) X(bic_i15) \
   X(umult_i0) X(umult_i1) X(umult_i2) X(umult_i3) X(umult_i4) X(umult_i5) X(umult_i6) X(umult_i7) \
   X(umult_i8) X(umult_i9) X(umult_i10) X(umult_i11) X(umult_i12) X(umult_i13) X(umult_i14) X(umult_i15) \
   X(xor_i1) X(xor_i2) X(xor_i3) X(xor_i4) X(xor_i5) X(xor_i6) X(xor_i7) X(xor_i8) \
   X(xor_i9) X(xor_i10) X(xor_i11) X(xor_i12) X(xor_i13) X(xor_i14) X(xor_i15) X(romb) \
   X(getbs)

/* Jumping through a table of labels needs GCC's "labels as values". */
#if defined(__GNUC__) && !defined(FX_NO_COMPUTED_GOTO)
#define FX_THREADED 1
#endif

/* tests/gsu/ builds this file with a counter here, to see that its random
 * programs reach every entry of the table. */
#ifndef FX_TRACE
#define FX_TRACE(index)
#endif

#define FX_M0_11(M) M(0) M(1) M(2) M(3) M(4) M(5) M(6) M(7) M(8) M(9) M(10) M(11)
#define FX_M0_13(M) FX_M0_11(M) M(12) M(13)
#define FX_M0_14(M) FX_M0_13(M) M(14)
#define FX_M0_15(M) FX_M0_14(M) M(15)
#define FX_M1_15(M) M(1) M(2) M(3) M(4) M(5) M(6) M(7) M(8) M(9) M(10) M(11) M(12) M(13) M(14) M(15)
#define FX_M8_13(M) M(8) M(9) M(10) M(11) M(12) M(13)
/* r14 changes the ROM buffer when it is written, so it gets its own copy */
#define FX_M0_13_15(M) FX_M0_13(M) M(15)

#ifndef FX_THREADED
enum
{
#define FX_ID(n) FXOP_##n,
   FX_HANDLERS(FX_ID)
#undef FX_ID
   FXOP_plot_4bit, FXOP_plot_8bit, FXOP_rpix_4bit, FXOP_rpix_8bit
};
#endif

#ifdef FX_THREADED
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif

uint32_t fx_run(uint32_t nInstructions)
{
   GSU.vRomBuffer = ROM(R14);
#ifdef FX_RECOMPILER
   if (FX_REC_CAN_RUN(nInstructions) && fx_recompiler_ready())
      return fx_run_recompiled(nInstructions);
#endif
   return fx_interpret(nInstructions);
}

uint32_t fx_interpret(uint32_t nInstructions)
{
#ifdef FX_THREADED
#define FX_ENTRY(n) &&l_##n,
   static void* optab[1024] = { FX_OPCODES(FX_ENTRY) };
   static void* const plot_tab[4] = { &&l_plot_2bit, &&l_plot_4bit, &&l_plot_4bit, &&l_plot_8bit };
   static void* const rpix_tab[4] = { &&l_rpix_2bit, &&l_rpix_4bit, &&l_rpix_4bit, &&l_rpix_8bit };
#else
#define FX_ENTRY(n) FXOP_##n,
   static uint16_t optab[1024] = { FX_OPCODES(FX_ENTRY) };
   static const uint16_t plot_tab[4] = { FXOP_plot_2bit, FXOP_plot_4bit, FXOP_plot_4bit, FXOP_plot_8bit };
   static const uint16_t rpix_tab[4] = { FXOP_rpix_2bit, FXOP_rpix_4bit, FXOP_rpix_4bit, FXOP_rpix_8bit };
#endif
#undef FX_ENTRY
   FxRegs_s* const g   = &GSU;
   uint32_t* const reg = g->avReg;        /* the 16 registers stay in memory */
   uint32_t  sfr       = g->vStatusReg;
   uint32_t* sreg      = g->pvSreg;
   uint32_t* dreg      = g->pvDreg;
   uint32_t  pipe      = g->vPipe;
   uint32_t  sign      = g->vSign;
   uint32_t  zero      = g->vZero;
   uint32_t  carry     = g->vCarry;
   int32_t   ovf       = g->vOverflow;
   uint32_t  colr      = g->vColorReg;
   uint32_t  por       = g->vPlotOptionReg;
   uint32_t  lastram   = g->vLastRamAdr;
   const uint8_t* prg  = g->pvPrgBank;
   uint8_t*  ram       = g->pvRamBank;
   const uint8_t* rom  = g->pvRomBank;
   uint32_t  rombuf    = g->vRomBuffer;
   uint32_t  count     = nInstructions;

/* Clear the flags an instruction prefix sets, and its register choice */
#define CLRF() \
   do { \
      sfr &= ~(uint32_t) (FLG_ALT1 | FLG_ALT2 | FLG_B); \
      dreg = sreg = &reg[0]; \
   } while (0)
/* Read the ROM buffer: the byte at R14 in the ROM bank */
#define RD14() (rombuf = rom[USEX16(reg[14])])
/* ... which happens whenever R14 was the destination register */
#define T14() \
   do { \
      if (dreg == &reg[14]) \
         RD14(); \
   } while (0)
/* Fill the pipeline from the program bank */
#define FETCH() (pipe = prg[USEX16(reg[15])])
#define RAMB(adr) (ram[USEX16(adr)])
#define T_S  (sign & 0x8000)
#define T_Z  (USEX16(zero) == 0)
#define T_OV (ovf >= 0x8000 || ovf < -0x8000)
#define T_CY (carry & 1)

/* Run the instruction in the pipeline and fetch the next byte into it.
 * The loop of the original: while (TF(G) && (GSU.vCounter-- > 0)); only
 * stop clears G, and it leaves through fx_out without touching the count. */
#ifdef FX_THREADED
#define OP(n) l_##n:
#define NEXT() \
   do { \
      uint32_t op_; \
      if (count-- == 0) \
         goto fx_out; \
      op_ = (sfr & 0x300) | pipe; \
      FETCH(); \
      FX_TRACE(op_); \
      goto *optab[op_]; \
   } while (0)
#else
#define OP(n) case FXOP_##n:
#define NEXT() goto fx_next
#endif

   if (!(sfr & FLG_G))
      goto fx_out;

   /* plot and rpix depend on the screen's colour depth */
   optab[0x04c] = optab[0x24c] = plot_tab[g->vMode & 3];
   optab[0x14c] = optab[0x34c] = rpix_tab[g->vMode & 3];

#ifdef FX_THREADED
   NEXT();
#else
   for (;;)
   {
      uint32_t op_;
      if (count-- == 0)
         goto fx_out;
      op_ = (sfr & 0x300) | pipe;
      FETCH();
      FX_TRACE(op_);
      switch (optab[op_])
      {
#endif

   /* 00 - stop - stop GSU execution (and maybe generate an IRQ) */
   OP(stop)
      sfr &= ~(uint32_t) FLG_G;
      count = 0;
      g->vInstCount = 0;
      /* Check if we need to generate an IRQ */
      if (!(g->pvRegisters[GSU_CFGR] & 0x80))
         sfr |= FLG_IRQ;
      por = 0;
      pipe = 1;
      CLRF();
      reg[15]++;
      goto fx_out;

   /* 01 - nop - no operation */
   OP(nop)
      CLRF();
      reg[15]++;
      NEXT();

   /* 02 - cache - reintialize GSU cache */
   OP(cache)
   {
      uint32_t c = reg[15] & 0xfff0;
      if (g->vCacheBaseReg != c || !g->bCacheActive)
      {
         g->vCacheBaseReg = c;
         g->bCacheActive = true;
      }
      CLRF();
      reg[15]++;
      NEXT();
   }

   /* 03 - lsr - logic shift right */
   OP(lsr)
   {
      uint32_t v;
      carry = *sreg & 1;
      v = USEX16(*sreg) >> 1;
      reg[15]++;
      *dreg = v;
      sign = v;
      zero = v;
      T14();
      CLRF();
      NEXT();
   }

   /* 04 - rol - rotate left */
   OP(rol)
   {
      uint32_t v = USEX16((*sreg << 1) + carry);
      carry = (*sreg >> 15) & 1;
      reg[15]++;
      *dreg = v;
      sign = v;
      zero = v;
      T14();
      CLRF();
      NEXT();
   }

   /* 05 - bra - branch always */
   OP(bra)
   {
      uint8_t v = (uint8_t) pipe;
      reg[15]++;
      FETCH();
      reg[15] += SEX8(v);
      NEXT();
   }

/* Branch on condition */
#define FX_BRA(name, cond) \
   OP(name) \
   { \
      uint8_t v = (uint8_t) pipe; \
      reg[15]++; \
      FETCH(); \
      if (cond) \
         reg[15] += SEX8(v); \
      else \
         reg[15]++; \
      NEXT(); \
   }

   /* 06 - bge - branch on greater or equals */
   FX_BRA(bge, (T_S != 0) == (T_OV != 0))
   /* 07 - blt - branch on less than */
   FX_BRA(blt, (T_S != 0) != (T_OV != 0))
   /* 08 - bne - branch on not equal */
   FX_BRA(bne, !T_Z)
   /* 09 - beq - branch on equal */
   FX_BRA(beq, T_Z)
   /* 0a - bpl - branch on plus */
   FX_BRA(bpl, !T_S)
   /* 0b - bmi - branch on minus */
   FX_BRA(bmi, T_S)
   /* 0c - bcc - branch on carry clear */
   FX_BRA(bcc, !T_CY)
   /* 0d - bcs - branch on carry set */
   FX_BRA(bcs, T_CY)
   /* 0e - bvc - branch on overflow clear */
   FX_BRA(bvc, !T_OV)
   /* 0f - bvs - branch on overflow set */
   FX_BRA(bvs, T_OV)

   /* 10-1f - to rn - set register n as destination register */
   /* 10-1f(B) - move rn - move one register to another (if B flag is set) */
#define FX_TO(n) \
   OP(to_r##n) \
      if (sfr & FLG_B) \
      { \
         reg[n] = *sreg; \
         CLRF(); \
      } \
      else \
         dreg = &reg[n]; \
      reg[15]++; \
      NEXT();
   FX_M0_13(FX_TO)

   OP(to_r14)
      if (sfr & FLG_B)
      {
         reg[14] = *sreg;
         CLRF();
         RD14();
      }
      else
         dreg = &reg[14];
      reg[15]++;
      NEXT();

   OP(to_r15)
      if (sfr & FLG_B)
      {
         reg[15] = *sreg;
         CLRF();
      }
      else
      {
         dreg = &reg[15];
         reg[15]++;
      }
      NEXT();

   /* 20-2f - with rn - set register n as source and destination register */
#define FX_WITH(n) \
   OP(with_r##n) \
      sfr |= FLG_B; \
      sreg = dreg = &reg[n]; \
      reg[15]++; \
      NEXT();
   FX_M0_15(FX_WITH)

   /* 30-3b - stw (rn) - store word */
#define FX_STW(n) \
   OP(stw_r##n) \
      lastram = reg[n]; \
      RAMB(reg[n]) = (uint8_t) *sreg; \
      RAMB(reg[n] ^ 1) = (uint8_t) (*sreg >> 8); \
      CLRF(); \
      reg[15]++; \
      NEXT();
   FX_M0_11(FX_STW)

   /* 30-3b(ALT1) - stb (rn) - store byte */
#define FX_STB(n) \
   OP(stb_r##n) \
      lastram = reg[n]; \
      RAMB(reg[n]) = (uint8_t) *sreg; \
      CLRF(); \
      reg[15]++; \
      NEXT();
   FX_M0_11(FX_STB)

   /* 3c - loop - decrement loop counter, and branch on not zero */
   OP(loop)
      sign = zero = --reg[12];
      if ((uint16_t) reg[12] != 0)
         reg[15] = reg[13];
      else
         reg[15]++;
      CLRF();
      NEXT();

   /* 3d - alt1 - set alt1 mode */
   OP(alt1)
      sfr |= FLG_ALT1;
      sfr &= ~(uint32_t) FLG_B;
      reg[15]++;
      NEXT();

   /* 3e - alt2 - set alt2 mode */
   OP(alt2)
      sfr |= FLG_ALT2;
      sfr &= ~(uint32_t) FLG_B;
      reg[15]++;
      NEXT();

   /* 3f - alt3 - set alt3 mode */
   OP(alt3)
      sfr |= FLG_ALT1;
      sfr |= FLG_ALT2;
      sfr &= ~(uint32_t) FLG_B;
      reg[15]++;
      NEXT();

   /* 40-4b - ldw (rn) - load word from RAM */
#define FX_LDW(n) \
   OP(ldw_r##n) \
   { \
      uint32_t v; \
      lastram = reg[n]; \
      v = (uint32_t) RAMB(reg[n]); \
      v |= ((uint32_t) RAMB(reg[n] ^ 1)) << 8; \
      reg[15]++; \
      *dreg = v; \
      T14(); \
      CLRF(); \
      NEXT(); \
   }
   FX_M0_11(FX_LDW)

   /* 40-4b(ALT1) - ldb (rn) - load byte */
#define FX_LDB(n) \
   OP(ldb_r##n) \
   { \
      uint32_t v; \
      lastram = reg[n]; \
      v = (uint32_t) RAMB(reg[n]); \
      reg[15]++; \
      *dreg = v; \
      T14(); \
      CLRF(); \
      NEXT(); \
   }
   FX_M0_11(FX_LDB)

/* The address of the pixel's first bit plane byte, and its bit */
#define FX_PIXEL(px, py) \
   a = g->apvScreen[(py) >> 3] + g->x[(px) >> 3] + (((py) & 7) << 1); \
   v = 128 >> ((px) & 7)
#define FX_PLOT_PLANE(bit, ofs) \
   if (c & (bit)) \
      a[ofs] |= v; \
   else \
      a[ofs] &= ~v
#define FX_RPIX_PLANE(shift, ofs) \
   *dreg |= ((uint32_t) ((a[ofs] & v) != 0)) << (shift)

   /* 4c - plot - plot pixel with R1,R2 as x,y and the color register as the color */
   OP(plot_2bit)
   {
      uint32_t x = USEX8(reg[1]);
      uint32_t y = USEX8(reg[2]);
      uint8_t* a;
      uint8_t v, c;

      reg[15]++;
      CLRF();
      reg[1]++;

      if (por & 0x02)
         c = (x ^ y) & 1 ? (uint8_t) (colr >> 4) : (uint8_t) colr;
      else
         c = (uint8_t) colr;

      if (!(por & 0x01) && !(c & 0xf))
         NEXT();
      FX_PIXEL(x, y);
      FX_PLOT_PLANE(0x01, 0x00);
      FX_PLOT_PLANE(0x02, 0x01);
      NEXT();
   }

   /* 4c(ALT1) - rpix - read color of the pixel with R1,R2 as x,y */
   OP(rpix_2bit)
   {
      uint32_t x = USEX8(reg[1]);
      uint32_t y = USEX8(reg[2]);
      uint8_t* a;
      uint8_t v;

      reg[15]++;
      CLRF();
      FX_PIXEL(x, y);
      *dreg = 0;
      FX_RPIX_PLANE(0, 0x00);
      FX_RPIX_PLANE(1, 0x01);
      T14();
      NEXT();
   }

   /* 4c - plot - plot pixel with R1,R2 as x,y and the color register as the color */
   OP(plot_4bit)
   {
      uint32_t x = USEX8(reg[1]);
      uint32_t y = USEX8(reg[2]);
      uint8_t* a;
      uint8_t v, c;

      reg[15]++;
      CLRF();
      reg[1]++;

      if (por & 0x02)
         c = (x ^ y) & 1 ? (uint8_t) (colr >> 4) : (uint8_t) colr;
      else
         c = (uint8_t) colr;

      if (!(por & 0x01) && !(c & 0xf))
         NEXT();
      FX_PIXEL(x, y);
      FX_PLOT_PLANE(0x01, 0x00);
      FX_PLOT_PLANE(0x02, 0x01);
      FX_PLOT_PLANE(0x04, 0x10);
      FX_PLOT_PLANE(0x08, 0x11);
      NEXT();
   }

   /* 4c(ALT1) - rpix - read color of the pixel with R1,R2 as x,y */
   OP(rpix_4bit)
   {
      uint32_t x = USEX8(reg[1]);
      uint32_t y = USEX8(reg[2]);
      uint8_t* a;
      uint8_t v;

      reg[15]++;
      CLRF();
      FX_PIXEL(x, y);
      *dreg = 0;
      FX_RPIX_PLANE(0, 0x00);
      FX_RPIX_PLANE(1, 0x01);
      FX_RPIX_PLANE(2, 0x10);
      FX_RPIX_PLANE(3, 0x11);
      T14();
      NEXT();
   }

   /* 4c - plot - plot pixel with R1,R2 as x,y and the color register as the color */
   OP(plot_8bit)
   {
      uint32_t x = USEX8(reg[1]);
      uint32_t y = USEX8(reg[2]);
      uint8_t* a;
      uint8_t v, c;

      reg[15]++;
      CLRF();
      reg[1]++;

      c = (uint8_t) colr;
      if (!(por & 0x10))
      {
         if (!(por & 0x01) && !(c & 0xf))
            NEXT();
      }
      else if (!(por & 0x01) && !c)
         NEXT();

      FX_PIXEL(x, y);
      FX_PLOT_PLANE(0x01, 0x00);
      FX_PLOT_PLANE(0x02, 0x01);
      FX_PLOT_PLANE(0x04, 0x10);
      FX_PLOT_PLANE(0x08, 0x11);
      FX_PLOT_PLANE(0x10, 0x20);
      FX_PLOT_PLANE(0x20, 0x21);
      FX_PLOT_PLANE(0x40, 0x30);
      FX_PLOT_PLANE(0x80, 0x31);
      NEXT();
   }

   /* 4c(ALT1) - rpix - read color of the pixel with R1,R2 as x,y */
   OP(rpix_8bit)
   {
      uint32_t x = USEX8(reg[1]);
      uint32_t y = USEX8(reg[2]);
      uint8_t* a;
      uint8_t v;

      reg[15]++;
      CLRF();
      FX_PIXEL(x, y);
      *dreg = 0;
      FX_RPIX_PLANE(0, 0x00);
      FX_RPIX_PLANE(1, 0x01);
      FX_RPIX_PLANE(2, 0x10);
      FX_RPIX_PLANE(3, 0x11);
      FX_RPIX_PLANE(4, 0x20);
      FX_RPIX_PLANE(5, 0x21);
      FX_RPIX_PLANE(6, 0x30);
      FX_RPIX_PLANE(7, 0x31);
      zero = *dreg;
      T14();
      NEXT();
   }

   /* 4d - swap - swap upper and lower byte of a register */
   OP(swap)
   {
      uint8_t c = (uint8_t) *sreg;
      uint8_t d = (uint8_t) (*sreg >> 8);
      uint32_t v = (((uint32_t) c) << 8) | ((uint32_t) d);
      reg[15]++;
      *dreg = v;
      sign = v;
      zero = v;
      T14();
      CLRF();
      NEXT();
   }

   /* 4e - color - copy source register to color register */
   OP(color)
   {
      uint8_t c = (uint8_t) *sreg;
      if (por & 0x04)
         c = (c & 0xf0) | (c >> 4);
      if (por & 0x08)
      {
         colr &= 0xf0;
         colr |= c & 0x0f;
      }
      else
         colr = USEX8(c);
      CLRF();
      reg[15]++;
      NEXT();
   }

   /* 4e(ALT1) - cmode - set plot option register */
   OP(cmode)
      por = *sreg;

      if (por & 0x10)
         g->vScreenHeight = 256; /* OBJ Mode (for drawing into sprites) */
      else
         g->vScreenHeight = g->vScreenRealHeight;

      fx_computeScreenPointers();
      CLRF();
      reg[15]++;
      NEXT();

   /* 4f - not - perform exclusive exor with 1 on all bits */
   OP(not)
   {
      uint32_t v = ~*sreg;
      reg[15]++;
      *dreg = v;
      sign = v;
      zero = v;
      T14();
      CLRF();
      NEXT();
   }

/* What every add and subtract ends with, after the result s */
#define FX_ARITH_END \
      sign = s; \
      zero = s; \
      reg[15]++; \
      *dreg = s; \
      T14(); \
      CLRF(); \
      NEXT();

   /* 50-5f - add rn - add, register + register */
#define FX_ADD(n) \
   OP(add_r##n) \
   { \
      int32_t s = SUSEX16(*sreg) + SUSEX16(reg[n]); \
      carry = s >= 0x10000; \
      ovf = ~(*sreg ^ reg[n]) & (reg[n] ^ s) & 0x8000; \
      FX_ARITH_END \
   }
   FX_M0_15(FX_ADD)

   /* 50-5f(ALT1) - adc rn - add with carry, register + register */
#define FX_ADC(n) \
   OP(adc_r##n) \
   { \
      int32_t s = SUSEX16(*sreg) + SUSEX16(reg[n]) + SEX16(carry); \
      carry = s >= 0x10000; \
      ovf = ~(*sreg ^ reg[n]) & (reg[n] ^ s) & 0x8000; \
      FX_ARITH_END \
   }
   FX_M0_15(FX_ADC)

   /* 50-5f(ALT2) - add #n - add, register + immediate */
#define FX_ADD_I(n) \
   OP(add_i##n) \
   { \
      int32_t s = SUSEX16(*sreg) + n; \
      carry = s >= 0x10000; \
      ovf = ~(*sreg ^ n) & (n ^ s) & 0x8000; \
      FX_ARITH_END \
   }
   FX_M0_15(FX_ADD_I)

   /* 50-5f(ALT3) - adc #n - add with carry, register + immediate */
#define FX_ADC_I(n) \
   OP(adc_i##n) \
   { \
      int32_t s = SUSEX16(*sreg) + n + SUSEX16(carry); \
      carry = s >= 0x10000; \
      ovf = ~(*sreg ^ n) & (n ^ s) & 0x8000; \
      FX_ARITH_END \
   }
   FX_M0_15(FX_ADC_I)

   /* 60-6f - sub rn - subtract, register - register */
#define FX_SUB(n) \
   OP(sub_r##n) \
   { \
      int32_t s = SUSEX16(*sreg) - SUSEX16(reg[n]); \
      carry = s >= 0; \
      ovf = (*sreg ^ reg[n]) & (*sreg ^ s) & 0x8000; \
      FX_ARITH_END \
   }
   FX_M0_15(FX_SUB)

   /* 60-6f(ALT1) - sbc rn - subtract with carry, register - register */
#define FX_SBC(n) \
   OP(sbc_r##n) \
   { \
      int32_t s = SUSEX16(*sreg) - SUSEX16(reg[n]) - (SUSEX16(carry ^ 1)); \
      carry = s >= 0; \
      ovf = (*sreg ^ reg[n]) & (*sreg ^ s) & 0x8000; \
      FX_ARITH_END \
   }
   FX_M0_15(FX_SBC)

   /* 60-6f(ALT2) - sub #n - subtract, register - immediate */
#define FX_SUB_I(n) \
   OP(sub_i##n) \
   { \
      int32_t s = SUSEX16(*sreg) - n; \
      carry = s >= 0; \
      ovf = (*sreg ^ n) & (*sreg ^ s) & 0x8000; \
      FX_ARITH_END \
   }
   FX_M0_15(FX_SUB_I)

   /* 60-6f(ALT3) - cmp rn - compare, register, register */
#define FX_CMP(n) \
   OP(cmp_r##n) \
   { \
      int32_t s = SUSEX16(*sreg) - SUSEX16(reg[n]); \
      carry = s >= 0; \
      ovf = (*sreg ^ reg[n]) & (*sreg ^ s) & 0x8000; \
      sign = s; \
      zero = s; \
      reg[15]++; \
      CLRF(); \
      NEXT(); \
   }
   FX_M0_15(FX_CMP)

   /* 70 - merge - R7 as upper byte, R8 as lower byte (used for texture-mapping) */
   OP(merge)
   {
      uint32_t v = (reg[7] & 0xff00) | ((reg[8] & 0xff00) >> 8);
      reg[15]++;
      *dreg = v;
      ovf = (v & 0xc0c0) << 16;
      zero = !(v & 0xf0f0);
      sign = ((v | (v << 8)) & 0x8000);
      carry = (v & 0xe0e0) != 0;
      T14();
      CLRF();
      NEXT();
   }

/* What the logic and multiply instructions end with, after the result v */
#define FX_LOGIC_END \
      reg[15]++; \
      *dreg = v; \
      sign = v; \
      zero = v; \
      T14(); \
      CLRF(); \
      NEXT();
#define FX_LOGIC(name, n, expr) \
   OP(name##n) \
   { \
      uint32_t v = (expr); \
      FX_LOGIC_END \
   }

   /* 71-7f - and rn - reister & register */
#define FX_AND(n) FX_LOGIC(and_r, n, *sreg & reg[n])
   FX_M1_15(FX_AND)
   /* 71-7f(ALT1) - bic rn - reister & ~register */
#define FX_BIC(n) FX_LOGIC(bic_r, n, *sreg & ~reg[n])
   FX_M1_15(FX_BIC)
   /* 71-7f(ALT2) - and #n - reister & immediate */
#define FX_AND_I(n) FX_LOGIC(and_i, n, *sreg & n)
   FX_M1_15(FX_AND_I)
   /* 71-7f(ALT3) - bic #n - reister & ~immediate */
#define FX_BIC_I(n) FX_LOGIC(bic_i, n, *sreg & ~n)
   FX_M1_15(FX_BIC_I)

   /* 80-8f - mult rn - 8 bit to 16 bit signed multiply, register * register */
#define FX_MULT(n) FX_LOGIC(mult_r, n, (uint32_t) (SEX8(*sreg) * SEX8(reg[n])))
   FX_M0_15(FX_MULT)
   /* 80-8f(ALT1) - umult rn - 8 bit to 16 bit unsigned multiply, register * register */
#define FX_UMULT(n) FX_LOGIC(umult_r, n, USEX8(*sreg) * USEX8(reg[n]))
   FX_M0_15(FX_UMULT)
   /* 80-8f(ALT2) - mult #n - 8 bit to 16 bit signed multiply, register * immediate */
#define FX_MULT_I(n) FX_LOGIC(mult_i, n, (uint32_t) (SEX8(*sreg) * ((int32_t) n)))
   FX_M0_15(FX_MULT_I)
   /* 80-8f(ALT3) - umult #n - 8 bit to 16 bit unsigned multiply, register * immediate */
#define FX_UMULT_I(n) FX_LOGIC(umult_i, n, USEX8(*sreg) * ((uint32_t) n))
   FX_M0_15(FX_UMULT_I)

   /* 90 - sbk - store word to last accessed RAM address */
   OP(sbk)
      RAMB(lastram) = (uint8_t) *sreg;
      RAMB(lastram ^ 1) = (uint8_t) (*sreg >> 8);
      CLRF();
      reg[15]++;
      NEXT();

   /* 91-94 - link #n - R11 = R15 + immediate */
#define FX_LINK(n) \
   OP(link_i##n) \
      reg[11] = reg[15] + n; \
      CLRF(); \
      reg[15]++; \
      NEXT();
   FX_LINK(1) FX_LINK(2) FX_LINK(3) FX_LINK(4)

   /* 95 - sex - sign extend 8 bit to 16 bit */
   OP(sex)
   {
      uint32_t v = (uint32_t) SEX8(*sreg);
      FX_LOGIC_END
   }

   /* 96 - asr - aritmetric shift right by one */
   OP(asr)
   {
      uint32_t v;
      carry = *sreg & 1;
      v = (uint32_t) (SEX16(*sreg) >> 1);
      FX_LOGIC_END
   }

   /* 96(ALT1) - div2 - aritmetric shift right by one */
   OP(div2)
   {
      uint32_t v;
      int32_t s = SEX16(*sreg);
      carry = s & 1;
      if (s == -1)
         v = 0;
      else
         v = (uint32_t) (s >> 1);
      FX_LOGIC_END
   }

   /* 97 - ror - rotate right by one */
   OP(ror)
   {
      uint32_t v = (USEX16(*sreg) >> 1) | (carry << 15);
      carry = *sreg & 1;
      FX_LOGIC_END
   }

   /* 98-9d - jmp rn - jump to address of register */
#define FX_JMP(n) \
   OP(jmp_r##n) \
      reg[15] = reg[n]; \
      CLRF(); \
      NEXT();
   FX_M8_13(FX_JMP)

   /* 98-9d(ALT1) - ljmp rn - set program bank to source register and jump to address of register.
    * The original went through the cache instruction here, right after
    * marking the cache inactive, so the cache always restarts at the target. */
#define FX_LJMP(n) \
   OP(ljmp_r##n) \
      g->vPrgBankReg = reg[n] & 0x7f; \
      g->pvPrgBank = g->apvRomBank[g->vPrgBankReg]; \
      prg = g->pvPrgBank; \
      reg[15] = *sreg; \
      g->vCacheBaseReg = reg[15] & 0xfff0; \
      g->bCacheActive = true; \
      CLRF(); \
      NEXT();
   FX_M8_13(FX_LJMP)

   /* 9e - lob - set upper byte to zero (keep low byte) */
   OP(lob)
   {
      uint32_t v = USEX8(*sreg);
      reg[15]++;
      *dreg = v;
      sign = v << 8;
      zero = v << 8;
      T14();
      CLRF();
      NEXT();
   }

   /* 9f - fmult - 16 bit to 32 bit signed multiplication, upper 16 bits only */
   OP(fmult)
   {
      uint32_t v;
      uint32_t c = (uint32_t) (SEX16(*sreg) * SEX16(reg[6]));
      v = c >> 16;
      reg[15]++;
      *dreg = v;
      sign = v;
      zero = v;
      carry = (c >> 15) & 1;
      T14();
      CLRF();
      NEXT();
   }

   /* 9f(ALT1) - lmult - 16 bit to 32 bit signed multiplication */
   OP(lmult)
   {
      uint32_t v;
      uint32_t c = (uint32_t) (SEX16(*sreg) * SEX16(reg[6]));
      reg[4] = c;
      v = c >> 16;
      reg[15]++;
      *dreg = v;
      sign = v;
      zero = v;
      /* XXX R6 or R4? */
      carry = (reg[4] >> 15) & 1; /* should it be bit 15 of R4 instead? */
      T14();
      CLRF();
      NEXT();
   }

   /* a0-af - ibt rn,#pp - immediate byte transfer */
#define FX_IBT_BODY(n) \
      uint8_t v = (uint8_t) pipe; \
      reg[15]++; \
      FETCH(); \
      reg[15]++; \
      reg[n] = SEX8(v); \
      CLRF();
#define FX_IBT(n) \
   OP(ibt_r##n) \
   { \
      FX_IBT_BODY(n) \
      NEXT(); \
   }
   FX_M0_13_15(FX_IBT)
   OP(ibt_r14)
   {
      FX_IBT_BODY(14)
      RD14();
      NEXT();
   }

   /* a0-af(ALT1) - lms rn,(yy) - load word from RAM (short address) */
#define FX_LMS_BODY(n) \
      lastram = ((uint32_t) pipe) << 1; \
      reg[15]++; \
      FETCH(); \
      reg[15]++; \
      reg[n] = (uint32_t) RAMB(lastram); \
      reg[n] |= ((uint32_t) RAMB(lastram + 1)) << 8; \
      CLRF();
#define FX_LMS(n) \
   OP(lms_r##n) \
      FX_LMS_BODY(n) \
      NEXT();
   FX_M0_13_15(FX_LMS)
   OP(lms_r14)
      FX_LMS_BODY(14)
      RD14();
      NEXT();

   /* a0-af(ALT2) - sms (yy),rn - store word in RAM (short address) */
   /* If rn == r15, is the value of r15 before or after the extra byte is read? */
#define FX_SMS(n) \
   OP(sms_r##n) \
   { \
      uint32_t v = reg[n]; \
      lastram = ((uint32_t) pipe) << 1; \
      reg[15]++; \
      FETCH(); \
      RAMB(lastram) = (uint8_t) v; \
      RAMB(lastram + 1) = (uint8_t) (v >> 8); \
      CLRF(); \
      reg[15]++; \
      NEXT(); \
   }
   FX_M0_15(FX_SMS)

   /* b0-bf - from rn - set source register */
   /* b0-bf(B) - moves rn - move register to register, and set flags, (if B flag is set) */
#define FX_FROM(n) \
   OP(from_r##n) \
      if (sfr & FLG_B) \
      { \
         uint32_t v = reg[n]; \
         reg[15]++; \
         *dreg = v; \
         ovf = (v & 0x80) << 16; \
         sign = v; \
         zero = v; \
         T14(); \
         CLRF(); \
      } \
      else \
      { \
         sreg = &reg[n]; \
         reg[15]++; \
      } \
      NEXT();
   FX_M0_15(FX_FROM)

   /* c0 - hib - move high-byte to low-byte */
   OP(hib)
   {
      uint32_t v = USEX8(*sreg >> 8);
      reg[15]++;
      *dreg = v;
      sign = v << 8;
      zero = v << 8;
      T14();
      CLRF();
      NEXT();
   }

   /* c1-cf - or rn */
#define FX_OR(n) FX_LOGIC(or_r, n, *sreg | reg[n])
   FX_M1_15(FX_OR)
   /* c1-cf(ALT1) - xor rn */
#define FX_XOR(n) FX_LOGIC(xor_r, n, *sreg ^ reg[n])
   FX_M1_15(FX_XOR)
   /* c1-cf(ALT2) - or #n */
#define FX_OR_I(n) FX_LOGIC(or_i, n, *sreg | n)
   FX_M1_15(FX_OR_I)
   /* c1-cf(ALT3) - xor #n */
#define FX_XOR_I(n) FX_LOGIC(xor_i, n, *sreg ^ n)
   FX_M1_15(FX_XOR_I)

   /* d0-de - inc rn - increase by one */
#define FX_INC_BODY(n) \
      reg[n] += 1; \
      sign = reg[n]; \
      zero = reg[n]; \
      CLRF(); \
      reg[15]++;
#define FX_INC(n) \
   OP(inc_r##n) \
      FX_INC_BODY(n) \
      NEXT();
   FX_M0_13(FX_INC)
   OP(inc_r14)
      FX_INC_BODY(14)
      RD14();
      NEXT();

   /* df - getc - transfer ROM buffer to color register */
   OP(getc)
   {
      uint8_t c = (uint8_t) rombuf;
      if (por & 0x04)
         c = (c & 0xf0) | (c >> 4);
      if (por & 0x08)
      {
         colr &= 0xf0;
         colr |= c & 0x0f;
      }
      else
         colr = USEX8(c);
      CLRF();
      reg[15]++;
      NEXT();
   }

   /* df(ALT2) - ramb - set current RAM bank */
   OP(ramb)
      g->vRamBankReg = *sreg & (FX_RAM_BANKS - 1);
      g->pvRamBank = g->apvRamBank[g->vRamBankReg & 0x3];
      ram = g->pvRamBank;
      CLRF();
      reg[15]++;
      NEXT();

   /* df(ALT3) - romb - set current ROM bank */
   OP(romb)
      g->vRomBankReg = USEX8(*sreg) & 0x7f;
      g->pvRomBank = g->apvRomBank[g->vRomBankReg];
      rom = g->pvRomBank;
      CLRF();
      reg[15]++;
      NEXT();

   /* e0-ee - dec rn - decrement by one */
#define FX_DEC_BODY(n) \
      reg[n] -= 1; \
      sign = reg[n]; \
      zero = reg[n]; \
      CLRF(); \
      reg[15]++;
#define FX_DEC(n) \
   OP(dec_r##n) \
      FX_DEC_BODY(n) \
      NEXT();
   FX_M0_13(FX_DEC)
   OP(dec_r14)
      FX_DEC_BODY(14)
      RD14();
      NEXT();

/* What the four ROM buffer reads end with, after the result v */
#define FX_GETB_END \
      reg[15]++; \
      *dreg = v; \
      T14(); \
      CLRF(); \
      NEXT();

   /* ef - getb - get byte from ROM at address R14 */
   OP(getb)
   {
      uint32_t v = (uint32_t) rombuf;
      FX_GETB_END
   }

   /* ef(ALT1) - getbh - get high-byte from ROM at address R14 */
   OP(getbh)
   {
      uint32_t c = USEX8(rombuf);
      uint32_t v = USEX8(*sreg) | (c << 8);
      FX_GETB_END
   }

   /* ef(ALT2) - getbl - get low-byte from ROM at address R14 */
   OP(getbl)
   {
      uint32_t c = USEX8(rombuf);
      uint32_t v = (*sreg & 0xff00) | c;
      FX_GETB_END
   }

   /* ef(ALT3) - getbs - get sign extended byte from ROM at address R14 */
   OP(getbs)
   {
      uint32_t v = SEX8(rombuf);
      FX_GETB_END
   }

   /* f0-ff - iwt rn,#xx - immediate word transfer to register */
#define FX_IWT_BODY(n) \
      uint32_t v = pipe; \
      reg[15]++; \
      FETCH(); \
      reg[15]++; \
      v |= USEX8(pipe) << 8; \
      FETCH(); \
      reg[15]++; \
      reg[n] = v; \
      CLRF();
#define FX_IWT(n) \
   OP(iwt_r##n) \
   { \
      FX_IWT_BODY(n) \
      NEXT(); \
   }
   FX_M0_13_15(FX_IWT)
   OP(iwt_r14)
   {
      FX_IWT_BODY(14)
      RD14();
      NEXT();
   }

   /* f0-ff(ALT1) - lm rn,(xx) - load word from RAM */
#define FX_LM_BODY(n) \
      lastram = pipe; \
      reg[15]++; \
      FETCH(); \
      reg[15]++; \
      lastram |= USEX8(pipe) << 8; \
      FETCH(); \
      reg[15]++; \
      reg[n] = RAMB(lastram); \
      reg[n] |= USEX8(RAMB(lastram ^ 1)) << 8; \
      CLRF();
#define FX_LM(n) \
   OP(lm_r##n) \
      FX_LM_BODY(n) \
      NEXT();
   FX_M0_13_15(FX_LM)
   OP(lm_r14)
      FX_LM_BODY(14)
      RD14();
      NEXT();

   /* f0-ff(ALT2) - sm (xx),rn - store word in RAM */
   /* If rn == r15, is the value of r15 before or after the extra bytes are read? */
#define FX_SM(n) \
   OP(sm_r##n) \
   { \
      uint32_t v = reg[n]; \
      lastram = pipe; \
      reg[15]++; \
      FETCH(); \
      reg[15]++; \
      lastram |= USEX8(pipe) << 8; \
      FETCH(); \
      RAMB(lastram) = (uint8_t) v; \
      RAMB(lastram ^ 1) = (uint8_t) (v >> 8); \
      CLRF(); \
      reg[15]++; \
      NEXT(); \
   }
   FX_M0_15(FX_SM)

#ifndef FX_THREADED
      }
fx_next:
      ;
   }
#endif

fx_out:
   g->vStatusReg     = sfr;
   g->pvSreg         = sreg;
   g->pvDreg         = dreg;
   g->vPipe          = (uint8_t) pipe;
   g->vSign          = sign;
   g->vZero          = zero;
   g->vCarry         = carry;
   g->vOverflow      = ovf;
   g->vColorReg      = colr;
   g->vPlotOptionReg = por;
   g->vLastRamAdr    = lastram;
   g->vRomBuffer     = (uint8_t) rombuf;
   g->vCounter       = count;
   return nInstructions - g->vInstCount;
}

#ifdef FX_THREADED
#pragma GCC diagnostic pop
#endif
