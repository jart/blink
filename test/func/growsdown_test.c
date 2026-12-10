// tests MAP_GROWSDOWN and address hints outside the address space
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define NOREPLACE 0x00100000
#define GROWSDOWN 0x00000100

int main(int argc, char *argv[]) {
  char *p, *q;
  long page = sysconf(_SC_PAGESIZE);
  size_t unit = 65536;  // works on any host page size
  size_t size = unit * 8;
  int priv = MAP_PRIVATE | MAP_ANONYMOUS;

  // hint that isn't canonical is ignored
  p = mmap((void *)0x80000000000000, 1, PROT_READ | PROT_WRITE, priv, -1, 0);
  if (p == MAP_FAILED)
    return 1;
  if ((uintptr_t)p >= 0x800000000000)
    return 2;
  *p = 1;
  if (munmap(p, page))
    return 3;
  if (mmap((void *)0x80000000000000, page, PROT_NONE, priv | MAP_FIXED, -1,
           0) != MAP_FAILED ||
      errno != ENOMEM)
    return 4;

  // find a hole
  p = mmap(0, size, PROT_NONE, priv, -1, 0);
  if (p == MAP_FAILED)
    return 5;
  if (munmap(p, size))
    return 6;
  p = (char *)(((uintptr_t)p + unit - 1) & -unit);
  size -= unit;

  // create guard and then the top of the stack
  if (mmap(p, unit, PROT_NONE, priv | MAP_FIXED | NOREPLACE, -1, 0) != p)
    return 7;
  q = p + size - unit;
  if (mmap(q, unit, PROT_READ | PROT_WRITE,
           priv | MAP_FIXED | NOREPLACE | GROWSDOWN, -1, 0) != q)
    return 8;

  // use the whole stack
  for (char *s = p + size - 1; s >= p + unit; --s)
    *(volatile char *)s = 42;
  if (p[unit] != 42 || p[size - 1] != 42)
    return 9;
  if (munmap(p, size))
    return 10;

  // growsdown must be private
  if (mmap(0, unit, PROT_READ | PROT_WRITE,
           MAP_SHARED | MAP_ANONYMOUS | GROWSDOWN, -1, 0) != MAP_FAILED ||
      errno != EINVAL)
    return 11;
  return 0;
}
