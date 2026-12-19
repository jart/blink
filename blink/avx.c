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
#include "avx.h"
#include <fenv.h>
#include <math.h>
#include <string.h>
#include "bitscan.h"
#include "endian.h"
#include "flags.h"
#include "fpu.h"
#include "machine.h"
#include "macros.h"
#include "modrm.h"
#include "pun.h"
#include "rde.h"
#include "x86.h"
#ifndef DISABLE_AVX

// AVX, AVX2, and FMA3 instruction set support
//
// Most VEX encoded instructions are three operand versions of an SSE
// instruction, which zero the upper half of the ymm register. Rather
// than implementing every instruction twice, we run the legacy SSE
// implementation after copying the VEX.vvvv source register into the
// destination. 256-bit instructions which operate on each 128-bit lane
// independently are implemented by running the legacy implementation
// a second time, with the upper halves of the registers swapped in.
// Everything else (e.g. cross-lane permutes, FMA, gathers, and integer
// instructions that change width) is implemented here.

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
      return Osz(rde) ? kVexNds | y : 0;
    case 0x1C4:  // vpinsrw
      return Osz(rde) ? kVexNdsGpr : 0;
    case 0x16E:  // vmovd, vmovq (gpr to xmm)
      return Osz(rde) ? kVexUnary : 0;
    case 0x16F:  // vmovdqa, vmovdqu
      return Osz(rde) || Rep(rde) == 3 ? kVexUnary | y : 0;
    case 0x170:  // vpshufd, vpshufhw, vpshuflw
      return Osz(rde) || IsScalar(rde) ? kVexUnary | y : 0;
    case 0x171 ... 0x173:  // vpsrlw, vpsraw, vpsllw, etc. by immediate
      return Osz(rde) && IsModrmRegister(rde) ? kVexNdd | y : 0;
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
    case 0x1D1 ... 0x1D3:  // vpsrlw, vpsrld, vpsrlq (256-bit is special)
    case 0x1E1 ... 0x1E2:  // vpsraw, vpsrad (256-bit is special)
    case 0x1F1 ... 0x1F3:  // vpsllw, vpslld, vpsllq (256-bit is special)
      return Osz(rde) ? kVexNds : 0;
    case 0x1D4 ... 0x1D5:  // integer arithmetic
    case 0x1D8 ... 0x1DF:
    case 0x1E0:
    case 0x1E3 ... 0x1E5:
    case 0x1E8 ... 0x1EF:
    case 0x1F4 ... 0x1F6:
    case 0x1F8 ... 0x1FE:
      return Osz(rde) ? kVexNds | y : 0;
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
      return Osz(rde) ? kVexNds | y : 0;
    case 0x217:  // vptest (128-bit)
      return Osz(rde) ? kVexGpr : 0;
    case 0x21C ... 0x21E:  // vpabs*
    case 0x22A:            // vmovntdqa
      return Osz(rde) ? kVexUnary | y : 0;
    case 0x220 ... 0x225:  // vpmovsx* (256-bit is special)
    case 0x230 ... 0x235:  // vpmovzx* (256-bit is special)
    case 0x241:            // vphminposuw
      return Osz(rde) ? kVexUnary : 0;
    case 0x308:  // vroundps
    case 0x309:  // vroundpd
      return Osz(rde) ? kVexUnary | y : 0;
    case 0x30A:  // vroundss
    case 0x30B:  // vroundsd
    case 0x321:  // vinsertps
    case 0x341:  // vdppd
    case 0x344:  // vpclmulqdq
      return Osz(rde) ? kVexNds : 0;
    case 0x30E:  // vpblendw
    case 0x30F:  // vpalignr
      return Osz(rde) ? kVexNds | y : 0;
    case 0x342:  // vmpsadbw
      return Osz(rde) ? kVexNds | y | kVexImm3 : 0;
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
    case 0x360 ... 0x363:  // vpcmpestrm, vpcmpestri, vpcmpistrm, vpcmpistri
      return Osz(rde) ? kVexGpr : 0;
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
    case kVexNdd:
      regs[n++] = Vreg(rde);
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
  if (cls & kVexImm3)
    uimm0 >>= 3;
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

