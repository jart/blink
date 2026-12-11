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
#include <stdio.h>
#include "blink/builtin.h"
#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/jit.h"
#include "blink/machine.h"
#include "blink/modrm.h"
#include "blink/time.h"
#include "blink/x86.h"

// these go through LookupAddress() so they work when paging is enabled
// e.g. a bare metal kernel running in long mode loading its gdt pointer

static void StoreDescriptorTable(P, u16 limit, u64 base) {
  u64 l;
  u8 buf[10];
  size_t n;
  l = ComputeAddress(A);
  Write16(buf, limit);
  if (Mode(rde) == XED_MODE_LONG) {
    Write64(buf + 2, base);
    n = 10;
  } else {
    Write32(buf + 2, base);
    n = 6;
  }
  if (CopyToUserWrite(m, l, buf, n) == -1) {
    ThrowSegmentationFault(m, l);
  }
}

static void LoadDescriptorTable(P, u16 *out_limit, u64 *out_base) {
  u64 l, base;
  u8 buf[10];
  l = ComputeAddress(A);
  // Intel Manual Volume 2A:
  // - "If the operand-size attribute is 16 bits, a 16-bit limit (lower 2
  //   bytes) and a 24-bit base address (third, fourth, and fifth byte) are
  //   loaded."
  // - "In 64-bit mode, the instruction's operand size is fixed at 8 + 2
  //   bytes (an 8-byte base and a 2-byte limit)."
  if (CopyFromUserRead(m, buf, l, Mode(rde) == XED_MODE_LONG ? 10 : 6) == -1) {
    ThrowSegmentationFault(m, l);
  }
  if (Mode(rde) == XED_MODE_LONG) {
    base = Read64(buf + 2);
  } else if (!Osz(rde)) {
    base = Read32(buf + 2);
  } else {
    base = Read32(buf + 2) & 0x00ffffff;
  }
  *out_limit = Read16(buf);
  *out_base = base;
}

static void SgdtMs(P) {
  StoreDescriptorTable(A, m->system->gdt_limit, m->system->gdt_base);
}

static void LgdtMs(P) {
  LoadDescriptorTable(A, &m->system->gdt_limit, &m->system->gdt_base);
}

static void SidtMs(P) {
  StoreDescriptorTable(A, m->system->idt_limit, m->system->idt_base);
}

static void LidtMs(P) {
  LoadDescriptorTable(A, &m->system->idt_limit, &m->system->idt_base);
}

static void Monitor(P) {
}

static void Mwait(P) {
}

static void Swapgs(P) {
}

static void Vmcall(P) {
}

static void Vmlaunch(P) {
}

static void Vmresume(P) {
}

static void Vmxoff(P) {
}

static void InvlpgM(P) {
  i64 virt;
  struct AddrSeg as;
  // if (Cpl(m)) OpUdImpl(m);
  as = LoadEffectiveAddress(A);
  virt = as.seg + as.addr;
  if (Mode(rde) == XED_MODE_LONG &&
      !(-0x800000000000 <= virt && virt < 0x800000000000)) {
    // In 64-bit mode, if the memory address is in non-canonical form,
    // then INVLPG is the same as a NOP. -Quoth Intel §invlpg
    return;
  }
#ifdef HAVE_JIT
  if (!IsJitDisabled(&m->system->jit)) {
    ResetJitPage(&m->system->jit, virt);
  }
#endif
  InvalidateSystem(m->system, true, true);
}

static void Smsw(P, bool ismem) {
  if (ismem) {
    Store16(GetModrmRegisterWordPointerWrite2(A), m->system->cr0);
  } else if (Rexw(rde)) {
    Put64(RegRexbRm(m, rde), m->system->cr0);
  } else if (!Osz(rde)) {
    Put64(RegRexbRm(m, rde), m->system->cr0 & 0xffffffff);
  } else {
    Put16(RegRexbRm(m, rde), m->system->cr0);
  }
}

