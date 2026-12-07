#ifndef BLINK_X87_H_
#define BLINK_X87_H_
#include <stdbool.h>
#include "blink/types.h"

/*
 * x87 80-bit extended precision software floating point.
 *
 * This code has no dependencies on the rest of blink so it can be built
 * standalone and tested bit-for-bit against a real x87 coprocessor.
 */

// exception flags (same bit positions as the x87 status word)
#define kX87Ie 0x0001  // invalid operation
#define kX87De 0x0002  // denormal operand
#define kX87Ze 0x0004  // zero divide
#define kX87Oe 0x0008  // overflow
#define kX87Ue 0x0010  // underflow
#define kX87Pe 0x0020  // precision (inexact)
#define kX87Sf 0x0040  // stack fault
#define kX87C0 0x0100  // condition code 0
#define kX87C1 0x0200  // condition code 1 (roundup indicator)
#define kX87C2 0x0400  // condition code 2
#define kX87C3 0x4000  // condition code 3

// rounding control
#define kX87RoundNearest 0
#define kX87RoundDown    1
#define kX87RoundUp      2
#define kX87RoundZero    3

// precision control
#define kX87Precision24 0
#define kX87Precision53 2
#define kX87Precision64 3

// classification (encoded the same way as fxam's c3,c2,c0 bits)
#define kX87Unsupported 0  // unnormal, pseudo-nan, pseudo-infinity
#define kX87Nan         1
#define kX87Normal      2
#define kX87Infinity    3
#define kX87Zero        4
#define kX87Denormal    6  // includes pseudo-denormals

// comparison results
#define kX87Less      0
#define kX87Equal     1
#define kX87Greater   2
#define kX87Unordered 3

struct X87 {
  u64 m;   // significand with explicit integer bit
  u16 se;  // sign bit and 15-bit biased exponent
};

struct X87Env {
  u8 pc;      // precision control (kX87Precision...)
  u8 rc;      // rounding control (kX87Round...)
  u16 masks;  // exception masks from control word (low 6 bits)
  u16 flags;  // exceptions raised and c1 roundup (kX87Ie, ..., kX87C1)
};

extern const struct X87 kX87Indefinite;

void X87InitEnv(struct X87Env *, u16);
struct X87 X87Make(bool, int, u64);
bool X87Sign(struct X87);
int X87Classify(struct X87);
bool X87IsNan(struct X87);
bool X87IsSignalingNan(struct X87);
bool X87IsZero(struct X87);
struct X87 X87Quiet(struct X87);

void X87Store(u8[10], struct X87);
struct X87 X87Load(const u8[10]);

struct X87 X87FromF32(struct X87Env *, u32);
struct X87 X87FromF64(struct X87Env *, u64);
struct X87 X87FromInt(i64);
u32 X87ToF32(struct X87Env *, struct X87);
u64 X87ToF64(struct X87Env *, struct X87);
i64 X87ToInt(struct X87Env *, struct X87, int, bool);
struct X87 X87FromBcd(const u8[10]);
bool X87ToBcd(struct X87Env *, struct X87, u8[10]);
double X87ToDouble(struct X87);

struct X87 X87Add(struct X87Env *, struct X87, struct X87);
struct X87 X87Sub(struct X87Env *, struct X87, struct X87);
struct X87 X87Mul(struct X87Env *, struct X87, struct X87);
struct X87 X87Div(struct X87Env *, struct X87, struct X87);
struct X87 X87Sqrt(struct X87Env *, struct X87);
struct X87 X87Rndint(struct X87Env *, struct X87);
struct X87 X87Scale(struct X87Env *, struct X87, struct X87);
struct X87 X87Prem(struct X87Env *, struct X87, struct X87, bool, u16 *);
void X87Xtract(struct X87Env *, struct X87, struct X87 *, struct X87 *);
int X87Compare(struct X87Env *, struct X87, struct X87, bool);
struct X87 X87Abs(struct X87);
struct X87 X87Chs(struct X87);

struct X87 X87F2xm1(struct X87Env *, struct X87);
struct X87 X87Fyl2x(struct X87Env *, struct X87, struct X87);
struct X87 X87Fyl2xp1(struct X87Env *, struct X87, struct X87);
struct X87 X87Fpatan(struct X87Env *, struct X87, struct X87);
bool X87Fsincos(struct X87Env *, struct X87, struct X87 *, struct X87 *);
// fsincos wants sin and cos, either of which may be NULL
bool X87Fptan(struct X87Env *, struct X87, struct X87 *);

struct X87 X87LoadConstant(int, int);

// internal helpers shared with x87math.c
bool X87Prelude1(struct X87Env *, struct X87, struct X87 *);
bool X87Prelude2(struct X87Env *, struct X87, struct X87, struct X87 *);
bool X87Denormal(struct X87Env *, struct X87, struct X87);
struct X87 X87RoundPack(struct X87Env *, bool, int, u64, u64, int);
struct X87 X87PropagateNan(struct X87Env *, struct X87, struct X87);
struct X87 X87Invalid(struct X87Env *);
bool X87Unpack(struct X87Env *, struct X87, bool *, int *, u64 *);

#endif /* BLINK_X87_H_ */
