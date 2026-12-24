#include "../copyright"

#ifndef _CPULOOP_TAB_H_
#define _CPULOOP_TAB_H_

/*
 * The table of instructions for cpuloop.c and sa1loop.c. cpuloop_ops.h has the
 * instructions themselves, as labels: C is one that's the same in every mode, M
 * one that depends on the M flag, X on the X flag, and S is left to the old
 * functions.
 */

#undef ABS

#define OPCODES(C, M, X, S) \
   S(00) M(01) S(02) M(03) M(04) M(05) M(06) M(07) C(08) M(09) M(0A) C(0B) M(0C) M(0D) M(0E) M(0F) \
   C(10) M(11) M(12) M(13) M(14) M(15) M(16) M(17) C(18) M(19) M(1A) C(1B) M(1C) M(1D) M(1E) M(1F) \
   C(20) M(21) C(22) M(23) M(24) M(25) M(26) M(27) C(28) M(29) M(2A) C(2B) M(2C) M(2D) M(2E) M(2F) \
   C(30) M(31) M(32) M(33) M(34) M(35) M(36) M(37) C(38) M(39) M(3A) C(3B) M(3C) M(3D) M(3E) M(3F) \
   S(40) M(41) S(42) M(43) X(44) M(45) M(46) M(47) M(48) M(49) M(4A) C(4B) C(4C) M(4D) M(4E) M(4F) \
   C(50) M(51) M(52) M(53) X(54) M(55) M(56) M(57) C(58) M(59) X(5A) C(5B) C(5C) M(5D) M(5E) M(5F) \
   C(60) M(61) C(62) M(63) M(64) M(65) M(66) M(67) M(68) M(69) M(6A) C(6B) C(6C) M(6D) M(6E) M(6F) \
   C(70) M(71) M(72) M(73) M(74) M(75) M(76) M(77) C(78) M(79) X(7A) C(7B) C(7C) M(7D) M(7E) M(7F) \
   C(80) M(81) C(82) M(83) X(84) M(85) X(86) M(87) X(88) M(89) M(8A) C(8B) X(8C) M(8D) X(8E) M(8F) \
   C(90) M(91) M(92) M(93) X(94) M(95) X(96) M(97) M(98) M(99) C(9A) X(9B) M(9C) M(9D) M(9E) M(9F) \
   X(A0) M(A1) X(A2) M(A3) X(A4) M(A5) X(A6) M(A7) X(A8) M(A9) X(AA) C(AB) X(AC) M(AD) X(AE) M(AF) \
   C(B0) M(B1) M(B2) M(B3) X(B4) M(B5) X(B6) M(B7) C(B8) M(B9) X(BA) X(BB) X(BC) M(BD) X(BE) M(BF) \
   X(C0) M(C1) C(C2) M(C3) X(C4) M(C5) M(C6) M(C7) X(C8) M(C9) X(CA) S(CB) X(CC) M(CD) M(CE) M(CF) \
   C(D0) M(D1) M(D2) M(D3) C(D4) M(D5) M(D6) M(D7) C(D8) M(D9) X(DA) S(DB) C(DC) M(DD) M(DE) M(DF) \
   X(E0) M(E1) C(E2) M(E3) X(E4) M(E5) M(E6) M(E7) X(E8) M(E9) C(EA) C(EB) X(EC) M(ED) M(EE) M(EF) \
   C(F0) M(F1) M(F2) M(F3) C(F4) M(F5) M(F6) M(F7) S(F8) M(F9) X(FA) S(FB) C(FC) M(FD) M(FE) M(FF)

#define L_C(op)   &&op_##op,
#define L_M0(op)  &&m0_##op,
#define L_M1(op)  &&m1_##op,
#define L_X0(op)  &&x0_##op,
#define L_X1(op)  &&x1_##op,
#define L_S(op)   &&slow_op,

#define TABLES \
   { \
      { OPCODES(L_C, L_M0, L_X0, L_S) }, \
      { OPCODES(L_C, L_M0, L_X1, L_S) }, \
      { OPCODES(L_C, L_M1, L_X0, L_S) }, \
      { OPCODES(L_C, L_M1, L_X1, L_S) }, \
      { OPCODES(L_S, L_S, L_S, L_S) } \
   }

/* Bytes of each instruction, with 8-bit immediate operands */
static uint8_t length[256] HOT_TABLE =
{
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   3, 2, 4, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   1, 2, 2, 2, 3, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 1, 4, 3, 3, 4,
   1, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4,
   2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 3, 3, 3, 4, 2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 1, 3, 3, 3, 4
};

/* What the instructions do that access memory once: those with a WAY_STORE
 * write, and from WAY_LDX on it depends on the X flag how much */
