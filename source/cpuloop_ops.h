/*
 * The 65816's instructions, for cpuloop.c, which includes this file once for
 * the main CPU and once for the SA-1.
 *
 * These are the versions for native mode with the decimal flag clear. In
 * emulation mode, with the decimal flag set, and for the instructions that
 * are rare or strange (BRK, COP, RTI, SED, STP, WAI, WDM, XCE), "slow_op" runs
 * the old functions in cpuops.c.
 *
 * The registers are local variables:
 *   a, x, y, s, d   0 to 0xffff; x and y are below 0x100 with the X flag set
 *   db              the data bank << 16
 *   nz              N is its sign bit, and Z is set if its low 16 bits are 0
 *   cf              C, 0 or 1
 *   vf              V is bit 15
 *   pc              pointer to the next byte of the program
 * The other flags are up to date in F->pl, and the program bank << 16 is F->pb.
 * BUS() has what will be read from an address where there is nothing: that's
 * the last byte which was on the data bus, as far as the old functions know.
 *
 * An access to something that is not plain memory leaves for "slow", at the end
 * of this file. If the instruction does more than one access, the old function
 * does it from its start. So nothing that it depends on may have changed by
 * then: registers and memory change after the last access that can leave.
 * That's why the reads and writes are told how many bytes of the instruction
 * are behind pc.
 */

/* An instruction for any M and X, one for each M, and one for each X. The
 * length is for "start", which the next event may want to know. */
#define LENGTH(op)   length[0x##op]
#define LENGTHM(op)  (length[0x##op] + ((0x##op & 0x1f) == 0x09)) /* #16-bit */
#define LENGTHX(op)  (length[0x##op] + ((0x##op & 0x9d) == 0x80))
#define OPC(op, body)  op_##op: { uint32_t v, t; (void) v; (void) t; body } NEXT(pc - LENGTH(op))
#define OPM(op, body8, body16) \
   m1_##op: { uint32_t v, t; (void) v; (void) t; body8 } NEXT(pc - LENGTH(op)) \
   m0_##op: { uint32_t v, t; (void) v; (void) t; body16 } NEXT(pc - LENGTHM(op))
#define OPX(op, body8, body16) \
   x1_##op: { uint32_t v, t; (void) v; (void) t; body8 } NEXT(pc - LENGTH(op)) \
   x0_##op: { uint32_t v, t; (void) v; (void) t; body16 } NEXT(pc - LENGTHX(op))
/* One that jumps */
#define OPJ(op, body)  op_##op: { uint32_t v, t; (void) v; (void) t; start = pc - 1; body } NEXT(start)

#define IMM8   (pc[0])
#define IMM16  (pc[0] | (pc[1] << 8))
#define IMM24  (pc[0] | (pc[1] << 8) | (pc[2] << 16))

#define NZ8(value)   nz = (int8_t) (value);
#define NZ16(value)  nz = (int16_t) (value);
#define ZERO         (!(nz & 0xffff))
#define NEGATIVE     (nz < 0)
/* Z alone, from the low 16 bits of a value */
#define ZONLY(value) nz = (nz & 0x80000000) | (value);

/* Addressing modes: they set ea */
#define DP     ea = (IMM8 + d) & 0xffff; pc++; CYC(ms)
#define DPX    ea = (IMM8 + d + x) & 0xffff; pc++; CYC(ms + ONE)
#define DPY    ea = (IMM8 + d + y) & 0xffff; pc++; CYC(ms + ONE)
#define SR     ea = (IMM8 + s) & 0xffff; pc++; CYC(ms + ONE)
#define ABS    ea = IMM16 | db; pc += 2; CYC(2 * ms)
#define ABX    ea = (IMM16 + db + x) & 0xffffff; pc += 2; CYC(2 * ms)
#define ABY    ea = (IMM16 + db + y) & 0xffffff; pc += 2; CYC(2 * ms)
#define LNG    ea = IMM24; pc += 3; CYC(3 * ms)
#define LNX    ea = (IMM24 + x) & 0xffffff; pc += 3; CYC(3 * ms)
#define DPI    DP PTR16(t, 2) ea = t | db;
#define DPIY   DP PTR16(t, 2) ea = (t + db + y) & 0xffffff;
#define DPXI   ea = (IMM8 + d + x) & 0xffff; pc++; CYC(ms) PTR16(t, 2) ea = t | db; CYC(ONE)
#define DPIL   DP PTR24(t, 2) ea = t;
#define DPILY  DP PTR24(t, 2) ea = (t + y) & 0xffffff;
#define SRIY   ea = (IMM8 + s) & 0xffff; pc++; CYC(ms + TWO) PTR16(t, 2) ea = (t + db + y) & 0xffffff;

