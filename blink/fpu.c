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
#include "blink/fpu.h"
#include <string.h>
#include "blink/builtin.h"
#include "blink/case.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/modrm.h"
#include "blink/rde.h"
#include "blink/x87.h"

/**
 * @fileoverview x87 floating point unit.
 *
 * Arithmetic is performed by the software floating point library in
 * x87.c, which faithfully emulates the 80-bit extended precision format.
 * This file is responsible for decoding instructions, managing the
 * register stack, raising stack faults, and deferring unmasked
 * exceptions until the next waiting instruction, like real hardware.
 */

#define FPUREG 0
#define MEMORY 1

#define DISP(x, y, z) ((7 & (x)) << 4 | (y) << 3 | (u32)(z))

static i16 FpuGetMemoryShort(struct Machine *m) {
  u8 b[2];
  return Read16(Load(m, m->fpu.dp, 2, b));
}

static void FpuSetMemoryShort(struct Machine *m, i16 i) {
  void *p[2];
  u8 b[2];
  Write16(BeginStore(m, m->fpu.dp, 2, p, b), i);
  EndStore(m, m->fpu.dp, 2, p, b);
}

static void OpFstcw(struct Machine *m) {
  FpuSetMemoryShort(m, m->fpu.cw);
}

#ifndef DISABLE_X87

static void FpuUpdateSummary(struct Machine *m) {
  if (m->fpu.sw & ~m->fpu.cw & 0x3f) {
    m->fpu.sw |= kFpuSwEs | kFpuSwBf;
  } else {
    m->fpu.sw &= ~(kFpuSwEs | kFpuSwBf);
  }
}

#endif

static void OpFldcw(struct Machine *m) {
  m->fpu.cw = FpuGetMemoryShort(m);
#ifndef DISABLE_X87
  FpuUpdateSummary(m);
#endif
}

#ifndef DISABLE_X87

typedef struct X87 (*binop_f)(struct X87Env *, struct X87, struct X87);

////////////////////////////////////////////////////////////////////////////////
// REGISTER STACK

int FpuGetTag(struct Machine *m, unsigned i) {
  unsigned t;
  t = m->fpu.tw;
  i += (m->fpu.sw & kFpuSwSp) >> 11;
  i &= 7;
  i *= 2;
  t &= 3 << i;
  t >>= i;
  return t;
}

void FpuSetTag(struct Machine *m, unsigned i, unsigned t) {
  i += (m->fpu.sw & kFpuSwSp) >> 11;
  t &= 3;
  i &= 7;
  i *= 2;
  m->fpu.tw &= ~(3 << i);
  m->fpu.tw |= t << i;
}

static bool IsEmpty(struct Machine *m, int i) {
  return FpuGetTag(m, i) == kFpuTagEmpty;
}

static void Set(struct Machine *m, int i, struct X87 x) {
  *FpuSt(m, i) = x;
  FpuSetTag(m, i, kFpuTagValid);
}

static void FpuPush(struct Machine *m, struct X87 x) {
  m->fpu.sw = (m->fpu.sw & ~kFpuSwSp) | ((m->fpu.sw - (1 << 11)) & kFpuSwSp);
  Set(m, 0, x);
}

static void FpuPop(struct Machine *m) {
  FpuSetTag(m, 0, kFpuTagEmpty);
  m->fpu.sw = (m->fpu.sw & ~kFpuSwSp) | ((m->fpu.sw + (1 << 11)) & kFpuSwSp);
}

// computes the tag word that fstenv and fsave report, where software
// only tracks empty registers, and the rest is derived from contents
static u16 GetFullTagWord(struct Machine *m) {
  int i, t;
  u16 tw = 0;
  for (i = 0; i < 8; ++i) {
    if (((m->fpu.tw >> (i * 2)) & 3) == kFpuTagEmpty) {
      t = kFpuTagEmpty;
    } else {
      switch (X87Classify(m->fpu.st[i])) {
        case kX87Normal:
          t = kFpuTagValid;
          break;
        case kX87Zero:
          t = kFpuTagZero;
          break;
        default:
          t = kFpuTagSpecial;
          break;
      }
    }
    tw |= t << (i * 2);
  }
  return tw;
}

static void SetFullTagWord(struct Machine *m, u16 tw) {
  int i;
  m->fpu.tw = 0;
  for (i = 0; i < 8; ++i) {
    if (((tw >> (i * 2)) & 3) == kFpuTagEmpty) {
      m->fpu.tw |= kFpuTagEmpty << (i * 2);
    }
  }
}

u8 FpuGetAbridgedTagWord(struct Machine *m) {
  int i;
  u8 ftw = 0;
  for (i = 0; i < 8; ++i) {
    if (((m->fpu.tw >> (i * 2)) & 3) != kFpuTagEmpty) {
      ftw |= 1 << i;
    }
  }
  return ftw;
}

void FpuSetAbridgedTagWord(struct Machine *m, u8 ftw) {
  int i;
  m->fpu.tw = 0;
  for (i = 0; i < 8; ++i) {
    if (!(ftw & (1 << i))) {
      m->fpu.tw |= kFpuTagEmpty << (i * 2);
    }
  }
}

////////////////////////////////////////////////////////////////////////////////
// EXCEPTION HANDLING

static void Begin(struct Machine *m, struct X87Env *env) {
  X87InitEnv(env, m->fpu.cw);
}

// reads st(i) which raises stack underflow if empty
static struct X87 Get(struct Machine *m, struct X87Env *env, int i) {
  if (IsEmpty(m, i)) {
    env->flags |= kX87Ie | kX87Sf;
    env->flags &= ~kX87C1;
    return kX87Indefinite;
  }
  return *FpuSt(m, i);
}

