// checks that fma() rounds once, since newlib just computes (x * y) + z
#include <math.h>

// volatile stops the compiler from folding fma() into a constant, so we
// test the c library rather than the compiler
volatile double a1 = 0x1.0000002p+0, b1 = 0x1.ffffffcp-1, c1 = -1;
volatile double a2 = 0x1p1023, b2 = 2, c2 = -0x1p1023;

int main(void) {
  // exact product is 1-2⁻⁵⁴, which rounds to 1 if it isn't fused
  if (fma(a1, b1, c1) != -0x1p-54)
    return 1;
  // exact product is 2¹⁰²⁴, which overflows if it isn't fused
  if (fma(a2, b2, c2) != 0x1p1023)
    return 2;
  return 0;
}
