// tests readlink("/proc/self/exe") names the guest, even after chdir()
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
  ssize_t rc;
  struct stat a, b;
  char buf[PATH_MAX + 1], tiny[4];
  // relies on being run with a valid relative or absolute path
  if (stat(argv[0], &a))
    return 1;
  if (chdir("/"))
    return 2;
  if ((rc = readlink("/proc/self/exe", buf, PATH_MAX)) == -1)
    return 3;
  buf[rc] = 0;
  if (buf[0] != '/')
    return 4;
  if (stat(buf, &b))
    return 5;
  if (a.st_dev != b.st_dev || a.st_ino != b.st_ino)
    return 6;
  memset(tiny, '!', sizeof(tiny));
  if (readlink("/proc/self/exe", tiny, 3) != 3)
    return 7;
  if (memcmp(tiny, buf, 3) || tiny[3] != '!')
    return 8;
  return 0;
}
