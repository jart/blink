/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2026 Justin Alexander Roberts Tunney                               │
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
#include <math.h>
#include <string.h>
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/pun.h"
#include "blink/rde.h"
#include "blink/sse.h"

// SSE4.1 instructions, and pcmpgtq from SSE4.2
//
// These only exist with the 66 prefix. They're also needed by AVX since
// compilers will emit their VEX encoded variants when using -mavx.

static void RequireOsz(P) {
  if (!Osz(rde)) {
    OpUdImpl(m);
  }
}

static u8 *GetXmmSrc(P, size_t n) {
  if (IsModrmRegister(rde)) {
    return XmmRexbRm(m, rde);
  } else {
    return ComputeReserveAddressRead(A, n);
  }
}

static u8 *GetSse41Src(P) {
  // unlike legacy sse2, vex encoded instructions don't require alignment
  if (IsVex(rde)) {
    return GetModrmRegisterXmmPointerRead16(A);
  } else {
    return GetXmmAddress(A);
  }
}

static inline void OpSse41(P, void kernel(u8[16], const u8[16])) {
  u8 y[16];
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  kernel(XmmRexrReg(m, rde), y);
}

////////////////////////////////////////////////////////////////////////////////
// BINARY KERNELS

static inline void SsePcmpeqq(u8 x[16], const u8 y[16]) {
  int i;
  for (i = 0; i < 16; i += 8) {
    Put64(x + i, Get64(x + i) == Get64(y + i) ? -1 : 0);
  }
}

static inline void SsePcmpgtq(u8 x[16], const u8 y[16]) {
  int i;
  for (i = 0; i < 16; i += 8) {
    Put64(x + i, (i64)Get64(x + i) > (i64)Get64(y + i) ? -1 : 0);
  }
}

static inline void SsePmuldq(u8 x[16], const u8 y[16]) {
  int i;
  for (i = 0; i < 16; i += 8) {
    Put64(x + i, (u64)((i64)(i32)Get32(x + i) * (i64)(i32)Get32(y + i)));
  }
}

static u16 SaturateUnsignedWord(i32 x) {
  return x < 0 ? 0 : x > 65535 ? 65535 : x;
}

static inline void SsePackusdw(u8 x[16], const u8 y[16]) {
  int i;
  u16 r[8];
  for (i = 0; i < 4; ++i) {
    r[i + 0] = SaturateUnsignedWord(Get32(x + i * 4));
    r[i + 4] = SaturateUnsignedWord(Get32(y + i * 4));
  }
  for (i = 0; i < 8; ++i) {
    Put16(x + i * 2, r[i]);
  }
}

#define MINMAX(NAME, T, N, GET, PUT, CMP)      \
  static void NAME(u8 x[16], const u8 y[16]) { \
    int i;                                     \
    T a, b;                                    \
    for (i = 0; i < 16; i += N) {              \
      a = (T)GET(x + i);                       \
      b = (T)GET(y + i);                       \
      PUT(x + i, CMP ? a : b);                 \
    }                                          \
  }

#define Get8(p)    (*(p))
#define Put8(p, v) (*(p) = (v))
MINMAX(SsePminsb, i8, 1, Get8, Put8, a < b)
MINMAX(SsePminsd, i32, 4, Get32, Put32, a < b)
MINMAX(SsePminuw, u16, 2, Get16, Put16, a < b)
MINMAX(SsePminud, u32, 4, Get32, Put32, a < b)
MINMAX(SsePmaxsb, i8, 1, Get8, Put8, a > b)
MINMAX(SsePmaxsd, i32, 4, Get32, Put32, a > b)
MINMAX(SsePmaxuw, u16, 2, Get16, Put16, a > b)
MINMAX(SsePmaxud, u32, 4, Get32, Put32, a > b)

static void SsePhminposuw(u8 x[16], const u8 y[16]) {
  int i, k;
  u16 w, min;
  for (min = Get16(y), k = 0, i = 1; i < 8; ++i) {
    if ((w = Get16(y + i * 2)) < min) {
      min = w;
      k = i;
    }
  }
  memset(x, 0, 16);
  Put16(x + 0, min);
  Put16(x + 2, k);
}

