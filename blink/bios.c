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
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "blink/assert.h"
#include "blink/bda.h"
#include "blink/biosrom.h"
#include "blink/blinkenlights.h"
#include "blink/bus.h"
#include "blink/cga.h"
#include "blink/endian.h"
#include "blink/flags.h"
#include "blink/loader.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/mda.h"
#include "blink/pty.h"
#include "blink/timespec.h"
#include "blink/util.h"
#include "blink/vfs.h"
#include "blink/vga.h"

static const struct Chs {
  ssize_t imagesize;
  short c, h, s;
  bool isfloppy;
} kChs[] = {
    {163840, 40, 1, 8, true},    //
    {184320, 40, 1, 9, true},    //
    {327680, 40, 2, 8, true},    //
    {368640, 40, 2, 9, true},    //
    {737280, 80, 2, 9, true},    //
    {1228800, 80, 2, 15, true},  //
    {1474560, 80, 2, 18, true},  //
    {2949120, 80, 2, 36, true},  //
};

// a: b: are floppy drives 0x00 0x01, c: d: are hard drives 0x80 0x81
struct Drive {
  char *path;     // host path of disk image, or null if not attached
  char **images;  // disk images that can be swapped into this drive
  int count;      // number of images
  int cur;        // index of image currently in drive
  bool changed;   // image was swapped and guest hasn't noticed yet
  int fd;         // -1 until first i/o
  bool readonly;  // image file isn't writable
  bool isfloppy;  // drive a: or b:
  off_t size;     // size of image in bytes
  int cyls, heads, sects;
};

static struct Drive drives[4];
static bool drivesinit;
static u8 disklaststatus;  // for int 0x13 ah=0x01

static u64 prevday = 0;  // day number of last call to int 0x1A, ah = 0, for
                         // calculating elapsed midnight count

static int GetDriveIndex(u8 drive) {
  switch (drive) {
    case 0x00:
      return 0;
    case 0x01:
      return 1;
    case 0x80:
      return 2;
    case 0x81:
      return 3;
    default:
      return -1;
  }
}

// Attaches disk image at path to drive letter, e.g. 'a' or 'c'. If
// the drive already has an image, then this one is added to the list
// of images that can be swapped into the drive (see SwapBiosDisk).
bool SetBiosDrive(int letter, const char *path) {
  int i;
  char **images;
  struct Drive *d;
  letter |= 0x20;
  if (letter < 'a' || letter > 'd')
    return false;
  i = letter - 'a';
  d = drives + i;
  if (!(images = (char **)realloc(d->images, (d->count + 1) * sizeof(*images))))
    return false;
  d->images = images;
  d->images[d->count++] = strdup(path);
  if (!d->path) {
    d->path = d->images[0];
    d->fd = -1;
  }
  d->isfloppy = i < 2;
  drivesinit = true;
  return true;
}

// Swaps the next disk image into a drive, e.g. when the guest asks
// for the next installation diskette. Returns the image now in the
// drive (and its position in the list) or null if there's no other.
const char *SwapBiosDisk(int letter, int *out_index, int *out_count) {
  struct Drive *d;
  letter |= 0x20;
  if (letter < 'a' || letter > 'd')
    return 0;
  d = drives + (letter - 'a');
  if (d->count < 2)
    return 0;
  if (d->fd != -1) {
    close(d->fd);
    d->fd = -1;
  }
  d->cur = (d->cur + 1) % d->count;
  d->path = d->images[d->cur];
  d->changed = true;
  LOGF("disk swap: drive %c: now has %s (%d/%d)", letter, d->path, d->cur + 1,
       d->count);
  *out_index = d->cur;
  *out_count = d->count;
  return d->path;
}

// Returns path of disk image to boot, i.e. a: if attached, otherwise c:
const char *GetBiosBootPath(void) {
  if (drives[0].path)
    return drives[0].path;
  if (drives[2].path)
    return drives[2].path;
  return 0;
}

static void InitDrives(void) {
  int i;
  struct stat st;
  if (drivesinit)
    return;
  drivesinit = true;
  // legacy `blinkenlights -r IMAGE` usage: image is floppy drive a: if
  // its size is a standard floppy format, otherwise it's hard drive c:
  unassert(!VfsStat(AT_FDCWD, m->system->elf.prog, &st, 0));
  for (i = 0; i < ARRAYLEN(kChs); ++i) {
    if (st.st_size == kChs[i].imagesize) {
      break;
    }
  }
  SetBiosDrive(i < ARRAYLEN(kChs) ? 'a' : 'c', m->system->elf.prog);
}

static u8 GetBootDrive(void) {
  InitDrives();
  return drives[0].path ? 0x00 : 0x80;
}

static int CountDrives(bool floppies) {
  int i, n;
  InitDrives();
  for (n = 0, i = floppies ? 0 : 2; i < (floppies ? 2 : 4); ++i) {
    n += !!drives[i].path;
  }
  return n;
}

static int OpenDrive(struct Drive *d) {
  int i;
  struct stat st;
  if (d->fd != -1)
    return d->fd;
  d->readonly = false;
  if ((d->fd = open(d->path, O_RDWR | O_CLOEXEC)) == -1) {
    d->readonly = true;
    d->fd = open(d->path, O_RDONLY | O_CLOEXEC);
  }
  if (d->fd == -1) {
    LOGF("failed to open disk image %s: %s", d->path, DescribeHostErrno(errno));
    return -1;
  }
  unassert(!fstat(d->fd, &st));
  d->size = st.st_size;
  if (d->isfloppy) {
    d->heads = 2;
    d->sects = 18;
    for (i = 0; i < ARRAYLEN(kChs); ++i) {
      if (d->size == kChs[i].imagesize) {
        d->heads = kChs[i].h;
        d->sects = kChs[i].s;
        break;
      }
    }
  } else {
    d->heads = 16;  // following QEMU
    d->sects = 63;
  }
  // like a real bios, leftover sectors past the last whole cylinder are
  // left out of the chs geometry (they're still reachable through lba)
  d->cyls = d->size / (512 * d->heads * d->sects);
  if (d->isfloppy && d->size % (512 * d->heads * d->sects))
    ++d->cyls;  // nonstandard floppy image
  d->cyls = MAX(1, MIN(1024, d->cyls));
  return d->fd;
}

// Maps BIOS drive number to its attached disk image, or returns null.
static struct Drive *GetDisk(u8 drive) {
  int i;
  InitDrives();
  if ((i = GetDriveIndex(drive)) == -1 || !drives[i].path ||
      OpenDrive(drives + i) == -1)
    return 0;
  return drives + i;
}

static void GetDiskGeometry(struct Drive *d, int *cyls, int *heads,
                            int *sects) {
  *cyls = d->cyls;
  *heads = d->heads;
  *sects = d->sects;
}

static i64 GetDiskSectors(struct Drive *d) {
  return ROUNDUP(d->size, 512) / 512;
}

static void OnDiskServiceReset(void) {
  m->ah = 0x00;
  SetCarry(false);
}

static void OnDiskServiceBadCommand(void) {
  m->ah = 0x01;
  SetCarry(true);
}

// Transfers sectors between real memory and disk.
// Returns BIOS status code (0 on success) and sets *done.
static int TransferSectors(struct Drive *d, bool iswrite, i64 addr, i64 lba,
                           i64 sectors, i64 *done) {
  i64 size, offset, rc, n;
  *done = 0;
  size = sectors * 512;
  offset = lba * 512;
  if (addr < 0 || addr >= kRealSize || size > kRealSize ||
      addr + size > kRealSize) {
    LOGF("bios disk %s exceeded real memory", iswrite ? "write" : "read");
    return 0x02;  // cannot find address mark
  }
  LOGF("disk %s %s lba=%" PRId64 " sectors=%" PRId64, d->path,
       iswrite ? "write" : "read", lba, sectors);
  if (d->changed) {
    LOGF("disk %s reporting disk changed (status 06h)", d->path);
    d->changed = false;
    return 0x06;  // disk changed
  }
  if (iswrite && d->readonly)
    return 0x03;  // write protected
  if (offset >= d->size)
    return 0x04;  // sector not found
  n = MIN(size, d->size - offset);
  errno = 0;
  if (iswrite) {
    SetReadAddr(m, addr, n);
    rc = pwrite(d->fd, m->system->real + addr, n, offset);
  } else {
    rc = pread(d->fd, m->system->real + addr, n, offset);
  }
  if (rc < 0) {
    LOGF("bios %s sectors failed: %s", iswrite ? "write" : "read",
         DescribeHostErrno(errno));
    return iswrite ? 0xCC : 0x0d;  // write fault / invalid number of sectors
  }
  if (!iswrite) {
    n = ROUNDUP(rc, 512);
    if (n != rc) {
      memset(m->system->real + addr + rc, 0, n - rc);
    }
    SetWriteAddr(m, addr, n);
  } else {
    n = rc / 512 * 512;
  }
  *done = n / 512;
  if (*done != sectors) {
    LOGF("bios %s sectors: partial transfer %" PRId64 " sectors",
         iswrite ? "write" : "read", *done);
    return 0x04;  // sector not found
  }
  return 0x00;
}

