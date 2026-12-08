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
#include <poll.h>
#include <string.h>
#include <sys/uio.h>
#include <time.h>
#include "blink/biosrom.h"
#include "blink/debug.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/log.h"
#include "blink/machine.h"
#include "blink/rde.h"
#include "blink/syscall.h"
#include "blink/thread.h"
#include "blink/timespec.h"
#include "blink/vga.h"
#include "blink/uart.h"

#ifndef DISABLE_METAL

static int OpE9Read(struct Machine *m) {
  u8 b;
  struct Fd *fd;
  int fildes = 0;
  struct iovec t = {&b, 1};
  ssize_t (*readv_impl)(int, const struct iovec *, int);
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    readv_impl = fd->cb->readv;
  } else {
    readv_impl = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (readv_impl && readv_impl(fildes, &t, 1) == 1) {
    return b;
  } else {
    return -1;
  }
}

static int OpE9Write(struct Machine *m, u8 b) {
  struct Fd *fd;
  int fildes = 1;
  struct iovec t = {&b, 1};
  ssize_t (*writev_impl)(int, const struct iovec *, int);
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    writev_impl = fd->cb->writev;
  } else {
    writev_impl = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (!writev_impl)
    return -1;
  return writev_impl(fildes, &t, 1);
}

static int OpE9Poll(struct Machine *m) {
  int rc;
  struct Fd *fd;
  int fildes = 0;
  struct pollfd pf;
  int (*poll_impl)(struct pollfd *, nfds_t, int);
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes))) {
    poll_impl = fd->cb->poll;
  } else {
    poll_impl = 0;
  }
  UNLOCK(&m->system->fds.lock);
  if (!poll_impl)
    return -1;
  pf.fd = fildes;
  pf.events = POLLIN | POLLOUT;
  rc = poll_impl(&pf, 1, 20);
  if (rc > 0)
    rc = pf.revents;
  return rc;
}

static int OpSerialIn(struct Machine *m, int r) {
  int p, s;
  switch (r) {
    case UART_DLL:
      if (!m->system->dlab) {
        return OpE9Read(m);
      } else {
        return 1;
      }
    case UART_LSR:
      if ((p = OpE9Poll(m)) == -1)
        return -1;
      s = UART_TTYIDL;
      if (p & POLLIN)
        s |= UART_TTYDA;
      if (p & POLLOUT)
        s |= UART_TTYTXR;
      return s;
    case UART_DLM:
      return -1;
    default:
      return 0;
  }
}

static int OpSerialOut(struct Machine *m, int r, u32 x) {
  switch (r) {
    case UART_DLL:
      if (!m->system->dlab) {
        return OpE9Write(m, x);
      }
      return 0;
    case UART_LCR:
      m->system->dlab = !!(x & UART_DLAB);
      return 0;
    default:
      return -1;
  }
}

#define kPitHz       1193182
#define kTimerPeriod 54925439  // nanoseconds between irq0 at 18.2 hz

static u8 picmask;    // 8259 master interrupt mask (port 0x21)
static u8 picmask2;   // 8259 slave interrupt mask (port 0xA1)
static u8 pitflip;    // 8254 lsb/msb read flip-flop
static u16 pitlatch;  // 8254 counter value being read out
static u8 kbccmd;     // last 8042 keyboard controller command
static u8 port61;     // system control port b
static u8 cmosindex;  // mc146818 register index (port 0x70)
static u8 cmos[128];  // mc146818 non-clock registers
static struct timespec lasttick;
static unsigned tickpoll;

// Resets the machine, e.g. due to ctrl-alt-del or a reboot program.
// The cpu is put back into real mode and resumes at the bios entry
// point at f000:fff0, which in turn boots the boot disk via int 0x19
static void ResetMachine(struct Machine *m) {
  LOGF("machine reset requested by guest");
  m->system->cr0 &= ~(CR0_PE | CR0_PG);
  m->system->idt_base = 0;
  m->system->idt_limit = 0x3ff;
  ResetInstructionCache(m);
  ResetTlb(m);
  SetMachineMode(m, XED_MACHINE_MODE_REAL);
  m->flags = SetFlag(m->flags, FLAGS_IF, false);
  m->flags = SetFlag(m->flags, FLAGS_TF, false);
  m->cs.sel = kBiosSeg;
  m->cs.base = kBiosBase;
  m->ip = kBiosEntry - kBiosBase;
  m->oplen = 0;
  if (m->system->onlongbranch) {
    m->system->onlongbranch(m);
  }
}

