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
#include "blink/unwind.h"
#include <stdlib.h>
#include <string.h>
#include "blink/dis.h"
#include "blink/elf.h"
#include "blink/endian.h"
#include "blink/machine.h"
#include "blink/signal.h"

/**
 * @fileoverview x86-64 stack unwinder for the blinkenlights debugger.
 *
 * This interprets the DWARF call frame information in .eh_frame and/or
 * .debug_frame for guest programs, which lets us backtrace through code
 * that was built without frame pointers. When a function has no CFI we
 * fall back to recognizing blink's signal trampoline, recognizing being
 * at a function prologue or `ret` instruction, and finally the classic
 * %rbp chain, with sanity checks so we stop rather than print garbage.
 *
 * The design is modeled after LLVM libunwind (DwarfParser.hpp and
 * DwarfInstructions.hpp) but simplified for the needs of a debugger
 * that inspects the memory of a foreign address space.
 */

#define DW_EH_PE_absptr   0x00
#define DW_EH_PE_uleb128  0x01
#define DW_EH_PE_udata2   0x02
#define DW_EH_PE_udata4   0x03
#define DW_EH_PE_udata8   0x04
#define DW_EH_PE_signed   0x08
#define DW_EH_PE_sleb128  0x09
#define DW_EH_PE_sdata2   0x0a
#define DW_EH_PE_sdata4   0x0b
#define DW_EH_PE_sdata8   0x0c
#define DW_EH_PE_pcrel    0x10
#define DW_EH_PE_textrel  0x20
#define DW_EH_PE_datarel  0x30
#define DW_EH_PE_funcrel  0x40
#define DW_EH_PE_aligned  0x50
#define DW_EH_PE_indirect 0x80
#define DW_EH_PE_omit     0xff

#define DW_CFA_nop                          0x00
#define DW_CFA_set_loc                      0x01
#define DW_CFA_advance_loc1                 0x02
#define DW_CFA_advance_loc2                 0x03
#define DW_CFA_advance_loc4                 0x04
#define DW_CFA_offset_extended              0x05
#define DW_CFA_restore_extended             0x06
#define DW_CFA_undefined                    0x07
#define DW_CFA_same_value                   0x08
#define DW_CFA_register                     0x09
#define DW_CFA_remember_state               0x0a
#define DW_CFA_restore_state                0x0b
#define DW_CFA_def_cfa                      0x0c
#define DW_CFA_def_cfa_register             0x0d
#define DW_CFA_def_cfa_offset               0x0e
#define DW_CFA_def_cfa_expression           0x0f
#define DW_CFA_expression                   0x10
#define DW_CFA_offset_extended_sf           0x11
#define DW_CFA_def_cfa_sf                   0x12
#define DW_CFA_def_cfa_offset_sf            0x13
#define DW_CFA_val_offset                   0x14
#define DW_CFA_val_offset_sf                0x15
#define DW_CFA_val_expression               0x16
#define DW_CFA_GNU_args_size                0x2e
#define DW_CFA_GNU_negative_offset_extended 0x2f
#define DW_CFA_advance_loc                  0x40
#define DW_CFA_offset                       0x80
#define DW_CFA_restore                      0xc0

#define DW_OP_addr           0x03
#define DW_OP_deref          0x06
#define DW_OP_const1u        0x08
#define DW_OP_const1s        0x09
#define DW_OP_const2u        0x0a
#define DW_OP_const2s        0x0b
#define DW_OP_const4u        0x0c
#define DW_OP_const4s        0x0d
#define DW_OP_const8u        0x0e
#define DW_OP_const8s        0x0f
#define DW_OP_constu         0x10
#define DW_OP_consts         0x11
#define DW_OP_dup            0x12
#define DW_OP_drop           0x13
#define DW_OP_over           0x14
#define DW_OP_pick           0x15
#define DW_OP_swap           0x16
#define DW_OP_rot            0x17
#define DW_OP_abs            0x19
#define DW_OP_and            0x1a
#define DW_OP_div            0x1b
#define DW_OP_minus          0x1c
#define DW_OP_mod            0x1d
#define DW_OP_mul            0x1e
#define DW_OP_neg            0x1f
#define DW_OP_not            0x20
#define DW_OP_or             0x21
#define DW_OP_plus           0x22
#define DW_OP_plus_uconst    0x23
#define DW_OP_shl            0x24
#define DW_OP_shr            0x25
#define DW_OP_shra           0x26
#define DW_OP_xor            0x27
#define DW_OP_bra            0x28
#define DW_OP_eq             0x29
#define DW_OP_ge             0x2a
#define DW_OP_gt             0x2b
#define DW_OP_le             0x2c
#define DW_OP_lt             0x2d
#define DW_OP_ne             0x2e
#define DW_OP_skip           0x2f
#define DW_OP_lit0           0x30
#define DW_OP_lit31          0x4f
#define DW_OP_reg0           0x50
#define DW_OP_reg31          0x6f
#define DW_OP_breg0          0x70
#define DW_OP_breg31         0x8f
#define DW_OP_regx           0x90
#define DW_OP_bregx          0x92
#define DW_OP_deref_size     0x94
#define DW_OP_nop            0x96
#define DW_OP_call_frame_cfa 0x9c
#define DW_OP_stack_value    0x9f

#define kMaxRememberDepth   32
#define kMaxExprStack       64
#define kMaxExprSteps       10000
#define kMaxCfiInstructions 100000

// callee-saved registers per the System V x86-64 abi
#define kCalleeSaved                                                   \
  (1u << UNWIND_RBX | 1u << UNWIND_RBP | 1u << UNWIND_RSP | 1u << 12 | \
   1u << 13 | 1u << 14 | 1u << UNWIND_R15)

////////////////////////////////////////////////////////////////////////////////
// BOUNDS CHECKED DECODING

struct Cursor {
  const u8 *p;    // current position
  const u8 *end;  // end of readable region
  bool bad;       // set if we tried to read past end
};

static bool Need(struct Cursor *c, size_t n) {
  if ((size_t)(c->end - c->p) >= n)
    return true;
  c->bad = true;
  c->p = c->end;
  return false;
}

static u64 GetU8(struct Cursor *c) {
  if (!Need(c, 1))
    return 0;
  return *c->p++;
}

static u64 GetU16(struct Cursor *c) {
  u64 x;
  if (!Need(c, 2))
    return 0;
  x = Read16(c->p);
  c->p += 2;
  return x;
}

static u64 GetU32(struct Cursor *c) {
  u64 x;
  if (!Need(c, 4))
    return 0;
  x = Read32(c->p);
  c->p += 4;
  return x;
}

static u64 GetU64(struct Cursor *c) {
  u64 x;
  if (!Need(c, 8))
    return 0;
  x = Read64(c->p);
  c->p += 8;
  return x;
}