// checks that pushing is possible, raising stack overflow if not
static bool CanPush(struct Machine *m, struct X87Env *env) {
  if (!IsEmpty(m, -1)) {
    env->flags |= kX87Ie | kX87Sf | kX87C1;
    return false;
  }
  return true;
}

static bool Underflowed(struct X87Env *env) {
  return env->flags & kX87Sf;
}

/**
 * Records exceptions raised by an instruction in the status word.
 *
 * Unmasked exceptions aren't delivered right away. Instead they set the
 * exception summary bit, which causes the next waiting instruction to
 * trap, which is how real x87 hardware behaves.
 *
 * @return true if instruction should write its result, which is false
 *     if an unmasked invalid, denormal, or divide by zero happened
 */
static bool Commit(struct Machine *m, struct X87Env *env) {
  u32 sw = m->fpu.sw;
  sw |= env->flags & 0x7f;
  sw = (sw & ~kFpuSwC1) | (env->flags & kX87C1);
  m->fpu.sw = sw;
  FpuUpdateSummary(m);
  return !(env->flags & ~env->masks & (kX87Ie | kX87De | kX87Ze));
}

// same as commit, but stores to memory are also suppressed when unmasked
// overflow or underflow happen, because there's no room for bias adjust
static bool CommitStore(struct Machine *m, struct X87Env *env) {
  return Commit(m, env) && !(env->flags & ~env->masks & (kX87Oe | kX87Ue));
}

static void SetConditions(struct Machine *m, u32 cc) {
  m->fpu.sw &= ~(kFpuSwC0 | kFpuSwC1 | kFpuSwC2 | kFpuSwC3);
  m->fpu.sw |= cc & (kFpuSwC0 | kFpuSwC1 | kFpuSwC2 | kFpuSwC3);
}

static void SetC2(struct Machine *m, bool x) {
  m->fpu.sw &= ~kFpuSwC2;
  if (x)
    m->fpu.sw |= kFpuSwC2;
}

////////////////////////////////////////////////////////////////////////////////
// MEMORY OPERANDS

static void *FpuLoad(struct Machine *m, size_t n, u8 *b) {
  return Load(m, m->fpu.dp, n, b);
}

static void FpuStore(struct Machine *m, const void *x, size_t n) {
  void *p[2];
  u8 b[10];
  memcpy(BeginStore(m, m->fpu.dp, n, p, b), x, n);
  EndStore(m, m->fpu.dp, n, p, b);
}

static struct X87 LoadF32(struct Machine *m, struct X87Env *env) {
  u8 b[4];
  return X87FromF32(env, Read32(FpuLoad(m, 4, b)));
}

static struct X87 LoadF64(struct Machine *m, struct X87Env *env) {
  u8 b[8];
  return X87FromF64(env, Read64(FpuLoad(m, 8, b)));
}

static struct X87 LoadF80(struct Machine *m) {
  u8 b[10];
  return X87Load((u8 *)FpuLoad(m, 10, b));
}

static struct X87 LoadI16(struct Machine *m) {
  u8 b[2];
  return X87FromInt((i16)Read16(FpuLoad(m, 2, b)));
}

static struct X87 LoadI32(struct Machine *m) {
  u8 b[4];
  return X87FromInt((i32)Read32(FpuLoad(m, 4, b)));
}

static struct X87 LoadI64(struct Machine *m) {
  u8 b[8];
  return X87FromInt((i64)Read64(FpuLoad(m, 8, b)));
}

static struct X87 LoadBcd(struct Machine *m) {
  u8 b[10];
  return X87FromBcd((u8 *)FpuLoad(m, 10, b));
}

// loads memory operand for arithmetic instruction
static struct X87 LoadArithmeticOperandImpl(struct Machine *m,
                                            struct X87Env *env, int op) {
  switch (op & 7) {
    case 0:  // d8
      return LoadF32(m, env);
    case 2:  // da
      return LoadI32(m);
    case 4:  // dc
      return LoadF64(m, env);
    case 6:  // de
      return LoadI16(m);
    default:
      __builtin_unreachable();
  }
}

////////////////////////////////////////////////////////////////////////////////
// ARITHMETIC

/**
 * Performs basic arithmetic for d8, da, dc, and de opcodes.
 *
 * @param reg is the modrm reg field which selects the operation
 * @param a is st(0)
 * @param b is st(i) or memory operand
 * @param dst is the destination register index
 */
static struct X87 Calculate(struct X87Env *env, int reg, struct X87 a,
                            struct X87 b) {
  if (Underflowed(env))
    return kX87Indefinite;
  switch (reg) {
    case 0:
      return X87Add(env, a, b);
    case 1:
      return X87Mul(env, a, b);
    case 4:
      return X87Sub(env, a, b);
    case 5:
      return X87Sub(env, b, a);
    case 6:
      return X87Div(env, a, b);
    case 7:
      return X87Div(env, b, a);
    default:
      __builtin_unreachable();
  }
}

static void Arithmetic(struct Machine *m, struct X87Env *env, int reg,
                       struct X87 a, struct X87 b, int dst, bool pop) {
  struct X87 r;
  r = Calculate(env, reg, a, b);
  if (Commit(m, env)) {
    Set(m, dst, r);
    if (pop)
      FpuPop(m);
  }
}

static u32 CompareToConditions(int c) {
  switch (c) {
    case kX87Less:
      return kFpuSwC0;
    case kX87Equal:
      return kFpuSwC3;
    case kX87Greater:
      return 0;
    default:
      return kFpuSwC0 | kFpuSwC2 | kFpuSwC3;
  }
}

// compares st(0) with operand, where hardware sets condition codes even
// if an unmasked exception happens, but in that case won't pop anything
static void Compare(struct Machine *m, struct X87Env *env, struct X87 a,
                    struct X87 b, bool quiet, int pops) {
  int c;
  bool ok;
  if (Underflowed(env)) {
    c = kX87Unordered;
  } else {
    c = X87Compare(env, a, b, quiet);
  }
  ok = Commit(m, env);
  SetConditions(m, CompareToConditions(c));
  if (ok) {
    while (pops--)
      FpuPop(m);
  }
}

