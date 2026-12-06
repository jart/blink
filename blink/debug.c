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
#include "blink/debug.h"
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "blink/assert.h"
#include "blink/builtin.h"
#include "blink/bus.h"
#include "blink/dis.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/loader.h"
#include "blink/log.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/map.h"
#include "blink/overlays.h"
#include "blink/stats.h"
#include "blink/thread.h"
#include "blink/tsan.h"
#include "blink/unwind.h"
#include "blink/util.h"
#include "blink/x86.h"

#ifdef HAVE_SCHED_H
#include <sched.h>
#endif

#if defined(HAVE_LIBUNWIND) && !defined(MUSL_CROSS_MAKE)
#define UNW_LOCAL_ONLY
#ifdef __x86_64__
#include <libunwind-x86_64.h>
#else
#include <libunwind.h>
#endif
#endif

#define FAKE_WORD 0x6660666066660666

#define MAX_BACKTRACE_LINES 64

#define APPEND(...) o += snprintf(b + o, o > n ? 0 : n - o, __VA_ARGS__)

_Thread_local static jmp_buf g_busted;

const char *GetBlinkBacktrace(void) {
#if defined(HAVE_LIBUNWIND) && !defined(MUSL_CROSS_MAKE)
  _Thread_local static char b[2048];
  int o = 0;
  char sym[256];
  int n = sizeof(b);
  unw_cursor_t cursor;
  unw_context_t context;
  unw_word_t offset, pc;
  unw_getcontext(&context);
  unw_init_local(&cursor, &context);
  APPEND("blink backtrace");
  while (unw_step(&cursor) > 0) {
    unw_get_reg(&cursor, UNW_REG_IP, &pc);
    if (!pc)
      break;
    APPEND("\n\t%lx ", pc);
    if (unw_get_proc_name(&cursor, sym, sizeof(sym), &offset) == 0) {
      APPEND("%s+%ld", sym, offset);
    } else {
      APPEND("<unknown>");
    }
  }
  return b;
#else
  return "<blink backtrace unavailable>";
#endif
}

static void OnBusted(int sig) {
  longjmp(g_busted, sig);
}

static i64 ReadWord(int mode, u8 *p) {
  switch (mode) {
    default:
    case XED_MODE_LONG:
      return Load64Unlocked(p);
    case XED_MODE_LEGACY:
      return Load32(p);
    case XED_MODE_REAL:
      return Load16(p);
  }
}

i64 ReadWordSafely(int mode, u8 *p) {
  i64 res;
  sigset_t oldss, newss;
  struct sigaction newsa, oldsa[2];
  newsa.sa_flags = 0;
  newsa.sa_handler = OnBusted;
  sigemptyset(&newsa.sa_mask);
  sigemptyset(&newss);
  sigaddset(&newss, SIGBUS);
  sigaddset(&newss, SIGSEGV);
  sigaction(SIGBUS, &newsa, oldsa + 0);
  sigaction(SIGSEGV, &newsa, oldsa + 1);
  pthread_sigmask(SIG_UNBLOCK, &newss, &oldss);
  if (!setjmp(g_busted)) {
    res = ReadWord(mode, p);
  } else {
    res = FAKE_WORD >> ((8 - (2 << mode)) * 8);
  }
  pthread_sigmask(SIG_SETMASK, &oldss, 0);
  sigaction(SIGSEGV, oldsa + 1, 0);
  sigaction(SIGBUS, oldsa + 0, 0);
  return res;
}

#ifndef DISABLE_BACKTRACE
static bool ReadGuestSafely(void *ctx, i64 addr, void *buf, size_t n) {
  volatile bool ok;
  sigset_t oldss, newss;
  struct sigaction newsa, oldsa[2];
  newsa.sa_flags = 0;
  newsa.sa_handler = OnBusted;
  sigemptyset(&newsa.sa_mask);
  sigemptyset(&newss);
  sigaddset(&newss, SIGBUS);
  sigaddset(&newss, SIGSEGV);
  sigaction(SIGBUS, &newsa, oldsa + 0);
  sigaction(SIGSEGV, &newsa, oldsa + 1);
  pthread_sigmask(SIG_UNBLOCK, &newss, &oldss);
  if (!setjmp(g_busted)) {
    ok = UnwindCopyFromGuest((struct Machine *)ctx, addr, buf, n);
  } else {
    ok = false;
  }
  pthread_sigmask(SIG_SETMASK, &oldss, 0);
  sigaction(SIGSEGV, oldsa + 1, 0);
  sigaction(SIGBUS, oldsa + 0, 0);
  return ok;
}

