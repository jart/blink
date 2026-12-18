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
#include <stdlib.h>
#include <string.h>
#include "assert.h"
#include "endian.h"
#include "machine.h"

#define INTEL         "GenuineIntel"
#define BLINK         "GenuineBlink"
#define LINUX_        "Linux\0\0\0\0\0\0\0"
#define FREEBSD_      "FreeBSD\0\0\0\0\0\0"
#define NETBSD_       "NetBSD\0\0\0\0\0\0"
#define OPENBSD_      "OpenBSD\0\0\0\0\0"
#define DRAGONFLYBSD_ "DragonFlyBSD"
#define XNU_          "XNU\0\0\0\0\0\0\0\0\0"
#define WINDOWS_      "Windows\0\0\0\0\0"
#define CYGWIN_       "Cygwin\0\0\0\0\0\0"
#define HAIKU_        "Haiku\0\0\0\0\0\0\0"
#define UNKNOWN_      "Unknown\0\0\0\0\0\0"

#ifdef __COSMOPOLITAN__
#define OS                  \
  (IsLinux()     ? LINUX_   \
   : IsFreebsd() ? FREEBSD_ \
   : IsNetbsd()  ? NETBSD_  \
   : IsOpenbsd() ? OPENBSD_ \
   : IsXnu()     ? XNU_     \
   : IsWindows() ? WINDOWS_ \
                 : UNKNOWN_)
#elif defined(__linux)
#define OS LINUX_
#elif defined(__FreeBSD__)
#define OS FREEBSD_
#elif defined(__NetBSD__)
#define OS NETBSD_
#elif defined(__OpenBSD__)
#define OS OPENBSD_
#elif defined(__DragonFly__)
#define OS DRAGONFLYBSD_
#elif defined(__APPLE__)
#define OS XNU_
#elif defined(__CYGWIN__)
#define OS CYGWIN_
#elif defined(__HAIKU__)
#define OS HAIKU_
#else
#define OS UNKNOWN_
#endif

#define X86_64_  "x86_64\0\0\0\0\0\0"
#define I386_    "i386\0\0\0\0\0\0\0\0"
#define AARCH64_ "aarch64\0\0\0\0\0"
#define ARM_     "arm\0\0\0\0\0\0\0\0\0"
#define PPC64_   "ppc64\0\0\0\0\0\0\0"
#define PPC64LE_ "ppc64le\0\0\0\0\0"
#define PPC_     "ppc\0\0\0\0\0\0\0\0\0"
#define S390X_   "s390x\0\0\0\0\0\0\0"
#define RISCV64_ "riscv64\0\0\0\0\0"
#define RISCV32_ "riscv32\0\0\0\0\0"

#if defined(__x86_64__)
#define ARCH_NAME X86_64_
#elif defined(__i386__)
#define ARCH_NAME I386_
#elif defined(__aarch64__)
#define ARCH_NAME AARCH64_
#elif defined(__ARMEL__)
#define ARCH_NAME ARM_
#elif defined(__powerpc64__) && defined(__LITTLE_ENDIAN__)
#define ARCH_NAME PPC64LE_
#elif defined(__powerpc64__)
#define ARCH_NAME PPC64_
#elif defined(__powerpc__)
#define ARCH_NAME PPC_
#elif defined(__s390x__)
#define ARCH_NAME S390X_
#elif defined(__riscv) && __riscv_xlen == 64
#define ARCH_NAME RISCV64_
#elif defined(__riscv) && __riscv_xlen == 32
#define ARCH_NAME RISCV32_
#else
#define ARCH_NAME UNKNOWN_
#endif

#define FEATURE_FPU      (1u << 0)
#define FEATURE_MMX      (1u << 1)
#define FEATURE_SSE3     (1u << 2)
#define FEATURE_SSSE3    (1u << 3)
#define FEATURE_SSE4_1   (1u << 4)
#define FEATURE_SSE4_2   (1u << 5)
#define FEATURE_CLMUL    (1u << 6)
#define FEATURE_AVX      (1u << 7)
#define FEATURE_AVX2     (1u << 8)
#define FEATURE_FMA      (1u << 9)
#define FEATURE_ERMS     (1u << 10)
#define FEATURE_POPCNT   (1u << 11)
#define FEATURE_RDPID    (1u << 12)
#define FEATURE_RDRND    (1u << 13)
#define FEATURE_RDSEED   (1u << 14)
#define FEATURE_BMI2     (1u << 15)
#define FEATURE_ADX      (1u << 16)
#define FEATURE_FSGSBASE (1u << 17)
#define FEATURE_RDTSCP   (1u << 18)
#define FEATURE_XSAVE    (1u << 19)
#define FEATURE_FXSAVE   (1u << 20)
#define FEATURE_OSXSAVE  (1u << 21)
#define FEATURE_MOVBE    (1u << 22)
#define FEATURE_INVTSC   (1u << 23)
#define FEATURE_F16C     (1u << 24)
#define FEATURE_BMI      (1u << 25)
#define FEATURE_LZCNT    (1u << 26)

