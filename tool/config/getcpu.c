// checks for getcpu() support
#define _GNU_SOURCE
#include <sched.h>

int main(void) {
  int rc, cpu, node;
  cpu = -1;
  node = -1;
  rc = getcpu(&cpu, &node);
  if (rc)
    return 1;
  if (cpu < 0)
    return 2;
  if (node < 0)
    return 3;
  return 0;
}