static u64 GetUleb(struct Cursor *c) {
  u8 b;
  u64 x = 0;
  int shift = 0;
  do {
    if (!Need(c, 1))
      return 0;
    b = *c->p++;
    if (shift < 64)
      x |= (u64)(b & 127) << shift;
    shift += 7;
  } while (b & 128);
  return x;
}

static i64 GetSleb(struct Cursor *c) {
  u8 b;
  u64 x = 0;
  int shift = 0;
  do {
    if (!Need(c, 1))
      return 0;
    b = *c->p++;
    if (shift < 64)
      x |= (u64)(b & 127) << shift;
    shift += 7;
  } while (b & 128);
  if (shift < 64 && (b & 64))
    x |= -((u64)1 << shift);
  return (i64)x;
}

// reads pointer encoded per the gnu .eh_frame conventions. `field` is
// the runtime address of the bytes being decoded (for pcrel). if skew
// is true then absolute addresses get relocated to the runtime address
// since our copy of the section is the unrelocated image off disk.
static u64 GetEncoded(struct Cursor *c, u8 enc, i64 field, i64 skew,
                      bool isaddr) {
  u64 x;
  if (enc == DW_EH_PE_omit)
    return 0;
  if ((enc & 0x70) == DW_EH_PE_aligned) {
    while ((field & 7) && Need(c, 1)) {
      ++c->p;
      ++field;
    }
    return GetU64(c) + (isaddr ? skew : 0);
  }
  switch (enc & 0x0f) {
    case DW_EH_PE_absptr:
    case DW_EH_PE_signed:
    case DW_EH_PE_udata8:
    case DW_EH_PE_sdata8:
      x = GetU64(c);
      break;
    case DW_EH_PE_uleb128:
      x = GetUleb(c);
      break;
    case DW_EH_PE_sleb128:
      x = GetSleb(c);
      break;
    case DW_EH_PE_udata2:
      x = GetU16(c);
      break;
    case DW_EH_PE_sdata2:
      x = (i16)GetU16(c);
      break;
    case DW_EH_PE_udata4:
      x = GetU32(c);
      break;
    case DW_EH_PE_sdata4:
      x = (i32)GetU32(c);
      break;
    default:
      c->bad = true;
      return 0;
  }
  if (!isaddr)
    return x;
  switch (enc & 0x70) {
    case DW_EH_PE_absptr:
      if (x)
        x += skew;
      return x;
    case DW_EH_PE_pcrel:
      return x + field;
    default:
      // textrel, datarel, and funcrel need context we don't have. they
      // aren't used for code addresses by x86-64 toolchains in practice
      c->bad = true;
      return 0;
  }
}

static i64 FieldAddress(const struct UnwindTable *t, const u8 *p) {
  return t->vaddr + (p - t->data);
}

////////////////////////////////////////////////////////////////////////////////
// COMMON INFORMATION ENTRY AND FRAME DESCRIPTION ENTRY PARSING

struct Cie {
  const u8 *insns;  // initial instructions
  const u8 *end;    // end of cie
  u64 caf;          // code alignment factor
  i64 daf;          // data alignment factor
  u64 ra;           // return address column
  u8 fdeenc;        // pointer encoding of fde pc_begin / pc_range
  bool augdata;     // fdes have augmentation data ('z')
  bool signal;      // this is a signal trampoline ('S')
};

struct Fde {
  struct Cie cie;
  const u8 *insns;
  const u8 *end;
  i64 lo, hi;
};

// reads cfi entry header, returning true and setting `c` to cover the
// entry's content (after the length field) or false on terminator/err
static bool GetEntry(const struct UnwindTable *t, u64 off, struct Cursor *c,
                     bool *is64) {
  u64 len;
  c->p = t->data + off;
  c->end = t->data + t->size;
  c->bad = false;
  if (off >= t->size)
    return false;
  len = GetU32(c);
  *is64 = false;
  if (len == 0xffffffff) {
    len = GetU64(c);
    *is64 = true;
  }
  if (c->bad || !len)
    return false;
  if (len > (u64)(c->end - c->p))
    return false;
  c->end = c->p + len;
  return true;
}

static bool ParseCie(const struct UnwindTable *t, u64 off, struct Cie *cie) {
  u64 id;
  bool is64;
  int version;
  struct Cursor c;
  const char *aug, *s;
  const u8 *augend;
  memset(cie, 0, sizeof(*cie));
  if (!GetEntry(t, off, &c, &is64))
    return false;
  id = is64 ? GetU64(&c) : GetU32(&c);
  if (t->debug) {
    if (id != (is64 ? 0xffffffffffffffff : 0xffffffff))
      return false;
  } else {
    if (id)
      return false;
  }
  version = GetU8(&c);
  if (version != 1 && version != 3 && version != 4)
    return false;
  aug = (const char *)c.p;
  while (GetU8(&c)) {
  }
  if (c.bad)
    return false;
  if (aug[0] == 'e' && aug[1] == 'h') {
    GetU64(&c);  // ancient gcc eh_ptr
  }
  if (version >= 4) {
    if (GetU8(&c) != 8)
      return false;  // address_size
    if (GetU8(&c) != 0)
      return false;  // segment_selector_size
  }
  cie->caf = GetUleb(&c);
  cie->daf = GetSleb(&c);
  cie->ra = version == 1 ? GetU8(&c) : GetUleb(&c);
  cie->fdeenc = DW_EH_PE_absptr;
  if (aug[0] == 'z') {
    u64 auglen = GetUleb(&c);
    if (c.bad || auglen > (u64)(c.end - c.p))
      return false;
    augend = c.p + auglen;
    cie->augdata = true;
    for (s = aug + 1; *s; ++s) {
      switch (*s) {
        case 'R':
          cie->fdeenc = GetU8(&c);
          break;
        case 'L':
          GetU8(&c);  // lsda encoding; lsda itself lives in each fde
          break;
        case 'P': {
          u8 enc = GetU8(&c);
          GetEncoded(&c, enc & ~DW_EH_PE_indirect, FieldAddress(t, c.p),
                     t->skew, false);
          break;
        }
        case 'S':
          cie->signal = true;
          break;
        default:
          // unknown letters (e.g. 'B' and 'G' on arm64) carry no data
          // that we care about, and the 'z' length lets us skip past.
          break;
      }
    }
    c.p = augend;
  } else if (aug[0] && !(aug[0] == 'e' && aug[1] == 'h' && !aug[2])) {
    return false;  // unknown augmentation means unknown layout
  }
  if (c.bad || !cie->caf || cie->ra >= UNWIND_REGS)
    return false;
  cie->insns = c.p;
  cie->end = c.end;
  return true;
}