#define ENABLE(FEATURE) !(g_features_disabled & FEATURE_##FEATURE)

static unsigned g_features_disabled;

void OpCpuid(P) {
  u32 ax, bx, cx, dx, jit;
  if (m->trapcpuid) {
    ThrowSegmentationFault(m, 0);
  }
  ax = bx = cx = dx = 0;
  switch (Get32(m->ax)) {
    case 0:
      ax = 0xd;
      goto vendor;
    case 0x80000000:
      ax = 0x80000001;
    vendor:
      // glibc binaries won't run unless we report blink as a
      // modern linux kernel on top of genuine intel hardware
      bx = Read32((const u8 *)INTEL + 0);
      dx = Read32((const u8 *)INTEL + 4);
      cx = Read32((const u8 *)INTEL + 8);
      break;
    case 0x40000000:
      bx = Read32((const u8 *)BLINK + 0);
      cx = Read32((const u8 *)BLINK + 4);
      dx = Read32((const u8 *)BLINK + 8);
      break;
    case 0x40031337:
      bx = Read32((const u8 *)OS + 0);
      cx = Read32((const u8 *)OS + 4);
      dx = Read32((const u8 *)OS + 8);
      break;
    case 0x40031338:
      bx = Read32((const u8 *)ARCH_NAME + 0);
      cx = Read32((const u8 *)ARCH_NAME + 4);
      dx = Read32((const u8 *)ARCH_NAME + 8);
      break;
    case 1:
      cx |= ENABLE(SSE3) << 0;
      cx |= ENABLE(CLMUL) << 1;
      cx |= ENABLE(SSSE3) << 9;
      cx |= ENABLE(XSAVE) << 26;
      cx |= ENABLE(OSXSAVE) << 27;
#ifndef DISABLE_AVX
      cx |= ENABLE(AVX) << 28;
      cx |= ENABLE(FMA) << 12;
#endif
      cx |= ENABLE(POPCNT) << 23;
      cx |= ENABLE(RDRND) << 30;
      cx |= 0 << 25;   // aes
      cx |= 1 << 13;   // cmpxchg16b
      cx |= 1u << 31;  // hypervisor
      dx |= 1 << 4;    // tsc
      dx |= 1 << 6;    // pae
      dx |= 1 << 8;    // cmpxchg8b
      dx |= 1 << 15;   // cmov
      dx |= 1 << 19;   // clflush
      dx |= ENABLE(MMX) << 23;
      dx |= 1 << 24;  // fxsave
      dx |= 1 << 25;  // sse
      dx |= 1 << 26;  // sse2
      cx |= ENABLE(SSE4_1) << 19;
      cx |= ENABLE(SSE4_2) << 20;
#ifndef DISABLE_X87
      dx |= ENABLE(FPU) << 0;
#endif
      cx |= ENABLE(MOVBE) << 22;
      cx |= ENABLE(F16C) << 29;
      break;
    case 2:  // Cache and TLB information
      ax = 0x76035a01;
      bx = 0x00f0b0ff;
      cx = 0x00000000;
      dx = 0x00ca0000;
      break;
    case 7:
      switch (Get32(m->cx)) {
        case 0:
          bx |= 1 << 0;  // fsgsbase
#ifndef DISABLE_AVX
          bx |= ENABLE(AVX2) << 5;
#endif
          bx |= ENABLE(ERMS) << 9;
          bx |= ENABLE(RDSEED) << 18;
          cx |= ENABLE(RDPID) << 22;
          bx |= ENABLE(BMI) << 3;
#ifndef DISABLE_AVX
          bx |= ENABLE(BMI2) << 8;
          bx |= ENABLE(ADX) << 19;
#endif
          break;
        default:
          break;
      }
      break;
    case 0x80000001:
      jit = !IsJitDisabled(&m->system->jit);
      cx |= 1 << 0;     // lahf
      cx |= ENABLE(LZCNT) << 5;
      cx |= jit << 31;  // jit
      dx |= ENABLE(FPU) << 0;
      dx |= 1 << 8;   // cmpxchg8b
      dx |= 1 << 11;  // syscall
      dx |= 1 << 15;  // cmov
      dx |= 1 << 20;  // nx
      dx |= ENABLE(MMX) << 23;
      dx |= ENABLE(FXSAVE) << 24;
      dx |= ENABLE(RDTSCP) << 27;
      dx |= 1 << 29;  // long
      break;
    case 0xd:  // xsave state components
      switch (Get32(m->cx)) {
        case 0:
          ax = 7;    // x87, sse, and avx state are supported
          bx = 832;  // size of xsave area for enabled components
          cx = 832;  // size of xsave area for all components
          break;
        case 2:      // avx state component
          ax = 256;  // size
          bx = 576;  // offset
          break;
        default:
          break;
      }
      break;
    case 0x80000007:
      dx |= ENABLE(INVTSC) << 8;  // invtsc
      break;
    case 4:  // cpu cache information
      // - Level 1 data 8-way 32,768 byte cache w/ 64 sets of 64 byte
      //   lines shared across 2 threads
      // - Level 1 code 8-way 32,768 byte cache w/ 64 sets of 64 byte
      //   lines shared across 2 threads
      // - Level 2 8-way 262,144 byte cache w/ 512 sets of 64 byte lines
      //   shared across 2 threads
      // - Level 3 complexly-indexed 16-way 8,388,608 byte cache w/ 8,192
      //   sets of 64 byte lines shared across 16 threads
      switch (Get32(m->cx)) {
        case 0:
          ax = 0x1c004121;
          bx = 0x01c0003f;
          cx = 0x0000003f;
          dx = 0x00000000;
          break;
        case 1:
          ax = 0x1c004122;
          bx = 0x01c0003f;
          cx = 0x0000003f;
          dx = 0x00000000;
          break;
        case 2:
          ax = 0x1c004143;
          bx = 0x01c0003f;
          cx = 0x000001ff;
          dx = 0x00000000;
          break;
        case 3:
          ax = 0x1c03c163;
          bx = 0x03c0003f;
          cx = 0x00001fff;
          dx = 0x00000006;
          break;
        default:
          break;
      }
      break;
    case 6:  // thermal and power management leaf
      ax = 0x00000077;
      bx = 0x00000002;
      cx = 0x0000000b;
      dx = 0x00000000;
      break;
    default:
      break;
  }
  Put64(m->ax, ax);
  Put64(m->bx, bx);
  Put64(m->cx, cx);
  Put64(m->dx, dx);
}

