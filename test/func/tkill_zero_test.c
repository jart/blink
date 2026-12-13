// tests sending signal zero to yourself, which only checks you exist
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
  if (syscall(SYS_tkill, syscall(SYS_gettid), 0))
    return 1;
  if (syscall(SYS_tgkill, getpid(), syscall(SYS_gettid), 0))
    return 2;
  if (raise(0))
    return 3;
  if (kill(getpid(), 0))
    return 4;
  return 0;
}