static int AppendDwarfBacktrace(struct Machine *m, char *b, int o, int n) {
  int i, rc;
  long sym;
  bool precise;
  i64 sp, bp, rp;
  struct Dis *d;
  struct UnwindRegs regs;
  struct UnwindFrame frame;
  d = m->system->dis;
  precise = true;
  UnwindGetMachineRegs(m, &regs);
  for (i = 0; i < MAX_BACKTRACE_LINES; ++i) {
    if (i)
      APPEND("\n\t");
    rp = regs.r[UNWIND_RIP];
    sp = regs.r[UNWIND_RSP];
    bp = regs.r[UNWIND_RBP];
    sym = DisFindSym(d, precise ? rp : rp - 1);
    rc = UnwindStep(d, &regs, &precise, ReadGuestSafely, m, &frame);
    if (frame.trampoline)
      sym = DisFindSym(d, rp);
    APPEND("%012" PRIx64 " %012" PRIx64 " %s", frame.cfa ? frame.cfa : bp, rp,
           sym != -1 ? d->syms.p[sym].name : "UNKNOWN");
    if (sym != -1 && rp != d->syms.p[sym].addr) {
      APPEND("+%#" PRIx64 "", rp - d->syms.p[sym].addr);
    }
    if (frame.cfa > sp && frame.cfa - sp <= 0x10000) {
      APPEND(" %" PRId64 " bytes", frame.cfa - sp);
    }
    if (rc == kUnwindSignal) {
      APPEND(" [SIGNAL]");
    } else if (rc == kUnwindError) {
      APPEND(" [UNWIND FAILED]");
    }
    if (rc <= 0)
      break;
  }
  return o;
}
#endif

// TODO(jart): This function should be immune to SIGSEGV and SIGBUS.
int GetInstruction(struct Machine *m, i64 pc, struct XedDecodedInst *x) {
  int i, rc, err;
  u8 copy[15], *toil, *addr;
  BEGIN_NO_PAGE_FAULTS;
  if ((addr = SpyAddress(m, pc))) {
    if ((i = 4096 - (pc & 4095)) >= 15) {
      if (!DecodeInstruction(x, addr, 15, m->mode.omode)) {
        rc = 0;
      } else {
        rc = kMachineDecodeError;
      }
    } else if ((toil = SpyAddress(m, pc + i))) {
      memcpy(copy, addr, i);
      memcpy(copy + i, toil, 15 - i);
      if (!DecodeInstruction(x, copy, 15, m->mode.omode)) {
        rc = 0;
      } else {
        rc = kMachineDecodeError;
      }
    } else if (!(err = DecodeInstruction(x, addr, i, m->mode.omode))) {
      rc = 0;
    } else if (err == XED_ERROR_BUFFER_TOO_SHORT) {
      rc = kMachineSegmentationFault;
    } else {
      rc = kMachineDecodeError;
    }
  } else {
    memset(x, 0, sizeof(*x));
    rc = kMachineSegmentationFault;
  }
  END_NO_PAGE_FAULTS;
  return rc;
}

const char *DescribeCpuFlags(int flags) {
  _Thread_local static char b[7];
  b[0] = (flags & OF) ? 'O' : '.';
  b[1] = (flags & SF) ? 'S' : '.';
  b[2] = (flags & ZF) ? 'Z' : '.';
  b[3] = (flags & AF) ? 'A' : '.';
  b[4] = (flags & PF) ? 'P' : '.';
  b[5] = (flags & CF) ? 'C' : '.';
  return b;
}

const char *DescribeOp(struct Machine *m, i64 pc) {
  _Thread_local static char b[256];
  int e, i, k, o = 0, n = sizeof(b);
  struct Dis d = {true};
  if (!(e = GetInstruction(m, pc, d.xedd))) {
#ifndef DISABLE_DISASSEMBLER
    char spec[64];
    o = DisInst(&d, b, DisSpec(d.xedd, spec)) - b;
#else
    APPEND(".byte");
#endif
  }
  if (e != kMachineSegmentationFault) {
    k = MAX(8, d.xedd->length);
    for (i = 0; i < k; ++i) {
      APPEND(" %02x", d.xedd->bytes[i]);
    }
  } else {
    APPEND("segfault");
  }
#ifndef DISABLE_DISASSEMBLER
  DisFree(&d);
#endif
  return b;
}

