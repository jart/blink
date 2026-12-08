#ifndef BLINK_VGA_H_
#define BLINK_VGA_H_
#include "blink/panel.h"
#include "blink/types.h"

#define kVgaMode13   0x13     // 320x200 with 256 colors
#define kVgaBase     0xA0000  // linear address of mode 13h framebuffer
#define kVgaWidth    320
#define kVgaHeight   200
#define kVgaPixels   (kVgaWidth * kVgaHeight)

extern u8 g_vgadac[256][3];

void ResetVgaPalette(void);
int VgaIn(u16);
void VgaOut(u16, u8);
void DrawVga(struct Panel *, u8 *);

#endif /* BLINK_VGA_H_ */
