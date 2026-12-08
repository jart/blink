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
#include "blink/vga.h"
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "blink/buffer.h"
#include "blink/macros.h"
#include "blink/timespec.h"

// vga digital-to-analog converter, i.e. the 256 color palette, where
// each color component is six bits wide, i.e. 0..63
u8 g_vgadac[256][3];

static u8 dacwrite;  // palette index selected by writing port 0x3C8
static u8 dacread;   // palette index selected by writing port 0x3C7
static u8 dacwsub;   // which rgb component port 0x3C9 writes next
static u8 dacrsub;   // which rgb component port 0x3C9 reads next
static u8 dacstate;  // 0 if last selected for reading, otherwise 3

static void SetDac(int i, int r, int g, int b) {
  g_vgadac[i][0] = r;
  g_vgadac[i][1] = g;
  g_vgadac[i][2] = b;
}

/**
 * Loads the palette that IBM VGA BIOS installs when entering mode 13h.
 *
 * The first 16 entries are the CGA colors and the next 16 are a ramp of
 * grays. Then come nine runs of 24 hues going around the color wheel
 * from blue to magenta to red to yellow to green to cyan, at three
 * levels of saturation for each of three intensities. The last eight
 * entries are black.
 */
void ResetVgaPalette(void) {
  int i, j, k, h;
  static const u8 kCga[16][3] = {
      {0, 0, 0},    {0, 0, 42},   {0, 42, 0},   {0, 42, 42},
      {42, 0, 0},   {42, 0, 42},  {42, 21, 0},  {42, 42, 42},
      {21, 21, 21}, {21, 21, 63}, {21, 63, 21}, {21, 63, 63},
      {63, 21, 21}, {63, 21, 63}, {63, 63, 21}, {63, 63, 63},
  };
  static const u8 kGray[16] = {0,  5,  8,  11, 14, 17, 20, 24,
                               28, 32, 36, 40, 45, 50, 56, 63};
  // component levels for each [intensity][saturation] from low to high
  static const u8 kLevel[3][3][5] = {
      {{0, 16, 31, 47, 63}, {31, 39, 47, 55, 63}, {45, 49, 54, 58, 63}},
      {{0, 7, 14, 21, 28}, {14, 17, 21, 24, 28}, {20, 22, 24, 26, 28}},
      {{0, 4, 8, 12, 16}, {8, 10, 12, 14, 16}, {11, 12, 13, 15, 16}},
  };
  // which level each component takes as the hue goes around the wheel
  static const u8 kHue[24][3] = {
      {0, 0, 4}, {1, 0, 4}, {2, 0, 4}, {3, 0, 4}, {4, 0, 4}, {4, 0, 3},
      {4, 0, 2}, {4, 0, 1}, {4, 0, 0}, {4, 1, 0}, {4, 2, 0}, {4, 3, 0},
      {4, 4, 0}, {3, 4, 0}, {2, 4, 0}, {1, 4, 0}, {0, 4, 0}, {0, 4, 1},
      {0, 4, 2}, {0, 4, 3}, {0, 4, 4}, {0, 3, 4}, {0, 2, 4}, {0, 1, 4},
  };
  for (i = 0; i < 16; ++i) {
    SetDac(i, kCga[i][0], kCga[i][1], kCga[i][2]);
    SetDac(16 + i, kGray[i], kGray[i], kGray[i]);
  }
  for (i = 32, j = 0; j < 3; ++j) {
    for (k = 0; k < 3; ++k) {
      for (h = 0; h < 24; ++h) {
        SetDac(i++, kLevel[j][k][kHue[h][0]], kLevel[j][k][kHue[h][1]],
               kLevel[j][k][kHue[h][2]]);
      }
    }
  }
  for (; i < 256; ++i) {
    SetDac(i, 0, 0, 0);
  }
}

// software waits for vertical retrace to pace animation and to avoid
// tearing, so pretend the display refreshes at 70hz like mode 13h does
static bool IsInVerticalRetrace(void) {
  struct timespec now = GetTime();
  u64 us = (u64)now.tv_sec * 1000000 + now.tv_nsec / 1000;
  return us % 14286 < 1000;
}

