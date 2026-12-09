// tests sse4.2 string comparison and crc32 instructions
//
// every result is folded into a hash, which is compared against the
// hash produced by an intel cpu. it's tested with both legacy and vex
// encodings, since gcc's %v asm modifier emits a v prefix under avx
#include <cpuid.h>
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define EXPECTED_HASH 0xe96d7781c269f2bdull

static uint64_t s;
static uint64_t hash;

static uint64_t rnd(void) {
  s ^= s << 13;
  s ^= s >> 7;
  s ^= s << 17;
  return s;
}

static void mix(uint64_t x) {
  hash ^= x;
  hash *= 0x100000001b3;
}

#define FL "pushf\n\tpop %1\n\t"
#define TESTIMM(IMM)                                                        \
  {                                                                         \
    unsigned long c, f;                                                     \
    __m128i r;                                                              \
    asm("%vpcmpestri $" #IMM ",%3,%2\n\t" FL : "=c"(c), "=r"(f)             \
        : "x"(a), "x"(b), "a"(la), "d"(lb) : "cc");                         \
    mix(c), mix(f & 0x8d5);                                                 \
    asm("%vpcmpestri $" #IMM ",%3,%2\n\t" FL : "=c"(c), "=r"(f)             \
        : "x"(a), "m"(b), "a"(la), "d"(lb) : "cc");                         \
    mix(c), mix(f & 0x8d5);                                                 \
    asm("%vpcmpistri $" #IMM ",%3,%2\n\t" FL : "=c"(c), "=r"(f)             \
        : "x"(a), "x"(b) : "cc");                                           \
    mix(c), mix(f & 0x8d5);                                                 \
    asm("%vpcmpestrm $" #IMM ",%3,%2\n\t" FL : "=Yz"(r), "=r"(f)            \
        : "x"(a), "x"(b), "a"(la), "d"(lb) : "cc");                         \
    mix(r[0]), mix(r[1]), mix(f & 0x8d5);                                   \
    asm("%vpcmpistrm $" #IMM ",%3,%2\n\t" FL : "=Yz"(r), "=r"(f)            \
        : "x"(a), "m"(b) : "cc");                                           \
    mix(r[0]), mix(r[1]), mix(f & 0x8d5);                                   \
  }
#define T8(x) TESTIMM(x##0) TESTIMM(x##1) TESTIMM(x##2) TESTIMM(x##3) TESTIMM(x##4) TESTIMM(x##5) TESTIMM(x##6) TESTIMM(x##7)
__attribute__((__target__("sse4.2"))) static long Len(void) {
  switch (rnd() % 8) {
    case 0: return -(long)(rnd() % 20);
    case 1: return rnd() % 40;
    case 2: return (long)rnd();
    case 3: return 0x80000000L + rnd() % 3;
    default: return rnd() % 17;
  }
}
__attribute__((__target__("sse4.2"))) static __m128i Str(void) {
  unsigned char v[16];
  int mode = rnd() % 4;
  for (int i = 0; i < 16; ++i) {
    v[i] = mode == 0 ? rnd() : "abcAB\x80\xff\x7f\x01"[rnd() % 9];
    if (rnd() % 12 == 0) v[i] = 0;
  }
  if (mode == 3) memcpy(v, "\0\0", rnd() % 3);
  return _mm_loadu_si128((void *)v);
}
#define DEFINE_TEST(NAME, TARGET)                    \
  __attribute__((__target__(TARGET))) static uint64_t NAME(void) { \
    s = 0x9e3779b97f4a7c15;                          \
    hash = 0xcbf29ce484222325;                       \
    BODY                                             \
    return hash;                                     \
  }

#define BODY \
  for (int it = 0; it < 300; ++it) { \
    __m128i a = Str(), b = Str(); \
    if (rnd() % 4 == 0) b = rnd() % 2 ? _mm_alignr_epi8(b, a, 3) : _mm_alignr_epi8(b, a, 6);  /*  substrings */ \
    long la = Len(), lb = Len(); \
    T8(0) T8(1) T8(2) T8(3) T8(4) T8(5) T8(6) T8(7) T8(8) T8(9) \
    T8(10) T8(11) T8(12) T8(13) T8(14) T8(15) \
    {  /*  rex.w explicit lengths */ \
      unsigned long c, f; \
      long qa = (long)rnd() >> (rnd() % 64), qb = -(long)(rnd() % 30); \
      register __m128i xa asm("xmm1") = a, xb asm("xmm2") = b; \
      /* pcmpestriq $0x0c,%xmm2,%xmm1 (old assemblers lack the mnemonic) */ \
      asm(".byte 0x66,0x48,0x0f,0x3a,0x61,0xca,0x0c\n\t" FL : "=c"(c), "=r"(f) : "x"(xa), "x"(xb), "a"(qa), "d"(qb) : "cc"); \
      mix(c), mix(f & 0x8d5); \
      asm(".byte 0x66,0x48,0x0f,0x3a,0x61,0xca,0x4d\n\t" FL : "=c"(c), "=r"(f) : "x"(xa), "x"(xb), "a"(qa), "d"(qa) : "cc"); \
      mix(c), mix(f & 0x8d5); \
    } \
    {  /*  crc32 */ \
      uint64_t h = rnd(), x = rnd(), r; \
      uint8_t m8 = x; uint16_t m16 = x; uint32_t m32 = x; \
      r = h; asm("crc32b %1,%k0" : "+r"(r) : "q"((uint8_t)x)); mix(r); \
      r = h; asm("crc32w %1,%k0" : "+r"(r) : "r"((uint16_t)x)); mix(r); \
      r = h; asm("crc32l %1,%k0" : "+r"(r) : "r"((uint32_t)x)); mix(r); \
      r = h; asm("crc32q %1,%0" : "+r"(r) : "r"(x)); mix(r); \
      r = h; asm("crc32b %1,%k0" : "+r"(r) : "m"(m8)); mix(r); \
      r = h; asm("crc32w %1,%k0" : "+r"(r) : "m"(m16)); mix(r); \
      r = h; asm("crc32l %1,%k0" : "+r"(r) : "m"(m32)); mix(r); \
      r = h; asm("crc32q %1,%0" : "+r"(r) : "m"(x)); mix(r); \
      r = h; asm("crc32b %1,%0" : "+r"(r) : "q"((uint8_t)x)); mix(r); \
      \
    } \
  }

DEFINE_TEST(TestLegacy, "sse4.2")
DEFINE_TEST(TestVex, "avx,sse4.2")

int main(int argc, char *argv[]) {
  uint64_t h;
  unsigned a, b, c, d, lo, hi;
  __cpuid(1, a, b, c, d);
  if (!(c & (1 << 20))) {
    fprintf(stderr, "skipping sse4.2 test because cpu doesn't support it\n");
    return 0;
  }
  if ((h = TestLegacy()) != EXPECTED_HASH) {
    fprintf(stderr, "sse4.2 hash mismatch: got %016llx want %016llx\n",
            (unsigned long long)h, (unsigned long long)EXPECTED_HASH);
    return 1;
  }
  if ((c & (1 << 27)) && (c & (1 << 28))) {
    asm volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) == 6 && (h = TestVex()) != EXPECTED_HASH) {
      fprintf(stderr, "vex sse4.2 hash mismatch: got %016llx want %016llx\n",
              (unsigned long long)h, (unsigned long long)EXPECTED_HASH);
      return 2;
    }
  }
  return 0;
}
