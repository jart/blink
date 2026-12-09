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
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "blink/assert.h"
#include "blink/avx.h"
#include "blink/endian.h"
#include "blink/intrin.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/pun.h"
#include "blink/x86.h"
#include "test/test.h"

// Tests the AVX micro-op kernels by calling them directly.
//
// The x86 register file and guest memory are little endian byte arrays,
// so these tests are mostly useful on big endian hosts (e.g. s390x) to
// make sure the kernels never interpret those bytes using host order.
// Every value is put into and taken out of the register file using the
// Read/Write functions, which define the guest's byte order.

void VexLoad128(u8 *, u8 *, u8 *, u64);
void VexLoad256(u8 *, u8 *, u8 *, u64);
void VexStore128(u8 *, u8 *, u8 *, u64);
void VexStore256(u8 *, u8 *, u8 *, u64);
void VexMovssLoad(u8 *, u8 *, u8 *, u64);
void VexMovsdReg(u8 *, u8 *, u8 *, u64);
void VexMovssStore(u8 *, u8 *, u8 *, u64);
void VexBroadcastss256(u8 *, u8 *, u8 *, u64);
void VexBroadcastsd(u8 *, u8 *, u8 *, u64);
void VexBroadcastf128(u8 *, u8 *, u8 *, u64);
void VexInsertf128Hi(u8 *, u8 *, u8 *, u64);
void VexExtractf128HiMem(u8 *, u8 *, u8 *, u64);
void VexExtractf128HiReg(u8 *, u8 *, u8 *, u64);
void VexZeroupper(struct Machine *);
void VexAddss(u8 *, u8 *, u8 *, u64);
void VexAddps256(u8 *, u8 *, u8 *, u64);
void VexSubpd256(u8 *, u8 *, u8 *, u64);
void VexMulsd(u8 *, u8 *, u8 *, u64);
void VexDivps128(u8 *, u8 *, u8 *, u64);
void VexMinps256(u8 *, u8 *, u8 *, u64);
void VexMaxpd128(u8 *, u8 *, u8 *, u64);
void VexAndn256(u8 *, u8 *, u8 *, u64);
void VexXor128(u8 *, u8 *, u8 *, u64);
void VexCvtss2sd(u8 *, u8 *, u8 *, u64);
void VexCvtps2pd256(u8 *, u8 *, u8 *, u64);
void VexCvtpd2ps256(u8 *, u8 *, u8 *, u64);
void VexFmadd231ps256(u8 *, u8 *, u8 *, u64);
void VexFmadd132pd256(u8 *, u8 *, u8 *, u64);
void VexFmadd213ss(u8 *, u8 *, u8 *, u64);
void VexFnmsub231sd(u8 *, u8 *, u8 *, u64);
void VexFmadd231ps128(u8 *, u8 *, u8 *, u64);
void VexFmaddsub231ps128(u8 *, u8 *, u8 *, u64);
void VexFmsubadd213pd256(u8 *, u8 *, u8 *, u64);

struct Machine m[1];
u8 mem[64];

const u64 kHi = offsetof(struct Machine, ymmh) - offsetof(struct Machine, xmm);

void SetUp(void) {
  memset(m->xmm, 0, sizeof(m->xmm));
  memset(m->ymmh, 0, sizeof(m->ymmh));
  memset(mem, 0, sizeof(mem));
}

void TearDown(void) {
}

// returns pointer to byte i of 256-bit ymm register r
u8 *Ymm(int r, int i) {
  return i < 16 ? m->xmm[r] + i : m->ymmh[r] + (i - 16);
}

void PutF(u8 *p, float f) {
  union FloatPun u = {f};
  Write32(p, u.i);
}

float GetF(const u8 *p) {
  union FloatPun u;
  u.i = Read32(p);
  return u.f;
}

void PutD(u8 *p, double f) {
  union DoublePun u = {f};
  Write64(p, u.i);
}

double GetD(const u8 *p) {
  union DoublePun u;
  u.i = Read64(p);
  return u.f;
}

void PutYmmF(int r, int i, float f) {
  PutF(Ymm(r, i * 4), f);
}

float GetYmmF(int r, int i) {
  return GetF(Ymm(r, i * 4));
}

void PutYmmD(int r, int i, double f) {
  PutD(Ymm(r, i * 8), f);
}

double GetYmmD(int r, int i) {
  return GetD(Ymm(r, i * 8));
}

void FillBytes(u8 *p, int n, int base) {
  int i;
  for (i = 0; i < n; ++i)
    p[i] = base + i;
}

