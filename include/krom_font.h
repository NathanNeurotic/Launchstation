#ifndef KROM_FONT_H
#define KROM_FONT_H

/* The Japanese font in the PS2 BIOS (rom0:KROM): 15x15 pixels, one bit per
 * pixel, 30 bytes a glyph (one big-endian 16-bit row per line, the top bit is
 * the leftmost pixel), in JIS X 0208 order for the symbols, kana and the
 * 2,965 level 1 kanji (rows 1-8 and 16-47 of the JIS table, unassigned cells
 * skipped). Anything else has no glyph.
 *
 * Idea (draw save titles from the BIOS font, so no font file is needed) after
 * bucanero's Apollo Save Tool for PS2 (apollo-ps2 v1.5.0, source/sjis.c); the
 * Shift-JIS mapping here is new code. */

#define KROM_PATH "rom0:KROM"
#define KROM_GLYPHS 3489 /* 524 non-kanji + 2965 level 1 kanji */
#define KROM_GLYPH_BYTES 30
#define KROM_DIM 15

/* Glyph number of a two-byte Shift-JIS code, or -1 when the BIOS font has none. */
int kromIndex(unsigned int sjis);

/* The full-width Shift-JIS code of a half-width katakana byte (0xA1-0xDF), or 0. */
unsigned int kromHalfwidth(unsigned int byte);

/* Pixel (x, y) of one 30-byte glyph: 0 or 1. */
static inline int kromPixel(const unsigned char *glyph, int x, int y)
{
	return (((glyph[y * 2] << 8) | glyph[y * 2 + 1]) >> (15 - x)) & 1;
}

#endif
