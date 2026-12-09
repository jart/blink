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
#include "blink/jitdump.h"

#include "blink/builtin.h"

#if defined(HAVE_JIT) && defined(__linux__)
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "blink/dis.h"
#include "blink/loader.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/map.h"
#include "blink/tunables.h"

// Linux Perf JIT Integration
//
// When the BLINK_JITDUMP environment variable is set, Blink tells the
// Linux perf tool about the native code its JIT generates, so profiles
// show the names and machine code of JIT paths instead of hex numbers.
// Two files are written:
//
//   - /tmp/perf-PID.map is a text file with one line per path, which
//     `perf report` reads automatically to name samples.
//
//   - /tmp/jit-PID.dump uses perf's jitdump format, which also includes
//     the generated code, so `perf annotate` can show its assembly.
//
// Usage:
//
//     BLINK_JITDUMP=1 perf record -k mono -g blink prog
//     perf inject --jit -i perf.data -o perf.jit.data
//     perf report -i perf.jit.data
//
// Paths are named after the guest symbol where they start, e.g.
// `gemm+0x212`, or the guest address if there's no symbol.

#define JITDUMP_MAGIC   0x4A695444  // "JiTD"
#define JITDUMP_VERSION 1
#define JIT_CODE_LOAD   0

#ifdef __x86_64__
#define JITDUMP_MACHINE 62  // EM_X86_64
#elif defined(__aarch64__)
#define JITDUMP_MACHINE 183  // EM_AARCH64
#else
#define JITDUMP_MACHINE 0
#endif

struct JitdumpHeader {
  u32 magic;
  u32 version;
  u32 total_size;
  u32 elf_mach;
  u32 pad1;
  u32 pid;
  u64 timestamp;
  u64 flags;
};

struct JitdumpCodeLoad {
  u32 id;
  u32 total_size;
  u64 timestamp;
  u32 pid;
  u32 tid;
  u64 vma;
  u64 code_addr;
  u64 code_size;
  u64 code_index;
};

static struct Jitdump {
  pthread_mutex_t lock;
  int state;  // 0 = unknown, 1 = disabled, 2 = enabled
  int pid;    // process that opened the files (changes after fork)
  int mapfd;
  int dumpfd;
  u64 index;
  struct Dis dis;
} g_jitdump = {PTHREAD_MUTEX_INITIALIZER};

static u64 GetTimestamp(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);  // what `perf record -k mono` uses
  return (u64)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

// opens a host file using a descriptor that won't collide with guest
static int OpenHostFile(const char *path) {
  int fd, fd2;
  if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) == -1)
    return -1;
  fd2 = fcntl(fd, F_DUPFD_CLOEXEC, kMinBlinkFd);
  close(fd);
  return fd2;
}

static void CloseFiles(void) {
  if (g_jitdump.mapfd != -1)
    close(g_jitdump.mapfd);
  if (g_jitdump.dumpfd != -1)
    close(g_jitdump.dumpfd);
  g_jitdump.mapfd = -1;
  g_jitdump.dumpfd = -1;
}

static void OpenFiles(void) {
  char path[64];
  struct JitdumpHeader h;
  g_jitdump.pid = getpid();
  g_jitdump.index = 0;
  snprintf(path, sizeof(path), "/tmp/perf-%d.map", g_jitdump.pid);
  g_jitdump.mapfd = OpenHostFile(path);
  snprintf(path, sizeof(path), "/tmp/jit-%d.dump", g_jitdump.pid);
  if ((g_jitdump.dumpfd = OpenHostFile(path)) != -1) {
    memset(&h, 0, sizeof(h));
    h.magic = JITDUMP_MAGIC;
    h.version = JITDUMP_VERSION;
    h.total_size = sizeof(h);
    h.elf_mach = JITDUMP_MACHINE;
    h.pid = g_jitdump.pid;
    h.timestamp = GetTimestamp();
    if (write(g_jitdump.dumpfd, &h, sizeof(h)) != sizeof(h) ||
        // perf record discovers the dump file by seeing this mapping
        Mmap(0, getpagesize(), PROT_READ | PROT_EXEC, MAP_PRIVATE,
             g_jitdump.dumpfd, 0, "jitdump") == MAP_FAILED) {
      close(g_jitdump.dumpfd);
      g_jitdump.dumpfd = -1;
    }
  }
}

// names path after guest symbol. we share the system's symbol table,
// which is extended under mmap_lock as files get mapped. we only try to
// take that lock, since we might be called while it's held.
static void NamePath(struct Machine *m, i64 virt, char *buf, size_t size) {
  long i;
  struct System *s = m->system;
  snprintf(buf, size, "%#" PRIx64, virt);
#ifndef DISABLE_BACKTRACE
  if (pthread_mutex_trylock(&s->mmap_lock))
    return;
  if (!s->dis) {
    g_jitdump.dis.notab = true;
    s->dis = &g_jitdump.dis;
    LoadDebugSymbols(s);
  }
  if ((i = DisFindSym(s->dis, virt)) != -1) {
    if (virt == s->dis->syms.p[i].addr) {
      snprintf(buf, size, "%s", s->dis->syms.p[i].name);
    } else {
      snprintf(buf, size, "%s+%#" PRIx64, s->dis->syms.p[i].name,
               virt - s->dis->syms.p[i].addr);
    }
  }
  pthread_mutex_unlock(&s->mmap_lock);
#endif
}

static bool IsEnabled(void) {
  const char *s;
  if (!g_jitdump.state) {
    s = getenv("BLINK_JITDUMP");
    g_jitdump.mapfd = -1;
    g_jitdump.dumpfd = -1;
    g_jitdump.state = s && *s && strcmp(s, "0") ? 2 : 1;
  }
  return g_jitdump.state == 2;
}

void JitdumpPath(struct Machine *m, i64 virt, const u8 *code, long size) {
  int n;
  char name[256], line[320];
  struct iovec iov[3];
  struct JitdumpCodeLoad r;
  if (size <= 0)
    return;
  pthread_mutex_lock(&g_jitdump.lock);
  if (IsEnabled()) {
    if (g_jitdump.pid != getpid()) {
      CloseFiles();
      OpenFiles();
    }
    NamePath(m, virt, name, sizeof(name));
    if (g_jitdump.mapfd != -1) {
      n = snprintf(line, sizeof(line), "%" PRIxPTR " %lx %s\n",
                   (uintptr_t)code, size, name);
      if (write(g_jitdump.mapfd, line, MIN(n, sizeof(line) - 1)) == -1) {
        // ignore
      }
    }
    if (g_jitdump.dumpfd != -1) {
      memset(&r, 0, sizeof(r));
      r.id = JIT_CODE_LOAD;
      r.total_size = sizeof(r) + strlen(name) + 1 + size;
      r.timestamp = GetTimestamp();
      r.pid = g_jitdump.pid;
      r.tid = syscall(SYS_gettid);
      r.vma = (uintptr_t)code;
      r.code_addr = (uintptr_t)code;
      r.code_size = size;
      r.code_index = g_jitdump.index++;
      iov[0].iov_base = &r;
      iov[0].iov_len = sizeof(r);
      iov[1].iov_base = name;
      iov[1].iov_len = strlen(name) + 1;
      iov[2].iov_base = (void *)code;
      iov[2].iov_len = size;
      if (writev(g_jitdump.dumpfd, iov, 3) == -1) {
        // ignore
      }
    }
  }
  pthread_mutex_unlock(&g_jitdump.lock);
}

#endif /* HAVE_JIT && __linux__ */