static void OnDiskServiceGetParams(void) {
  int cyls, heads, sects;
  struct Drive *disk;
  size_t lastsector, lastcylinder, lasthead;
  u8 drive = m->dl;
  if (!(disk = GetDisk(drive))) {
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
    return;
  }
  GetDiskGeometry(disk, &cyls, &heads, &sects);
  lastcylinder = cyls - 1;
  lasthead = heads - 1;
  lastsector = sects;
  m->dl = CountDrives(!(drive & 0x80));
  m->dh = lasthead;
  m->cl = lastcylinder >> 8 << 6 | lastsector;
  m->ch = lastcylinder;
  m->ah = 0;
  if ((drive & 0x80) == 0) {
    u32 ddpt = GetDefaultBiosDisketteParamTable();
    m->bl = 4;  // CMOS drive type: 1.4M floppy
    m->es.sel = ddpt >> 16;
    m->es.base = ddpt >> 16 << 4;
    Put16(m->di, (u16)ddpt);
  }
  SetCarry(false);
}

static void OnDiskServiceGetType(void) {
  i64 sectors;
  struct Drive *disk = GetDisk(m->dl);
  if (!disk) {
    m->ah = 0x00;  // no such drive
  } else if ((m->dl & 0x80) == 0) {
    m->ah = 0x02;  // floppy with change-line support
  } else {
    sectors = GetDiskSectors(disk);
    Put16(m->cx, sectors >> 16);
    Put16(m->dx, sectors);
    m->ah = 0x03;  // fixed disk
  }
  SetCarry(false);
}

static void OnDiskServiceReadWriteSectors(bool iswrite) {
  i64 done, lba;
  int cyls, heads, sects, head, cylinder, sector;
  struct Drive *disk;
  u8 drive = m->dl;
  if (!(disk = GetDisk(drive))) {
    m->al = 0x00;
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
    return;
  }
  GetDiskGeometry(disk, &cyls, &heads, &sects);
  head = m->dh;
  cylinder = (m->cl & 192) << 2 | m->ch;
  sector = (m->cl & 63) - 1;
  lba = ((i64)cylinder * heads + head) * sects + sector;
  ELF_LOGF("bios %s sectors %d @ sector %d cylinder %d head %d"
           " drive %#x lba %" PRId64,
           iswrite ? "write" : "read", m->al, sector, cylinder, head, drive,
           lba);
  if (sector < 0) {
    m->al = 0x00;
    m->ah = 0x04;  // sector not found
    SetCarry(true);
    return;
  }
  m->ah = TransferSectors(disk, iswrite, m->es.base + Get16(m->bx), lba, m->al,
                          &done);
  m->al = done;
  SetCarry(m->ah != 0);
}

static void OnDiskServiceProbeExtended(void) {
  u16 magic = Get16(m->bx);
  if (magic == 0x55AA && GetDisk(m->dl)) {
    Put16(m->bx, 0xAA55);
    Put16(m->cx, 0x0001);  // supports fixed disk access subset
    m->ah = 0x30;
    SetCarry(false);
  } else {
    m->ah = 0x01;
    SetCarry(true);
  }
}

static void OnDiskServiceReadWriteSectorsExtended(bool iswrite) {
  struct Drive *disk;
  u8 pkt_size, *pkt;
  i64 pkt_addr, addr, sectors, lba, done;
  pkt_addr = m->ds.base + Get16(m->si);
  if (pkt_addr + 0x18 > kRealSize) {
    m->ah = 0x01;
    SetCarry(true);
    return;
  }
  SetReadAddr(m, pkt_addr, 1);
  pkt = m->system->real + pkt_addr;
  pkt_size = Get8(pkt);
  if ((pkt_size != 0x10 && pkt_size != 0x18) || Get8(pkt + 1) != 0) {
    m->ah = 0x01;
    SetCarry(true);
    return;
  }
  SetReadAddr(m, pkt_addr, pkt_size);
  addr = Read32(pkt + 4);
  if (addr == 0xFFFFFFFF && pkt_size == 0x18) {
    addr = Read64(pkt + 0x10);
  } else {
    addr = (addr >> 16 << 4) + (addr & 0xFFFF);
  }
  sectors = Read16(pkt + 2);
  lba = Read64(pkt + 8);
  ELF_LOGF("bios %s sector ext drive=%#x lba=%" PRId64 " sectors=%" PRId64,
           iswrite ? "write" : "read", m->dl, lba, sectors);
  if (!(disk = GetDisk(m->dl))) {
    m->ah = 0x80;  // drive not ready
    done = 0;
  } else if (lba < 0 || lba > GetDiskSectors(disk)) {
    m->ah = 0x04;  // sector not found
    done = 0;
  } else {
    m->ah = TransferSectors(disk, iswrite, addr, lba, sectors, &done);
  }
  if (done != sectors) {
    SetWriteAddr(m, pkt_addr + 2, 2);
    Write16(pkt + 2, done);
  }
  SetCarry(m->ah != 0);
}

static void OnDiskServiceGetParamsExtended(void) {
  int cyls, heads, sects;
  struct Drive *disk;
  u8 *buf;
  i64 buf_addr = m->ds.base + Get16(m->si);
  if (!(disk = GetDisk(m->dl))) {
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
    return;
  }
  if (buf_addr + 0x1A > kRealSize) {
    m->ah = 0x01;
    SetCarry(true);
    return;
  }
  buf = m->system->real + buf_addr;
  SetReadAddr(m, buf_addr, 2);
  if (Read16(buf) < 0x1A) {
    m->ah = 0x01;
    SetCarry(true);
    return;
  }
  GetDiskGeometry(disk, &cyls, &heads, &sects);
  SetWriteAddr(m, buf_addr, 0x1A);
  Write16(buf + 0x00, 0x1A);
  Write16(buf + 0x02, 0x0002);  // chs information is valid
  Write32(buf + 0x04, cyls);
  Write32(buf + 0x08, heads);
  Write32(buf + 0x0C, sects);
  Write64(buf + 0x10, GetDiskSectors(disk));
  Write16(buf + 0x18, 512);
  m->ah = 0x00;
  SetCarry(false);
}

static void OnDiskServiceGetStatus(void) {
  m->ah = disklaststatus;
  SetCarry(disklaststatus != 0);
}

// Handles operations that need no work beyond the drive existing, e.g.
// seek, recalibrate, test drive ready, set media type, etc.
static void OnDiskServiceNop(void) {
  if (GetDisk(m->dl)) {
    m->ah = 0x00;
    SetCarry(false);
  } else {
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
  }
}

static void OnDiskServiceVerifySectors(void) {
  i64 lba;
  int cyls, heads, sects, sector;
  struct Drive *disk;
  if (!(disk = GetDisk(m->dl))) {
    m->al = 0x00;
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
    return;
  }
  GetDiskGeometry(disk, &cyls, &heads, &sects);
  sector = (m->cl & 63) - 1;
  lba = ((i64)((m->cl & 192) << 2 | m->ch) * heads + m->dh) * sects + sector;
  if (sector < 0 || lba + m->al > GetDiskSectors(disk)) {
    m->al = 0x00;
    m->ah = 0x04;  // sector not found
    SetCarry(true);
    return;
  }
  m->ah = 0x00;  // al keeps the number of sectors verified
  SetCarry(false);
}

static void OnDiskServiceFormatTrack(void) {
  struct Drive *disk;
  if (!(disk = GetDisk(m->dl))) {
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
  } else if (disk->readonly) {
    m->ah = 0x03;  // write protected
    SetCarry(true);
  } else {
    m->ah = 0x00;  // sectors are always "formatted"
    SetCarry(false);
  }
}