static void Lmsw(P) {
  // Intel V2A § 3.2:  "Only the low-order 4 bits of the source operand
  // (which contains the PE, MP, EM, and TS flags) are loaded into CR0.
  // The PG, CD, NW, AM, WP, NE, and ET flags of CR0 are not affected.
  // The operand-size attribute has no effect on this instruction."
  m->system->cr0 = (m->system->cr0 & ~(u64)0xf) |
                   (Read16(GetModrmRegisterWordPointerRead2(A)) & 0xf);
}

static void OpXgetbv(P) {
  if (Get32(m->cx)) {
    ThrowProtectionFault(m);
  }
  Put64(m->ax, 7);  // xcr0: x87, sse, and avx state are enabled
  Put64(m->dx, 0);
}

// sldt, str, lldt, ltr, verr, verw
//
// blink doesn't deliver interrupts through the idt in protected or long
// mode, so the ldt and tss contents are never consulted. we simply keep
// the selectors around, so operating systems like cosmo's bare metal
// runtime can load their task register without blink raising #UD.
void Op100(P) {
#ifndef DISABLE_METAL
  bool ismem = !IsModrmRegister(rde);
  switch (ModrmReg(rde)) {
    case 0:  // sldt
    case 1:  // str
      if (Mode(rde) == XED_MODE_REAL) {
        OpUdImpl(m);
      } else {
        u16 sel = ModrmReg(rde) ? m->system->tr : m->system->ldtr;
        if (ismem) {
          Store16(GetModrmRegisterWordPointerWrite2(A), sel);
        } else if (Rexw(rde)) {
          Put64(RegRexbRm(m, rde), sel);
        } else if (!Osz(rde)) {
          Put64(RegRexbRm(m, rde), sel);
        } else {
          Put16(RegRexbRm(m, rde), sel);
        }
      }
      return;
    case 2:  // lldt
    case 3:  // ltr
      if (Mode(rde) == XED_MODE_REAL) {
        OpUdImpl(m);
      } else if (Cpl(m)) {
        ThrowProtectionFault(m);
      } else {
        u16 sel = Read16(GetModrmRegisterWordPointerRead2(A));
        if (ModrmReg(rde) == 3) {
          m->system->tr = sel;
        } else {
          m->system->ldtr = sel;
        }
      }
      return;
    default:
      break;
  }
#endif
  OpUdImpl(m);
}

void Op101(P) {
  bool ismem;
  ismem = !IsModrmRegister(rde);
  if (!ismem && ModrmReg(rde) == 2 && ModrmRm(rde) == 0) {
    OpXgetbv(A);
    return;
  }
  switch (ModrmReg(rde)) {
#ifndef DISABLE_METAL
    case 0:
      if (ismem) {
        SgdtMs(A);
      } else {
        switch (ModrmRm(rde)) {
          case 1:
            Vmcall(A);
            break;
          case 2:
            Vmlaunch(A);
            break;
          case 3:
            Vmresume(A);
            break;
          case 4:
            Vmxoff(A);
            break;
          default:
            OpUdImpl(m);
        }
      }
      break;
    case 1:
      if (ismem) {
        SidtMs(A);
      } else {
        switch (ModrmRm(rde)) {
          case 0:
            Monitor(A);
            break;
          case 1:
            Mwait(A);
            break;
          default:
            OpUdImpl(m);
        }
      }
      break;
    case 2:
      if (ismem) {
        LgdtMs(A);
      } else {
        OpUdImpl(m);
      }
      break;
    case 3:
      if (ismem) {
        LidtMs(A);
      } else {
        OpUdImpl(m);
      }
      break;
    case 4:
      Smsw(A, ismem);
      break;
    case 6:
      Lmsw(A);
      break;
#endif
    case 7:
      if (ismem) {
#ifndef DISABLE_METAL
        InvlpgM(A);
#else
        OpUdImpl(m);
#endif
      } else {
        switch (ModrmRm(rde)) {
          case 0:
            Swapgs(A);
            break;
          case 1:
            OpRdtscp(A);
            break;
          default:
            OpUdImpl(m);
        }
      }
      break;
    default:
      OpUdImpl(m);
  }
}
