/* Host driver for src/mc_icon3d.c: parses the file in argv[1] and prints
 * "ok <vertices> <texture checksum> <first vertex>" or "bad". */
#include "mc_icon3d.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
	unsigned char *buf = malloc(1 << 20);
	McIcon3d icon;
	unsigned n, i, sum = 0;

	if (!f || !buf) return 2;
	n = (unsigned)fread(buf, 1, 1 << 20, f);
	fclose(f);
	buf = realloc(buf, n ? n : 1); /* exact size: ASan sees any read past the end */
	if (mcIcon3dParse(n ? buf : NULL, n, &icon) != 0) {
		if (icon.verts || icon.texture || icon.nverts) return 3;
		puts("bad");
	} else {
		for (i = 0; i < MC_ICON_TEX * MC_ICON_TEX; i++) sum = sum * 31 + icon.texture[i];
		printf("ok %u %08x %d %d %d %d %d %d\n", icon.nverts, sum, icon.verts[0].x, icon.verts[0].y, icon.verts[0].z,
		       icon.verts[0].u, icon.verts[0].v, icon.verts[0].r);
		mcIcon3dFree(&icon);
	}
	free(buf);
	return 0;
}