TEST(avxjit, load256_fromMemory_keepsByteOrder) {
  FillBytes(mem, 32, 0x40);
  VexLoad256(mem, m->xmm[0], m->xmm[3], 16);
  EXPECT_EQ(0x4746454443424140, Read64(m->xmm[3]));
  EXPECT_EQ(0x4f4e4d4c4b4a4948, Read64(m->xmm[3] + 8));
  EXPECT_EQ(0x5756555453525150, Read64(m->ymmh[3]));
  EXPECT_EQ(0x5f5e5d5c5b5a5958, Read64(m->ymmh[3] + 8));
}

TEST(avxjit, load256_fromRegister_readsUpperHalf) {
  FillBytes(m->xmm[5], 16, 0x10);
  FillBytes(m->ymmh[5], 16, 0x20);
  VexLoad256(m->xmm[5], m->xmm[0], m->xmm[9], kHi);
  EXPECT_EQ(0, memcmp(m->xmm[9], m->xmm[5], 16));
  EXPECT_EQ(0, memcmp(m->ymmh[9], m->ymmh[5], 16));
}

TEST(avxjit, load128_zeroesUpperHalf) {
  FillBytes(mem, 16, 1);
  memset(m->ymmh[2], 0xff, 16);
  VexLoad128(mem, m->xmm[0], m->xmm[2], 0);
  EXPECT_EQ(0x0807060504030201, Read64(m->xmm[2]));
  EXPECT_EQ(0, Read64(m->ymmh[2]));
  EXPECT_EQ(0, Read64(m->ymmh[2] + 8));
}

TEST(avxjit, stores) {
  FillBytes(m->xmm[1], 16, 0x60);
  FillBytes(m->ymmh[1], 16, 0x70);
  VexStore256(mem, m->xmm[0], m->xmm[1], 0);
  EXPECT_EQ(0x6766656463626160, Read64(mem));
  EXPECT_EQ(0x7f7e7d7c7b7a7978, Read64(mem + 24));
  memset(mem, 0, sizeof(mem));
  VexStore128(mem, m->xmm[0], m->xmm[1], 0);
  EXPECT_EQ(0x6f6e6d6c6b6a6968, Read64(mem + 8));
  EXPECT_EQ(0, Read64(mem + 16));
  memset(mem, 0, sizeof(mem));
  VexMovssStore(mem, m->xmm[0], m->xmm[1], 0);
  EXPECT_EQ(0x63626160, Read64(mem));
}

TEST(avxjit, movss_movsd) {
  Write32(mem, 0x3f800000);
  memset(m->xmm[4], 0xff, 16);
  VexMovssLoad(mem, m->xmm[0], m->xmm[4], 0);
  EXPECT_EQ(0x3f800000, Read64(m->xmm[4]));
  EXPECT_EQ(0, Read64(m->xmm[4] + 8));
  // vmovsd xmm1, xmm2, xmm3 takes low quad from xmm3, high from xmm2
  Write64(m->xmm[2], 0x1111111111111111);
  Write64(m->xmm[2] + 8, 0x2222222222222222);
  Write64(m->xmm[3], 0x3333333333333333);
  memset(m->ymmh[1], 0xff, 16);
  VexMovsdReg(m->xmm[3], m->xmm[2], m->xmm[1], 0);
  EXPECT_EQ(0x3333333333333333, Read64(m->xmm[1]));
  EXPECT_EQ(0x2222222222222222, Read64(m->xmm[1] + 8));
  EXPECT_EQ(0, Read64(m->ymmh[1]));
}

TEST(avxjit, broadcasts) {
  int i;
  Write64(mem, 0x1122334455667788);
  VexBroadcastss256(mem, m->xmm[0], m->xmm[6], 0);
  for (i = 0; i < 32; i += 4) {
    EXPECT_EQ(0x55667788, Read32(Ymm(6, i)));
  }
  VexBroadcastsd(mem, m->xmm[0], m->xmm[7], 0);
  for (i = 0; i < 32; i += 8) {
    EXPECT_EQ(0x1122334455667788, Read64(Ymm(7, i)));
  }
  FillBytes(mem, 16, 0x80);
  VexBroadcastf128(mem, m->xmm[0], m->xmm[8], 0);
  EXPECT_EQ(0x8f8e8d8c8b8a8988, Read64(m->xmm[8] + 8));
  EXPECT_EQ(0x8f8e8d8c8b8a8988, Read64(m->ymmh[8] + 8));
}