// vbroadcastss, vbroadcastsd, vbroadcastf128, vpbroadcast[bwdq], and
// vbroadcasti128. the register source forms were introduced by avx2.
static void OpVbroadcast(P, int size, bool ymmonly) {
  int i, n;
  u8 x[32], y[16];
  if (!Osz(rde) || Rexw(rde))
    OpUdImpl(m);
  if (ymmonly && !Ymm(rde))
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

// vmaskmovps, vmaskmovpd, vpmaskmovd, vpmaskmovq
// only elements that are selected by the mask may fault
static void OpVmaskmov(P, int size, bool store) {
  i64 v;
  int i, n;
  u8 x[32], k[32];
  if (!Osz(rde) || IsModrmRegister(rde))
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
// AVX2 SPECIFIC INSTRUCTIONS

static u64 GetN(const u8 *p, int size) {
  switch (size) {
    case 1:
      return Get8(p);
    case 2:
      return Get16(p);
    case 4:
      return Get32(p);
    default:
      return Get64(p);
  }
}

static void PutN(u8 *p, int size, u64 x) {
  switch (size) {
    case 1:
      Put8(p, x);
      break;
    case 2:
      Put16(p, x);
      break;
    case 4:
      Put32(p, x);
      break;
    default:
      Put64(p, x);
      break;
  }
}

static i64 SignExtendN(u64 x, int size) {
  int b = 64 - size * 8;
  return (i64)(x << b) >> b;
}

// shifts element in the way psrl, psra, and psll do, where counts that
// are too large make logical shifts zero and arithmetic shifts all sign
static u64 ShiftElement(u64 x, u64 count, int size, int op) {
  int bits = size * 8;
  switch (op) {
    case 0:  // logical right
      return count >= bits ? 0 : x >> count;
    case 1:  // arithmetic right
      return SignExtendN(x, size) >> (count >= bits ? bits - 1 : count);
    default:  // logical left
      return count >= bits ? 0 : x << count;
  }
}

// vpsrlw, vpsrld, vpsrlq, vpsraw, vpsrad, vpsllw, vpslld, vpsllq with
// 256-bit operands, where the count is the low quadword of xmm/m128 and
// it's the same for both lanes
static void OpVshiftByCount256(P) {
  int i, op, size;
  u64 count;
  u8 a[32], c[32], r[32];
  switch (Mopcode(rde)) {
    case 0x1D1 ... 0x1D3:
      op = 0;
      size = 1 << (Mopcode(rde) - 0x1D1 + 1);
      break;
    case 0x1E1 ... 0x1E2:
      op = 1;
      size = 1 << (Mopcode(rde) - 0x1E1 + 1);
      break;
    default:
      op = 2;
      size = 1 << (Mopcode(rde) - 0x1F1 + 1);
      break;
  }
  GetYmm(m, Vreg(rde), a);
  GetRm(A, c, 16);
  count = Get64(c);
  for (i = 0; i < 32; i += size) {
    PutN(r + i, size, ShiftElement(GetN(a + i, size), count, size, op));
  }
  PutYmm(m, RexrReg(rde), r, 32);
}

// vpsrlvd, vpsrlvq, vpsravd, vpsllvd, vpsllvq
static void OpVshiftVariable(P) {
  int i, n, op, size;
  u8 a[32], c[32], r[32];
  if (!Osz(rde))
    OpUdImpl(m);
  switch (Mopcode(rde)) {
    case 0x245:
      op = 0;
      break;
    case 0x246:
      if (Rexw(rde))
        OpUdImpl(m);  // vpsravq is avx512
      op = 1;
      break;
    default:
      op = 2;
      break;
  }
  size = Rexw(rde) ? 8 : 4;
  n = Lanes(rde);
  GetYmm(m, Vreg(rde), a);
  GetRm(A, c, n);
  for (i = 0; i < n; i += size) {
    PutN(r + i, size,
         ShiftElement(GetN(a + i, size), GetN(c + i, size), size, op));
  }
  PutYmm(m, RexrReg(rde), r, n);
}

static void OpVpmovmskb256(P) {
  int i;
  u32 mask;
  u8 x[32];
  if (!Osz(rde) || !IsModrmRegister(rde))
    OpUdImpl(m);
  GetYmm(m, RexbRm(rde), x);
  for (mask = i = 0; i < 32; ++i) {
    mask |= (u32)(x[i] >> 7) << i;
  }
  Put64(RegRexrReg(m, rde), mask);
}

// vpmovsxbw, vpmovsxbd, vpmovsxbq, vpmovsxwd, vpmovsxwq, vpmovsxdq, and
// their vpmovzx counterparts, with a 256-bit destination
static void OpVpmovx256(P) {
  static const u8 kFrom[6] = {1, 1, 1, 2, 2, 4};
  static const u8 kTo[6] = {2, 4, 8, 4, 8, 8};
  u64 x;
  bool sx;
  int i, k, from, to;
  u8 src[32], r[32];
  if (!Osz(rde))
    OpUdImpl(m);
  k = Mopcode(rde) & 15;
  sx = !(Mopcode(rde) & 0x10);
  from = kFrom[k];
  to = kTo[k];
  GetRm(A, src, 32 / to * from);
  for (i = 0; i < 32 / to; ++i) {
    x = GetN(src + i * from, from);
    if (sx)
      x = SignExtendN(x, from);
    PutN(r + i * to, to, x);
  }
  PutYmm(m, RexrReg(rde), r, 32);
}

// vpermd, vpermps
static void OpVpermVar(P) {
  int i;
  u8 idx[32], t[32], r[32];
  if (!Osz(rde) || !Ymm(rde) || Rexw(rde))
    OpUdImpl(m);
  GetYmm(m, Vreg(rde), idx);
  GetRm(A, t, 32);
  for (i = 0; i < 8; ++i) {
    memcpy(r + i * 4, t + (Get32(idx + i * 4) & 7) * 4, 4);
  }
  PutYmm(m, RexrReg(rde), r, 32);
}

// vpermq, vpermpd
static void OpVpermImm(P) {
  int i;
  u8 t[32], r[32];
  if (!Osz(rde) || !Ymm(rde) || !Rexw(rde))
    OpUdImpl(m);
  GetRm(A, t, 32);
  for (i = 0; i < 4; ++i) {
    memcpy(r + i * 8, t + ((uimm0 >> (i * 2)) & 3) * 8, 8);
  }
  PutYmm(m, RexrReg(rde), r, 32);
}

static void OpVpblendd(P) {
  int i, n;
  u8 a[32], b[32];
  if (!Osz(rde) || Rexw(rde))
    OpUdImpl(m);
  n = Lanes(rde);
  GetYmm(m, Vreg(rde), a);
  GetRm(A, b, n);
  for (i = 0; i < n / 4; ++i) {
    if ((uimm0 >> i) & 1) {
      memcpy(a + i * 4, b + i * 4, 4);
    }
  }
  PutYmm(m, RexrReg(rde), a, n);
}

// vpgatherdd, vpgatherdq, vpgatherqd, vpgatherqq, vgatherdps,
// vgatherdpd, vgatherqps, and vgatherqpd
//
// each element whose mask is set gets loaded from base + index * scale
// + disp, where the index comes from a vector register (vsib). elements
// are loaded in order, and each one's mask is cleared once it's loaded,
// so if a fault happens, the signal handler can resume the gather.
static void OpVgather(P) {
  i64 idx;
  u64 base, seg, addr;
  int i, n, d, k, x, isz, esz;
  u8 dst[32], msk[32], ind[32], t[8];
  if (!Osz(rde) || IsModrmRegister(rde) || !SibExists(rde))
    OpUdImpl(m);
  d = RexrReg(rde);
  k = Vreg(rde);
  x = Rexx(rde) << 3 | SibIndex(rde);
  if (d == k || d == x || k == x)
    OpUdImpl(m);
  isz = Mopcode(rde) & 1 ? 8 : 4;
  esz = Rexw(rde) ? 8 : 4;
  n = Lanes(rde) / MAX(isz, esz);
  base = disp;
  seg = m->ds.base;
  if (SibHasBase(rde)) {
    base += Get64(RegRexbBase(m, rde));
    if (RexbBase(rde) == 4 || RexbBase(rde) == 5) {
      seg = m->ss.base;
    }
  }
  GetYmm(m, d, dst);
  GetYmm(m, k, msk);
  GetYmm(m, x, ind);
  for (i = 0; i < n; ++i) {
    if (!(msk[i * esz + esz - 1] & 0x80))
      continue;
    if (isz == 4) {
      idx = (i32)Get32(ind + i * 4);
    } else {
      idx = Get64(ind + i * 8);
    }
    addr = base + ((u64)idx << SibScale(rde));
    if (Eamode(rde) == XED_MODE_LEGACY)
      addr &= 0xffffffff;
    addr = AddSegment(A, addr, seg);
    if (CopyFromUserRead(m, t, addr, esz) == -1) {
      PutYmm(m, d, dst, n * esz);
      PutYmm(m, k, msk, n * esz);
      ThrowSegmentationFault(m, addr);
    }
    memcpy(dst + i * esz, t, esz);
    memset(msk + i * esz, 0, esz);
  }
  memset(msk, 0, sizeof(msk));
  PutYmm(m, d, dst, n * esz);
  PutYmm(m, k, msk, 32);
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
// HALF PRECISION CONVERSIONS (F16C)
//
// These are done in software, since the host might not have hardware
// for binary16. Host exception flags are raised by hand, so GetMxcsr()
// will report them to the guest like it does for everything else.
//
// - vcvtph2ps is exact. It quiets signaling nans (raising invalid) and
//   converts denormal halfs to normal singles, ignoring MXCSR.DAZ.
// - vcvtps2ph rounds using imm8[1:0], or MXCSR.RC if imm8[2] is set.
//   MXCSR.DAZ is honored but MXCSR.FTZ is not, so denormal halfs are
//   produced. Nans are quieted and their payloads are truncated. Like
//   x86, tininess for the underflow flag is detected after rounding.

static u32 HalfToSingle(u32 h) {
  int i;
  u32 s, e, m;
  s = (h & 0x8000) << 16;
  e = (h >> 10) & 31;
  m = h & 0x3ff;
  if (e == 31) {
    if (!m)
      return s | 0x7f800000;  // infinity
#ifdef FE_INVALID
    if (!(m & 0x200))
      feraiseexcept(FE_INVALID);  // signaling nan
#endif
    return s | 0x7fc00000 | m << 13;
  }
  if (!e) {
    if (!m)
      return s;  // zero
    i = bsr(m);  // denormal half is m * 2^-24
    return s | (u32)(i + 103) << 23 | (m << (23 - i) & 0x7fffff);
  }
  return s | (e + 112) << 23 | m << 13;
}

static u64 RoundHalf(u64 x, int shift, bool neg, int rc, bool *inexact) {
  u64 q, rem, half;
  if (shift > 40) {
    q = 0;  // x has at most 24 bits, so it's below half of one ulp
    rem = x;
    half = (u64)1 << 40;
  } else {
    q = x >> shift;
    rem = x & (((u64)1 << shift) - 1);
    half = (u64)1 << (shift - 1);
  }
  if (rem) {
    *inexact = true;
    switch (rc) {
      case 0:  // nearest even
        q += rem > half || (rem == half && (q & 1));
        break;
      case 1:  // toward -inf
        q += neg;
        break;
      case 2:  // toward +inf
        q += !neg;
        break;
      default:  // toward zero
        break;
    }
  }
  return q;
}

static u32 SingleToHalf(u32 f, int rc, u32 mxcsr) {
  bool neg, inexact, tiny;
  u32 s, e, m, sig, bits;
  int exp, top, q;
  neg = f >> 31;
  s = (f >> 16) & 0x8000;
  e = (f >> 23) & 255;
  m = f & 0x7fffff;
  if (e == 255) {
    if (!m)
      return s | 0x7c00;  // infinity
#ifdef FE_INVALID
    if (!(m & 0x400000))
      feraiseexcept(FE_INVALID);  // signaling nan
#endif
    return s | 0x7e00 | m >> 13;
  }
  if (!e) {
    if (!m || (mxcsr & kMxcsrDaz))
      return s;  // zero
    sig = m;     // denormal single is m * 2^-149
    exp = -149;
  } else {
    sig = m | 0x800000;
    exp = (int)e - 150;
  }
  // value = sig * 2^exp, whose highest set bit has weight 2^top
  // half has 11 bits of precision and a minimum quantum of 2^-24
  top = exp + bsr(sig);
  q = top - 10;
  if (q < -24)
    q = -24;
  inexact = false;
  // the result's bits are ((q + 24) << 10) + significand, which also
  // works for denormals, and carries from rounding into the exponent
  bits = ((q + 24) << 10) + RoundHalf(sig, q - exp, neg, rc, &inexact);
  if (bits >= 0x7c00) {
#if defined(FE_OVERFLOW) && defined(FE_INEXACT)
    feraiseexcept(FE_OVERFLOW | FE_INEXACT);
#endif
    if (rc == 0 || (rc == 1 && neg) || (rc == 2 && !neg)) {
      return s | 0x7c00;  // infinity
    } else {
      return s | 0x7bff;  // largest finite
    }
  }
  if (inexact) {
#ifdef FE_INEXACT
    feraiseexcept(FE_INEXACT);
#endif
    // tiny means below 2^-14 after rounding with unbounded exponent
    tiny = top < -15;
    if (top == -15) {
      bool ignored = false;
      tiny = RoundHalf(sig, top - 10 - exp, neg, rc, &ignored) < 2048;
    }
#ifdef FE_UNDERFLOW
    if (tiny) {
      feraiseexcept(FE_UNDERFLOW);
    }
#endif
  }
  return s | bits;
}

// vcvtph2ps xmm, xmm/m64
// vcvtph2ps ymm, xmm/m128
static void OpVcvtph2ps(P) {
  int i, n;
  u8 x[32], r[32];
  if (!Osz(rde) || Rexw(rde) || Vreg(rde))
    OpUdImpl(m);
  n = Ymm(rde) ? 8 : 4;
  GetRm(A, x, n * 2);
  for (i = 0; i < n; ++i) {
    Put32(r + i * 4, HalfToSingle(Get16(x + i * 2)));
  }
  PutYmm(m, RexrReg(rde), r, n * 4);
}

// vcvtps2ph xmm/m64, xmm, imm8
// vcvtps2ph xmm/m128, ymm, imm8
static void OpVcvtps2ph(P) {
  int i, n, rc;
  u8 x[32], r[16];
  if (!Osz(rde) || Rexw(rde) || Vreg(rde))
    OpUdImpl(m);
  n = Ymm(rde) ? 8 : 4;
  rc = uimm0 & 4 ? (m->mxcsr & kMxcsrRc) >> 13 : uimm0 & 3;
  GetYmm(m, RexrReg(rde), x);
  for (i = 0; i < n; ++i) {
    Put16(r + i * 2, SingleToHalf(Get32(x + i * 4), rc, m->mxcsr));
  }
  if (IsModrmRegister(rde)) {
    PutYmm(m, RexbRm(rde), r, n * 2);
  } else {
    memcpy(ComputeReserveAddressWrite(A, n * 2), r, n * 2);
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
    case 0x213:
      OpVcvtph2ps(A);
      return true;
    case 0x31D:
      OpVcvtps2ph(A);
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
    case 0x1D1 ... 0x1D3:
    case 0x1E1 ... 0x1E2:
    case 0x1F1 ... 0x1F3:
      if (Ymm(rde) && Osz(rde)) {
        OpVshiftByCount256(A);
        return true;
      }
      return false;
    case 0x1D7:
      if (Ymm(rde)) {
        OpVpmovmskb256(A);
        return true;
      }
      return false;
    case 0x216:
    case 0x236:
      OpVpermVar(A);
      return true;
    case 0x218:
      OpVbroadcast(A, 4, false);
      return true;
    case 0x219:
      OpVbroadcast(A, 8, true);
      return true;
    case 0x21A:
    case 0x25A:
      if (IsModrmRegister(rde))
        OpUdImpl(m);
      OpVbroadcast(A, 16, true);
      return true;
    case 0x220 ... 0x225:
    case 0x230 ... 0x235:
      if (Ymm(rde)) {
        OpVpmovx256(A);
        return true;
      }
      return false;
    case 0x22C ... 0x22F:
      if (Rexw(rde))
        OpUdImpl(m);
      OpVmaskmov(A, Mopcode(rde) & 1 ? 8 : 4, Mopcode(rde) >= 0x22E);
      return true;
    case 0x245 ... 0x247:
      OpVshiftVariable(A);
      return true;
    case 0x258:
      OpVbroadcast(A, 4, false);
      return true;
    case 0x259:
      OpVbroadcast(A, 8, false);
      return true;
    case 0x278:
      OpVbroadcast(A, 1, false);
      return true;
    case 0x279:
      OpVbroadcast(A, 2, false);
      return true;
    case 0x28C:
      OpVmaskmov(A, Rexw(rde) ? 8 : 4, false);
      return true;
    case 0x28E:
      OpVmaskmov(A, Rexw(rde) ? 8 : 4, true);
      return true;
    case 0x290 ... 0x293:
      OpVgather(A);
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
    case 0x300:
    case 0x301:
      OpVpermImm(A);
      return true;
    case 0x302:
      OpVpblendd(A);
      return true;
    case 0x306:
    case 0x346:
      OpVperm2f128(A);
      return true;
    case 0x318:
    case 0x338:
      OpVinsertf128(A);
      return true;
    case 0x319:
    case 0x339:
      OpVextractf128(A);
      return true;
    case 0x360 ... 0x363:
      if (Ymm(rde) || !Osz(rde))
        OpUdImpl(m);
      CallLegacy(A);
      if (!(Mopcode(rde) & 1))
        ZeroUpper(m, 0);  // vpcmpestrm and vpcmpistrm write xmm0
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

#endif /* DISABLE_AVX */
