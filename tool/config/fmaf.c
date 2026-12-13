// checks that fmaf() rounds once, since newlib just computes (x * y) + z
#include <math.h>

// volatile stops the compiler from folding fmaf() into a constant, so we
// test the c library rather than the compiler
volatile float a1 = 0x1.000002p-12f, b1 = -0x1.fffffcp-13f, c1 = 0x1.000002p+0f;
volatile float a2 = 0x1.000002p+0f, b2 = 0x1.fffffcp-1f, c2 = -1;

int main(void) {
  // exact result is 1+2⁻²⁴+2⁻⁷⁰, just over halfway between two floats.
  // rounding to float directly gives 1+2⁻²³, but computing it in float,
  // or computing it in double and then rounding to float, both give 1
  if (fmaf(a1, b1, c1) != 0x1.000002p+0f)
    return 1;
  // exact product is 1-2⁻⁴⁶, which rounds to 1 if it isn't fused
  if (fmaf(a2, b2, c2) != -0x1p-46f)
    return 2;
  return 0;
}
