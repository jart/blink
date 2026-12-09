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
#include "blink/string.h"
#include <stdlib.h>
#include <string.h>
#include "blink/alu.h"
#include "blink/atomic.h"
#include "blink/biosrom.h"
#include "blink/builtin.h"
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/modrm.h"
#include "blink/rde.h"
#include "blink/tsan.h"
#include "blink/util.h"
#include "blink/x86.h"

static u64 ReadInt(u8 p[8], unsigned long w) {
  switch (w) {
    case 0:
      return Read8(p);
    case 1:
      return Read16(p);
    case 2:
      return Read32(p);
    case 3:
      return Read64(p);
    default:
      __builtin_unreachable();
  }
}

static void WriteInt(u8 p[8], u64 x, unsigned long w) {
  switch (w) {
    case 0:
      Write8(p, x);
      break;
    case 1:
      Write16(p, x);
      break;
    case 2:
      Write32(p, x);
      break;
    case 3:
      Write64(p, x);
      break;
    default:
      __builtin_unreachable();
  }
}

static void AddDi(P, u64 x) {
  switch (Eamode(rde)) {
    case XED_MODE_LONG:
      Put64(m->di, Get64(m->di) + x);
      break;
    case XED_MODE_LEGACY:
      Put64(m->di, (Get32(m->di) + x) & 0xffffffff);
      break;
    case XED_MODE_REAL:
      Put16(m->di, Get16(m->di) + x);
      break;
    default:
      __builtin_unreachable();
  }
}

static void AddSi(P, u64 x) {
  switch (Eamode(rde)) {
    case XED_MODE_LONG:
      Put64(m->si, Get64(m->si) + x);
      break;
    case XED_MODE_LEGACY:
      Put64(m->si, (Get32(m->si) + x) & 0xffffffff);
      break;
    case XED_MODE_REAL:
      Put16(m->si, Get16(m->si) + x);
      break;
    default:
      __builtin_unreachable();
  }
}

static u64 ReadCx(P) {
  switch (Eamode(rde)) {
    case XED_MODE_LONG:
      return Get64(m->cx);
    case XED_MODE_LEGACY:
      return Get32(m->cx);
    case XED_MODE_REAL:
      return Get16(m->cx);
    default:
      __builtin_unreachable();
  }
}

static u64 SubtractCx(P, u64 x) {
  u64 cx = Get64(m->cx) - x;
  if (Eamode(rde) != XED_MODE_REAL) {
    if (Eamode(rde) == XED_MODE_LEGACY) {
      cx &= 0xffffffff;
    }
    Put64(m->cx, cx);
  } else {
    cx &= 0xffff;
    Put16(m->cx, cx);
  }
  return cx;
}

