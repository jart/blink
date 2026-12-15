// tests socket() and socketpair() fail with EAFNOSUPPORT when given an
// unknown address family. raw syscalls are used so that libc can't
// validate the family before the kernel (or blink) gets to see it.
#include <errno.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
  int fds[2];
  errno = 0;
  if (syscall(SYS_socket, -1, SOCK_STREAM, 0) != -1)
    return 1;
  if (errno != EAFNOSUPPORT)
    return 2;
  errno = 0;
  if (syscall(SYS_socketpair, -1, SOCK_STREAM, 0, fds) != -1)
    return 3;
  if (errno != EAFNOSUPPORT)
    return 4;
  errno = 0;
  if (syscall(SYS_socketpair, 12345, SOCK_STREAM, 0, fds) != -1)
    return 5;
  if (errno != EAFNOSUPPORT)
    return 6;
  return 0;
}