// handles d8, da, dc, de with memory operand
// a float32 or float64 denormal becomes a normal number once it's been
// widened to the extended format, so the denormal exception it raises
// is reported separately here, so it can be prioritized appropriately
static struct X87 LoadArithmeticOperand(struct Machine *m, struct X87Env *env,
                                        int op, bool *denormal) {
  struct X87 x;
  struct X87Env e2;
  e2 = *env;
  e2.flags = 0;
  x = LoadArithmeticOperandImpl(m, &e2, op);
  *denormal = e2.flags & kX87De;
  env->flags |= e2.flags & ~kX87De;
  return x;
}

static void OpFpuArithmeticMemory(struct Machine *m, int op, int reg) {
  int c;
  bool ok, denormal;
  struct X87 a, b, r;
  struct X87Env env, tmp;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = LoadArithmeticOperand(m, &env, op, &denormal);
  if (reg == 2 || reg == 3) {
    if (Underflowed(&env)) {
      c = kX87Unordered;
    } else {
      c = X87Compare(&env, a, b, false);
      if (denormal && !X87IsNan(a) && !(env.flags & kX87Ie))
        env.flags |= kX87De;
    }
    ok = Commit(m, &env);
    SetConditions(m, CompareToConditions(c));
    if (ok && reg == 3)
      FpuPop(m);
  } else {
    // the denormal exception has lower priority than invalid and zero
    // divide, and if it's unmasked then nothing else gets computed
    tmp = env;
    r = Calculate(&tmp, reg, a, b);
    if (denormal && !Underflowed(&env) && !X87IsNan(a) &&
        !(tmp.flags & (kX87Ie | kX87Ze))) {
      env.flags |= kX87De;
      if (!(env.masks & kX87De)) {
        Commit(m, &env);
        return;
      }
      tmp.flags |= kX87De;
    }
    if (Commit(m, &tmp))
      Set(m, 0, r);
  }
}

// handles d8 with register operand, i.e. st(0) = st(0) ∘ st(i)
static void OpFpuArithmeticSt0(struct Machine *m, u64 rde) {
  struct X87 a, b;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, ModrmRm(rde));
  if (ModrmReg(rde) == 2 || ModrmReg(rde) == 3) {
    Compare(m, &env, a, b, false, ModrmReg(rde) == 3);
  } else {
    Arithmetic(m, &env, ModrmReg(rde), a, b, 0, false);
  }
}

// handles dc and de with register operand, i.e. st(i) = st(i) ∘ st(0)
static void OpFpuArithmeticSti(struct Machine *m, u64 rde, bool pop) {
  struct X87 a, b;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, ModrmRm(rde));
  if (ModrmReg(rde) == 2 || ModrmReg(rde) == 3) {
    // dc d0+i and dc d8+i are undocumented aliases of fcom and fcomp
    // de d0+i is an undocumented alias of fcomp
    Compare(m, &env, a, b, false, (ModrmReg(rde) == 3) || pop);
  } else {
    Arithmetic(m, &env, ModrmReg(rde), a, b, ModrmRm(rde), pop);
  }
}

static void OpFcompp(struct Machine *m, u64 rde) {
  struct X87 a, b;
  struct X87Env env;
  if (ModrmRm(rde) != 1) {
    OpUdImpl(m);
  }
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, 1);
  Compare(m, &env, a, b, false, 2);
}

static void OpFucom(struct Machine *m, u64 rde, int pops) {
  struct X87 a, b;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, ModrmRm(rde));
  Compare(m, &env, a, b, true, pops);
}

static void OpFucompp(struct Machine *m, u64 rde) {
  if (ModrmRm(rde) != 1) {
    OpUdImpl(m);
  }
  OpFucom(m, rde, 2);
}

static void OpFcomi(struct Machine *m, u64 rde, bool quiet, bool pop) {
  int c;
  bool ok;
  struct X87 a, b;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, ModrmRm(rde));
  if (Underflowed(&env)) {
    c = kX87Unordered;
  } else {
    c = X87Compare(&env, a, b, quiet);
  }
  // like fcom, eflags are updated even if an unmasked exception happens
  ok = Commit(m, &env);
  m->flags = SetFlag(m->flags, FLAGS_ZF, c == kX87Equal || c == kX87Unordered);
  m->flags = SetFlag(m->flags, FLAGS_PF, c == kX87Unordered);
  m->flags = SetFlag(m->flags, FLAGS_CF, c == kX87Less || c == kX87Unordered);
  m->flags = SetFlag(m->flags, FLAGS_OF, false);
  m->flags = SetFlag(m->flags, FLAGS_SF, false);
  m->flags = SetFlag(m->flags, FLAGS_AF, false);
  if (ok && pop)
    FpuPop(m);
}

static void OpFtst(struct Machine *m) {
  struct X87 a;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  Compare(m, &env, a, X87Make(0, 0, 0), false, 0);
}

static void OpFxam(struct Machine *m) {
  int c;
  u32 cc;
  struct X87 x;
  x = *FpuSt(m, 0);
  c = IsEmpty(m, 0) ? 5 : X87Classify(x);
  cc = 0;
  if (c & 1)
    cc |= kFpuSwC0;
  if (c & 2)
    cc |= kFpuSwC2;
  if (c & 4)
    cc |= kFpuSwC3;
  if (X87Sign(x))
    cc |= kFpuSwC1;
  SetConditions(m, cc);
}

////////////////////////////////////////////////////////////////////////////////
// UNARY OPERATIONS

typedef struct X87 (*unop_f)(struct X87Env *, struct X87);

