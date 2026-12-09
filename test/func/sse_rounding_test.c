// tests that sse and avx arithmetic honor the mxcsr rounding control,
// and that the mxcsr exception flags get raised
#include <cpuid.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RC_NEAREST, RC_DOWN, RC_UP, RC_ZERO };

volatile double one = 1, two = 2, ten = 10, tiny = 0x1p-60, x01 = 0.1;
volatile double zero = 0, huge = 0x1p1000;
volatile float onef = 1, tinyf = 0x1p-30;
volatile unsigned handler_mxcsr;

unsigned GetMxcsr(void) {
  unsigned x;
  asm volatile("stmxcsr\t%0" : "=m"(x));
  return x;
}

void SetMxcsr(unsigned x) {
  asm volatile("ldmxcsr\t%0" : /* no outputs */ : "m"(x));
}

void SetRounding(int rc) {
  SetMxcsr((GetMxcsr() & ~0x6000) | rc << 13);
}

uint64_t Bits(double x) {
  uint64_t i;
  memcpy(&i, &x, 8);
  return i;
}

uint32_t Bitsf(float x) {
  uint32_t i;
  memcpy(&i, &x, 4);
  return i;
}

double Sqrt(double x) {
  asm volatile("sqrtsd\t%1,%0" : "=x"(x) : "x"(x));
  return x;
}

double Div(double x, double y) {
  asm volatile("divsd\t%1,%0" : "+x"(x) : "x"(y));
  return x;
}

float Addf(float x, float y) {
  asm volatile("addss\t%1,%0" : "+x"(x) : "x"(y));
  return x;
}

float Narrow(double x) {
  float r;
  asm volatile("cvtsd2ss\t%1,%0" : "=x"(r) : "x"(x));
  return r;
}

double Vdiv(double x, double y) {
  double r;
  asm volatile("vdivsd\t%2,%1,%0" : "=x"(r) : "x"(x), "x"(y));
  return r;
}

double Vfmadd(double a, double b, double c) {
  asm volatile("vfmadd231sd\t%2,%1,%0" : "+x"(c) : "x"(a), "x"(b));
  return c;
}

void Expect(const char *what, int rc, uint64_t want, uint64_t got) {
  if (want != got) {
    fprintf(stderr, "%s rc=%d: want %#llx got %#llx\n", what, rc,
            (unsigned long long)want, (unsigned long long)got);
    exit(1);
  }
}

// returns exception flags of mxcsr, except denormal which isn't supported
unsigned GetFlags(void) {
  return GetMxcsr() & 0x3d;
}

void ClearFlags(void) {
  SetMxcsr(GetMxcsr() & ~0x3f);
}

// checks that exception flags get raised and cleared, which code like
// glibc's software fmaf() depends on, since it uses fetestexcept()
void CheckFlags(void) {
  int i;
  for (i = 0; i < 1000; ++i) {
    ClearFlags();
    Div(two, two);
    Expect("exact divsd flags", 0, 0x00, GetFlags());
    Div(one, ten);
    Expect("inexact divsd flags", 0, 0x20, GetFlags());  // PE
    ClearFlags();
    Expect("cleared flags", 0, 0x00, GetFlags());
    Div(one, zero);
    Expect("divide by zero flags", 0, 0x04, GetFlags());  // ZE
    ClearFlags();
    Div(huge, tiny);
    Expect("overflow flags", 0, 0x28, GetFlags());  // OE|PE
  }
  ClearFlags();
}