static bool ParseFde(const struct UnwindTable *t, u64 off, struct Fde *fde) {
  bool is64;
  u64 ptr, cieoff, range;
  struct Cursor c;
  const u8 *field;
  if (!GetEntry(t, off, &c, &is64))
    return false;
  field = c.p;
  ptr = is64 ? GetU64(&c) : GetU32(&c);
  if (c.bad)
    return false;
  if (t->debug) {
    if (ptr == (is64 ? 0xffffffffffffffff : 0xffffffff))
      return false;
    cieoff = ptr;
  } else {
    if (!ptr)
      return false;  // it's a cie
    if (ptr > (u64)(field - t->data))
      return false;
    cieoff = (field - t->data) - ptr;
  }
  if (!ParseCie(t, cieoff, &fde->cie))
    return false;
  fde->lo =
      GetEncoded(&c, fde->cie.fdeenc, FieldAddress(t, c.p), t->skew, true);
  range =
      GetEncoded(&c, fde->cie.fdeenc & 0x0f, FieldAddress(t, c.p), 0, false);
  fde->hi = fde->lo + range;
  if (fde->cie.augdata) {
    u64 auglen = GetUleb(&c);
    if (c.bad || auglen > (u64)(c.end - c.p))
      return false;
    c.p += auglen;
  }
  if (c.bad)
    return false;
  fde->insns = c.p;
  fde->end = c.end;
  return true;
}

////////////////////////////////////////////////////////////////////////////////
// LOADING

static int CompareFdes(const void *a, const void *b) {
  const struct UnwindFde *x = (const struct UnwindFde *)a;
  const struct UnwindFde *y = (const struct UnwindFde *)b;
  if (x->lo < y->lo)
    return -1;
  if (x->lo > y->lo)
    return +1;
  if (x->hi > y->hi)
    return -1;  // prefer bigger range
  if (x->hi < y->hi)
    return +1;
  return 0;
}

static void FreeTable(struct UnwindTable *t) {
  free(t->data);
  free(t->fdes);
  memset(t, 0, sizeof(*t));
}

static bool IndexTable(struct UnwindTable *t) {
  u64 off;
  bool is64;
  size_t n = 0;
  struct Fde fde;
  struct Cursor c;
  struct UnwindFde *p;
  t->lo = INT64_MAX;
  t->hi = INT64_MIN;
  for (off = 0; GetEntry(t, off, &c, &is64); off = c.end - t->data) {
    u64 id = is64 ? GetU64(&c) : GetU32(&c);
    if (t->debug ? id == (is64 ? 0xffffffffffffffff : 0xffffffff) : !id) {
      continue;  // cie
    }
    if (!ParseFde(t, off, &fde))
      continue;
    if (fde.hi <= fde.lo)
      continue;  // empty or discarded by linker
    if (fde.lo <= t->skew && !(fde.cie.fdeenc & 0x70)) {
      continue;  // absolute address of zero means --gc-sections ate it
    }
    if (t->nfdes == n) {
      n = n ? n + (n >> 1) : 64;
      if (!(p = (struct UnwindFde *)realloc(t->fdes, n * sizeof(*p)))) {
        return false;
      }
      t->fdes = p;
    }
    t->fdes[t->nfdes].lo = fde.lo;
    t->fdes[t->nfdes].hi = fde.hi;
    t->fdes[t->nfdes].off = off;
    ++t->nfdes;
    if (fde.lo < t->lo)
      t->lo = fde.lo;
    if (fde.hi > t->hi)
      t->hi = fde.hi;
  }
  if (!t->nfdes)
    return false;
  qsort(t->fdes, t->nfdes, sizeof(*t->fdes), CompareFdes);
  return true;
}

static void AddTable(struct Unwinder *u, bool debug, i64 vaddr, i64 skew,
                     const void *data, size_t size) {
  long i;
  struct UnwindTable t, *p;
  if (!size)
    return;
  memset(&t, 0, sizeof(t));
  t.debug = debug;
  t.vaddr = vaddr;
  t.skew = skew;
  t.size = size;
  if (!(t.data = (u8 *)malloc(size)))
    return;
  memcpy(t.data, data, size);
  if (!IndexTable(&t)) {
    FreeTable(&t);
    return;
  }
  // remove stale tables (e.g. from a previous execve() or mapping of a
  // library at the same address) which describe overlapping code
  for (i = 0; i < u->i;) {
    if (u->p[i].debug == debug && u->p[i].lo < t.hi && t.lo < u->p[i].hi) {
      FreeTable(u->p + i);
      memmove(u->p + i, u->p + i + 1, (u->i - i - 1) * sizeof(*u->p));
      --u->i;
    } else {
      ++i;
    }
  }
  if (u->i == u->n) {
    long n = u->n ? u->n * 2 : 4;
    if (!(p = (struct UnwindTable *)realloc(u->p, n * sizeof(*p)))) {
      FreeTable(&t);
      return;
    }
    u->p = p;
    u->n = n;
  }
  u->p[u->i++] = t;
}

static const Elf64_Shdr_ *GetSection(const Elf64_Ehdr_ *elf, size_t size,
                                     u16 i) {
  const Elf64_Shdr_ *sh;
  if (!(sh = GetElfSectionHeaderAddress(elf, size, i)))
    return 0;
  if ((u8 *)sh + sizeof(*sh) > (u8 *)elf + size)
    return 0;
  return sh;
}

static const Elf64_Phdr_ *GetPhdr(const Elf64_Ehdr_ *elf, size_t size, u16 i) {
  const Elf64_Phdr_ *ph;
  if (!(ph = GetElfProgramHeaderAddress(elf, size, i)))
    return 0;
  if ((u8 *)ph + sizeof(*ph) > (u8 *)elf + size)
    return 0;
  return ph;
}

// finds .eh_frame via PT_GNU_EH_FRAME for binaries without sections
static void LoadEhFrameHdr(struct Unwinder *u, const Elf64_Ehdr_ *elf,
                           size_t size, i64 skew) {
  int i, j;
  i64 hdrvaddr, ehvaddr;
  struct Cursor c;
  const Elf64_Phdr_ *ph, *ld;
  for (i = 0; i < Read16(elf->phnum); ++i) {
    if (!(ph = GetPhdr(elf, size, i)))
      continue;
    if (Read32(ph->type) != PT_GNU_EH_FRAME_)
      continue;
    if (Read64(ph->offset) >= size)
      return;
    if (Read64(ph->filesz) > size - Read64(ph->offset))
      return;
    hdrvaddr = Read64(ph->vaddr);
    c.p = (const u8 *)elf + Read64(ph->offset);
    c.end = c.p + Read64(ph->filesz);
    c.bad = false;
    if (GetU8(&c) != 1)
      return;  // version
    {
      u8 enc = GetU8(&c);
      GetU8(&c);  // fde_count_enc
      GetU8(&c);  // table_enc
      if ((enc & 0x70) == DW_EH_PE_datarel) {
        ehvaddr = hdrvaddr + GetEncoded(&c, enc & 0x0f, 0, 0, false);
      } else {
        ehvaddr = GetEncoded(
            &c, enc, hdrvaddr + (c.p - ((const u8 *)elf + Read64(ph->offset))),
            0, true);
      }
    }
    if (c.bad)
      return;
    for (j = 0; j < Read16(elf->phnum); ++j) {
      if (!(ld = GetPhdr(elf, size, j)))
        continue;
      if (Read32(ld->type) != PT_LOAD_)
        continue;
      if (ehvaddr < (i64)Read64(ld->vaddr) ||
          ehvaddr >= (i64)(Read64(ld->vaddr) + Read64(ld->filesz))) {
        continue;
      }
      {
        u64 off = Read64(ld->offset) + (ehvaddr - Read64(ld->vaddr));
        u64 len = Read64(ld->vaddr) + Read64(ld->filesz) - ehvaddr;
        if (off >= size)
          return;
        if (len > size - off)
          len = size - off;
        AddTable(u, false, ehvaddr + skew, skew, (const u8 *)elf + off, len);
      }
      return;
    }
    return;
  }
}

