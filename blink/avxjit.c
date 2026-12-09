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
#include <math.h>
#include <stddef.h>
#include <string.h>
#include "blink/avx.h"
#include "blink/builtin.h"
#include "blink/endian.h"
#include "blink/jit.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/pun.h"
#include "blink/rde.h"
#include "blink/x86.h"
#ifndef DISABLE_AVX

// AVX Micro-Operations
//
// These kernels implement the hottest AVX instructions, e.g. the ones
// compilers use for floating point math. They're called as follows:
//
//     kernel(u8 *p, u8 *vv, u8 *d, u64 hi)
//
// Where `p` is the ModRM.r/m operand, which is either a pointer into the
// xmm register file or a pointer to guest memory, `vv` points to the
// VEX.vvvv register, and `d` points to the ModRM.reg register (usually
// the destination). The jit computes these pointers using micro-ops
// that each compile to a single instruction, so kernels don't need to
// decode register indexes at runtime. Since the upper half of 256-bit
// registers is stored separately, it's found at `kYmmHi` bytes after a
// register pointer. For `p` it's at `hi` bytes, which is kYmmHi if r/m
// is a register, or 16 if it's memory.
//
// These functions read exactly as many bytes of memory as the actual
// instruction would, since the jit doesn't check guest memory bounds.

enum {
  kYmmHi = offsetof(struct Machine, ymmh) - offsetof(struct Machine, xmm),
};

// holds the value of an x86 vector register, as little endian 64-bit
// lanes. kernels pass these around by value rather than using byte
// arrays, since that lets the compiler keep them in host registers.
// that's important because micro-ops which get copied into jit paths
// mustn't use the stack.
struct Vec {
  u64 q[4];
};

// loads n bytes of vector, where n is 4, 8, 16, or 32, and the upper
// 128-bit half is at `hi` (it's stored separately for registers)
MICRO_OP_SAFE struct Vec LoadVec(const u8 *lo, const u8 *hi, int n) {
  struct Vec v = {{0}};
  if (n == 4) {
    v.q[0] = Read32(lo);
  } else {
    v.q[0] = Read64(lo);
  }
  if (n >= 16) {
    v.q[1] = Read64(lo + 8);
  }
  if (n == 32) {
    v.q[2] = Read64(hi);
    v.q[3] = Read64(hi + 8);
  }
  return v;
}

// stores n bytes of vector, where n is 4, 8, 16, or 32
MICRO_OP_SAFE void StoreVec(u8 *lo, u8 *hi, struct Vec v, int n) {
  if (n == 4) {
    Write32(lo, v.q[0]);
  } else {
    Write64(lo, v.q[0]);
  }
  if (n >= 16) {
    Write64(lo + 8, v.q[1]);
  }
  if (n == 32) {
    Write64(hi, v.q[2]);
    Write64(hi + 8, v.q[3]);
  }
}

// loads n bytes of vector register r, where n is 4, 8, 16, or 32
MICRO_OP_SAFE struct Vec LoadXmm(const u8 *r, int n) {
  return LoadVec(r, r + kYmmHi, n);
}

// loads n bytes of ModRM.r/m operand, where n is 4, 8, 16, or 32
MICRO_OP_SAFE struct Vec LoadRm(const u8 *p, u64 hi, int n) {
  return LoadVec(p, p + hi, n);
}

// stores vector register r, zeroing its upper half unless n is 32
MICRO_OP_SAFE void StoreXmm(u8 *r, struct Vec v, int n) {
  if (n < 32) {
    v.q[2] = 0;
    v.q[3] = 0;
  }
  StoreVec(r, r + kYmmHi, v, 32);
}

MICRO_OP_SAFE u32 GetLane32(struct Vec v, int i) {
  return v.q[i >> 1] >> ((i & 1) * 32);
}

MICRO_OP_SAFE struct Vec PutLane32(struct Vec v, int i, u32 x) {
  int s = (i & 1) * 32;
  v.q[i >> 1] = (v.q[i >> 1] & ~((u64)0xffffffff << s)) | (u64)x << s;
  return v;
}

MICRO_OP_SAFE float GetVecF(struct Vec v, int i) {
  union FloatPun u;
  u.i = GetLane32(v, i);
  return u.f;
}

MICRO_OP_SAFE struct Vec PutVecF(struct Vec v, int i, float f) {
  union FloatPun u;
  u.f = f;
  return PutLane32(v, i, u.i);
}

MICRO_OP_SAFE double GetVecD(struct Vec v, int i) {
  union DoublePun u;
  u.i = v.q[i];
  return u.f;
}

MICRO_OP_SAFE struct Vec PutVecD(struct Vec v, int i, double f) {
  union DoublePun u;
  u.f = f;
  v.q[i] = u.i;
  return v;
}

////////////////////////////////////////////////////////////////////////////////
// MOVES

// vmovaps, vmovups, vmovdqa, etc. load (vex.128)
MICRO_OP void VexLoad128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreXmm(d, LoadRm(p, 0, 16), 16);
}

// vmovaps, vmovups, vmovdqa, etc. load (vex.256)
MICRO_OP void VexLoad256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreXmm(d, LoadRm(p, hi, 32), 32);
}

// vmovaps, vmovups, vmovdqa, etc. store to memory (vex.128)
MICRO_OP void VexStore128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreVec(p, 0, LoadXmm(d, 16), 16);
}

// vmovaps, vmovups, vmovdqa, etc. store to memory (vex.256)
MICRO_OP void VexStore256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreVec(p, p + 16, LoadXmm(d, 32), 32);
}

// vmovss load from memory
MICRO_OP void VexMovssLoad(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreXmm(d, LoadRm(p, 0, 4), 16);
}

// vmovsd load from memory
MICRO_OP void VexMovsdLoad(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreXmm(d, LoadRm(p, 0, 8), 16);
}

// vmovss store to memory
MICRO_OP void VexMovssStore(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreVec(p, 0, LoadXmm(d, 4), 4);
}

// vmovsd store to memory
MICRO_OP void VexMovsdStore(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreVec(p, 0, LoadXmm(d, 8), 8);
}

// vmovss xmm1, xmm2, xmm3 (register form)
MICRO_OP void VexMovssReg(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadXmm(vv, 16);
  StoreXmm(d, PutLane32(v, 0, Read32(p)), 16);
}

// vmovsd xmm1, xmm2, xmm3 (register form)
MICRO_OP void VexMovsdReg(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadXmm(vv, 16);
  v.q[0] = Read64(p);
  StoreXmm(d, v, 16);
}

// vzeroupper
MICRO_OP void VexZeroupper(struct Machine *m) {
  memset(m->ymmh, 0, sizeof(m->ymmh));
}

// vzeroall
MICRO_OP void VexZeroall(struct Machine *m) {
  memset(m->xmm, 0, sizeof(m->xmm));
  memset(m->ymmh, 0, sizeof(m->ymmh));
}

// vbroadcastss (vex.128)
MICRO_OP void VexBroadcastss128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  u64 x = Read32(p);
  struct Vec v = {{x | x << 32, x | x << 32}};
  StoreXmm(d, v, 16);
}

// vbroadcastss (vex.256)
MICRO_OP void VexBroadcastss256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  u64 x = Read32(p);
  struct Vec v = {{x | x << 32, x | x << 32, x | x << 32, x | x << 32}};
  StoreXmm(d, v, 32);
}