TEST(avxjit, insertExtract) {
  FillBytes(m->xmm[2], 16, 0x00);
  FillBytes(m->ymmh[2], 16, 0x10);
  FillBytes(mem, 16, 0xa0);
  VexInsertf128Hi(mem, m->xmm[2], m->xmm[3], 0);
  EXPECT_EQ(0x0706050403020100, Read64(m->xmm[3]));
  EXPECT_EQ(0xa7a6a5a4a3a2a1a0, Read64(m->ymmh[3]));
  memset(mem, 0, sizeof(mem));
  VexExtractf128HiMem(mem, m->xmm[0], m->xmm[3], 0);
  EXPECT_EQ(0xafaeadacabaaa9a8, Read64(mem + 8));
  memset(m->ymmh[4], 0xff, 16);
  VexExtractf128HiReg(m->xmm[4], m->xmm[0], m->xmm[3], 0);
  EXPECT_EQ(0xa7a6a5a4a3a2a1a0, Read64(m->xmm[4]));
  EXPECT_EQ(0, Read64(m->ymmh[4]));
  VexZeroupper(m);
  EXPECT_EQ(0, Read64(m->ymmh[3]));
  EXPECT_EQ(0x0706050403020100, Read64(m->xmm[3]));
}

TEST(avxjit, addps256) {
  int i;
  for (i = 0; i < 8; ++i) {
    PutYmmF(1, i, i + 1);
    PutF(mem + i * 4, (i + 1) * 10);
  }
  VexAddps256(mem, m->xmm[1], m->xmm[2], 16);
  for (i = 0; i < 8; ++i) {
    EXPECT_EQ((i + 1) * 11, (int)GetYmmF(2, i));
  }
}

TEST(avxjit, addss_mergesFromVvvv) {
  PutYmmF(1, 0, 1.5);
  Write32(m->xmm[1] + 4, 0xdeadbeef);
  Write64(m->xmm[1] + 8, 0x0123456789abcdef);
  PutF(mem, 2.25);
  memset(m->ymmh[2], 0xff, 16);
  VexAddss(mem, m->xmm[1], m->xmm[2], 16);
  EXPECT_EQ(0x40700000, Read32(m->xmm[2]));  // 3.75
  EXPECT_EQ(0xdeadbeef, Read32(m->xmm[2] + 4));
  EXPECT_EQ(0x0123456789abcdef, Read64(m->xmm[2] + 8));
  EXPECT_EQ(0, Read64(m->ymmh[2]));
}

#ifndef DISABLE_NANFIX
TEST(avxjit, addss_infMinusInf_isNegativeDefaultNan) {
  PutF(m->xmm[1], __builtin_inff());
  PutF(mem, -__builtin_inff());
  VexAddss(mem, m->xmm[1], m->xmm[2], 16);
  EXPECT_EQ(0xffc00000, Read32(m->xmm[2]));
}
#endif

#ifndef DISABLE_NANFIX
TEST(avxjit, addss_twoNans_propagatesFirst) {
  Write32(m->xmm[1], 0x7fc00001);
  Write32(mem, 0xffc00002);
  VexAddss(mem, m->xmm[1], m->xmm[2], 16);
  EXPECT_EQ(0x7fc00001, Read32(m->xmm[2]));
}
#endif

TEST(avxjit, subpd256_fromRegister) {
  int i;
  for (i = 0; i < 4; ++i) {
    PutYmmD(1, i, 100 * (i + 1));
    PutYmmD(3, i, i + 1);
  }
  VexSubpd256(m->xmm[3], m->xmm[1], m->xmm[2], kHi);
  for (i = 0; i < 4; ++i) {
    EXPECT_EQ(99 * (i + 1), (int)GetYmmD(2, i));
  }
}

TEST(avxjit, mulsd_divps_minps_maxpd) {
  int i;
  PutD(m->xmm[1], 3);
  Write64(m->xmm[1] + 8, 0x0123456789abcdef);
  PutD(mem, 7);
  VexMulsd(mem, m->xmm[1], m->xmm[2], 16);
  EXPECT_EQ(21, (int)GetYmmD(2, 0));
  EXPECT_EQ(0x0123456789abcdef, Read64(m->xmm[2] + 8));
  for (i = 0; i < 4; ++i) {
    PutYmmF(1, i, 12 * (i + 1));
    PutF(mem + i * 4, i + 1);
  }
  VexDivps128(mem, m->xmm[1], m->xmm[2], 16);
  for (i = 0; i < 4; ++i) {
    EXPECT_EQ(12, (int)GetYmmF(2, i));
  }
  for (i = 0; i < 8; ++i) {
    PutYmmF(1, i, i);
    PutF(mem + i * 4, 7 - i);
  }
  VexMinps256(mem, m->xmm[1], m->xmm[2], 16);
  for (i = 0; i < 8; ++i) {
    EXPECT_EQ(i < 7 - i ? i : 7 - i, (int)GetYmmF(2, i));
  }
  PutYmmD(1, 0, -5);
  PutYmmD(1, 1, 9);
  PutD(mem, 4);
  PutD(mem + 8, 2);
  VexMaxpd128(mem, m->xmm[1], m->xmm[2], 16);
  EXPECT_EQ(4, (int)GetYmmD(2, 0));
  EXPECT_EQ(9, (int)GetYmmD(2, 1));
}

