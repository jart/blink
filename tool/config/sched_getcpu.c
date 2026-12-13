// checks for sched_getcpu() support
#include <sched.h>

int main(void) {
  int rc;
  rc = sched_getcpu();
  if (rc < 0)
    return 1;
  return 0;
}