/**
 * Loads call frame information from ELF image.
 *
 * @param elf is the ELF image as it exists on disk
 * @param skew is runtime address minus link address
 */
void UnwindLoadElf(struct Unwinder *u, const Elf64_Ehdr_ *elf, size_t size,
                   i64 skew) {
  int i;
  void *data;
  const char *name;
  const Elf64_Shdr_ *sh;
  bool haveehframe = false;
  if (size < sizeof(Elf64_Ehdr_))
    return;
  if (Read16(elf->machine) != EM_NEXGEN32E_)
    return;
  for (i = 0; i < Read16(elf->shnum); ++i) {
    if (!(sh = GetSection(elf, size, i)))
      continue;
    if (Read32(sh->type) != SHT_PROGBITS_)
      continue;
    if (Read64(sh->flags) & SHF_COMPRESSED_)
      continue;
    if (!(name = GetElfSectionName(elf, size, (Elf64_Shdr_ *)sh)))
      continue;
    if (!strcmp(name, ".eh_frame")) {
      if ((data = GetElfSectionAddress(elf, size, sh))) {
        AddTable(u, false, Read64(sh->addr) + skew, skew, data,
                 Read64(sh->size));
        haveehframe = true;
      }
    } else if (!strcmp(name, ".debug_frame")) {
      if ((data = GetElfSectionAddress(elf, size, sh))) {
        AddTable(u, true, 0, skew, data, Read64(sh->size));
      }
    }
  }
  if (!haveehframe) {
    LoadEhFrameHdr(u, elf, size, skew);
  }
}

void UnwindFree(struct Unwinder *u) {
  long i;
  for (i = 0; i < u->i; ++i) {
    FreeTable(u->p + i);
  }
  free(u->p);
  memset(u, 0, sizeof(*u));
}

static const struct UnwindFde *SearchTable(const struct UnwindTable *t,
                                           i64 pc) {
  size_t l, r, m;
  if (!(t->lo <= pc && pc < t->hi))
    return 0;
  l = 0;
  r = t->nfdes;
  while (l < r) {
    m = l + (r - l) / 2;
    if (t->fdes[m].lo > pc) {
      r = m;
    } else {
      l = m + 1;
    }
  }
  // fdes may nest or overlap in rare cases so check a few predecessors
  for (m = l; m-- && l - m <= 8;) {
    if (t->fdes[m].lo <= pc && pc < t->fdes[m].hi) {
      return t->fdes + m;
    }
  }
  return 0;
}

/**
 * Finds frame description entry for program counter.
 *
 * We prefer .eh_frame over .debug_frame when both exist.
 */
const struct UnwindFde *UnwindFindFde(const struct Unwinder *u, i64 pc,
                                      const struct UnwindTable **out_table) {
  int pass;
  long i;
  const struct UnwindFde *f;
  for (pass = 0; pass < 2; ++pass) {
    for (i = 0; i < u->i; ++i) {
      if (u->p[i].debug != (pass == 1))
        continue;
      if ((f = SearchTable(u->p + i, pc))) {
        *out_table = u->p + i;
        return f;
      }
    }
  }
  return 0;
}

////////////////////////////////////////////////////////////////////////////////
// CALL FRAME INSTRUCTION INTERPRETER

enum RuleKind {
  kRuleSame,  // register has same value as in callee (the default)
  kRuleUndefined,
  kRuleOffset,     // saved at cfa+n
  kRuleValOffset,  // value is cfa+n
  kRuleRegister,   // value is in register n
  kRuleExpression,
  kRuleValExpression,
};

struct Rule {
  u8 kind;
  i64 n;
  const u8 *expr;  // points to expression bytes (after length)
  u64 len;
};

struct Row {
  bool cfaexpr;  // cfa is computed by expression
  int cfareg;
  i64 cfaoff;
  const u8 *cfaexp;
  u64 cfalen;
  struct Rule reg[UNWIND_REGS];
};

static void SetRule(struct Row *row, u64 reg, u8 kind, i64 n) {
  if (reg >= UNWIND_REGS)
    return;  // e.g. xmm registers we don't track
  row->reg[reg].kind = kind;
  row->reg[reg].n = n;
  row->reg[reg].expr = 0;
  row->reg[reg].len = 0;
}

// implements DW_CFA_restore which goes back to the rule set by the cie
static void RestoreRule(struct Row *row, u64 reg, const struct Row *init) {
  if (init) {
    row->reg[reg] = init->reg[reg];
  } else {
    memset(&row->reg[reg], 0, sizeof(row->reg[reg]));  // kRuleSame
  }
}

static bool GetBlock(struct Cursor *c, const u8 **expr, u64 *len) {
  *len = GetUleb(c);
  if (c->bad || *len > (u64)(c->end - c->p)) {
    c->bad = true;
    return false;
  }
  *expr = c->p;
  c->p += *len;
  return true;
}

/**
 * Runs call frame instructions until we pass target pc.
 *
 * @param loc is the starting location, i.e. fde pc_begin
 * @param target is the address whose row we want, or -1 for all
 * @param init is the row as it existed after cie instructions
 * @param stack has room for kMaxRememberDepth rows
 */