static void StringOp(P, int op) {
  bool stop;
  unsigned n;
  i64 sgn, v;
  void *p[2];
  u8 s[3][8];
  stop = false;
  n = 1 << RegLog2(rde);
  sgn = GetFlag(m->flags, FLAGS_DF) ? -1 : 1;
  IGNORE_RACES_START();
  atomic_thread_fence(memory_order_acquire);
  do {
    if (Rep(rde) && !ReadCx(A))
      break;
    switch (op) {
      case STRING_CMPS:
        kAlu[ALU_SUB][RegLog2(rde)](
            m, ReadInt(Load(m, AddressSi(A), n, s[2]), RegLog2(rde)),
            ReadInt(Load(m, AddressDi(A), n, s[1]), RegLog2(rde)));
        AddDi(A, sgn * n);
        AddSi(A, sgn * n);
        stop = (Rep(rde) == 2 && GetFlag(m->flags, FLAGS_ZF)) ||
               (Rep(rde) == 3 && !GetFlag(m->flags, FLAGS_ZF));
        break;
      case STRING_MOVS:
        memmove(BeginStore(m, (v = AddressDi(A)), n, p, s[0]),
                Load(m, AddressSi(A), n, s[1]), n);
        AddDi(A, sgn * n);
        AddSi(A, sgn * n);
        EndStore(m, v, n, p, s[0]);
        break;
      case STRING_STOS:
        memmove(BeginStore(m, (v = AddressDi(A)), n, p, s[0]), m->ax, n);
        AddDi(A, sgn * n);
        EndStore(m, v, n, p, s[0]);
        break;
      case STRING_LODS:
        memmove(m->ax, Load(m, AddressSi(A), n, s[1]), n);
        AddSi(A, sgn * n);
        break;
      case STRING_SCAS:
        kAlu[ALU_SUB][RegLog2(rde)](
            m, ReadInt(Load(m, AddressDi(A), n, s[1]), RegLog2(rde)),
            ReadInt(m->ax, RegLog2(rde)));
        AddDi(A, sgn * n);
        stop = (Rep(rde) == 2 && GetFlag(m->flags, FLAGS_ZF)) ||
               (Rep(rde) == 3 && !GetFlag(m->flags, FLAGS_ZF));
        break;
#ifndef DISABLE_METAL
      case STRING_OUTS:
        OpOut(m, Get16(m->dx),
              ReadInt(Load(m, AddressSi(A), n, s[1]), RegLog2(rde)));
        AddSi(A, sgn * n);
        break;
      case STRING_INS:
        WriteInt((u8 *)BeginStore(m, (v = AddressDi(A)), n, p, s[0]),
                 OpIn(m, Get16(m->dx)), RegLog2(rde));
        AddDi(A, sgn * n);
        EndStore(m, v, n, p, s[0]);
        break;
#endif /* DISABLE_METAL */
      default:
        Abort();
    }
    if (Rep(rde)) {
      SubtractCx(A, 1);
    } else {
      break;
    }
  } while (!stop);
  atomic_thread_fence(memory_order_release);
  IGNORE_RACES_END();
}

#define kRepMask (00000300000000000000000ull)

// returns number of bytes that can be accessed at the guest address in
// register di or si, before crossing a page or (in real mode) wrapping
static long GetRoom(P, u64 actual, u8 reg[8]) {
  long room = 4096 - (actual & 4095);
  if (Eamode(rde) == XED_MODE_REAL) {
    room = MIN(room, 65536 - Get16(reg));
  }
  return room;
}

// performs a single iteration of a rep string instruction, which is
// used when an element straddles a page boundary
static void StringOne(P, int op) {
  StringOp(m, rde & ~kRepMask, disp, uimm0, op);
  SubtractCx(A, 1);
}

// copies elements in ascending order, where overlapping copies need to
// behave as though each element were read and written one at a time
static void CopyForward(u8 *d, const u8 *s, long k, long n) {
  long i;
  if (d <= s || d >= s + k * n) {
    memmove(d, s, k * n);
  } else if (n == 1) {
    for (i = 0; i < k; ++i) {
      d[i] = s[i];
    }
  } else {
    for (i = 0; i < k; ++i) {
      memmove(d + i * n, s + i * n, n);
    }
  }
}

// rep movs{b,w,d,q} with the direction flag clear
static void RepMovsForward(P) {
  u8 *direal, *sireal;
  u64 diactual, siactual, cx;
  long k, n;
  n = 1 << RegLog2(rde);
  if (!(cx = ReadCx(A)))
    return;
  SetWriteAddr(m, AddressDi(A), cx * n);
  SetReadAddr(m, AddressSi(A), cx * n);
  IGNORE_RACES_START();
  atomic_thread_fence(memory_order_acquire);
  do {
    diactual = AddressDi(A);
    siactual = AddressSi(A);
    k = MIN(GetRoom(A, diactual, m->di), GetRoom(A, siactual, m->si)) / n;
    if (!k) {
      StringOne(A, STRING_MOVS);
    } else {
      k = MIN(cx, (u64)k);
      direal = ResolveAddress(m, diactual);
      sireal = ResolveAddress(m, siactual);
      if (!IsRomAddress(m, direal)) {
        CopyForward(direal, sireal, k, n);
      }
      AddDi(A, k * n);
      AddSi(A, k * n);
      SubtractCx(A, k);
    }
  } while ((cx = ReadCx(A)));
  atomic_thread_fence(memory_order_release);
  IGNORE_RACES_END();
}

