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
#include "blink/avx.h"
#include <math.h>
#include <string.h>
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/pun.h"
#include "blink/rde.h"

// AVX and FMA3 instruction set support
//
// Most VEX encoded instructions are three operand versions of an SSE
// instruction, which zero the upper half of the ymm register. Rather
// than implementing every instruction twice, we run the legacy SSE
// implementation after copying the VEX.vvvv source register into the
// destination. 256-bit instructions which operate on each 128-bit lane
// independently are implemented by running the legacy implementation
// a second time, with the upper halves of the registers swapped in.
// Everything else (e.g. cross-lane permutes, FMA) is implemented here.

#define Lanes(rde) (Ymm(rde) ? 32 : 16)

static bool IsScalar(u64 rde) {
  return Rep(rde) >= 2;  // f3 (ss) or f2 (sd)
}

// Returns classification of VEX encoded opcode, or 0 if invalid.
int ClassifyVex(u64 rde) {
  int y = kVexYmm;
  switch (Mopcode(rde)) {
    case 0x110:  // vmovups, vmovupd, vmovss, vmovsd
      return IsScalar(rde) ? kVexNds : kVexUnary | y;
    case 0x111:  // vmovups, vmovupd, vmovss, vmovsd (store)
      return kVexStore | (IsScalar(rde) ? 0 : y);
    case 0x112:  // vmovlps, vmovhlps, vmovlpd, vmovsldup, vmovddup
    case 0x116:  // vmovhps, vmovlhps, vmovhpd, vmovshdup
      return IsScalar(rde) ? kVexUnary | y : kVexNds;
    case 0x113:  // vmovlps, vmovlpd (store)
    case 0x117:  // vmovhps, vmovhpd (store)
      return IsModrmRegister(rde) ? 0 : kVexStore;
    case 0x114:  // vunpcklps, vunpcklpd
    case 0x115:  // vunpckhps, vunpckhpd
      return kVexNds | y;
    case 0x128:  // vmovaps, vmovapd
      return kVexUnary | y;
    case 0x129:  // vmovaps, vmovapd (store)
    case 0x12B:  // vmovntps, vmovntpd
      return kVexStore | y;
    case 0x12A:  // vcvtsi2ss, vcvtsi2sd
      return kVexNdsGpr;
    case 0x12C:  // vcvttss2si, vcvttsd2si
    case 0x12D:  // vcvtss2si, vcvtsd2si
    case 0x12E:  // vucomiss, vucomisd
    case 0x12F:  // vcomiss, vcomisd
      return kVexGpr;
    case 0x151:  // vsqrtps, vsqrtpd, vsqrtss, vsqrtsd
    case 0x152:  // vrsqrtps, vrsqrtss
    case 0x153:  // vrcpps, vrcpss
      return IsScalar(rde) ? kVexNds : kVexUnary | y;
    case 0x154:  // vandps, vandpd
    case 0x155:  // vandnps, vandnpd
    case 0x156:  // vorps, vorpd
    case 0x157:  // vxorps, vxorpd
      return kVexNds | y;
    case 0x158:  // vaddps, vaddpd, vaddss, vaddsd
    case 0x159:  // vmulps, vmulpd, vmulss, vmulsd
    case 0x15C:  // vsubps, vsubpd, vsubss, vsubsd
    case 0x15D:  // vminps, vminpd, vminss, vminsd
    case 0x15E:  // vdivps, vdivpd, vdivss, vdivsd
    case 0x15F:  // vmaxps, vmaxpd, vmaxss, vmaxsd
      return kVexNds | (IsScalar(rde) ? 0 : y);
    case 0x15A:  // vcvtps2pd, vcvtpd2ps, vcvtss2sd, vcvtsd2ss
      return IsScalar(rde) ? kVexNds : kVexUnary;
    case 0x15B:  // vcvtdq2ps, vcvtps2dq, vcvttps2dq
      return kVexUnary | y;
    case 0x160 ... 0x16D:  // punpck*, pack*, pcmpgt*
    case 0x174 ... 0x176:  // pcmpeq*
    case 0x1C4:            // vpinsrw
      return Osz(rde) ? (Mopcode(rde) == 0x1C4 ? kVexNdsGpr : kVexNds) : 0;
    case 0x16E:  // vmovd, vmovq (gpr to xmm)
      return Osz(rde) ? kVexUnary : 0;
    case 0x16F:  // vmovdqa, vmovdqu
      return Osz(rde) || Rep(rde) == 3 ? kVexUnary | y : 0;
    case 0x170:  // vpshufd, vpshufhw, vpshuflw
      return Osz(rde) || IsScalar(rde) ? kVexUnary : 0;
    case 0x171 ... 0x173:  // vpsrlw, vpsraw, vpsllw, etc. by immediate
      return Osz(rde) && IsModrmRegister(rde) ? kVexNdd : 0;
    case 0x17C:  // vhaddpd, vhaddps
    case 0x17D:  // vhsubpd, vhsubps
      return Osz(rde) || Rep(rde) == 2 ? kVexNds | y : 0;
    case 0x17E:  // vmovd, vmovq (xmm to gpr), vmovq (xmm to xmm)
      if (Rep(rde) == 3)
        return kVexUnary;
      return Osz(rde) ? kVexGpr : 0;
    case 0x17F:  // vmovdqa, vmovdqu (store)
      return Osz(rde) || Rep(rde) == 3 ? kVexStore | y : 0;
    case 0x1AE:  // vldmxcsr, vstmxcsr
      return !IsModrmRegister(rde) && (ModrmReg(rde) == 2 || ModrmReg(rde) == 3)
                 ? kVexGpr
                 : 0;
    case 0x1C5:  // vpextrw
    case 0x1D7:  // vpmovmskb
    case 0x1F7:  // vmaskmovdqu
      return Osz(rde) ? kVexGpr : 0;
    case 0x1C6:  // vshufps, vshufpd
      return kVexNds | y | (Osz(rde) ? kVexImm2 : 0);
    case 0x1D0:  // vaddsubpd, vaddsubps
      return Osz(rde) || Rep(rde) == 2 ? kVexNds | y : 0;
    case 0x1D1 ... 0x1D5:  // integer arithmetic
    case 0x1D8 ... 0x1DF:
    case 0x1E0 ... 0x1E5:
    case 0x1E8 ... 0x1EF:
    case 0x1F1 ... 0x1F6:
    case 0x1F8 ... 0x1FE:
      return Osz(rde) ? kVexNds : 0;
    case 0x1D6:  // vmovq (store)
      return Osz(rde) ? kVexStore : 0;
    case 0x1E6:  // vcvttpd2dq, vcvtdq2pd, vcvtpd2dq
      return Osz(rde) || IsScalar(rde) ? kVexUnary : 0;
    case 0x1E7:  // vmovntdq
      return Osz(rde) ? kVexStore | y : 0;
    case 0x1F0:  // vlddqu
      return Rep(rde) == 2 ? kVexUnary | y : 0;
    case 0x200 ... 0x20B:  // ssse3
    case 0x228:            // vpmuldq
    case 0x229:            // vpcmpeqq
    case 0x22B:            // vpackusdw
    case 0x237 ... 0x240:  // vpcmpgtq, vpmin*, vpmax*, vpmulld
      return Osz(rde) ? kVexNds : 0;
    case 0x217:  // vptest (128-bit)
      return Osz(rde) ? kVexGpr : 0;
    case 0x21C ... 0x21E:  // vpabs*
    case 0x220 ... 0x225:  // vpmovsx*
    case 0x22A:            // vmovntdqa
    case 0x230 ... 0x235:  // vpmovzx*
    case 0x241:            // vphminposuw
      return Osz(rde) ? kVexUnary : 0;
    case 0x308:  // vroundps
    case 0x309:  // vroundpd
      return Osz(rde) ? kVexUnary | y : 0;
    case 0x30A:  // vroundss
    case 0x30B:  // vroundsd
    case 0x30E:  // vpblendw
    case 0x30F:  // vpalignr
    case 0x321:  // vinsertps
    case 0x341:  // vdppd
    case 0x342:  // vmpsadbw
    case 0x344:  // vpclmulqdq
      return Osz(rde) ? kVexNds : 0;
    case 0x30C:  // vblendps
      return Osz(rde) ? kVexNds | y | kVexImm4 : 0;
    case 0x30D:  // vblendpd
      return Osz(rde) ? kVexNds | y | kVexImm2 : 0;
    case 0x314 ... 0x317:  // vpextrb, vpextrw, vpextrd, vextractps
      return Osz(rde) ? kVexGpr : 0;
    case 0x320:  // vpinsrb
    case 0x322:  // vpinsrd, vpinsrq
      return Osz(rde) ? kVexNdsGpr : 0;
    case 0x340:  // vdpps
      return Osz(rde) ? kVexNds | y : 0;
    default:
      return 0;
  }
}