static bool RunCfiImpl(const struct UnwindTable *t, const struct Cie *cie,
                       const u8 *insns, const u8 *end, u64 loc, u64 target,
                       struct Row *row, const struct Row *init,
                       struct Row *stack) {
  u8 op;
  u64 reg, newloc;
  long steps = 0;
  int depth = 0;
  struct Cursor c;
  struct Rule rule;
  c.p = insns;
  c.end = end;
  c.bad = false;
  while (c.p < c.end) {
    if (++steps > kMaxCfiInstructions)
      return false;
    op = GetU8(&c);
    newloc = loc;
    switch (op & 0xc0) {
      case DW_CFA_advance_loc:
        newloc = loc + (op & 0x3f) * cie->caf;
        goto Advance;
      case DW_CFA_offset:
        SetRule(row, op & 0x3f, kRuleOffset, GetUleb(&c) * cie->daf);
        continue;
      case DW_CFA_restore:
        reg = op & 0x3f;
        if (reg < UNWIND_REGS) {
          RestoreRule(row, reg, init);
        }
        continue;
      default:
        break;
    }
    switch (op) {
      case DW_CFA_nop:
        break;
      case DW_CFA_set_loc:
        newloc =
            GetEncoded(&c, cie->fdeenc, FieldAddress(t, c.p), t->skew, true);
        goto Advance;
      case DW_CFA_advance_loc1:
        newloc = loc + GetU8(&c) * cie->caf;
        goto Advance;
      case DW_CFA_advance_loc2:
        newloc = loc + GetU16(&c) * cie->caf;
        goto Advance;
      case DW_CFA_advance_loc4:
        newloc = loc + GetU32(&c) * cie->caf;
        goto Advance;
      case DW_CFA_offset_extended:
        reg = GetUleb(&c);
        SetRule(row, reg, kRuleOffset, GetUleb(&c) * cie->daf);
        break;
      case DW_CFA_offset_extended_sf:
        reg = GetUleb(&c);
        SetRule(row, reg, kRuleOffset, GetSleb(&c) * cie->daf);
        break;
      case DW_CFA_GNU_negative_offset_extended:
        reg = GetUleb(&c);
        SetRule(row, reg, kRuleOffset, -(i64)(GetUleb(&c) * cie->daf));
        break;
      case DW_CFA_val_offset:
        reg = GetUleb(&c);
        SetRule(row, reg, kRuleValOffset, GetUleb(&c) * cie->daf);
        break;
      case DW_CFA_val_offset_sf:
        reg = GetUleb(&c);
        SetRule(row, reg, kRuleValOffset, GetSleb(&c) * cie->daf);
        break;
      case DW_CFA_restore_extended:
        reg = GetUleb(&c);
        if (reg < UNWIND_REGS) {
          RestoreRule(row, reg, init);
        }
        break;
      case DW_CFA_undefined:
        SetRule(row, GetUleb(&c), kRuleUndefined, 0);
        break;
      case DW_CFA_same_value:
        SetRule(row, GetUleb(&c), kRuleSame, 0);
        break;
      case DW_CFA_register:
        reg = GetUleb(&c);
        SetRule(row, reg, kRuleRegister, GetUleb(&c));
        break;
      case DW_CFA_remember_state:
        if (depth == kMaxRememberDepth)
          return false;
        stack[depth++] = *row;
        break;
      case DW_CFA_restore_state:
        if (!depth)
          return false;
        *row = stack[--depth];
        break;
      case DW_CFA_def_cfa:
        row->cfaexpr = false;
        row->cfareg = GetUleb(&c);
        row->cfaoff = GetUleb(&c);
        break;
      case DW_CFA_def_cfa_sf:
        row->cfaexpr = false;
        row->cfareg = GetUleb(&c);
        row->cfaoff = GetSleb(&c) * cie->daf;
        break;
      case DW_CFA_def_cfa_register:
        row->cfaexpr = false;
        row->cfareg = GetUleb(&c);
        break;
      case DW_CFA_def_cfa_offset:
        row->cfaoff = GetUleb(&c);
        break;
      case DW_CFA_def_cfa_offset_sf:
        row->cfaoff = GetSleb(&c) * cie->daf;
        break;
      case DW_CFA_def_cfa_expression:
        row->cfaexpr = true;
        GetBlock(&c, &row->cfaexp, &row->cfalen);
        break;
      case DW_CFA_expression:
      case DW_CFA_val_expression:
        reg = GetUleb(&c);
        rule.kind =
            op == DW_CFA_expression ? kRuleExpression : kRuleValExpression;
        rule.n = 0;
        if (GetBlock(&c, &rule.expr, &rule.len) && reg < UNWIND_REGS) {
          row->reg[reg] = rule;
        }
        break;
      case DW_CFA_GNU_args_size:
        GetUleb(&c);  // only matters for landing pads
        break;
      default:
        return false;  // unknown opcode means we can't trust this
    }
    if (c.bad)
      return false;
    continue;
  Advance:
    if (c.bad)
      return false;
    if (newloc > target)
      break;
    loc = newloc;
  }
  return !c.bad;
}

// allocates the DW_CFA_remember_state stack on the heap, since it's too
// big to put on the stack, and frees it no matter how RunCfiImpl() exits
static bool RunCfi(const struct UnwindTable *t, const struct Cie *cie,
                   const u8 *insns, const u8 *end, u64 loc, u64 target,
                   struct Row *row, const struct Row *init) {
  bool ok;
  struct Row *stack;
  if (!(stack = (struct Row *)malloc(sizeof(struct Row) * kMaxRememberDepth)))
    return false;
  ok = RunCfiImpl(t, cie, insns, end, loc, target, row, init, stack);
  free(stack);
  return ok;
}

////////////////////////////////////////////////////////////////////////////////
// DWARF EXPRESSION EVALUATOR

struct Context {
  struct Dis *dis;
  const struct UnwindTable *table;
  const struct UnwindRegs *regs;
  unwind_read_f read;
  void *readctx;
};

static bool ReadU64(struct Context *x, i64 addr, u64 *out) {
  u8 b[8];
  if (!x->read(x->readctx, addr, b, 8))
    return false;
  *out = Read64(b);
  return true;
}

static bool GetReg(const struct UnwindRegs *r, u64 reg, u64 *out) {
  if (reg >= UNWIND_REGS)
    return false;
  if (!(r->valid & (1u << reg)))
    return false;
  *out = r->r[reg];
  return true;
}