TEST(avxjit, logic) {
  int i;
  for (i = 0; i < 32; i += 8) {
    Write64(Ymm(1, i), 0x00ff00ff00ff00ff);
    Write64(mem + i, 0x0f0f0f0f0f0f0f0f);
  }
  VexAndn256(mem, m->xmm[1], m->xmm[2], 16);
  for (i = 0; i < 32; i += 8) {
    EXPECT_EQ(0x0f000f000f000f00, Read64(Ymm(2, i)));
  }
  memset(m->ymmh[2], 0xff, 16);
  VexXor128(mem, m->xmm[1], m->xmm[2], 16);
  EXPECT_EQ(0x0ff00ff00ff00ff0, Read64(m->xmm[2]));
  EXPECT_EQ(0, Read64(m->ymmh[2]));
}

TEST(avxjit, conversions) {
  int i;
  Write64(m->xmm[1] + 8, 0x0123456789abcdef);
  PutF(mem, 1.5);
  VexCvtss2sd(mem, m->xmm[1], m->xmm[2], 0);
  EXPECT_EQ(0x3ff8000000000000, Read64(m->xmm[2]));
  EXPECT_EQ(0x0123456789abcdef, Read64(m->xmm[2] + 8));
  for (i = 0; i < 4; ++i) {
    PutF(mem + i * 4, i + 0.5);
  }
  VexCvtps2pd256(mem, m->xmm[0], m->xmm[3], 0);
  for (i = 0; i < 4; ++i) {
    EXPECT_EQ(i * 2 + 1, (int)(GetYmmD(3, i) * 2));
  }
  memset(m->ymmh[4], 0xff, 16);
  VexCvtpd2ps256(m->xmm[3], m->xmm[0], m->xmm[4], kHi);
  for (i = 0; i < 4; ++i) {
    EXPECT_EQ(i * 2 + 1, (int)(GetYmmF(4, i) * 2));
  }
  EXPECT_EQ(0, Read64(m->ymmh[4]));
}

TEST(avxjit, fmadd231ps256) {
  int i;
  for (i = 0; i < 8; ++i) {
    PutYmmF(1, i, 1000 * (i + 1));  // dest is addend
    PutYmmF(2, i, i + 1);
    PutF(mem + i * 4, 10);
  }
  VexFmadd231ps256(mem, m->xmm[2], m->xmm[1], 16);
  for (i = 0; i < 8; ++i) {
    EXPECT_EQ(1010 * (i + 1), (int)GetYmmF(1, i));
  }
}

TEST(avxjit, fmadd132pd256_fromRegister) {
  int i;
  for (i = 0; i < 4; ++i) {
    PutYmmD(1, i, i + 1);  // multiplicand
    PutYmmD(2, i, 7);      // addend
    PutYmmD(3, i, 100);    // multiplier
  }
  VexFmadd132pd256(m->xmm[3], m->xmm[2], m->xmm[1], kHi);
  for (i = 0; i < 4; ++i) {
    EXPECT_EQ(100 * (i + 1) + 7, (int)GetYmmD(1, i));
  }
}

TEST(avxjit, fmadd213ss_keepsUpperDestElements) {
  PutF(m->xmm[1], 3);  // multiplier
  Write32(m->xmm[1] + 4, 0xdeadbeef);
  Write64(m->xmm[1] + 8, 0x0123456789abcdef);
  memset(m->ymmh[1], 0xff, 16);
  PutF(m->xmm[2], 5);  // multiplicand
  PutF(mem, 2);        // addend
  VexFmadd213ss(mem, m->xmm[2], m->xmm[1], 16);
  EXPECT_EQ(17, (int)GetYmmF(1, 0));
  EXPECT_EQ(0xdeadbeef, Read32(m->xmm[1] + 4));
  EXPECT_EQ(0x0123456789abcdef, Read64(m->xmm[1] + 8));
  EXPECT_EQ(0, Read64(m->ymmh[1]));
}

// returns the kernel blink would actually select for this host, which
// on x86-64 hosts that support fma, is the one using vfmadd instructions
vex_kernel_f GetFmadd213ssKernel(void) {
  struct XedDecodedInst x;
  // vfmadd213ss (%rdi),%xmm2,%xmm1
  static const u8 kCode[] = {0xc4, 0xe2, 0x69, 0xa9, 0x0f};
  unassert(!DecodeInstruction(&x, kCode, sizeof(kCode), XED_MODE_LONG));
  return GetVexFmaKernel(x.op.rde);
}

