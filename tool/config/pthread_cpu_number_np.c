// checks for pthread_cpu_number_np() support
#include <pthread.h>
#include <stddef.h>

int main(void) {
  int zero_or_errno;
  size_t nonnull_cpu_id = -1;
  zero_or_errno = pthread_cpu_number_np(&nonnull_cpu_id);
  if (zero_or_errno)
    return 1;
  if (nonnull_cpu_id == -1)
    return 2;
  return 0;
}
