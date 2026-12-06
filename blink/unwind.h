#ifndef BLINK_UNWIND_H_
#define BLINK_UNWIND_H_
#include <stdbool.h>
#include <stddef.h>

#include "blink/elf.h"
#include "blink/types.h"

// DWARF register numbers for x86-64 per the System V psABI
#define UNWIND_RAX  0
#define UNWIND_RDX  1
#define UNWIND_RCX  2
#define UNWIND_RBX  3
#define UNWIND_RSI  4
#define UNWIND_RDI  5
#define UNWIND_RBP  6
#define UNWIND_RSP  7
#define UNWIND_R8   8
#define UNWIND_R15  15
#define UNWIND_RIP  16
#define UNWIND_REGS 17

// how UnwindStep() recovered the caller's frame
#define kUnwindError        -1  // couldn't unwind (corrupt or missing info)
#define kUnwindEnd          0   // reached the outermost frame
#define kUnwindCfi          1   // used .eh_frame or .debug_frame
#define kUnwindSignal       2   // unwound through a blink signal frame
#define kUnwindPrologue     3   // guessed from function prologue / epilogue
#define kUnwindFramePointer 4   // followed the %rbp chain

struct Dis;
struct Machine;

struct UnwindFde {
  i64 lo, hi;  // runtime address range [lo,hi) of function
  u64 off;     // offset of fde length field in UnwindTable::data
};

struct UnwindTable {
  bool debug;  // true if .debug_frame, false if .eh_frame
  i64 vaddr;   // runtime address of section (meaningless if debug)
  i64 skew;    // runtime address minus link address
  i64 lo, hi;  // union of all fde ranges
  u8 *data;    // copy of section content
  size_t size;
  size_t nfdes;
  struct UnwindFde *fdes;  // sorted by lo
};

struct Unwinder {
  long i, n;
  struct UnwindTable *p;
};

struct UnwindRegs {
  u32 valid;  // bitset of which r[i] are known
  u64 r[UNWIND_REGS];
};

typedef bool (*unwind_read_f)(void *, i64, void *, size_t);

struct UnwindFrame {
  i64 cfa;          // canonical frame address, i.e. caller's sp (0 if unknown)
  int method;       // one of kUnwind...
  bool trampoline;  // frame is signal trampoline (pc wasn't pushed by call)
};

void UnwindFree(struct Unwinder *);
void UnwindLoadElf(struct Unwinder *, const Elf64_Ehdr_ *, size_t, i64);
const struct UnwindFde *UnwindFindFde(const struct Unwinder *, i64,
                                      const struct UnwindTable **);
void UnwindGetMachineRegs(struct Machine *, struct UnwindRegs *);
bool UnwindCopyFromGuest(struct Machine *, i64, void *, size_t);
int UnwindStep(struct Dis *, struct UnwindRegs *, bool *, unwind_read_f, void *,
               struct UnwindFrame *);

#endif /* BLINK_UNWIND_H_ */