// rep movsb with the direction flag set
static void RepMovsbBackward(P) {
  u8 *direal, *sireal;
  u64 diactual, siactual, cx;
  u16 dilow, silow;
  long diremain, siremain, i, n;
  if ((cx = ReadCx(A))) {
    diactual = AddressDi(A);
    siactual = AddressSi(A);
    SetWriteAddr(m, diactual - cx + 1, cx);
    SetReadAddr(m, siactual - cx + 1, cx);
    IGNORE_RACES_START();
    atomic_thread_fence(memory_order_acquire);
    do {
      direal = ResolveAddress(m, diactual);
      sireal = ResolveAddress(m, siactual);
      dilow = Get16(m->di);
      silow = Get16(m->si);
      diremain = (diactual & 4095) + 1;
      diremain = MIN(diremain, (long)dilow + 1);
      siremain = (siactual & 4095) + 1;
      siremain = MIN(siremain, (long)silow + 1);
      n = MIN(cx, MIN(diremain, siremain));
      if (!IsRomAddress(m, direal)) {
        for (i = 0; i < n; ++i) {
          direal[-i] = sireal[-i];
        }
      }
      AddDi(A, -n);
      AddSi(A, -n);
      cx = SubtractCx(A, n);
      if (cx) {
        diactual = AddressDi(A);
        siactual = AddressSi(A);
      }
    } while (cx);
    atomic_thread_fence(memory_order_release);
    IGNORE_RACES_END();
  }
}

// rep stos{b,w,d,q} with the direction flag clear
static void RepStosForward(P) {
  u8 *direal;
  u64 diactual, cx, x;
  long i, k, n;
  n = 1 << RegLog2(rde);
  x = Get64(m->ax);
  if (!(cx = ReadCx(A)))
    return;
  SetWriteAddr(m, AddressDi(A), cx * n);
  IGNORE_RACES_START();
  do {
    diactual = AddressDi(A);
    if (!(k = GetRoom(A, diactual, m->di) / n)) {
      StringOne(A, STRING_STOS);
    } else {
      k = MIN(cx, (u64)k);
      direal = ResolveAddress(m, diactual);
      if (!IsRomAddress(m, direal)) {
        switch (n) {
          case 1:
            memset(direal, x, k);
            break;
          case 2:
            for (i = 0; i < k; ++i)
              Write16(direal + i * 2, x);
            break;
          case 4:
            for (i = 0; i < k; ++i)
              Write32(direal + i * 4, x);
            break;
          default:
            for (i = 0; i < k; ++i)
              Write64(direal + i * 8, x);
            break;
        }
      }
      AddDi(A, k * n);
      SubtractCx(A, k);
    }
  } while ((cx = ReadCx(A)));
  atomic_thread_fence(memory_order_release);
  IGNORE_RACES_END();
}

void OpMovs(P) {
  if (Rep(rde) && !GetFlag(m->flags, FLAGS_DF)) {
    RepMovsForward(A);
  } else {
    StringOp(A, STRING_MOVS);
  }
}

void OpCmps(P) {
  StringOp(A, STRING_CMPS);
}

void OpStos(P) {
  if (Rep(rde) && !GetFlag(m->flags, FLAGS_DF)) {
    RepStosForward(A);
  } else {
    StringOp(A, STRING_STOS);
  }
}

void OpLods(P) {
  StringOp(A, STRING_LODS);
}

void OpScas(P) {
  StringOp(A, STRING_SCAS);
}

void OpIns(P) {
  StringOp(A, STRING_INS);
}

void OpOuts(P) {
  StringOp(A, STRING_OUTS);
}

void OpMovsb(P) {
  if (Rep(rde) && GetFlag(m->flags, FLAGS_DF)) {
    RepMovsbBackward(A);
  } else {
    OpMovs(A);
  }
}

void OpStosb(P) {
  OpStos(A);
}
