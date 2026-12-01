//--------------------------------------------------------------
//File name:   dash_icon3d.c
//Shows a PS2 save's 3D icon turning in a panel ("View 3D icon" in Card
//contents). The file is read by mc_icon3d.c; here its triangles are turned
//about the vertical axis, sorted far to near (there is no depth buffer) and
//drawn with the icon's own texture and vertex colours. No lighting and no
//animation shapes. Returns 0 without drawing when anything fails, so the
//caller can say so.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "dash_sound.h"
#include "dash_card_tool.h"
#include "mc_icon3d.h"
#include <malloc.h>
#include <math.h>

static const float *icon_depth;

static int farFirst(const void *a, const void *b)
{
	float d = icon_depth[*(const u16 *)b] - icon_depth[*(const u16 *)a];

	return d > 0.0f ? 1 : d < 0.0f ? -1 : 0;
}

int dashIcon3dView(const unsigned char *icn, unsigned size, const char *title)
{
	const float px = 150.0f, py = 60.0f, pw = 340.0f, ph = 330.0f;
	const float mx = px + pw * 0.5f, my = py + 54.0f + (ph - 96.0f) * 0.5f, half = (ph - 96.0f) * 0.5f - 8.0f;
	McIcon3d icon;
	GSTEXTURE tex;
	DashInput in;
	u32 *pixels = NULL, i, tris;
	u16 *order = NULL;
	float *depth = NULL, cx, cy, cz, extent = 1.0f, scale, open = 0.0f;
	int lo[3] = {32767, 32767, 32767}, hi[3] = {-32768, -32768, -32768};

	if (mcIcon3dParse(icn, size, &icon) != 0)
		return 0;
	tris = icon.nverts / 3;
	pixels = (u32 *)memalign(128, MC_ICON_TEX * MC_ICON_TEX * 4);
	order = (u16 *)malloc(tris * sizeof(*order));
	depth = (float *)malloc(tris * sizeof(*depth));
	if (pixels == NULL || order == NULL || depth == NULL) {
		free(pixels);
		free(order);
		free(depth);
		mcIcon3dFree(&icon);
		return 0;
	}
	memcpy(pixels, icon.texture, MC_ICON_TEX * MC_ICON_TEX * 4);
	memset(&tex, 0, sizeof(tex));
	tex.Width = MC_ICON_TEX;
	tex.Height = MC_ICON_TEX;
	tex.PSM = GS_PSM_CT32;
	tex.Mem = pixels;
	tex.Filter = GS_FILTER_LINEAR;
	tex.Delayed = 1;
	gsKit_setup_tbw(&tex);

	/* centre of the model, and the size that fits it at every angle */
	for (i = 0; i < icon.nverts; i++) {
		const McIconVertex *v = &icon.verts[i];
		int p[3] = {v->x, v->y, v->z}, k;

		for (k = 0; k < 3; k++) {
			if (p[k] < lo[k])
				lo[k] = p[k];
			if (p[k] > hi[k])
				hi[k] = p[k];
		}
	}
	cx = (lo[0] + hi[0]) * 0.5f;
	cy = (lo[1] + hi[1]) * 0.5f;
	cz = (lo[2] + hi[2]) * 0.5f;
	for (i = 0; i < icon.nverts; i++) {
		const McIconVertex *v = &icon.verts[i];
		float dx = v->x - cx, dy = fabsf(v->y - cy), dz = v->z - cz, r = sqrtf(dx * dx + dz * dz);

		if (r > extent)
			extent = r;
		if (dy > extent)
			extent = dy;
	}
	scale = half / extent;

	dashInputFlush();
	while (1) {
		float angle = (float)(Timer() % 6283u) / 1000.0f, cs = cosf(angle), sn = sinf(angle), oe;

		dashInputPoll(&in);
		if (dashDashboardPending() || (in.pressed & (DASH_IN_BACK | DASH_IN_OK | DASH_IN_MENU)))
			break;
		open = dashApproach(open, 1.0f, 16.0f * dashAnimSpeed(), dashVisualUpdate());
		oe = dashEaseOutCubic(open);

		dashRenderScene();
		dashModalBackdrop(oe);
		dashGfxPushAlpha(oe);
		dashModalPanel(px, py, pw, ph, oe);
		dashIcon(DI_MC, px + 22, py + 18, 24, DASH_C_ACCENT);
		dashTextFit(px + 56, py + 18, pw - 78, (title != NULL && title[0]) ? title : "Save icon", DASH_FS_LABEL, DASH_C_TEXT);
		dashTextFit(px + 20, py + ph - 26, pw - 40, "Back: close", DASH_FS_CAPTION, DASH_C_TEXT3);

		/* the viewer is on the -z side: larger z is further away, drawn first */
		for (i = 0; i < tris; i++) {
			const McIconVertex *v = &icon.verts[i * 3];

			order[i] = (u16)i;
			depth[i] = (v[0].z + v[1].z + v[2].z - 3.0f * cz) * cs - (v[0].x + v[1].x + v[2].x - 3.0f * cx) * sn;
		}
		icon_depth = depth;
		qsort(order, tris, sizeof(*order), farFirst);
		if (dashTexTriBegin(&tex)) {
			/* an icon may hold more faces than one frame's queue (a face
			 * takes 144 bytes of it): leave out the farthest, which the near
			 * ones cover, and stop with 64 KB left for the rest of the frame */
			int room = (dashGfxQueueLeft() - 64 * 1024) / 144;

			i = room <= 0 ? tris : (u32)room >= tris ? 0 : tris - (u32)room;
			for (; i < tris && dashGfxQueueLeft() > 64 * 1024; i++) {
				const McIconVertex *v = &icon.verts[(u32)order[i] * 3];
				float xy[6], uv[6];
				u8 rgb[9];
				int k;

				for (k = 0; k < 3; k++) {
					float dx = v[k].x - cx, dz = v[k].z - cz;

					xy[k * 2] = mx + (dx * cs + dz * sn) * scale;
					xy[k * 2 + 1] = my + (v[k].y - cy) * scale;
					uv[k * 2] = v[k].u * (MC_ICON_TEX / 4096.0f);
					uv[k * 2 + 1] = v[k].v * (MC_ICON_TEX / 4096.0f);
					rgb[k * 3] = v[k].r;
					rgb[k * 3 + 1] = v[k].g;
					rgb[k * 3 + 2] = v[k].b;
				}
				dashTexTri(&tex, xy, uv, rgb);
			}
		} else if (oe > 0.0f) { /* no room for its texture this frame; tried again on the next */
			dashTextCenter(mx, my, "The icon cannot be drawn right now.", DASH_FS_CAPTION, DASH_C_TEXT2);
		}
		dashGfxPopAlpha();
		dashGfxPresent();
	}

	dashTexRelease(&tex);
	free(pixels);
	free(order);
	free(depth);
	mcIcon3dFree(&icon);
	dashSoundPlay(DASH_SND_CANCEL);
	dashInputFlush();
	return 1;
}
