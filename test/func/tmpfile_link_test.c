// tests linkat() can give a name to an unnamed O_TMPFILE, and that file
// descriptors opened beforehand refer to the newly named file afterward
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

char dir[] = "/tmp/blink.tmpfile.XXXXXX";

int Link(int fd, const char *name) {
  char path[64];
  snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
  return linkat(AT_FDCWD, path, AT_FDCWD, name, AT_SYMLINK_FOLLOW);
}

int Test(void) {
  char buf[16];
  struct stat st;
  int fd, fd2, fd3;

  // create unnamed file and link it
  if ((fd = open(".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0640)) == -1)
    return 2;
  if (write(fd, "hello", 5) != 5)
    return 3;
  if ((fd2 = dup(fd)) == -1)
    return 4;
  if (Link(fd, "real"))
    return 5;

  // writes after linking must go to the named file, at same position,
  // including when they're made using a duplicated file descriptor
  if (write(fd, " wo", 3) != 3)
    return 6;
  if (write(fd2, "rld", 3) != 3)
    return 7;
  if ((fd3 = open("real", O_RDONLY)) == -1)
    return 8;
  if (read(fd3, buf, sizeof(buf)) != 11 || memcmp(buf, "hello world", 11))
    return 9;
  if (fstat(fd, &st) || st.st_nlink != 1 || (st.st_mode & 0777) != 0640)
    return 10;
  if (fcntl(fd, F_GETFD) != FD_CLOEXEC || fcntl(fd2, F_GETFD) != 0)
    return 11;
  if (close(fd) || close(fd2) || close(fd3))
    return 12;

  // it's an error if the name exists, and file must remain linkable
  // also check that write-only temporary files can be linked
  if ((fd = open(".", O_TMPFILE | O_WRONLY, 0600)) == -1)
    return 20;
  if (write(fd, "x", 1) != 1)
    return 21;
  if (read(fd, buf, 1) != -1 || errno != EBADF)
    return 22;
  if (Link(fd, "real") != -1 || errno != EEXIST)
    return 23;
  if (Link(fd, "real2"))
    return 24;
  if (stat("real2", &st) || st.st_size != 1)
    return 25;
  if (close(fd))
    return 26;

  // O_EXCL prevents temporary file from being linked
  if ((fd = open(".", O_TMPFILE | O_RDWR | O_EXCL, 0600)) == -1)
    return 30;
  if (Link(fd, "real3") != -1 || errno != ENOENT)
    return 31;
  if (close(fd))
    return 32;
  return 0;
}

int main(int argc, char *argv[]) {
  int rc;
  if (!mkdtemp(dir) || chdir(dir))
    return 1;
  umask(022);
  rc = Test();
  unlink("real");
  unlink("real2");
  unlink("real3");
  // fails if any temporary names were left behind
  if (rmdir(dir) && !rc)
    rc = 40;
  return rc;
}
