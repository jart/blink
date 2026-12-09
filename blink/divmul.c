/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2022 Justin Alexander Roberts Tunney                               │
│                                                                              │
│ Permission to use, copy, modify, and/or distribute this software for         │
│ any purpose with or without fee is hereby granted, provided that the         │
│ above copyright notice and this permission notice appear in all copies.      │
│                                                                              │
│ THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL                │
│ WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED                │
│ WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE             │
│ AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL         │
│ DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR        │
│ PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER               │
│ TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR             │
│ PERFORMANCE OF THIS SOFTWARE.                                                │
╚─────────────────────────────────────────────────────────────────────────────*/
#include <limits.h>
#include "blink/alu.h"
#include "blink/assert.h"
#include "blink/builtin.h"
#include "blink/bus.h"
#include "blink/dubble.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"

void OpDivAlAhAxEbSigned(P) {
  i8 y, r;
  i16 x, q;
  x = Get16(m->ax);
  y = Load8(GetModrmRegisterBytePointerRead1(A));
  if (!y)
    RaiseDivideError(m);
  if (x == INT16_MIN)
    RaiseDivideError(m);
  q = x / y;
  r = x % y;
  if (q != (i8)q)
    RaiseDivideError(m);
  m->al = q & 0xff;
  m->ah = r & 0xff;
}

void OpDivAlAhAxEbUnsigned(P) {
  u8 y, r;
  u16 x, q;
  x = Get16(m->ax);
  y = Load8(GetModrmRegisterBytePointerRead1(A));
  if (!y)
    RaiseDivideError(m);
  q = x / y;
  r = x % y;
  if (q > UINT8_MAX)
    RaiseDivideError(m);
  m->al = q & 0xff;
  m->ah = r & 0xff;
}

static void OpDivRdxRaxEvqpSigned64(P, u8 *p) {
  i64 d;
  u64 ud;
  bool nneg, dneg;
  struct Quorem qr;
  struct Dubble n;
  n.lo = Get64(m->ax);
  n.hi = Get64(m->dx);
  d = Load64(p);
  nneg = (i64)n.hi < 0;
  dneg = d < 0;
  ud = dneg ? -(u64)d : (u64)d;
  if (nneg)
    n = DubbleNeg(n);
  // quotient magnitude must fit in 64 bits; this also catches d=0, and
  // the most negative dividend, whose negation leaves hi = 2^63 >= ud
  if (n.hi >= ud)
    RaiseDivideError(m);
  qr = DubbleUdiv(n.hi, n.lo, ud);
  if (nneg ^ dneg) {
    if (qr.quo > (u64)INT64_MIN)
      RaiseDivideError(m);
    qr.quo = -qr.quo;
  } else if (qr.quo > INT64_MAX) {
    RaiseDivideError(m);
  }
  Put64(m->ax, qr.quo);
  Put64(m->dx, nneg ? -qr.rem : qr.rem);
}

static void OpDivRdxRaxEvqpSigned32(P, u8 *p) {
  i32 y, r;
  i64 x, q;
  x = (u64)Get32(m->dx) << 32 | Get32(m->ax);
  y = Load32(p);
  if (!y)
    RaiseDivideError(m);
  if (x == INT64_MIN)
    RaiseDivideError(m);
  q = x / y;
  r = x % y;
  if (q != (i32)q)
    RaiseDivideError(m);
  Put64(m->ax, (u32)q);
  Put64(m->dx, (u32)r);
}

static void OpDivRdxRaxEvqpSigned16(P, u8 *p) {
  i16 y, r;
  i32 x, q;
  x = (u32)Get16(m->dx) << 16 | Get16(m->ax);
  y = Load16(p);
  if (!y)
    RaiseDivideError(m);
  if (x == INT32_MIN)
    RaiseDivideError(m);
  q = x / y;
  r = x % y;
  if (q != (i16)q)
    RaiseDivideError(m);
  Put16(m->ax, q);
  Put16(m->dx, r);
}

static void OpDivRdxRaxEvqpUnsigned16(P, u8 *p) {
  u16 y, r;
  u32 x, q;
  x = (u32)Get16(m->dx) << 16 | Get16(m->ax);
  y = Load16(p);
  if (!y)
    RaiseDivideError(m);
  q = x / y;
  r = x % y;
  if (q > UINT16_MAX)
    RaiseDivideError(m);
  Put16(m->ax, q);
  Put16(m->dx, r);
}

static void OpDivRdxRaxEvqpUnsigned32(P, u8 *p) {
  u32 y, r;
  u64 x, q;
  x = (u64)Get32(m->dx) << 32 | Get32(m->ax);
  y = Load32(p);
  if (!y)
    RaiseDivideError(m);
  q = x / y;
  r = x % y;
  if (q > UINT32_MAX)
    RaiseDivideError(m);
  Put64(m->ax, (u32)q);
  Put64(m->dx, (u32)r);
}

