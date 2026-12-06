//--------------------------------------------------------------
//File name:   dash_tester.c
//Controller tester: shows the button and stick state Launchstation
//reads from each pad, and logs every press and release.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "dash_sound.h"
#include <stdio.h>
#include <string.h>

int readpad_noKBnoRepeat(void);
extern struct padButtonStatus buttons_t[];

#ifdef DS34
// Port 0 is the first PS2 pad; slot 3 is the USB pad (DS3/DS4/GIP).
static const int tester_port[2] = {0, 3};
static const char *tester_port_name[2] = {"PS2 port 1", "USB pad"};
#else
static const int tester_port[2] = {0, 1};
static const char *tester_port_name[2] = {"PS2 port 1", "PS2 port 2"};
#endif

#define TESTER_BTN_COUNT 16
/* Combinations, not single buttons: every button of the tester shows its own state, so none is free to act alone. */
#define TESTER_COMBO_VIBRATE (PAD_L1 | PAD_R1)
#define TESTER_COMBO_CLOSE   (PAD_SELECT | PAD_START)
#define TESTER_LOG_LINES 3

static const struct {
	const char *name;
	unsigned mask;
} tester_btn[TESTER_BTN_COUNT] = {
    {"Select", PAD_SELECT}, {"L3", PAD_L3}, {"R3", PAD_R3}, {"Start", PAD_START},
    {"Up", PAD_UP}, {"Right", PAD_RIGHT}, {"Down", PAD_DOWN}, {"Left", PAD_LEFT},
    {"L2", PAD_L2}, {"R2", PAD_R2}, {"L1", PAD_L1}, {"R1", PAD_R1},
    {"Triangle", PAD_TRIANGLE}, {"Circle", PAD_CIRCLE}, {"Cross", PAD_CROSS}, {"Square", PAD_SQUARE},
};

static unsigned tester_prev[2];
static int tester_seeded;
static char tester_log[TESTER_LOG_LINES][48];
extern u32 new_pad;
#ifdef DS34
/* The vibration test exists only where a GIP/DS34 USB pad can be driven. */
extern u8 gipRumbleTestLevel;
static u64 tester_rumble_until;
static int tester_rumble_on;
#endif

static void tester_push(const char *text)
{
	int i;

	for (i = 0; i < TESTER_LOG_LINES - 1; i++)
		strcpy(tester_log[i], tester_log[i + 1]);

	strncpy(tester_log[TESTER_LOG_LINES - 1], text, sizeof(tester_log[0]) - 1);
	tester_log[TESTER_LOG_LINES - 1][sizeof(tester_log[0]) - 1] = 0;
}

extern int ret[];

// A port has real data only when its pad was read this frame (ret != 0). An unplugged port stays
// zero-initialized, where the active-low btns would read as every button pressed (0xFFFF).
static int tester_connected(int c)
{
	return ret[tester_port[c]] != 0;
}

// Pressed buttons as a 16-bit mask. PS2 pads report active-low bits. An unread/unplugged port
// presses nothing, so a single connected pad cannot look like SELECT+START and close the tester.
static unsigned tester_pressed(int c)
{
	if (!tester_connected(c))
		return 0;
	return (~buttons_t[tester_port[c]].btns) & 0xFFFF;
}

static void tester_update(void)
{
	int c, i;
	char line[48];

	for (c = 0; c < 2; c++) {
		unsigned now = tester_pressed(c);
		unsigned changed = now ^ tester_prev[c];

		if (tester_seeded) {
			for (i = 0; i < TESTER_BTN_COUNT; i++) {
				if (!(changed & tester_btn[i].mask))
					continue;
				snprintf(line, sizeof(line), "%s %s %s",
#ifdef DS34
				         c == 0 ? "P1" : "USB", /* slot 3 is the USB pad in DS34 builds, not a second PS2 port */
#else
				         c == 0 ? "P1" : "P2",
#endif
				         tester_btn[i].name, (now & tester_btn[i].mask) ? "down" : "up");
				tester_push(line);
			}
		}
		tester_prev[c] = now;
	}
	tester_seeded = 1;
}

static void tester_draw_stick(float x, float y, unsigned char hx, unsigned char vy, const char *label)
{
	const float s = 70.0f;
	float px = x + (hx * s) / 255.0f;
	float py = y + (vy * s) / 255.0f;

	dashRect(x, y, s, 1, dashColorA(DASH_C_TEXT, 0.3f));
	dashRect(x, y + s, s, 1, dashColorA(DASH_C_TEXT, 0.3f));
	dashRect(x, y, 1, s, dashColorA(DASH_C_TEXT, 0.3f));
	dashRect(x + s, y, 1, s, dashColorA(DASH_C_TEXT, 0.3f));
	dashRect(px - 3, py - 3, 6, 6, DASH_C_ACCENT);
	dashTextS(x, y + s + 4, label, DASH_FS_CAPTION, DASH_C_TEXT3);
}