/* The last byte of an address stays on the bus: it's from the operand or, if
 * the instruction reads the data that a pointer points to, from the pointer */
#define LASTOP  BUS(pc[-1])
#define LASTP2  BUS(t >> 8)
#define LASTP3  BUS(t >> 16)

#define IMM_8   v = IMM8; pc++; CYC(ms)
#define IMM_16  v = IMM16; pc += 2; CYC(2 * ms)
/* The old ADC and SBC read their operand as data */
#define IMMRD8   ea = F->pb + (pc - F->pcbase); pc++; RD8(v, 2)
#define IMMRD16  ea = F->pb + (pc - F->pcbase); pc += 2; RD16(v, 3)

/* What the instructions do with a value v */
#define ORA8   a |= v; NZ8(a)
#define ORA16  a |= v; NZ16(a)
#define AND8   a &= v | 0xff00; NZ8(a)
#define AND16  a &= v; NZ16(a)
#define EOR8   a ^= v; NZ8(a)
#define EOR16  a ^= v; NZ16(a)
#define LDA8   a = (a & 0xff00) | v; NZ8(v)
#define LDA16  a = v; NZ16(v)
#define ADC8 \
   { \
      uint32_t r_ = (a & 0xff) + v + cf; \
      vf = (~(a ^ v) & (v ^ r_)) << 8; \
      cf = r_ >> 8; \
      a = (a & 0xff00) | (r_ & 0xff); \
      NZ8(r_) \
   }
#define ADC16 \
   { \
      uint32_t r_ = a + v + cf; \
      vf = ~(a ^ v) & (v ^ r_); \
      cf = r_ >> 16; \
      a = r_ & 0xffff; \
      NZ16(r_) \
   }
#define SBC8   v ^= 0xff; ADC8
#define SBC16  v ^= 0xffff; ADC16
#define COMPARE8(reg)  { int32_t r_ = (int32_t) (reg) - (int32_t) v; cf = r_ >= 0; NZ8(r_) }
#define COMPARE16(reg) { int32_t r_ = (int32_t) (reg) - (int32_t) v; cf = r_ >= 0; NZ16(r_) }
#define CMP8   COMPARE8(a & 0xff)
#define CMP16  COMPARE16(a)
#define BIT8   vf = v << 9; nz = (v << 24) | (v & a & 0xff);
#define BIT16  vf = v << 1; nz = (v << 16) | (v & a);

#define ASL8   cf = v >> 7; v = (v << 1) & 0xff; NZ8(v)
#define ASL16  cf = v >> 15; v = (v << 1) & 0xffff; NZ16(v)
#define LSR8   cf = v & 1; v >>= 1; NZ8(v)
#define LSR16  cf = v & 1; v >>= 1; NZ16(v)
#define ROL8   v = (v << 1) | cf; cf = v >> 8; v &= 0xff; NZ8(v)
#define ROL16  v = (v << 1) | cf; cf = v >> 16; v &= 0xffff; NZ16(v)
#define ROR8   v |= cf << 8; cf = v & 1; v >>= 1; NZ8(v)
#define ROR16  v |= cf << 16; cf = v & 1; v >>= 1; NZ16(v)
#define INC8   v = (v + 1) & 0xff; NZ8(v)
#define INC16  v = (v + 1) & 0xffff; NZ16(v)
#define DEC8   v = (v - 1) & 0xff; NZ8(v)
#define DEC16  v = (v - 1) & 0xffff; NZ16(v)
#define TSB8   ZONLY(v & a & 0xff) v |= a & 0xff;
#define TSB16  ZONLY(v & a) v |= a;
#define TRB8   ZONLY(v & a & 0xff) v &= ~a;
#define TRB16  ZONLY(v & a) v &= ~a;