// these inputs are rounded incorrectly by a naive (double)x*y+z, so they
// check that fma is computed with a single rounding. we test the kernel
// blink selects, because on x86-64 hosts lacking fma, blink calls fmaf()
// from the c library, which is double rounded on some platforms, e.g.
// cygwin's newlib, in which case this test is expected to fail.
TEST(avxjit, fmadd213ss_roundsOnlyOnce) {
  vex_kernel_f k = GetFmadd213ssKernel();
  static const u32 kCases[][4] = {
      // x * y + z = fma
      {0xbfa30060, 0x3f860000, 0xa3ccdcc8, 0xbfaaa465},
      {0xbfa00000, 0x3fa5cb42, 0xa2d48724, 0xbfcf3e13},
      {0x3fb12060, 0xbfae0000, 0xa1359aa8, 0xbff0c803},
  };
  int i;
  for (i = 0; i < ARRAYLEN(kCases); ++i) {
    Write32(m->xmm[1], kCases[i][1]);  // multiplier (dest)
    Write32(m->xmm[2], kCases[i][0]);  // multiplicand (vvvv)
    Write32(mem, kCases[i][2]);        // addend (r/m)
    k(mem, m->xmm[2], m->xmm[1], 16);
    EXPECT_EQ(kCases[i][3], Read32(m->xmm[1]));
  }
}

TEST(avxjit, fmadd213ss_infinities) {
  static const u32 kCases[][4] = {
      // x * y + z = fma
      {0x7f800000, 0x3f800000, 0x3f800000, 0x7f800000},  // inf*1+1 = inf
      {0x3f800000, 0x3f800000, 0xff800000, 0xff800000},  // 1*1-inf = -inf
      {0x7f7fffff, 0x40000000, 0x00000000, 0x7f800000},  // overflow = inf
      {0x7f7fffff, 0x40000000, 0xff7fffff, 0x7f7fffff},  // no overflow
      {0x00000001, 0x3f000000, 0x80000000, 0x00000000},  // underflow
      {0x80000000, 0x3f800000, 0x00000000, 0x00000000},  // -0*1+0 = +0
  };
  int i;
  for (i = 0; i < ARRAYLEN(kCases); ++i) {
    Write32(m->xmm[1], kCases[i][1]);
    Write32(m->xmm[2], kCases[i][0]);
    Write32(mem, kCases[i][2]);
    VexFmadd213ss(mem, m->xmm[2], m->xmm[1], 16);
    EXPECT_EQ(kCases[i][3], Read32(m->xmm[1]));
  }
}

TEST(avxjit, fmadd213ss_nans) {
  u32 r;
  Write32(m->xmm[1], 0x00000000);  // 0
  Write32(m->xmm[2], 0x7f800000);  // inf
  Write32(mem, 0x3f800000);        // 1
  VexFmadd213ss(mem, m->xmm[2], m->xmm[1], 16);
  r = Read32(m->xmm[1]);
  EXPECT_TRUE((r & 0x7fffffff) > 0x7f800000);  // inf*0+1 = nan
  Write32(m->xmm[1], 0x3f800000);
  Write32(m->xmm[2], 0x3f800000);
  Write32(mem, 0x7fc00001);
  VexFmadd213ss(mem, m->xmm[2], m->xmm[1], 16);
  r = Read32(m->xmm[1]);
  EXPECT_TRUE((r & 0x7fffffff) > 0x7f800000);  // 1*1+nan = nan
}

TEST(avxjit, fnmsub231sd) {
  PutD(m->xmm[1], 1);  // addend
  PutD(m->xmm[2], 4);
  PutD(mem, 5);
  VexFnmsub231sd(mem, m->xmm[2], m->xmm[1], 16);
  EXPECT_EQ(-21, (int)GetYmmD(1, 0));
}

TEST(avxjit, fmaddsub_fmsubadd) {
  int i;
  for (i = 0; i < 4; ++i) {
    PutYmmF(1, i, 1);  // addend
    PutYmmF(2, i, 10);
    PutF(mem + i * 4, i + 1);
  }
  VexFmaddsub231ps128(mem, m->xmm[2], m->xmm[1], 16);
  EXPECT_EQ(9, (int)GetYmmF(1, 0));   // even subtracts
  EXPECT_EQ(21, (int)GetYmmF(1, 1));  // odd adds
  EXPECT_EQ(29, (int)GetYmmF(1, 2));
  EXPECT_EQ(41, (int)GetYmmF(1, 3));
  for (i = 0; i < 4; ++i) {
    PutYmmD(1, i, 10);  // multiplier
    PutYmmD(2, i, i + 1);
    PutD(mem + i * 8, 1);  // addend
  }
  VexFmsubadd213pd256(mem, m->xmm[2], m->xmm[1], 16);
  EXPECT_EQ(11, (int)GetYmmD(1, 0));  // even adds
  EXPECT_EQ(19, (int)GetYmmD(1, 1));  // odd subtracts
  EXPECT_EQ(31, (int)GetYmmD(1, 2));
  EXPECT_EQ(39, (int)GetYmmD(1, 3));
}