static bool Evaluate(struct Context *x, const u8 *expr, u64 len, bool pushcfa,
                     u64 cfa, u64 *out) {
  u8 op;
  int sp = 0;
  long steps = 0;
  struct Cursor c;
  u64 a, b, reg, stack[kMaxExprStack];
#define PUSH(v)              \
  do {                       \
    u64 v_ = (v);            \
    if (sp == kMaxExprStack) \
      return false;          \
    stack[sp++] = v_;        \
  } while (0)
#define NEED(n) \
  if (sp < (n)) \
  return false
  c.p = expr;
  c.end = expr + len;
  c.bad = false;
  if (pushcfa)
    PUSH(cfa);
  while (c.p < c.end) {
    if (++steps > kMaxExprSteps)
      return false;
    op = GetU8(&c);
    if (DW_OP_lit0 <= op && op <= DW_OP_lit31) {
      PUSH(op - DW_OP_lit0);
      continue;
    }
    if (DW_OP_reg0 <= op && op <= DW_OP_reg31) {
      if (!GetReg(x->regs, op - DW_OP_reg0, &a))
        return false;
      PUSH(a);
      continue;
    }
    if (DW_OP_breg0 <= op && op <= DW_OP_breg31) {
      b = GetSleb(&c);
      if (!GetReg(x->regs, op - DW_OP_breg0, &a))
        return false;
      PUSH(a + b);
      continue;
    }
    switch (op) {
      case DW_OP_addr:
        a = GetU64(&c);
        PUSH(a ? a + x->table->skew : 0);
        break;
      case DW_OP_deref:
        NEED(1);
        if (!ReadU64(x, stack[sp - 1], &stack[sp - 1]))
          return false;
        break;
      case DW_OP_deref_size: {
        u8 buf[8];
        int i, n = GetU8(&c);
        NEED(1);
        if (n < 1 || n > 8)
          return false;
        if (!x->read(x->readctx, stack[sp - 1], buf, n))
          return false;
        for (a = 0, i = n; i--;)
          a = a << 8 | buf[i];
        stack[sp - 1] = a;
        break;
      }
      case DW_OP_const1u:
        PUSH(GetU8(&c));
        break;
      case DW_OP_const1s:
        PUSH((i8)GetU8(&c));
        break;
      case DW_OP_const2u:
        PUSH(GetU16(&c));
        break;
      case DW_OP_const2s:
        PUSH((i16)GetU16(&c));
        break;
      case DW_OP_const4u:
        PUSH(GetU32(&c));
        break;
      case DW_OP_const4s:
        PUSH((i32)GetU32(&c));
        break;
      case DW_OP_const8u:
      case DW_OP_const8s:
        PUSH(GetU64(&c));
        break;
      case DW_OP_constu:
        PUSH(GetUleb(&c));
        break;
      case DW_OP_consts:
        PUSH(GetSleb(&c));
        break;
      case DW_OP_dup:
        NEED(1);
        PUSH(stack[sp - 1]);
        break;
      case DW_OP_drop:
        NEED(1);
        --sp;
        break;
      case DW_OP_over:
        NEED(2);
        PUSH(stack[sp - 2]);
        break;
      case DW_OP_pick:
        a = GetU8(&c);
        if (a >= (u64)sp)
          return false;
        PUSH(stack[sp - 1 - a]);
        break;
      case DW_OP_swap:
        NEED(2);
        a = stack[sp - 1];
        stack[sp - 1] = stack[sp - 2];
        stack[sp - 2] = a;
        break;
      case DW_OP_rot:
        NEED(3);
        a = stack[sp - 1];
        stack[sp - 1] = stack[sp - 2];
        stack[sp - 2] = stack[sp - 3];
        stack[sp - 3] = a;
        break;
      case DW_OP_abs:
        NEED(1);
        if ((i64)stack[sp - 1] < 0)
          stack[sp - 1] = -stack[sp - 1];
        break;
      case DW_OP_neg:
        NEED(1);
        stack[sp - 1] = -stack[sp - 1];
        break;
      case DW_OP_not:
        NEED(1);
        stack[sp - 1] = ~stack[sp - 1];
        break;
      case DW_OP_plus_uconst:
        NEED(1);
        stack[sp - 1] += GetUleb(&c);
        break;
      case DW_OP_and:
      case DW_OP_div:
      case DW_OP_minus:
      case DW_OP_mod:
      case DW_OP_mul:
      case DW_OP_or:
      case DW_OP_plus:
      case DW_OP_shl:
      case DW_OP_shr:
      case DW_OP_shra:
      case DW_OP_xor:
      case DW_OP_eq:
      case DW_OP_ge:
      case DW_OP_gt:
      case DW_OP_le:
      case DW_OP_lt:
      case DW_OP_ne:
        NEED(2);
        b = stack[--sp];  // top
        a = stack[sp - 1];
        switch (op) {
          case DW_OP_and:
            a &= b;
            break;
          case DW_OP_div:
            if (!b)
              return false;
            if ((i64)a == INT64_MIN && (i64)b == -1)
              return false;
            a = (i64)a / (i64)b;
            break;
          case DW_OP_minus:
            a -= b;
            break;
          case DW_OP_mod:
            if (!b)
              return false;
            a %= b;
            break;
          case DW_OP_mul:
            a *= b;
            break;
          case DW_OP_or:
            a |= b;
            break;
          case DW_OP_plus:
            a += b;
            break;
          case DW_OP_shl:
            a = b < 64 ? a << b : 0;
            break;
          case DW_OP_shr:
            a = b < 64 ? a >> b : 0;
            break;
          case DW_OP_shra:
            a = (u64)((i64)a >> (b < 64 ? b : 63));
            break;
          case DW_OP_xor:
            a ^= b;
            break;
          case DW_OP_eq:
            a = (i64)a == (i64)b;
            break;
          case DW_OP_ge:
            a = (i64)a >= (i64)b;
            break;
          case DW_OP_gt:
            a = (i64)a > (i64)b;
            break;
          case DW_OP_le:
            a = (i64)a <= (i64)b;
            break;
          case DW_OP_lt:
            a = (i64)a < (i64)b;
            break;
          case DW_OP_ne:
            a = (i64)a != (i64)b;
            break;
          default:
            __builtin_unreachable();
        }
        stack[sp - 1] = a;
        break;
      case DW_OP_skip:
      case DW_OP_bra: {
        i64 off = (i16)GetU16(&c);
        if (op == DW_OP_bra) {
          NEED(1);
          if (!stack[--sp])
            break;
        }
        if (off < expr - c.p || off > c.end - c.p)
          return false;
        c.p += off;
        break;
      }
      case DW_OP_regx:
        reg = GetUleb(&c);
        if (!GetReg(x->regs, reg, &a))
          return false;
        PUSH(a);
        break;
      case DW_OP_bregx:
        reg = GetUleb(&c);
        b = GetSleb(&c);
        if (!GetReg(x->regs, reg, &a))
          return false;
        PUSH(a + b);
        break;
      case DW_OP_call_frame_cfa:
        if (!pushcfa)
          return false;  // invalid inside cfa expression
        PUSH(cfa);
        break;
      case DW_OP_nop:
        break;
      case DW_OP_stack_value:
        goto Done;
      default:
        return false;
    }
    if (c.bad)
      return false;
  }
Done:
  if (c.bad || !sp)
    return false;
  *out = stack[sp - 1];
  return true;
#undef NEED
#undef PUSH
}

////////////////////////////////////////////////////////////////////////////////
// STEPPING

