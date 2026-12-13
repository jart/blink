/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2023 Justin Alexander Roberts Tunney                               │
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
#include <errno.h>
#include "blink/util.h"

#ifdef HAVE_GETCPU
#define _GNU_SOURCE
#include <sched.h>
#elif defined(HAVE_SCHED_GETCPU)
#include <sched.h>
#endif

#ifdef HAVE_PTHREAD_CPU_NUMBER_NP
#include <pthread.h>
#endif

int GetCpu(int *out_cpu, int *out_node) {
#if defined(HAVE_GETCPU)
  return getcpu(out_cpu, out_node);
#elif defined(HAVE_SCHED_GETCPU)
  int rc;
  if ((rc = sched_getcpu()) == -1)
    return -1;
  if (out_cpu)
    *out_cpu = rc;
  if (out_node)
    *out_node = 0;
  return 0;
#elif defined(HAVE_PTHREAD_CPU_NUMBER_NP)
  int zero_or_errno;
  size_t cpu_id = 0;
  zero_or_errno = pthread_cpu_number_np(&cpu_id);
  if (zero_or_errno) {
    errno = zero_or_errno;
    return -1;
  }
  if (out_cpu)
    *out_cpu = cpu_id;
  if (out_node)
    *out_node = 0;
  return 0;
#else
  errno = ENOSYS;
  return -1;
#endif
}