////////////////////////////////////////////////////////////////////////////////
// REGISTER HELPERS

static void ZeroUpper(struct Machine *m, int r) {
  memset(m->ymmh[r], 0, 16);
}

static void GetYmm(struct Machine *m, int r, u8 y[32]) {
  memcpy(y, m->xmm[r], 16);
  memcpy(y + 16, m->ymmh[r], 16);
}

// writes n bytes to ymm register, zeroing the rest
static void PutYmm(struct Machine *m, int r, const u8 *y, int n) {
  u8 t[32] = {0};
  memcpy(t, y, n);
  memcpy(m->xmm[r], t, 16);
  memcpy(m->ymmh[r], t + 16, 16);
}

// reads n bytes of the r/m operand
static void GetRm(P, u8 y[32], int n) {
  if (IsModrmRegister(rde)) {
    GetYmm(m, RexbRm(rde), y);
  } else {
    memcpy(y, ComputeReserveAddressRead(A, n), n);
  }
}

static void SwapUpper(struct Machine *m, int r) {
  u8 t[16];
  memcpy(t, m->xmm[r], 16);
  memcpy(m->xmm[r], m->ymmh[r], 16);
  memcpy(m->ymmh[r], t, 16);
}

static u64 SetRexbRm(u64 rde, int r) {
  return (rde & ~(u64)03600) | (u64)r << 7;
}

