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
#include <stdbool.h>
#include <string.h>
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/rde.h"
#include "blink/sse.h"

// SSE4.2 packed string comparison instructions
//
// pcmpestri, pcmpestrm, pcmpistri, and pcmpistrm compare the elements
// of xmm1 (a) with the elements of xmm2/m128 (b), which may be 8 bytes
// or 16 words, signed or unsigned. Explicit length variants take their
// lengths from eax and edx (rax and rdx with rex.w) whereas implicit
// length variants end each string at its first null element. The imm8
// operand selects:
//
//   - bits 0-1: element format (ub, uw, sb, sw)
//   - bits 2-3: aggregation (equal any, ranges, equal each, ordered)
//   - bits 4-5: polarity (positive, negative, masked +, masked -)
//   - bit 6: most significant index (i) or byte/word mask (m)

static int GetElement(const u8 *p, int i, int imm) {
  switch (imm & 3) {
    case 0:
      return p[i];
    case 1:
      return Get16(p + i * 2);
    case 2:
      return (i8)p[i];
    default:
      return (i16)Get16(p + i * 2);
  }
}

static int GetImplicitLength(const u8 *p, int n, int imm) {
  int i;
  for (i = 0; i < n; ++i) {
    if (!GetElement(p, i, imm)) {
      break;
    }
  }
  return i;
}

static int GetExplicitLength(u64 rde, u8 *r, int n) {
  u64 x;
  if (Rexw(rde)) {
    x = Get64(r);
    if ((i64)x < 0)
      x = -x;
  } else {
    x = Get32(r);
    if ((i32)x < 0)
      x = -(u32)x;
    x = (u32)x;
  }
  return x < (u64)n ? (int)x : n;
}

static u32 CompareStrings(const u8 *a, int la, const u8 *b, int lb, int n,
                          int imm) {
  u32 res;
  int i, j, k;
  bool ok, any;
  res = 0;
  switch ((imm >> 2) & 3) {
    case 0:  // equal any
      for (j = 0; j < lb; ++j) {
        for (i = 0; i < la; ++i) {
          if (GetElement(a, i, imm) == GetElement(b, j, imm)) {
            res |= 1u << j;
            break;
          }
        }
      }
      break;
    case 1:  // ranges
      for (j = 0; j < lb; ++j) {
        for (any = false, i = 0; i + 1 < la && !any; i += 2) {
          any = GetElement(a, i, imm) <= GetElement(b, j, imm) &&
                GetElement(b, j, imm) <= GetElement(a, i + 1, imm);
        }
        res |= (u32)any << j;
      }
      break;
    case 2:  // equal each
      for (i = 0; i < n; ++i) {
        if (i < la && i < lb) {
          ok = GetElement(a, i, imm) == GetElement(b, i, imm);
        } else {
          ok = i >= la && i >= lb;
        }
        res |= (u32)ok << i;
      }
      break;
    default:  // equal ordered
      for (j = 0; j < n; ++j) {
        for (ok = true, k = 0; k < n - j && k < la && ok; ++k) {
          ok = j + k < lb && GetElement(a, k, imm) == GetElement(b, j + k, imm);
        }
        res |= (u32)ok << j;
      }
      break;
  }
  switch ((imm >> 4) & 3) {
    case 1:
      res = ~res;
      break;
    case 3:
      res ^= (1u << lb) - 1;
      break;
    default:
      break;
  }
  return res & ((1u << n) - 1);
}

static void OpPcmpstr(P, bool haslen, bool index) {
  int i, n, la, lb, imm;
  u32 res;
  u8 a[16], b[16];
  if (!Osz(rde)) {
    OpUdImpl(m);
  }
  imm = uimm0;
  n = imm & 1 ? 8 : 16;
  memcpy(a, XmmRexrReg(m, rde), 16);
  memcpy(b, GetModrmRegisterXmmPointerRead16(A), 16);
  if (haslen) {
    la = GetExplicitLength(rde, m->ax, n);
    lb = GetExplicitLength(rde, m->dx, n);
  } else {
    la = GetImplicitLength(a, n, imm);
    lb = GetImplicitLength(b, n, imm);
  }
  res = CompareStrings(a, la, b, lb, n, imm);
  if (index) {
    if (!res) {
      i = n;
    } else if (imm & 64) {
      i = 31 - __builtin_clz(res);
    } else {
      i = __builtin_ctz(res);
    }
    Put64(m->cx, i);
  } else if (imm & 64) {
    for (i = 0; i < n; ++i) {
      if (n == 16) {
        m->xmm[0][i] = res & (1u << i) ? 0xff : 0;
      } else {
        Put16(m->xmm[0] + i * 2, res & (1u << i) ? 0xffff : 0);
      }
    }
  } else {
    memset(m->xmm[0], 0, 16);
    Put16(m->xmm[0], res);
  }
  m->flags = SetFlag(m->flags, FLAGS_CF, res != 0);
  m->flags = SetFlag(m->flags, FLAGS_ZF, lb < n);
  m->flags = SetFlag(m->flags, FLAGS_SF, la < n);
  m->flags = SetFlag(m->flags, FLAGS_OF, res & 1);
  m->flags = SetFlag(m->flags, FLAGS_AF, false);
  m->flags = SetFlag(m->flags, FLAGS_PF, false);
}

void OpSsePcmpestrm(P) {
  OpPcmpstr(A, true, false);
}

void OpSsePcmpestri(P) {
  OpPcmpstr(A, true, true);
}

void OpSsePcmpistrm(P) {
  OpPcmpstr(A, false, false);
}

void OpSsePcmpistri(P) {
  OpPcmpstr(A, false, true);
}
