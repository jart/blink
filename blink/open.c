/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2022 Justin Alexander Roberts Tunney                               │
│                                                                              │
│ Permission to use, copy, modify, and/or distribute this software for         │
│ any purpose with or without fee is hereby granted, provided that the         │
│ above copyright notice and this permission notice appear in all copies.      │
│                                                                              │
│ THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL                │
│ WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED                │
│ WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE             │
│ AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL         │
│ DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR        │
│ PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER               │
│ TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR             │
│ PERFORMANCE OF THIS SOFTWARE.                                                │
╚─────────────────────────────────────────────────────────────────────────────*/
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "assert.h"
#include "atomic.h"
#include "debug.h"
#include "errno.h"
#include "fds.h"
#include "fspath.h"
#include "log.h"
#include "overlays.h"
#include "random.h"
#include "syscall.h"
#include "thread.h"
#include "util.h"
#include "vfs.h"
#include "xlat.h"

static void GenerateTmpName(char name[13]) {
  int i;
  u64 rng;
  unassert(GetRandom(&rng, 8, 0) == 8);
  for (i = 0; i < 12; ++i) {
    name[i] = "0123456789abcdefghijklmnopqrstuvwxyz"[rng % 36];
    rng /= 36;
  }
  name[i] = 0;
}

static int SysTmpfile(struct Machine *m, i32 dirfildes, i64 pathaddr,
                      i32 oflags, i32 mode) {
  int lim;
  int tmpdir;
  int fildes;
  int sysflags;
  char name[13];
  int supported;
  int unsupported;
  struct Fd *fd;
  sigset_t ss, oldss;
  // the host file is always readable, so LinkTmpfile() is able to copy
  // it. the guest's access mode is enforced using the Fd::oflags field
  sysflags = O_CREAT | O_EXCL | O_CLOEXEC | O_RDWR;
  switch (oflags & O_ACCMODE_LINUX) {
    case O_RDWR_LINUX:
    case O_WRONLY_LINUX:
      break;
    default:
      LOGF("O_TMPFILE must O_WRONLY or O_RDWR");
      return einval();
  }
  supported =
      O_ACCMODE_LINUX | O_CLOEXEC_LINUX | O_EXCL_LINUX | O_LARGEFILE_LINUX;
  if ((unsupported = oflags & ~supported)) {
    LOGF("O_TMPFILE unsupported flags %#x", unsupported);
    return einval();
  }
  if (!(lim = GetFileDescriptorLimit(m->system)))
    return emfile();
  unassert(!sigfillset(&ss));
  unassert(!pthread_sigmask(SIG_BLOCK, &ss, &oldss));
  if ((tmpdir = VfsOpen(GetDirFildes(dirfildes), LoadStr(m, pathaddr),
                        O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0)) != -1) {
    if (tmpdir >= lim) {
      VfsClose(tmpdir);
      fildes = emfile();
    } else {
      GenerateTmpName(name);
      if ((fildes = VfsOpen(tmpdir, name, sysflags, mode)) != -1) {
        unassert(!VfsUnlink(tmpdir, name, 0));
        unassert(VfsDup2(fildes, tmpdir) == tmpdir);
        fildes = tmpdir;
        if (oflags & O_CLOEXEC_LINUX) {
          unassert(!VfsFcntl(fildes, F_SETFD, FD_CLOEXEC));
        }
        LOCK(&m->system->fds.lock);
        unassert(
            fd = AddFd(&m->system->fds, fildes,
                       ((oflags & O_ACCMODE_LINUX) == O_RDWR_LINUX ? O_RDWR
                                                                   : O_WRONLY) |
                           (oflags & O_CLOEXEC_LINUX ? O_CLOEXEC : 0)));
        // linux says O_EXCL means it can't be given a name later on
        fd->linkable = !(oflags & O_EXCL_LINUX);
        UNLOCK(&m->system->fds.lock);
      } else {
        unassert(!VfsClose(tmpdir));
      }
    }
  } else {
    fildes = -1;
  }
  unassert(!pthread_sigmask(SIG_SETMASK, &oldss, 0));
  return fildes;
}

