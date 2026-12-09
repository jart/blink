// tests avx2 instructions against results from real hardware
//
// every result is folded into a hash, which is compared against the
// hash produced by an intel cpu. pass -v to print individual results
#pragma GCC target("avx2")
#include <cpuid.h>
#include <immintrin.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define EXPECTED_HASH 0x1bb3cc82410d7dccull

static int verbose;
static uint64_t hash = 0xcbf29ce484222325;
static uint64_t s = 0x1234567887654321;

static uint64_t rnd(void) {
  s ^= s << 13;
  s ^= s >> 7;
  s ^= s << 17;
  return s;
}

static __m256i ri(void) {
  uint64_t v[4];
  for (int i = 0; i < 4; ++i) {
    v[i] = rnd();
    if (rnd() % 3 == 0)
      v[i] &= 0x8000800080008000ull | (rnd() & 0x00ff00ff00ff00ffull);
    if (rnd() % 5 == 0)
      v[i] = rnd() % 70;  // small shift counts and indexes
  }
  return _mm256_loadu_si256((void *)v);
}

static void pr(const char *name, const void *p, int n) {
  const uint64_t *a = p;
  for (int i = 0; i < n / 8; ++i) {
    hash ^= a[i];
    hash *= 0x100000001b3;
  }
  if (verbose) {
    printf("%-16s", name);
    for (int i = n / 8 - 1; i >= 0; --i)
      printf(" %016llx", (unsigned long long)a[i]);
    printf("\n");
  }
}

#define X(name, expr)             \
  do {                            \
    __m128i t_ = (__m128i)(expr); \
    pr(name, &t_, 16);            \
  } while (0)
#define Y(name, expr)             \
  do {                            \
    __m256i t_ = (__m256i)(expr); \
    pr(name, &t_, 32);            \
  } while (0)
#define I(name, expr)      \
  do {                     \
    long long t_ = (expr); \
    pr(name, &t_, 8);      \
  } while (0)

// copies operand to unaligned memory so the compiler uses memory operands
typedef long long __m256i_u
    __attribute__((__vector_size__(32), __aligned__(1)));
typedef long long __m128i_u
    __attribute__((__vector_size__(16), __aligned__(1)));
static char buf[512] __attribute__((aligned(64)));
#define UM(x) (*(__m256i_u *)memcpy(buf + 3, &(x), 32))
#define UX(x) (*(__m128i_u *)memcpy(buf + 5, &(x), 16))

#define IMM8(F) F(0x00) F(0x1b) F(0x4e) F(0xb1) F(0xe4) F(0x93) F(0x27) F(0xff)

static char *page;

static int HasAvx2(void) {
  unsigned a, b, c, d, lo, hi;
  __cpuid(1, a, b, c, d);
  if (!(c & (1 << 27)) || !(c & (1 << 28)))
    return 0;  // osxsave, avx
  asm volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
  if ((lo & 6) != 6)
    return 0;  // os saves xmm and ymm state
  __cpuid_count(7, 0, a, b, c, d);
  return !!(b & (1 << 5));
}