////////////////////////////////////////////////////////////////////////////////
// LEGACY ADAPTER

static void CallLegacy(P) {
  GetOp(Mopcode(rde))(A);
  if (m->stashaddr) {
    CommitStash(m);
  }
}

static void RunNds(P, bool gpr) {
  u8 save[16];
  int s, d, v, r;
  d = RexrReg(rde);
  v = Vreg(rde);
  if (!gpr && IsModrmRegister(rde) && (r = RexbRm(rde)) == d && v != d) {
    // rm is the destination register, which we're about to clobber
    // so we temporarily borrow some other register to hold its value
    for (s = 0; s == d || s == v; ++s) {
    }
    memcpy(save, m->xmm[s], 16);
    memcpy(m->xmm[s], m->xmm[r], 16);
    memcpy(m->xmm[d], m->xmm[v], 16);
    CallLegacy(m, SetRexbRm(rde, s), disp, uimm0);
    memcpy(m->xmm[s], save, 16);
  } else {
    if (v != d) {
      memcpy(m->xmm[d], m->xmm[v], 16);
    }
    CallLegacy(A);
  }
}

static void RunNdd(P) {
  int v, r;
  v = Vreg(rde);
  r = RexbRm(rde);
  if (r != v) {
    memcpy(m->xmm[v], m->xmm[r], 16);
  }
  CallLegacy(m, SetRexbRm(rde, v), disp, uimm0);
}

static void RunLane(P, int cls) {
  switch (cls & kVexKind) {
    case kVexNds:
      RunNds(A, false);
      break;
    case kVexNdsGpr:
      RunNds(A, true);
      break;
    case kVexNdd:
      RunNdd(A);
      break;
    default:
      CallLegacy(A);
      break;
  }
}

