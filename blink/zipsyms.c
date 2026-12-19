/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2026 Justin Alexander Roberts Tunney                               │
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
#include <stdlib.h>
#include <string.h>
#include "dis.h"
#include "endian.h"
#include "log.h"
#include "macros.h"
#include "util.h"

// Extracts the symbol tables that Cosmopolitan's apelink program embeds
// in the zip central directory of actually portable executables.
//
// This lives in its own object file because it depends on zlib, which
// gets linked into blinkenlights, but not into the blink command.

#define kZipEocdMagic  0x06054b50
#define kZipEocdSize   22
#define kZipCfileMagic 0x02014b50
#define kZipCfileSize  46
#define kZipLfileMagic 0x04034b50
#define kZipLfileSize  30

#define kZipStored   0
#define kZipDeflated 8

static const u8 *FindZipEocd(const u8 *img, size_t size) {
  size_t i, stop;
  if (size < kZipEocdSize)
    return 0;
  i = size - kZipEocdSize;
  stop = i > 65535 ? i - 65535 : 0;
  for (;; --i) {
    if (Read32(img + i) == kZipEocdMagic &&
        (u64)Read32(img + i + 16) + Read32(img + i + 12) <= i) {
      return img + i;
    }
    if (i == stop)
      return 0;
  }
}

static const u8 *FindZipCfile(const u8 *img, const u8 *eocd, const char *name) {
  const u8 *p, *e;
  size_t namelen = strlen(name);
  p = img + Read32(eocd + 16);
  e = p + Read32(eocd + 12);
  while (e - p >= kZipCfileSize && Read32(p) == kZipCfileMagic) {
    size_t n = Read16(p + 28);
    size_t hdrsize = kZipCfileSize + n + Read16(p + 30) + Read16(p + 32);
    if (hdrsize > (size_t)(e - p))
      break;
    if (n == namelen && !memcmp(p + kZipCfileSize, name, n))
      return p;
    p += hdrsize;
  }
  return 0;
}

// Returns malloc'd content of x86-64 symbol table, or null if not found.
u8 *ReadZipSymtab(const u8 *img, size_t size, size_t *out_size) {
  u8 *res;
  bool ok;
  u64 off, data;
  u32 method, compsize, origsize;
  const u8 *eocd, *cf;
  if (!(eocd = FindZipEocd(img, size)))
    return 0;
  // fat binaries have a symbol table for each architecture, whereas old
  // single architecture binaries didn't bother to name which one it was
  if (!(cf = FindZipCfile(img, eocd, ".symtab.amd64")) &&
      !(cf = FindZipCfile(img, eocd, ".symtab"))) {
    return 0;
  }
  method = Read16(cf + 10);
  compsize = Read32(cf + 20);
  origsize = Read32(cf + 24);
  off = Read32(cf + 42);
  if (off + kZipLfileSize > size || Read32(img + off) != kZipLfileMagic)
    goto Corrupt;
  data = off + kZipLfileSize + Read16(img + off + 26) + Read16(img + off + 28);
  if (!origsize || data + compsize > size)
    goto Corrupt;
  if (!(res = (u8 *)malloc(origsize)))
    return 0;
  if (method == kZipStored) {
    if ((ok = compsize == origsize))
      memcpy(res, img + data, origsize);
  } else if (method == kZipDeflated) {
    ok = TryInflate(res, origsize, img + data, compsize);
  } else {
    ok = false;
  }
  if (ok) {
    *out_size = origsize;
    return res;
  }
  free(res);
Corrupt:
  LOGF("embedded zip symbol table is corrupt");
  return 0;
}
