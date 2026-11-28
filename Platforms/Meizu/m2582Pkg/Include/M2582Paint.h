// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Bring-up paint channel for the Meizu 22 (M2582).
//
// There is no reachable serial console on this board, pstore/ramoops cannot carry a marker across
// a reboot (the managed zones are reset -- measured in the mainline workspace), and the framebuffer
// log dies with the next repaint. A colour band does survive long enough for a human to look: each
// firmware stage paints one horizontal band, so "which bands are coloured" answers "how far did the
// firmware get" without any logging infrastructure.
//
// Layout: the ABL splash framebuffer at 0xFC800000, 1200x2670, 32 bpp, stride = width * 4.
// Three bands plus a fourth slot for later stages.
//
#ifndef M2582_PAINT_H
#define M2582_PAINT_H

#include <Base.h>

#define M2582_FB_BASE      0xFC800000ULL
#define M2582_FB_WIDTH     1200U
#define M2582_FB_HEIGHT    2670U
#define M2582_FB_STRIDE    (M2582_FB_WIDTH * 4U)
#define M2582_FB_BAND_H    (M2582_FB_HEIGHT / 4U)

// 0xAARRGGBB, alpha ignored by the panel path.
#define M2582_COLOR_RED     0x00FF0000U
#define M2582_COLOR_GREEN   0x0000FF00U
#define M2582_COLOR_BLUE    0x000000FFU
#define M2582_COLOR_YELLOW  0x00FFFF00U
#define M2582_COLOR_WHITE   0x00FFFFFFU
#define M2582_COLOR_MAGENTA 0x00FF00FFU

/**
  Fill band `Index` of the framebuffer with `Colour`.

  Writes are plain stores: before the MMU is enabled they are physical, afterwards the region is
  mapped as a reserved device block by the board's memory map.
**/
STATIC inline VOID
M2582PaintBand (
  IN UINTN   Index,
  IN UINT32  Colour
  )
{
  volatile UINT32  *Row;
  UINTN             Y;
  UINTN             X;

  if (Index >= 4) {
    return;
  }
  for (Y = Index * M2582_FB_BAND_H; Y < (Index + 1) * M2582_FB_BAND_H; Y++) {
    Row = (volatile UINT32 *)(UINTN)(M2582_FB_BASE + (UINT64)Y * M2582_FB_STRIDE);
    for (X = 0; X < M2582_FB_WIDTH; X++) {
      Row[X] = Colour;
    }
  }
}

#endif