#ifndef DISABLE_NANFIX
TEST(avxjit, fma_infTimesZero_isNegativeDefaultNan) {
  PutF(m->xmm[1], 1);
  PutF(m->xmm[2], __builtin_inff());
  PutF(mem, 0);
  VexFmadd231ps128(mem, m->xmm[2], m->xmm[1], 16);
  EXPECT_EQ(0xffc00000, Read32(m->xmm[1]));
}
#endif

#if X86_INTRINSICS || (defined(__aarch64__) && defined(__ARM_NEON))
// blink only has integer kernels for hosts whose simd ops it knows about

void VexPaddd128(u8 *, u8 *, u8 *, u64);
void VexPaddd256(u8 *, u8 *, u8 *, u64);
void VexPmaddwd128(u8 *, u8 *, u8 *, u64);
void VexPmaddwd256(u8 *, u8 *, u8 *, u64);
void VexPmaddubsw128(u8 *, u8 *, u8 *, u64);
void VexPmaddubsw256(u8 *, u8 *, u8 *, u64);
void VexPshufb128(u8 *, u8 *, u8 *, u64);
void VexPshufb256(u8 *, u8 *, u8 *, u64);
void VexPsrlw128(u8 *, u8 *, u8 *, u64);
void VexPsrlw256(u8 *, u8 *, u8 *, u64);
void VexPsllw128(u8 *, u8 *, u8 *, u64);
void VexPsllw256(u8 *, u8 *, u8 *, u64);

static u64 IntRand(void) {
  static u64 x = 0x2545f4914f6cdd1d;
  x ^= x << 13, x ^= x >> 7, x ^= x << 17;
  return x;
}

// returns random byte that's biased towards values which overflow
static u8 IntByte(void) {
  static const u8 kBytes[] = {0x00, 0x01, 0x7f, 0x80, 0xff};
  u64 r = IntRand();
  return r & 1 ? kBytes[(r >> 8) % ARRAYLEN(kBytes)] : r >> 8;
}

static void RefPaddd(u8 d[32], const u8 x[32], const u8 y[32]) {
  int i;
  for (i = 0; i < 32; i += 4)
    Write32(d + i, Read32(x + i) + Read32(y + i));
}

static void RefPmaddwd(u8 d[32], const u8 x[32], const u8 y[32]) {
  int i;
  for (i = 0; i < 32; i += 4)
    Write32(d + i, (u32)((i16)Read16(x + i) * (i16)Read16(y + i)) +
                       (u32)((i16)Read16(x + i + 2) * (i16)Read16(y + i + 2)));
}

static void RefPmaddubsw(u8 d[32], const u8 x[32], const u8 y[32]) {
  int i, t;
  for (i = 0; i < 32; i += 2) {
    t = x[i] * (i8)y[i] + x[i + 1] * (i8)y[i + 1];
    Write16(d + i, t > 32767 ? 32767 : t < -32768 ? -32768 : t);
  }
}

static void RefPshufb(u8 d[32], const u8 x[32], const u8 y[32]) {
  int i;
  for (i = 0; i < 32; ++i)
    d[i] = y[i] & 128 ? 0 : x[(i & 16) + (y[i] & 15)];
}

TEST(avxjit, vexShiftImmediate) {
  int i, b, c, d, rm, wide, left;
  vex_kernel_f k;
  u8 want[32];
  for (i = 0; i < 20000; ++i) {
    d = IntRand() % 2;
    rm = IntRand() % 2;
    wide = i & 1;
    left = i & 2;
    c = IntRand() % 17;
    for (b = 0; b < 32; ++b) {
      *Ymm(0, b) = IntByte();
      *Ymm(1, b) = IntByte();
    }
    for (b = 0; b < 32; b += 2) {
      u32 x = Read16(Ymm(rm, b));
      Write16(want + b, !wide && b >= 16 ? 0 : left ? x << c : x >> c);
    }
    k = left ? (wide ? VexPsllw256 : VexPsllw128)
             : (wide ? VexPsrlw256 : VexPsrlw128);
    k(m->xmm[rm], 0, m->xmm[d], c);
    for (b = 0; b < 32; b += 8) {
      ASSERT_EQ(Read64(want + b), Read64(Ymm(d, b)));
    }
  }
}