static int StepCfi(struct Context *x, const struct UnwindTable *t,
                   const struct UnwindFde *f, u64 pc, struct UnwindRegs *r,
                   bool *precise, struct UnwindFrame *out) {
  int i;
  u64 cfa, val;
  struct Fde fde;
  struct Row row, init;
  struct UnwindRegs nr;
  if (!ParseFde(t, f->off, &fde))
    return kUnwindError;
  memset(&row, 0, sizeof(row));
  row.cfareg = UNWIND_RSP;
  if (!RunCfi(t, &fde.cie, fde.cie.insns, fde.cie.end, 0, -1, &row, 0)) {
    return kUnwindError;
  }
  init = row;
  if (!RunCfi(t, &fde.cie, fde.insns, fde.end, fde.lo, pc, &row, &init)) {
    return kUnwindError;
  }
  // compute canonical frame address
  if (row.cfaexpr) {
    if (!Evaluate(x, row.cfaexp, row.cfalen, false, 0, &cfa)) {
      return kUnwindError;
    }
  } else {
    if (!GetReg(r, row.cfareg, &val))
      return kUnwindError;
    cfa = val + row.cfaoff;
  }
  out->cfa = cfa;
  // compute caller's registers
  nr = *r;
  if (!fde.cie.signal) {
    // caller-saved registers are clobbered by the call. we can't know
    // their values in the caller unless the cfi tells us explicitly.
    nr.valid &= kCalleeSaved;
  }
  nr.r[UNWIND_RSP] = cfa;
  nr.valid |= 1u << UNWIND_RSP;
  for (i = 0; i < UNWIND_REGS; ++i) {
    switch (row.reg[i].kind) {
      case kRuleSame:
        continue;
      case kRuleUndefined:
        nr.valid &= ~(1u << i);
        continue;
      case kRuleOffset:
        if (!ReadU64(x, cfa + row.reg[i].n, &val))
          return kUnwindError;
        break;
      case kRuleValOffset:
        val = cfa + row.reg[i].n;
        break;
      case kRuleRegister:
        if (!GetReg(r, row.reg[i].n, &val))
          return kUnwindError;
        break;
      case kRuleExpression:
        if (!Evaluate(x, row.reg[i].expr, row.reg[i].len, true, cfa, &val) ||
            !ReadU64(x, val, &val)) {
          return kUnwindError;
        }
        break;
      case kRuleValExpression:
        if (!Evaluate(x, row.reg[i].expr, row.reg[i].len, true, cfa, &val)) {
          return kUnwindError;
        }
        break;
      default:
        __builtin_unreachable();
    }
    nr.r[i] = val;
    nr.valid |= 1u << i;
  }
  // the return address column becomes the caller's program counter
  if (row.reg[fde.cie.ra].kind == kRuleUndefined) {
    return kUnwindEnd;  // e.g. _start says there's no caller
  }
  if (row.reg[fde.cie.ra].kind == kRuleSame) {
    if (!GetReg(r, fde.cie.ra, &val))
      return kUnwindError;
  } else {
    val = nr.r[fde.cie.ra];
  }
  nr.r[UNWIND_RIP] = val;
  nr.valid |= 1u << UNWIND_RIP;
  if (!val)
    return kUnwindEnd;
  if (!fde.cie.signal && nr.r[UNWIND_RSP] <= r->r[UNWIND_RSP]) {
    return kUnwindError;  // stack must grow up as we unwind
  }
  *r = nr;
  *precise = fde.cie.signal;
  out->trampoline = fde.cie.signal;
  return kUnwindCfi;
}

static bool ReadCode(struct Context *x, i64 addr, u8 *buf, size_t n) {
  return x->read(x->readctx, addr, buf, n);
}

// detects blink's __restore_rt trampoline. we don't trust the cfi that
// libc may supply for it, because blink's struct SignalFrame doesn't use
// the same layout as the linux kernel.
static i64 IsSigreturn(struct Context *x, u64 pc) {
  u8 b[9];
  static const u8 kMovRax[9] = {0x48, 0xc7, 0xc0, 0x0f, 0, 0, 0, 0x0f, 0x05};
  static const u8 kMovEax[7] = {0xb8, 0x0f, 0, 0, 0, 0x0f, 0x05};
  if (ReadCode(x, pc, b, 9) && !memcmp(b, kMovRax, 9))
    return pc;
  if (ReadCode(x, pc, b, 7) && !memcmp(b, kMovEax, 7))
    return pc;
  if (ReadCode(x, pc - 7, b, 9) && !memcmp(b, kMovRax, 9))
    return pc - 7;
  if (ReadCode(x, pc - 5, b, 7) && !memcmp(b, kMovEax, 7))
    return pc - 5;
  return 0;
}

static int StepSigreturn(struct Context *x, struct UnwindRegs *r, bool *precise,
                         struct UnwindFrame *out) {
  i64 uc;
  struct ucontext_linux ctx;
  if (!(r->valid & (1u << UNWIND_RSP)))
    return kUnwindError;
  uc = r->r[UNWIND_RSP] - 8 + offsetof(struct SignalFrame, uc);
  if (!x->read(x->readctx, uc, &ctx, sizeof(ctx)))
    return kUnwindError;
  out->cfa = r->r[UNWIND_RSP] - 8 + sizeof(struct SignalFrame);
  r->r[UNWIND_RAX] = Read64(ctx.rax);
  r->r[UNWIND_RDX] = Read64(ctx.rdx);
  r->r[UNWIND_RCX] = Read64(ctx.rcx);
  r->r[UNWIND_RBX] = Read64(ctx.rbx);
  r->r[UNWIND_RSI] = Read64(ctx.rsi);
  r->r[UNWIND_RDI] = Read64(ctx.rdi);
  r->r[UNWIND_RBP] = Read64(ctx.rbp);
  r->r[UNWIND_RSP] = Read64(ctx.rsp);
  r->r[8] = Read64(ctx.r8);
  r->r[9] = Read64(ctx.r9);
  r->r[10] = Read64(ctx.r10);
  r->r[11] = Read64(ctx.r11);
  r->r[12] = Read64(ctx.r12);
  r->r[13] = Read64(ctx.r13);
  r->r[14] = Read64(ctx.r14);
  r->r[15] = Read64(ctx.r15);
  r->r[UNWIND_RIP] = Read64(ctx.rip);
  r->valid = (1u << UNWIND_REGS) - 1;
  *precise = true;
  out->trampoline = true;
  return kUnwindSignal;
}

static bool IsCode(struct Dis *d, u64 pc) {
  long i;
  bool havetext = false;
  if (!d)
    return true;
  for (i = 0; i < d->loads.i; ++i) {
    if (!d->loads.p[i].istext)
      continue;
    havetext = true;
    if (d->loads.p[i].addr <= (i64)pc &&
        (i64)pc < d->loads.p[i].addr + d->loads.p[i].size) {
      return true;
    }
  }
  if (havetext) {
    // could be anonymous memory, e.g. jit; trust symbol table if it
    // knows about this address, otherwise assume it's not code
    return DisFindSym(d, pc) != -1;
  }
  return true;
}

// pops return address with the stack pointer at cfa-8
static int PopReturn(struct Context *x, struct UnwindRegs *r, u64 cfa,
                     struct UnwindFrame *out) {
  u64 ra;
  if (!ReadU64(x, cfa - 8, &ra))
    return kUnwindError;
  if (!ra)
    return kUnwindEnd;
  if (!IsCode(x->dis, ra))
    return kUnwindError;
  out->cfa = cfa;
  r->valid &= kCalleeSaved;
  r->r[UNWIND_RSP] = cfa;
  r->r[UNWIND_RIP] = ra;
  r->valid |= 1u << UNWIND_RSP | 1u << UNWIND_RIP;
  return kUnwindPrologue;
}