static void OpDivRdxRaxEvqpUnsigned64(P, u8 *p) {
  u64 d, hi;
  struct Quorem qr;
  hi = Get64(m->dx);
  d = Load64(p);
  // quotient must fit in 64 bits; this also catches d=0
  if (hi >= d)
    RaiseDivideError(m);
  qr = DubbleUdiv(hi, Get64(m->ax), d);
  Put64(m->ax, qr.quo);
  Put64(m->dx, qr.rem);
}

void OpDivRdxRaxEvqpSigned(P) {
  u8 *p = GetModrmRegisterWordPointerReadOszRexw(A);
  if (Rexw(rde)) {
    OpDivRdxRaxEvqpSigned64(A, p);
  } else if (!Osz(rde)) {
    OpDivRdxRaxEvqpSigned32(A, p);
  } else {
    OpDivRdxRaxEvqpSigned16(A, p);
  }
}

void OpDivRdxRaxEvqpUnsigned(P) {
  u8 *p = GetModrmRegisterWordPointerReadOszRexw(A);
  if (Rexw(rde)) {
    OpDivRdxRaxEvqpUnsigned64(A, p);
  } else if (!Osz(rde)) {
    OpDivRdxRaxEvqpUnsigned32(A, p);
  } else {
    OpDivRdxRaxEvqpUnsigned16(A, p);
  }
}

void OpMulAxAlEbSigned(P) {
  u8 *p;
  i16 ax;
  unsigned of;
  p = GetModrmRegisterBytePointerRead1(A);
  ax = (i8)Get8(m->ax) * (i8)Load8(p);
  of = ax != (i8)ax;
  m->flags = SetFlag(m->flags, FLAGS_CF, of);
  m->flags = SetFlag(m->flags, FLAGS_OF, of);
  Put16(m->ax, ax);
}

void OpMulAxAlEbUnsigned(P) {
  u8 *p;
  int ax;
  unsigned of;
  p = GetModrmRegisterBytePointerRead1(A);
  ax = Get8(m->ax) * Load8(p);
  of = ax != (u8)ax;
  m->flags = SetFlag(m->flags, FLAGS_CF, of);
  m->flags = SetFlag(m->flags, FLAGS_OF, of);
  Put16(m->ax, ax);
}

static void OpMulRdxRaxEvqpSigned64(struct Machine *m, i64 x) {
  struct Dubble rdxrax = DubbleImul(Get64(m->ax), x);
  unsigned of = rdxrax.hi != (u64)((i64)rdxrax.lo >> 63);
  Put64(m->ax, rdxrax.lo);
  Put64(m->dx, rdxrax.hi);
  m->flags = SetFlag(m->flags, FLAGS_CF, of);
  m->flags = SetFlag(m->flags, FLAGS_OF, of);
}

void OpMulRdxRaxEvqpSigned(P) {
  u8 *p = GetModrmRegisterWordPointerReadOszRexw(A);
  if (Rexw(rde)) {
    OpMulRdxRaxEvqpSigned64(m, Load64(p));
    if (IsMakingPath(m)) {
      Jitter(A,
             "B"      // res0 = GetRegOrMem(RexbRm)
             "r0a1="  // arg1 = res0
             "q"      // arg0 = sav0
             "c",     // call function
             OpMulRdxRaxEvqpSigned64);
    }
  } else if (!Osz(rde)) {
    i64 edxeax = (i64)(i32)Get32(m->ax) * (i32)Load32(p);
    unsigned of = edxeax != (i32)edxeax;
    Put64(m->ax, (u32)edxeax);
    Put64(m->dx, edxeax >> 32);
    m->flags = SetFlag(m->flags, FLAGS_CF, of);
    m->flags = SetFlag(m->flags, FLAGS_OF, of);
  } else {
    i32 dxax = (i32)(i16)Get16(m->ax) * (i16)Load16(p);
    unsigned of = dxax != (i16)dxax;
    Put16(m->ax, dxax);
    Put16(m->dx, dxax >> 16);
    m->flags = SetFlag(m->flags, FLAGS_CF, of);
    m->flags = SetFlag(m->flags, FLAGS_OF, of);
  }
}

static void OpMulRdxRaxEvqpUnsigned64(struct Machine *m, u64 x) {
  struct Dubble rdxrax = DubbleMul(Get64(m->ax), x);
  unsigned of = !!rdxrax.hi;
  Put64(m->ax, rdxrax.lo);
  Put64(m->dx, rdxrax.hi);
  m->flags = SetFlag(m->flags, FLAGS_CF, of);
  m->flags = SetFlag(m->flags, FLAGS_OF, of);
}