// vbroadcastsd
MICRO_OP void VexBroadcastsd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  u64 x = Read64(p);
  struct Vec v = {{x, x, x, x}};
  StoreXmm(d, v, 32);
}

// vbroadcastf128
MICRO_OP void VexBroadcastf128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadRm(p, 0, 16);
  v.q[2] = v.q[0];
  v.q[3] = v.q[1];
  StoreXmm(d, v, 32);
}

// vinsertf128 $0
MICRO_OP void VexInsertf128Lo(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadXmm(vv, 32);
  struct Vec s = LoadRm(p, 0, 16);
  v.q[0] = s.q[0];
  v.q[1] = s.q[1];
  StoreXmm(d, v, 32);
}

// vinsertf128 $1
MICRO_OP void VexInsertf128Hi(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadXmm(vv, 32);
  struct Vec s = LoadRm(p, 0, 16);
  v.q[2] = s.q[0];
  v.q[3] = s.q[1];
  StoreXmm(d, v, 32);
}

// vextractf128 $0 to memory
MICRO_OP void VexExtractf128LoMem(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreVec(p, 0, LoadXmm(d, 16), 16);
}

// vextractf128 $1 to memory
MICRO_OP void VexExtractf128HiMem(u8 *p, u8 *vv, u8 *d, u64 hi) {
  StoreVec(p, 0, LoadVec(d + kYmmHi, 0, 16), 16);
}

// vextractf128 $0 to register (p is the destination register)
MICRO_OP void VexExtractf128LoReg(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadXmm(d, 16);
  StoreVec(p, p + kYmmHi, v, 32);  // v.q[2] and v.q[3] are zero
}

// vextractf128 $1 to register (p is the destination register)
MICRO_OP void VexExtractf128HiReg(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadVec(d + kYmmHi, 0, 16);
  StoreVec(p, p + kYmmHi, v, 32);
}

////////////////////////////////////////////////////////////////////////////////
// ARITHMETIC
//
// The helper functions below are always inlined with constant arguments,
// so each kernel compiles down to straight-line code without branches.

enum VexArith { kVexAdd, kVexSub, kVexMul, kVexDiv, kVexMin, kVexMax };

MICRO_OP_SAFE float ArithF(enum VexArith op, float x, float y) {
  switch (op) {
    case kVexAdd:
      return FixNan2f(x + y, x, y);
    case kVexSub:
      return FixNan2f(x - y, x, y);
    case kVexMul:
      return FixNan2f(x * y, x, y);
    case kVexDiv:
      return FixNan2f(x / y, x, y);
    case kVexMin:
      return x < y ? x : y;  // returns y if unordered, like x86
    default:
      return x > y ? x : y;  // returns y if unordered, like x86
  }
}

MICRO_OP_SAFE double ArithD(enum VexArith op, double x, double y) {
  switch (op) {
    case kVexAdd:
      return FixNan2d(x + y, x, y);
    case kVexSub:
      return FixNan2d(x - y, x, y);
    case kVexMul:
      return FixNan2d(x * y, x, y);
    case kVexDiv:
      return FixNan2d(x / y, x, y);
    case kVexMin:
      return x < y ? x : y;
    default:
      return x > y ? x : y;
  }
}

// computes dest = vvvv op r/m, where n is the number of bytes in r/m
// and size is the element size. the scalar forms (n == size) copy the
// rest of the low 128 bits from vvvv.
// computes the i'th element of dest = vvvv op r/m
MICRO_OP_SAFE struct Vec ArithLane(struct Vec a, struct Vec b, int i,
                                   enum VexArith op, int size) {
  if (size == 4) {
    return PutVecF(a, i, ArithF(op, GetVecF(a, i), GetVecF(b, i)));
  } else {
    return PutVecD(a, i, ArithD(op, GetVecD(a, i), GetVecD(b, i)));
  }
}

// computes dest = vvvv op r/m, where n is the number of bytes in r/m
// and size is the element size. the scalar forms (n == size) copy the
// rest of the low 128 bits from vvvv. lanes are unrolled by hand, since
// the compiler must be able to keep `struct Vec` in registers.
MICRO_OP_SAFE void Arith(u8 *p, u8 *vv, u8 *d, u64 hi, enum VexArith op, int n,
                         int size) {
  struct Vec a = LoadXmm(vv, n < 16 ? 16 : n);
  struct Vec b = LoadRm(p, hi, n);
  a = ArithLane(a, b, 0, op, size);
  if (n / size > 1)
    a = ArithLane(a, b, 1, op, size);
  if (n / size > 2)
    a = ArithLane(a, b, 2, op, size);
  if (n / size > 3)
    a = ArithLane(a, b, 3, op, size);
  if (n / size > 4)
    a = ArithLane(a, b, 4, op, size);
  if (n / size > 5)
    a = ArithLane(a, b, 5, op, size);
  if (n / size > 6)
    a = ArithLane(a, b, 6, op, size);
  if (n / size > 7)
    a = ArithLane(a, b, 7, op, size);
  StoreXmm(d, a, n);
}

MICRO_OP void VexAddss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexAdd, 4, 4);
}
MICRO_OP void VexAddsd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexAdd, 8, 8);
}
MICRO_OP void VexAddps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexAdd, 16, 4);
}
MICRO_OP void VexAddps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexAdd, 32, 4);
}
MICRO_OP void VexAddpd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexAdd, 16, 8);
}
MICRO_OP void VexAddpd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexAdd, 32, 8);
}

MICRO_OP void VexSubss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexSub, 4, 4);
}
MICRO_OP void VexSubsd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexSub, 8, 8);
}
MICRO_OP void VexSubps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexSub, 16, 4);
}
MICRO_OP void VexSubps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexSub, 32, 4);
}
MICRO_OP void VexSubpd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexSub, 16, 8);
}
MICRO_OP void VexSubpd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexSub, 32, 8);
}

MICRO_OP void VexMulss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMul, 4, 4);
}
MICRO_OP void VexMulsd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMul, 8, 8);
}
MICRO_OP void VexMulps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMul, 16, 4);
}
MICRO_OP void VexMulps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMul, 32, 4);
}
MICRO_OP void VexMulpd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMul, 16, 8);
}
MICRO_OP void VexMulpd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMul, 32, 8);
}

MICRO_OP void VexDivss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexDiv, 4, 4);
}
MICRO_OP void VexDivsd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexDiv, 8, 8);
}
MICRO_OP void VexDivps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexDiv, 16, 4);
}
MICRO_OP void VexDivps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexDiv, 32, 4);
}
MICRO_OP void VexDivpd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexDiv, 16, 8);
}
MICRO_OP void VexDivpd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexDiv, 32, 8);
}

MICRO_OP void VexMinss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMin, 4, 4);
}
MICRO_OP void VexMinsd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMin, 8, 8);
}
MICRO_OP void VexMinps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMin, 16, 4);
}
MICRO_OP void VexMinps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMin, 32, 4);
}
MICRO_OP void VexMinpd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMin, 16, 8);
}
MICRO_OP void VexMinpd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMin, 32, 8);
}

MICRO_OP void VexMaxss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMax, 4, 4);
}
MICRO_OP void VexMaxsd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMax, 8, 8);
}
MICRO_OP void VexMaxps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMax, 16, 4);
}
MICRO_OP void VexMaxps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMax, 32, 4);
}
MICRO_OP void VexMaxpd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMax, 16, 8);
}
MICRO_OP void VexMaxpd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Arith(p, vv, d, hi, kVexMax, 32, 8);
}