// Returns true if path is the /proc name of an unnamed O_TMPFILE that
// was polyfilled by SysTmpfile(), and therefore linkat() can name it.
bool IsTmpfilePath(struct Machine *m, const char *path, int *out_fildes) {
  int fildes;
  bool res;
  struct Fd *fd;
  char prefix[40];
  const char *p;
  if (StartsWith(path, "/proc/self/fd/")) {
    p = path + strlen("/proc/self/fd/");
  } else {
    snprintf(prefix, sizeof(prefix), "/proc/%d/fd/", m->system->pid);
    if (!StartsWith(path, prefix))
      return false;
    p = path + strlen(prefix);
  }
  if (!*p || strlen(p) > 9 || strspn(p, "0123456789") != strlen(p))
    return false;
  fildes = atoi(p);
  res = false;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes)))
    res = fd->linkable;
  UNLOCK(&m->system->fds.lock);
  *out_fildes = fildes;
  return res;
}

static int CopyFile(int in, int out) {
  char *buf;
  ssize_t rc;
  off_t off = 0;
  size_t i, got;
  if (!(buf = malloc(16384)))
    abort();
  for (;;) {
    if ((rc = VfsPread(in, buf, sizeof(buf), off)) == -1) {
      free(buf);
      return -1;
    }
    if (!(got = rc)) {
      free(buf);
      return 0;
    }
    for (i = 0; i < got; i += rc) {
      if ((rc = VfsWrite(out, buf + i, got - i)) == -1) {
        free(buf);
        return -1;
      }
    }
    off += got;
  }
}

// Gives a name to an unnamed O_TMPFILE.
//
// Linux can link an inode that has no names, but other hosts can't. So
// we copy it to a new file, and then change each of our file descriptors
// that refer to the old inode, to refer to the new one instead. That way
// the guest may continue writing to the file after linkat() is called.
//
// There's limits to this illusion. The inode number changes, and things
// we can't change will still refer to the old inode, i.e. shared memory
// mappings, and any descriptors that other processes inherited.
int LinkTmpfile(struct Machine *m, int fildes, int newdirfd,
                const char *newpath) {
  off_t pos;
  size_t dirlen;
  struct Dll *e;
  struct Fd *fd;
  int rc, tmp, err;
  const char *slash;
  struct stat st, st2;
  sigset_t ss, oldss;
  char *tmppath;
  dirlen = (slash = strrchr(newpath, '/')) ? slash + 1 - newpath : 0;
  if (!(tmppath = (char *)malloc(dirlen + 13)))
    return -1;
  memcpy(tmppath, newpath, dirlen);
  GenerateTmpName(tmppath + dirlen);
  // don't let signals kill us while the temporary name exists
  unassert(!sigfillset(&ss));
  unassert(!pthread_sigmask(SIG_BLOCK, &ss, &oldss));
  LOCK(&m->system->fds.lock);
  rc = -1;
  if ((fd = GetFd(&m->system->fds, fildes)) && !VfsFstat(fildes, &st) &&
      (tmp = VfsOpen(newdirfd, tmppath, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC,
                     0600)) != -1) {
    // the final name is created using link() so that it'll atomically
    // appear with its full content, or fail if the name already exists
    if (!CopyFile(fildes, tmp) &&                      //
        !VfsFchmod(tmp, st.st_mode & 07777) &&         //
        (pos = VfsSeek(fildes, 0, SEEK_CUR)) != -1 &&  //
        VfsSeek(tmp, pos, SEEK_SET) != -1 &&           //
        VfsFcntl(tmp, F_SETFL, VfsFcntl(fildes, F_GETFL)) != -1 &&
        !VfsLink(newdirfd, tmppath, newdirfd, newpath, 0)) {
      rc = 0;
    }
    err = errno;
    unassert(!VfsUnlink(newdirfd, tmppath, 0));
    if (!rc) {
      for (e = dll_first(m->system->fds.list); e;
           e = dll_next(m->system->fds.list, e)) {
        fd = FD_CONTAINER(e);
        if (fd->linkable && !VfsFstat(fd->fildes, &st2) &&
            st2.st_dev == st.st_dev && st2.st_ino == st.st_ino) {
          unassert(VfsDup2(tmp, fd->fildes) == fd->fildes);
          if (fd->oflags & O_CLOEXEC)
            unassert(!VfsFcntl(fd->fildes, F_SETFD, FD_CLOEXEC));
          fd->linkable = false;
        }
      }
    }
    VfsClose(tmp);
    errno = err;
  }
  UNLOCK(&m->system->fds.lock);
  unassert(!pthread_sigmask(SIG_SETMASK, &oldss, 0));
  free(tmppath);
  return rc;
}

