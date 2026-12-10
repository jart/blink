#ifndef BLINK_TUNABLES_H_
#define BLINK_TUNABLES_H_
#include <stdint.h>
#include "blink/builtin.h"

#define BLINK_MAJOR 1
#define BLINK_MINOR 1
#define BLINK_PATCH 0

#define LINUX_MAJOR 4
#define LINUX_MINOR 5
#define LINUX_PATCH 0

#define MKVERSION_(x, y, z) #x "." #y "." #z
#define MKVERSION(x, y, z)  MKVERSION_(x, y, z)
#define LINUX_VERSION       MKVERSION(LINUX_MAJOR, LINUX_MINOR, LINUX_PATCH)
#define BLINK_VERSION       MKVERSION(BLINK_MAJOR, BLINK_MINOR, BLINK_PATCH)

#if CAN_64BIT
// with linear memory, guest addresses are moved up by a random 4gb-aligned
// amount chosen once per process in InitMap(). this way the guest program
// can't collide with the blink executable, even if they're linked at the
// same address, e.g. when blink runs itself. it's also needed on macOS
// since it reserves the first 4gb of address space (__PAGEZERO). JIT code
// can't read globals, so micro-ops must use m->skew, or have the JIT bake
// kSkew into the generated code as an immediate.
#define HAVE_SKEW
#define kSkew g_skew
#ifdef __APPLE__
#define kSkewDefault 0x088800000000  // used until InitMap() is called
#else
#define kSkewDefault 0
#endif
#define kSkewMinimum  0x010000000000  // stay above blink image, heap, etc.
#define kSkewMaximum  0x050000000000  // guest stack must stay below linux pie
#define kSkewAlign    0x000100000000  // 4gb aligned
#define kSkewGuestMin 0x780000000000  // cosmo uses 0x7000'00000000 area
#define kSkewGuestMax 0x800000000000  // x86-64 user address space
extern int64_t g_skew;
#else
#define kSkew 0
#endif

#define kAslrMask      0x03ffff000000  // 16mb before pointers get nasty
#define kImageStart    0x110001000000
#define kAutomapStart  0x200000000000
#define kAutomapEnd    0x400000000000
#define kDynInterpAddr 0x454000000000
#define kStackTop      0x500000000000

#define kRealSize  (16 * 1024 * 1024)  // size of ram for real mode
#define kMaxGrowDown  (8 * 1024 * 1024)
#define kStackSize (8 * 1024 * 1024)   // size of stack for user mode
#define kNullSize  (2 * 1024 * 1024)   // minimum user mode image address

#define kMinBlinkFd    123   // fds owned by the vm start here
#define kPollingMs     50    // busy loop for futex(), poll(), etc.
#define kKillTimeoutMs 2000  // time threads get to exit before SIGKILL
#define kBusCount      256   // # load balanced semaphores in virtual bus
#define kBusRegion     128   // 16 is sufficient for 8-byte loads/stores
#define kFutexMax      100
#define kRedzoneSize   128
#define kSmcQueueSize  32
#define kMaxMapSize    (UINT64_C(8) * 1024 * 1024 * 1024)
#define kMaxResident   (UINT64_C(8) * 1024 * 1024 * 1024)
#define kMaxVirtual    (kMaxResident * 8)
#define kMaxAncillary  1000
#define kMaxShebang    512
#define kMaxSigDepth   8

#define kStraceArgMax 256
#define kStraceBufMax 32

#endif /* BLINK_TUNABLES_H_ */