static u16 GetPitCounter(void) {
  struct timespec now = GetTime();
  u64 ticks = (u64)now.tv_sec * kPitHz + (u64)now.tv_nsec * kPitHz / 1000000000;
  return 0xFFFF - (u16)ticks;
}

static int OpPitIn(void) {
  if (!pitflip)
    pitlatch = GetPitCounter();
  pitflip ^= 1;
  return pitflip ? pitlatch & 255 : pitlatch >> 8;
}

static u8 ToBcd(unsigned x) {
  return (x / 10 % 10) << 4 | x % 10;
}

static int OpCmosIn(void) {
  struct tm tm;
  struct timespec now = GetTime();
  time_t t = now.tv_sec;
  if (!gmtime_r(&t, &tm))
    return 0;
  switch (cmosindex) {
    case 0x00:
      return ToBcd(tm.tm_sec);
    case 0x02:
      return ToBcd(tm.tm_min);
    case 0x04:
      return ToBcd(tm.tm_hour);
    case 0x06:
      return ToBcd(tm.tm_wday + 1);
    case 0x07:
      return ToBcd(tm.tm_mday);
    case 0x08:
      return ToBcd(tm.tm_mon + 1);
    case 0x09:
      return ToBcd(tm.tm_year % 100);
    case 0x32:
      return ToBcd(19 + tm.tm_year / 100);
    case 0x0A:
      return 0x26;  // 32.768 khz time base, 1024 hz rate, no update
    case 0x0B:
      return 0x02;  // 24 hour bcd mode
    case 0x0C:
      return 0x00;
    case 0x0D:
      return 0x80;  // battery good
    case 0x15:
      return 640 & 255;  // base memory in kb
    case 0x16:
      return 640 >> 8;
    case 0x17:
    case 0x30:
      return ((kRealSize - 0x100000) / 1024) & 255;  // extended memory
    case 0x18:
    case 0x31:
      return ((kRealSize - 0x100000) / 1024) >> 8;
    default:
      return cmos[cmosindex];
  }
}

// Delivers an 18.2 Hz timer interrupt (irq0 → int 0x08) to real mode
// code. This should be called between instructions. It's cheap enough
// to be called after every instruction since it only checks the clock
// occasionally.
void PollTimerInterrupt(struct Machine *m) {
  u8 *ivt;
  u16 sp, sel, off;
  struct timespec now;
  if (++tickpoll & 1023)
    return;
  if (!m->metal || m->mode.genmode != XED_GEN_MODE_REAL ||
      !GetFlag(m->flags, FLAGS_IF) || (picmask & 1))
    return;
  // like real hardware, don't interrupt the instruction following one
  // that changes %ss (since %sp is almost certainly being changed next)
  // or that enables interrupts
  if (m->xedd) {
    u64 rde = m->xedd->op.rde;
    switch (Mopcode(rde)) {
      case 0x08E:  // mov %reg,%sreg
        if (ModrmReg(rde) == 2)
          return;
        break;
      case 0x017:  // pop %ss
      case 0x0FB:  // sti
        return;
      default:
        break;
    }
  }
  now = GetTime();
  if (!lasttick.tv_sec) {
    lasttick = now;
    return;
  }
  if (CompareTime(SubtractTime(now, lasttick), FromNanoseconds(kTimerPeriod)) <
      0)
    return;
  lasttick = now;
  if (m->system->idt_base + 8 * 4 + 4 > kRealSize)
    return;
  ivt = m->system->real + m->system->idt_base + 8 * 4;
  off = Read16(ivt);
  sel = Read16(ivt + 2);
  sp = Get16(m->sp);
  sp -= 2;
  Write16(m->system->real + m->ss.base + sp, ExportFlags(m->flags));
  sp -= 2;
  Write16(m->system->real + m->ss.base + sp, m->cs.sel);
  sp -= 2;
  Write16(m->system->real + m->ss.base + sp, m->ip);
  Put16(m->sp, sp);
  m->flags = SetFlag(m->flags, FLAGS_IF, false);
  m->flags = SetFlag(m->flags, FLAGS_TF, false);
  m->cs.sel = sel;
  m->cs.base = (u32)sel << 4;
  m->ip = off;
}

