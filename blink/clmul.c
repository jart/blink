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
#include "blink/bitscan.h"
#include "blink/endian.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/rde.h"

struct clmul {
  u64 x, y;
};

static struct clmul clmul(u64 a, u64 b) {
  u64 t, x = 0, y = 0;
  if (a && b) {
    if (bsr(a) < bsr(b))
      t = a, a = b, b = t;
    for (t = 0; b; a <<= 1, b >>= 1) {
      if (b & 1)
        x ^= a, y ^= t;
      t = t << 1 | a >> 63;
    }
  }
  return (struct clmul){x, y};
}

void OpSsePclmulqdq(P) {
  struct clmul res;
  if (Osz(rde)) {
    res = clmul(
        Get64(XmmRexrReg(m, rde) + ((uimm0 & 0x01) << 3)),
        Read64(GetModrmRegisterXmmPointerRead16(A) + ((uimm0 & 0x10) >> 1)));
    Put64(XmmRexrReg(m, rde) + 0, res.x);
    Put64(XmmRexrReg(m, rde) + 8, res.y);
  } else {
    OpUdImpl(m);
  }
}