int VgaIn(u16 port) {
  int x;
  switch (port) {
    case 0x3C6:  // pel mask
      return 0xFF;
    case 0x3C7:  // dac state
      return dacstate;
    case 0x3C8:  // dac write index
      return dacwrite;
    case 0x3C9:  // dac data
      x = g_vgadac[dacread][dacrsub];
      if (++dacrsub == 3) {
        dacrsub = 0;
        ++dacread;
      }
      return x;
    case 0x3DA:  // input status #1
      // bit 3 is vertical retrace; bit 0 means display is disabled
      // which is also true during vertical retrace
      return IsInVerticalRetrace() ? 0x09 : 0x00;
    default:
      return -1;
  }
}

void VgaOut(u16 port, u8 x) {
  switch (port) {
    case 0x3C7:  // dac read index
      dacread = x;
      dacrsub = 0;
      dacstate = 0;
      break;
    case 0x3C8:  // dac write index
      dacwrite = x;
      dacwsub = 0;
      dacstate = 3;
      break;
    case 0x3C9:  // dac data
      g_vgadac[dacwrite][dacwsub] = x & 63;
      if (++dacwsub == 3) {
        dacwsub = 0;
        ++dacwrite;
      }
      break;
    default:
      break;
  }
}

// John Costella's Magic Kernel, a quadratic b-spline spanning ±3/2
static double MagicKernel(double x) {
  x = fabs(x);
  if (x <= .5)
    return .75 - x * x;
  if (x <= 1.5)
    return .5 * (x - 1.5) * (x - 1.5);
  return 0;
}

// Magic Kernel Sharp 2021 as one continuous kernel spanning ±9/2, which
// is the magic kernel convolved with the sharp 2021 taps (eq. 35 in
// https://johncostella.com/magic/mks.pdf)
static double MagicKernelSharp(double x) {
  return (204 * MagicKernel(x) -                            //
          35 * (MagicKernel(x - 1) + MagicKernel(x + 1)) +  //
          6 * (MagicKernel(x - 2) + MagicKernel(x + 2)) -   //
          1 * (MagicKernel(x - 3) + MagicKernel(x + 3))) /
         144;
}

// weights for resampling one axis of n pixels down to m pixels
struct Resampler {
  int n, m, taps;
  int *first;   // [m] index of the first source pixel for each output
  float *w;     // [m][taps] weights of source pixels for each output
};

static void SetupResampler(struct Resampler *r, int n, int m) {
  int i, j, k, lo, hi;
  double scale, center, sum;
  if (r->n == n && r->m == m)
    return;
  free(r->first);
  free(r->w);
  // when shrinking, the kernel is stretched to span 9 output pixels;
  // and we never enlarge since the panel caps the size at n or below
  scale = MAX(1., (double)n / m);
  r->n = n;
  r->m = m;
  r->taps = (int)ceil(9 * scale) + 1;
  r->first = (int *)calloc(m, sizeof(*r->first));
  r->w = (float *)calloc((size_t)m * r->taps, sizeof(*r->w));
  for (j = 0; j < m; ++j) {
    center = (j + .5) * n / m;  // in source pixel coordinates
    lo = (int)floor(center - 4.5 * scale);
    hi = lo + r->taps;
    r->first[j] = lo;
    for (sum = 0, k = 0, i = lo; i < hi; ++i, ++k) {
      sum += r->w[j * r->taps + k] =
          MagicKernelSharp((i + .5 - center) / scale);
    }
    for (k = 0; k < r->taps; ++k) {
      r->w[j * r->taps + k] /= sum;
    }
  }
}

