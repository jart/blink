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
#include <fenv.h>
#include "blink/fpu.h"
#include "blink/machine.h"

// Changes the MXCSR register.
//
// Blink passes SSE and AVX arithmetic along to the host's floating point
// unit, so in order to honor the rounding control bits, we change the
// rounding mode of the host thread too. That's free, since programs only
// rarely change the rounding mode, and each guest thread runs on its own
// host thread. This must be called on the thread that runs the machine.
//
// One caveat is x87 arithmetic, which will round the same way as SSE,
// rather than consulting the rounding control of its own control word.
//
// This also clears the exception flags of the host thread, since they
// are reported to the guest by GetMxcsr().
void SetMxcsr(struct Machine *m, u32 mxcsr) {
  int mode;
  m->mxcsr = mxcsr;
  feclearexcept(FE_ALL_EXCEPT);
  switch ((mxcsr & kMxcsrRc) >> 13) {
#ifdef FE_DOWNWARD
    case 1:
      mode = FE_DOWNWARD;
      break;
#endif
#ifdef FE_UPWARD
    case 2:
      mode = FE_UPWARD;
      break;
#endif
#ifdef FE_TOWARDZERO
    case 3:
      mode = FE_TOWARDZERO;
      break;
#endif
    default:
      mode = FE_TONEAREST;
      break;
  }
  if (fegetround() != mode) {
    fesetround(mode);
  }
}

// Returns the MXCSR register.
//
// Since Blink passes SSE and AVX arithmetic along to the host's floating
// point unit, the host thread accumulates the same sticky exception flags
// that x86 would, e.g. inexact, overflow, etc. We report them to the guest
// whenever it reads MXCSR. This costs nothing per instruction, and it lets
// code like glibc's software fmaf() work, since it uses fetestexcept().
//
// One caveat is x87 arithmetic, whose exceptions will show up here too,
// rather than in the x87 status word. There's also no denormal flag.
u32 GetMxcsr(struct Machine *m) {
  int e;
  u32 mxcsr;
  mxcsr = m->mxcsr;
  e = fetestexcept(FE_ALL_EXCEPT);
#ifdef FE_INVALID
  if (e & FE_INVALID)
    mxcsr |= kMxcsrIe;
#endif
#ifdef FE_DIVBYZERO
  if (e & FE_DIVBYZERO)
    mxcsr |= kMxcsrZe;
#endif
#ifdef FE_OVERFLOW
  if (e & FE_OVERFLOW)
    mxcsr |= kMxcsrOe;
#endif
#ifdef FE_UNDERFLOW
  if (e & FE_UNDERFLOW)
    mxcsr |= kMxcsrUe;
#endif
#ifdef FE_INEXACT
  if (e & FE_INEXACT)
    mxcsr |= kMxcsrPe;
#endif
  return mxcsr;
}
