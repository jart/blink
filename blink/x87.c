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
#include "blink/x87.h"
#include <string.h>
#include "blink/bitscan.h"

/**
 * @fileoverview x87 80-bit extended precision software floating point.
 *
 * This implements the arithmetic of the Intel 8087 family coprocessor
 * using only 64-bit integer operations, so it'll work the same on any
 * host. Results are intended to match real hardware bit-for-bit, which
 * includes precision control, rounding control, the c1 roundup flag,
 * denormal handling, unsupported encodings, nan propagation, and the
 * bias adjusted results x87 produces for unmasked overflow/underflow.
 */

#define kBias     16383
#define kMaxExp   0x7fff
#define kWrap     24576  // bias adjust for unmasked overflow/underflow
#define kQuietBit 0x4000000000000000ull
#define kIntBit   0x8000000000000000ull

// x86 detects tininess after rounding
#define kTininessAfterRounding 1

const struct X87 kX87Indefinite = {0xc000000000000000ull, 0xffff};

////////////////////////////////////////////////////////////////////////////////
// WIDE INTEGER HELPERS

// computes 128-bit product of two 64-bit numbers
static void Mul64(u64 a, u64 b, u64 *hi, u64 *lo) {
  u64 a0 = (u32)a, a1 = a >> 32;
  u64 b0 = (u32)b, b1 = b >> 32;
  u64 p00 = a0 * b0;
  u64 p01 = a0 * b1;
  u64 p10 = a1 * b0;
  u64 p11 = a1 * b1;
  u64 mid = (p00 >> 32) + (u32)p01 + (u32)p10;
  *lo = (mid << 32) | (u32)p00;
  *hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

// divides 128-bit number by 64-bit number, where hi < d
// this is hacker's delight divlu() using 32-bit digits
static u64 Div128(u64 hi, u64 lo, u64 d, u64 *rem) {
  int s;
  u64 b = 0x100000000ull;
  u64 un1, un0, vn1, vn0, q1, q0, un32, un21, un10, rhat;
  s = clz(d);
  d <<= s;
  vn1 = d >> 32;
  vn0 = (u32)d;
  un32 = s ? (hi << s) | (lo >> (64 - s)) : hi;
  un10 = lo << s;
  un1 = un10 >> 32;
  un0 = (u32)un10;
  q1 = un32 / vn1;
  rhat = un32 - q1 * vn1;
  while (q1 >= b || q1 * vn0 > b * rhat + un1) {
    q1 -= 1;
    rhat += vn1;
    if (rhat >= b)
      break;
  }
  un21 = un32 * b + un1 - q1 * d;
  q0 = un21 / vn1;
  rhat = un21 - q0 * vn1;
  while (q0 >= b || q0 * vn0 > b * rhat + un0) {
    q0 -= 1;
    rhat += vn1;
    if (rhat >= b)
      break;
  }
  if (rem)
    *rem = (un21 * b + un0 - q0 * d) >> s;
  return q1 * b + q0;
}

// shifts 128-bit number right, or'ing lost bits into the lowest bit
static void ShiftRightJam128(u64 *hi, u64 *lo, int n) {
  u64 h = *hi, l = *lo;
  if (n <= 0)
    return;
  if (n < 64) {
    *lo = (h << (64 - n)) | (l >> n) | !!(l << (64 - n));
    *hi = h >> n;
  } else if (n == 64) {
    *lo = h | !!l;
    *hi = 0;
  } else if (n < 128) {
    *lo = (h >> (n - 64)) | !!((h << (128 - n)) | l);
    *hi = 0;
  } else {
    *lo = !!(h | l);
    *hi = 0;
  }
}

static void ShiftLeft128(u64 *hi, u64 *lo, int n) {
  if (n <= 0)
    return;
  if (n < 64) {
    *hi = (*hi << n) | (*lo >> (64 - n));
    *lo <<= n;
  } else if (n < 128) {
    *hi = *lo << (n - 64);
    *lo = 0;
  } else {
    *hi = *lo = 0;
  }
}

static int Compare128(u64 ah, u64 al, u64 bh, u64 bl) {
  if (ah != bh)
    return ah < bh ? -1 : 1;
  if (al != bl)
    return al < bl ? -1 : 1;
  return 0;
}

static void Sub128(u64 ah, u64 al, u64 bh, u64 bl, u64 *rh, u64 *rl) {
  *rl = al - bl;
  *rh = ah - bh - (al < bl);
}

static void Add128(u64 ah, u64 al, u64 bh, u64 bl, u64 *rh, u64 *rl) {
  *rl = al + bl;
  *rh = ah + bh + (*rl < al);
}

////////////////////////////////////////////////////////////////////////////////
// ENCODING

void X87InitEnv(struct X87Env *env, u16 cw) {
  env->masks = cw & 0x3f;
  env->pc = (cw >> 8) & 3;
  env->rc = (cw >> 10) & 3;
  env->flags = 0;
}

struct X87 X87Make(bool sign, int exp, u64 m) {
  struct X87 x;
  x.m = m;
  x.se = (u16)(sign << 15 | (exp & kMaxExp));
  return x;
}

bool X87Sign(struct X87 x) {
  return x.se >> 15;
}

static int Exp(struct X87 x) {
  return x.se & kMaxExp;
}

int X87Classify(struct X87 x) {
  int e = Exp(x);
  if (!e)
    return x.m ? kX87Denormal : kX87Zero;
  if (!(x.m & kIntBit))
    return kX87Unsupported;
  if (e == kMaxExp)
    return (x.m << 1) ? kX87Nan : kX87Infinity;
  return kX87Normal;
}

bool X87IsNan(struct X87 x) {
  return X87Classify(x) == kX87Nan;
}

bool X87IsSignalingNan(struct X87 x) {
  return X87IsNan(x) && !(x.m & kQuietBit);
}

bool X87IsZero(struct X87 x) {
  return X87Classify(x) == kX87Zero;
}

void X87Store(u8 b[10], struct X87 x) {
  int i;
  for (i = 0; i < 8; ++i)
    b[i] = x.m >> (i * 8);
  b[8] = x.se;
  b[9] = x.se >> 8;
}

struct X87 X87Load(const u8 b[10]) {
  int i;
  struct X87 x;
  for (x.m = 0, i = 8; i--;)
    x.m = x.m << 8 | b[i];
  x.se = b[8] | b[9] << 8;
  return x;
}

struct X87 X87Abs(struct X87 x) {
  x.se &= kMaxExp;
  return x;
}

struct X87 X87Chs(struct X87 x) {
  x.se ^= 0x8000;
  return x;
}

static struct X87 Zero(bool sign) {
  return X87Make(sign, 0, 0);
}

static struct X87 Infinity(bool sign) {
  return X87Make(sign, kMaxExp, kIntBit);
}

////////////////////////////////////////////////////////////////////////////////
// EXCEPTIONAL VALUES

struct X87 X87Invalid(struct X87Env *env) {
  env->flags |= kX87Ie;
  return kX87Indefinite;
}

static struct X87 Quiet(struct X87 x) {
  x.m |= kQuietBit;
  return x;
}

// turns signaling nan into quiet nan
struct X87 X87Quiet(struct X87 x) {
  if (X87IsNan(x))
    x = Quiet(x);
  return x;
}

// picks result when one or both operands are nan
struct X87 X87PropagateNan(struct X87Env *env, struct X87 a, struct X87 b) {
  bool an = X87IsNan(a), bn = X87IsNan(b);
  if (X87IsSignalingNan(a) || X87IsSignalingNan(b))
    env->flags |= kX87Ie;
  if (an && bn) {
    // when both are nan, x87 prefers the quiet one, and if they're the
    // same kind then it picks the one having the larger significand
    if ((a.m & kQuietBit) != (b.m & kQuietBit)) {
      return Quiet((a.m & kQuietBit) ? a : b);
    }
    if ((a.m | kQuietBit) != (b.m | kQuietBit)) {
      return Quiet((a.m | kQuietBit) > (b.m | kQuietBit) ? a : b);
    }
    return Quiet(X87Sign(a) ? b : a);
  }
  return Quiet(an ? a : b);
}

// handles nan and unsupported operands for unary operations
bool X87Prelude1(struct X87Env *env, struct X87 a, struct X87 *res) {
  switch (X87Classify(a)) {
    case kX87Unsupported:
      *res = X87Invalid(env);
      return true;
    case kX87Nan:
      *res = X87PropagateNan(env, a, a);
      return true;
    default:
      return false;
  }
}

// handles nan and unsupported operands for binary operations
bool X87Prelude2(struct X87Env *env, struct X87 a, struct X87 b,
                 struct X87 *res) {
  int ca = X87Classify(a);
  int cb = X87Classify(b);
  if (ca == kX87Unsupported || cb == kX87Unsupported) {
    *res = X87Invalid(env);
    return true;
  }
  if (ca == kX87Nan || cb == kX87Nan) {
    *res = X87PropagateNan(env, a, b);
    return true;
  }
  return false;
}

/**
 * Raises denormal operand exception if a or b is denormal.
 *
 * x87 checks for this after the invalid and divide by zero exceptions,
 * so each operation should call this once those have been ruled out.
 * When this exception is unmasked, hardware won't compute anything else
 * and the destination isn't modified.
 *
 * @return true if caller should stop, because exception is unmasked
 */
bool X87Denormal(struct X87Env *env, struct X87 a, struct X87 b) {
  if (X87Classify(a) == kX87Denormal || X87Classify(b) == kX87Denormal) {
    env->flags |= kX87De;
    return !(env->masks & kX87De);
  }
  return false;
}

/**
 * Unpacks finite nonzero number into normalized form.
 *
 * The significand will have its most significant bit set, and the
 * exponent will be biased but may be less than one for denormals.
 */
bool X87Unpack(struct X87Env *env, struct X87 x, bool *s, int *e, u64 *m) {
  int n;
  (void)env;
  *s = X87Sign(x);
  *e = Exp(x);
  *m = x.m;
  if (!*m)
    return false;
  if (!*e)
    *e = 1;  // denormal or pseudo-denormal
  n = clz(*m);
  *m <<= n;
  *e -= n;
  return true;
}

////////////////////////////////////////////////////////////////////////////////
// ROUNDING

static int PrecisionBits(struct X87Env *env) {
  switch (env->pc) {
    case kX87Precision24:
      return 24;
    case kX87Precision53:
      return 53;
    default:
      return 64;
  }
}

// decides if rounding to `prec` bits increments the significand
static bool RoundsUp(struct X87Env *env, bool sign, u64 sig, u64 extra,
                     int prec, bool *inexact) {
  int k = 64 - prec;
  bool half, sticky, lsb;
  if (k) {
    u64 low = sig & ((1ull << k) - 1);
    half = (low >> (k - 1)) & 1;
    sticky = (low & ((1ull << (k - 1)) - 1)) || extra;
    lsb = (sig >> k) & 1;
  } else {
    half = extra >> 63;
    sticky = !!(extra << 1);
    lsb = sig & 1;
  }
  *inexact = half || sticky;
  switch (env->rc) {
    case kX87RoundNearest:
      return half && (sticky || lsb);
    case kX87RoundDown:
      return *inexact && sign;
    case kX87RoundUp:
      return *inexact && !sign;
    default:
      return false;
  }
}

// rounds significand to `prec` bits, returning true if it carried out
static bool RoundSig(struct X87Env *env, bool sign, u64 *sig, u64 extra,
                     int prec, bool *inexact, bool *up) {
  int k = 64 - prec;
  u64 old;
  *up = RoundsUp(env, sign, *sig, extra, prec, inexact);
  if (k)
    *sig &= ~((1ull << k) - 1);
  if (*up) {
    old = *sig;
    *sig += 1ull << k;
    if (*sig < old) {
      *sig = kIntBit;
      return true;
    }
  }
  return false;
}

/**
 * Rounds and packs extended precision result.
 *
 * The value is `sig.extra × 2^(exp-16383-63)` where `sig` should have
 * its most significant bit set (i.e. be normalized) and `extra` holds
 * the bits beyond the significand. This implements precision control,
 * rounding control, gradual underflow, overflow, and the x87 behavior
 * of bias adjusting results when overflow/underflow are unmasked.
 */
struct X87 X87RoundPack(struct X87Env *env, bool sign, int exp, u64 sig,
                        u64 extra, int prec) {
  bool tiny, inexact, up;
  if (!sig && !extra)
    return Zero(sign);
  if (!sig) {
    sig = extra;
    extra = 0;
    exp -= 64;
  }
  if (!(sig & kIntBit)) {
    int n = clz(sig);
    ShiftLeft128(&sig, &extra, n);
    exp -= n;
  }
  // detect tininess
  tiny = false;
  if (exp <= 0) {
    tiny = true;
    if (kTininessAfterRounding && exp == 0) {
      u64 s2 = sig;
      bool ix, u2;
      if (RoundSig(env, sign, &s2, extra, prec, &ix, &u2)) {
        tiny = false;  // rounding to unbounded exponent reaches 2^emin
      }
    }
  }
  if (tiny && !(env->masks & kX87Ue) && exp + kWrap > 0) {
    // unmasked underflow delivers result with exponent wrapped around
    env->flags |= kX87Ue;
    exp += kWrap;
    if (RoundSig(env, sign, &sig, extra, prec, &inexact, &up))
      ++exp;
    if (inexact)
      env->flags |= kX87Pe;
    if (up)
      env->flags |= kX87C1;
    return X87Make(sign, exp, sig);
  }
  if (exp <= 0) {
    // denormalize
    ShiftRightJam128(&sig, &extra, 1 - exp);
    exp = 0;
    RoundSig(env, sign, &sig, extra, prec, &inexact, &up);
    if (sig & kIntBit)
      exp = 1;
    if (inexact) {
      env->flags |= kX87Pe;
      if (tiny)
        env->flags |= kX87Ue;
    }
    if (tiny && !(env->masks & kX87Ue))
      env->flags |= kX87Ue;  // too tiny for bias adjust
    if (up)
      env->flags |= kX87C1;
    return X87Make(sign, exp, sig);
  }
  if (RoundSig(env, sign, &sig, extra, prec, &inexact, &up))
    ++exp;
  if (exp >= kMaxExp) {
    env->flags |= kX87Oe;
    if (!(env->masks & kX87Oe) && exp - kWrap >= kMaxExp) {
      // too large even for bias adjust
      env->flags |= kX87Pe | kX87C1;
      return Infinity(sign);
    }
    if (!(env->masks & kX87Oe)) {
      exp -= kWrap;
      if (inexact)
        env->flags |= kX87Pe;
      if (up)
        env->flags |= kX87C1;
      return X87Make(sign, exp, sig);
    }
    env->flags |= kX87Pe;
    if (env->rc == kX87RoundNearest || (env->rc == kX87RoundUp && !sign) ||
        (env->rc == kX87RoundDown && sign)) {
      env->flags |= kX87C1;
      return Infinity(sign);
    } else {
      return X87Make(sign, kMaxExp - 1, ~0ull << (64 - prec));
    }
  }
  if (inexact)
    env->flags |= kX87Pe;
  if (up)
    env->flags |= kX87C1;
  return X87Make(sign, exp, sig);
}

static struct X87 Round(struct X87Env *env, bool sign, int exp, u64 sig,
                        u64 extra) {
  return X87RoundPack(env, sign, exp, sig, extra, PrecisionBits(env));
}

////////////////////////////////////////////////////////////////////////////////
// ARITHMETIC

static struct X87 AddMags(struct X87Env *env, struct X87 a, struct X87 b,
                          bool sign) {
  bool s;
  int ea, eb, d;
  u64 ma, mb, hi, lo, bh, bl;
  X87Unpack(env, a, &s, &ea, &ma);
  X87Unpack(env, b, &s, &eb, &mb);
  if (ea < eb) {
    int t = ea;
    u64 u = ma;
    ea = eb, ma = mb;
    eb = t, mb = u;
  }
  d = ea - eb;
  bh = mb;
  bl = 0;
  ShiftRightJam128(&bh, &bl, d);
  Add128(ma, 0, bh, bl, &hi, &lo);
  if (hi < ma) {
    // carried out of the 64th bit
    ShiftRightJam128(&hi, &lo, 1);
    hi |= kIntBit;
    ++ea;
  }
  return Round(env, sign, ea, hi, lo);
}

static struct X87 SubMags(struct X87Env *env, struct X87 a, struct X87 b,
                          bool sign) {
  bool s;
  int ea, eb, d, c;
  u64 ma, mb, hi, lo, bh, bl;
  X87Unpack(env, a, &s, &ea, &ma);
  X87Unpack(env, b, &s, &eb, &mb);
  if (ea < eb || (ea == eb && ma < mb)) {
    int t = ea;
    u64 u = ma;
    ea = eb, ma = mb;
    eb = t, mb = u;
    sign = !sign;
  }
  d = ea - eb;
  bh = mb;
  bl = 0;
  ShiftRightJam128(&bh, &bl, d);
  c = Compare128(ma, 0, bh, bl);
  if (!c)
    return Zero(env->rc == kX87RoundDown);
  Sub128(ma, 0, bh, bl, &hi, &lo);
  return Round(env, sign, ea, hi, lo);
}

static struct X87 AddImpl(struct X87Env *env, struct X87 a, struct X87 b,
                          bool negb) {
  int ca, cb;
  bool sa, sb;
  struct X87 res;
  if (X87Prelude2(env, a, b, &res))
    return res;
  if (X87Denormal(env, a, b))
    return kX87Indefinite;
  sa = X87Sign(a);
  sb = X87Sign(b) ^ negb;
  ca = X87Classify(a);
  cb = X87Classify(b);
  if (ca == kX87Infinity || cb == kX87Infinity) {
    if (ca == kX87Infinity && cb == kX87Infinity) {
      if (sa != sb)
        return X87Invalid(env);
      return Infinity(sa);
    }
    return ca == kX87Infinity ? Infinity(sa) : Infinity(sb);
  }
  if (ca == kX87Zero && cb == kX87Zero) {
    if (sa == sb)
      return Zero(sa);
    return Zero(env->rc == kX87RoundDown);
  }
  if (cb == kX87Zero) {
    bool s;
    int e;
    u64 m;
    X87Unpack(env, a, &s, &e, &m);
    return Round(env, sa, e, m, 0);
  }
  if (ca == kX87Zero) {
    bool s;
    int e;
    u64 m;
    X87Unpack(env, b, &s, &e, &m);
    return Round(env, sb, e, m, 0);
  }
  if (sa == sb) {
    return AddMags(env, a, b, sa);
  } else {
    return SubMags(env, a, b, sa);
  }
}

struct X87 X87Add(struct X87Env *env, struct X87 a, struct X87 b) {
  return AddImpl(env, a, b, false);
}

struct X87 X87Sub(struct X87Env *env, struct X87 a, struct X87 b) {
  return AddImpl(env, a, b, true);
}

struct X87 X87Mul(struct X87Env *env, struct X87 a, struct X87 b) {
  bool sign, s;
  int ca, cb, ea, eb, exp;
  u64 ma, mb, hi, lo;
  struct X87 res;
  if (X87Prelude2(env, a, b, &res))
    return res;
  sign = X87Sign(a) ^ X87Sign(b);
  ca = X87Classify(a);
  cb = X87Classify(b);
  if ((ca == kX87Infinity && cb == kX87Zero) ||
      (ca == kX87Zero && cb == kX87Infinity))
    return X87Invalid(env);
  if (X87Denormal(env, a, b))
    return kX87Indefinite;
  if (ca == kX87Infinity || cb == kX87Infinity)
    return Infinity(sign);
  if (ca == kX87Zero || cb == kX87Zero)
    return Zero(sign);
  X87Unpack(env, a, &s, &ea, &ma);
  X87Unpack(env, b, &s, &eb, &mb);
  Mul64(ma, mb, &hi, &lo);
  exp = ea + eb - kBias + 1;
  if (!(hi & kIntBit)) {
    ShiftLeft128(&hi, &lo, 1);
    --exp;
  }
  return Round(env, sign, exp, hi, lo);
}

struct X87 X87Div(struct X87Env *env, struct X87 a, struct X87 b) {
  bool sign, s;
  int ca, cb, ea, eb, exp;
  u64 ma, mb, q, q2, r, r2, ah, al;
  struct X87 res;
  if (X87Prelude2(env, a, b, &res))
    return res;
  sign = X87Sign(a) ^ X87Sign(b);
  ca = X87Classify(a);
  cb = X87Classify(b);
  if ((ca == kX87Infinity && cb == kX87Infinity) ||
      (ca == kX87Zero && cb == kX87Zero))
    return X87Invalid(env);
  if (cb == kX87Zero && ca != kX87Infinity) {
    env->flags |= kX87Ze;
    return Infinity(sign);
  }
  if (X87Denormal(env, a, b))
    return kX87Indefinite;
  if (ca == kX87Infinity)
    return Infinity(sign);
  if (cb == kX87Infinity || ca == kX87Zero)
    return Zero(sign);
  X87Unpack(env, a, &s, &ea, &ma);
  X87Unpack(env, b, &s, &eb, &mb);
  // we want a 64-bit quotient with its most significant bit set, so if
  // ma >= mb then compute (ma*2^63)/mb, otherwise compute (ma*2^64)/mb
  exp = ea - eb + kBias;
  ah = ma;
  al = 0;
  if (ma >= mb) {
    ShiftRightJam128(&ah, &al, 1);  // exact since al was zero
  } else {
    --exp;
  }
  q = Div128(ah, al, mb, &r);
  q2 = Div128(r, 0, mb, &r2);
  if (r2)
    q2 |= 1;
  return Round(env, sign, exp, q, q2);
}

// computes floor(sqrt(hi:lo)) and remainder
static u64 Isqrt128(u64 hi, u64 lo, u64 *remhi, u64 *remlo) {
  int i;
  u64 root = 0, rh = 0, rl = 0, th, tl;
  for (i = 0; i < 64; ++i) {
    // bring down two bits
    rh = (rh << 2) | (rl >> 62);
    rl = (rl << 2) | (hi >> 62);
    hi = (hi << 2) | (lo >> 62);
    lo <<= 2;
    // trial = 4*root + 1 as 128-bit
    th = root >> 62;
    tl = (root << 2) | 1;
    root <<= 1;
    if (Compare128(rh, rl, th, tl) >= 0) {
      Sub128(rh, rl, th, tl, &rh, &rl);
      root |= 1;
    }
  }
  *remhi = rh;
  *remlo = rl;
  return root;
}

struct X87 X87Sqrt(struct X87Env *env, struct X87 a) {
  bool s;
  int e, exp;
  u64 m, hi, lo, root, rh, rl, extra;
  struct X87 res;
  if (X87Prelude1(env, a, &res))
    return res;
  switch (X87Classify(a)) {
    case kX87Zero:
      return a;
    case kX87Infinity:
      if (X87Sign(a))
        return X87Invalid(env);
      return a;
    default:
      break;
  }
  if (X87Sign(a))
    return X87Invalid(env);
  if (X87Denormal(env, a, a))
    return kX87Indefinite;
  X87Unpack(env, a, &s, &e, &m);
  // value = m * 2^(E-63) where E is the unbiased exponent. we turn m into
  // a 128-bit radicand R in [2^126,2^128) whose scale has an even power.
  e -= kBias;
  if (e & 1) {
    hi = m;  // R = m * 2^64 and value = R * 2^(E-127)
    lo = 0;
    exp = kBias + 63 + (e - 127) / 2;
  } else {
    hi = m >> 1;  // R = m * 2^63 and value = R * 2^(E-126)
    lo = m << 63;
    exp = kBias + 63 + (e - 126) / 2;
  }
  root = Isqrt128(hi, lo, &rh, &rl);
  // the fraction beyond root is above one half iff R - root^2 > root,
  // and the true square root of a non-square can't be exactly halfway
  if (!rh && !rl) {
    extra = 0;
  } else if (Compare128(rh, rl, 0, root) > 0) {
    extra = 0xc000000000000000ull;
  } else {
    extra = 1;
  }
  return Round(env, false, exp, root, extra);
}

////////////////////////////////////////////////////////////////////////////////
// COMPARISON

int X87Compare(struct X87Env *env, struct X87 a, struct X87 b, bool quiet) {
  int ca, cb;
  bool sa, sb, lt;
  ca = X87Classify(a);
  cb = X87Classify(b);
  if (ca == kX87Unsupported || cb == kX87Unsupported) {
    env->flags |= kX87Ie;
    return kX87Unordered;
  }
  if (ca == kX87Nan || cb == kX87Nan) {
    if (!quiet || X87IsSignalingNan(a) || X87IsSignalingNan(b)) {
      env->flags |= kX87Ie;
    }
    return kX87Unordered;
  }
  if (ca == kX87Denormal || cb == kX87Denormal) {
    env->flags |= kX87De;
  }
  if (ca == kX87Zero && cb == kX87Zero)
    return kX87Equal;
  sa = X87Sign(a);
  sb = X87Sign(b);
  if (ca == kX87Zero)
    return sb ? kX87Greater : kX87Less;
  if (cb == kX87Zero)
    return sa ? kX87Less : kX87Greater;
  if (sa != sb)
    return sa ? kX87Less : kX87Greater;
  if (ca == kX87Infinity && cb == kX87Infinity)
    return kX87Equal;
  if (ca == kX87Infinity)
    return sa ? kX87Less : kX87Greater;
  if (cb == kX87Infinity)
    return sb ? kX87Greater : kX87Less;
  {
    bool s;
    int ea, eb;
    u64 ma, mb;
    X87Unpack(env, a, &s, &ea, &ma);
    X87Unpack(env, b, &s, &eb, &mb);
    if (ea == eb && ma == mb)
      return kX87Equal;
    lt = ea < eb || (ea == eb && ma < mb);
    if (sa)
      lt = !lt;
    return lt ? kX87Less : kX87Greater;
  }
}

////////////////////////////////////////////////////////////////////////////////
// CONVERSION

// converts ieee binary interchange format to extended precision
static struct X87 FromIeee(struct X87Env *env, u64 bits, int fracbits,
                           int expbits) {
  bool sign;
  int e, bias, emax;
  u64 frac;
  sign = (bits >> (fracbits + expbits)) & 1;
  e = (bits >> fracbits) & ((1 << expbits) - 1);
  frac = bits & ((1ull << fracbits) - 1);
  bias = (1 << (expbits - 1)) - 1;
  emax = (1 << expbits) - 1;
  if (e == emax) {
    // infinity or nan, where loading a signaling nan raises invalid
    // but stays signaling, since the nan propagation rules care about
    // that, and fld needs to call X87Quiet() on the result
    frac <<= 63 - fracbits;
    if (frac && !(frac & kQuietBit))
      env->flags |= kX87Ie;
    return X87Make(sign, kMaxExp, kIntBit | frac);
  }
  if (!e) {
    int n;
    if (!frac)
      return Zero(sign);
    env->flags |= kX87De;
    n = clz(frac);
    frac <<= n;
    e = 1 - (n - (63 - fracbits));
    return X87Make(sign, e - bias + kBias, frac);
  }
  return X87Make(sign, e - bias + kBias, kIntBit | frac << (63 - fracbits));
}

struct X87 X87FromF32(struct X87Env *env, u32 f) {
  return FromIeee(env, f, 23, 8);
}

struct X87 X87FromF64(struct X87Env *env, u64 f) {
  return FromIeee(env, f, 52, 11);
}

struct X87 X87FromInt(i64 x) {
  bool sign;
  u64 m;
  int n;
  if (!x)
    return Zero(false);
  sign = x < 0;
  m = sign ? -(u64)x : (u64)x;
  n = clz(m);
  return X87Make(sign, kBias + 63 - n, m << n);
}

// converts extended precision to ieee binary interchange format
//
// if overflow or underflow happen while unmasked then the hardware won't
// store anything, so the caller needs to check env->flags against masks
static u64 ToIeee(struct X87Env *env, struct X87 x, int fracbits, int expbits) {
  bool sign, s, inexact, up, tiny;
  int e, t, prec, bias, emax;
  u64 m, extra, signbit, fracmask;
  prec = fracbits + 1;
  bias = (1 << (expbits - 1)) - 1;
  emax = (1 << expbits) - 1;
  fracmask = (1ull << fracbits) - 1;
  sign = X87Sign(x);
  signbit = (u64)sign << (fracbits + expbits);
  switch (X87Classify(x)) {
    case kX87Unsupported:
      env->flags |= kX87Ie;
      return signbit | (1ull << (fracbits + expbits)) |
             ((u64)emax << fracbits) | (1ull << (fracbits - 1));
    case kX87Nan:
      if (!(x.m & kQuietBit))
        env->flags |= kX87Ie;
      return signbit | ((u64)emax << fracbits) | (1ull << (fracbits - 1)) |
             ((x.m << 1) >> (64 - fracbits));
    case kX87Infinity:
      return signbit | ((u64)emax << fracbits);
    case kX87Zero:
      return signbit;
    default:
      break;
  }
  X87Unpack(env, x, &s, &e, &m);
  t = e - kBias + bias;  // biased exponent in destination format
  extra = 0;
  tiny = false;
  if (t <= 0) {
    tiny = true;
    if (kTininessAfterRounding && !t) {
      u64 m2 = m;
      bool ix, u2;
      if (RoundSig(env, sign, &m2, 0, prec, &ix, &u2))
        tiny = false;
    }
    if (!(env->masks & kX87Ue)) {
      env->flags |= kX87Ue;
      return 0;
    }
    // m's msb will now weigh the same as the implicit bit of exponent 1
    ShiftRightJam128(&m, &extra, 1 - t);
    t = 0;
  }
  if (RoundSig(env, sign, &m, extra, prec, &inexact, &up)) {
    ++t;  // carried out, and m is now kIntBit
  } else if (!t && (m & kIntBit)) {
    t = 1;  // denormal rounded up into smallest normal
  }
  if (t >= emax) {
    env->flags |= kX87Oe;
    if (!(env->masks & kX87Oe))
      return 0;
    env->flags |= kX87Pe;
    if (env->rc == kX87RoundNearest || (env->rc == kX87RoundUp && !sign) ||
        (env->rc == kX87RoundDown && sign)) {
      env->flags |= kX87C1;
      return signbit | ((u64)emax << fracbits);
    } else {
      return signbit | ((u64)(emax - 1) << fracbits) | fracmask;
    }
  }
  if (inexact) {
    env->flags |= kX87Pe;
    if (tiny)
      env->flags |= kX87Ue;
  }
  if (up)
    env->flags |= kX87C1;
  return signbit | ((u64)t << fracbits) |
         (((m << 1) >> (64 - fracbits)) & fracmask);
}

u32 X87ToF32(struct X87Env *env, struct X87 x) {
  return ToIeee(env, x, 23, 8);
}

u64 X87ToF64(struct X87Env *env, struct X87 x) {
  return ToIeee(env, x, 52, 11);
}

/**
 * Converts to integer.
 *
 * @param bits is 16, 32, or 64
 * @param truncate is true for fisttp, otherwise rounding control is used
 */
i64 X87ToInt(struct X87Env *env, struct X87 x, int bits, bool truncate) {
  bool sign, s, inexact, up;
  int e, sh, c;
  u64 m, extra, mag, limit;
  i64 indefinite = (i64)((u64)-1 << (bits - 1));
  c = X87Classify(x);
  if (c == kX87Unsupported || c == kX87Nan || c == kX87Infinity) {
    env->flags |= kX87Ie;
    return indefinite;
  }
  if (c == kX87Zero)
    return 0;
  sign = X87Sign(x);
  X87Unpack(env, x, &s, &e, &m);
  sh = e - kBias;  // value = m * 2^(sh-63)
  if (sh >= 64) {
    env->flags |= kX87Ie;
    return indefinite;
  }
  extra = 0;
  if (sh < 63) {
    mag = m;
    ShiftRightJam128(&mag, &extra, 63 - sh);
  } else {
    mag = m;
  }
  {
    struct X87Env e2 = *env;
    if (truncate)
      e2.rc = kX87RoundZero;
    up = RoundsUp(&e2, sign, mag, extra, 64, &inexact);
  }
  if (up) {
    ++mag;
    if (!mag) {
      env->flags |= kX87Ie;
      return indefinite;
    }
  }
  limit = (u64)1 << (bits - 1);
  if (sign ? mag > limit : mag >= limit) {
    env->flags |= kX87Ie;
    return indefinite;
  }
  if (inexact)
    env->flags |= kX87Pe;
  if (up)
    env->flags |= kX87C1;
  return sign ? -(i64)mag : (i64)mag;
}

struct X87 X87FromBcd(const u8 b[10]) {
  int i;
  u64 x = 0;
  struct X87 r;
  for (i = 8; i >= 0; --i) {
    x = x * 10 + (b[i] >> 4);
    x = x * 10 + (b[i] & 15);
  }
  r = X87FromInt(x);
  if (b[9] & 0x80)
    r = X87Chs(r);
  return r;
}

bool X87ToBcd(struct X87Env *env, struct X87 x, u8 b[10]) {
  int i;
  bool sign;
  i64 v;
  u64 mag;
  struct X87Env e2;
  memset(b, 0, 10);
  sign = X87Sign(x);
  e2 = *env;
  e2.flags = 0;
  v = X87ToInt(&e2, x, 64, false);
  mag = sign ? -(u64)v : (u64)v;
  if ((e2.flags & kX87Ie) || mag > 999999999999999999ull) {
    env->flags |= kX87Ie;
    b[7] = 0xc0;
    b[8] = 0xff;
    b[9] = 0xff;
    return false;
  }
  env->flags |= e2.flags;
  for (i = 0; i < 9; ++i) {
    b[i] = mag % 10;
    mag /= 10;
    b[i] |= (mag % 10) << 4;
    mag /= 10;
  }
  if (sign)
    b[9] = 0x80;
  return true;
}

// converts to host double for display purposes only
double X87ToDouble(struct X87 x) {
  union {
    u64 i;
    double f;
  } u;
  struct X87Env env;
  X87InitEnv(&env, 0x037f);
  u.i = X87ToF64(&env, x);
  return u.f;
}

////////////////////////////////////////////////////////////////////////////////
// MISCELLANEOUS OPERATIONS

struct X87 X87Rndint(struct X87Env *env, struct X87 x) {
  bool sign, s, inexact, up;
  int e, sh;
  u64 m, mag, extra;
  struct X87 res;
  if (X87Prelude1(env, x, &res))
    return res;
  if (X87Denormal(env, x, x))
    return kX87Indefinite;
  switch (X87Classify(x)) {
    case kX87Zero:
    case kX87Infinity:
      return x;
    default:
      break;
  }
  sign = X87Sign(x);
  X87Unpack(env, x, &s, &e, &m);
  sh = e - kBias;
  if (sh >= 63)
    return x;  // already an integer
  mag = m;
  extra = 0;
  ShiftRightJam128(&mag, &extra, 63 - sh);
  up = RoundsUp(env, sign, mag, extra, 64, &inexact);
  if (up)
    ++mag;
  if (inexact)
    env->flags |= kX87Pe;
  if (up)
    env->flags |= kX87C1;
  if (!mag)
    return Zero(sign);
  return X87RoundPack(env, sign, kBias + 63, mag, 0, 64);
}

struct X87 X87Scale(struct X87Env *env, struct X87 a, struct X87 b) {
  bool s;
  int ca, cb, e, eb, n;
  u64 m, mb;
  struct X87 res;
  if (X87Prelude2(env, a, b, &res))
    return res;
  ca = X87Classify(a);
  cb = X87Classify(b);
  if (cb == kX87Infinity) {
    if (!X87Sign(b)) {
      if (ca == kX87Zero)
        return X87Invalid(env);
      return Infinity(X87Sign(a));
    } else {
      if (ca == kX87Infinity)
        return X87Invalid(env);
      return Zero(X87Sign(a));
    }
  }
  if (X87Denormal(env, a, b))
    return kX87Indefinite;
  if (ca == kX87Infinity || ca == kX87Zero)
    return a;
  // n = trunc(b), clamped to a range that saturates any result
  n = 0;
  if (cb != kX87Zero) {
    X87Unpack(env, b, &s, &eb, &mb);
    eb -= kBias;
    if (eb >= 16) {
      n = 1 << 16;
    } else if (eb >= 0) {
      n = mb >> (63 - eb);
    }
    if (s)
      n = -n;
  }
  X87Unpack(env, a, &s, &e, &m);
  return X87RoundPack(env, s, e + n, m, 0, 64);
}

void X87Xtract(struct X87Env *env, struct X87 x, struct X87 *exponent,
               struct X87 *significand) {
  bool s;
  int e;
  u64 m;
  struct X87 res;
  if (X87Prelude1(env, x, &res)) {
    *exponent = *significand = res;
    return;
  }
  switch (X87Classify(x)) {
    case kX87Zero:
      env->flags |= kX87Ze;
      *exponent = Infinity(true);
      *significand = x;
      return;
    case kX87Infinity:
      *exponent = Infinity(false);
      *significand = x;
      return;
    default:
      break;
  }
  if (X87Denormal(env, x, x)) {
    *exponent = *significand = kX87Indefinite;
    return;
  }
  X87Unpack(env, x, &s, &e, &m);
  *exponent = X87FromInt(e - kBias);
  *significand = X87Make(s, kBias, m);
}

/**
 * Computes partial remainder.
 *
 * @param round is true for fprem1 (ieee remainder) or false for fprem
 * @param sw receives c0, c1, c2, and c3 condition codes
 */
struct X87 X87Prem(struct X87Env *env, struct X87 a, struct X87 b, bool round,
                   u16 *sw) {
  bool sa, s;
  int ca, cb, ea, eb, d, i;
  u64 ma, mb, r, q, carry;
  struct X87 res;
  *sw = 0;
  if (X87Prelude2(env, a, b, &res))
    return res;
  ca = X87Classify(a);
  cb = X87Classify(b);
  if (ca == kX87Infinity || cb == kX87Zero)
    return X87Invalid(env);
  if (X87Denormal(env, a, b))
    return kX87Indefinite;
  if (ca == kX87Zero)
    return a;
  sa = X87Sign(a);
  X87Unpack(env, a, &s, &ea, &ma);
  if (cb == kX87Infinity) {
    return X87RoundPack(env, sa, ea, ma, 0, 64);
  }
  X87Unpack(env, b, &s, &eb, &mb);
  d = ea - eb;
  if (d < 0) {
    if (round && d == -1 && ma > mb) {
      // |a| is more than half of |b| so the quotient rounds to one and
      // the remainder is |b|-|a| with the opposite sign of a. measured
      // in units of a's exponent, that's 2mb-ma, which is less than mb
      *sw = kX87C1;
      return X87RoundPack(env, !sa, ea, mb - (ma - mb), 0, 64);
    }
    return X87RoundPack(env, sa, ea, ma, 0, 64);
  }
  if (d >= 64) {
    // only perform partial reduction when exponents are too far apart
    // which is reported by setting c2, which tells software to repeat
    d = 32 + d % 32;
    eb = ea - d;
    round = false;
    *sw = kX87C2;
  }
  // long division producing d+1 quotient bits, where the remainder r
  // ends up in units of b's exponent, so the result is always exact
  r = ma;
  q = 0;
  carry = 0;
  for (i = 0; i <= d; ++i) {
    q <<= 1;
    if (carry || r >= mb) {
      r -= mb;
      q |= 1;
    }
    if (i < d) {
      carry = r >> 63;
      r <<= 1;
    }
  }
  if (round && (r > mb - r || (r == mb - r && (q & 1)))) {
    r = mb - r;
    sa = !sa;
    ++q;
  }
  if (!*sw) {
    if (q & 1)
      *sw |= kX87C1;
    if (q & 2)
      *sw |= kX87C3;
    if (q & 4)
      *sw |= kX87C0;
  }
  if (!r)
    return Zero(X87Sign(a));
  return X87RoundPack(env, sa, eb, r, 0, 64);
}