// clang-format off
void OpSsePcmpeqq(P) { OpSse41(A, SsePcmpeqq); }
void OpSsePcmpgtq(P) { OpSse41(A, SsePcmpgtq); }
void OpSsePmuldq(P) { OpSse41(A, SsePmuldq); }
void OpSsePackusdw(P) { OpSse41(A, SsePackusdw); }
void OpSsePminsb(P) { OpSse41(A, SsePminsb); }
void OpSsePminsd(P) { OpSse41(A, SsePminsd); }
void OpSsePminuw(P) { OpSse41(A, SsePminuw); }
void OpSsePminud(P) { OpSse41(A, SsePminud); }
void OpSsePmaxsb(P) { OpSse41(A, SsePmaxsb); }
void OpSsePmaxsd(P) { OpSse41(A, SsePmaxsd); }
void OpSsePmaxuw(P) { OpSse41(A, SsePmaxuw); }
void OpSsePmaxud(P) { OpSse41(A, SsePmaxud); }
void OpSsePhminposuw(P) { OpSse41(A, SsePhminposuw); }
// clang-format on

////////////////////////////////////////////////////////////////////////////////
// VARIABLE BLENDING (implicit xmm0 mask)

void OpSsePblendvb(P) {
  int i;
  u8 y[16], *x, *k;
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  k = m->xmm[0];
  for (i = 0; i < 16; ++i) {
    if (k[i] & 0x80)
      x[i] = y[i];
  }
}

void OpSseBlendvps(P) {
  int i;
  u8 y[16], *x, *k;
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  k = m->xmm[0];
  for (i = 0; i < 16; i += 4) {
    if (k[i + 3] & 0x80)
      memcpy(x + i, y + i, 4);
  }
}

void OpSseBlendvpd(P) {
  int i;
  u8 y[16], *x, *k;
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  k = m->xmm[0];
  for (i = 0; i < 16; i += 8) {
    if (k[i + 7] & 0x80)
      memcpy(x + i, y + i, 8);
  }
}

void OpSsePtest(P) {
  int i;
  bool zf, cf;
  u8 y[16], *x;
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  for (zf = cf = true, i = 0; i < 16; ++i) {
    if (x[i] & y[i])
      zf = false;
    if (~x[i] & y[i])
      cf = false;
  }
  m->flags = SetFlag(m->flags, FLAGS_ZF, zf);
  m->flags = SetFlag(m->flags, FLAGS_CF, cf);
  m->flags = SetFlag(m->flags, FLAGS_PF, false);
  m->flags = SetFlag(m->flags, FLAGS_AF, false);
  m->flags = SetFlag(m->flags, FLAGS_SF, false);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
}

////////////////////////////////////////////////////////////////////////////////
// SIGN / ZERO EXTENSION

static void OpPmovx(P, int from, int to, bool sign) {
  int i, n;
  i64 v;
  u8 y[16], r[16];
  RequireOsz(A);
  n = 16 / to;  // number of elements
  memcpy(y, GetXmmSrc(A, n * from), n * from);
  for (i = 0; i < n; ++i) {
    switch (from) {
      case 1:
        v = sign ? (i64)(i8)y[i] : (i64)y[i];
        break;
      case 2:
        v = sign ? (i64)(i16)Get16(y + i * 2) : (i64)Get16(y + i * 2);
        break;
      default:
        v = sign ? (i64)(i32)Get32(y + i * 4) : (i64)Get32(y + i * 4);
        break;
    }
    switch (to) {
      case 2:
        Put16(r + i * 2, v);
        break;
      case 4:
        Put32(r + i * 4, v);
        break;
      default:
        Put64(r + i * 8, v);
        break;
    }
  }
  memcpy(XmmRexrReg(m, rde), r, 16);
}

// clang-format off
void OpSsePmovsxbw(P) { OpPmovx(A, 1, 2, true); }
void OpSsePmovsxbd(P) { OpPmovx(A, 1, 4, true); }
void OpSsePmovsxbq(P) { OpPmovx(A, 1, 8, true); }
void OpSsePmovsxwd(P) { OpPmovx(A, 2, 4, true); }
void OpSsePmovsxwq(P) { OpPmovx(A, 2, 8, true); }
void OpSsePmovsxdq(P) { OpPmovx(A, 4, 8, true); }
void OpSsePmovzxbw(P) { OpPmovx(A, 1, 2, false); }
void OpSsePmovzxbd(P) { OpPmovx(A, 1, 4, false); }
void OpSsePmovzxbq(P) { OpPmovx(A, 1, 8, false); }
void OpSsePmovzxwd(P) { OpPmovx(A, 2, 4, false); }
void OpSsePmovzxwq(P) { OpPmovx(A, 2, 8, false); }
void OpSsePmovzxdq(P) { OpPmovx(A, 4, 8, false); }
// clang-format on