// indexed by enum VexArith and then by width
static const vex_kernel_f kArith[6][6] = {
    {VexAddss, VexAddsd, VexAddps128, VexAddps256, VexAddpd128, VexAddpd256},
    {VexSubss, VexSubsd, VexSubps128, VexSubps256, VexSubpd128, VexSubpd256},
    {VexMulss, VexMulsd, VexMulps128, VexMulps256, VexMulpd128, VexMulpd256},
    {VexDivss, VexDivsd, VexDivps128, VexDivps256, VexDivpd128, VexDivpd256},
    {VexMinss, VexMinsd, VexMinps128, VexMinps256, VexMinpd128, VexMinpd256},
    {VexMaxss, VexMaxsd, VexMaxps128, VexMaxps256, VexMaxpd128, VexMaxpd256},
};

enum VexLogic { kVexAnd, kVexAndn, kVexOr, kVexXor };

MICRO_OP_SAFE u64 LogicOp(enum VexLogic op, u64 x, u64 y) {
  switch (op) {
    case kVexAnd:
      return x & y;
    case kVexAndn:
      return ~x & y;
    case kVexOr:
      return x | y;
    default:
      return x ^ y;
  }
}

// computes dest = vvvv op r/m, where n is 16 or 32
MICRO_OP_SAFE void Logic(u8 *p, u8 *vv, u8 *d, u64 hi, enum VexLogic op,
                         int n) {
  struct Vec a = LoadXmm(vv, n);
  struct Vec b = LoadRm(p, hi, n);
  a.q[0] = LogicOp(op, a.q[0], b.q[0]);
  a.q[1] = LogicOp(op, a.q[1], b.q[1]);
  if (n == 32) {
    a.q[2] = LogicOp(op, a.q[2], b.q[2]);
    a.q[3] = LogicOp(op, a.q[3], b.q[3]);
  }
  StoreXmm(d, a, n);
}

MICRO_OP void VexAnd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexAnd, 16);
}
MICRO_OP void VexAnd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexAnd, 32);
}

MICRO_OP void VexAndn128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexAndn, 16);
}
MICRO_OP void VexAndn256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexAndn, 32);
}

MICRO_OP void VexOr128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexOr, 16);
}
MICRO_OP void VexOr256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexOr, 32);
}

MICRO_OP void VexXor128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexXor, 16);
}
MICRO_OP void VexXor256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Logic(p, vv, d, hi, kVexXor, 32);
}

////////////////////////////////////////////////////////////////////////////////
// CONVERSIONS

// vcvtss2sd
MICRO_OP void VexCvtss2sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadXmm(vv, 16);
  StoreXmm(d, PutVecD(v, 0, GetVecF(LoadRm(p, 0, 4), 0)), 16);
}

// vcvtsd2ss
MICRO_OP void VexCvtsd2ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec v = LoadXmm(vv, 16);
  StoreXmm(d, PutVecF(v, 0, GetVecD(LoadRm(p, 0, 8), 0)), 16);
}

// vcvtps2pd xmm, xmm/m64
MICRO_OP void VexCvtps2pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec s = LoadRm(p, 0, 8), t = {{0}};
  t = PutVecD(t, 0, GetVecF(s, 0));
  t = PutVecD(t, 1, GetVecF(s, 1));
  StoreXmm(d, t, 16);
}

// vcvtps2pd ymm, xmm/m128
MICRO_OP void VexCvtps2pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec s = LoadRm(p, 0, 16), t = {{0}};
  t = PutVecD(t, 0, GetVecF(s, 0));
  t = PutVecD(t, 1, GetVecF(s, 1));
  t = PutVecD(t, 2, GetVecF(s, 2));
  t = PutVecD(t, 3, GetVecF(s, 3));
  StoreXmm(d, t, 32);
}

// vcvtpd2ps xmm, xmm/m128
MICRO_OP void VexCvtpd2ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec s = LoadRm(p, 0, 16), t = {{0}};
  t = PutVecF(t, 0, GetVecD(s, 0));
  t = PutVecF(t, 1, GetVecD(s, 1));
  StoreXmm(d, t, 16);
}

// vcvtpd2ps xmm, ymm/m256
MICRO_OP void VexCvtpd2ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  struct Vec s = LoadRm(p, hi, 32), t = {{0}};
  t = PutVecF(t, 0, GetVecD(s, 0));
  t = PutVecF(t, 1, GetVecD(s, 1));
  t = PutVecF(t, 2, GetVecD(s, 2));
  t = PutVecF(t, 3, GetVecD(s, 3));
  StoreXmm(d, t, 16);
}

////////////////////////////////////////////////////////////////////////////////
// FUSED MULTIPLY ADD
//
// The low nibble of the opcode chooses the operation
//
//   - 6: fmaddsub (packed)   odd elements add, even subtract
//   - 7: fmsubadd (packed)   odd elements subtract, even add
//   - 8: fmadd    (packed)   9: (scalar)   a*b + c
//   - A: fmsub    (packed)   B: (scalar)   a*b - c
//   - C: fnmadd   (packed)   D: (scalar)   -(a*b) + c
//   - E: fnmsub   (packed)   F: (scalar)   -(a*b) - c
//
// The high nibble chooses operand order, where 1 is the ModRM.reg dest,
// 2 is the VEX.vvvv register, and 3 is ModRM.r/m:
//
//   - 9: 132 → 1*3+2
//   - A: 213 → 2*1+3
//   - B: 231 → 2*3+1
//
// VEX.W chooses double precision and VEX.L chooses 256-bit.
//
// Since all of these are constant for a given instruction encoding, we
// generate a separate kernel for every combination. That way, kernels
// don't contain any branches, and can be copied into jit paths.
//
// x86 propagates the first nan operand in the order a*b+c, whereas the
// c library fma() function could return any of them. invalid operations
// such as inf*0 produce a negative default nan on x86. We compute these
// semantics branch-free using bit masks.

// returns what x86 produces when computing r = fma(x, y, z)
MICRO_OP_SAFE float FixFmaf(float r, float x, float y, float z) {
#ifdef DISABLE_NANFIX
  return r;
#else
  union FloatPun ur = {r}, ux = {x}, uy = {y}, uz = {z};
  u32 nr = IsNanMask32(ur.i);
  u32 nx = IsNanMask32(ux.i);
  u32 ny = IsNanMask32(uy.i) & ~nx;
  u32 nz = IsNanMask32(uz.i) & ~nx & ~ny;
  u32 nd = ~(nx | ny | nz);
  u32 fix = (nx & (ux.i | 0x00400000)) |  //
            (ny & (uy.i | 0x00400000)) |  //
            (nz & (uz.i | 0x00400000)) |  //
            (nd & (ur.i | 0x80000000));
  ur.i = (nr & fix) | (~nr & ur.i);
  return ur.f;
#endif
}

