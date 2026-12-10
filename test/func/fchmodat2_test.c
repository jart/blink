// tests fchmodat2() which was introduced by linux 6.6
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define NOFOLLOW   0x0100
#define EMPTY_PATH 0x1000

static int fchmodat2_(int dirfd, const char *path, int mode, int flags) {
  return syscall(452, dirfd, path, mode, flags);
}

static int getmode(const char *path) {
  struct stat st;
  if (lstat(path, &st))
    return -1;
  return st.st_mode & 0777;
}

static int test(void) {
  int fd;
  if ((fd = open("reg", O_RDWR | O_CREAT | O_EXCL, 0644)) == -1)
    return 1;
  if (symlink("reg", "sym"))
    return 2;
  if (fchmodat2_(AT_FDCWD, "reg", 0640, 0)) {
    if (errno == ENOSYS)
      return 0;  // host kernel is too old
    return 3;
  }
  if (getmode("reg") != 0640)
    return 4;
  if (fchmodat2_(AT_FDCWD, "reg", 0600, NOFOLLOW))
    return 5;
  if (getmode("reg") != 0600)
    return 6;
  if (fchmodat2_(AT_FDCWD, "sym", 0644, 0))
    return 7;
  if (getmode("reg") != 0644)
    return 8;
  if (fchmodat2_(AT_FDCWD, "sym", 0600, NOFOLLOW) != -1)
    return 9;
  if (errno != EOPNOTSUPP)
    return 10;
  if (getmode("reg") != 0644)
    return 11;
  if (fchmodat2_(fd, "", 0604, EMPTY_PATH))
    return 12;
  if (getmode("reg") != 0604)
    return 13;
  if (fchmodat2_(fd, "", 0600, 0) != -1 || errno != ENOENT)
    return 14;
  if (fchmodat2_(AT_FDCWD, "reg", 0600, 1) != -1 || errno != EINVAL)
    return 15;
  if (fchmodat2_(AT_FDCWD, "missing", 0600, NOFOLLOW) != -1 || errno != ENOENT)
    return 16;
  if (close(fd))
    return 17;
  return 0;
}

int main(int argc, char *argv[]) {
  int rc;
  char dir[] = "/tmp/blink.test.XXXXXX";
  if (!mkdtemp(dir))
    return 18;
  if (chdir(dir))
    return 19;
  rc = test();
  unlink("reg");
  unlink("sym");
  rmdir(dir);
  return rc;
}