static void OpMulRdxRaxEvqpUnsigned32(struct Machine *m, u64 x) {
  u64 edxeax;
  unsigned of;
  edxeax = (u64)Get32(m->ax) * x;
  of = (u32)edxeax != edxeax;
  Put64(m->ax, (u32)edxeax);
  Put64(m->dx, edxeax >> 32);
  m->flags = SetFlag(m->flags, FLAGS_CF, of);
  m->flags = SetFlag(m->flags, FLAGS_OF, of);
}

void OpMulRdxRaxEvqpUnsigned(P) {
  u8 *p;
  u32 dxax;
  unsigned of;
  p = GetModrmRegisterWordPointerReadOszRexw(A);
  if (Rexw(rde)) {
    OpMulRdxRaxEvqpUnsigned64(m, Load64(p));
    if (IsMakingPath(m)) {
#ifdef HAVE_INT128
      Jitter(A,
             "z3B"    // res0 = GetRegOrMem[force64bit](RexbRm)
             "s0a1="  // arg1 = machine
             "t"      // arg0 = res0
             "m",     // call micro-op
             !GetNeededFlags(m, m->ip, CF | OF) ? (u64)(uintptr_t)JustMulAxDx
                                                : (u64)(uintptr_t)MulAxDx);
#else
      Jitter(A,
             "B"      // res0 = GetRegOrMem(RexbRm)
             "r0a1="  // arg1 = res0
             "q"      // arg0 = sav0
             "c",     // call function
             OpMulRdxRaxEvqpUnsigned64);
#endif
    }
  } else if (!Osz(rde)) {
    OpMulRdxRaxEvqpUnsigned32(m, Load32(p));
    if (IsMakingPath(m)) {
      Jitter(A,
             "B"      // res0 = GetRegOrMem(RexbRm)
             "r0a1="  // arg1 = res0
             "q"      // arg0 = sav0
             "c",     // call function
             OpMulRdxRaxEvqpUnsigned32);
    }
  } else {
    dxax = (u32)(u16)Get16(m->ax) * (u16)Load16(p);
    of = (u16)dxax != dxax;
    Put16(m->ax, dxax);
    Put16(m->dx, dxax >> 16);
    m->flags = SetFlag(m->flags, FLAGS_CF, of);
    m->flags = SetFlag(m->flags, FLAGS_OF, of);
  }
}

static void AluImul(P, u8 *a, u8 *b) {
  unsigned of;
  if (Rexw(rde)) {
    struct Dubble p;
    p = DubbleImul(Get64(a), Load64(b));
    of = p.hi != (u64)((i64)p.lo >> 63);
    Put64(RegRexrReg(m, rde), p.lo);
  } else if (!Osz(rde)) {
    i64 z;
    z = (i64)(i32)Get32(a) * (i32)Load32(b);
    of = z != (i32)z;
    Put64(RegRexrReg(m, rde), (u32)z);
  } else {
    i32 z;
    z = (i32)(i16)Get16(a) * (i16)Load16(b);
    of = z != (i16)z;
    Put16(RegRexrReg(m, rde), z);
  }
  m->flags = SetFlag(m->flags, FLAGS_CF, of);
  m->flags = SetFlag(m->flags, FLAGS_OF, of);
}

void OpImulGvqpEvqp(P) {
  AluImul(A, RegRexrReg(m, rde), GetModrmRegisterWordPointerReadOszRexw(A));
#ifdef HAVE_INT128
  if (IsMakingPath(m) && Rexw(rde)) {
    Jitter(A,
           "z3A"     // res0 = GetReg[force64bit](RexrReg)
           "r0s1="   // sav1 = res0
           "z3B"     // res0 = GetRegOrMem[force64bit](RexbRm)
           "s0a2="   // arg2 = machine
           "s1a1="   // arg1 = sav1
           "t"       // arg0 = res0
           "m"       // res0 = Imul64(arg0, arg1, machine)
           "r0z3C",  // PutReg[force64bit](RexrReg, res0)
           !GetNeededFlags(m, m->ip, CF | OF) ? (u64)(uintptr_t)JustMul64
                                              : (u64)(uintptr_t)Imul64);
  }
#endif
  if (IsMakingPath(m) && !Rexw(rde) && !Osz(rde)) {
    Jitter(A,
           "z2A"     // res0 = GetReg[force32bit](RexrReg)
           "r0s1="   // sav1 = res0
           "z2B"     // res0 = GetRegOrMem[force32bit](RexbRm)
           "s0a2="   // arg2 = machine
           "s1a1="   // arg1 = sav1
           "t"       // arg0 = res0
           "m"       // res0 = Imul32(arg0, arg1, machine)
           "r0z2C",  // PutReg[force32bit](RexrReg, res0)
           !GetNeededFlags(m, m->ip, CF | OF) ? (u64)(uintptr_t)JustMul32
                                              : (u64)(uintptr_t)Imul32);
  }
}