// returns what x86 produces when computing r = fma(x, y, z)
MICRO_OP_SAFE double FixFmad(double r, double x, double y, double z) {
#ifdef DISABLE_NANFIX
  return r;
#else
  union DoublePun ur = {r}, ux = {x}, uy = {y}, uz = {z};
  u64 nr = IsNanMask64(ur.i);
  u64 nx = IsNanMask64(ux.i);
  u64 ny = IsNanMask64(uy.i) & ~nx;
  u64 nz = IsNanMask64(uz.i) & ~nx & ~ny;
  u64 nd = ~(nx | ny | nz);
  u64 fix = (nx & (ux.i | 0x0008000000000000)) |  //
            (ny & (uy.i | 0x0008000000000000)) |  //
            (nz & (uz.i | 0x0008000000000000)) |  //
            (nd & (ur.i | 0x8000000000000000));
  ur.i = (nr & fix) | (~nr & ur.i);
  return ur.f;
#endif
}

enum VexFmaOp { kFmaddsub, kFmsubadd, kFmadd, kFmsub, kFnmadd, kFnmsub };

// returns true if operation negates the product
MICRO_OP_SAFE bool FmaNegatesProduct(enum VexFmaOp op) {
  return op == kFnmadd || op == kFnmsub;
}

// returns true if operation negates the addend of the i'th element
MICRO_OP_SAFE bool FmaNegatesAddend(enum VexFmaOp op, int i) {
  switch (op) {
    case kFmaddsub:
      return !(i & 1);
    case kFmsubadd:
      return i & 1;
    case kFmsub:
    case kFnmsub:
      return true;
    default:
      return false;
  }
}

// computes FMA3 instruction, where order is 132, 213, or 231, n is the
// number of bytes in r/m, and size is the element size. the scalar forms
// (n == size) leave the rest of the low 128 bits of the dest unchanged.
// each element is computed from the same element of the three inputs,
// so it's safe to overwrite x1 as we go.
// computes the i'th element of an FMA3 instruction into x1
MICRO_OP_SAFE struct Vec FmaLane(struct Vec x1, struct Vec a, struct Vec b,
                                 struct Vec c, int i, enum VexFmaOp op,
                                 int size) {
  if (size == 4) {
    float fa = GetVecF(a, i), fb = GetVecF(b, i), fc = GetVecF(c, i);
    return PutVecF(x1, i,
                   FixFmaf(fmaf(FmaNegatesProduct(op) ? -fa : fa, fb,
                                FmaNegatesAddend(op, i) ? -fc : fc),
                           fa, fb, fc));
  } else {
    double da = GetVecD(a, i), db = GetVecD(b, i), dc = GetVecD(c, i);
    return PutVecD(x1, i,
                   FixFmad(fma(FmaNegatesProduct(op) ? -da : da, db,
                               FmaNegatesAddend(op, i) ? -dc : dc),
                           da, db, dc));
  }
}

// computes FMA3 instruction, where order is 132, 213, or 231, n is the
// number of bytes in r/m, and size is the element size. the scalar forms
// (n == size) leave the rest of the low 128 bits of the dest unchanged.
MICRO_OP_SAFE void Fma(u8 *p, u8 *vv, u8 *d, u64 hi, enum VexFmaOp op,
                       int order, int n, int size) {
  struct Vec x1, x2, x3, a, b, c;
  x1 = LoadXmm(d, n < 16 ? 16 : n);
  x2 = LoadXmm(vv, n);
  x3 = LoadRm(p, hi, n);
  switch (order) {
    case 132:
      a = x1, b = x3, c = x2;
      break;
    case 213:
      a = x2, b = x1, c = x3;
      break;
    default:
      a = x2, b = x3, c = x1;
      break;
  }
  x1 = FmaLane(x1, a, b, c, 0, op, size);
  if (n / size > 1)
    x1 = FmaLane(x1, a, b, c, 1, op, size);
  if (n / size > 2)
    x1 = FmaLane(x1, a, b, c, 2, op, size);
  if (n / size > 3)
    x1 = FmaLane(x1, a, b, c, 3, op, size);
  if (n / size > 4)
    x1 = FmaLane(x1, a, b, c, 4, op, size);
  if (n / size > 5)
    x1 = FmaLane(x1, a, b, c, 5, op, size);
  if (n / size > 6)
    x1 = FmaLane(x1, a, b, c, 6, op, size);
  if (n / size > 7)
    x1 = FmaLane(x1, a, b, c, 7, op, size);
  StoreXmm(d, x1, n);
}

MICRO_OP void VexFmaddsub132ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 16, 4);
}
MICRO_OP void VexFmaddsub132ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 32, 4);
}
MICRO_OP void VexFmaddsub132pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 16, 8);
}
MICRO_OP void VexFmaddsub132pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 32, 8);
}
MICRO_OP void VexFmaddsub132ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 4, 4);
}
MICRO_OP void VexFmaddsub132sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 8, 8);
}

MICRO_OP void VexFmaddsub213ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 16, 4);
}
MICRO_OP void VexFmaddsub213ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 32, 4);
}
MICRO_OP void VexFmaddsub213pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 16, 8);
}
MICRO_OP void VexFmaddsub213pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 32, 8);
}
MICRO_OP void VexFmaddsub213ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 4, 4);
}
MICRO_OP void VexFmaddsub213sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 8, 8);
}

MICRO_OP void VexFmaddsub231ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 16, 4);
}
MICRO_OP void VexFmaddsub231ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 32, 4);
}
MICRO_OP void VexFmaddsub231pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 16, 8);
}
MICRO_OP void VexFmaddsub231pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 32, 8);
}
MICRO_OP void VexFmaddsub231ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 4, 4);
}
MICRO_OP void VexFmaddsub231sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 8, 8);
}

MICRO_OP void VexFmsubadd132ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 16, 4);
}
MICRO_OP void VexFmsubadd132ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 32, 4);
}
MICRO_OP void VexFmsubadd132pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 16, 8);
}
MICRO_OP void VexFmsubadd132pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 32, 8);
}
MICRO_OP void VexFmsubadd132ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 4, 4);
}
MICRO_OP void VexFmsubadd132sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 8, 8);
}

MICRO_OP void VexFmsubadd213ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 16, 4);
}
MICRO_OP void VexFmsubadd213ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 32, 4);
}
MICRO_OP void VexFmsubadd213pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 16, 8);
}
MICRO_OP void VexFmsubadd213pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 32, 8);
}
MICRO_OP void VexFmsubadd213ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 4, 4);
}
MICRO_OP void VexFmsubadd213sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 8, 8);
}

MICRO_OP void VexFmsubadd231ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 16, 4);
}
MICRO_OP void VexFmsubadd231ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 32, 4);
}
MICRO_OP void VexFmsubadd231pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 16, 8);
}
MICRO_OP void VexFmsubadd231pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 32, 8);
}
MICRO_OP void VexFmsubadd231ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 4, 4);
}
MICRO_OP void VexFmsubadd231sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 8, 8);
}

MICRO_OP void VexFmadd132ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 16, 4);
}
MICRO_OP void VexFmadd132ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 32, 4);
}
MICRO_OP void VexFmadd132pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 16, 8);
}
MICRO_OP void VexFmadd132pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 32, 8);
}
MICRO_OP void VexFmadd132ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 4, 4);
}
MICRO_OP void VexFmadd132sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 8, 8);
}

MICRO_OP void VexFmadd213ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 16, 4);
}
MICRO_OP void VexFmadd213ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 32, 4);
}
MICRO_OP void VexFmadd213pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 16, 8);
}
MICRO_OP void VexFmadd213pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 32, 8);
}
MICRO_OP void VexFmadd213ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 4, 4);
}
MICRO_OP void VexFmadd213sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 8, 8);
}