static void Unary(struct Machine *m, unop_f f) {
  struct X87 x, r;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  r = Underflowed(&env) ? kX87Indefinite : f(&env, x);
  if (Commit(m, &env)) {
    Set(m, 0, r);
  }
}

// computes st(0) = f(st(0), st(1))
static void BinarySt0(struct Machine *m, binop_f f) {
  struct X87 a, b, r;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, 1);
  r = Underflowed(&env) ? kX87Indefinite : f(&env, a, b);
  if (Commit(m, &env)) {
    Set(m, 0, r);
  }
}

// computes st(1) = f(st(0), st(1)) and pops
static void BinarySt1Pop(struct Machine *m, binop_f f) {
  struct X87 a, b, r;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, 1);
  r = Underflowed(&env) ? kX87Indefinite : f(&env, a, b);
  if (Commit(m, &env)) {
    Set(m, 1, r);
    FpuPop(m);
  }
}

static struct X87 Chs(struct X87Env *env, struct X87 x) {
  return X87Chs(x);
}

static struct X87 Abs(struct X87Env *env, struct X87 x) {
  return X87Abs(x);
}

static struct X87 Sin(struct X87Env *env, struct X87 x) {
  struct X87 r;
  X87Fsincos(env, x, &r, 0);
  return r;
}

static struct X87 Cos(struct X87Env *env, struct X87 x) {
  struct X87 r;
  X87Fsincos(env, x, 0, &r);
  return r;
}

static void OpFchs(struct Machine *m) {
  Unary(m, Chs);
}

static void OpFabs(struct Machine *m) {
  Unary(m, Abs);
}

static void OpF2xm1(struct Machine *m) {
  Unary(m, X87F2xm1);
}

static void OpFsqrt(struct Machine *m) {
  Unary(m, X87Sqrt);
}

static void OpFrndint(struct Machine *m) {
  Unary(m, X87Rndint);
}

static void OpFscale(struct Machine *m) {
  BinarySt0(m, X87Scale);
}

static void OpFyl2x(struct Machine *m) {
  BinarySt1Pop(m, X87Fyl2x);
}

static void OpFyl2xp1(struct Machine *m) {
  BinarySt1Pop(m, X87Fyl2xp1);
}

static void OpFpatan(struct Machine *m) {
  BinarySt1Pop(m, X87Fpatan);
}

// returns true if st(0) is within domain of trigonometric instructions
static bool InTrigDomain(struct Machine *m) {
  struct X87 x = *FpuSt(m, 0);
  return IsEmpty(m, 0) || X87Classify(x) == kX87Nan ||
         X87Classify(x) == kX87Infinity || X87Classify(x) == kX87Unsupported ||
         (x.se & 0x7fff) < 16383 + 63;
}

static void OpFsin(struct Machine *m) {
  if (InTrigDomain(m)) {
    Unary(m, Sin);
    SetC2(m, false);
  } else {
    SetC2(m, true);
  }
}

static void OpFcos(struct Machine *m) {
  if (InTrigDomain(m)) {
    Unary(m, Cos);
    SetC2(m, false);
  } else {
    SetC2(m, true);
  }
}

static void OpFsincos(struct Machine *m) {
  struct X87 x, s, c;
  struct X87Env env;
  if (!InTrigDomain(m)) {
    SetC2(m, true);
    return;
  }
  Begin(m, &env);
  x = Get(m, &env, 0);
  if (!CanPush(m, &env) || Underflowed(&env)) {
    s = c = kX87Indefinite;
  } else {
    X87Fsincos(&env, x, &s, &c);
  }
  if (Commit(m, &env)) {
    Set(m, 0, s);
    FpuPush(m, c);
  }
  SetC2(m, false);
}

static void OpFptan(struct Machine *m) {
  struct X87 x, t, one;
  struct X87Env env;
  if (!InTrigDomain(m)) {
    SetC2(m, true);
    return;
  }
  Begin(m, &env);
  x = Get(m, &env, 0);
  one = X87Make(0, 16383, 0x8000000000000000ull);
  if (!CanPush(m, &env) || Underflowed(&env)) {
    t = one = kX87Indefinite;
  } else {
    X87Fptan(&env, x, &t);
    if (X87IsNan(t))
      one = t;
  }
  if (Commit(m, &env)) {
    Set(m, 0, t);
    FpuPush(m, one);
  }
  SetC2(m, false);
}

static void OpFxtract(struct Machine *m) {
  struct X87 x, e, s;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  if (!CanPush(m, &env) || Underflowed(&env)) {
    e = s = kX87Indefinite;
  } else {
    X87Xtract(&env, x, &e, &s);
  }
  if (Commit(m, &env)) {
    Set(m, 0, e);
    FpuPush(m, s);
  }
}

static void Prem(struct Machine *m, bool round) {
  u16 cc;
  struct X87 a, b, r;
  struct X87Env env;
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, 1);
  cc = 0;
  r = Underflowed(&env) ? kX87Indefinite : X87Prem(&env, a, b, round, &cc);
  if (Commit(m, &env)) {
    Set(m, 0, r);
    SetConditions(m, cc);
  }
}

static void OpFprem(struct Machine *m) {
  Prem(m, false);
}

static void OpFprem1(struct Machine *m) {
  Prem(m, true);
}

static void OpFdecstp(struct Machine *m) {
  m->fpu.sw &= ~kFpuSwC1;
  m->fpu.sw = (m->fpu.sw & ~kFpuSwSp) | ((m->fpu.sw - (1 << 11)) & kFpuSwSp);
}

static void OpFincstp(struct Machine *m) {
  m->fpu.sw &= ~kFpuSwC1;
  m->fpu.sw = (m->fpu.sw & ~kFpuSwSp) | ((m->fpu.sw + (1 << 11)) & kFpuSwSp);
}

////////////////////////////////////////////////////////////////////////////////
// LOADS AND STORES

