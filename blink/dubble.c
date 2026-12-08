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
#include "blink/dubble.h"
#include "blink/bitscan.h"

// computes 128-bit product using 32-bit limbs
struct Dubble DubbleMulPortable(u64 a, u64 b) {
  struct Dubble r;
  u64 a0 = (u32)a, a1 = a >> 32;
  u64 b0 = (u32)b, b1 = b >> 32;
  u64 p00 = a0 * b0;
  u64 p01 = a0 * b1;
  u64 p10 = a1 * b0;
  u64 p11 = a1 * b1;
  u64 mid = (p00 >> 32) + (u32)p01 + (u32)p10;
  r.lo = mid << 32 | (u32)p00;
  r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
  return r;
}

// computes signed product from the unsigned one. reinterpreting a
// negative two's complement number as unsigned adds 2^64 to it, which
// adds the other operand times 2^64 to the product, so subtract those
// from the high word. this needs no negation or branches
struct Dubble DubbleImulPortable(i64 a, i64 b) {
  struct Dubble r = DubbleMulPortable(a, b);
  r.hi -= (a < 0 ? (u64)b : 0) + (b < 0 ? (u64)a : 0);
  return r;
}

// divides 128-bit number by 64-bit number, where hi < d
//
// this is knuth's algorithm d specialized for 32-bit digits, as given
// by hacker's delight divlu(). the divisor is normalized so its top bit
// is set, which makes each estimated quotient digit at most two too big
// so two hardware divisions plus a few corrections replace 128 rounds
// of shift and subtract
struct Quorem DubbleUdivPortable(u64 hi, u64 lo, u64 d) {
  int s;
  struct Quorem r;
  const u64 b = 0x100000000;
  u64 un1, un0, vn1, vn0, q1, q0, un32, un21, un10, rhat;
  s = clz(d);
  d <<= s;
  vn1 = d >> 32;
  vn0 = (u32)d;
  un32 = s ? hi << s | lo >> (64 - s) : hi;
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
  r.quo = q1 * b + q0;
  r.rem = (un21 * b + un0 - q0 * d) >> s;
  return r;
}