static void OnDiskServiceDetectChange(void) {
  struct Drive *disk;
  if (!(disk = GetDisk(m->dl))) {
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
  } else if (disk->changed) {
    disk->changed = false;
    m->ah = 0x06;  // disk changed
    SetCarry(true);
  } else {
    m->ah = 0x00;  // disk not changed
    SetCarry(false);
  }
}

static void OnDiskServiceSetMediaType(void) {
  u32 ddpt;
  if (!GetDisk(m->dl) || (m->dl & 0x80)) {
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
    return;
  }
  ddpt = GetDefaultBiosDisketteParamTable();
  m->es.sel = ddpt >> 16;
  m->es.base = ddpt >> 16 << 4;
  Put16(m->di, (u16)ddpt);
  m->ah = 0x00;
  SetCarry(false);
}

static void OnDiskServiceVerifySectorsExtended(void) {
  i64 pkt_addr = m->ds.base + Get16(m->si);
  struct Drive *disk;
  if (!(disk = GetDisk(m->dl))) {
    m->ah = 0x80;  // drive not ready
    SetCarry(true);
  } else if (pkt_addr + 0x10 > kRealSize ||
             Read64(m->system->real + pkt_addr + 8) +
                     Read16(m->system->real + pkt_addr + 2) >
                 (u64)GetDiskSectors(disk)) {
    m->ah = 0x04;  // sector not found
    SetCarry(true);
  } else {
    SetReadAddr(m, pkt_addr, 0x10);
    m->ah = 0x00;
    SetCarry(false);
  }
}

static void OnDiskService2(void);

static const char *GetDiskName(u8 drive) {
  const char *p, *q;
  int i = GetDriveIndex(drive);
  if (i == -1 || !(p = drives[i].path))
    return "(none)";
  return (q = strrchr(p, '/')) ? q + 1 : p;
}

static void OnDiskService(void) {
  u8 ah = m->ah, al = m->al, dl = m->dl, dh = m->dh;
  u16 cx = Get16(m->cx);
  OnDiskService2();
  LOGF(
      "int13 ah=%02x al=%02x cx=%04x dh=%02x dl=%02x [%s] -> ah=%02x al=%02x%s",
      ah, al, cx, dh, dl, GetDiskName(dl), m->ah, m->al,
      GetFlag(m->flags, FLAGS_CF) ? " CARRY" : "");
}

static void OnDiskService2(void) {
  if (m->ah == 0x01) {
    OnDiskServiceGetStatus();
    return;
  }
  switch (m->ah) {
    case 0x00:
    case 0x0D:  // alternate reset
      OnDiskServiceReset();
      break;
    case 0x04:
      OnDiskServiceVerifySectors();
      break;
    case 0x05:
      OnDiskServiceFormatTrack();
      break;
    case 0x0C:  // seek
    case 0x10:  // test drive ready
    case 0x11:  // recalibrate
    case 0x17:  // set disk type for format
    case 0x47:  // extended seek
      OnDiskServiceNop();
      break;
    case 0x16:
      OnDiskServiceDetectChange();
      break;
    case 0x18:
      OnDiskServiceSetMediaType();
      break;
    case 0x44:
      OnDiskServiceVerifySectorsExtended();
      break;
    case 0x02:
      OnDiskServiceReadWriteSectors(false);
      break;
    case 0x03:
      OnDiskServiceReadWriteSectors(true);
      break;
    case 0x08:
      OnDiskServiceGetParams();
      break;
    case 0x15:
      OnDiskServiceGetType();
      break;
    case 0x41:
      OnDiskServiceProbeExtended();
      break;
    case 0x42:
      OnDiskServiceReadWriteSectorsExtended(false);
      break;
    case 0x43:
      OnDiskServiceReadWriteSectorsExtended(true);
      break;
    case 0x48:
      OnDiskServiceGetParamsExtended();
      break;
    default:
      OnDiskServiceBadCommand();
      break;
  }
  disklaststatus = GetFlag(m->flags, FLAGS_CF) ? m->ah : 0;
}

#define page_offsetw() 0  // TODO(ghaerr): implement screen pages
#define video_ram()    (m->system->real + ((vidya == 7) ? 0xb0000 : 0xb8000))
#define ATTR_DEFAULT   0x07

/* clear screen from x1,y1 up to but not including x2, y2 */
static void VidyaServiceClearScreen(int x1, int y1, int x2, int y2, u8 attr) {
  int x, y, xn;
  u16 *vram;
  unassert(x1 >= 0 && x1 <= BdaCols);
  unassert(x2 >= 0 && x2 <= BdaCols);
  unassert(y1 >= 0 && y1 <= BdaLines);
  unassert(y2 >= 0 && y2 <= BdaLines);
  vram = (u16 *)video_ram();
  xn = BdaCols;
  for (y = y1; y < y2; y++) {
    for (x = x1; x < x2; x++) {
      vram[page_offsetw() + y * xn + x] = ' ' | (attr << 8);
    }
  }
}

/* clear line y from x1 up to and including x2 to attribute attr */
static void VidyaServiceClearLine(int x1, int x2, int y, u8 attr) {
  int x, xn;
  u16 *vram;
  unassert(x1 >= 0 && x1 < BdaCols);
  unassert(x2 >= 0 && x2 < BdaCols);
  unassert(y >= 0 && y < BdaLines);
  vram = (u16 *)video_ram();
  xn = BdaCols;
  for (x = x1; x <= x2; x++) {
    vram[page_offsetw() + y * xn + x] = ' ' | (attr << 8);
  }
}

/* scroll video ram up from line y1 up to and including line y2 */
static void VidyaServiceScrollUp(int y1, int y2, u8 attr) {
  int xn, pitch;
  u8 *vid;
  unassert(y1 >= 0 && y1 < BdaLines);
  unassert(y2 >= 0 && y2 < BdaLines);
  xn = BdaCols;
  vid = video_ram() + (page_offsetw() + y1 * xn) * 2;
  pitch = xn * 2;
  memcpy(vid, vid + pitch, (BdaLines - y1) * pitch);
  VidyaServiceClearLine(0, xn - 1, y2, attr);
}

/* scroll adapter RAM down from line y1 up to and including line y2 */
static void VidyaServiceScrollDown(int y1, int y2, u8 attr) {
  int y, xn, pitch;
  u8 *vid;
  unassert(y1 >= 0 && y1 < BdaLines);
  unassert(y2 >= 0 && y2 < BdaLines);
  xn = BdaCols;
  vid = video_ram() + (page_offsetw() + (BdaLines - 1) * xn) * 2;
  pitch = xn * 2;
  y = y2;
  while (--y >= y1) {
    memcpy(vid, vid - pitch, pitch);
    vid -= pitch;
  }
  VidyaServiceClearLine(0, xn - 1, y1, attr);
}

static void OnVidyaServiceScrollUp(void) {
  unsigned i, n;
  unassert(m->cl < BdaCols);
  unassert(m->ch < BdaLines);
  unassert(m->dl < BdaCols);
  unassert(m->dh < BdaLines);
  n = m->al;
  if (n > BdaLines)
    n = BdaLines;
  if (n == 0) {
    VidyaServiceClearScreen(m->cl, m->ch, m->dl + 1, m->dh + 1, m->bh);
  } else {
    for (i = n; i; i--) {
      VidyaServiceScrollUp(m->ch, m->dh, m->bh);
    }
  }
}

static void OnVidyaServiceScrollDown(void) {
  unsigned i, n;
  unassert(m->cl < BdaCols);
  unassert(m->ch < BdaLines);
  unassert(m->dl < BdaCols);
  unassert(m->dh < BdaLines);
  n = m->al;
  if (n > BdaLines)
    n = BdaLines;
  if (n == 0) {
    VidyaServiceClearScreen(m->cl, m->ch, m->dl + 1, m->dh + 1, m->bh);
  } else {
    for (i = n; i; i--) {
      VidyaServiceScrollDown(m->ch, m->dh, m->bh);
    }
  }
}

/* write char/attr to video adapter ram */
static void VidyaServiceWriteCharacter(u8 ch, u8 attr, int n, bool useattr) {
  int x, y, xn, offset;
  u8 *vram;
  x = BdaCurx;
  y = BdaCury;
  unassert(y < BdaLines);
  unassert(x < BdaCols);
  xn = BdaCols;
  vram = video_ram();
  while (n-- > 0) {
    offset = page_offsetw() + (y * xn + x) * 2;
    vram[offset] = ch;
    if (useattr) {
      vram[offset + 1] = attr;
    }
    if (++x >= xn) {
      x = 0;
      y++;
    }
  }
}

