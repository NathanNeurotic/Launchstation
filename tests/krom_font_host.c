/* Host driver for src/krom_font.c: prints "index code" and "half byte" lines. */
#include <stdio.h>
#include "krom_font.h"

int main(void)
{
	unsigned int lead, trail, b;

	for (lead = 0x80; lead <= 0xFF; lead++)
		for (trail = 0x00; trail <= 0xFF; trail++) {
			int i = kromIndex((lead << 8) | trail);

			if (i >= 0)
				printf("i %04X %d\n", (lead << 8) | trail, i);
		}
	for (b = 0; b <= 0xFF; b++)
		printf("h %02X %04X\n", b, kromHalfwidth(b));
	printf("p %d\n", kromPixel((const unsigned char *)"\x80\x00\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 0, 0) * 10 +
	       kromPixel((const unsigned char *)"\x80\x00\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 14, 1));
	return 0;
}