static void PushValue(struct Machine *m, struct X87Env *env, struct X87 x) {
  if (!CanPush(m, env) || Underflowed(env)) {
    x = kX87Indefinite;
  }
  if (Commit(m, env)) {
    FpuPush(m, x);
  }
}

static void OpFld(struct Machine *m, u64 rde) {
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, ModrmRm(rde));
  PushValue(m, &env, x);
}

static void OpFlds(struct Machine *m) {
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = X87Quiet(LoadF32(m, &env));
  PushValue(m, &env, x);
}

static void OpFldl(struct Machine *m) {
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = X87Quiet(LoadF64(m, &env));
  PushValue(m, &env, x);
}

static void OpFldt(struct Machine *m) {
  struct X87Env env;
  Begin(m, &env);
  PushValue(m, &env, LoadF80(m));
}

static void OpFilds(struct Machine *m) {
  struct X87Env env;
  Begin(m, &env);
  PushValue(m, &env, LoadI16(m));
}

static void OpFildl(struct Machine *m) {
  struct X87Env env;
  Begin(m, &env);
  PushValue(m, &env, LoadI32(m));
}

static void OpFildll(struct Machine *m) {
  struct X87Env env;
  Begin(m, &env);
  PushValue(m, &env, LoadI64(m));
}

static void OpFbld(struct Machine *m) {
  struct X87Env env;
  Begin(m, &env);
  PushValue(m, &env, LoadBcd(m));
}

static void OpFldConstant(struct Machine *m, u64 rde) {
  struct X87Env env;
  if (ModrmRm(rde) == 7) {
    OpUdImpl(m);
  }
  Begin(m, &env);
  PushValue(m, &env, X87LoadConstant(env.rc, ModrmRm(rde)));
}

static void OpFsts(struct Machine *m, bool pop) {
  u8 b[4];
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  Write32(b, X87ToF32(&env, x));
  if (CommitStore(m, &env)) {
    FpuStore(m, b, 4);
    if (pop)
      FpuPop(m);
  }
}

static void OpFstl(struct Machine *m, bool pop) {
  u8 b[8];
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  Write64(b, X87ToF64(&env, x));
  if (CommitStore(m, &env)) {
    FpuStore(m, b, 8);
    if (pop)
      FpuPop(m);
  }
}

static void OpFstpt(struct Machine *m) {
  u8 b[10];
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  X87Store(b, x);
  if (CommitStore(m, &env)) {
    FpuStore(m, b, 10);
    FpuPop(m);
  }
}

static void OpFbstp(struct Machine *m) {
  u8 b[10];
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  X87ToBcd(&env, x, b);
  if (CommitStore(m, &env)) {
    FpuStore(m, b, 10);
    FpuPop(m);
  }
}

static void StoreInt(struct Machine *m, int bits, bool truncate, bool pop) {
  i64 v;
  u8 b[8];
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  v = X87ToInt(&env, x, bits, truncate);
  if (CommitStore(m, &env)) {
    Write64(b, v);
    FpuStore(m, b, bits / 8);
    if (pop)
      FpuPop(m);
  }
}

static void OpFst(struct Machine *m, u64 rde, bool pop) {
  struct X87 x;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  if (Commit(m, &env)) {
    Set(m, ModrmRm(rde), x);
    if (pop)
      FpuPop(m);
  }
}

static void OpFxch(struct Machine *m, u64 rde) {
  int i;
  struct X87 a, b;
  struct X87Env env;
  i = ModrmRm(rde);
  Begin(m, &env);
  a = Get(m, &env, 0);
  b = Get(m, &env, i);
  if (Commit(m, &env)) {
    Set(m, 0, b);
    Set(m, i, a);
  }
}

// conditionally moves st(i) to st(0), where hardware checks for stack
// underflow even if the condition is false, in which case st(0) will be
// set to the indefinite value (assuming invalid operation is masked)
static void Fcmov(struct Machine *m, u64 rde, bool cond) {
  struct X87 x, y;
  struct X87Env env;
  Begin(m, &env);
  x = Get(m, &env, 0);
  y = Get(m, &env, ModrmRm(rde));
  if (Underflowed(&env)) {
    x = kX87Indefinite;
  } else if (cond) {
    x = y;
  }
  if (Commit(m, &env)) {
    Set(m, 0, x);
  }
}

static void OpFfree(struct Machine *m, u64 rde) {
  FpuSetTag(m, ModrmRm(rde), kFpuTagEmpty);
}

static void OpFfreep(struct Machine *m, u64 rde) {
  OpFfree(m, rde);
  FpuPop(m);
}

////////////////////////////////////////////////////////////////////////////////
// CONTROL INSTRUCTIONS

static void OpFstswMw(struct Machine *m) {
  FpuSetMemoryShort(m, m->fpu.sw);
}

static void OpFstswAx(struct Machine *m) {
  Write16(m->ax, m->fpu.sw);
}

// serializes 28-byte protected mode environment
static void SetFpuEnv(struct Machine *m, u8 p[28]) {
  memset(p, 0, 28);
  Write16(p + 0, m->fpu.cw);
  Write16(p + 2, 0xffff);
  Write16(p + 4, m->fpu.sw);
  Write16(p + 6, 0xffff);
  Write16(p + 8, GetFullTagWord(m));
  Write16(p + 10, 0xffff);
  Write32(p + 12, m->fpu.ip);
  Write16(p + 18, m->fpu.op & 0x7ff);
  Write32(p + 20, m->fpu.dp);
}

static void GetFpuEnv(struct Machine *m, const u8 p[28]) {
  m->fpu.cw = Read16(p + 0);
  m->fpu.sw = Read16(p + 4);
  SetFullTagWord(m, Read16(p + 8));
  m->fpu.ip = Read32(p + 12);
  m->fpu.op = Read16(p + 18) & 0x7ff;
  m->fpu.dp = Read32(p + 20);
  FpuUpdateSummary(m);
}