/* write char only (no attribute) as teletype output */
static void VidyaServiceWriteTeletype(u8 ch) {
  u8 attr;
  u8 *vram;
  int x, y, xn;
  x = BdaCurx;
  y = BdaCury;
  unassert(y < BdaLines);
  unassert(x < BdaCols);
  xn = BdaCols;
  vram = video_ram();
  switch (ch) {
    case '\r':
      x = 0;
      goto update;
    case '\n':
      goto scroll;
    case '\b':
      if (x > 0) {
        x--;
      }
      goto update;
    case '\0':
    case '\a':
      return;
  }
  vram[page_offsetw() + (y * xn + x) * 2] = ch;
  if (++x >= xn) {
    x = 0;
  scroll:
    if (++y >= BdaLines) {
      y = BdaLines - 1;
      attr = vram[page_offsetw() + ((y * xn + BdaCols - 1) * 2) + 1];
      VidyaServiceScrollUp(0, BdaLines - 1, attr);
    }
  }
update:
  SetBdaCurx(x);
  SetBdaCury(y);
}

void VidyaServiceSetMode(int mode) {
  int cols, lines;
  bool noclear = false;
  if (mode != kModePty) {
    noclear = mode & 0x80;  // int 0x10 ah=0 al bit 7 keeps video memory
    mode &= 0x7F;
  }
  switch (mode) {
    case 0:  // CGA 40x25 16-gray
    case 1:  // CGA 40x25 16-color
      cols = 40;
      break;
    case 2:  // CGA 80x25 16-gray
    case 3:  // CGA 80x25 16-color
    case 7:  // MDA 80x25 4-gray
      cols = 80;
      break;
    case kVgaMode13:  // VGA 320x200 256-color (bios text is 40x25)
      cols = 40;
      break;
    case kModePty:
      cols = 0;
      break;
    default:
      LOGF("video mode %#x isn't supported", mode);
      return;
  }
  vidya = mode;
  if (!SpyAddress(m, 0xB0000)) {
    LOGF("maybe you forgot -r flag");
    return;
  }
  ptyisenabled = true;
  if (mode == kModePty) {
    pty->conf &= ~kPtyNocursor;
    return;
  }
  lines = 25;
  SetBdaVmode(mode);
  SetBdaLines(lines);  // EGA BIOS - max valid line #
  SetBdaCols(cols);
  SetBdaPagesz(mode == kVgaMode13 ? kVgaPixels : cols * BdaLines * 2);
  SetBdaCurpage(0);
  SetBdaCurx(0);
  SetBdaCury(0);
  SetBdaCurstart(5);  // cursor ▂ scan lines 5..7 of 0..7
  SetBdaCurend(7);
  SetBdaCrtc(0x3D4);
  if (mode == kVgaMode13) {
    ResetVgaPalette();
    if (!noclear) {
      memset(m->system->real + kVgaBase, 0, kVgaPixels);
      SetWriteAddr(m, kVgaBase, kVgaPixels);
    }
  } else if (!noclear) {
    VidyaServiceClearScreen(0, 0, cols, BdaLines, ATTR_DEFAULT);
  }
}

static void OnVidyaServiceGetMode(void) {
  m->al = vidya;
  m->ah = BdaCols;
  m->bh = 0;  // page
}

static void OnVidyaServiceSetCursorType(void) {
  if (vidya == kModePty) {
    if (m->ch & 0x20) {
      pty->conf |= kPtyNocursor;
    } else {
      pty->conf &= ~kPtyNocursor;
    }
  } else {
    SetBdaCurstart(m->ch);
    SetBdaCurend(m->cl);
  }
}

static void OnVidyaServiceSetCursorPosition(void) {
  int x, y;
  x = m->dl;
  y = m->dh;
  if (vidya == kModePty) {
    PtySetX(pty, x);
    PtySetY(pty, y);
  } else {
    SetBdaCurx(x);
    SetBdaCury(y);
  }
}

static void OnVidyaServiceGetCursorPosition(void) {
  if (vidya == kModePty) {
    m->dh = pty->y;
    m->dl = pty->x;
    // cursor ▂ scan lines 5..7 of 0..7 and hidden bit 0x20
    m->ch = 5 | !!(pty->conf & kPtyNocursor) << 5;
    m->cl = 7;
  } else {
    m->dh = BdaCury;
    m->dl = BdaCurx;
    m->ch = BdaCurstart;
    m->cl = BdaCurend;
  }
}

static void OnVidyaServiceReadCharacter(void) {
  u16 *vram;
  u16 chattr;
  int x, y, xn;
  x = BdaCurx;
  y = BdaCury;
  xn = BdaCols;
  vram = (u16 *)video_ram();
  chattr = vram[page_offsetw() + y * xn + x];
  Put16(m->ax, chattr);
}

/* write character and possibly attribute, no cursor change */
static void OnVidyaServiceWriteCharacter(bool useattr) {
  int i, n;
  u64 w;
  char *p, buf[32];
  if (vidya != kModePty) {
    n = Get16(m->cx);
    unassert(n > 0 && n + BdaCurx <= BdaCols);
    unassert(BdaCury < BdaLines);
    VidyaServiceWriteCharacter(m->al, m->bl, n, useattr);
    return;
  }
  p = buf;
  p += FormatCga(m->bl, p);
  p = stpcpy(p, "\0337");
  w = tpenc(GetVidyaByte(m->al));
  do {
    *p++ = w;
  } while ((w >>= 8));
  p = stpcpy(p, "\0338");
  for (i = Get16(m->cx); i; --i) {
    PtyWrite(pty, buf, p - buf);
  }
}

static wint_t VidyaServiceXlatTeletype(u8 c) {
  switch (c) {
    case '\a':
    case '\b':
    case '\r':
    case '\n':
    case 0177:
      return c;
    default:
      return GetVidyaByte(c);
  }
}

// Programs like the ELKS headless console send ANSI escape sequences
// through bios teletype, expecting them to be shown on a terminal. A
// real bios would display them as cp437 glyphs, so in text modes, we
// interpret common CSI sequences, like ANSI.SYS does on MS-DOS. The
// sequences we don't support are swallowed instead of being printed.
static struct VidyaAnsi {
  u8 state;  // 0 is normal, 1 saw ESC, 2 inside CSI
  u8 n;      // number of parameters
  u16 p[8];  // parameters
} vidya_ansi;

static int VidyaAnsiParam(int i, int dflt) {
  return i < vidya_ansi.n && vidya_ansi.p[i] ? vidya_ansi.p[i] : dflt;
}

static void VidyaAnsiExecute(u8 c) {
  u8 attr;
  int x, y, xn, yn, k;
  x = BdaCurx;
  y = BdaCury;
  xn = BdaCols;
  yn = BdaLines;
  attr = video_ram()[(page_offsetw() + y * xn + x) * 2 + 1];
  switch (c) {
    case 'A':  // CUU: cursor up
      y -= VidyaAnsiParam(0, 1);
      break;
    case 'B':  // CUD: cursor down
      y += VidyaAnsiParam(0, 1);
      break;
    case 'C':  // CUF: cursor forward
      x += VidyaAnsiParam(0, 1);
      break;
    case 'D':  // CUB: cursor backward
      x -= VidyaAnsiParam(0, 1);
      break;
    case 'G':  // CHA: cursor column
      x = VidyaAnsiParam(0, 1) - 1;
      break;
    case 'd':  // VPA: cursor row
      y = VidyaAnsiParam(0, 1) - 1;
      break;
    case 'H':  // CUP: cursor position
    case 'f':
      y = VidyaAnsiParam(0, 1) - 1;
      x = VidyaAnsiParam(1, 1) - 1;
      break;
    case 'K':  // EL: erase in line
      switch (VidyaAnsiParam(0, 0)) {
        case 0:
          VidyaServiceClearLine(x, xn - 1, y, attr);
          break;
        case 1:
          VidyaServiceClearLine(0, x, y, attr);
          break;
        case 2:
          VidyaServiceClearLine(0, xn - 1, y, attr);
          break;
      }
      return;
    case 'J':  // ED: erase in display
      switch (VidyaAnsiParam(0, 0)) {
        case 0:
          VidyaServiceClearLine(x, xn - 1, y, attr);
          for (k = y + 1; k < yn; ++k) {
            VidyaServiceClearLine(0, xn - 1, k, attr);
          }
          break;
        case 1:
          for (k = 0; k < y; ++k) {
            VidyaServiceClearLine(0, xn - 1, k, attr);
          }
          VidyaServiceClearLine(0, x, y, attr);
          break;
        case 2:
        case 3:
          for (k = 0; k < yn; ++k) {
            VidyaServiceClearLine(0, xn - 1, k, attr);
          }
          break;
      }
      return;
    default:  // e.g. SGR colors aren't supported yet
      return;
  }
  SetBdaCurx(MAX(0, MIN(x, xn - 1)));
  SetBdaCury(MAX(0, MIN(y, yn - 1)));
}

