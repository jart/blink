#ifndef BLINK_JITDUMP_H_
#define BLINK_JITDUMP_H_
#include "blink/builtin.h"
#include "blink/types.h"

struct Machine;

#if defined(HAVE_JIT) && defined(__linux__)
void JitdumpPath(struct Machine *, i64, const u8 *, long);
#else
#define JitdumpPath(m, virt, code, size) (void)0
#endif

#endif /* BLINK_JITDUMP_H_ */
