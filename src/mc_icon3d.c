//--------------------------------------------------------------
//File name:   mc_icon3d.c
//Reads a PS2 save icon (.icn, and the HDD's list.ico): header, vertices
//(first animation shape), and the 128x128 16-bit texture, raw or run-length
//packed. The layout is the one makeicon.c writes. Every length is checked
//against the data before it is read.
//--------------------------------------------------------------
#include "mc_icon3d.h"
#include <stdlib.h>
#include <string.h>

static uint32_t rd16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }

/* 1 bit alpha, 5 bits each blue, green, red -> 0x80BBGGRR */
static uint32_t pixel(uint32_t c)
{
	uint32_t r = c & 31u, g = (c >> 5) & 31u, b = (c >> 10) & 31u;

	return 0x80000000u | ((b << 3 | b >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2);
}

void mcIcon3dFree(McIcon3d *icon)
{
	if (icon == NULL)
		return;
	free(icon->verts);
	free(icon->texture);
	memset(icon, 0, sizeof(*icon));
}

int mcIcon3dParse(const uint8_t *d, uint32_t size, McIcon3d *out)
{
	const uint32_t texels = MC_ICON_TEX * MC_ICON_TEX;
	uint32_t shapes, type, n, stride, pos, frames, i, done = 0;

	if (out == NULL)
		return -1;
	memset(out, 0, sizeof(*out));
	if (d == NULL || size < 20 || rd32(d) != 0x010000u)
		return -1;
	shapes = rd32(d + 4);
	type = rd32(d + 8);
	n = rd32(d + 16);
	if (shapes < 1 || shapes > 16 || n < 3 || n > MC_ICON_MAX_VERTS || n % 3)
		return -1;
	stride = shapes * 8 + 16; /* a position per shape, then normal, texture point, colour */
	if ((size - 20) / stride < n)
		return -1;
	out->verts = malloc(n * sizeof(*out->verts));
	out->texture = malloc(texels * sizeof(*out->texture));
	if (out->verts == NULL || out->texture == NULL)
		goto bad;
	for (i = 0, pos = 20; i < n; i++, pos += stride) {
		const uint8_t *t = d + pos + shapes * 8 + 8;
		McIconVertex *v = &out->verts[i];

		v->x = (int16_t)rd16(d + pos);
		v->y = (int16_t)rd16(d + pos + 2);
		v->z = (int16_t)rd16(d + pos + 4);
		v->u = (int16_t)rd16(t);
		v->v = (int16_t)rd16(t + 2);
		v->r = t[4];
		v->g = t[5];
		v->b = t[6];
	}
	out->nverts = n;

	/* animation: a 20-byte header, then per frame 8 bytes and 8 per key */
	if (size - pos < 20 || rd32(d + pos) != 1u)
		goto bad;
	frames = rd32(d + pos + 16);
	pos += 20;
	if (frames > 64)
		goto bad;
	for (i = 0; i < frames; i++) {
		uint32_t keys;

		if (size - pos < 8)
			goto bad;
		keys = rd32(d + pos + 4);
		pos += 8;
		if (keys > 4096 || (size - pos) / 8 < keys)
			goto bad;
		pos += keys * 8;
	}

	if (type & 8u) { /* packed: byte count, then 16-bit words */
		uint32_t bytes, end;

		if (size - pos < 4)
			goto bad;
		bytes = rd32(d + pos);
		pos += 4;
		if (bytes > size - pos)
			goto bad;
		end = pos + (bytes & ~1u);
		while (done < texels && end - pos >= 4) {
			uint32_t count = rd16(d + pos);

			pos += 2;
			if (count & 0x8000u) { /* that many words as they are */
				count = 0x10000u - count;
				if (count > texels - done || (end - pos) / 2 < count)
					goto bad;
				for (i = 0; i < count; i++, pos += 2)
					out->texture[done++] = pixel(rd16(d + pos));
			} else { /* the next word, that many times */
				uint32_t c = pixel(rd16(d + pos));

				pos += 2;
				if (count == 0 || count > texels - done)
					goto bad;
				for (i = 0; i < count; i++)
					out->texture[done++] = c;
			}
		}
		if (done != texels)
			goto bad;
	} else if (type & 4u) {
		if ((size - pos) / 2 < texels)
			goto bad;
		for (i = 0; i < texels; i++)
			out->texture[i] = pixel(rd16(d + pos + i * 2));
	} else {
#if defined(__clang__)
		/* LLVM 2026.11 R5900 bug: the lq/sq alignment check on this loop jumps to the wrong block. */
#pragma clang loop vectorize(disable)
#endif
		for (i = 0; i < texels; i++)
			out->texture[i] = 0x80FFFFFFu;
	}
	return 0;
bad:
	mcIcon3dFree(out);
	return -1;
}
