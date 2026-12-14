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
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/rde.h"
#ifndef DISABLE_AVX

// BMI1
// ANDN logical and not
// BEXTR bit field extract
// BLSI extract lowest set isolated bit
// BLSMSK get mask up to lowest set bit
// BLSR reset lowest set bit
// TZCNT count trailing zeros (see OpBsf in machine.c)
//
// All of these are VEX.LZ encoded with no mandatory prefix, and they
// operate on 32-bit or 64-bit general registers (selected by VEX.W).
// AF and PF are undefined after these instructions, and Blink leaves
// them alone.

static void CheckBmi1(P) {
#ifndef TINY
  if (!IsVex(rde) || Ymm(rde) || Osz(rde) || Rep(rde)) {
    OpUdImpl(m);
  }
#endif
}

static u64 ReadBmiSrc(P) {
  if (Rexw(rde)) {
    return Load64(GetModrmRegisterWordPointerRead8(A));
  } else {
    return Load32(GetModrmRegisterWordPointerRead4(A));
  }
}

static bool IsNegative(u64 rde, u64 x) {
  return Rexw(rde) ? (i64)x < 0 : (i32)x < 0;
}

static void SetBmiFlags(struct Machine *m, bool zf, bool sf, bool cf) {
  m->flags = SetFlag(m->flags, FLAGS_ZF, zf);
  m->flags = SetFlag(m->flags, FLAGS_SF, sf);
  m->flags = SetFlag(m->flags, FLAGS_CF, cf);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
}

// VEX.LZ.0F38 F2 /r: ANDN r, vvvv, r/m
void OpAndn(P) {
  u64 z;
  CheckBmi1(A);
  z = ~Get64(RegVreg(m, rde)) & ReadBmiSrc(A);
  if (!Rexw(rde))
    z = (u32)z;
  Put64(RegRexrReg(m, rde), z);
  SetBmiFlags(m, !z, IsNegative(rde, z), false);
}

// VEX.LZ.0F38 F3 /1 BLSR vvvv, r/m
// VEX.LZ.0F38 F3 /2 BLSMSK vvvv, r/m
// VEX.LZ.0F38 F3 /3 BLSI vvvv, r/m
void OpBls(P) {
  u64 x, z;
  bool zf, cf;
  CheckBmi1(A);
  x = ReadBmiSrc(A);
  switch (ModrmReg(rde)) {
    case 1:  // blsr
      z = x & (x - 1);
      cf = !x;
      break;
    case 2:  // blsmsk
      z = x ^ (x - 1);
      cf = !x;
      break;
    case 3:  // blsi
      z = x & -x;
      cf = !!x;
      break;
    default:
      OpUdImpl(m);
  }
  if (!Rexw(rde))
    z = (u32)z;
  zf = !z;  // always false for blsmsk
  Put64(RegVreg(m, rde), z);
  SetBmiFlags(m, zf, IsNegative(rde, z), cf);
}

// VEX.LZ.0F38 F7 /r: BEXTR r, r/m, vvvv
void OpBextr(P) {
  u64 x, ctl;
  unsigned bits, start, len;
  CheckBmi1(A);
  bits = Rexw(rde) ? 64 : 32;
  x = ReadBmiSrc(A);
  ctl = Get64(RegVreg(m, rde));
  start = ctl & 255;
  len = (ctl >> 8) & 255;
  if (start >= bits) {
    x = 0;
  } else {
    x >>= start;
    if (len < 64) {
      x &= ((u64)1 << len) - 1;
    }
  }
  Put64(RegRexrReg(m, rde), x);
  m->flags = SetFlag(m->flags, FLAGS_ZF, !x);
  m->flags = SetFlag(m->flags, FLAGS_CF, false);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
}

#endif /* DISABLE_AVX */