// returns xmm registers touched by instruction (other than via gpr)
static int GetLaneRegs(u64 rde, int cls, int regs[3]) {
  int n = 0;
  switch (cls & kVexKind) {
    case kVexNds:
      regs[n++] = RexrReg(rde);
      regs[n++] = Vreg(rde);
      if (IsModrmRegister(rde))
        regs[n++] = RexbRm(rde);
      break;
    case kVexUnary:
    case kVexStore:
      regs[n++] = RexrReg(rde);
      if (IsModrmRegister(rde))
        regs[n++] = RexbRm(rde);
      break;
    default:
      break;
  }
  return n;
}

static void RunGeneric(P, int cls) {
  int i, j, n, regs[3];
  if (Ymm(rde) && !(cls & kVexYmm)) {
    OpUdImpl(m);
  }
  RunLane(A, cls);
  if (!Ymm(rde)) {
    // vex.128 instructions zero the upper half of the destination
    switch (cls & kVexKind) {
      case kVexNds:
      case kVexNdsGpr:
      case kVexUnary:
        ZeroUpper(m, RexrReg(rde));
        break;
      case kVexNdd:
        ZeroUpper(m, Vreg(rde));
        break;
      case kVexStore:
        if (IsModrmRegister(rde))
          ZeroUpper(m, RexbRm(rde));
        break;
      default:
        break;
    }
    return;
  }
  // run legacy implementation again on the upper 128-bit lane
  n = GetLaneRegs(rde, cls, regs);
  for (i = 0; i < n; ++i) {
    for (j = 0; j < i && regs[j] != regs[i]; ++j) {
    }
    if (j == i)
      SwapUpper(m, regs[i]);
  }
  if (cls & kVexImm2)
    uimm0 >>= 2;
  if (cls & kVexImm4)
    uimm0 >>= 4;
  RunLane(m, rde, disp + 16, uimm0, cls);
  for (i = 0; i < n; ++i) {
    for (j = 0; j < i && regs[j] != regs[i]; ++j) {
    }
    if (j == i)
      SwapUpper(m, regs[i]);
  }
}

////////////////////////////////////////////////////////////////////////////////
// FLOATING POINT HELPERS

// x86 creates negative quiet nans for invalid operations (e.g. inf*0)
// whereas arm creates positive ones. propagated nans aren't affected.
static float FixNanF(float r, float a, float b, float c) {
  if (isnan(r) && !isnan(a) && !isnan(b) && !isnan(c))
    r = -fabsf(r);
  return r;
}

static double FixNanD(double r, double a, double b, double c) {
  if (isnan(r) && !isnan(a) && !isnan(b) && !isnan(c))
    r = -fabs(r);
  return r;
}

// quiets a signaling nan, i.e. what x86 does when propagating one
static float QuietF(float x) {
  union FloatPun u = {x};
  if (isnan(x))
    u.i |= 0x00400000;
  return u.f;
}

static double QuietD(double x) {
  union DoublePun u = {x};
  if (isnan(x))
    u.i |= 0x0008000000000000;
  return u.f;
}

////////////////////////////////////////////////////////////////////////////////
// FMA3

// uses the same kernels as the jit
static void OpVfma(P) {
  u8 *p;
  vex_kernel_f k;
  if (!(k = GetVexFmaKernel(rde)))
    OpUdImpl(m);
  if (IsModrmRegister(rde)) {
    p = m->xmm[RexbRm(rde)];
  } else {
    p = ComputeReserveAddressRead(A, GetVexFmaSize(rde));
  }
  k(p, m->xmm[Vreg(rde)], m->xmm[RexrReg(rde)], GetVexHi(rde));
}

////////////////////////////////////////////////////////////////////////////////
// COMPARISON