////////////////////////////////////////////////////////////////////////////////
// ROUNDING

static int GetRoundingMode(P) {
  if (uimm0 & 4) {
    return (m->mxcsr >> 13) & 3;
  } else {
    return uimm0 & 3;
  }
}

static double RoundDouble(double x, int mode) {
  switch (mode) {
    case 0:
      return nearbyint(x);  // assumes host uses round to nearest even
    case 1:
      return floor(x);
    case 2:
      return ceil(x);
    default:
      return trunc(x);
  }
}

static float RoundFloat(float x, int mode) {
  switch (mode) {
    case 0:
      return nearbyintf(x);
    case 1:
      return floorf(x);
    case 2:
      return ceilf(x);
    default:
      return truncf(x);
  }
}

static inline void OpRound(P, bool dbl, bool scalar) {
  int i, n, mode;
  u8 y[16], *x;
  RequireOsz(A);
  mode = GetRoundingMode(A);
  n = scalar ? (dbl ? 8 : 4) : 16;
  if (scalar) {
    memcpy(y, GetXmmSrc(A, n), n);
  } else {
    memcpy(y, GetSse41Src(A), 16);
  }
  x = XmmRexrReg(m, rde);
  if (dbl) {
    for (i = 0; i < n; i += 8) {
      union DoublePun u;
      u.i = Get64(y + i);
      u.f = RoundDouble(u.f, mode);
      Put64(x + i, u.i);
    }
  } else {
    for (i = 0; i < n; i += 4) {
      union FloatPun u;
      u.i = Get32(y + i);
      u.f = RoundFloat(u.f, mode);
      Put32(x + i, u.i);
    }
  }
}

// clang-format off
void OpSseRoundps(P) { OpRound(A, false, false); }
void OpSseRoundpd(P) { OpRound(A, true, false); }
void OpSseRoundss(P) { OpRound(A, false, true); }
void OpSseRoundsd(P) { OpRound(A, true, true); }
// clang-format on

////////////////////////////////////////////////////////////////////////////////
// IMMEDIATE BLENDING

static inline void OpBlend(P, int size, int count) {
  int i;
  u8 y[16], *x;
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  for (i = 0; i < count; ++i) {
    if (uimm0 & (1 << i)) {
      memcpy(x + i * size, y + i * size, size);
    }
  }
}

// clang-format off
void OpSseBlendps(P) { OpBlend(A, 4, 4); }
void OpSseBlendpd(P) { OpBlend(A, 8, 2); }
void OpSsePblendw(P) { OpBlend(A, 2, 8); }
// clang-format on

////////////////////////////////////////////////////////////////////////////////
// INSERTION / EXTRACTION

static void OpPextr(P, int size, int index) {
  u8 *x;
  u64 v;
  RequireOsz(A);
  x = XmmRexrReg(m, rde) + index * size;
  switch (size) {
    case 1:
      v = *x;
      break;
    case 2:
      v = Get16(x);
      break;
    case 4:
      v = Get32(x);
      break;
    default:
      v = Get64(x);
      break;
  }
  if (IsModrmRegister(rde)) {
    Put64(RegRexbRm(m, rde), v);  // zero extends
  } else {
    u8 *p = ComputeReserveAddressWrite(A, size);
    switch (size) {
      case 1:
        *p = v;
        break;
      case 2:
        Put16(p, v);
        break;
      case 4:
        Put32(p, v);
        break;
      default:
        Put64(p, v);
        break;
    }
  }
}

void OpSsePextrb(P) {
  OpPextr(A, 1, uimm0 & 15);
}

void OpSsePextrw3a(P) {
  OpPextr(A, 2, uimm0 & 7);
}

void OpSsePextrdq(P) {
  if (Rexw(rde)) {
    OpPextr(A, 8, uimm0 & 1);
  } else {
    OpPextr(A, 4, uimm0 & 3);
  }
}