static void Test(void) {
  page =
      mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (page == MAP_FAILED)
    exit(2);
  mprotect(page + 4096, 4096, PROT_NONE);
  int *tab = (int *)(page + 4096 - 256);
  for (int i = 0; i < 64; ++i)
    tab[i] = rnd();
  for (int it = 0; it < 120; ++it) {
    __m256i a = ri(), b = ri(), c = ri();
    __m128i xa = _mm256_castsi256_si128(a), xb = _mm256_castsi256_si128(b);
    // arithmetic
    Y("add_epi8", _mm256_add_epi8(a, b));
    Y("add_epi16", _mm256_add_epi16(a, b));
    Y("add_epi32", _mm256_add_epi32(a, UM(b)));
    Y("add_epi64", _mm256_add_epi64(a, b));
    Y("sub_epi8", _mm256_sub_epi8(a, b));
    Y("sub_epi64", _mm256_sub_epi64(a, b));
    Y("adds_epi8", _mm256_adds_epi8(a, b));
    Y("adds_epu16", _mm256_adds_epu16(a, b));
    Y("subs_epi16", _mm256_subs_epi16(a, b));
    Y("subs_epu8", _mm256_subs_epu8(a, b));
    Y("mullo_epi16", _mm256_mullo_epi16(a, b));
    Y("mulhi_epi16", _mm256_mulhi_epi16(a, b));
    Y("mulhi_epu16", _mm256_mulhi_epu16(a, b));
    Y("mullo_epi32", _mm256_mullo_epi32(a, UM(b)));
    Y("mul_epu32", _mm256_mul_epu32(a, b));
    Y("mul_epi32", _mm256_mul_epi32(a, b));
    Y("mulhrs_epi16", _mm256_mulhrs_epi16(a, b));
    Y("madd_epi16", _mm256_madd_epi16(a, b));
    Y("maddubs_epi16", _mm256_maddubs_epi16(a, b));
    Y("sad_epu8", _mm256_sad_epu8(a, b));
    Y("avg_epu8", _mm256_avg_epu8(a, b));
    Y("avg_epu16", _mm256_avg_epu16(a, b));
    Y("abs_epi8", _mm256_abs_epi8(a));
    Y("abs_epi16", _mm256_abs_epi16(a));
    Y("abs_epi32", _mm256_abs_epi32(UM(a)));
    Y("sign_epi8", _mm256_sign_epi8(a, b));
    Y("sign_epi16", _mm256_sign_epi16(a, b));
    Y("sign_epi32", _mm256_sign_epi32(a, b));
    Y("hadd_epi16", _mm256_hadd_epi16(a, b));
    Y("hadd_epi32", _mm256_hadd_epi32(a, b));
    Y("hadds_epi16", _mm256_hadds_epi16(a, b));
    Y("hsub_epi16", _mm256_hsub_epi16(a, b));
    Y("hsub_epi32", _mm256_hsub_epi32(a, b));
    Y("hsubs_epi16", _mm256_hsubs_epi16(a, b));
    // min max cmp logic
    Y("min_epi8", _mm256_min_epi8(a, b));
    Y("min_epu8", _mm256_min_epu8(a, b));
    Y("min_epi16", _mm256_min_epi16(a, b));
    Y("min_epu16", _mm256_min_epu16(a, b));
    Y("min_epi32", _mm256_min_epi32(a, b));
    Y("min_epu32", _mm256_min_epu32(a, b));
    Y("max_epi8", _mm256_max_epi8(a, b));
    Y("max_epu8", _mm256_max_epu8(a, b));
    Y("max_epi16", _mm256_max_epi16(a, b));
    Y("max_epu16", _mm256_max_epu16(a, b));
    Y("max_epi32", _mm256_max_epi32(a, b));
    Y("max_epu32", _mm256_max_epu32(a, UM(b)));
    Y("cmpeq_epi8", _mm256_cmpeq_epi8(a, b));
    Y("cmpeq_epi16", _mm256_cmpeq_epi16(a, a));
    Y("cmpeq_epi32", _mm256_cmpeq_epi32(a, b));
    Y("cmpeq_epi64", _mm256_cmpeq_epi64(a, b));
    Y("cmpgt_epi8", _mm256_cmpgt_epi8(a, b));
    Y("cmpgt_epi16", _mm256_cmpgt_epi16(a, b));
    Y("cmpgt_epi32", _mm256_cmpgt_epi32(a, b));
    Y("cmpgt_epi64", _mm256_cmpgt_epi64(a, UM(b)));
    Y("and", _mm256_and_si256(a, b));
    Y("andnot", _mm256_andnot_si256(a, UM(b)));
    Y("or", _mm256_or_si256(a, b));
    Y("xor", _mm256_xor_si256(a, b));
    I("movemask_epi8", _mm256_movemask_epi8(a));
    I("testz", _mm256_testz_si256(a, b));
    I("testc", _mm256_testc_si256(a, b));
    // shifts
#define SH(n)                                   \
  Y("slli_epi16_" #n, _mm256_slli_epi16(a, n)); \
  Y("srli_epi32_" #n, _mm256_srli_epi32(a, n)); \
  Y("srai_epi16_" #n, _mm256_srai_epi16(a, n)); \
  Y("srai_epi32_" #n, _mm256_srai_epi32(a, n)); \
  Y("slli_epi64_" #n, _mm256_slli_epi64(a, n)); \
  Y("srli_epi64_" #n, _mm256_srli_epi64(a, n));
    SH(0)
    SH(1) SH(7) SH(15) SH(16) SH(31) SH(33) SH(63) SH(64)
#define BS(n)                                \
  Y("bslli_" #n, _mm256_bslli_epi128(a, n)); \
  Y("bsrli_" #n, _mm256_bsrli_epi128(a, n));
        BS(0) BS(1) BS(5) BS(15) BS(16) {
      __m128i cnt = _mm_set_epi64x(rnd(), rnd() % 70);
      Y("sll_epi16", _mm256_sll_epi16(a, cnt));
      Y("sll_epi32", _mm256_sll_epi32(a, cnt));
      Y("sll_epi64", _mm256_sll_epi64(a, UX(cnt)));
      Y("srl_epi16", _mm256_srl_epi16(a, cnt));
      Y("srl_epi32", _mm256_srl_epi32(a, cnt));
      Y("srl_epi64", _mm256_srl_epi64(a, cnt));
      Y("sra_epi16", _mm256_sra_epi16(a, UX(cnt)));
      Y("sra_epi32", _mm256_sra_epi32(a, cnt));
    }
    Y("sllv_epi32", _mm256_sllv_epi32(a, b));
    Y("sllv_epi64", _mm256_sllv_epi64(a, UM(b)));
    Y("srlv_epi32", _mm256_srlv_epi32(a, b));
    Y("srlv_epi64", _mm256_srlv_epi64(a, b));
    Y("srav_epi32", _mm256_srav_epi32(a, b));
    X("sllv_epi32x", _mm_sllv_epi32(xa, xb));
    X("srlv_epi64x", _mm_srlv_epi64(xa, xb));
    X("srav_epi32x", _mm_srav_epi32(xa, xb));
    // shuffles, unpacks, packs
    Y("shuffle_epi8", _mm256_shuffle_epi8(a, b));
#define SHUF(n)                                                 \
  Y("shuffle_epi32_" #n, _mm256_shuffle_epi32(a, n));           \
  Y("shufflehi_" #n, _mm256_shufflehi_epi16(a, n));             \
  Y("shufflelo_" #n, _mm256_shufflelo_epi16(UM(a), n));         \
  Y("permute4x64_" #n, _mm256_permute4x64_epi64(a, n));         \
  Y("permute4x64pd_" #n, _mm256_permute4x64_pd((__m256d)a, n)); \
  Y("blend_epi16_" #n, _mm256_blend_epi16(a, b, n));            \
  Y("blend_epi32_" #n, _mm256_blend_epi32(a, b, n));            \
  X("blend_epi32x_" #n, _mm_blend_epi32(xa, xb, n));            \
  Y("mpsadbw_" #n, _mm256_mpsadbw_epu8(a, b, n));               \
  Y("perm2x128_" #n, _mm256_permute2x128_si256(a, b, n));
    IMM8(SHUF)
#define ALR(n) Y("alignr_" #n, _mm256_alignr_epi8(a, b, n));
    ALR(0)
    ALR(3) ALR(15) ALR(16) ALR(17) ALR(31) ALR(32)
        Y("unpacklo_epi8", _mm256_unpacklo_epi8(a, b));
    Y("unpackhi_epi8", _mm256_unpackhi_epi8(a, b));
    Y("unpacklo_epi16", _mm256_unpacklo_epi16(a, b));
    Y("unpackhi_epi16", _mm256_unpackhi_epi16(a, b));
    Y("unpacklo_epi32", _mm256_unpacklo_epi32(a, b));
    Y("unpackhi_epi32", _mm256_unpackhi_epi32(a, UM(b)));
    Y("unpacklo_epi64", _mm256_unpacklo_epi64(a, b));
    Y("unpackhi_epi64", _mm256_unpackhi_epi64(a, b));
    Y("packs_epi16", _mm256_packs_epi16(a, b));
    Y("packs_epi32", _mm256_packs_epi32(a, b));
    Y("packus_epi16", _mm256_packus_epi16(a, b));
    Y("packus_epi32", _mm256_packus_epi32(a, UM(b)));
    Y("blendv_epi8", _mm256_blendv_epi8(a, b, c));
    Y("permutevar8x32", _mm256_permutevar8x32_epi32(a, b));
    Y("permutevar8x32ps", _mm256_permutevar8x32_ps((__m256)a, UM(b)));
    // extend
    Y("cvtepi8_epi16", _mm256_cvtepi8_epi16(xa));
    Y("cvtepi8_epi32", _mm256_cvtepi8_epi32(xa));
    Y("cvtepi8_epi64", _mm256_cvtepi8_epi64(xa));
    Y("cvtepi16_epi32", _mm256_cvtepi16_epi32(UX(xa)));
    Y("cvtepi16_epi64", _mm256_cvtepi16_epi64(xa));
    Y("cvtepi32_epi64", _mm256_cvtepi32_epi64(xa));
    Y("cvtepu8_epi16", _mm256_cvtepu8_epi16(xa));
    Y("cvtepu8_epi32", _mm256_cvtepu8_epi32(xa));
    Y("cvtepu8_epi64", _mm256_cvtepu8_epi64(xa));
    Y("cvtepu16_epi32", _mm256_cvtepu16_epi32(xa));
    Y("cvtepu16_epi64", _mm256_cvtepu16_epi64(xa));
    Y("cvtepu32_epi64", _mm256_cvtepu32_epi64(UX(xa)));
    // broadcast, insert, extract
    Y("bcast_epi8", _mm256_broadcastb_epi8(xa));
    Y("bcast_epi16", _mm256_broadcastw_epi16(xa));
    Y("bcast_epi32", _mm256_broadcastd_epi32(xa));
    Y("bcast_epi64", _mm256_broadcastq_epi64(xa));
    X("bcast_epi8x", _mm_broadcastb_epi8(xa));
    X("bcast_epi64x", _mm_broadcastq_epi64(xa));
    Y("bcast_ss", _mm256_broadcastss_ps((__m128)xa));
    Y("bcast_sd", _mm256_broadcastsd_pd((__m128d)xa));
    Y("set1_epi8", _mm256_set1_epi8(*(volatile char *)buf));
    Y("set1_epi16_m", _mm256_set1_epi16(*(volatile short *)(buf + 1)));
    Y("bcast_si128", _mm256_broadcastsi128_si256(UX(xb)));
    Y("inserti128_0", _mm256_inserti128_si256(a, xb, 0));
    Y("inserti128_1", _mm256_inserti128_si256(a, UX(xb), 1));
    X("extracti128_0", _mm256_extracti128_si256(a, 0));
    X("extracti128_1", _mm256_extracti128_si256(b, 1));
    {
      __m128i t;
      _mm_storeu_si128((void *)(buf + 7), _mm256_extracti128_si256(c, 1));
      memcpy(&t, buf + 7, 16);
      X("extracti128_m", t);
    }
    Y("stream_load", _mm256_stream_load_si256((void *)memcpy(
                         __builtin_assume_aligned(buf + 64, 32), &c, 32)));
    // masked loads and stores; masked out elements point into the guard page
    {
      __m256i msk = _mm256_srai_epi32(c, 31),
              msk64 = _mm256_srai_epi32(_mm256_shuffle_epi32(c, 0xf5), 31);
      char *end = page + 4096;
      memset(end - 32, 0x5a, 32);
      Y("maskload_epi32", _mm256_maskload_epi32((int *)(end - 32), msk));
      Y("maskload_epi64",
        _mm256_maskload_epi64((long long *)(end - 32), msk64));
      X("maskload_epi32x",
        _mm_maskload_epi32((int *)(end - 16), _mm256_castsi256_si128(msk)));
      // only low elements are set, rest would fault if touched
      __m256i lo = _mm256_set_epi32(0, 0, 0, 0, -1, 0, -1, -1);
      Y("maskload_edge", _mm256_maskload_epi32((int *)(end - 16), lo));
      memset(end - 32, 0, 32);
      _mm256_maskstore_epi32((int *)(end - 32), msk, a);
      Y("maskstore_epi32", _mm256_loadu_si256((void *)(end - 32)));
      _mm256_maskstore_epi64((long long *)(end - 32), msk64, b);
      Y("maskstore_epi64", _mm256_loadu_si256((void *)(end - 32)));
      _mm256_maskstore_epi32((int *)(end - 16), lo, b);
      Y("maskstore_edge", _mm256_loadu_si256((void *)(end - 32)));
    }
    // gathers
    {
      __m256i idx = _mm256_and_si256(a, _mm256_set1_epi32(63));
      __m256i idx64 = _mm256_and_si256(a, _mm256_set1_epi64x(63));
      __m128i xidx = _mm256_castsi256_si128(idx),
              xidx64 = _mm256_castsi256_si128(idx64);
      __m256i msk = _mm256_srai_epi32(c, 31);
      __m256i msk64 = _mm256_srai_epi32(_mm256_shuffle_epi32(c, 0xf5), 31);
      Y("i32gather_epi32", _mm256_i32gather_epi32(tab, idx, 4));
      Y("i32gather_epi32m", _mm256_mask_i32gather_epi32(b, tab, idx, msk, 4));
      Y("i32gather_epi64", _mm256_i32gather_epi64((long long *)tab, xidx, 2));
      Y("i32gather_epi64m",
        _mm256_mask_i32gather_epi64(b, (long long *)tab, xidx, msk64, 2));
      X("i64gather_epi32", _mm256_i64gather_epi32(tab, idx64, 4));
      X("i64gather_epi32m",
        _mm256_mask_i64gather_epi32(xb, tab, idx64, _mm256_castsi256_si128(msk),
                                    1));
      Y("i64gather_epi64", _mm256_i64gather_epi64((long long *)tab, idx64, 2));
      Y("i64gather_epi64m",
        _mm256_mask_i64gather_epi64(b, (long long *)tab, idx64, msk64, 1));
      X("i32gather_epi32x",
        _mm_i32gather_epi32(tab + 8, _mm_sub_epi32(xidx, _mm_set1_epi32(8)),
                            4));
      X("i64gather_epi64x", _mm_i64gather_epi64((long long *)tab, xidx64, 2));
      X("i64gather_epi32x", _mm_i64gather_epi32(tab, xidx64, 4));
      Y("i32gather_ps", _mm256_i32gather_ps((float *)tab, idx, 4));
      Y("i32gather_pd", _mm256_i32gather_pd((double *)tab, xidx, 2));
      X("i64gather_ps", _mm256_i64gather_ps((float *)tab, idx64, 4));
      Y("i64gather_pd", _mm256_i64gather_pd((double *)tab, idx64, 1));
      // masked off elements point past the guard page
      __m256i far =
          _mm256_set_epi32(100000, 100000, 100000, 100000, 3, 100000, 1, 0);
      Y("gather_edge",
        _mm256_mask_i32gather_epi32(
            a, tab, far, _mm256_set_epi32(0, 0, 0, 0, -1, 0, -1, -1), 4));
    }
  }
  munmap(page, 8192);
}

// tests that a gather which faults partway through can be resumed by
// the signal handler, since completed elements have their mask cleared
static int faults;
static void *faultaddr;

static void OnSegv(int sig, siginfo_t *si, void *ctx) {
  faultaddr = si->si_addr;
  ++faults;
  mprotect(page + 4096, 4096, PROT_READ | PROT_WRITE);
}

static void TestGatherFault(void) {
  struct sigaction sa = {.sa_sigaction = OnSegv, .sa_flags = SA_SIGINFO};
  sigaction(SIGSEGV, &sa, 0);
  page =
      mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (page == MAP_FAILED)
    exit(3);
  int *p = (int *)page;
  for (int i = 0; i < 2048; ++i)
    p[i] = i * 3 + 1;
  mprotect(page + 4096, 4096, PROT_NONE);
  __m256i idx = _mm256_set_epi32(7, 1500, 6, 1100, 5, 1024, 2, 1);
  __m256i msk = _mm256_set_epi32(-1, -1, 0, -1, -1, -1, -1, -1);
  __m256i r =
      _mm256_mask_i32gather_epi32(_mm256_set1_epi32(-1), p, idx, msk, 4);
  int o[8], want[8] = {4, 7, 3073, 16, 3301, -1, 4501, 22};
  _mm256_storeu_si256((void *)o, r);
  if (faults != 1)
    exit(4);
  if (faultaddr != page + 4096)
    exit(5);
  if (memcmp(o, want, sizeof(o)))
    exit(6);
  munmap(page, 8192);
}

int main(int argc, char *argv[]) {
  verbose = argc > 1 && !strcmp(argv[1], "-v");
  if (!HasAvx2()) {
    fprintf(stderr, "skipping avx2 test because cpu doesn't support it\n");
    return 0;
  }
  Test();
  if (hash != EXPECTED_HASH) {
    fprintf(stderr, "avx2 hash mismatch: got %016llx want %016llx\n",
            (unsigned long long)hash, (unsigned long long)EXPECTED_HASH);
    return 1;
  }
  TestGatherFault();
  return 0;
}