static void OpFstenv(struct Machine *m) {
  u8 b[28];
  SetFpuEnv(m, b);
  FpuStore(m, b, 28);
  // fstenv masks all exceptions afterwards
  m->fpu.cw |= 0x3f;
}

static void OpFldenv(struct Machine *m) {
  u8 b[28];
  GetFpuEnv(m, (u8 *)Load(m, m->fpu.dp, sizeof(b), b));
}

static void OpFsave(struct Machine *m) {
  int i;
  u8 b[108];
  void *p[2];
  SetFpuEnv(m, b);
  for (i = 0; i < 8; ++i) {
    X87Store(b + 28 + i * 10, *FpuSt(m, i));
  }
  memcpy(BeginStore(m, m->fpu.dp, sizeof(b), p, b), b, sizeof(b));
  EndStore(m, m->fpu.dp, sizeof(b), p, b);
  OpFinit(m);
}

static void OpFrstor(struct Machine *m) {
  int i;
  u8 *a, b[108];
  a = (u8 *)Load(m, m->fpu.dp, sizeof(b), b);
  GetFpuEnv(m, a);
  for (i = 0; i < 8; ++i) {
    *FpuSt(m, i) = X87Load(a + 28 + i * 10);
  }
}

static void OpFnclex(struct Machine *m) {
  m->fpu.sw &= ~(kFpuSwIe | kFpuSwDe | kFpuSwZe | kFpuSwOe | kFpuSwUe |
                 kFpuSwPe | kFpuSwEs | kFpuSwSf | kFpuSwBf);
}

static void OpFnop(struct Machine *m) {
  /* do nothing */
}

void OpFinit(struct Machine *m) {
  m->fpu.cw = 0x037f;
  m->fpu.sw = 0;
  m->fpu.tw = 0xffff;
  m->fpu.op = 0;
  m->fpu.ip = 0;
  m->fpu.dp = 0;
}

/**
 * Delivers pending unmasked x87 exception, if one exists.
 *
 * This happens at the beginning of each waiting instruction, i.e. most
 * x87 instructions, as well as the fwait instruction.
 */
static void FpuCheckPending(struct Machine *m) {
  if (m->fpu.sw & kFpuSwEs) {
    HaltMachine(m, kMachineFpuException);
  }
}

void OpFwait(P) {
  FpuCheckPending(m);
}

// returns true if instruction doesn't check for pending exceptions
static bool IsNonWaiting(u64 rde) {
  unsigned op = Opcode(rde) & 7;
  if (ModrmMod(rde) != 3) {
    switch (op << 3 | ModrmReg(rde)) {
      case 1 << 3 | 4:  // fldenv
      case 1 << 3 | 6:  // fnstenv
      case 1 << 3 | 7:  // fnstcw
      case 5 << 3 | 4:  // frstor
      case 5 << 3 | 6:  // fnsave
      case 5 << 3 | 7:  // fnstsw m16
        return true;
      default:
        return false;
    }
  } else {
    return (op == 3 && ModrmReg(rde) == 4 &&
            (ModrmRm(rde) == 2 || ModrmRm(rde) == 3)) ||  // fnclex, fninit
           (op == 7 && ModrmReg(rde) == 4 && ModrmRm(rde) == 0);  // fnstsw ax
  }
}