enum
{
   WAY_ORA = 1, WAY_AND, WAY_EOR, WAY_ADC, WAY_LDA, WAY_CMP, WAY_SBC, WAY_BIT,
   WAY_STORE = 16, WAY_STA = WAY_STORE, WAY_STZ,
   WAY_LDX = 32 + 9, WAY_LDY, WAY_CPX, WAY_CPY,
   WAY_STX = 32 + WAY_STORE, WAY_STY
};
/* The modes 01, 03, 05, 07, 0D, 0F, 11, 12, 13, 15, 17, 19, 1D and 1F */
#define WAYS(op, way) \
   [op + 0x01] = way, [op + 0x03] = way, [op + 0x05] = way, [op + 0x07] = way, [op + 0x0d] = way, \
   [op + 0x0f] = way, [op + 0x11] = way, [op + 0x12] = way, [op + 0x13] = way, [op + 0x15] = way, \
   [op + 0x17] = way, [op + 0x19] = way, [op + 0x1d] = way, [op + 0x1f] = way
static uint8_t ways[256] HOT_TABLE =
{
   WAYS(0x00, WAY_ORA), WAYS(0x20, WAY_AND), WAYS(0x40, WAY_EOR), WAYS(0x60, WAY_ADC),
   WAYS(0xa0, WAY_LDA), WAYS(0xc0, WAY_CMP), WAYS(0xe0, WAY_SBC),
   /* STA: but $81 takes a clock or more after the access */
   [0x83] = WAY_STA, [0x85] = WAY_STA, [0x87] = WAY_STA, [0x8d] = WAY_STA, [0x8f] = WAY_STA,
   [0x91] = WAY_STA, [0x92] = WAY_STA, [0x93] = WAY_STA, [0x95] = WAY_STA, [0x97] = WAY_STA,
   [0x99] = WAY_STA, [0x9d] = WAY_STA, [0x9f] = WAY_STA,
   [0x64] = WAY_STZ, [0x74] = WAY_STZ, [0x9c] = WAY_STZ, [0x9e] = WAY_STZ,
   [0x24] = WAY_BIT, [0x2c] = WAY_BIT, [0x34] = WAY_BIT, [0x3c] = WAY_BIT,
   [0xa6] = WAY_LDX, [0xb6] = WAY_LDX, [0xae] = WAY_LDX, [0xbe] = WAY_LDX,
   [0xa4] = WAY_LDY, [0xb4] = WAY_LDY, [0xac] = WAY_LDY, [0xbc] = WAY_LDY,
   [0xe4] = WAY_CPX, [0xec] = WAY_CPX, [0xc4] = WAY_CPY, [0xcc] = WAY_CPY,
   [0x86] = WAY_STX, [0x96] = WAY_STX, [0x8e] = WAY_STX,
   [0x84] = WAY_STY, [0x94] = WAY_STY, [0x8c] = WAY_STY
};

#define F8(name)   [WAY_##name & 15] = &&f8_##name,
#define F16(name)  [WAY_##name & 15] = &&f16_##name,
#define LOADS(X)   X(ORA) X(AND) X(EOR) X(ADC) X(LDA) X(CMP) X(SBC) X(BIT) X(LDX) X(LDY) X(CPX) X(CPY)
#define FINISH8    LOADS(F8)
#define FINISH16   LOADS(F16)

/* Between the local variables and the old code's structures: REGS has
 * the registers and flags, and PTRS the pointers */
#define SAVE_REGISTERS(REGS, PTRS) \
   REGS.Registers.A.W = a; \
   REGS.Registers.X.W = x; \
   REGS.Registers.Y.W = y; \
   REGS.Registers.S.W = s; \
   REGS.Registers.D.W = d; \
   REGS.Registers.DB = db >> 16; \
   REGS.ShiftedDB = db; \
   REGS.Registers.PB = F->pb >> 16; \
   REGS.ShiftedPB = F->pb; \
   REGS.Registers.PL = F->pl; \
   REGS._Carry = cf; \
   REGS._Zero = (nz & 0xffff) != 0; \
   REGS._Negative = nz < 0 ? 0x80 : 0; \
   REGS._Overflow = (vf >> 15) & 1; \
   PTRS.PCBase = F->pcbase;
#define LOAD_REGISTERS(REGS, PTRS) \
   a = REGS.Registers.A.W; \
   x = REGS.Registers.X.W; \
   y = REGS.Registers.Y.W; \
   s = REGS.Registers.S.W; \
   d = REGS.Registers.D.W; \
   db = REGS.ShiftedDB; \
   F->pb = REGS.ShiftedPB; \
   F->pl = REGS.Registers.PL; \
   cf = REGS._Carry; \
   nz = (REGS._Zero != 0) | ((uint32_t) (REGS._Negative & 0x80) << 24); \
   vf = (uint32_t) REGS._Overflow << 15; \
   tab = tabs[(REGS.Registers.P.W & (Emulation | Decimal)) ? 4 : (F->pl >> 4) & 3]; \
   F->pcbase = PTRS.PCBase;

#endif