// avx extends the comparison predicate from 3 bits to 5 bits
static bool Compare(int pred, double a, double b) {
  bool unord = isnan(a) || isnan(b);
  switch (pred & 15) {
    case 0:  // eq_oq
      return !unord && a == b;
    case 1:  // lt_os
      return a < b;
    case 2:  // le_os
      return a <= b;
    case 3:  // unord_q
      return unord;
    case 4:  // neq_uq
      return unord || a != b;
    case 5:  // nlt_us
      return !(a < b);
    case 6:  // nle_us
      return !(a <= b);
    case 7:  // ord_q
      return !unord;
    case 8:  // eq_uq
      return unord || a == b;
    case 9:  // nge_us
      return !(a >= b);
    case 10:  // ngt_us
      return !(a > b);
    case 11:  // false_oq
      return false;
    case 12:  // neq_oq
      return !unord && a != b;
    case 13:  // ge_os
      return a >= b;
    case 14:  // gt_os
      return a > b;
    default:  // true_uq
      return true;
  }
}

static void OpVcmp(P) {
  int i, n, d;
  bool scalar;
  u8 x[32], y[32];
  scalar = IsScalar(rde);
  d = Osz(rde) || Rep(rde) == 2;  // double precision
  n = scalar ? (d ? 8 : 4) : Lanes(rde);
  GetYmm(m, Vreg(rde), x);
  GetRm(A, y, n);
  if (d) {
    for (i = 0; i < n; i += 8) {
      union DoublePun a, b;
      a.i = Get64(x + i);
      b.i = Get64(y + i);
      Put64(x + i, Compare(uimm0, a.f, b.f) ? -1 : 0);
    }
  } else {
    for (i = 0; i < n; i += 4) {
      union FloatPun a, b;
      a.i = Get32(x + i);
      b.i = Get32(y + i);
      Put32(x + i, Compare(uimm0, a.f, b.f) ? -1 : 0);
    }
  }
  PutYmm(m, RexrReg(rde), x, scalar ? 16 : Lanes(rde));
}

////////////////////////////////////////////////////////////////////////////////
// AVX SPECIFIC INSTRUCTIONS

static void OpVzeroupper(P) {
  int i;
  for (i = 0; i < 16; ++i) {
    ZeroUpper(m, i);
    if (Ymm(rde)) {  // vzeroall
      memset(m->xmm[i], 0, 16);
    }
  }
}

static void OpVbroadcast(P, int size) {
  int i, n;
  u8 x[32], y[16];
  if (!Osz(rde) || Rexw(rde))
    OpUdImpl(m);
  if (size > 4 && !Ymm(rde))
    OpUdImpl(m);
  if (IsModrmRegister(rde)) {
    memcpy(y, m->xmm[RexbRm(rde)], size);
  } else {
    memcpy(y, ComputeReserveAddressRead(A, size), size);
  }
  n = Lanes(rde);
  for (i = 0; i < n; i += size) {
    memcpy(x + i, y, size);
  }
  PutYmm(m, RexrReg(rde), x, n);
}

static void OpVinsertf128(P) {
  u8 x[32];
  if (!Osz(rde) || !Ymm(rde) || Rexw(rde))
    OpUdImpl(m);
  GetYmm(m, Vreg(rde), x);
  if (IsModrmRegister(rde)) {
    memcpy(x + (uimm0 & 1) * 16, m->xmm[RexbRm(rde)], 16);
  } else {
    memcpy(x + (uimm0 & 1) * 16, ComputeReserveAddressRead(A, 16), 16);
  }
  PutYmm(m, RexrReg(rde), x, 32);
}

static void OpVextractf128(P) {
  u8 x[32];
  if (!Osz(rde) || !Ymm(rde) || Rexw(rde))
    OpUdImpl(m);
  GetYmm(m, RexrReg(rde), x);
  if (IsModrmRegister(rde)) {
    PutYmm(m, RexbRm(rde), x + (uimm0 & 1) * 16, 16);
  } else {
    memcpy(ComputeReserveAddressWrite(A, 16), x + (uimm0 & 1) * 16, 16);
  }
}

static void OpVperm2f128(P) {
  int i, sel;
  u8 a[32], b[32], r[32];
  if (!Osz(rde) || !Ymm(rde) || Rexw(rde))
    OpUdImpl(m);
  GetYmm(m, Vreg(rde), a);
  GetRm(A, b, 32);
  for (i = 0; i < 2; ++i) {
    sel = uimm0 >> (i * 4);
    if (sel & 8) {
      memset(r + i * 16, 0, 16);
    } else {
      memcpy(r + i * 16, (sel & 2 ? b : a) + (sel & 1) * 16, 16);
    }
  }
  PutYmm(m, RexrReg(rde), r, 32);
}