void PrintFds(struct Fds *fds) {
  struct Dll *e;
  LOGF("%-8s %-8s", "fildes", "oflags");
  for (e = dll_first(fds->list); e; e = dll_next(fds->list, e)) {
    LOGF("%-8d %-8x", FD_CONTAINER(e)->fildes, FD_CONTAINER(e)->oflags);
  }
}

const char *GetBacktrace(struct Machine *m) {
  _Thread_local static char b[16384];
  int o = 0;
  int n = sizeof(b);
#ifndef DISABLE_BACKTRACE
  struct Dis dis = {true};
  u8 *r;
  int i;
  i64 sym, sp, bp, rp;
  char kAlignmentMask[] = {3, 3, 15};
#endif

  if (!m)
    return "<machine state unavailable>";

  BEGIN_NO_PAGE_FAULTS;

#ifndef DISABLE_BACKTRACE
  if (!m->system->dis) {
    m->system->dis = &dis;
    LoadDebugSymbols(m->system);
  }
#endif

  APPEND(" PC %" PRIx64 " %s\n\t"
         " AX %016" PRIx64 " "
         " CX %016" PRIx64 " "
         " DX %016" PRIx64 " "
         " BX %016" PRIx64 "\n\t"
         " SP %016" PRIx64 " "
         " BP %016" PRIx64 " "
         " SI %016" PRIx64 " "
         " DI %016" PRIx64 "\n\t"
         " R8 %016" PRIx64 " "
         " R9 %016" PRIx64 " "
         "R10 %016" PRIx64 " "
         "R11 %016" PRIx64 "\n\t"
         "R12 %016" PRIx64 " "
         "R13 %016" PRIx64 " "
         "R14 %016" PRIx64 " "
         "R15 %016" PRIx64 "\n\t"
         " FS %016" PRIx64 " "
         " GS %016" PRIx64 " "
         "OPS %-16ld "
         "FLG %s\n\t"
         "%s\n\t",
         m->cs.base + MaskAddress(m->mode.omode, m->ip),
         DescribeOp(m, GetPc(m)), Get64(m->ax), Get64(m->cx), Get64(m->dx),
         Get64(m->bx), Get64(m->sp), Get64(m->bp), Get64(m->si), Get64(m->di),
         Get64(m->r8), Get64(m->r9), Get64(m->r10), Get64(m->r11),
         Get64(m->r12), Get64(m->r13), Get64(m->r14), Get64(m->r15), m->fs.base,
         m->gs.base, GET_COUNTER(instructions_decoded),
         DescribeCpuFlags(m->flags), g_progname);

#ifndef DISABLE_BACKTRACE
  rp = m->ip;
  bp = Get64(m->bp);
  sp = Get64(m->sp);
  if (m->mode.omode == XED_MODE_LONG) {
    o = AppendDwarfBacktrace(m, b, o, n);
    i = MAX_BACKTRACE_LINES;  // skip legacy frame pointer walk below
  } else {
    i = 0;
  }
  for (; i < MAX_BACKTRACE_LINES;) {
    if (i)
      APPEND("\n\t");
    sym = DisFindSym(m->system->dis, rp);
    APPEND("%012" PRIx64 " %012" PRIx64 " %s", m->ss.base + bp, rp,
           sym != -1 ? m->system->dis->syms.p[sym].name : "UNKNOWN");
    if (sym != -1 && rp != m->system->dis->syms.p[sym].addr) {
      APPEND("+%#" PRIx64 "", rp - m->system->dis->syms.p[sym].addr);
    }
    if (!bp)
      break;
    if (bp < sp) {
      APPEND(" [STRAY]");
    } else if (bp - sp <= 0x1000) {
      APPEND(" %" PRId64 " bytes", bp - sp);
    }
    if (bp & kAlignmentMask[m->mode.omode] && i) {
      APPEND(" [MISALIGN]");
    }
    ++i;
    if (((m->ss.base + bp) & 0xfff) > 0xff0)
      break;
    if (!(r = SpyAddress(m, m->ss.base + bp))) {
      APPEND(" [CORRUPT FRAME POINTER]");
      break;
    }
    sp = bp;
    bp = ReadWordSafely(m->mode.omode, r + 0);
    rp = ReadWordSafely(m->mode.omode, r + 8);
  }
  if (m->system->dis == &dis) {
    DisFree(&dis);
    m->system->dis = 0;
  }
#endif

  END_NO_PAGE_FAULTS;
  return b;
}

bool CheckMemoryInvariants(struct System *s) {
  // TODO(jart): rewrite our memory accounting code
  return true;
}