void OpSseExtractps(P) {
  OpPextr(A, 4, uimm0 & 3);
}

static void OpPinsr(P, int size, int index) {
  u64 v;
  u8 *p;
  RequireOsz(A);
  if (IsModrmRegister(rde)) {
    v = Get64(RegRexbRm(m, rde));
  } else {
    p = ComputeReserveAddressRead(A, size);
    switch (size) {
      case 1:
        v = *p;
        break;
      case 4:
        v = Get32(p);
        break;
      default:
        v = Get64(p);
        break;
    }
  }
  p = XmmRexrReg(m, rde) + index * size;
  switch (size) {
    case 1:
      *p = v;
      break;
    case 4:
      Put32(p, v);
      break;
    default:
      Put64(p, v);
      break;
  }
}

void OpSsePinsrb(P) {
  OpPinsr(A, 1, uimm0 & 15);
}

void OpSsePinsrdq(P) {
  if (Rexw(rde)) {
    OpPinsr(A, 8, uimm0 & 1);
  } else {
    OpPinsr(A, 4, uimm0 & 3);
  }
}

void OpSseInsertps(P) {
  int i;
  u32 v;
  u8 *x;
  RequireOsz(A);
  if (IsModrmRegister(rde)) {
    v = Get32(XmmRexbRm(m, rde) + ((uimm0 >> 6) & 3) * 4);
  } else {
    v = Get32(ComputeReserveAddressRead(A, 4));
  }
  x = XmmRexrReg(m, rde);
  Put32(x + ((uimm0 >> 4) & 3) * 4, v);
  for (i = 0; i < 4; ++i) {
    if (uimm0 & (1 << i)) {
      Put32(x + i * 4, 0);
    }
  }
}

////////////////////////////////////////////////////////////////////////////////
// DOT PRODUCTS

void OpSseDpps(P) {
  int i;
  u8 y[16], *x;
  union FloatPun a, b, r;
  float t[4], sum;
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  for (i = 0; i < 4; ++i) {
    if (uimm0 & (16 << i)) {
      a.i = Get32(x + i * 4);
      b.i = Get32(y + i * 4);
      t[i] = FixNan2f(a.f * b.f, a.f, b.f);
    } else {
      t[i] = 0;
    }
  }
  sum = FixNan2f(
      FixNan2f(t[0] + t[1], t[0], t[1]) + FixNan2f(t[2] + t[3], t[2], t[3]),
      FixNan2f(t[0] + t[1], t[0], t[1]), FixNan2f(t[2] + t[3], t[2], t[3]));
  for (i = 0; i < 4; ++i) {
    r.f = uimm0 & (1 << i) ? sum : 0;
    Put32(x + i * 4, r.i);
  }
}

void OpSseDppd(P) {
  int i;
  u8 y[16], *x;
  union DoublePun a, b, r;
  double t[2], sum;
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  for (i = 0; i < 2; ++i) {
    if (uimm0 & (16 << i)) {
      a.i = Get64(x + i * 8);
      b.i = Get64(y + i * 8);
      t[i] = FixNan2d(a.f * b.f, a.f, b.f);
    } else {
      t[i] = 0;
    }
  }
  sum = FixNan2d(t[0] + t[1], t[0], t[1]);
  for (i = 0; i < 2; ++i) {
    r.f = uimm0 & (1 << i) ? sum : 0;
    Put64(x + i * 8, r.i);
  }
}

void OpSseMpsadbw(P) {
  int i, j, s, d, sum;
  u8 y[16], *x, a[16];
  u16 r[8];
  RequireOsz(A);
  memcpy(y, GetSse41Src(A), 16);
  x = XmmRexrReg(m, rde);
  memcpy(a, x, 16);
  s = (uimm0 & 3) * 4;
  d = ((uimm0 >> 2) & 1) * 4;
  for (i = 0; i < 8; ++i) {
    for (sum = j = 0; j < 4; ++j) {
      int diff = a[d + i + j] - y[s + j];
      sum += diff < 0 ? -diff : diff;
    }
    r[i] = sum;
  }
  for (i = 0; i < 8; ++i) {
    Put16(x + i * 2, r[i]);
  }
}
