// tests a blocked signal with default disposition stays pending rather
// than killing the process, and that it survives execve() as posix says
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

volatile sig_atomic_t gotsig;

void OnSig(int sig) {
  gotsig = sig;
}

int Child(void) {
  sigset_t ss;
  // the pending signal must have been inherited across execve()
  if (sigpending(&ss))
    return 20;
  if (!sigismember(&ss, SIGUSR1))
    return 21;
  // the signal mask must have been inherited across execve()
  if (sigprocmask(SIG_SETMASK, 0, &ss))
    return 22;
  if (!sigismember(&ss, SIGUSR1))
    return 23;
  // the signal must be delivered once it's unblocked
  if (signal(SIGUSR1, OnSig) == SIG_ERR)
    return 24;
  sigemptyset(&ss);
  sigsuspend(&ss);
  if (gotsig != SIGUSR1)
    return 25;
  return 0;
}

int main(int argc, char *argv[]) {
  int ws;
  pid_t pid;
  sigset_t ss;
  sigemptyset(&ss);
  sigaddset(&ss, SIGUSR1);
  if (sigprocmask(SIG_BLOCK, &ss, 0))
    return 1;
  if (argc >= 2 && !strcmp(argv[1], "child"))
    return Child();
  if ((pid = fork()) == -1)
    return 2;
  if (!pid) {
    // wait for the parent's signal to arrive, while it's blocked and
    // its disposition is SIG_DFL, which must not kill this process
    for (;;) {
      if (sigpending(&ss))
        _Exit(10);
      if (sigismember(&ss, SIGUSR1))
        break;
      sched_yield();
    }
    execv(argv[0], (char *[]){argv[0], "child", 0});
    _Exit(11);
  }
  if (kill(pid, SIGUSR1))
    return 3;
  if (waitpid(pid, &ws, 0) != pid)
    return 4;
  if (WIFSIGNALED(ws))
    return 5;  // killed by SIGUSR1 despite it being blocked
  if (!WIFEXITED(ws))
    return 6;
  return WEXITSTATUS(ws);
}
