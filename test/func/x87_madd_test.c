static inline long double madd(long double x, long double y, long double z) {
  __asm__("fmulp" : "+t"(x), "+u"(y));
  __asm__("faddp" : "+t"(x), "+u"(z));
  return x;
}

int main(void) {
  long double res = madd(2.5L, 4.0L, 1.5L);
  if (res != 11.5L)
    return 1;
}