/* The fifteen addressing modes of the instructions between A and memory */
#define ALU(H, I, OP) \
   OPM(H##1, DPXI LASTP2 RD8(v, 2) OP##8, DPXI LASTP2 RD16(v, 2) OP##16) \
   OPM(H##3, SR LASTOP RDZ8(v, 2) OP##8, SR LASTOP RDZ16(v, 2) OP##16) \
   OPM(H##5, DP LASTOP RDZ8(v, 2) OP##8, DP LASTOP RDZ16(v, 2) OP##16) \
   OPM(H##7, DPIL LASTP3 RD8(v, 2) OP##8, DPIL LASTP3 RD16(v, 2) OP##16) \
   OPM(H##D, ABS LASTOP RD8(v, 3) OP##8, ABS LASTOP RD16(v, 3) OP##16) \
   OPM(H##F, LNG LASTOP RD8(v, 4) OP##8, LNG LASTOP RD16(v, 4) OP##16) \
   OPM(I##1, DPIY LASTP2 RD8(v, 2) OP##8, DPIY LASTP2 RD16(v, 2) OP##16) \
   OPM(I##2, DPI LASTP2 RD8(v, 2) OP##8, DPI LASTP2 RD16(v, 2) OP##16) \
   OPM(I##3, SRIY LASTP2 RD8(v, 2) OP##8, SRIY LASTP2 RD16(v, 2) OP##16) \
   OPM(I##5, DPX LASTOP RDZ8(v, 2) OP##8, DPX LASTOP RDZ16(v, 2) OP##16) \
   OPM(I##7, DPILY LASTP3 RD8(v, 2) OP##8, DPILY LASTP3 RD16(v, 2) OP##16) \
   OPM(I##9, ABY LASTOP RD8(v, 3) OP##8, ABY LASTOP RD16(v, 3) OP##16) \
   OPM(I##D, ABX LASTOP RD8(v, 3) OP##8, ABX LASTOP RD16(v, 3) OP##16) \
   OPM(I##F, LNX LASTOP RD8(v, 4) OP##8, LNX LASTOP RD16(v, 4) OP##16)

   ALU(0, 1, ORA)
   ALU(2, 3, AND)
   ALU(4, 5, EOR)
   ALU(6, 7, ADC)
   ALU(A, B, LDA)
   ALU(C, D, CMP)
   ALU(E, F, SBC)

   OPM(09, IMM_8 ORA8, IMM_16 ORA16)
   OPM(29, IMM_8 AND8, IMM_16 AND16)
   OPM(49, IMM_8 EOR8, IMM_16 EOR16)
   OPM(69, IMMRD8 ADC8, IMMRD16 ADC16)
   OPM(89, IMM_8 ZONLY(v & a & 0xff), IMM_16 ZONLY(v & a))
   OPM(A9, IMM_8 LDA8, IMM_16 LDA16)
   OPM(C9, IMM_8 CMP8, IMM_16 CMP16)
   OPM(E9, IMMRD8 SBC8, IMMRD16 SBC16)

   OPM(24, DP LASTOP RDZ8(v, 2) BIT8, DP LASTOP RDZ16(v, 2) BIT16)
   OPM(2C, ABS LASTOP RD8(v, 3) BIT8, ABS LASTOP RD16(v, 3) BIT16)
   OPM(34, DPX LASTOP RDZ8(v, 2) BIT8, DPX LASTOP RDZ16(v, 2) BIT16)
   OPM(3C, ABX LASTOP RD8(v, 3) BIT8, ABX LASTOP RD16(v, 3) BIT16)

/* STA */
   OPM(81, DPXI LASTOP WR8(a, 2) CYC(XONE), DPXI LASTOP WR16(a, 2) CYC(XONE))
   OPM(83, SR WRZ8(a, 2), SR WRZ16(a, 2))
   OPM(85, DP WRZ8(a, 2), DP WRZ16(a, 2))
   OPM(87, DPIL LASTOP WR8(a, 2), DPIL LASTOP WR16(a, 2))
   OPM(8D, ABS WR8(a, 3), ABS WR16(a, 3))
   OPM(8F, LNG WR8(a, 4), LNG WR16(a, 4))
   OPM(91, DPIY LASTOP WR8(a, 2), DPIY LASTOP WR16(a, 2))
   OPM(92, DPI LASTOP WR8(a, 2), DPI LASTOP WR16(a, 2))
   OPM(93, SRIY LASTOP WR8(a, 2), SRIY LASTOP WR16(a, 2))
   OPM(95, DPX WRZ8(a, 2), DPX WRZ16(a, 2))
   OPM(97, DPILY LASTOP WR8(a, 2), DPILY LASTOP WR16(a, 2))
   OPM(99, ABY WR8(a, 3), ABY WR16(a, 3))
   OPM(9D, ABX WR8(a, 3), ABX WR16(a, 3))
   OPM(9F, LNX WR8(a, 4), LNX WR16(a, 4))

/* STZ, STX, STY */
   OPM(64, DP WRZ8(0, 2), DP WRZ16(0, 2))
   OPM(74, DPX WRZ8(0, 2), DPX WRZ16(0, 2))
   OPM(9C, ABS WR8(0, 3), ABS WR16(0, 3))
   OPM(9E, ABX WR8(0, 3), ABX WR16(0, 3))
   OPX(86, DP WRZ8(x, 2), DP WRZ16(x, 2))
   OPX(96, DPY WRZ8(x, 2), DPY WRZ16(x, 2))
   OPX(8E, ABS WR8(x, 3), ABS WR16(x, 3))
   OPX(84, DP WRZ8(y, 2), DP WRZ16(y, 2))
   OPX(94, DPX WRZ8(y, 2), DPX WRZ16(y, 2))
   OPX(8C, ABS WR8(y, 3), ABS WR16(y, 3))

/* LDX, LDY, CPX, CPY */
   OPX(A2, IMM_8 x = v; NZ8(v), IMM_16 x = v; NZ16(v))
   OPX(A6, DP LASTOP RDZ8(v, 2) x = v; NZ8(v), DP LASTOP RDZ16(v, 2) x = v; NZ16(v))
   OPX(B6, DPY LASTOP RDZ8(v, 2) x = v; NZ8(v), DPY LASTOP RDZ16(v, 2) x = v; NZ16(v))
   OPX(AE, ABS LASTOP RD8(v, 3) x = v; NZ8(v), ABS LASTOP RD16(v, 3) x = v; NZ16(v))
   OPX(BE, ABY LASTOP RD8(v, 3) x = v; NZ8(v), ABY LASTOP RD16(v, 3) x = v; NZ16(v))
   OPX(A0, IMM_8 y = v; NZ8(v), IMM_16 y = v; NZ16(v))
   OPX(A4, DP LASTOP RDZ8(v, 2) y = v; NZ8(v), DP LASTOP RDZ16(v, 2) y = v; NZ16(v))
   OPX(B4, DPX LASTOP RDZ8(v, 2) y = v; NZ8(v), DPX LASTOP RDZ16(v, 2) y = v; NZ16(v))
   OPX(AC, ABS LASTOP RD8(v, 3) y = v; NZ8(v), ABS LASTOP RD16(v, 3) y = v; NZ16(v))
   OPX(BC, ABX LASTOP RD8(v, 3) y = v; NZ8(v), ABX LASTOP RD16(v, 3) y = v; NZ16(v))
   OPX(E0, IMM_8 COMPARE8(x), IMM_16 COMPARE16(x))
   OPX(E4, DP LASTOP RDZ8(v, 2) COMPARE8(x), DP LASTOP RDZ16(v, 2) COMPARE16(x))
   OPX(EC, ABS LASTOP RD8(v, 3) COMPARE8(x), ABS LASTOP RD16(v, 3) COMPARE16(x))
   OPX(C0, IMM_8 COMPARE8(y), IMM_16 COMPARE16(y))
   OPX(C4, DP LASTOP RDZ8(v, 2) COMPARE8(y), DP LASTOP RDZ16(v, 2) COMPARE16(y))
   OPX(CC, ABS LASTOP RD8(v, 3) COMPARE8(y), ABS LASTOP RD16(v, 3) COMPARE16(y))

/*
 * The instructions that change memory. RM8 and RM16 read, and make sure that
 * the write that follows (WM8, WM16) can't leave for "slow". RMZ and WMZ are
 * the same for the direct page.
 */
#define RMW(D, OP) \
   OPM(D##6, DP LASTOP CYC(ONE) RMZ8(v, 2) OP##8 WMZ8(v, 2), DP LASTOP CYC(ONE) RMZ16(v, 2) OP##16 WMZ16(v, 2)) \
   OPM(D##E, ABS LASTOP CYC(ONE) RM8(v, 3) OP##8 WM8(v), ABS LASTOP CYC(ONE) RM16(v, 3) OP##16 WM16(v))
#define RMWX(D, OP) \
   OPM(D##6, DPX LASTOP CYC(ONE) RMZ8(v, 2) OP##8 WMZ8(v, 2), DPX LASTOP CYC(ONE) RMZ16(v, 2) OP##16 WMZ16(v, 2)) \
   OPM(D##E, ABX LASTOP CYC(ONE) RM8(v, 3) OP##8 WM8(v), ABX LASTOP CYC(ONE) RM16(v, 3) OP##16 WM16(v))

   RMW(0, ASL)
   RMWX(1, ASL)
   RMW(2, ROL)
   RMWX(3, ROL)
   RMW(4, LSR)
   RMWX(5, LSR)
   RMW(6, ROR)
   RMWX(7, ROR)
   RMW(C, DEC)
   RMWX(D, DEC)
   RMW(E, INC)
   RMWX(F, INC)

   OPM(04, DP LASTOP CYC(ONE) RMZ8(v, 2) TSB8 WMZ8(v, 2), DP LASTOP CYC(ONE) RMZ16(v, 2) TSB16 WMZ16(v, 2))
   OPM(0C, ABS LASTOP CYC(ONE) RM8(v, 3) TSB8 WM8(v), ABS LASTOP CYC(ONE) RM16(v, 3) TSB16 WM16(v))
   OPM(14, DP LASTOP CYC(ONE) RMZ8(v, 2) TRB8 WMZ8(v, 2), DP LASTOP CYC(ONE) RMZ16(v, 2) TRB16 WMZ16(v, 2))
   OPM(1C, ABS LASTOP CYC(ONE) RM8(v, 3) TRB8 WM8(v), ABS LASTOP CYC(ONE) RM16(v, 3) TRB16 WM16(v))

/* The same on A */
#define ONA8(OP)   CYC(ONE) v = a & 0xff; OP a = (a & 0xff00) | v;
#define ONA16(OP)  CYC(ONE) v = a; OP a = v;
   OPM(0A, ONA8(ASL8), ONA16(ASL16))
   OPM(2A, ONA8(ROL8), ONA16(ROL16))
   OPM(4A, ONA8(LSR8), ONA16(LSR16))
   OPM(6A, ONA8(ROR8), ONA16(ROR16))
   OPM(1A, CLRWAIT ONA8(INC8), CLRWAIT ONA16(INC16))
   OPM(3A, CLRWAIT ONA8(DEC8), CLRWAIT ONA16(DEC16))

   OPX(E8, CYC(ONE) CLRWAIT x = (x + 1) & 0xff; NZ8(x), CYC(ONE) CLRWAIT x = (x + 1) & 0xffff; NZ16(x))
   OPX(C8, CYC(ONE) CLRWAIT y = (y + 1) & 0xff; NZ8(y), CYC(ONE) CLRWAIT y = (y + 1) & 0xffff; NZ16(y))
   OPX(CA, CYC(ONE) CLRWAIT x = (x - 1) & 0xff; NZ8(x), CYC(ONE) CLRWAIT x = (x - 1) & 0xffff; NZ16(x))
   OPX(88, CYC(ONE) CLRWAIT y = (y - 1) & 0xff; NZ8(y), CYC(ONE) CLRWAIT y = (y - 1) & 0xffff; NZ16(y))

/* From register to register */
   OPX(AA, CYC(ONE) x = a & 0xff; NZ8(x), CYC(ONE) x = a; NZ16(x))
   OPX(A8, CYC(ONE) y = a & 0xff; NZ8(y), CYC(ONE) y = a; NZ16(y))
   OPM(8A, CYC(ONE) a = (a & 0xff00) | (x & 0xff); NZ8(a), CYC(ONE) a = x; NZ16(a))
   OPM(98, CYC(ONE) a = (a & 0xff00) | (y & 0xff); NZ8(a), CYC(ONE) a = y; NZ16(a))
   OPX(9B, CYC(ONE) y = x; NZ8(y), CYC(ONE) y = x; NZ16(y))
   OPX(BB, CYC(ONE) x = y; NZ8(x), CYC(ONE) x = y; NZ16(x))
   OPX(BA, CYC(ONE) x = s & 0xff; NZ8(x), CYC(ONE) x = s; NZ16(x))
   OPC(9A, CYC(ONE) s = x;)
   OPC(1B, CYC(ONE) s = a;)
   OPC(3B, CYC(ONE) a = s; NZ16(a))
   OPC(5B, CYC(ONE) d = a; NZ16(d))
   OPC(7B, CYC(ONE) a = d; NZ16(a))
   OPC(EB, a = (a >> 8) | ((a & 0xff) << 8); NZ8(a) CYC(TWO))
   OPC(EA, CYC(ONE))

/* Flags */
   OPC(18, cf = 0; CYC(ONE))
   OPC(38, cf = 1; CYC(ONE))
   OPC(B8, vf = 0; CYC(ONE))
   OPC(D8, CYC(ONE))
   OPC(58, F->pl &= ~IRQ; CYC(ONE) IRQFLAG(1))
   OPC(78, F->pl |= IRQ; CYC(ONE))

   op_C2: /* REP */
   {
      uint32_t bits = IMM8;
      uint32_t p = F->pl & ~bits;

      pc++;
      CYC(ms + ONE)
      F->pl = p;
      tab = tabs[(p >> 4) & 3];
      if (bits & ~(MemoryFlag | IndexFlag))
      {
         if (bits & Carry)
            cf = 0;
         if (bits & Zero)
            nz = (nz & 0x80000000) | 1;
         if (bits & Negative)
            nz = (nz & 0xffff) != 0;
         if (bits & Overflow)
            vf = 0;
         if (bits & IRQ)
         {
            IRQFLAG(2)
         }
      }
   }
   NEXT(pc - 2)

   op_E2: /* SEP */
   {
      uint32_t bits = IMM8;
      uint32_t p = F->pl | bits;

      pc++;
      CYC(ms + ONE)
      F->pl = p;
      tab = tabs[(p >> 4) & 3];
      if (p & IndexFlag)
      {
         x &= 0xff;
         y &= 0xff;
      }
      if (bits & ~(MemoryFlag | IndexFlag))
      {
         if (bits & Carry)
            cf = 1;
         if (bits & Zero)
            nz &= 0x80000000;
         if (bits & Negative)
            nz = (nz & 0xffff) | 0x80000000;
         if (bits & Overflow)
            vf = 0x8000;
         if (bits & Decimal)
            tab = tabs[4];
      }
   }
   NEXT(pc - 2)

/* The stack */
   OPC(08, /* PHP */
      v = (F->pl & ~(Zero | Negative | Carry | Overflow)) | cf | (ZERO << 1) |
          ((uint32_t) NEGATIVE << 7) | ((vf >> 9) & Overflow);
      PUSH8(v, 1)
      F->pl = v;
      CYC(ONE))
   op_28: /* PLP */
   {
      uint32_t v;

      CYC(TWO)
      PULL8(v, 1)
      F->pl = v;
      cf = v & Carry;
      nz = ((v & Negative) << 24) | (~(v >> 1) & 1);
      vf = (v & Overflow) << 9;
      tab = tabs[(v >> 4) & 3];
      if (v & IndexFlag)
      {
         x &= 0xff;
         y &= 0xff;
      }
      if (v & Decimal)
         tab = tabs[4];
      IRQFLAG(1)
   }
   NEXT(pc - 1)
   OPM(48, PUSH8(a, 1) CYC(ONE), PUSH16(a, 1) CYC(ONE))
   OPX(DA, PUSH8(x, 1) CYC(ONE), PUSH16(x, 1) CYC(ONE))
   OPX(5A, PUSH8(y, 1) CYC(ONE), PUSH16(y, 1) CYC(ONE))
   OPM(68, CYC(TWO) PULL8(v, 1) LDA8, CYC(TWO) PULL16(v, 1) LDA16)
   OPX(FA, CYC(TWO) PULL8(v, 1) x = v; NZ8(v), CYC(TWO) PULL16(v, 1) x = v; NZ16(v))
   OPX(7A, CYC(TWO) PULL8(v, 1) y = v; NZ8(v), CYC(TWO) PULL16(v, 1) y = v; NZ16(v))
   OPC(8B, PUSH8(db >> 16, 1) CYC(ONE))
   OPC(4B, PUSH8(F->pb >> 16, 1) CYC(ONE))
   OPC(0B, PUSH16(d, 1) CYC(ONE))
   OPC(AB, CYC(TWO) PULL8(v, 1) db = v << 16; NZ8(v))
   OPC(2B, CYC(TWO) PULL16(v, 1) d = v; NZ16(v))
   OPC(F4, v = IMM16; pc += 2; CYC(2 * ms) PUSH16(v, 3))
   OPC(D4, DP LASTOP PTR16(v, 2) PUSH16(v, 2))
   OPC(62, v = IMM16; pc += 2; CYC(2 * ms + ONE) v = (v + (pc - F->pcbase)) & 0xffff; PUSH16(v, 3))

/* Branches */
#define BRANCH(op, condition) \
   op_##op: \
   { \
      int32_t offset = (int8_t) IMM8; \
      pc++; \
      CYC(ms) \
      if (condition) \
      { \
         uint8_t* base = F->pcbase; \
         start = pc - 2; \
         pc = base + ((pc + offset - base) & 0xffff); \
         CYC(ONE) \
         LOOPED \
         NEXT(start) \
      } \
   } \
   NEXT(pc - 2)

   BRANCH(10, !NEGATIVE)
   BRANCH(30, NEGATIVE)
   BRANCH(50, !(vf & 0x8000))
   BRANCH(70, vf & 0x8000)
   BRANCH(80, 1)
   BRANCH(90, !cf)
   BRANCH(B0, cf)
   BRANCH(D0, !ZERO)
   BRANCH(F0, ZERO)

/* Jumps: JUMP comes last */
   OPJ(82, v = IMM16; pc += 2; CYC(2 * ms + ONE) v = (v + (pc - F->pcbase)) & 0xffff; JUMP(F->pb | v))
   OPJ(4C, v = IMM16; CYC(2 * ms) JUMP(F->pb | v))
   OPJ(5C, v = IMM24; CYC(3 * ms) F->pb = v & 0xff0000; JUMP(v))
   OPJ(6C, ea = IMM16; pc += 2; LASTOP CYC(2 * ms) RD16(v, 3) JUMP(F->pb | v))
   OPJ(7C, ea = F->pb | ((IMM16 + x) & 0xffff); pc += 2; LASTOP CYC(2 * ms) RD16(v, 3) CYC(ONE) JUMP(F->pb | v))
   OPJ(DC, ea = IMM16; pc += 2; LASTOP CYC(2 * ms) RD16(v, 3) ea += 2; RD8(t, 3) CYC(TWO) v |= t << 16;
      F->pb = v & 0xff0000; JUMP(v))
   OPJ(20, t = IMM16; pc += 2; CYC(2 * ms) v = pc - 1 - F->pcbase; PUSH16(v, 3) CYC(ONE) JUMP(F->pb | t))
   OPJ(FC, ea = F->pb | ((IMM16 + x) & 0xffff); pc += 2; LASTOP CYC(2 * ms) RD16A(t, 3)
      v = pc - 1 - F->pcbase; PUSH16(v, 3) CYC(ONE) JUMP(F->pb | t))
   OPJ(22, t = IMM24; pc += 3; CYC(3 * ms) v = pc - 1 - F->pcbase; PUSH24(F->pb >> 16, v, 4)
      F->pb = t & 0xff0000; JUMP(t))
   OPJ(60, PULL16(v, 1) CYC(3 * ONE) JUMP(F->pb | ((v + 1) & 0xffff)))
   OPJ(6B, PULL24(v, t, 1) CYC(TWO) t <<= 16; F->pb = t; JUMP(t | ((v + 1) & 0xffff)))

/* Block moves: one byte each time */
#define MOVE(step, mask) \
      start = pc - 1; \
      t = pc[0]; \
      ea = (pc[1] << 16) | x; \
      pc += 2; \
      LASTOP \
      CYC(2 * ms + TWO) \
      db = t << 16; \
      RD8A(v, 3) \
      ea = db | y; \
      WR8A(v, 3) \
      x = (x + (step)) & (mask); \
      y = (y + (step)) & (mask); \
      a = (a - 1) & 0xffff; \
      if (a != 0xffff) \
         pc -= 3;
   x1_54: { uint32_t v, t; MOVE(1, 0xff) } NEXT(start)
   x0_54: { uint32_t v, t; MOVE(1, 0xffff) } NEXT(start)
   x1_44: { uint32_t v, t; MOVE(-1, 0xff) } NEXT(start)
   x0_44: { uint32_t v, t; MOVE(-1, 0xffff) } NEXT(start)

slow: /* SLOW_LOAD or SLOW_STORE does the access, if that's all there is to do */
   SLOW_START
   {
      uint32_t way = ways[*pc];
      uint32_t v;
      bool     wide;

      if (way)
      {
         wide = !(F->pl & (way >= WAY_LDX ? IndexFlag : MemoryFlag));
         start = pc;
         pc += length[*pc];
         SLOW_PATH
         if (way & WAY_STORE)
         {
            v = way == WAY_STA ? a : way == WAY_STX ? x : way == WAY_STY ? y : 0;
            SLOW_STORE(v, wide)
            NEXT(start)
         }
         SLOW_LOAD(v, wide)
         goto *(wide ? finish16 : finish8)[way & 15];
      }
      goto old;

#define FINISH(name, body8, body16) \
      f8_##name: { body8 } NEXT(start) \
      f16_##name: { body16 } NEXT(start)
      FINISH(ORA, ORA8, ORA16)
      FINISH(AND, AND8, AND16)
      FINISH(EOR, EOR8, EOR16)
      FINISH(ADC, ADC8, ADC16)
      FINISH(LDA, LDA8, LDA16)
      FINISH(CMP, CMP8, CMP16)
      FINISH(SBC, SBC8, SBC16)
      FINISH(BIT, BIT8, BIT16)
      FINISH(LDX, x = v; NZ8(v), x = v; NZ16(v))
      FINISH(LDY, y = v; NZ8(v), y = v; NZ16(v))
      FINISH(CPX, COMPARE8(x), COMPARE16(x))
      FINISH(CPY, COMPARE8(y), COMPARE16(y))
   }
