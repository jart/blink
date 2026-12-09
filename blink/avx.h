#ifndef BLINK_AVX_H_
#define BLINK_AVX_H_
#include <stdbool.h>
#include "blink/types.h"

#define kVexNds    1   // dest = vvvv op rm
#define kVexNdsGpr 2   // dest = vvvv op rm, where rm is a gpr or memory
#define kVexUnary  3   // dest = op rm (vvvv ignored)
#define kVexStore  4   // rm = op dest (rm is the destination)
#define kVexGpr    5   // destination is a gpr, flags, or memory only
#define kVexNdd    6   // vvvv = op rm (shift by immediate group)
#define kVexKind   7   //
#define kVexYmm    8   // supports 256-bit by running on each 128-bit lane
#define kVexImm2   16  // high lane uses immediate shifted right by 2
#define kVexImm4   32  // high lane uses immediate shifted right by 4
#define kVexImm3   64  // high lane uses immediate shifted right by 3

struct Machine;

int ClassifyVex(u64);
bool IsVexNonVector(u64);
u64 GetVexHi(u64);
typedef void (*vex_kernel_f)(u8 *, u8 *, u8 *, u64);
vex_kernel_f GetVexFmaKernel(u64);
int GetVexFmaSize(u64);
bool JitVex(struct Machine *, u64, i64, u64);
bool IsVexPure(u64);

#endif /* BLINK_AVX_H_ */
