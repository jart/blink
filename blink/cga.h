#ifndef BLINK_CGA_H_
#define BLINK_CGA_H_
#include "panel.h"
#include "types.h"

void DrawCga(struct Panel *, u8 *);
size_t FormatCga(u8, char[11]);

#endif /* BLINK_CGA_H_ */