// clamps source pixel index to the edge, i.e. replicates border pixels
static inline int ClampPixel(int i, int n) {
  return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static u8 ToByte(float x) {
  x = x * (255.f / 63) + .5f;
  return x <= 0 ? 0 : x >= 255 ? 255 : (u8)x;
}

/**
 * Draws mode 13h framebuffer, scaled down to fit inside panel.
 *
 * Each character cell holds two pixels using the upper half block, with
 * its foreground as the top pixel and its background as the bottom one.
 * Since a cell is about twice as tall as it is wide, those pixels come
 * out square, so we keep the picture at the 4:3 aspect ratio of a vga
 * monitor, which displayed mode 13h pixels a little taller than wide.
 *
 * The picture is resampled using Magic Kernel Sharp 2021, separably,
 * first across each row of the framebuffer and then down each column.
 */
void DrawVga(struct Panel *p, u8 *vram) {
  struct Buffer *b;
  float acc[3], *t;
  const float *w;
  u32 top, bot, fg, bg;
  int i, j, k, c, x, y, cols, rows, pw, ph, pad;
  static float *tmp;  // [kVgaHeight][pw][3] rows resampled horizontally
  static u8 *rgb;     // [ph][pw][3] final picture
  static u8 lastvram[kVgaPixels];
  static u8 lastdac[256][3];
  static int lastpw, lastph;
  static struct Resampler rx, ry;
  cols = p->right - p->left;
  rows = p->bottom - p->top;
  if (cols <= 0 || rows <= 0)
    return;
  pw = cols;
  ph = rows * 2;
  if (pw * 3 > ph * 4) {
    pw = ph * 4 / 3;
  } else {
    ph = pw * 3 / 4 & -2;
  }
  pw = MIN(pw, kVgaWidth);
  ph = MIN(ph, kVgaHeight);
  if (pw < 1 || ph < 2)
    return;
  if (!tmp) {
    tmp = (float *)malloc(sizeof(float) * kVgaHeight * kVgaWidth * 3);
    rgb = (u8 *)malloc(kVgaHeight * kVgaWidth * 3);
    lastpw = -1;
  }
  // the tui redraws far more often than programs draw frames
  if (pw != lastpw || ph != lastph || memcmp(lastvram, vram, kVgaPixels) ||
      memcmp(lastdac, g_vgadac, sizeof(lastdac))) {
    lastpw = pw;
    lastph = ph;
    memcpy(lastvram, vram, kVgaPixels);
    memcpy(lastdac, g_vgadac, sizeof(lastdac));
    SetupResampler(&rx, kVgaWidth, pw);
    SetupResampler(&ry, kVgaHeight, ph);
    for (y = 0; y < kVgaHeight; ++y) {
      for (j = 0; j < pw; ++j) {
        acc[0] = acc[1] = acc[2] = 0;
        w = rx.w + j * rx.taps;
        for (k = 0; k < rx.taps; ++k) {
          i = ClampPixel(rx.first[j] + k, kVgaWidth);
          for (c = 0; c < 3; ++c) {
            acc[c] += w[k] * g_vgadac[vram[y * kVgaWidth + i]][c];
          }
        }
        t = tmp + (y * pw + j) * 3;
        t[0] = acc[0];
        t[1] = acc[1];
        t[2] = acc[2];
      }
    }
    for (j = 0; j < ph; ++j) {
      w = ry.w + j * ry.taps;
      for (x = 0; x < pw; ++x) {
        acc[0] = acc[1] = acc[2] = 0;
        for (k = 0; k < ry.taps; ++k) {
          i = ClampPixel(ry.first[j] + k, kVgaHeight);
          t = tmp + (i * pw + x) * 3;
          for (c = 0; c < 3; ++c) {
            acc[c] += w[k] * t[c];
          }
        }
        for (c = 0; c < 3; ++c) {
          rgb[(j * pw + x) * 3 + c] = ToByte(acc[c]);
        }
      }
    }
  }
  pad = (cols - pw) / 2;
  for (y = 0; y < ph / 2; ++y) {
    b = &p->lines[y];
    fg = bg = -1;
    AppendFmt(b, "\033[0m%*s", pad, "");
    for (x = 0; x < pw; ++x) {
      u8 *q = rgb + ((y * 2 + 0) * pw + x) * 3;
      u8 *r = rgb + ((y * 2 + 1) * pw + x) * 3;
      top = (u32)q[0] << 16 | q[1] << 8 | q[2];
      bot = (u32)r[0] << 16 | r[1] << 8 | r[2];
      if (top != fg && bot != bg) {
        AppendFmt(b, "\033[38;2;%d;%d;%d;48;2;%d;%d;%dm", q[0], q[1], q[2],
                  r[0], r[1], r[2]);
      } else if (top != fg) {
        AppendFmt(b, "\033[38;2;%d;%d;%dm", q[0], q[1], q[2]);
      } else if (bot != bg) {
        AppendFmt(b, "\033[48;2;%d;%d;%dm", r[0], r[1], r[2]);
      }
      fg = top;
      bg = bot;
      AppendWide(b, L'▀');
    }
    AppendStr(b, "\033[0m");
  }
}
