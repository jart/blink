/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2023 Justin Alexander Roberts Tunney                               │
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
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "assert.h"
#include "builtin.h"
#include "dis.h"
#include "dll.h"
#include "elf.h"
#include "endian.h"
#include "fspath.h"
#include "loader.h"
#include "machine.h"
#include "map.h"
#include "overlays.h"
#include "util.h"
#include "vfs.h"

#define READ32(p) Read32((const u8 *)(p))
#define READ64(p) Read64((const u8 *)(p))

// figures out the difference between runtime and link addresses for a
// file mapping. we can't assume the mapping is of the first segment,
// since linkers often place the data segment at a file offset smaller
// than a page, in which case it too gets mapped from file offset zero.
static bool GetFileMapSkew(const Elf64_Ehdr_ *ehdr, size_t size,
                           const struct FileMap *fm, i64 *out_skew) {
  int i;
  u64 off, delta;
  bool found = false;
  const Elf64_Phdr_ *ph;
  // non-pie executables are always loaded at their link addresses. this
  // also matters for actually portable executables, since the file map
  // is of the ape file, whose file offsets don't correspond to the ones
  // in its program headers or in the elf .dbg file that's kept next to
  // it. so matching offsets would give us bogus skew, e.g. 0x4000 which
  // shifts every symbol and every unwind table entry by 16kb.
  if (Read16(ehdr->type) == ET_EXEC_) {
    *out_skew = 0;
    return true;
  }
  for (i = 0; i < Read16(ehdr->phnum); ++i) {
    if (!(ph = GetElfProgramHeaderAddress(ehdr, size, i)))
      continue;
    if ((u8 *)ph + sizeof(*ph) > (u8 *)ehdr + size)
      continue;
    if (Read32(ph->type) != PT_LOAD_)
      continue;
    off = Read64(ph->offset);
    if (off < (u64)fm->offset)
      continue;
    if ((delta = off - fm->offset) >= 65536)
      continue;
    if (!found || Read64(ph->filesz) + delta == (u64)fm->size) {
      *out_skew = fm->virt - (i64)(Read64(ph->vaddr) - delta);
      found = true;
      if (Read64(ph->filesz) + delta == (u64)fm->size)
        break;
    }
  }
  return found;
}

// maps elf file and either loads its symbols and unwind info, or only
// loads its unwind info. returns false if file couldn't be loaded.
static bool LoadElfFile(struct System *s, struct FileMap *fm, const char *path,
                        bool unwindonly) {
  int fd;
  i64 skew;
  void *map;
  bool ok = false;
  struct stat st;
  int oflags = O_RDONLY | O_CLOEXEC | O_NOCTTY;
  if ((fd = VfsOpen(AT_FDCWD, path, oflags, 0)) == -1) {
    if (errno != ENOENT)
      ELF_LOGF("%s: open failed: %s", path, DescribeHostErrno(errno));
    return false;
  }
  if (VfsFstat(fd, &st) != -1 &&
      (map = Mmap(0, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0, "debug")) !=
          MAP_FAILED) {
    if (st.st_size >= sizeof(Elf64_Ehdr_) && READ32(map) == READ32("\177ELF") &&
        GetFileMapSkew((Elf64_Ehdr_ *)map, st.st_size, fm, &skew)) {
      if (unwindonly) {
        UnwindLoadElf(&s->dis->unwind, (Elf64_Ehdr_ *)map, st.st_size, skew);
      } else {
        DisLoadElf(s->dis, (Elf64_Ehdr_ *)map, st.st_size, skew);
        if (s->onsymbols) {
          s->onsymbols(s);
        }
      }
      ok = true;
    } else {
      ELF_LOGF("%s: not a valid elf image", path);
    }
    unassert(!Munmap(map, st.st_size));
  } else {
    ELF_LOGF("%s: mmap failed: %s", path, DescribeHostErrno(errno));
  }
  unassert(!VfsClose(fd));
  return ok;
}