// checks every operation in rounding mode rc. we loop many times, so
// that the jit has a chance to generate code for these instructions.
void CheckSse(int rc) {
  int i;
  static const uint64_t kSqrt2[4] = {0x3ff6a09e667f3bcd, 0x3ff6a09e667f3bcc,
                                     0x3ff6a09e667f3bcd, 0x3ff6a09e667f3bcc};
  static const uint64_t kTenth[4] = {0x3fb999999999999a, 0x3fb9999999999999,
                                     0x3fb999999999999a, 0x3fb9999999999999};
  static const uint64_t kNegTenth[4] = {0xbfb999999999999a, 0xbfb999999999999a,
                                        0xbfb9999999999999, 0xbfb9999999999999};
  static const uint32_t kOnePlus[4] = {0x3f800000, 0x3f800000, 0x3f800001,
                                       0x3f800000};
  static const uint32_t kNarrow[4] = {0x3dcccccd, 0x3dcccccc, 0x3dcccccd,
                                      0x3dcccccc};
  SetRounding(rc);
  for (i = 0; i < 1000; ++i) {
    Expect("sqrtsd", rc, kSqrt2[rc], Bits(Sqrt(two)));
    Expect("divsd", rc, kTenth[rc], Bits(Div(one, ten)));
    Expect("divsd neg", rc, kNegTenth[rc], Bits(Div(-one, ten)));
    Expect("addss", rc, kOnePlus[rc], Bitsf(Addf(onef, tinyf)));
    Expect("cvtsd2ss", rc, kNarrow[rc], Bitsf(Narrow(x01)));
  }
}

void CheckAvx(int rc) {
  int i;
  unsigned a, b, c, d;
  static const uint64_t kTenth[4] = {0x3fb999999999999a, 0x3fb9999999999999,
                                     0x3fb999999999999a, 0x3fb9999999999999};
  static const uint64_t kFma[4] = {0x3ff0000000000000, 0x3ff0000000000000,
                                   0x3ff0000000000001, 0x3ff0000000000000};
  __cpuid(1, a, b, c, d);
  if (!(c & (1 << 27)) || !(c & (1 << 28)))
    return;  // osxsave, avx
  SetRounding(rc);
  for (i = 0; i < 1000; ++i) {
    Expect("vdivsd", rc, kTenth[rc], Bits(Vdiv(one, ten)));
  }
  if (!(c & (1 << 12)))
    return;  // fma
  for (i = 0; i < 1000; ++i) {
    Expect("vfmadd231sd", rc, kFma[rc], Bits(Vfmadd(one, one, tiny)));
  }
}

void *Thread(void *arg) {
  // new threads inherit the mxcsr of the thread that created them
  Expect("thread mxcsr", RC_UP, RC_UP, (GetMxcsr() >> 13) & 3);
  Expect("thread sqrtsd", RC_UP, 0x3ff6a09e667f3bcd, Bits(Sqrt(two)));
  SetRounding(RC_DOWN);
  Expect("thread sqrtsd", RC_DOWN, 0x3ff6a09e667f3bcc, Bits(Sqrt(two)));
  return 0;
}

void OnSignal(int sig) {
  handler_mxcsr = GetMxcsr();
  SetRounding(RC_DOWN);
}

int main(int argc, char *argv[]) {
  int rc;
  pthread_t th;
  struct sigaction sa;
  for (rc = 0; rc < 4; ++rc) {
    CheckSse(rc);
    CheckAvx(rc);
  }
  CheckFlags();

  // rounding mode is per-thread
  SetRounding(RC_UP);
  if (pthread_create(&th, 0, Thread, 0))
    return 2;
  if (pthread_join(th, 0))
    return 3;
  Expect("main mxcsr", RC_UP, RC_UP, (GetMxcsr() >> 13) & 3);
  Expect("main sqrtsd", RC_UP, 0x3ff6a09e667f3bcd, Bits(Sqrt(two)));

  // signal handlers get the default mxcsr, which sigreturn restores
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = OnSignal;
  if (sigaction(SIGUSR1, &sa, 0))
    return 4;
  if (raise(SIGUSR1))
    return 5;
  Expect("handler mxcsr", RC_UP, 0x1f80, handler_mxcsr);
  Expect("sigreturn mxcsr", RC_UP, RC_UP, (GetMxcsr() >> 13) & 3);
  Expect("sigreturn sqrtsd", RC_UP, 0x3ff6a09e667f3bcd, Bits(Sqrt(two)));

  SetRounding(RC_NEAREST);
  return 0;
}