// vpermilps / vpermilpd with control from vector
static void OpVpermilVar(P, bool dbl) {
  int i, n, k;
  u8 a[32], c[32], r[32];
  if (!Osz(rde) || Rexw(rde))
    OpUdImpl(m);
  n = Lanes(rde);
  GetYmm(m, Vreg(rde), a);
  GetRm(A, c, n);
  if (dbl) {
    for (i = 0; i < n; i += 8) {
      k = (Get64(c + i) >> 1) & 1;
      memcpy(r + i, a + (i & 16) + k * 8, 8);
    }
  } else {
    for (i = 0; i < n; i += 4) {
      k = Get32(c + i) & 3;
      memcpy(r + i, a + (i & 16) + k * 4, 4);
    }
  }
  PutYmm(m, RexrReg(rde), r, n);
}

// vpermilps / vpermilpd with control from immediate
static void OpVpermilImm(P, bool dbl) {
  int i, n, k;
  u8 a[32], r[32];
  if (!Osz(rde) || Rexw(rde))
    OpUdImpl(m);
  n = Lanes(rde);
  GetRm(A, a, n);
  if (dbl) {
    for (i = 0; i < n / 8; ++i) {
      k = (uimm0 >> i) & 1;
      memcpy(r + i * 8, a + (i * 8 & 16) + k * 8, 8);
    }
  } else {
    for (i = 0; i < n / 4; ++i) {
      k = (uimm0 >> ((i & 3) * 2)) & 3;
      memcpy(r + i * 4, a + (i * 4 & 16) + k * 4, 4);
    }
  }
  PutYmm(m, RexrReg(rde), r, n);
}

// vptest, vtestps, vtestpd
static void OpVtest(P, int size) {
  int i, n;
  bool zf, cf;
  u8 x[32], y[32];
  if (!Osz(rde) || Rexw(rde))
    OpUdImpl(m);
  n = Lanes(rde);
  GetYmm(m, RexrReg(rde), x);
  GetRm(A, y, n);
  zf = cf = true;
  for (i = 0; i < n; ++i) {
    u8 mask = size ? ((i % size) == size - 1 ? 0x80 : 0) : 0xff;
    if (x[i] & y[i] & mask)
      zf = false;
    if (~x[i] & y[i] & mask)
      cf = false;
  }
  m->flags = SetFlag(m->flags, FLAGS_ZF, zf);
  m->flags = SetFlag(m->flags, FLAGS_CF, cf);
  m->flags = SetFlag(m->flags, FLAGS_PF, false);
  m->flags = SetFlag(m->flags, FLAGS_AF, false);
  m->flags = SetFlag(m->flags, FLAGS_SF, false);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
}

static void OpVmovmsk(P) {
  int i, n, size;
  u64 mask;
  u8 x[32];
  if (!IsModrmRegister(rde) || IsScalar(rde))
    OpUdImpl(m);
  size = Osz(rde) ? 8 : 4;
  n = Lanes(rde);
  GetYmm(m, RexbRm(rde), x);
  for (mask = i = 0; i < n / size; ++i) {
    mask |= (u64)(x[i * size + size - 1] >> 7) << i;
  }
  Put64(RegRexrReg(m, rde), mask);
}

// vblendvps, vblendvpd, vpblendvb (mask register is in imm8[7:4])
static void OpVblendv(P, int size) {
  int i, n;
  u8 a[32], b[32], k[32];
  if (!Osz(rde) || Rexw(rde))
    OpUdImpl(m);
  if (size == 1 && Ymm(rde))
    OpUdImpl(m);  // avx2
  n = Lanes(rde);
  GetYmm(m, Vreg(rde), a);
  GetRm(A, b, n);
  GetYmm(m, (uimm0 >> 4) & 15, k);
  for (i = 0; i < n; i += size) {
    if (k[i + size - 1] & 0x80) {
      memcpy(a + i, b + i, size);
    }
  }
  PutYmm(m, RexrReg(rde), a, n);
}