static unsigned GetFeatureBit(const char *name) {
  if (!strcasecmp(name, "FPU"))
    return FEATURE_FPU;
  if (!strcasecmp(name, "MMX"))
    return FEATURE_MMX;
  if (!strcasecmp(name, "SSE3"))
    return FEATURE_SSE3;
  if (!strcasecmp(name, "SSSE3"))
    return FEATURE_SSSE3;
  if (!strcasecmp(name, "SSE4"))
    return FEATURE_SSE4_1 | FEATURE_SSE4_2;
  if (!strcasecmp(name, "SSE4_1"))
    return FEATURE_SSE4_1;
  if (!strcasecmp(name, "SSE4_2"))
    return FEATURE_SSE4_2;
  if (!strcasecmp(name, "CLMUL"))
    return FEATURE_CLMUL;
  if (!strcasecmp(name, "AVX"))
    return FEATURE_AVX;
  if (!strcasecmp(name, "AVX2"))
    return FEATURE_AVX2;
  if (!strcasecmp(name, "FMA"))
    return FEATURE_FMA;
  if (!strcasecmp(name, "ERMS"))
    return FEATURE_ERMS;
  if (!strcasecmp(name, "POPCNT"))
    return FEATURE_POPCNT;
  if (!strcasecmp(name, "RDPID"))
    return FEATURE_RDPID;
  if (!strcasecmp(name, "RDRND"))
    return FEATURE_RDRND;
  if (!strcasecmp(name, "RDSEED"))
    return FEATURE_RDSEED;
  if (!strcasecmp(name, "BMI"))
    return FEATURE_BMI;
  if (!strcasecmp(name, "BMI2"))
    return FEATURE_BMI2;
  if (!strcasecmp(name, "ADX"))
    return FEATURE_ADX;
  if (!strcasecmp(name, "FSGSBASE"))
    return FEATURE_FSGSBASE;
  if (!strcasecmp(name, "RDTSCP"))
    return FEATURE_RDTSCP;
  if (!strcasecmp(name, "XSAVE"))
    return FEATURE_XSAVE;
  if (!strcasecmp(name, "FXSAVE"))
    return FEATURE_FXSAVE;
  if (!strcasecmp(name, "OSXSAVE"))
    return FEATURE_OSXSAVE;
  if (!strcasecmp(name, "MOVBE"))
    return FEATURE_MOVBE;
  if (!strcasecmp(name, "INVTSC"))
    return FEATURE_INVTSC;
  if (!strcasecmp(name, "F16C"))
    return FEATURE_F16C;
  if (!strcasecmp(name, "LZCNT"))
    return FEATURE_LZCNT;
  return 0;
}

void DisableFeature(const char *name) {
  unsigned bit = GetFeatureBit(name);
  if (!bit) {
    fprintf(stderr, "error: unknown instruction set (valid values are fpu, "
                    "mmx, sse3, ssse3, sse4_1, sse4_2, clmul, avx, avx2, fma, "
                    "erms, popcnt, rdpid rdrnd, rdseed, bmi, bmi2, adx, "
                    "fsgsbase, rdtscp, xsave, fxsave, osxsave, movbe, invtsc, "
                    "f16c, lzcnt)\n");
    exit(1);
  }
  g_features_disabled |= bit;
}