static void LoadFileMapSymbols(struct System *s, struct FileMap *fm) {
  char pathdbg[PATH_MAX];
  if (fm->offset)
    return;
  long tables;
  snprintf(pathdbg, sizeof(pathdbg), "%s.dbg", fm->path);
  tables = s->dis->unwind.i;
  if (LoadElfFile(s, fm, pathdbg, false)) {
    // cosmo style concomitant EXE.dbg files are complete elf images, so
    // they're the best place to get .eh_frame. however objcopy's option
    // --only-keep-debug turns .eh_frame into SHT_NOBITS, in which case
    // we still need to get it from the original executable or library
    if (s->dis->unwind.i == tables) {
      LoadElfFile(s, fm, fm->path, true);
    }
  } else {
    LoadElfFile(s, fm, fm->path, false);
  }
}

// returns true if file map is what the loader created for the first load
// segment of a non-pie executable. we can't just check for file offset
// zero, because apelink puts the segments of fat binaries further in.
static bool IsFirstSegment(const Elf64_Ehdr_ *ehdr, size_t size,
                           const struct FileMap *fm) {
  int i;
  i64 vaddr;
  const Elf64_Phdr_ *ph;
  // LoadProgram() only maps the boot sector of ape binaries in real mode
  if (!fm->offset && fm->size == 512)
    return true;
  for (i = 0; i < Read16(ehdr->phnum); ++i) {
    if (!(ph = GetElfProgramHeaderAddress(ehdr, size, i)))
      continue;
    if ((u8 *)ph + sizeof(*ph) > (u8 *)ehdr + size)
      continue;
    if (Read32(ph->type) != PT_LOAD_)
      continue;
    vaddr = Read64(ph->vaddr);
    return fm->virt <= vaddr && vaddr < fm->virt + fm->size &&
           vaddr - fm->virt == (i64)Read64(ph->offset) - fm->offset;
  }
  return false;
}

// loads symbols for actually portable executables, which hide their elf
// header in a printf statement and have no section headers. the symbols
// come from the .dbg file if there is one, otherwise we use the symbol
// table apelink embeds in the zip. returns false if file isn't an ape.
static bool LoadApeSymbols(struct System *s, struct FileMap *fm) {
  int fd;
  u8 *tab;
  void *map;
  char tmp[64];
  struct stat st;
  size_t tabsize = 0;
  Elf64_Ehdr_ *ehdr;
  bool isape = false;
  char pathdbg[PATH_MAX];
  if (fm->offset < 0)
    return false;  // not a real file, e.g. [stack]
  if ((fd = VfsOpen(AT_FDCWD, fm->path, O_RDONLY | O_CLOEXEC | O_NOCTTY, 0)) ==
      -1) {
    return false;
  }
  if (VfsFstat(fd, &st) != -1 && st.st_size >= 4096 &&
      (map = Mmap(0, st.st_size, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0,
                  "debug")) != MAP_FAILED) {
    ehdr = (Elf64_Ehdr_ *)map;
    if (READ64(map) == READ64("MZqFpD='") ||
        READ64(map) == READ64("jartsr='")) {
      if (GetElfHeader(tmp, fm->path, (const char *)map) != -1) {
        memcpy(map, tmp, 64);
        isape = true;
      }
    } else if (READ32(map) == READ32("\177ELF")) {
      // ape binaries become elf when they're assimilated
      isape = Read16(ehdr->type) == ET_EXEC_ && !Read16(ehdr->shnum);
    }
    if (isape && (isape = IsFirstSegment(ehdr, st.st_size, fm))) {
      snprintf(pathdbg, sizeof(pathdbg), "%s.dbg", fm->path);
      if (!LoadElfFile(s, fm, pathdbg, false)) {
        tab = s->readzipsymtab
                  ? s->readzipsymtab((const u8 *)map, st.st_size, &tabsize)
                  : 0;
        DisLoadApe(s->dis, ehdr, st.st_size, tab, tabsize);
        free(tab);
        if (s->onsymbols) {
          s->onsymbols(s);
        }
      }
    }
    unassert(!Munmap(map, st.st_size));
  }
  unassert(!VfsClose(fd));
  return isape;
}

void LoadDebugSymbols(struct System *s) {
  struct Dll *e;
  unassert(s->dis);
  s->onfilemap = LoadFileMapSymbols;
  for (e = dll_first(s->filemaps); e; e = dll_next(s->filemaps, e)) {
    if (!LoadApeSymbols(s, FILEMAP_CONTAINER(e))) {
      LoadFileMapSymbols(s, FILEMAP_CONTAINER(e));
    }
  }
}