MICRO_OP void VexFmadd231ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 16, 4);
}
MICRO_OP void VexFmadd231ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 32, 4);
}
MICRO_OP void VexFmadd231pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 16, 8);
}
MICRO_OP void VexFmadd231pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 32, 8);
}
MICRO_OP void VexFmadd231ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 4, 4);
}
MICRO_OP void VexFmadd231sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 8, 8);
}

MICRO_OP void VexFmsub132ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 16, 4);
}
MICRO_OP void VexFmsub132ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 32, 4);
}
MICRO_OP void VexFmsub132pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 16, 8);
}
MICRO_OP void VexFmsub132pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 32, 8);
}
MICRO_OP void VexFmsub132ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 4, 4);
}
MICRO_OP void VexFmsub132sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 8, 8);
}

MICRO_OP void VexFmsub213ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 16, 4);
}
MICRO_OP void VexFmsub213ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 32, 4);
}
MICRO_OP void VexFmsub213pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 16, 8);
}
MICRO_OP void VexFmsub213pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 32, 8);
}
MICRO_OP void VexFmsub213ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 4, 4);
}
MICRO_OP void VexFmsub213sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 8, 8);
}

MICRO_OP void VexFmsub231ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 16, 4);
}
MICRO_OP void VexFmsub231ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 32, 4);
}
MICRO_OP void VexFmsub231pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 16, 8);
}
MICRO_OP void VexFmsub231pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 32, 8);
}
MICRO_OP void VexFmsub231ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 4, 4);
}
MICRO_OP void VexFmsub231sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 8, 8);
}

MICRO_OP void VexFnmadd132ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 16, 4);
}
MICRO_OP void VexFnmadd132ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 32, 4);
}
MICRO_OP void VexFnmadd132pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 16, 8);
}
MICRO_OP void VexFnmadd132pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 32, 8);
}
MICRO_OP void VexFnmadd132ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 4, 4);
}
MICRO_OP void VexFnmadd132sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 8, 8);
}

MICRO_OP void VexFnmadd213ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 16, 4);
}
MICRO_OP void VexFnmadd213ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 32, 4);
}
MICRO_OP void VexFnmadd213pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 16, 8);
}
MICRO_OP void VexFnmadd213pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 32, 8);
}
MICRO_OP void VexFnmadd213ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 4, 4);
}
MICRO_OP void VexFnmadd213sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 8, 8);
}

MICRO_OP void VexFnmadd231ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 16, 4);
}
MICRO_OP void VexFnmadd231ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 32, 4);
}
MICRO_OP void VexFnmadd231pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 16, 8);
}
MICRO_OP void VexFnmadd231pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 32, 8);
}
MICRO_OP void VexFnmadd231ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 4, 4);
}
MICRO_OP void VexFnmadd231sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 8, 8);
}

MICRO_OP void VexFnmsub132ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 16, 4);
}
MICRO_OP void VexFnmsub132ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 32, 4);
}
MICRO_OP void VexFnmsub132pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 16, 8);
}
MICRO_OP void VexFnmsub132pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 32, 8);
}
MICRO_OP void VexFnmsub132ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 4, 4);
}
MICRO_OP void VexFnmsub132sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 8, 8);
}

MICRO_OP void VexFnmsub213ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 16, 4);
}
MICRO_OP void VexFnmsub213ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 32, 4);
}
MICRO_OP void VexFnmsub213pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 16, 8);
}
MICRO_OP void VexFnmsub213pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 32, 8);
}
MICRO_OP void VexFnmsub213ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 4, 4);
}
MICRO_OP void VexFnmsub213sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 8, 8);
}

MICRO_OP void VexFnmsub231ps128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 16, 4);
}
MICRO_OP void VexFnmsub231ps256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 32, 4);
}
MICRO_OP void VexFnmsub231pd128(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 16, 8);
}
MICRO_OP void VexFnmsub231pd256(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 32, 8);
}
MICRO_OP void VexFnmsub231ss(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 4, 4);
}
MICRO_OP void VexFnmsub231sd(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 8, 8);
}

// indexed by enum VexFmaOp, then order, then width
static const vex_kernel_f kFma[6][3][6] = {
    {
        {VexFmaddsub132ps128, VexFmaddsub132ps256, VexFmaddsub132pd128,
         VexFmaddsub132pd256, VexFmaddsub132ss, VexFmaddsub132sd},
        {VexFmaddsub213ps128, VexFmaddsub213ps256, VexFmaddsub213pd128,
         VexFmaddsub213pd256, VexFmaddsub213ss, VexFmaddsub213sd},
        {VexFmaddsub231ps128, VexFmaddsub231ps256, VexFmaddsub231pd128,
         VexFmaddsub231pd256, VexFmaddsub231ss, VexFmaddsub231sd},
    },
    {
        {VexFmsubadd132ps128, VexFmsubadd132ps256, VexFmsubadd132pd128,
         VexFmsubadd132pd256, VexFmsubadd132ss, VexFmsubadd132sd},
        {VexFmsubadd213ps128, VexFmsubadd213ps256, VexFmsubadd213pd128,
         VexFmsubadd213pd256, VexFmsubadd213ss, VexFmsubadd213sd},
        {VexFmsubadd231ps128, VexFmsubadd231ps256, VexFmsubadd231pd128,
         VexFmsubadd231pd256, VexFmsubadd231ss, VexFmsubadd231sd},
    },
    {
        {VexFmadd132ps128, VexFmadd132ps256, VexFmadd132pd128, VexFmadd132pd256,
         VexFmadd132ss, VexFmadd132sd},
        {VexFmadd213ps128, VexFmadd213ps256, VexFmadd213pd128, VexFmadd213pd256,
         VexFmadd213ss, VexFmadd213sd},
        {VexFmadd231ps128, VexFmadd231ps256, VexFmadd231pd128, VexFmadd231pd256,
         VexFmadd231ss, VexFmadd231sd},
    },
    {
        {VexFmsub132ps128, VexFmsub132ps256, VexFmsub132pd128, VexFmsub132pd256,
         VexFmsub132ss, VexFmsub132sd},
        {VexFmsub213ps128, VexFmsub213ps256, VexFmsub213pd128, VexFmsub213pd256,
         VexFmsub213ss, VexFmsub213sd},
        {VexFmsub231ps128, VexFmsub231ps256, VexFmsub231pd128, VexFmsub231pd256,
         VexFmsub231ss, VexFmsub231sd},
    },
    {
        {VexFnmadd132ps128, VexFnmadd132ps256, VexFnmadd132pd128,
         VexFnmadd132pd256, VexFnmadd132ss, VexFnmadd132sd},
        {VexFnmadd213ps128, VexFnmadd213ps256, VexFnmadd213pd128,
         VexFnmadd213pd256, VexFnmadd213ss, VexFnmadd213sd},
        {VexFnmadd231ps128, VexFnmadd231ps256, VexFnmadd231pd128,
         VexFnmadd231pd256, VexFnmadd231ss, VexFnmadd231sd},
    },
    {
        {VexFnmsub132ps128, VexFnmsub132ps256, VexFnmsub132pd128,
         VexFnmsub132pd256, VexFnmsub132ss, VexFnmsub132sd},
        {VexFnmsub213ps128, VexFnmsub213ps256, VexFnmsub213pd128,
         VexFnmsub213pd256, VexFnmsub213ss, VexFnmsub213sd},
        {VexFnmsub231ps128, VexFnmsub231ps256, VexFnmsub231pd128,
         VexFnmsub231pd256, VexFnmsub231ss, VexFnmsub231sd},
    },
};

