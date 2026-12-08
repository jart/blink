#ifndef BLINK_DUBBLE_H_
#define BLINK_DUBBLE_H_
#include "blink/builtin.h"
#include "blink/types.h"

// double-word (128-bit) integer arithmetic
//
// results are returned as two-word structs, which all the major abis
// return in a register pair, so they cost the same as a u64 result.
// hosts with __int128 or x86-64 use inline fast paths, and the rest
// call portable implementations in dubble.c

struct Dubble {
  u64 lo;
  u64 hi;
};

struct Quorem {
  u64 quo;
  u64 rem;
};

struct Dubble DubbleMulPortable(u64, u64);
struct Dubble DubbleImulPortable(i64, i64);
struct Quorem DubbleUdivPortable(u64, u64, u64);

static inline struct Dubble DubbleNeg(struct Dubble x) {
  struct Dubble r;
  r.lo = -x.lo;
  r.hi = -x.hi - !!x.lo;
  return r;
}

// computes 128-bit product of unsigned 64-bit numbers
static inline struct Dubble DubbleMul(u64 a, u64 b) {
#ifdef HAVE_INT128
  struct Dubble r;
  unsigned __int128 p = (unsigned __int128)a * b;
  r.lo = p;
  r.hi = p >> 64;
  return r;
#else
  return DubbleMulPortable(a, b);
#endif
}

// computes 128-bit product of signed 64-bit numbers
static inline struct Dubble DubbleImul(i64 a, i64 b) {
#ifdef HAVE_INT128
  struct Dubble r;
  __int128 p = (__int128)a * b;
  r.lo = p;
  r.hi = (unsigned __int128)p >> 64;
  return r;
#else
  return DubbleImulPortable(a, b);
#endif
}

// divides unsigned 128-bit hi:lo by 64-bit d
// the caller must ensure hi < d, i.e. the quotient fits in 64 bits,
// which also implies d is nonzero. this is the same contract as the
// x86 div instruction, so emulating it is just one comparison
static inline struct Quorem DubbleUdiv(u64 hi, u64 lo, u64 d) {
#if defined(__x86_64__) && defined(__GNUC__) && !defined(__FILC__)
  struct Quorem r;
  asm("divq\t%4" : "=a"(r.quo), "=d"(r.rem) : "0"(lo), "1"(hi), "rm"(d));
  return r;
#elif defined(HAVE_INT128)
  struct Quorem r;
  r.quo = ((unsigned __int128)hi << 64 | lo) / d;
  r.rem = lo - r.quo * d;  // exact, since the true remainder is < d
  return r;
#else
  return DubbleUdivPortable(hi, lo, d);
#endif
}

#endif /* BLINK_DUBBLE_H_ */