u64 OpIn(struct Machine *m, u16 p) {
  switch (p) {
    case 0xE9:
      return OpE9Read(m);
    case 0x20:  // pic interrupt request register
    case 0xA0:
      return 0;
    case 0x21:
      return picmask;
    case 0xA1:
      return picmask2;
    case 0x40:
    case 0x41:
    case 0x42:
      return OpPitIn();
    case 0x60:
      if (kbccmd == 0xD0) {  // read output port
        kbccmd = 0;
        return 0x03;  // a20 enabled, cpu not in reset
      }
      return 0;
    case 0x61:
      // toggle refresh request & timer 2 output bits since software uses
      // them to implement delay loops
      port61 ^= 0x30;
      return port61;
    case 0x64:
      // input & output buffers empty, system flag set, unless the output
      // port is being read in which case output buffer is full
      return 0x14 | (kbccmd == 0xD0);
    case 0x70:
      return cmosindex;
    case 0x71:
      return OpCmosIn();
    case 0x92:
      return 0x02;  // fast a20 gate is enabled
    case 0xCF9:
      return 0;
    case 0x3F8:
    case 0x3F9:
    case 0x3FA:
    case 0x3FB:
    case 0x3FC:
    case 0x3FD:
    case 0x3FE:
    case 0x3FF:
      return OpSerialIn(m, p - 0x3F8);
    case 0x3C6:
    case 0x3C7:
    case 0x3C8:
    case 0x3C9:
    case 0x3DA:
      return VgaIn(p);
    default:
      return -1;
  }
}

int OpOut(struct Machine *m, u16 p, u32 x) {
  switch (p) {
    case 0xE9:
      return OpE9Write(m, x);
    case 0x20:  // pic end of interrupt
    case 0xA0:
      return 0;
    case 0x21:
      picmask = x;
      return 0;
    case 0xA1:
      picmask2 = x;
      return 0;
    case 0x40:  // pit reload values (the timer rate isn't changeable)
    case 0x41:
    case 0x42:
      return 0;
    case 0x43:
      pitflip = 0;
      return 0;
    case 0x60:
      if (kbccmd == 0xD1 && !(x & 1)) {  // write output port w/ reset low
        kbccmd = 0;
        ResetMachine(m);
      } else {
        kbccmd = 0;
      }
      return 0;
    case 0x61:
      port61 = (port61 & 0x30) | (x & 0x0F);
      return 0;
    case 0x3C6:
    case 0x3C7:
    case 0x3C8:
    case 0x3C9:
      VgaOut(p, x);
      return 0;
    case 0x64:
      kbccmd = x;
      if ((x & 0xF0) == 0xF0 && !(x & 1)) {  // pulse cpu reset line
        kbccmd = 0;
        ResetMachine(m);
      }
      return 0;
    case 0x70:
      cmosindex = x & 0x7F;
      return 0;
    case 0x71:
      if (cmosindex > 0x0D)
        cmos[cmosindex] = x;
      return 0;
    case 0x92:
      if (x & 1)  // fast reset
        ResetMachine(m);
      return 0;
    case 0xCF9:
      if (x & 4)  // reset control register
        ResetMachine(m);
      return 0;
    case 0x3F8:
    case 0x3F9:
    case 0x3FA:
    case 0x3FB:
    case 0x3FC:
    case 0x3FD:
    case 0x3FE:
    case 0x3FF:
      return OpSerialOut(m, p - 0x3F8, x);
    default:
      return -1;
  }
}

#endif /* DISABLE_METAL */
