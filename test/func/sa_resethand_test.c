// tests SA_RESETHAND reverts a signal's disposition to SIG_DFL after
// its handler gets called once, whether delivered synchronously or by
// another process, and that a second signal then takes default action
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

volatile sig_atomic_t gotsig;

void OnSig(int sig) {
  ++gotsig;
}

int SetOneShot(int sig) {
  struct sigaction sa;
  sa.sa_handler = OnSig;
  sa.sa_flags = SA_RESETHAND;
  sigemptyset(&sa.sa_mask);
  return sigaction(sig, &sa, 0);
}

int IsDefault(int sig) {
  struct sigaction sa;
  if (sigaction(sig, 0, &sa))
    return 0;
  return sa.sa_handler == SIG_DFL && !(sa.sa_flags & SA_SIGINFO);
}

int main(int argc, char *argv[]) {
  int ws;
  pid_t pid;
  sigset_t ss, old;

  // raise() delivers synchronously
  if (SetOneShot(SIGUSR1))
    return 1;
  if (IsDefault(SIGUSR1))
    return 2;
  if (raise(SIGUSR1))
    return 3;
  if (gotsig != 1)
    return 4;
  if (!IsDefault(SIGUSR1))
    return 5;

  // signal sent by another process, while blocked in sigsuspend()
  gotsig = 0;
  if (SetOneShot(SIGUSR2))
    return 10;
  sigemptyset(&ss);
  sigaddset(&ss, SIGUSR2);
  if (sigprocmask(SIG_BLOCK, &ss, &old))
    return 11;
  if ((pid = fork()) == -1)
    return 12;
  if (!pid) {
    kill(getppid(), SIGUSR2);
    _Exit(0);
  }
  sigsuspend(&old);
  if (gotsig != 1)
    return 13;
  if (!IsDefault(SIGUSR2))
    return 14;
  if (waitpid(pid, &ws, 0) != pid)
    return 15;

  // a second signal must take the default action, i.e. terminate
  if ((pid = fork()) == -1)
    return 20;
  if (!pid) {
    gotsig = 0;
    if (SetOneShot(SIGUSR1))
      _Exit(21);
    raise(SIGUSR1);
    if (gotsig != 1)
      _Exit(22);
    raise(SIGUSR1);
    _Exit(23);  // should not be reached
  }
  if (waitpid(pid, &ws, 0) != pid)
    return 24;
  if (!WIFSIGNALED(ws)) {
    if (WIFEXITED(ws) && WEXITSTATUS(ws))
      return WEXITSTATUS(ws);
    return 25;
  }
  if (WTERMSIG(ws) != SIGUSR1)
    return 26;

  return 0;
}
