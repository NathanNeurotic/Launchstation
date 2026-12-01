#ifndef MC_ICON3D_H
#define MC_ICON3D_H

#include <stdint.h>

/* A PS2 save icon (.icn/.ico) read into memory: the first animation shape
 * only, as triangles (three vertices each), and its 128x128 texture.
 * Pure C, no PS2 calls: host-tested (tests/test_mc_icon3d.py). */
#define MC_ICON_TEX 128
#define MC_ICON_MAX_VERTS (3u * 8192u)

typedef struct {
	int16_t x, y, z;   /* 4096 = 1.0; -y is up, the viewer is on the -z side */
	int16_t u, v;      /* 4096 = the whole texture */
	uint8_t r, g, b;   /* 0x80 = unlit */
} McIconVertex;

typedef struct {
	uint32_t nverts;   /* a multiple of 3 */
	McIconVertex *verts;
	uint32_t *texture; /* MC_ICON_TEX squared, 0xAABBGGRR with alpha 0x80; white when the icon has none */
} McIcon3d;

/* 0 on success; -1 when the data is not an icon this reads (nothing is left allocated). */
int mcIcon3dParse(const uint8_t *data, uint32_t size, McIcon3d *out);
void mcIcon3dFree(McIcon3d *icon);

#endif