// returns true if byte was consumed by an escape sequence
static bool VidyaAnsiFeed(u8 c) {
  switch (vidya_ansi.state) {
    case 0:
      if (c != 033)
        return false;
      vidya_ansi.state = 1;
      return true;
    case 1:
      if (c == '[') {
        vidya_ansi.state = 2;
        vidya_ansi.n = 0;
        memset(vidya_ansi.p, 0, sizeof(vidya_ansi.p));
      } else {
        vidya_ansi.state = 0;  // e.g. ESC c; ignore two byte sequences
      }
      return true;
    case 2:
      if ('0' <= c && c <= '9') {
        if (!vidya_ansi.n)
          vidya_ansi.n = 1;
        if (vidya_ansi.n <= ARRAYLEN(vidya_ansi.p)) {
          vidya_ansi.p[vidya_ansi.n - 1] =
              MIN(9999, vidya_ansi.p[vidya_ansi.n - 1] * 10 + (c - '0'));
        }
      } else if (c == ';') {
        if (!vidya_ansi.n)
          vidya_ansi.n = 1;
        if (vidya_ansi.n < ARRAYLEN(vidya_ansi.p))
          ++vidya_ansi.n;
      } else if (0x20 <= c && c <= 0x3f) {
        // private markers like ? and intermediate bytes are ignored
      } else {
        vidya_ansi.state = 0;
        if (0x40 <= c && c <= 0x7e) {
          VidyaAnsiExecute(c);
        }
      }
      return true;
    default:
      vidya_ansi.state = 0;
      return false;
  }
}

static bool IsVidyaTextMode(void) {
  return vidya == 0 || vidya == 1 || vidya == 2 || vidya == 3 || vidya == 7;
}

static void OnVidyaServiceWriteTeletype(void) {
  int n;
  u64 w;
  char buf[12];
  if (!ptyisenabled) {
    ptyisenabled = true;
    ReactiveDraw();
  }
  if (vidya != kModePty) {
    if (IsVidyaTextMode() && VidyaAnsiFeed(m->al))
      return;
    VidyaServiceWriteTeletype(m->al);
    return;
  }
  n = 0 /* FormatCga(ATTR_DEFAULT, buf) */;
  w = tpenc(VidyaServiceXlatTeletype(m->al));
  do {
    buf[n++] = w;
  } while ((w >>= 8));
  PtyWrite(pty, buf, n);
}

static void OnVidyaServiceSetActivePage(void) {
  // TODO(ghaerr): implement screen pages; only page 0 is supported
  SetBdaCurpage(0);
}

static void OnVidyaServiceWriteString(void) {
  int i, n, x, y, ox, oy;
  u8 *p, attr, mode;
  i64 addr;
  if (vidya == kModePty)
    return;
  mode = m->al;
  n = Get16(m->cx);
  attr = m->bl;
  addr = m->es.base + Get16(m->bp);
  if (addr + n * ((mode & 2) ? 2 : 1) > kRealSize)
    return;
  SetReadAddr(m, addr, n * ((mode & 2) ? 2 : 1));
  p = m->system->real + addr;
  ox = BdaCurx;
  oy = BdaCury;
  SetBdaCurx(MIN(m->dl, BdaCols - 1));
  SetBdaCury(MIN(m->dh, BdaLines - 1));
  for (i = 0; i < n; ++i) {
    u8 c = *p++;
    if (mode & 2)
      attr = *p++;
    switch (c) {
      case '\a':
      case '\b':
      case '\r':
      case '\n':
        VidyaServiceWriteTeletype(c);
        break;
      default:
        VidyaServiceWriteCharacter(c, attr, 1, true);
        x = BdaCurx + 1;
        y = BdaCury;
        if (x >= BdaCols) {
          VidyaServiceWriteTeletype('\r');
          VidyaServiceWriteTeletype('\n');
        } else {
          SetBdaCurx(x);
          SetBdaCury(y);
        }
        break;
    }
  }
  if (!(mode & 1)) {
    SetBdaCurx(ox);
    SetBdaCury(oy);
  }
}

static void OnVidyaServiceFont(void) {
  if (m->al == 0x30) {  // get font information
    Put16(m->cx, 8);    // cga character cell height
    m->dl = BdaLines - 1;
    m->es.sel = 0;
    m->es.base = 0;
    Put16(m->bp, 0);
  }
}

// int 0x10 ah=0x0c writes pixel al at column cx and row dx
static void OnVidyaServiceWritePixel(void) {
  u8 *px;
  unsigned x = Get16(m->cx), y = Get16(m->dx);
  if (vidya != kVgaMode13 || x >= kVgaWidth || y >= kVgaHeight)
    return;
  px = m->system->real + kVgaBase + y * kVgaWidth + x;
  if (m->al & 0x80) {
    *px ^= m->al & 0x7F;  // like ibm bios, bit 7 means xor
  } else {
    *px = m->al;
  }
  SetWriteAddr(m, kVgaBase + y * kVgaWidth + x, 1);
}

// int 0x10 ah=0x0d reads pixel at column cx and row dx into al
static void OnVidyaServiceReadPixel(void) {
  unsigned x = Get16(m->cx), y = Get16(m->dx);
  if (vidya != kVgaMode13 || x >= kVgaWidth || y >= kVgaHeight) {
    m->al = 0;
    return;
  }
  m->al = m->system->real[kVgaBase + y * kVgaWidth + x];
}

// int 0x10 ah=0x10 manages the palette
static void OnVidyaServicePalette(void) {
  u8 *p;
  unsigned i, n;
  i64 addr;
  switch (m->al) {
    case 0x10:  // set dac register bx to dh,ch,cl as r,g,b
      i = Get16(m->bx) & 255;
      g_vgadac[i][0] = m->dh & 63;
      g_vgadac[i][1] = m->ch & 63;
      g_vgadac[i][2] = m->cl & 63;
      break;
    case 0x15:  // get dac register bx into dh,ch,cl as r,g,b
      i = Get16(m->bx) & 255;
      m->dh = g_vgadac[i][0];
      m->ch = g_vgadac[i][1];
      m->cl = g_vgadac[i][2];
      break;
    case 0x12:  // set cx dac registers starting at bx from es:dx
    case 0x17:  // get cx dac registers starting at bx into es:dx
      i = Get16(m->bx);
      n = Get16(m->cx);
      addr = m->es.base + Get16(m->dx);
      if (i > 256 || n > 256 - i || addr + n * 3 > kRealSize)
        break;
      p = m->system->real + addr;
      if (m->al == 0x12) {
        SetReadAddr(m, addr, n * 3);
        for (; n--; ++i, p += 3) {
          g_vgadac[i][0] = p[0] & 63;
          g_vgadac[i][1] = p[1] & 63;
          g_vgadac[i][2] = p[2] & 63;
        }
      } else {
        SetWriteAddr(m, addr, n * 3);
        memcpy(p, g_vgadac[i], n * 3);
      }
      break;
    default:  // ega palette and attribute registers don't affect mode 13h
      break;
  }
}

static void OnVidyaServiceDisplayCombination(void) {
  if (m->al == 0x00) {
    m->al = 0x1A;                      // function supported
    m->bl = vidya == 7 ? 0x01 : 0x02;  // mda or cga color display
    m->bh = 0x00;                      // no secondary display
  }
}