#if !defined(O_PATH) && defined(O_SEARCH) && defined(O_EXEC)
// Polyfills O_PATH on hosts like macOS which have O_SEARCH and O_EXEC.
//
// Linux's O_PATH opens any file without needing read permission, which
// is used to get file descriptors for things like fstat(), fchdir(), or
// as the dirfd argument of *at() functions. The closest thing XNU has is
// O_SEARCH which only works on directories, and O_EXEC which only works
// on executable files. Otherwise we fall back to O_RDONLY, in which case
// O_NONBLOCK is used so that opening a fifo won't hang.
static int OpenPath(struct Machine *m, int dirfd, const char *path,
                    int sysflags) {
  int fd;
  RESTARTABLE(fd = VfsOpen(dirfd, path, sysflags | O_SEARCH, 0));
  if (fd != -1 || errno != ENOTDIR || (sysflags & O_DIRECTORY))
    return fd;
  RESTARTABLE(fd = VfsOpen(dirfd, path, sysflags | O_EXEC, 0));
  if (fd != -1 || errno != EACCES)
    return fd;
  RESTARTABLE(fd = VfsOpen(dirfd, path, sysflags | O_RDONLY | O_NONBLOCK, 0));
  return fd;
}
#endif

int SysOpenat(struct Machine *m, i32 dirfildes, i64 pathaddr, i32 oflags,
              i32 mode) {
  int lim;
  int fildes;
  int sysflags;
  struct Fd *fd;
  const char *path;
#ifndef O_TMPFILE
#ifndef DISABLE_NONPOSIX
  if ((oflags & O_TMPFILE_LINUX) == O_TMPFILE_LINUX) {
    return SysTmpfile(m, dirfildes, pathaddr, oflags & ~O_TMPFILE_LINUX, mode);
  }
#endif
#endif
#if !defined(O_PATH) && defined(O_SEARCH) && defined(O_EXEC)
  if (oflags & O_PATH_LINUX) {
    // linux ignores most flags when O_PATH is used, e.g. O_CREAT
    oflags &= O_CLOEXEC_LINUX | O_DIRECTORY_LINUX | O_NOFOLLOW_LINUX;
    if ((sysflags = XlatOpenFlags(oflags)) == -1)
      return -1;
    if (!(lim = GetFileDescriptorLimit(m->system)))
      return emfile();
    if (!(path = LoadStr(m, pathaddr)))
      return -1;
    fildes = OpenPath(m, GetDirFildes(dirfildes), path, sysflags);
  } else
#endif
  {
    if ((sysflags = XlatOpenFlags(oflags)) == -1)
      return -1;
    if (!(lim = GetFileDescriptorLimit(m->system)))
      return emfile();
    if (!(path = LoadStr(m, pathaddr)))
      return -1;
    RESTARTABLE(fildes =
                    VfsOpen(GetDirFildes(dirfildes), path, sysflags, mode));
  }
#if !defined(O_DIRECT) && defined(F_NOCACHE)
  if (fildes != -1 && (oflags & O_DIRECT_LINUX)) {
    unassert(!fcntl(fildes, F_NOCACHE, 1));
  }
#endif
  if (fildes != -1) {
    if (fildes >= lim) {
      close(fildes);
      fildes = emfile();
    } else {
      LOCK(&m->system->fds.lock);
      unassert(fd = AddFd(&m->system->fds, fildes, sysflags));
      fd->path = JoinPath(GetDirFildesPath(m->system, dirfildes), path);
      UNLOCK(&m->system->fds.lock);
    }
  } else {
#ifdef __FreeBSD__
    // Address FreeBSD divergence from IEEE Std 1003.1-2008 (POSIX.1)
    // in the case when O_NOFOLLOW is used, but fails due to symlink.
    if (errno == EMLINK) {
      errno = ELOOP;
    }
#endif
#ifdef __NetBSD__
    // Address NetBSD divergence from IEEE Std 1003.1-2008 (POSIX.1)
    // in the case when O_NOFOLLOW is used but fails due to symlink.
    if (errno == EFTYPE) {
      errno = ELOOP;
    }
#endif
  }
  return fildes;
}
