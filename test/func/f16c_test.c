// tests f16c half precision conversion instructions
//
// every result is folded into a hash. the expected hash was produced
// by building this same file for an arm64 host, where the conversions
// are done by the native fcvt instruction, which follows ieee 754 and
// treats nans the same way as x86. pass -v to print individual results
//
// the inputs include every half, plus for every pair of adjacent halfs
// the floats just below, at, and just above their midpoint, in each of
// the four rounding modes, so every rounding decision gets exercised.
#ifdef __x86_64__
#pragma GCC target("f16c,avx")
#include <immintrin.h>
#endif
#include <fenv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPECTED_HASH 0x104d0826f657b770ull

static int verbose;
static uint64_t hash = 0xcbf29ce484222325;
static uint64_t s = 0x1234567887654321;

static uint64_t rnd(void) {
  s ^= s << 13;
  s ^= s >> 7;
  s ^= s << 17;
  return s;
}

static void fold(uint64_t x) {
  hash ^= x;
  hash *= 0x100000001b3;
}

static uint32_t f2u(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

static float u2f(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

#ifdef __x86_64__

static void ph2ps(const uint16_t in[8], uint32_t out[8]) {
  uint32_t a[8], b[8];
  __m128i x = _mm_loadu_si128((const void *)in);
  _mm256_storeu_ps((float *)out, _mm256_cvtph_ps(x));
  // the 128-bit form must agree with each half of the 256-bit form
  _mm_storeu_ps((float *)a, _mm_cvtph_ps(x));
  _mm_storeu_ps((float *)b, _mm_cvtph_ps(_mm_unpackhi_epi64(x, x)));
  if (memcmp(a, out, 16) || memcmp(b, out + 4, 16)) {
    fprintf(stderr, "vcvtph2ps xmm disagrees with ymm\n");
    exit(1);
  }
}

#define PS2PH(MODE)                                                  \
  do {                                                               \
    __m256 x = _mm256_loadu_ps((const float *)in);                   \
    _mm_storeu_si128((void *)out, _mm256_cvtps_ph(x, MODE));         \
    __m128i lo = _mm_cvtps_ph(_mm256_castps256_ps128(x), MODE);      \
    __m128i hi = _mm_cvtps_ph(_mm256_extractf128_ps(x, 1), MODE);    \
    _mm_storel_epi64((void *)a, lo);                                 \
    _mm_storel_epi64((void *)(a + 4), hi);                           \
    if (_mm_extract_epi64(lo, 1) || _mm_extract_epi64(hi, 1)) {      \
      fprintf(stderr, "vcvtps2ph didn't zero upper half of xmm\n"); \
      exit(1);                                                       \
    }                                                                \
  } while (0)

static void ps2ph(const uint32_t in[8], int mode, uint16_t out[8]) {
  uint16_t a[8];
  switch (mode) {
    case 0:
      PS2PH(0);
      break;
    case 1:
      PS2PH(1);
      break;
    case 2:
      PS2PH(2);
      break;
    default:
      PS2PH(3);
      break;
  }
  if (memcmp(a, out, 16)) {
    fprintf(stderr, "vcvtps2ph xmm disagrees with ymm\n");
    exit(1);
  }
}

#else /* reference implementation using the host's native binary16 */

static const int kRound[4] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD,
                              FE_TOWARDZERO};

static void ph2ps(const uint16_t in[8], uint32_t out[8]) {
  for (int i = 0; i < 8; ++i) {
    volatile _Float16 h;
    volatile float f;
    memcpy((void *)&h, in + i, 2);
    f = h;
    out[i] = f2u(f);
  }
}

static void ps2ph(const uint32_t in[8], int mode, uint16_t out[8]) {
  fesetround(kRound[mode]);
  for (int i = 0; i < 8; ++i) {
    volatile float f = u2f(in[i]);
    volatile _Float16 h = f;
    memcpy(out + i, (void *)&h, 2);
  }
  fesetround(FE_TONEAREST);
}

#endif /* __x86_64__ */

static uint32_t inbuf[8];
static int incount;

static void flush(void) {
  uint16_t out[8];
  if (!incount)
    return;
  while (incount < 8)
    inbuf[incount++] = 0;
  for (int mode = 0; mode < 4; ++mode) {
    ps2ph(inbuf, mode, out);
    for (int i = 0; i < 8; ++i) {
      fold((uint64_t)inbuf[i] << 32 | mode << 16 | out[i]);
      if (verbose)
        printf("ps2ph %08x mode %d -> %04x\n", inbuf[i], mode, out[i]);
    }
  }
  incount = 0;
}

static void add(uint32_t f) {
  inbuf[incount++] = f;
  if (incount == 8)
    flush();
}

static void TestHalfToSingle(void) {
  uint16_t in[8];
  uint32_t out[8];
  for (int h = 0; h < 65536; h += 8) {
    for (int i = 0; i < 8; ++i)
      in[i] = h + i;
    ph2ps(in, out);
    for (int i = 0; i < 8; ++i) {
      fold((uint64_t)in[i] << 32 | out[i]);
      if (verbose)
        printf("ph2ps %04x -> %08x\n", in[i], out[i]);
    }
  }
}

static uint32_t HalfBitsToFloatBits(uint16_t h) {
  uint16_t in[8] = {h};
  uint32_t out[8];
  ph2ps(in, out);
  return out[0];
}

static void TestSingleToHalf(void) {
  static const uint32_t kSpecial[] = {
      0x00000000, 0x80000000,  // zeros
      0x7f800000, 0xff800000,  // infinities
      0x7fc00000, 0xffc00000,  // quiet nans
      0x7f800001, 0xff812345,  // signaling nans
      0x7fffffff, 0x7fc01fff,  // nan payloads
      0x7fa00000, 0x7f802000,  // more signaling nan payloads
      0x00000001, 0x80000001,  // smallest denormal singles
      0x00400000, 0x007fffff,  // larger denormal singles
      0x00800000, 0x7f7fffff,  // smallest and largest normal singles
      0x477fe000, 0x477fefff,  // 65504 and just below the overflow edge
      0x477ff000, 0x477ff001,  // the overflow edge, and just above
      0x47800000, 0xc77ff000,  // 65536 and negative overflow edge
      0x33000000, 0x33000001,  // half of the smallest denormal half
      0x32ffffff, 0x33800000,  // smallest denormal half
      0x387fffff, 0x387ff000,  // just below the smallest normal half
      0x38800000, 0x3eaaaaab,  // smallest normal half, and one third
  };
  for (unsigned i = 0; i < sizeof(kSpecial) / sizeof(*kSpecial); ++i)
    add(kSpecial[i]);
  // every finite half, and the floats around the midpoint to its successor
  for (uint32_t h = 0; h < 0x7c00; ++h) {
    uint32_t lo = HalfBitsToFloatBits(h);
    uint32_t hi = HalfBitsToFloatBits(h + 1);
    uint32_t mid = f2u(((double)u2f(lo) + u2f(hi)) / 2);
    for (int sign = 0; sign < 2; ++sign) {
      uint32_t sb = (uint32_t)sign << 31;
      add(sb | lo);
      add(sb | (mid - 1));
      add(sb | mid);
      add(sb | (mid + 1));
    }
  }
  // random floats biased towards the range of halfs
  for (int i = 0; i < 100000; ++i) {
    uint32_t r = rnd();
    if (i & 1)
      r = (r & 0x80ffffff) | (0x30 + rnd() % 0x18) << 24;
    add(r);
  }
  flush();
}

#ifdef __x86_64__

// these behaviors can't be checked against arm, so they're spelled out.
// conversions that depend on mxcsr use volatile asm, since otherwise the
// compiler is free to merge them or move them across mxcsr changes

#define CVT(f, IMM)                                          \
  ({                                                         \
    __m128i r_, x_ = _mm_cvtsi32_si128(f);                   \
    __asm__ volatile("vcvtps2ph\t$" #IMM ",%1,%0"            \
                     : "=x"(r_)                              \
                     : "x"(x_));                             \
    (uint16_t)_mm_cvtsi128_si32(r_);                         \
  })

static unsigned GetMxcsr(void) {
  unsigned x;
  __asm__ volatile("vstmxcsr\t%0" : "=m"(x));
  return x;
}

static void SetMxcsr(unsigned x) {
  __asm__ volatile("vldmxcsr\t%0" : /* no outputs */ : "m"(x));
}

static void TestMxcsrRounding(void) {
  // imm8 bit 2 selects mxcsr.rc instead of imm8[1:0]
  uint32_t vals[2] = {0x3eaaaaab, 0xbeaaaaab};  // plus and minus one third
  for (int i = 0; i < 2; ++i) {
    for (int mode = 0; mode < 4; ++mode) {
      uint32_t in[8] = {vals[i]};
      uint16_t want[8], got;
      ps2ph(in, mode, want);
      unsigned old = GetMxcsr();
      SetMxcsr((old & ~0x6000) | mode << 13);
      got = CVT(vals[i], 7);  // low bits are ignored when bit 2 is set
      SetMxcsr(old);
      if (got != want[0]) {
        fprintf(stderr, "vcvtps2ph mxcsr.rc=%d %08x gave %04x want %04x\n",
                mode, vals[i], got, want[0]);
        exit(1);
      }
    }
  }
}

static void TestDenormalsAreZeros(void) {
  // daz flushes denormal single inputs, so rounding up can't give 1ulp
  uint16_t got;
  unsigned old = GetMxcsr();
  SetMxcsr(old | 0x0040);
  got = CVT(0x00400000, 2);
  SetMxcsr(old);
  if (got != 0x0000) {
    fprintf(stderr, "vcvtps2ph daz gave %04x\n", got);
    exit(1);
  }
  got = CVT(0x00400000, 2);
  if (got != 0x0001) {
    fprintf(stderr, "vcvtps2ph without daz gave %04x\n", got);
    exit(1);
  }
}

static void CheckFlags(const char *what, uint32_t f, int want) {
  int got;
  feclearexcept(FE_ALL_EXCEPT);
  CVT(f, 0);
  got = fetestexcept(FE_ALL_EXCEPT);
  if (got != want) {
    fprintf(stderr, "vcvtps2ph %s (%08x) flags %#x want %#x\n", what, f, got,
            want);
    exit(1);
  }
}

static void TestExceptionFlags(void) {
  CheckFlags("exact", 0x3f800000, 0);
  CheckFlags("inexact", 0x3eaaaaab, FE_INEXACT);
  CheckFlags("overflow", 0x477ff000, FE_OVERFLOW | FE_INEXACT);
  CheckFlags("signaling nan", 0x7f800001, FE_INVALID);
  CheckFlags("quiet nan", 0x7fc00000, 0);
  CheckFlags("exact denormal", 0x33800000, 0);
  CheckFlags("inexact denormal", 0x33c00001, FE_UNDERFLOW | FE_INEXACT);
  // x86 detects tininess after rounding: this rounds up to 2^-14
  CheckFlags("rounds to normal", 0x387fffff, FE_INEXACT);
  feclearexcept(FE_ALL_EXCEPT);
}

static void TestMemoryForms(void) {
  uint16_t h[8] = {0x3c00, 0xc000, 0x7c00, 0x0001,
                   0x7bff, 0x8000, 0x3555, 0x7e00};
  uint32_t f[8], g[8];
  uint16_t back[8] = {0};
  __asm__ volatile("vcvtph2ps\t%1,%%ymm0\n\t"
                   "vmovups\t%%ymm0,%0"
                   : "=m"(f)
                   : "m"(h)
                   : "xmm0");
  ph2ps(h, g);
  if (memcmp(f, g, 32)) {
    fprintf(stderr, "vcvtph2ps memory source mismatch\n");
    exit(1);
  }
  __asm__ volatile("vmovups\t%1,%%ymm0\n\t"
                   "vcvtps2ph\t$0,%%ymm0,%0"
                   : "=m"(back)
                   : "m"(f)
                   : "xmm0");
  if (memcmp(back, h, 16)) {
    fprintf(stderr, "vcvtps2ph memory destination mismatch\n");
    exit(1);
  }
}

#endif /* __x86_64__ */

int main(int argc, char *argv[]) {
  verbose = argc > 1 && !strcmp(argv[1], "-v");
#ifdef __x86_64__
  unsigned a, b, c, d;
  __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(1), "2"(0));
  if (!(c & (1u << 29)) || !(c & (1u << 28)))
    return 0;  // no f16c or avx
  TestMxcsrRounding();
  TestDenormalsAreZeros();
  TestExceptionFlags();
  TestMemoryForms();
#endif
  TestHalfToSingle();
  TestSingleToHalf();
  if (verbose || hash != EXPECTED_HASH) {
    printf("hash 0x%016llxull\n", (unsigned long long)hash);
  }
  return hash != EXPECTED_HASH;
}