void OpFpu(P) {
  unsigned op;
  bool ismemory;
  op = Opcode(rde) & 7;
  ismemory = ModrmMod(rde) != 3;
  if (!IsNonWaiting(rde)) {
    FpuCheckPending(m);
  }
  m->fpu.ip = MaskAddress(m->mode.omode, m->ip - Oplength(rde));
  m->fpu.op = op << 8 | ModrmMod(rde) << 6 | ModrmReg(rde) << 3 | ModrmRm(rde);
  m->fpu.dp = ismemory ? ComputeAddress(A) : 0;
  switch (DISP(op, ismemory, ModrmReg(rde))) {
    CASE(DISP(0xD8, FPUREG, 0), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, FPUREG, 1), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, FPUREG, 2), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, FPUREG, 3), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, FPUREG, 4), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, FPUREG, 5), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, FPUREG, 6), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, FPUREG, 7), OpFpuArithmeticSt0(m, rde));
    CASE(DISP(0xD8, MEMORY, 0), OpFpuArithmeticMemory(m, op, 0));
    CASE(DISP(0xD8, MEMORY, 1), OpFpuArithmeticMemory(m, op, 1));
    CASE(DISP(0xD8, MEMORY, 2), OpFpuArithmeticMemory(m, op, 2));
    CASE(DISP(0xD8, MEMORY, 3), OpFpuArithmeticMemory(m, op, 3));
    CASE(DISP(0xD8, MEMORY, 4), OpFpuArithmeticMemory(m, op, 4));
    CASE(DISP(0xD8, MEMORY, 5), OpFpuArithmeticMemory(m, op, 5));
    CASE(DISP(0xD8, MEMORY, 6), OpFpuArithmeticMemory(m, op, 6));
    CASE(DISP(0xD8, MEMORY, 7), OpFpuArithmeticMemory(m, op, 7));
    CASE(DISP(0xD9, FPUREG, 0), OpFld(m, rde));
    CASE(DISP(0xD9, FPUREG, 1), OpFxch(m, rde));
    CASE(DISP(0xD9, FPUREG, 3), OpFst(m, rde, true));  // undocumented
    CASE(DISP(0xD9, FPUREG, 5), OpFldConstant(m, rde));
    CASE(DISP(0xD9, MEMORY, 0), OpFlds(m));
    CASE(DISP(0xD9, MEMORY, 2), OpFsts(m, false));
    CASE(DISP(0xD9, MEMORY, 3), OpFsts(m, true));
    CASE(DISP(0xD9, MEMORY, 4), OpFldenv(m));
    CASE(DISP(0xD9, MEMORY, 5), OpFldcw(m));
    CASE(DISP(0xD9, MEMORY, 6), OpFstenv(m));
    CASE(DISP(0xD9, MEMORY, 7), OpFstcw(m));
    CASE(DISP(0xDA, FPUREG, 0), Fcmov(m, rde, GetFlag(m->flags, FLAGS_CF)));
    CASE(DISP(0xDA, FPUREG, 1), Fcmov(m, rde, GetFlag(m->flags, FLAGS_ZF)));
    CASE(DISP(0xDA, FPUREG, 2),
         Fcmov(m, rde,
               GetFlag(m->flags, FLAGS_CF) || GetFlag(m->flags, FLAGS_ZF)));
    CASE(DISP(0xDA, FPUREG, 3), Fcmov(m, rde, GetFlag(m->flags, FLAGS_PF)));
    CASE(DISP(0xDA, MEMORY, 0), OpFpuArithmeticMemory(m, op, 0));
    CASE(DISP(0xDA, MEMORY, 1), OpFpuArithmeticMemory(m, op, 1));
    CASE(DISP(0xDA, MEMORY, 2), OpFpuArithmeticMemory(m, op, 2));
    CASE(DISP(0xDA, MEMORY, 3), OpFpuArithmeticMemory(m, op, 3));
    CASE(DISP(0xDA, MEMORY, 4), OpFpuArithmeticMemory(m, op, 4));
    CASE(DISP(0xDA, MEMORY, 5), OpFpuArithmeticMemory(m, op, 5));
    CASE(DISP(0xDA, MEMORY, 6), OpFpuArithmeticMemory(m, op, 6));
    CASE(DISP(0xDA, MEMORY, 7), OpFpuArithmeticMemory(m, op, 7));
    CASE(DISP(0xDB, FPUREG, 0), Fcmov(m, rde, !GetFlag(m->flags, FLAGS_CF)));
    CASE(DISP(0xDB, FPUREG, 1), Fcmov(m, rde, !GetFlag(m->flags, FLAGS_ZF)));
    CASE(DISP(0xDB, FPUREG, 2),
         Fcmov(m, rde,
               !(GetFlag(m->flags, FLAGS_CF) || GetFlag(m->flags, FLAGS_ZF))));
    CASE(DISP(0xDB, FPUREG, 3), Fcmov(m, rde, !GetFlag(m->flags, FLAGS_PF)));
    CASE(DISP(0xDB, FPUREG, 5), OpFcomi(m, rde, true, false));
    CASE(DISP(0xDB, FPUREG, 6), OpFcomi(m, rde, false, false));
    CASE(DISP(0xDB, MEMORY, 0), OpFildl(m));
    CASE(DISP(0xDB, MEMORY, 1), StoreInt(m, 32, true, true));
    CASE(DISP(0xDB, MEMORY, 2), StoreInt(m, 32, false, false));
    CASE(DISP(0xDB, MEMORY, 3), StoreInt(m, 32, false, true));
    CASE(DISP(0xDB, MEMORY, 5), OpFldt(m));
    CASE(DISP(0xDB, MEMORY, 7), OpFstpt(m));
    CASE(DISP(0xDC, FPUREG, 0), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, FPUREG, 1), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, FPUREG, 2), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, FPUREG, 3), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, FPUREG, 4), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, FPUREG, 5), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, FPUREG, 6), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, FPUREG, 7), OpFpuArithmeticSti(m, rde, false));
    CASE(DISP(0xDC, MEMORY, 0), OpFpuArithmeticMemory(m, op, 0));
    CASE(DISP(0xDC, MEMORY, 1), OpFpuArithmeticMemory(m, op, 1));
    CASE(DISP(0xDC, MEMORY, 2), OpFpuArithmeticMemory(m, op, 2));
    CASE(DISP(0xDC, MEMORY, 3), OpFpuArithmeticMemory(m, op, 3));
    CASE(DISP(0xDC, MEMORY, 4), OpFpuArithmeticMemory(m, op, 4));
    CASE(DISP(0xDC, MEMORY, 5), OpFpuArithmeticMemory(m, op, 5));
    CASE(DISP(0xDC, MEMORY, 6), OpFpuArithmeticMemory(m, op, 6));
    CASE(DISP(0xDC, MEMORY, 7), OpFpuArithmeticMemory(m, op, 7));
    CASE(DISP(0xDD, FPUREG, 0), OpFfree(m, rde));
    CASE(DISP(0xDD, FPUREG, 1), OpFxch(m, rde));  // undocumented
    CASE(DISP(0xDD, FPUREG, 2), OpFst(m, rde, false));
    CASE(DISP(0xDD, FPUREG, 3), OpFst(m, rde, true));
    CASE(DISP(0xDD, FPUREG, 4), OpFucom(m, rde, 0));
    CASE(DISP(0xDD, FPUREG, 5), OpFucom(m, rde, 1));
    CASE(DISP(0xDD, MEMORY, 0), OpFldl(m));
    CASE(DISP(0xDD, MEMORY, 1), StoreInt(m, 64, true, true));
    CASE(DISP(0xDD, MEMORY, 2), OpFstl(m, false));
    CASE(DISP(0xDD, MEMORY, 3), OpFstl(m, true));
    CASE(DISP(0xDD, MEMORY, 4), OpFrstor(m));
    CASE(DISP(0xDD, MEMORY, 6), OpFsave(m));
    CASE(DISP(0xDD, MEMORY, 7), OpFstswMw(m));
    CASE(DISP(0xDE, FPUREG, 0), OpFpuArithmeticSti(m, rde, true));
    CASE(DISP(0xDE, FPUREG, 1), OpFpuArithmeticSti(m, rde, true));
    CASE(DISP(0xDE, FPUREG, 2), OpFpuArithmeticSti(m, rde, true));
    CASE(DISP(0xDE, FPUREG, 3), OpFcompp(m, rde));
    CASE(DISP(0xDE, FPUREG, 4), OpFpuArithmeticSti(m, rde, true));
    CASE(DISP(0xDE, FPUREG, 5), OpFpuArithmeticSti(m, rde, true));
    CASE(DISP(0xDE, FPUREG, 6), OpFpuArithmeticSti(m, rde, true));
    CASE(DISP(0xDE, FPUREG, 7), OpFpuArithmeticSti(m, rde, true));
    CASE(DISP(0xDE, MEMORY, 0), OpFpuArithmeticMemory(m, op, 0));
    CASE(DISP(0xDE, MEMORY, 1), OpFpuArithmeticMemory(m, op, 1));
    CASE(DISP(0xDE, MEMORY, 2), OpFpuArithmeticMemory(m, op, 2));
    CASE(DISP(0xDE, MEMORY, 3), OpFpuArithmeticMemory(m, op, 3));
    CASE(DISP(0xDE, MEMORY, 4), OpFpuArithmeticMemory(m, op, 4));
    CASE(DISP(0xDE, MEMORY, 5), OpFpuArithmeticMemory(m, op, 5));
    CASE(DISP(0xDE, MEMORY, 6), OpFpuArithmeticMemory(m, op, 6));
    CASE(DISP(0xDE, MEMORY, 7), OpFpuArithmeticMemory(m, op, 7));
    CASE(DISP(0xDF, FPUREG, 0), OpFfreep(m, rde));     // undocumented
    CASE(DISP(0xDF, FPUREG, 1), OpFxch(m, rde));       // undocumented
    CASE(DISP(0xDF, FPUREG, 2), OpFst(m, rde, true));  // undocumented
    CASE(DISP(0xDF, FPUREG, 3), OpFst(m, rde, true));  // undocumented
    CASE(DISP(0xDF, FPUREG, 5), OpFcomi(m, rde, true, true));
    CASE(DISP(0xDF, FPUREG, 6), OpFcomi(m, rde, false, true));
    CASE(DISP(0xDF, MEMORY, 0), OpFilds(m));
    CASE(DISP(0xDF, MEMORY, 1), StoreInt(m, 16, true, true));
    CASE(DISP(0xDF, MEMORY, 2), StoreInt(m, 16, false, false));
    CASE(DISP(0xDF, MEMORY, 3), StoreInt(m, 16, false, true));
    CASE(DISP(0xDF, MEMORY, 4), OpFbld(m));
    CASE(DISP(0xDF, MEMORY, 5), OpFildll(m));
    CASE(DISP(0xDF, MEMORY, 6), OpFbstp(m));
    CASE(DISP(0xDF, MEMORY, 7), StoreInt(m, 64, false, true));
    case DISP(0xD9, FPUREG, 2):
      if (ModrmRm(rde) == 0) {
        OpFnop(m);
      } else {
        OpUdImpl(m);
      }
      break;
    case DISP(0xD9, FPUREG, 4):
      switch (ModrmRm(rde)) {
        CASE(0, OpFchs(m));
        CASE(1, OpFabs(m));
        CASE(4, OpFtst(m));
        CASE(5, OpFxam(m));
        default:
          OpUdImpl(m);
      }
      break;
    case DISP(0xD9, FPUREG, 6):
      switch (ModrmRm(rde)) {
        CASE(0, OpF2xm1(m));
        CASE(1, OpFyl2x(m));
        CASE(2, OpFptan(m));
        CASE(3, OpFpatan(m));
        CASE(4, OpFxtract(m));
        CASE(5, OpFprem1(m));
        CASE(6, OpFdecstp(m));
        CASE(7, OpFincstp(m));
        default:
          __builtin_unreachable();
      }
      break;
    case DISP(0xD9, FPUREG, 7):
      switch (ModrmRm(rde)) {
        CASE(0, OpFprem(m));
        CASE(1, OpFyl2xp1(m));
        CASE(2, OpFsqrt(m));
        CASE(3, OpFsincos(m));
        CASE(4, OpFrndint(m));
        CASE(5, OpFscale(m));
        CASE(6, OpFsin(m));
        CASE(7, OpFcos(m));
        default:
          __builtin_unreachable();
      }
      break;
    case DISP(0xDA, FPUREG, 5):
      OpFucompp(m, rde);
      break;
    case DISP(0xDB, FPUREG, 4):
      switch (ModrmRm(rde)) {
        CASE(0, OpFnop(m));  // fneni (8087 only)
        CASE(1, OpFnop(m));  // fndisi (8087 only)
        CASE(2, OpFnclex(m));
        CASE(3, OpFinit(m));
        CASE(4, OpFnop(m));  // fnsetpm (287 only)
        default:
          OpUdImpl(m);
      }
      break;
    case DISP(0xDF, FPUREG, 4):
      if (ModrmRm(rde) == 0) {
        OpFstswAx(m);
      } else {
        OpUdImpl(m);
      }
      break;
    default:
      OpUdImpl(m);
  }
}

#else /* DISABLE_X87 */

void(OpFpu)(P) {
  unsigned op;
  bool ismemory;
  op = Opcode(rde) & 7;
  ismemory = ModrmMod(rde) != 3;
  m->fpu.dp = ismemory ? ComputeAddress(A) : 0;
  switch (DISP(op, ismemory, ModrmReg(rde))) {
    CASE(DISP(0xD9, MEMORY, 5), OpFldcw(m));
    CASE(DISP(0xD9, MEMORY, 7), OpFstcw(m));
    default:
      OpUdImpl(m);
  }
}

#endif /* DISABLE_X87 */