// recognizes when the stack pointer is known precisely because we're
// sitting on a `ret` or somewhere in a standard function prologue.
static int StepPrologue(struct Context *x, u64 pc, struct UnwindRegs *r,
                        struct UnwindFrame *out) {
  u8 b[8];
  long sym;
  u64 sp, fn, rbp;
  if (!(r->valid & (1u << UNWIND_RSP)))
    return kUnwindError;
  sp = r->r[UNWIND_RSP];
  // ret / rep ret / ret imm16
  if (ReadCode(x, pc, b, 3) &&
      (b[0] == 0xc3 || b[0] == 0xc2 || (b[0] == 0xf3 && b[1] == 0xc3))) {
    return PopReturn(x, r, sp + 8, out);
  }
  if (!x->dis || (sym = DisFindSym(x->dis, pc)) == -1)
    return kUnwindError;
  fn = x->dis->syms.p[sym].addr;
  if (pc - fn > 8 || !ReadCode(x, fn, b, 8))
    return kUnwindError;
  if (b[0] == 0xf3 && b[1] == 0x0f && b[2] == 0x1e && b[3] == 0xfa) {
    fn += 4;  // endbr64
    memmove(b, b + 4, 4);
  }
  if (pc <= fn) {
    return PopReturn(x, r, sp + 8, out);  // nothing pushed yet
  }
  if (b[0] == 0x55 && pc == fn + 1) {  // push %rbp
    if (!ReadU64(x, sp, &rbp))
      return kUnwindError;
    if (PopReturn(x, r, sp + 16, out) != kUnwindPrologue)
      return kUnwindError;
    r->r[UNWIND_RBP] = rbp;
    r->valid |= 1u << UNWIND_RBP;
    return kUnwindPrologue;
  }
  return kUnwindError;
}

static int StepFramePointer(struct Context *x, struct UnwindRegs *r,
                            struct UnwindFrame *out) {
  u64 bp, sp, nbp, ra;
  if (!(r->valid & (1u << UNWIND_RBP)))
    return kUnwindError;
  bp = r->r[UNWIND_RBP];
  if (!bp)
    return kUnwindEnd;
  if (bp & 7)
    return kUnwindError;
  if ((r->valid & (1u << UNWIND_RSP))) {
    sp = r->r[UNWIND_RSP];
    if (bp < sp)
      return kUnwindError;
  }
  if (!ReadU64(x, bp, &nbp) || !ReadU64(x, bp + 8, &ra)) {
    return kUnwindError;
  }
  if (!ra)
    return kUnwindEnd;
  if (!IsCode(x->dis, ra))
    return kUnwindError;
  if (nbp && nbp <= bp)
    return kUnwindError;  // must grow toward stack top
  out->cfa = bp + 16;
  r->valid &= kCalleeSaved;
  r->r[UNWIND_RBP] = nbp;
  r->r[UNWIND_RSP] = bp + 16;
  r->r[UNWIND_RIP] = ra;
  r->valid |= 1u << UNWIND_RBP | 1u << UNWIND_RSP | 1u << UNWIND_RIP;
  return kUnwindFramePointer;
}

/**
 * Unwinds one stack frame.
 *
 * @param d has symbols and unwind tables, or may be null
 * @param r has registers of current frame, which are updated in place
 *     to hold the registers of the caller's frame on success
 * @param precise should be true if `r` is the actual cpu state of the
 *     frame (e.g. top of stack, or interrupted by signal) rather than
 *     having pc be a return address; it's updated for caller's frame
 * @param read is used to read guest memory
 * @param out receives info about how the frame was unwound
 * @return method on success, or kUnwindEnd at outermost frame, or
 *     kUnwindError if we couldn't figure out how to unwind it
 */
int UnwindStep(struct Dis *d, struct UnwindRegs *r, bool *precise,
               unwind_read_f read, void *readctx, struct UnwindFrame *out) {
  int rc;
  u64 pc, lookup;
  struct Context x;
  const struct UnwindFde *f;
  const struct UnwindTable *t;
  out->cfa = 0;
  out->method = kUnwindError;
  out->trampoline = false;
  if (!(r->valid & (1u << UNWIND_RIP)))
    return kUnwindError;
  pc = r->r[UNWIND_RIP];
  // a return address points after the call instruction, which might be
  // the first byte of the next function if the call was noreturn
  lookup = *precise ? pc : pc - 1;
  x.dis = d;
  x.table = 0;
  x.regs = r;
  x.read = read;
  x.readctx = readctx;
  if (IsSigreturn(&x, pc)) {
    rc = StepSigreturn(&x, r, precise, out);
  } else if (d && (f = UnwindFindFde(&d->unwind, lookup, &t))) {
    x.table = t;
    rc = StepCfi(&x, t, f, lookup, r, precise, out);
  } else if (*precise && (rc = StepPrologue(&x, pc, r, out)) > 0) {
    *precise = false;
  } else {
    rc = StepFramePointer(&x, r, out);
    *precise = false;
  }
  out->method = rc;
  return rc;
}

/**
 * Copies registers of machine for unwinding.
 */
void UnwindGetMachineRegs(struct Machine *m, struct UnwindRegs *r) {
  r->r[UNWIND_RAX] = Get64(m->ax);
  r->r[UNWIND_RDX] = Get64(m->dx);
  r->r[UNWIND_RCX] = Get64(m->cx);
  r->r[UNWIND_RBX] = Get64(m->bx);
  r->r[UNWIND_RSI] = Get64(m->si);
  r->r[UNWIND_RDI] = Get64(m->di);
  r->r[UNWIND_RBP] = Get64(m->bp);
  r->r[UNWIND_RSP] = Get64(m->sp);
  r->r[8] = Get64(m->r8);
  r->r[9] = Get64(m->r9);
  r->r[10] = Get64(m->r10);
  r->r[11] = Get64(m->r11);
  r->r[12] = Get64(m->r12);
  r->r[13] = Get64(m->r13);
  r->r[14] = Get64(m->r14);
  r->r[15] = Get64(m->r15);
  r->r[UNWIND_RIP] = m->ip;
  r->valid = (1u << UNWIND_REGS) - 1;
}

/**
 * Copies guest memory without changing anything.
 *
 * This bypasses memory protection, like SpyAddress(). The caller should
 * arrange to catch SIGBUS/SIGSEGV if the host memory might be a file
 * mapping that's been truncated.
 */
bool UnwindCopyFromGuest(struct Machine *m, i64 addr, void *buf, size_t n) {
  u8 *p;
  size_t k;
  while (n) {
    k = 4096 - (addr & 4095);
    if (k > n)
      k = n;
    if (!(p = SpyAddress(m, addr)))
      return false;
    memcpy(buf, p, k);
    buf = (u8 *)buf + k;
    addr += k;
    n -= k;
  }
  return true;
}