TEST(avxjit, vexInteger_matchesReference) {
  static const struct {
    vex_kernel_f k128, k256;
    void (*ref)(u8[32], const u8[32], const u8[32]);
  } kOps[] = {
      {VexPaddd128, VexPaddd256, RefPaddd},
      {VexPmaddwd128, VexPmaddwd256, RefPmaddwd},
      {VexPmaddubsw128, VexPmaddubsw256, RefPmaddubsw},
      {VexPshufb128, VexPshufb256, RefPshufb},
  };
  int i, j, b, d, vv, rm, wide;
  u8 buf[32], x[32], y[32], want[32];
  for (i = 0; i < ARRAYLEN(kOps); ++i) {
    for (j = 0; j < 20000; ++j) {
      // use few registers so that operands frequently alias
      d = IntRand() % 3;
      vv = IntRand() % 3;
      rm = IntRand() % 4;  // 3 means memory
      wide = j & 1;
      for (b = 0; b < 32; ++b) {
        buf[b] = IntByte();
        *Ymm(0, b) = IntByte();
        *Ymm(1, b) = IntByte();
        *Ymm(2, b) = IntByte();
      }
      for (b = 0; b < 32; ++b) {
        x[b] = *Ymm(vv, b);
        y[b] = rm == 3 ? buf[b] : *Ymm(rm, b);
      }
      kOps[i].ref(want, x, y);
      if (!wide)
        memset(want + 16, 0, 16);
      (wide ? kOps[i].k256 : kOps[i].k128)(rm == 3 ? buf : m->xmm[rm],
                                           m->xmm[vv], m->xmm[d],
                                           rm == 3 ? 16 : kHi);
      for (b = 0; b < 32; b += 8) {
        ASSERT_EQ(Read64(want + b), Read64(Ymm(d, b)));
      }
    }
  }
}
#endif

#ifdef __x86_64__
// on x86-64 hosts with fma3, blink runs fma instructions using the host's
// own vfmadd instructions, so check they agree with the portable kernels

#define FMA_KERNEL_PAIR(Name, ord, kind)                 \
  void Vex##Name##ord##kind(u8 *, u8 *, u8 *, u64);   \
  void Vex##Name##ord##kind##Hw(u8 *, u8 *, u8 *, u64);
#define FMA_KERNEL_PAIRS(Name, ord)  \
  FMA_KERNEL_PAIR(Name, ord, ps128) \
  FMA_KERNEL_PAIR(Name, ord, ps256) \
  FMA_KERNEL_PAIR(Name, ord, pd128) \
  FMA_KERNEL_PAIR(Name, ord, pd256)
#define FMA_KERNEL_PAIRS_ALL(Name, ord) \
  FMA_KERNEL_PAIRS(Name, ord)           \
  FMA_KERNEL_PAIR(Name, ord, ss)        \
  FMA_KERNEL_PAIR(Name, ord, sd)
#define FMA_ORDERS(X, Name) X(Name, 132) X(Name, 213) X(Name, 231)
FMA_ORDERS(FMA_KERNEL_PAIRS, Fmaddsub)
FMA_ORDERS(FMA_KERNEL_PAIRS, Fmsubadd)
FMA_ORDERS(FMA_KERNEL_PAIRS_ALL, Fmadd)
FMA_ORDERS(FMA_KERNEL_PAIRS_ALL, Fmsub)
FMA_ORDERS(FMA_KERNEL_PAIRS_ALL, Fnmadd)
FMA_ORDERS(FMA_KERNEL_PAIRS_ALL, Fnmsub)

