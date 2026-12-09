// minimal portable version of the flock(1) command
//
//     flock -x FILE COMMAND [ARGS...]
//
// runs COMMAND while holding an exclusive lock on FILE
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
  int fd;
  if (argc < 4 || strcmp(argv[1], "-x")) {
    fprintf(stderr, "usage: %s -x FILE COMMAND [ARGS...]\n", argv[0]);
    return 1;
  }
  if ((fd = open(argv[2], O_RDWR | O_CREAT, 0644)) == -1) {
    perror(argv[2]);
    return 1;
  }
  if (flock(fd, LOCK_EX)) {
    perror("flock");
    return 1;
  }
  execvp(argv[3], argv + 3);
  perror(argv[3]);
  return 127;
}