static void OnVidyaService(void) {
  switch (m->ah) {
    case 0x00:
      VidyaServiceSetMode(m->al);
      break;
    case 0x01:
      OnVidyaServiceSetCursorType();
      break;
    case 0x02:
      OnVidyaServiceSetCursorPosition();
      break;
    case 0x03:
      OnVidyaServiceGetCursorPosition();
      break;
    case 0x06:
      OnVidyaServiceScrollUp();
      break;
    case 0x07:
      OnVidyaServiceScrollDown();
      break;
    case 0x08:
      OnVidyaServiceReadCharacter();
      break;
    case 0x09:
      OnVidyaServiceWriteCharacter(true);
      Redraw(false);
      DrawDisplayOnly();
      break;
    case 0x0A:
      OnVidyaServiceWriteCharacter(false);
      Redraw(false);
      DrawDisplayOnly();
      break;
    case 0x0E:
      OnVidyaServiceWriteTeletype();
      Redraw(false);
      DrawDisplayOnly();
      break;
    case 0x0F:
      OnVidyaServiceGetMode();
      break;
    case 0x05:
      OnVidyaServiceSetActivePage();
      break;
    case 0x0B:  // set cga palette
      break;
    case 0x0C:
      OnVidyaServiceWritePixel();
      break;
    case 0x0D:
      OnVidyaServiceReadPixel();
      break;
    case 0x10:
      OnVidyaServicePalette();
      break;
    case 0x11:
      OnVidyaServiceFont();
      break;
    case 0x12:
      // ega alternate select; leaving bl unchanged is how a program
      // learns that it's not running on ega/vga hardware
      break;
    case 0x13:
      OnVidyaServiceWriteString();
      Redraw(false);
      DrawDisplayOnly();
      break;
    case 0x1A:
      OnVidyaServiceDisplayCombination();
      break;
    default:
      LOGF("Unimplemented vidya service 0x%x\n", m->ah);
      break;
  }
}

static void OnSerialServiceReset(void) {
  if (Get16(m->dx) == 0) {
    m->al = 0xb0;  // following QEMU
    m->ah = 0x60;
  } else {
    m->al = 0x00;  // Ralf Brown's Interrupt List says "AX = 9E00h if
    m->ah = 0x9e;  // disconnected (ArtiCom)"
  }
}

static void OnSerialService(void) {
  switch (m->ah) {
    case 0x00:
      OnSerialServiceReset();
      break;
    default:
      m->al = 0x00;
      m->ah = 0x9e;
      break;
  }
}

/* Convert from ANSI keyboard sequence to scancode */
int AnsiToScancode(char *buf, int n) {
  if (n >= 1 && buf[0] == 033) {
    if (buf[1] == '[') {
      if (n == 3) {       /* xterm sequences */
        switch (buf[2]) { /* ESC [ A etc */
          case 'A':
            return 0x48;  // kUpArrow
          case 'B':
            return 0x50;  // kDownArrow
          case 'C':
            return 0x4D;  // kRightArrow
          case 'D':
            return 0x4B;  // kLeftArrow
          case 'F':
            return 0x4F;  // kEnd
          case 'H':
            return 0x47;  // kHome
        }
      } else if (n == 4 && buf[2] == '1') { /* ESC [ 1 P etc */
        switch (buf[3]) {
          case 'P':
            return 0x3B;  // kF1
          case 'Q':
            return 0x3C;  // kF2
          case 'R':
            return 0x3D;  // kF3
          case 'S':
            return 0x3E;  // kF4
        }
      }
      if (n > 3 && buf[n - 1] == '~') { /* vt sequences */
        switch (atoi(buf + 2)) {
          case 1:
            return 0x47;  // kHome
          case 2:
            return 0x52;  // kInsert
          case 3:
            return 0x53;  // kDelete
          case 4:
            return 0x4F;  // kEnd
          case 5:
            return 0x49;  // kPageUp
          case 6:
            return 0x51;  // kPageDown
          case 7:
            return 0x47;  // kHome
          case 8:
            return 0x4F;  // kEnd
          case 11:
            return 0x3B;  // kF1
          case 12:
            return 0x3C;  // kF2
          case 13:
            return 0x3D;  // kF3
          case 14:
            return 0x3E;  // kF4
          case 15:
            return 0x3F;  // kF5
          case 17:
            return 0x40;  // kF6
          case 18:
            return 0x41;  // kF7
          case 19:
            return 0x42;  // kF8
          case 20:
            return 0x43;  // kF9
          case 21:
            return 0x44;  // kF10
          case 23:
            return 0x85;  // kF11
          case 24:
            return 0x86;  // kF12
        }
      }
    }
  }
  return 0;
}

static bool savechar;  // TODO(ghaerr): implement kbd input queue
static u8 saveah;
static u8 saveal;
static u16 stuffed[16];  // keystrokes queued by int 0x16 ah=0x05
static unsigned stuffedcount;

// The terminal only tells us about shift, ctrl, and alt as part of the
// keys they modify, so we can't know when they're held down by themselves.
// We guess instead, by holding the modifiers of each key typed for a bit.
// That lets games which poll int 0x16 ah=0x02, e.g. nanochess invaders,
// be played using ctrl/alt/shift chords like ^A, ESC a, and A, or xterm
// sequences like shift+arrow. If the key repeats, it's still held down.
static u8 heldmods;              // bda 0x17 bits implied by recent keystrokes
static struct timespec heldtil;  // when we stop thinking they're held

static u8 GetKeyModifiers(const char *p, size_t n) {
  size_t i;
  int x, mods;
  if (n >= 3 && p[0] == 033 && (p[1] == '[' || p[1] == 'O')) {
    // csi with modifier parameter, e.g. \e[1;2A is shift+up
    for (i = n; i > 2; --i) {
      if (p[i - 1] == ';') {
        x = atoi(p + i) - 1;
        mods = 0;
        if (x & 1)
          mods |= 0x02;  // left shift
        if (x & 2)
          mods |= 0x08;  // alt
        if (x & 4)
          mods |= 0x04;  // ctrl
        return mods;
      }
    }
    return 0;
  } else if (n >= 2 && p[0] == 033) {
    return 0x08;  // alt, which terminals send as an escape prefix
  } else if (n == 1 && (p[0] & 255) < 32 && p[0] != '\t' && p[0] != '\r' &&
             p[0] != '\n' && p[0] != '\b' && p[0] != 033) {
    return 0x04;  // ctrl
  } else if (n == 1 && 'A' <= p[0] && p[0] <= 'Z') {
    return 0x02;  // left shift
  } else {
    return 0;
  }
}

static void NoteKeyModifiers(const char *p, size_t n) {
  u8 mods;
  struct timespec now;
  now = GetTime();
  mods = GetKeyModifiers(p, n);
  if (mods && mods == heldmods && CompareTime(now, heldtil) < 0) {
    // keyboard auto-repeat is happening, so the chord is still held
    heldtil = AddTime(now, FromMilliseconds(120));
  } else {
    // wait longer for the first repeat, since keyboards delay it
    heldmods = mods;
    heldtil = AddTime(now, FromMilliseconds(550));
  }
}

static u8 GetHeldModifiers(void) {
  if (heldmods && CompareTime(GetTime(), heldtil) >= 0)
    heldmods = 0;
  return heldmods;
}

static void OnKeyboardServiceReadKeyPress(void) {
  uint8_t b;
  ssize_t rc;
  static char buf[32];
  static size_t pending;
  if (stuffedcount) {
    Put16(m->ax, stuffed[0]);
    memmove(stuffed, stuffed + 1, --stuffedcount * sizeof(*stuffed));
    return;
  }
  if (savechar) {
    savechar = false;
    m->ah = saveah;
    m->al = saveal;
    return;
  }
  if (!ptyisenabled) {
    ptyisenabled = true;
    ReactiveDraw();
  }
  pty->conf |= kPtyBlinkcursor;
  if (!pending) {
    rc = ReadAnsi(ttyin, buf, sizeof(buf));
    if (rc > 0) {
      pending = rc;
      NoteKeyModifiers(buf, rc);
    } else {
      HandleAppReadInterrupt(rc != -1 || errno != EINTR);
      return;
    }
  }
  pty->conf &= ~kPtyBlinkcursor;
  unassert((int)pending > 0 && pending < 32);
  ReactiveDraw();
  if (m->metal) {
    int r = AnsiToScancode(buf, pending);
    if (r) {
      m->al = 0;
      m->ah = r;
      pending = 0;
      return;
    }
  }
  b = buf[0];
  if (pending > 1) {
    memmove(buf, buf + 1, pending - 1);
  }
  --pending;
  if (b == 0177)
    b = '\b';
  m->al = b;
  m->ah = 0;
}

