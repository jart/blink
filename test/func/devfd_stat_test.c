// tests that stat("/dev/fd/N") is consistent with fstat(N)
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
  int fd;
  char dev[32];
  struct stat a, b;
  char path[] = "/tmp/blink.test.XXXXXX";
  if ((fd = mkstemp(path)) == -1)
    return 1;
  if (close(fd))
    return 2;
  if (chmod(path, 0644))
    return 3;
  // use read-only because some platforms mask st_mode by open flags
  if ((fd = open(path, O_RDONLY)) == -1)
    return 4;
  if (unlink(path))
    return 5;
  snprintf(dev, sizeof(dev), "/dev/fd/%d", fd);
  if (fstat(fd, &a))
    return 6;
  if (stat(dev, &b))
    return 7;
  if (a.st_dev != b.st_dev)
    return 8;
  if (a.st_ino != b.st_ino)
    return 9;
  if (a.st_mode != b.st_mode)
    return 10;
  if (close(fd))
    return 11;
  if (stat(dev, &b) != -1)
    return 12;
  if (errno != ENOENT)
    return 13;
  return 0;
}