#define FMA_ENTRY(Name, ord, kind) \
  {#Name #ord #kind, Vex##Name##ord##kind, Vex##Name##ord##kind##Hw},
#define FMA_ENTRIES(Name, ord)  \
  FMA_ENTRY(Name, ord, ps128) \
  FMA_ENTRY(Name, ord, ps256) \
  FMA_ENTRY(Name, ord, pd128) \
  FMA_ENTRY(Name, ord, pd256)
#define FMA_ENTRIES_ALL(Name, ord) \
  FMA_ENTRIES(Name, ord)           \
  FMA_ENTRY(Name, ord, ss)         \
  FMA_ENTRY(Name, ord, sd)

static const struct FmaPair {
  const char *name;
  vex_kernel_f portable, hw;
} kFmaPairs[] = {
    FMA_ORDERS(FMA_ENTRIES, Fmaddsub)     //
    FMA_ORDERS(FMA_ENTRIES, Fmsubadd)     //
    FMA_ORDERS(FMA_ENTRIES_ALL, Fmadd)    //
    FMA_ORDERS(FMA_ENTRIES_ALL, Fmsub)    //
    FMA_ORDERS(FMA_ENTRIES_ALL, Fnmadd)   //
    FMA_ORDERS(FMA_ENTRIES_ALL, Fnmsub)   //
};

void VexFmadd213ssHw(u8 *, u8 *, u8 *, u64);

static u64 FmaRand(void) {
  static u64 x = 0x9e3779b97f4a7c15;
  x ^= x << 13, x ^= x >> 7, x ^= x << 17;
  return x;
}

// returns a random float or double bit pattern biased toward special
// values like nans with payloads, signaling nans, infinities and zero
static u64 FmaValue(int size) {
  static const u32 kF[] = {0x7fc00000, 0xffc00000, 0x7f800001, 0xff812345,
                           0x7fc54321, 0x7f800000, 0xff800000, 0x00000000,
                           0x80000000, 0x00000001, 0x807fffff, 0x3f800000};
  static const u64 kD[] = {
      0x7ff8000000000000, 0xfff8000000000000, 0x7ff0000000000001,
      0xfff0000000012345, 0x7ff8000000054321, 0x7ff0000000000000,
      0xfff0000000000000, 0x0000000000000000, 0x8000000000000000,
      0x0000000000000001, 0x800fffffffffffff, 0x3ff0000000000000};
  u64 r = FmaRand();
  if (r % 3 == 0) {
    return size == 4 ? kF[(r >> 8) % ARRAYLEN(kF)]
                     : kD[(r >> 8) % ARRAYLEN(kD)];
  }
  r = FmaRand();
  // keep exponents near one, so products and sums don't all overflow
  if (size == 4) {
    return ((u32)r & 0x807fffff) | (u32)(124 + (r >> 40) % 8) << 23;
  } else {
    return (r & 0x800fffffffffffff) | (u64)(1020 + (r >> 60) % 8) << 52;
  }
}

static void FillFma(u8 *lo, u8 *hi, int size) {
  int i;
  for (i = 0; i < 32; i += size) {
    u8 *p = i < 16 ? lo + i : hi + i - 16;
    if (size == 4) {
      Write32(p, FmaValue(4));
    } else {
      Write64(p, FmaValue(8));
    }
  }
}

// returns true if 16 bytes of results are the same. if blink was built
// without --enable-nanfix, then the portable kernels are only expected to
// produce some nan where x86 does, rather than the exact same nan.
static bool SameFmaResult(const u8 *a, const u8 *b, int size) {
  int i;
  u64 x, y;
  for (i = 0; i < 16; i += size) {
    x = size == 4 ? Read32(a + i) : Read64(a + i);
    y = size == 4 ? Read32(b + i) : Read64(b + i);
#ifdef DISABLE_NANFIX
    if (size == 4 && (x & 0x7fffffff) > 0x7f800000 &&
        (y & 0x7fffffff) > 0x7f800000) {
      continue;
    }
    if (size == 8 && (x & 0x7fffffffffffffff) > 0x7ff0000000000000 &&
        (y & 0x7fffffffffffffff) > 0x7ff0000000000000) {
      continue;
    }
#endif
    if (x != y) {
      return false;
    }
  }
  return true;
}

TEST(avxjit, fmaHw_matchesPortable) {
  int i, j, size, frommem;
  u8 buf[32], d1[2][32], d2[2][32];
  if (GetFmadd213ssKernel() != VexFmadd213ssHw) {
    return;  // host lacks fma
  }
  for (i = 0; i < ARRAYLEN(kFmaPairs); ++i) {
    size = strstr(kFmaPairs[i].name, "ps") || strstr(kFmaPairs[i].name, "ss")
               ? 4
               : 8;
    for (j = 0; j < 3000; ++j) {
      frommem = j & 1;
      FillFma(m->xmm[1], m->ymmh[1], size);
      FillFma(m->xmm[2], m->ymmh[2], size);
      FillFma(m->xmm[3], m->ymmh[3], size);
      FillFma(buf, buf + 16, size);
      memcpy(d1[0], m->xmm[1], 16);
      memcpy(d1[1], m->ymmh[1], 16);
      kFmaPairs[i].portable(frommem ? buf : m->xmm[3], m->xmm[2], m->xmm[1],
                            frommem ? 16 : kHi);
      memcpy(d2[0], m->xmm[1], 16);
      memcpy(d2[1], m->ymmh[1], 16);
      memcpy(m->xmm[1], d1[0], 16);
      memcpy(m->ymmh[1], d1[1], 16);
      kFmaPairs[i].hw(frommem ? buf : m->xmm[3], m->xmm[2], m->xmm[1],
                      frommem ? 16 : kHi);
      if (!SameFmaResult(d2[0], m->xmm[1], size) ||
          !SameFmaResult(d2[1], m->ymmh[1], size)) {
        fprintf(stderr, "%s mismatch (frommem=%d)\n", kFmaPairs[i].name,
                frommem);
        EXPECT_EQ(Read64(d2[0]), Read64(m->xmm[1]));
        EXPECT_EQ(Read64(d2[0] + 8), Read64(m->xmm[1] + 8));
        EXPECT_EQ(Read64(d2[1]), Read64(m->ymmh[1]));
        EXPECT_EQ(Read64(d2[1] + 8), Read64(m->ymmh[1] + 8));
        break;
      }
    }
  }
}
#endif