// vmaskmovps, vmaskmovpd (only masked elements may fault)
static void OpVmaskmov(P, int size, bool store) {
  i64 v;
  int i, n;
  u8 x[32], k[32];
  if (!Osz(rde) || Rexw(rde) || IsModrmRegister(rde))
    OpUdImpl(m);
  n = Lanes(rde);
  v = ComputeAddress(A);
  GetYmm(m, Vreg(rde), k);
  if (store) {
    GetYmm(m, RexrReg(rde), x);
    for (i = 0; i < n; i += size) {
      if (k[i + size - 1] & 0x80) {
        if (CopyToUserWrite(m, v + i, x + i, size) == -1) {
          ThrowSegmentationFault(m, v + i);
        }
      }
    }
  } else {
    memset(x, 0, sizeof(x));
    for (i = 0; i < n; i += size) {
      if (k[i + size - 1] & 0x80) {
        if (CopyFromUserRead(m, x + i, v + i, size) == -1) {
          ThrowSegmentationFault(m, v + i);
        }
      }
    }
    PutYmm(m, RexrReg(rde), x, n);
  }
}

// vmovss / vmovsd xmm1, xmm2, xmm3 (store opcode with register operand)
static void OpVmovsStoreReg(P) {
  int size;
  u8 x[16];
  size = Rep(rde) == 3 ? 4 : 8;
  memcpy(x, m->xmm[Vreg(rde)], 16);
  memcpy(x, m->xmm[RexrReg(rde)], size);
  PutYmm(m, RexbRm(rde), x, 16);
}

////////////////////////////////////////////////////////////////////////////////
// 256-BIT CONVERSIONS THAT CHANGE WIDTH

static i32 ConvertToInt32(double x, int mode) {
  switch (mode) {
    case 0:
      x = nearbyint(x);
      break;
    case 1:
      x = floor(x);
      break;
    case 2:
      x = ceil(x);
      break;
    default:
      x = trunc(x);
      break;
  }
  if (x >= -2147483648. && x < 2147483648.) {
    return x;
  } else {
    return INT32_MIN;  // integer indefinite
  }
}

static void OpVcvt256(P) {
  int i;
  u8 x[32], r[32];
  switch (Mopcode(rde) << 2 | Rep(rde) | Osz(rde)) {
    case 0x15A << 2 | 0:  // vcvtps2pd ymm, xmm/m128
      GetRm(A, x, 16);
      for (i = 0; i < 4; ++i) {
        union FloatPun f;
        union DoublePun d;
        f.i = Get32(x + i * 4);
        d.f = isnan(f.f) ? QuietD(f.f) : f.f;
        Put64(r + i * 8, d.i);
      }
      PutYmm(m, RexrReg(rde), r, 32);
      break;
    case 0x15A << 2 | 1:  // vcvtpd2ps xmm, ymm/m256
      GetRm(A, x, 32);
      for (i = 0; i < 4; ++i) {
        union FloatPun f;
        union DoublePun d;
        d.i = Get64(x + i * 8);
        f.f = d.f;
        Put32(r + i * 4, f.i);
      }
      PutYmm(m, RexrReg(rde), r, 16);
      break;
    case 0x1E6 << 2 | 3:  // vcvtdq2pd ymm, xmm/m128
      GetRm(A, x, 16);
      for (i = 0; i < 4; ++i) {
        union DoublePun d;
        d.f = (i32)Get32(x + i * 4);
        Put64(r + i * 8, d.i);
      }
      PutYmm(m, RexrReg(rde), r, 32);
      break;
    case 0x1E6 << 2 | 1:  // vcvttpd2dq xmm, ymm/m256
    case 0x1E6 << 2 | 2:  // vcvtpd2dq xmm, ymm/m256
      GetRm(A, x, 32);
      for (i = 0; i < 4; ++i) {
        union DoublePun d;
        d.i = Get64(x + i * 8);
        Put32(r + i * 4,
              ConvertToInt32(d.f, Osz(rde) ? 3 : (m->mxcsr >> 13) & 3));
      }
      PutYmm(m, RexrReg(rde), r, 16);
      break;
    default:
      OpUdImpl(m);
  }
}