static void OnKeyboardServiceCheckKeyPress(void) {
  if (stuffedcount) {
    Put16(m->ax, stuffed[0]);
    m->flags = SetFlag(m->flags, FLAGS_ZF, false);
    return;
  }
  if (savechar) {
    m->ah = saveah;
    m->al = saveal;
    m->flags = SetFlag(m->flags, FLAGS_ZF, false);
    return;
  }
  bool b = HasPendingKeyboard();
  m->flags = SetFlag(m->flags, FLAGS_ZF, !b); /* ZF=0 if key pressed */
  if (b) {
    OnKeyboardServiceReadKeyPress();
    savechar = true;
    saveah = m->ah;
    saveal = m->al;
  } else {
    m->ah = 0;
    m->al = 0;
  }
}

// reads pending keystrokes so we learn which modifiers are held, for a
// program that's polling the shift state. One keystroke is kept for it to
// read with ah=0x00 later. Older ones get dropped, like when the typeahead
// buffer of a real pc gets full, since the program isn't reading them.
static void PumpKeyboard(void) {
  int i;
  u16 ax = Get16(m->ax);
  // bound the loop, since a held key auto-repeats faster than we redraw
  for (i = 0; i < 4 && !stuffedcount && HasPendingKeyboard(); ++i) {
    savechar = false;
    OnKeyboardServiceReadKeyPress();
    savechar = true;
    saveah = m->ah;
    saveal = m->al;
  }
  Put16(m->ax, ax);
}

static void OnKeyboardServiceStuffKey(void) {
  if (stuffedcount < ARRAYLEN(stuffed)) {
    stuffed[stuffedcount++] = Get16(m->cx);
    m->al = 0x00;
  } else {
    m->al = 0x01;  // buffer full
  }
}

static void OnKeyboardService2(void);

static void OnKeyboardService(void) {
  u8 ah = m->ah;
  OnKeyboardService2();
  if (ah == 0x00 || ah == 0x10 ||
      ((ah == 0x01 || ah == 0x11) && !GetFlag(m->flags, FLAGS_ZF))) {
    LOGF("int16 ah=%02x -> key ax=%04x '%c'", ah, Get16(m->ax),
         0x20 <= m->al && m->al < 0x7f ? m->al : '.');
  } else if (ah == 0x02 || ah == 0x12) {
    static u8 lastshift;
    if (m->al != lastshift) {  // games poll this constantly
      LOGF("int16 ah=%02x -> shift state %02x", ah, m->al);
      lastshift = m->al;
    }
  } else if (ah != 0x01 && ah != 0x11) {
    LOGF("int16 ah=%02x -> ax=%04x", ah, Get16(m->ax));
  }
}

static void OnKeyboardService2(void) {
  switch (m->ah) {
    case 0x00:
    case 0x10:  // enhanced keyboard read
      OnKeyboardServiceReadKeyPress();
      break;
    case 0x01:
    case 0x11:  // enhanced keyboard check
      OnKeyboardServiceCheckKeyPress();
      break;
    case 0x02:
      PumpKeyboard();
      m->al = GetBda8(0x17) | GetHeldModifiers();
      break;
    case 0x12:
      PumpKeyboard();
      m->al = GetBda8(0x17) | GetHeldModifiers();
      m->ah = GetBda8(0x18);
      break;
    case 0x03:  // set typematic rate
      break;
    case 0x05:
      OnKeyboardServiceStuffKey();
      break;
    default:
      break;
  }
}

static void OnApmService(void) {
  if (Get16(m->ax) == 0x5300 && Get16(m->bx) == 0x0000) {
    Put16(m->bx, 'P' << 8 | 'M');
    SetCarry(false);
  } else if (Get16(m->ax) == 0x5301 && Get16(m->bx) == 0x0000) {
    SetCarry(false);
  } else if (Get16(m->ax) == 0x5307 && m->bl == 1 && m->cl == 3) {
    LOGF("APM SHUTDOWN");
    exit(EXIT_SUCCESS);
  } else {
    SetCarry(true);
  }
}

static void OnE820(void) {
  i64 addr;
  u8 p[20];
  addr = m->es.base + Get16(m->di);
  if (Get32(m->dx) == 0x534D4150 && Get32(m->cx) == 24 &&
      addr + (int)sizeof(p) <= kRealSize) {
    // report the conventional memory, the hole where the ebda, video
    // memory, and rom live, and extended memory as separate entries so
    // operating systems don't try to use that hole as general purpose ram
    u32 i = Get32(m->bx);
    u64 lowtop = (u64)BdaMemsz * 1024;
    const u64 map[][3] = {
        {0, lowtop, 1},                            // usable
        {lowtop, 0x100000 - lowtop, 2},            // reserved
        {0x100000, kRealSize - 0x100000, 1},       // usable
    };
    if (i < ARRAYLEN(map)) {
      Store64(p + 0, map[i][0]);
      Store64(p + 8, map[i][1]);
      Store32(p + 16, map[i][2]);
      memcpy(m->system->real + addr, p, sizeof(p));
      SetWriteAddr(m, addr, sizeof(p));
      Put32(m->cx, sizeof(p));
      Put32(m->bx, i + 1 < ARRAYLEN(map) ? i + 1 : 0);
    } else {
      Put32(m->bx, 0);
      Put32(m->cx, 0);
    }
    Put32(m->ax, 0x534D4150);
    SetCarry(false);
  } else {
    SetCarry(true);
  }
}

// returns linear address in descriptor of int 0x15 ah=0x87 gdt
static u32 GetBlockMoveBase(u8 *d) {
  return Read16(d + 2) | Read8(d + 4) << 16 | (u32)Read8(d + 7) << 24;
}

static void OnBlockMove(void) {
  u8 *gdt;
  u32 src, dst, size;
  i64 gdt_addr = m->es.base + Get16(m->si);
  size = Get16(m->cx) * 2;
  if (gdt_addr + 0x30 > kRealSize || Get16(m->cx) > 0x8000) {
    m->ah = 0x01;  // ram parity error
    SetCarry(true);
    return;
  }
  SetReadAddr(m, gdt_addr, 0x30);
  gdt = m->system->real + gdt_addr;
  src = GetBlockMoveBase(gdt + 0x10);
  dst = GetBlockMoveBase(gdt + 0x18);
  if ((u64)src + size > kRealSize || (u64)dst + size > kRealSize ||
      (kBiosOptBase < (u64)dst + size && dst < kBiosEnd)) {
    m->ah = 0x03;  // address line 20 gating failed
    SetCarry(true);
    return;
  }
  memmove(m->system->real + dst, m->system->real + src, size);
  SetReadAddr(m, src, size);
  SetWriteAddr(m, dst, size);
  m->ah = 0x00;
  SetCarry(false);
}

static void OnA20Service(void) {
  switch (m->al) {
    case 0x00:       // disable a20 gate
      m->ah = 0x86;  // we can't wrap addresses at 1mb
      SetCarry(true);
      break;
    case 0x01:  // enable a20 gate
      m->ah = 0x00;
      SetCarry(false);
      break;
    case 0x02:  // get a20 gate status
      m->ah = 0x00;
      m->al = 0x01;  // enabled
      Put16(m->cx, 0);
      SetCarry(false);
      break;
    case 0x03:  // query a20 gate support
      m->ah = 0x00;
      Put16(m->bx, 0x0003);  // keyboard controller and port 0x92
      SetCarry(false);
      break;
    default:
      m->ah = 0x86;  // unsupported function
      SetCarry(true);
      break;
  }
}

static void OnInt15h(void) {
  int timeout;
  u32 extkb = MIN((kRealSize - 0x100000) / 1024, 0x3C00);
  if (Get32(m->ax) == 0xE820) {
    OnE820();
  } else if (Get16(m->ax) == 0xE801) {
    Put16(m->ax, extkb);  // kb between 1mb and 16mb
    Put16(m->bx, kRealSize > 0x1000000 ? (kRealSize - 0x1000000) >> 16 : 0);
    Put16(m->cx, extkb);
    Put16(m->dx, kRealSize > 0x1000000 ? (kRealSize - 0x1000000) >> 16 : 0);
    SetCarry(false);
  } else if (m->ah == 0x88) {
    Put16(m->ax, MIN((kRealSize - 0x100000) / 1024, 0xFFFF));
    SetCarry(false);
  } else if (m->ah == 0x87) {
    OnBlockMove();
  } else if (m->ah == 0x24) {
    OnA20Service();
  } else if (m->ah == 0x53) {
    OnApmService();
  } else if (m->ah == 0x86) {  // microsecond delay
    timeout = (((Get16(m->cx) << 16) | Get16(m->dx)) + 999) / 1000;
    poll(0, 0, timeout);
    SetCarry(false);
  } else {
    m->ah = 0x86;  // unsupported function
    SetCarry(true);
  }
}

