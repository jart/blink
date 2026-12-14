/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2023 Justin Alexander Roberts Tunney                               │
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
#include "blink/alu.h"
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/rde.h"
#include "blink/swap.h"
#include "blink/types.h"

static u32 kCastagnoli[256];

static void InitializeCrc32(u32 table[256], u32 polynomial) {
  u32 d, i, r;
  for (d = 0; d < 256; ++d) {
    r = d;
    for (i = 0; i < 8; ++i) {
      r = r >> 1 ^ (r & 1 ? polynomial : 0);
    }
    table[d] = r;
  }
}

static u32 ReverseBits32(u32 x) {
  x = SWAP32(x);
  x = (x & 0xaaaaaaaa) >> 1 | (x & 0x55555555) << 1;
  x = (x & 0xcccccccc) >> 2 | (x & 0x33333333) << 2;
  x = (x & 0xf0f0f0f0) >> 4 | (x & 0x0f0f0f0f) << 4;
  return x;
}

static u32 Castagnoli(u32 h, u64 w, long n) {
  long i;
  static int once;
  if (!once) {
    InitializeCrc32(kCastagnoli, ReverseBits32(0x1edc6f41));
    once = 1;
  }
  for (i = 0; i < n; ++i) {
    h = h >> 8 ^ kCastagnoli[(h & 255) ^ (w & 255)];
    w >>= 8;
  }
  return h;
}

static void OpCrc32(P) {
  Put64(RegRexrReg(m, rde),
        Castagnoli(Get32(RegRexrReg(m, rde)),
                   ReadRegisterOrMemoryBW(rde, GetModrmReadBW(A)),
                   1 << RegLog2(rde)));
}

// note: 0F38F0 has an even opcode, so the decoder thinks it's a byte op
// and RegLog2() says zero; the `w` jitter modifier uses WordLog2 instead
static void OpMovbeGvqpM(P) {
  WriteRegister(rde, RegRexrReg(m, rde),
                kBswap[WordLog2(rde)](ReadMemory(
                    rde, GetModrmRegisterWordPointerReadOszRexw(A))));
  if (IsMakingPath(m)) {
    Jitter(A,
           "wB"     // res0 = GetRegOrMem[force16/32/64bit](RexbRm)
           "t"      // arg0 = res0
           "m"      // call micro-op (Bswap16/32/64)
           "r0wC",  // PutReg[force16/32/64bit](RexrReg, res0)
           kBswap[WordLog2(rde)]);
  }
}

static void OpMovbeMGvqp(P) {
  WriteMemory(rde, GetModrmRegisterWordPointerWriteOszRexw(A),
              kBswap[WordLog2(rde)](ReadRegister(rde, RegRexrReg(m, rde))));
  if (IsMakingPath(m)) {
    Jitter(A,
           "A"     // res0 = GetReg(RexrReg)
           "t"     // arg0 = res0
           "m"     // call micro-op (Bswap16/32/64)
           "r0D",  // PutRegOrMem(RexbRm, res0)
           kBswap[WordLog2(rde)]);
  }
}

void Op2f01(P) {
  if (!Rep(rde)) {
    if (IsModrmRegister(rde)) {
      OpUdImpl(m);  // movbe only accepts memory operands
    } else if (!(Opcode(rde) & 1)) {
      OpMovbeGvqpM(A);
    } else {
      OpMovbeMGvqp(A);
    }
  } else if (Rep(rde) == 2 && (!Osz(rde) || (Opcode(rde) & 1))) {
    OpCrc32(A);  // crc32w uses the 66 prefix
  } else {
    OpUdImpl(m);
  }
}
