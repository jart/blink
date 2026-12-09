#ifndef BLINK_PUN_H_
#define BLINK_PUN_H_
#include "blink/builtin.h"
#include "blink/types.h"

union FloatPun {
  float f;
  u32 i;
};

union DoublePun {
  double f;
  u64 i;
};

union FloatVectorPun {
  union FloatPun u[4];
  float f[4];
};

union DoubleVectorPun {
  union DoublePun u[2];
  double f[2];
};

// x86 generates a negative default nan for invalid operations (e.g.
// inf-inf, 0*inf, sqrt(-1)) whereas other architectures, e.g. arm, use
// a positive one. when inputs are nan, x86 propagates the first one in
// operand order, whereas compilers consider x+y and y+x to be the same.
//
// these functions take the result `r` of an operation on `x` and `y`
// and return what x86 would have produced. they're written using bit
// arithmetic rather than branches, so they're safe to use in micro-ops
// that get copied into jit paths. they're disabled by default, unless
// blink is built with --enable-nanfix. note they're needed on x86 hosts
// too, since the compiler is free to turn x*y into y*x.

MICRO_OP_SAFE u32 IsNanMask32(u32 x) {
  return -(u32)((x & 0x7fffffff) > 0x7f800000);
}

MICRO_OP_SAFE u64 IsNanMask64(u64 x) {
  return -(u64)((x & 0x7fffffffffffffff) > 0x7ff0000000000000);
}

MICRO_OP_SAFE float FixNan1f(float r, float x) {
#ifdef DISABLE_NANFIX
  return r;
#else
  union FloatPun ur = {r}, ux = {x};
  ur.i |= IsNanMask32(ur.i) & ~IsNanMask32(ux.i) & 0x80000000;
  return ur.f;
#endif
}

MICRO_OP_SAFE double FixNan1d(double r, double x) {
#ifdef DISABLE_NANFIX
  return r;
#else
  union DoublePun ur = {r}, ux = {x};
  ur.i |= IsNanMask64(ur.i) & ~IsNanMask64(ux.i) & 0x8000000000000000;
  return ur.f;
#endif
}

MICRO_OP_SAFE float FixNan2f(float r, float x, float y) {
#ifdef DISABLE_NANFIX
  return r;
#else
  union FloatPun ur = {r}, ux = {x}, uy = {y};
  u32 nr = IsNanMask32(ur.i);
  u32 nx = IsNanMask32(ux.i);
  u32 ny = IsNanMask32(uy.i) & ~nx;
  u32 nd = ~(nx | ny);
  u32 fix = (nx & (ux.i | 0x00400000)) |  //
            (ny & (uy.i | 0x00400000)) |  //
            (nd & (ur.i | 0x80000000));
  ur.i = (nr & fix) | (~nr & ur.i);
  return ur.f;
#endif
}

MICRO_OP_SAFE double FixNan2d(double r, double x, double y) {
#ifdef DISABLE_NANFIX
  return r;
#else
  union DoublePun ur = {r}, ux = {x}, uy = {y};
  u64 nr = IsNanMask64(ur.i);
  u64 nx = IsNanMask64(ux.i);
  u64 ny = IsNanMask64(uy.i) & ~nx;
  u64 nd = ~(nx | ny);
  u64 fix = (nx & (ux.i | 0x0008000000000000)) |  //
            (ny & (uy.i | 0x0008000000000000)) |  //
            (nd & (ur.i | 0x8000000000000000));
  ur.i = (nr & fix) | (~nr & ur.i);
  return ur.f;
#endif
}

#endif /* BLINK_PUN_H_ */