static void OnEquipmentListService(void) {
  Put16(m->ax, BdaEquip);
}

static void OnBaseMemSizeService(void) {
  Put16(m->ax, BdaMemsz);
}

static void OnPrinterService(void) {
  m->ah = 0xb0;  // "no printer": not busy, out of paper, selected
}

static i64 clockskew;  // seconds guest clock was set ahead of host clock

static struct timespec GetBiosTime(void) {
  struct timespec now = GetTime();
  now.tv_sec += clockskew;
  return now;
}

static u8 FromBcdByte(u8 bcd) {
  return (bcd >> 4) * 10 + (bcd & 15);
}

// returns days since unix epoch for proleptic gregorian date
static i64 GetDaysFromCivil(i64 y, unsigned mo, unsigned d) {
  i64 era;
  unsigned yoe, doy, doe;
  y -= mo <= 2;
  era = (y >= 0 ? y : y - 399) / 400;
  yoe = y - era * 400;
  doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

static void OnTimeServiceSetSystemTime(void) {
  i64 DAY_SECS = 24L * 60 * 60;
  struct timespec now = GetBiosTime();
  u32 ticks = (u32)Get16(m->cx) << 16 | Get16(m->dx);
  i64 want = (i64)ticks * DAY_SECS / 0x1800B0L;
  clockskew += want - now.tv_sec % DAY_SECS;
}

static void OnTimeServiceSetRtcTime(void) {
  i64 DAY_SECS = 24L * 60 * 60;
  struct timespec now = GetBiosTime();
  i64 want =
      FromBcdByte(m->ch) * 3600 + FromBcdByte(m->cl) * 60 + FromBcdByte(m->dh);
  clockskew += want - now.tv_sec % DAY_SECS;
  SetCarry(false);
}

static void OnTimeServiceSetRtcDate(void) {
  i64 DAY_SECS = 24L * 60 * 60;
  struct timespec now = GetBiosTime();
  i64 want = GetDaysFromCivil(FromBcdByte(m->ch) * 100 + FromBcdByte(m->cl),
                              FromBcdByte(m->dh), FromBcdByte(m->dl));
  clockskew += (want - now.tv_sec / DAY_SECS) * DAY_SECS;
  SetCarry(false);
}

// Called by the irq0 handler in the bios rom (18.2 times a second) to
// update the timer tick count in the bios data area. Rather than simply
// incrementing it, we compute it from the clock, so it stays consistent
// with int 0x1a and doesn't drift if the guest masks interrupts.
static void OnTimerTick(void) {
  i64 DAY_SECS = 24L * 60 * 60;
  struct timespec now = GetBiosTime();
  i64 day = now.tv_sec / DAY_SECS;
  u64 ns = (now.tv_sec - day * DAY_SECS) * 1000000000ull + now.tv_nsec;
  static i64 lastday;
  if (lastday && day > lastday)
    SetBda24hr(1);  // midnight passed
  lastday = day;
  SetBdaTimer(ns * (0x1800B0L / 80) / (DAY_SECS * 1000000000ull / 80));
}

static void OnTimeServiceGetSystemTime(void) {
  u64 DAY_SECS = 24UL * 60 * 60;
  struct timespec now = GetBiosTime();
  u64 currday, daytime;
  u8 midnights = 0;
  unassert(now.tv_sec >= DAY_SECS);
  currday = (u64)now.tv_sec / DAY_SECS;
  // calculate the number of midnights elapsed since the last call here
  // this will also reset the midnight count
  if (prevday != 0) {
    if (currday > prevday)
      midnights = currday - prevday;
  }
  prevday = currday;
  // calculate nanoseconds from day start
  daytime = (u64)now.tv_sec - currday * DAY_SECS;
  daytime = daytime * 1000000000L + now.tv_nsec;
  // calculate BIOS system timer ticks from day start
  daytime = daytime * (0x1800B0L / 80) / (DAY_SECS * 1000000000L / 80);
  Put16(m->cx, daytime >> 16);
  Put16(m->dx, daytime);
  m->al = midnights;
}

static u8 ToBcdByte(u8 binary) {
  static const u8 bcd[] = {
      0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x10, 0x11,
      0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x20, 0x21, 0x22, 0x23,
      0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35,
      0x36, 0x37, 0x38, 0x39, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
      0x48, 0x49, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
      0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x70, 0x71,
      0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x80, 0x81, 0x82, 0x83,
      0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x90, 0x91, 0x92, 0x93, 0x94, 0x95,
      0x96, 0x97, 0x98, 0x99};
  unassert(binary <= 99);
  return bcd[binary];
}

static void OnTimeServiceGetRtcTime(void) {
  struct timespec now = GetBiosTime();
  struct tm tm;
  unassert(gmtime_r(&now.tv_sec, &tm));
  m->ch = ToBcdByte(tm.tm_hour);
  m->cl = ToBcdByte(tm.tm_min);
  m->dh = ToBcdByte(tm.tm_sec);
  m->dl = tm.tm_isdst;
  SetCarry(false);
}

static void OnTimeServiceGetRtcDate(void) {
  struct timespec now = GetBiosTime();
  struct tm tm;
  unassert(gmtime_r(&now.tv_sec, &tm));
  m->ch = ToBcdByte((tm.tm_year / 100U + 19) % 100U);
  m->cl = ToBcdByte(tm.tm_year % 100U);
  m->dh = ToBcdByte(tm.tm_mon + 1U);
  m->dl = ToBcdByte(tm.tm_mday);
  SetCarry(false);
}

static void OnTimeService(void) {
  switch (m->ah) {
    case 0x00:
      OnTimeServiceGetSystemTime();
      break;
    case 0x02:
      OnTimeServiceGetRtcTime();
      break;
    case 0x04:
      OnTimeServiceGetRtcDate();
      break;
    case 0x01:
      OnTimeServiceSetSystemTime();
      break;
    case 0x03:
      OnTimeServiceSetRtcTime();
      break;
    case 0x05:
      OnTimeServiceSetRtcDate();
      break;
    default:
      SetCarry(true);
  }
}

static void OnNoBootableDisk(void) {
  const char *p;
  for (p = "No bootable disk.\r\n"
           "To install an operating system on a hard disk image, boot\r\n"
           "its install floppy with the hard disk attached as drive C:\r\n"
           "e.g. blinkenlights a:freedos.img c:c.bin\r\n";
       *p; ++p) {
    m->al = *p;
    OnVidyaServiceWriteTeletype();
  }
  Redraw(false);
  DrawDisplayOnly();
}

bool OnCallBios(int interrupt) {
  switch (interrupt) {
    case 0x10:
      OnVidyaService();
      return true;
    case 0x13:
      OnDiskService();
      return true;
    case 0x14:
      OnSerialService();
      return true;
    case 0x15:
      OnInt15h();
      return true;
    case 0x16:
      OnKeyboardService();
      return true;
    case 0x11:
      OnEquipmentListService();
      return true;
    case 0x12:
      OnBaseMemSizeService();
      return true;
    case 0x17:
      OnPrinterService();
      return true;
    case 0x19:
      InitDrives();
      m->system->elf.prog = drives[GetBootDrive() ? 2 : 0].path;
      LOGF("int19 booting drive %02x from %s", GetBootDrive(),
           m->system->elf.prog);
      BootProgram(m, &m->system->elf, GetBootDrive());
      SetBda8(0x75, CountDrives(false));  // number of hard disks
      SetBdaEquip((BdaEquip & ~0xC1) |
                  (CountDrives(true) ? 1 | (CountDrives(true) - 1) << 6 : 0));
      VidyaServiceSetMode(vidya);
      return true;
    case 0x1A:
      OnTimeService();
      Redraw(false);
      return true;
    case 0x18:
      OnNoBootableDisk();
      return false;
    case 0x08:
      OnTimerTick();
      return true;
  }
  return false;
}