#ifdef __x86_64__
// On x86-64 hosts, fma() and fmaf() are calls into the c library, which
// means the kernels above can't be copied into jit paths. So we define
// another set of kernels that's compiled for hosts which support FMA3,
// where the compiler turns fma() into an inline vfmadd instruction, and
// we use them if cpuid says the host supports them.
#define FMA3_TARGET __attribute__((__target__("fma")))

MICRO_OP FMA3_TARGET void VexFmaddsub132ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub132ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub132pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmaddsub132pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmaddsub132ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub132sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 132, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmaddsub213ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub213ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub213pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmaddsub213pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmaddsub213ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub213sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 213, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmaddsub231ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub231ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub231pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmaddsub231pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmaddsub231ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmaddsub231sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmaddsub, 231, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmsubadd132ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd132ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd132pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmsubadd132pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmsubadd132ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd132sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 132, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmsubadd213ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd213ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd213pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmsubadd213pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmsubadd213ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd213sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 213, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmsubadd231ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd231ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd231pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmsubadd231pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmsubadd231ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmsubadd231sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsubadd, 231, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmadd132ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd132ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd132pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmadd132pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmadd132ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd132sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 132, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmadd213ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd213ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd213pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmadd213pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmadd213ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd213sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 213, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmadd231ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd231ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd231pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmadd231pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmadd231ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmadd231sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmadd, 231, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmsub132ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub132ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub132pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmsub132pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmsub132ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub132sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 132, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmsub213ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub213ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub213pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmsub213pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmsub213ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub213sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 213, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFmsub231ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub231ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub231pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFmsub231pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFmsub231ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFmsub231sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFmsub, 231, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFnmadd132ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd132ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd132pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFnmadd132pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFnmadd132ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd132sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 132, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFnmadd213ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd213ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd213pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFnmadd213pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFnmadd213ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd213sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 213, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFnmadd231ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd231ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd231pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFnmadd231pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFnmadd231ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFnmadd231sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmadd, 231, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFnmsub132ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub132ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub132pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFnmsub132pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFnmsub132ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub132sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 132, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFnmsub213ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub213ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub213pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFnmsub213pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFnmsub213ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub213sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 213, 8, 8);
}

MICRO_OP FMA3_TARGET void VexFnmsub231ps128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 16, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub231ps256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 32, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub231pd128Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 16, 8);
}
MICRO_OP FMA3_TARGET void VexFnmsub231pd256Hw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 32, 8);
}
MICRO_OP FMA3_TARGET void VexFnmsub231ssHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 4, 4);
}
MICRO_OP FMA3_TARGET void VexFnmsub231sdHw(u8 *p, u8 *vv, u8 *d, u64 hi) {
  Fma(p, vv, d, hi, kFnmsub, 231, 8, 8);
}

static const vex_kernel_f kFmaHw[6][3][6] = {
    {
        {VexFmaddsub132ps128Hw, VexFmaddsub132ps256Hw, VexFmaddsub132pd128Hw,
         VexFmaddsub132pd256Hw, VexFmaddsub132ssHw, VexFmaddsub132sdHw},
        {VexFmaddsub213ps128Hw, VexFmaddsub213ps256Hw, VexFmaddsub213pd128Hw,
         VexFmaddsub213pd256Hw, VexFmaddsub213ssHw, VexFmaddsub213sdHw},
        {VexFmaddsub231ps128Hw, VexFmaddsub231ps256Hw, VexFmaddsub231pd128Hw,
         VexFmaddsub231pd256Hw, VexFmaddsub231ssHw, VexFmaddsub231sdHw},
    },
    {
        {VexFmsubadd132ps128Hw, VexFmsubadd132ps256Hw, VexFmsubadd132pd128Hw,
         VexFmsubadd132pd256Hw, VexFmsubadd132ssHw, VexFmsubadd132sdHw},
        {VexFmsubadd213ps128Hw, VexFmsubadd213ps256Hw, VexFmsubadd213pd128Hw,
         VexFmsubadd213pd256Hw, VexFmsubadd213ssHw, VexFmsubadd213sdHw},
        {VexFmsubadd231ps128Hw, VexFmsubadd231ps256Hw, VexFmsubadd231pd128Hw,
         VexFmsubadd231pd256Hw, VexFmsubadd231ssHw, VexFmsubadd231sdHw},
    },
    {
        {VexFmadd132ps128Hw, VexFmadd132ps256Hw, VexFmadd132pd128Hw,
         VexFmadd132pd256Hw, VexFmadd132ssHw, VexFmadd132sdHw},
        {VexFmadd213ps128Hw, VexFmadd213ps256Hw, VexFmadd213pd128Hw,
         VexFmadd213pd256Hw, VexFmadd213ssHw, VexFmadd213sdHw},
        {VexFmadd231ps128Hw, VexFmadd231ps256Hw, VexFmadd231pd128Hw,
         VexFmadd231pd256Hw, VexFmadd231ssHw, VexFmadd231sdHw},
    },
    {
        {VexFmsub132ps128Hw, VexFmsub132ps256Hw, VexFmsub132pd128Hw,
         VexFmsub132pd256Hw, VexFmsub132ssHw, VexFmsub132sdHw},
        {VexFmsub213ps128Hw, VexFmsub213ps256Hw, VexFmsub213pd128Hw,
         VexFmsub213pd256Hw, VexFmsub213ssHw, VexFmsub213sdHw},
        {VexFmsub231ps128Hw, VexFmsub231ps256Hw, VexFmsub231pd128Hw,
         VexFmsub231pd256Hw, VexFmsub231ssHw, VexFmsub231sdHw},
    },
    {
        {VexFnmadd132ps128Hw, VexFnmadd132ps256Hw, VexFnmadd132pd128Hw,
         VexFnmadd132pd256Hw, VexFnmadd132ssHw, VexFnmadd132sdHw},
        {VexFnmadd213ps128Hw, VexFnmadd213ps256Hw, VexFnmadd213pd128Hw,
         VexFnmadd213pd256Hw, VexFnmadd213ssHw, VexFnmadd213sdHw},
        {VexFnmadd231ps128Hw, VexFnmadd231ps256Hw, VexFnmadd231pd128Hw,
         VexFnmadd231pd256Hw, VexFnmadd231ssHw, VexFnmadd231sdHw},
    },
    {
        {VexFnmsub132ps128Hw, VexFnmsub132ps256Hw, VexFnmsub132pd128Hw,
         VexFnmsub132pd256Hw, VexFnmsub132ssHw, VexFnmsub132sdHw},
        {VexFnmsub213ps128Hw, VexFnmsub213ps256Hw, VexFnmsub213pd128Hw,
         VexFnmsub213pd256Hw, VexFnmsub213ssHw, VexFnmsub213sdHw},
        {VexFnmsub231ps128Hw, VexFnmsub231ps256Hw, VexFnmsub231pd128Hw,
         VexFnmsub231pd256Hw, VexFnmsub231ssHw, VexFnmsub231sdHw},
    },
};

