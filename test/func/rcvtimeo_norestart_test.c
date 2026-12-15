// tests setting SO_RCVTIMEO on a socket makes read() and readv() fail
// with EINTR when interrupted by a signal, even if its handler is using
// SA_RESTART, just like recv() does. this is how linux behaves, since
// sock_intr_errno() won't restart system calls that have a timeout.
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

volatile sig_atomic_t gotsig;

void OnSig(int sig) {
  ++gotsig;
}

int Alarm(long usec) {
  struct itimerval it;
  memset(&it, 0, sizeof(it));
  it.it_value.tv_usec = usec;
  return setitimer(ITIMER_REAL, &it, 0);
}

int main(int argc, char *argv[]) {
  int ws;
  char c;
  pid_t pid;
  int fds[2];
  struct iovec iov;
  struct timeval tv;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = OnSig;
  sa.sa_flags = SA_RESTART;
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGALRM, &sa, 0))
    return 1;
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds))
    return 2;

  // without a timeout, SA_RESTART restarts read()
  if ((pid = fork()) == -1)
    return 3;
  if (!pid) {
    usleep(300000);
    _Exit(write(fds[1], "x", 1) != 1);
  }
  if (Alarm(50000))
    return 4;
  if (read(fds[0], &c, 1) != 1)
    return 5;
  if (c != 'x')
    return 6;
  if (gotsig != 1)
    return 7;
  if (waitpid(pid, &ws, 0) != pid || ws)
    return 8;

  // with a timeout, SA_RESTART is ignored by read()
  tv.tv_sec = 2;  // if read() restarts, then it fails with EAGAIN
  tv.tv_usec = 0;
  if (setsockopt(fds[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)))
    return 10;
  gotsig = 0;
  if (Alarm(50000))
    return 11;
  errno = 0;
  if (read(fds[0], &c, 1) != -1)
    return 12;
  if (errno != EINTR)
    return 13;
  if (gotsig != 1)
    return 14;

  // with a timeout, SA_RESTART is ignored by readv()
  gotsig = 0;
  iov.iov_base = &c;
  iov.iov_len = 1;
  if (Alarm(50000))
    return 20;
  errno = 0;
  if (readv(fds[0], &iov, 1) != -1)
    return 21;
  if (errno != EINTR)
    return 22;
  if (gotsig != 1)
    return 23;

  return 0;
}