void OpImulGvqpEvqpImm(P) {
  u8 b[8];
  Put64(b, uimm0);
  AluImul(A, GetModrmRegisterWordPointerReadOszRexw(A), b);
#ifdef HAVE_INT128
  if (IsMakingPath(m) && Rexw(rde)) {
    Jitter(A,
           "z3B"     // res0 = GetRegOrMem[force64bit](RexbRm)
           "s0a2="   // arg2 = machine
           "a1i"     // arg1 = uimm0
           "t"       // arg0 = res0
           "m"       // res0 = Imul64(arg0, arg1, machine)
           "r0z3C",  // PutReg[force64bit](RexrReg, res0)
           uimm0,
           !GetNeededFlags(m, m->ip, CF | OF) ? (u64)(uintptr_t)JustMul64
                                              : (u64)(uintptr_t)Imul64);
  }
#endif
  if (IsMakingPath(m) && !Rexw(rde) && !Osz(rde)) {
    Jitter(A,
           "z2B"     // res0 = GetRegOrMem[force32bit](RexbRm)
           "s0a2="   // arg2 = machine
           "a1i"     // arg1 = uimm0
           "t"       // arg0 = res0
           "m"       // res0 = Imul32(arg0, arg1, machine)
           "r0z2C",  // PutReg[force32bit](RexrReg, res0)
           uimm0,
           !GetNeededFlags(m, m->ip, CF | OF) ? (u64)(uintptr_t)JustMul32
                                              : (u64)(uintptr_t)Imul32);
  }
}

#ifndef DISABLE_AVX
#ifndef DISABLE_BMI2

static void OpAdx(P, i64 op64(u64, u64, struct Machine *),
                  i64 op32(u64, u64, struct Machine *)) {
  if (Rexw(rde)) {
    Put64(RegRexrReg(m, rde),
          op64(Get64(RegRexrReg(m, rde)),
               Load64(GetModrmRegisterWordPointerRead8(A)), m));
    if (IsMakingPath(m)) {
      Jitter(A,
             "z3B"     // res0 = GetRegOrMem[force32bit](RexbRm)
             "r0s1="   // sav1 = res0
             "z3A"     // res0 = GetReg[force32bit](RexrReg)
             "s0a2="   // arg2 = machine
             "s1a1="   // arg1 = sav1
             "t"       // arg0 = res0
             "m"       // call micro-op
             "r0z3C",  // PutReg(RexrReg, <pop>)
             op64);
    }
  } else {
    Put64(RegRexrReg(m, rde),
          (u32)op32(Get32(RegRexrReg(m, rde)),
                    Load32(GetModrmRegisterWordPointerRead4(A)), m));
    if (IsMakingPath(m)) {
      Jitter(A,
             "z2B"     // res0 = GetRegOrMem[force32bit](RexbRm)
             "r0s1="   // sav1 = res0
             "z2A"     // res0 = GetReg[force32bit](RexrReg)
             "s0a2="   // arg2 = machine
             "s1a1="   // arg1 = sav1
             "t"       // arg0 = res0
             "m"       // call micro-op
             "r0z2C",  // PutReg(RexrReg, <pop>)
             op32);
    }
  }
}

static void OpMulx(P) {
  if (Rexw(rde)) {
    u64 x, y;
    x = Load64(GetModrmRegisterWordPointerRead8(A));
    y = Get64(m->dx);
    struct Dubble z = DubbleMul(y, x);
    Put64(RegVreg(m, rde), z.lo);
    Put64(RegRexrReg(m, rde), z.hi);
#ifdef HAVE_INT128
    if (IsMakingPath(m)) {
      Jitter(A,
             "z3B"    // res0 = GetRegOrMem[force64bit](RexbRm)
             "a3i"    // arg3 = rexrreg
             "a2i"    // arg2 = vreg
             "s0a1="  // arg1 = sav0 (machine)
             "t"      // arg0 = res0
             "m",     // call micro-op
             RexrReg(rde), Vreg(rde), Mulx64);
    }
#endif
  } else {
    u64 x;
    x = Load32(GetModrmRegisterWordPointerRead4(A));
    x *= Get32(m->dx);
    Put64(RegVreg(m, rde), (u32)x);
    Put64(RegRexrReg(m, rde), x >> 32);
  }
}

void Op2f6(P) {
  if (Osz(rde)) {
    OpAdx(A, Adcx64, Adcx32);
  } else if (Rep(rde) == 3) {
    OpAdx(A, Adox64, Adox32);
  } else if (Rep(rde) == 2) {
    OpMulx(A);
  } else {
    OpUdImpl(m);
  }
}

#endif /* DISABLE_BMI2 */
#endif /* DISABLE_AVX */