static void tester_draw_port(int c, float x, float y)
{
	const struct padButtonStatus *s = &buttons_t[tester_port[c]];
	unsigned now = tester_pressed(c);
	int connected = !(s->btns == 0 && s->ljoy_h == 0 && s->ljoy_v == 0 && s->rjoy_h == 0 && s->rjoy_v == 0);
	char raw[32];
	int i;

	dashTextS(x, y, tester_port_name[c], DASH_FS_LABEL, DASH_C_TEXT);
	if (!connected) {
		dashTextS(x, y + 22, "no data yet", DASH_FS_CAPTION, DASH_C_TEXT3);
		return;
	}

	for (i = 0; i < TESTER_BTN_COUNT; i++) {
		float ry = y + 22 + i * 16.0f;
		int lit = (now & tester_btn[i].mask) != 0;

		dashRect(x, ry, 10, 10, lit ? DASH_C_ACCENT : dashColorA(DASH_C_TEXT, 0.15f));
		dashTextS(x + 18, ry - 1, tester_btn[i].name, DASH_FS_CAPTION, lit ? DASH_C_TEXT : DASH_C_TEXT3);
	}

	tester_draw_stick(x + 150, y + 22, s->ljoy_h, s->ljoy_v, "left stick");
	tester_draw_stick(x + 150, y + 118, s->rjoy_h, s->rjoy_v, "right stick");

	snprintf(raw, sizeof(raw), "raw btns %04X", s->btns & 0xFFFF);
	dashTextS(x + 150, y + 210, raw, DASH_FS_CAPTION, DASH_C_TEXT3);
}

static void tester_draw_log(float x, float y)
{
	int i;

	dashTextS(x, y, "Events", DASH_FS_CAPTION, DASH_C_TEXT3);
	for (i = 0; i < TESTER_LOG_LINES; i++)
		dashTextS(x, y + 16 + i * 14.0f, tester_log[i], DASH_FS_CAPTION, DASH_C_TEXT);
}

void dashControllerTester(void)
{
	const float w = 600.0f, h = 430.0f;
	const float x = (DASH_VW - w) * 0.5f, y = (DASH_VH - h) * 0.5f;
	float open = 0.0f;
	int c;
	DashInput in;
	int close_now = 0;
#ifdef DS34
	int vib_prev = 0, vib_start = 0;
#endif

	memset(tester_log, 0, sizeof(tester_log));
	memset(tester_prev, 0, sizeof(tester_prev));
	tester_seeded = 0;
#ifdef DS34
	tester_rumble_on = 0;
	gipRumbleTestLevel = 0;
#endif

	dashInputFlush();
#ifdef DS34
	/* A combination already held when the tester opens does not start a test. The combo must be held
	 * whole on one controller: ORing the two pads would let half the combo on P1 and half on P2 fire. */
	{
		unsigned p0 = tester_pressed(0), p1 = tester_pressed(1);
		vib_prev = ((p0 & TESTER_COMBO_VIBRATE) == TESTER_COMBO_VIBRATE) ||
		           ((p1 & TESTER_COMBO_VIBRATE) == TESTER_COMBO_VIBRATE);
	}
#endif
	while (1) {
		dashInputPoll(&in);
		if (dashDashboardPending() || close_now)
			break;

		/* dashInputPoll already read every port into buttons_t/ret this frame; a second poll here
		 * waits on semPoll twice per loop in DS34 builds, halving the tester's frame rate. */
		tester_update();

		{
			/* Each combination must be held whole on one controller, never split across both pads. */
			unsigned p0 = tester_pressed(0), p1 = tester_pressed(1);
			close_now = ((p0 & TESTER_COMBO_CLOSE) == TESTER_COMBO_CLOSE) ||
			            ((p1 & TESTER_COMBO_CLOSE) == TESTER_COMBO_CLOSE);
#ifdef DS34
			{
				int vib_now = ((p0 & TESTER_COMBO_VIBRATE) == TESTER_COMBO_VIBRATE) ||
				              ((p1 & TESTER_COMBO_VIBRATE) == TESTER_COMBO_VIBRATE);
				vib_start = vib_now && !vib_prev; /* rising edge: a held combination starts the test once */
				vib_prev = vib_now;
			}
#endif
		}
		if (close_now)
			break;

#ifdef DS34
		/* L1+R1 together, only when pressed: vibrate the USB pad at full strength for 1.5 s, then stop.
		 * The standard build carries no GIP/DS34 pad, so there is nothing to vibrate and no test. */
		if (vib_start && !tester_rumble_on) {
			gipRumbleTestLevel = 255;
			tester_rumble_on = 1;
			tester_rumble_until = Timer() + 1500;
			tester_push("vibration test: on");
		}
		if (tester_rumble_on && Timer() >= tester_rumble_until) {
			gipRumbleTestLevel = 0;
			tester_rumble_on = 0;
			tester_push("vibration test: off");
		}
#endif

		open = dashApproach(open, 1.0f, 16.0f * dashAnimSpeed(), dashVisualUpdate());
		dashRenderScene();
		dashModalBackdrop(dashEaseOutCubic(open));
		dashModalPanel(x, y, w, h, 1.0f);
		dashIcon(DI_USB, x + 24, y + 18, 22, DASH_C_ACCENT);
		dashTextS(x + 56, y + 18, localizeDashboardText("Controller tester"), DASH_FS_LABEL, DASH_C_TEXT);

		for (c = 0; c < 2; c++)
			tester_draw_port(c, x + 24 + c * 290.0f, y + 52);

		tester_draw_log(x + 24, y + h - 100);
#ifdef DS34
		dashTextS(x + 24, y + h - 58, "L1+R1: vibration test (USB pad, 1.5 s)", DASH_FS_CAPTION, DASH_C_TEXT3);
#endif
		dashTextS(x + 24, y + h - 36, "Select+Start: close", DASH_FS_CAPTION, DASH_C_TEXT3);
		dashGfxPresent();
	}
#ifdef DS34
	/* Leaving during a test must not leave the motors driven. */
	gipRumbleTestLevel = 0;
	tester_rumble_on = 0;
#endif
	dashSoundPlay(DASH_SND_CANCEL);
	dashInputFlush();
}
//--------------------------------------------------------------
//End of file: dash_tester.c
//--------------------------------------------------------------