////////////////////////////////////////////////////////////////////////////////
// DISPATCH

static bool DispatchSpecial(P) {
  switch (Mopcode(rde)) {
    case 0x111:
      if (IsScalar(rde) && IsModrmRegister(rde)) {
        OpVmovsStoreReg(A);
        return true;
      }
      return false;
    case 0x150:
      OpVmovmsk(A);
      return true;
    case 0x15A:
    case 0x1E6:
      if (Ymm(rde) && !(Mopcode(rde) == 0x15A && IsScalar(rde))) {
        OpVcvt256(A);
        return true;
      }
      return false;
    case 0x177:
      OpVzeroupper(A);
      return true;
    case 0x1C2:
      OpVcmp(A);
      return true;
    case 0x20C:
      OpVpermilVar(A, false);
      return true;
    case 0x20D:
      OpVpermilVar(A, true);
      return true;
    case 0x20E:
      OpVtest(A, 4);
      return true;
    case 0x20F:
      OpVtest(A, 8);
      return true;
    case 0x217:
      if (Ymm(rde)) {
        OpVtest(A, 0);
        return true;
      }
      return false;
    case 0x218:
      OpVbroadcast(A, 4);
      return true;
    case 0x219:
      OpVbroadcast(A, 8);
      return true;
    case 0x21A:
      if (IsModrmRegister(rde))
        OpUdImpl(m);
      OpVbroadcast(A, 16);
      return true;
    case 0x22C:
      OpVmaskmov(A, 4, false);
      return true;
    case 0x22D:
      OpVmaskmov(A, 8, false);
      return true;
    case 0x22E:
      OpVmaskmov(A, 4, true);
      return true;
    case 0x22F:
      OpVmaskmov(A, 8, true);
      return true;
    case 0x296 ... 0x29F:
    case 0x2A6 ... 0x2AF:
    case 0x2B6 ... 0x2BF:
      OpVfma(A);
      return true;
    case 0x304:
      OpVpermilImm(A, false);
      return true;
    case 0x305:
      OpVpermilImm(A, true);
      return true;
    case 0x306:
      OpVperm2f128(A);
      return true;
    case 0x318:
      OpVinsertf128(A);
      return true;
    case 0x319:
      OpVextractf128(A);
      return true;
    case 0x34A:
      OpVblendv(A, 4);
      return true;
    case 0x34B:
      OpVblendv(A, 8);
      return true;
    case 0x34C:
      OpVblendv(A, 1);
      return true;
    default:
      return false;
  }
}

static void OpVexImpl(P) {
  int cls;
  if (!DispatchSpecial(A)) {
    if (!(cls = ClassifyVex(rde))) {
      OpUdImpl(m);
    }
    RunGeneric(A, cls);
  }
}

// Returns true if VEX encoded instruction isn't an AVX instruction,
// e.g. BMI2 instructions like ANDN, SHLX, RORX, etc.
bool IsVexNonVector(u64 rde) {
  switch (Mopcode(rde)) {
    case 0x2F0 ... 0x2F7:
    case 0x3F0:
      return true;
    default:
      return false;
  }
}

void OpVex(P) {
  // the legacy implementations we call may generate jit code for the
  // non-vex version of the instruction. so we hide the jit path that's
  // being built. if an exception happens, UnmuteJit() will restore it.
  // the jit path will then call OpVex() as a normal function call.
  if (IsMakingPath(m)) {
    m->path.muted = m->path.jb;
    m->path.jb = 0;
    OpVexImpl(A);
    m->path.jb = m->path.muted;
    m->path.muted = 0;
#ifdef HAVE_JIT
    // now generate specialized code for this instruction if possible
    // otherwise the jit path will call OpVex() as a normal function
    JitVex(A);
#endif
  } else {
    OpVexImpl(A);
  }
}
