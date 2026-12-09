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
void SetMxcsr(struct Machine *m, u32 mxcsr) {
  int mode;
  m->mxcsr = mxcsr;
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