// returns true if host supports fma3 instructions
static bool HasHostFma(void) {
  static int res;  // 0 = unknown, 1 = no, 2 = yes
  if (!res) {
    u32 ax, bx, cx, dx, xcr0_lo, xcr0_hi;
    asm("cpuid" : "=a"(ax), "=b"(bx), "=c"(cx), "=d"(dx) : "a"(1), "c"(0));
    res = 1;
    if ((cx & (1 << 12)) &&  // fma
        (cx & (1 << 27)) &&  // osxsave
        (cx & (1 << 28))) {  // avx
      // the operating system must also save the ymm registers
      asm("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0));
      if ((xcr0_lo & 6) == 6) {
        res = 2;
      }
    }
  }
  return res == 2;
}
#endif /* __x86_64__ */

// returns true if FMA3 instruction is scalar
static bool IsVexFmaScalar(u64 rde) {
  int kind = Opcode(rde) & 15;
  return kind >= 8 && (kind & 1);
}

// returns kernel for FMA3 instruction, or null if it's invalid
vex_kernel_f GetVexFmaKernel(u64 rde) {
  int kind, order, op;
  const vex_kernel_f(*table)[3][6];
  kind = Opcode(rde) & 15;
  order = (Opcode(rde) >> 4) - 9;
  if (!Osz(rde) || kind < 6 || order < 0 || order > 2)
    return 0;
  // 6 → fmaddsub, 7 → fmsubadd, 8/9 → fmadd, A/B → fmsub, etc.
  op = kind < 8 ? kind - 6 : (kind >> 1) - 2;
  table = kFma;
#ifdef __x86_64__
  if (HasHostFma()) {
    table = kFmaHw;
  }
#endif
  if (IsVexFmaScalar(rde)) {
    return table[op][order][4 + Rexw(rde)];
  } else {
    return table[op][order][Rexw(rde) * 2 + Ymm(rde)];
  }
}

// returns number of bytes FMA3 instruction reads from ModRM.r/m
int GetVexFmaSize(u64 rde) {
  if (IsVexFmaScalar(rde)) {
    return Rexw(rde) ? 8 : 4;
  } else {
    return Ymm(rde) ? 32 : 16;
  }
}

// returns `hi` argument for kernels, i.e. distance from the start of
// the r/m operand to its upper 128-bit half
u64 GetVexHi(u64 rde) {
  return IsModrmRegister(rde) ? kYmmHi : 16;
}

////////////////////////////////////////////////////////////////////////////////
// JIT CODE GENERATION

enum {
  kVexMachineOnly = 1,  // kernel only takes machine argument
  kVexVvvv = 2,         // kernel reads the VEX.vvvv register
};

// picks between the vex.128 and vex.256 kernel
#define PickWidth(y, k128, k256) ((y) ? (void *)(k256) : (void *)(k128))

// picks the arithmetic kernel for the ss, sd, ps, or pd form
static void *PickArith(u64 rde, enum VexArith op) {
  if (Rep(rde) == 3)
    return (void *)kArith[op][0];
  if (Rep(rde) == 2)
    return (void *)kArith[op][1];
  return (void *)kArith[op][2 + Osz(rde) * 2 + Ymm(rde)];
}

// returns kernel which implements vex instruction, or null if none
static void *GetVexKernel(u64 rde, u64 uimm0, int *flags) {
  bool mem, y;
  void *k = 0;
  if (IsVexNonVector(rde))
    return 0;
  mem = !IsModrmRegister(rde);
  if (mem && !HasLinearMapping())
    return 0;
  y = Ymm(rde);
  *flags = 0;
  switch (Mopcode(rde)) {
    case 0x110:  // vmovups, vmovupd, vmovss, vmovsd
    case 0x128:  // vmovaps, vmovapd
      if (Mopcode(rde) == 0x110 && Rep(rde) == 3) {
        k = mem ? (void *)VexMovssLoad : (void *)VexMovssReg;
        *flags = mem ? 0 : kVexVvvv;
      } else if (Mopcode(rde) == 0x110 && Rep(rde) == 2) {
        k = mem ? (void *)VexMovsdLoad : (void *)VexMovsdReg;
        *flags = mem ? 0 : kVexVvvv;
      } else if (!Rep(rde)) {
        k = PickWidth(y, VexLoad128, VexLoad256);
      }
      break;
    case 0x16F:  // vmovdqa, vmovdqu
      if (Osz(rde) || Rep(rde) == 3) {
        k = PickWidth(y, VexLoad128, VexLoad256);
      }
      break;
    case 0x111:  // vmovups, vmovupd, vmovss, vmovsd (store)
      if (!mem)
        break;
      if (Rep(rde) == 3) {
        k = (void *)VexMovssStore;
      } else if (Rep(rde) == 2) {
        k = (void *)VexMovsdStore;
      } else {
        k = PickWidth(y, VexStore128, VexStore256);
      }
      break;
    case 0x129:  // vmovaps, vmovapd (store)
    case 0x12B:  // vmovntps, vmovntpd
      if (mem && !Rep(rde)) {
        k = PickWidth(y, VexStore128, VexStore256);
      }
      break;
    case 0x17F:  // vmovdqa, vmovdqu (store)
      if (mem && (Osz(rde) || Rep(rde) == 3)) {
        k = PickWidth(y, VexStore128, VexStore256);
      }
      break;
    case 0x1E7:  // vmovntdq
      if (mem && Osz(rde)) {
        k = PickWidth(y, VexStore128, VexStore256);
      }
      break;
    case 0x154:  // vandps, vandpd
      if (!Rep(rde))
        k = PickWidth(y, VexAnd128, VexAnd256);
      *flags = kVexVvvv;
      break;
    case 0x155:  // vandnps, vandnpd
      if (!Rep(rde))
        k = PickWidth(y, VexAndn128, VexAndn256);
      *flags = kVexVvvv;
      break;
    case 0x156:  // vorps, vorpd
      if (!Rep(rde))
        k = PickWidth(y, VexOr128, VexOr256);
      *flags = kVexVvvv;
      break;
    case 0x157:  // vxorps, vxorpd
      if (!Rep(rde))
        k = PickWidth(y, VexXor128, VexXor256);
      *flags = kVexVvvv;
      break;
    case 0x1DB:  // vpand
      if (Osz(rde))
        k = PickWidth(y, VexAnd128, VexAnd256);
      *flags = kVexVvvv;
      break;
    case 0x1DF:  // vpandn
      if (Osz(rde))
        k = PickWidth(y, VexAndn128, VexAndn256);
      *flags = kVexVvvv;
      break;
    case 0x1EB:  // vpor
      if (Osz(rde))
        k = PickWidth(y, VexOr128, VexOr256);
      *flags = kVexVvvv;
      break;
    case 0x1EF:  // vpxor
      if (Osz(rde))
        k = PickWidth(y, VexXor128, VexXor256);
      *flags = kVexVvvv;
      break;
    case 0x158:
      k = PickArith(rde, kVexAdd);
      *flags = kVexVvvv;
      break;
    case 0x159:
      k = PickArith(rde, kVexMul);
      *flags = kVexVvvv;
      break;
    case 0x15C:
      k = PickArith(rde, kVexSub);
      *flags = kVexVvvv;
      break;
    case 0x15D:
      k = PickArith(rde, kVexMin);
      *flags = kVexVvvv;
      break;
    case 0x15E:
      k = PickArith(rde, kVexDiv);
      *flags = kVexVvvv;
      break;
    case 0x15F:
      k = PickArith(rde, kVexMax);
      *flags = kVexVvvv;
      break;
    case 0x15A:
      if (Rep(rde) == 3) {
        k = (void *)VexCvtss2sd;
        *flags = kVexVvvv;
      } else if (Rep(rde) == 2) {
        k = (void *)VexCvtsd2ss;
        *flags = kVexVvvv;
      } else if (Osz(rde)) {
        k = PickWidth(y, VexCvtpd2ps128, VexCvtpd2ps256);
      } else {
        k = PickWidth(y, VexCvtps2pd128, VexCvtps2pd256);
      }
      break;
    case 0x177:
      k = y ? (void *)VexZeroall : (void *)VexZeroupper;
      *flags = kVexMachineOnly;
      break;
    case 0x218:  // vbroadcastss
      k = PickWidth(y, VexBroadcastss128, VexBroadcastss256);
      break;
    case 0x219:  // vbroadcastsd
      if (y)
        k = (void *)VexBroadcastsd;
      break;
    case 0x21A:  // vbroadcastf128
      if (y && mem)
        k = (void *)VexBroadcastf128;
      break;
    case 0x318:  // vinsertf128
      if (y)
        k = uimm0 & 1 ? (void *)VexInsertf128Hi : (void *)VexInsertf128Lo;
      *flags = kVexVvvv;
      break;
    case 0x319:  // vextractf128
      if (!y)
        break;
      if (mem) {
        k = uimm0 & 1 ? (void *)VexExtractf128HiMem
                      : (void *)VexExtractf128LoMem;
      } else {
        k = uimm0 & 1 ? (void *)VexExtractf128HiReg
                      : (void *)VexExtractf128LoReg;
      }
      break;
    case 0x296 ... 0x29F:
    case 0x2A6 ... 0x2AF:
    case 0x2B6 ... 0x2BF:
      k = (void *)GetVexFmaKernel(rde);
      *flags = kVexVvvv;
      break;
    default:
      break;
  }
  return k;
}

// returns true if vex instruction doesn't touch memory and can't fault
// which means the jit path doesn't need to update the instruction ptr
bool IsVexPure(u64 rde) {
  int flags;
  if (!GetVexKernel(rde, 0, &flags))
    return false;
  return (flags & kVexMachineOnly) || IsModrmRegister(rde);
}

#ifdef HAVE_JIT

#ifdef __x86_64__
// returns true if x86 instruction accesses the stack in a way that might
// depend on its alignment. the compiler assumes the stack is misaligned
// by 8 bytes upon function entry, due to the return address that call
// pushed. that's not the case for code that's copied inline, so aligned
// accesses such as `movdqa -0x28(%rsp),%xmm0` would raise a general
// protection fault. scalar spills to the red zone are fine though.
static bool UsesStackAlignment(u64 rde) {
  if (IsModrmRegister(rde) || !SibExists(rde) || RexbBase(rde) != 4) {
    return false;  // doesn't use the stack
  }
  if (IsVex(rde)) {
    // vex instructions don't require alignment, except for these
    switch (Mopcode(rde)) {
      case 0x128:  // vmovaps, vmovapd
      case 0x129:  // vmovaps, vmovapd
      case 0x12B:  // vmovntps, vmovntpd
      case 0x16F:  // vmovdqa (vmovdqu is fine, but we're conservative)
      case 0x17F:  // vmovdqa (vmovdqu is fine, but we're conservative)
      case 0x1E7:  // vmovntdq
      case 0x22A:  // vmovntdqa
        return true;
      default:
        return false;
    }
  }
  switch (Mopcode(rde)) {
    case 0x088:  // mov Eb,Gb
    case 0x089:  // mov Evqp,Gvqp
    case 0x08A:  // mov Gb,Eb
    case 0x08B:  // mov Gvqp,Evqp
    case 0x0C6:  // mov Eb,Ib
    case 0x0C7:  // mov Evqp,Ivds
    case 0x110:  // movups, movupd, movss, movsd
    case 0x111:  // movups, movupd, movss, movsd
    case 0x112:  // movlps, movlpd
    case 0x113:  // movlps, movlpd
    case 0x116:  // movhps, movhpd
    case 0x117:  // movhps, movhpd
    case 0x16E:  // movd, movq
    case 0x17E:  // movd, movq
    case 0x1D6:  // movq
    case 0x12E:  // ucomiss, ucomisd
    case 0x12F:  // comiss, comisd
      return false;
    case 0x151:          // sqrtss, sqrtsd
    case 0x158:          // addss, addsd
    case 0x159:          // mulss, mulsd
    case 0x15A:          // cvtss2sd, cvtsd2ss
    case 0x15C:          // subss, subsd
    case 0x15D:          // minss, minsd
    case 0x15E:          // divss, divsd
    case 0x15F:          // maxss, maxsd
      return !Rep(rde);  // only the packed forms require alignment
    default:
      return true;
  }
}
#endif

// returns true if it's safe to copy function's machine code into a jit
// path, up until its first return. that's the case if it doesn't have
// branches, and on x86-64 it mustn't depend on the stack's alignment.
static bool IsSafeToCopy(void *f) {
  int i;
  u8 *p = (u8 *)f;
#if defined(__aarch64__)
  for (i = 0; i < 128; ++i, p += 4) {
    u32 ins = Get32(p);
    if (ins == kArmRet)
      return true;
    if ((ins & 0x7c000000) == 0x14000000)
      return false;  // b, bl
    if ((ins & 0xff000010) == 0x54000000)
      return false;  // b.cond
    if ((ins & 0x7e000000) == 0x34000000)
      return false;  // cbz, cbnz
    if ((ins & 0x7e000000) == 0x36000000)
      return false;  // tbz, tbnz
    if ((ins & 0xfe000000) == 0xd6000000)
      return false;  // br, blr, etc.
  }
  return false;
#elif defined(__x86_64__)
  struct XedDecodedInst x;
  for (i = 0; i < 128; ++i, p += x.length) {
    if (*p == 0xc3)
      return true;
    if (DecodeInstruction(&x, p, 15, XED_MODE_LONG))
      return false;
    if (ClassifyOp(x.op.rde) == kOpBranching)
      return false;
    if (x.op.has_modrm && IsRipRelative(x.op.rde))
      return false;
    if (x.op.has_modrm && UsesStackAlignment(x.op.rde))
      return false;
  }
  return false;
#else
  return false;
#endif
}

// generates jit code for vex encoded instruction that just executed
// returns false if no code was generated
bool JitVex(P) {
  void *k;
  int flags;
  if (!IsMakingPath(m))
    return false;
  if (!(k = GetVexKernel(rde, uimm0, &flags)))
    return false;
  if (flags & kVexMachineOnly) {
    Jitter(A, "q");  // arg0 = machine
  } else {
    // each register pointer is computed by a single instruction, which
    // writes directly to the argument register of the kernel function
    if (IsModrmRegister(rde)) {
      Jitter(A, "X0P");  // arg0 = GetXmmPointer(RexbRm)
    } else {
      Jitter(A,
             "z4P"  // res0 = GetMemPointer(RexbRm)
             "t");  // arg0 = res0
    }
    if (flags & kVexVvvv) {
      Jitter(A, "X1V");  // arg1 = GetXmmPointer(Vreg)
    }
    Jitter(A,
           "X2Q"   // arg2 = GetXmmPointer(RexrReg)
           "a3i",  // arg3 = hi
           GetVexHi(rde));
  }
  if (IsSafeToCopy(k)) {
    Jitter(A, "m", k);  // call micro-op (copied inline)
  } else {
    Jitter(A, "c", k);  // call function
  }
  return true;
}

#endif /* HAVE_JIT */
#endif /* DISABLE_AVX */
