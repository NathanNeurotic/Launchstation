//--------------------------------------------------------------
//File name:   dash_main.c
//Dashboard shell: main loop, section switching, boot-time launch-key
//compatibility and action dispatch.
//
//Every launch or tool goes through ExecuteMainAction(), the same proven
//path the classic launch-key menu and the FileBrowser use (argument
//sidecars, device loading, KELF/HDD/PSX handling, cleanup before exec).
//--------------------------------------------------------------
#include "dash_internal.h"
#include "dash_sound.h"
#include "filer_shared.h"
#include "init.h"
#include "riptopl_iso.h"
#ifdef SMB
#include "smb_shares.h"
#endif
#include <strings.h>

extern void (*mainActionLaunchHook)(const char *path);

static MainExecuteContext exec_ctx;
static int dash_active;
static int dash_inited;
static int section = DASH_SEC_HOME;
static int prev_section = DASH_SEC_HOME;
static float section_anim = 1.0f;
static int section_dir = 1;
/* R3 on HOME hides dashboard chrome until R3 is pressed again.
 * This is presentation-only: background updates and all device state stay live. */
static int background_only;
static float anim_time;
static float fade_in;
static int autoprobe_pending;
static int boot_init_pending; /* console identity and audio wait for the fade-in */
static u64 last_frame_ms;
static float frame_dt;

/* boot-time launch key emulation */
static int boot_phase;         /* 0 none, 1 init delay, 2 auto-launch countdown */
static u64 boot_phase_end;
static char boot_auto_title[DASH_TITLE_MAX];

/* Index 3 is the old DEVICES section and index 6 DASH_START_LAUNCH_KEYS: start
 * values that open Files and Settings, never a section of their own. */
static const DashScreen *const screens[DASH_SEC_COUNT] = {
    &dashHomeScreen, &dashAppsScreen, &dashFilesScreen, &dashFilesScreen, &dashToolsScreen, &dashSettingsScreen,
    &dashSettingsScreen, &dashGamesScreen};

static const char *const section_names[DASH_SEC_COUNT] = {"HOME", "APPS", "FILES", "DEVICES", "TOOLS", "SETTINGS", "SETTINGS", "GAMES"};
static const int section_icons[DASH_SEC_COUNT] = {DI_HOME, DI_APPS, DI_FOLDER, DI_DEVICES, DI_TOOLS, DI_SETTINGS, DI_SETTINGS, DI_DISC};
static const int visible_sections[] = {DASH_SEC_HOME, DASH_SEC_GAMES, DASH_SEC_FILES, DASH_SEC_TOOLS, DASH_SEC_SETTINGS};
#define DASH_VISIBLE_SEC_COUNT ((int)(sizeof(visible_sections) / sizeof(visible_sections[0])))

const char *dashSectionName(int s)
{
	return (s >= 0 && s < DASH_SEC_COUNT) ? section_names[s] : "";
}

const char *dashSectionLabel(int s)
{
	static const char *const labels[DASH_SEC_COUNT] = {"Home", "Applications", "Files", "Devices", "Tools", "Settings", "Settings", "Games"};
	return (s >= 0 && s < DASH_SEC_COUNT) ? labels[s] : "";
}

int dashSectionIcon(int s)
{
	return (s >= 0 && s < DASH_SEC_COUNT) ? section_icons[s] : DI_HOME;
}

int dashCurrentSection(void)
{
	return section;
}

static int sectionTabEnabled(int s)
{
	int mask = dashCfg.disabled_tabs & DASH_TAB_MASK;
	if (mask == DASH_TAB_MASK)
		mask = 0;
	return !(mask & (1 << s));
}

int dashVisibleSectionCount(void)
{
	int i, n = 0;
	for (i = 0; i < DASH_VISIBLE_SEC_COUNT; i++)
		if (sectionTabEnabled(visible_sections[i]))
			n++;
	return n > 0 ? n : DASH_VISIBLE_SEC_COUNT;
}

int dashVisibleSectionAt(int index)
{
	int i, n = 0, last = visible_sections[0];
	if (index < 0) index = 0;
	for (i = 0; i < DASH_VISIBLE_SEC_COUNT; i++) {
		if (sectionTabEnabled(visible_sections[i])) {
			last = visible_sections[i];
			if (n == index)
				return last;
			n++;
		}
	}
	return (n > 0) ? last : visible_sections[index < DASH_VISIBLE_SEC_COUNT ? index : DASH_VISIBLE_SEC_COUNT - 1];
}

int dashVisibleSectionIndex(int s)
{
	int i, n = 0;
	if (s == DASH_SEC_DEVICES) s = DASH_SEC_FILES;
	if (s == DASH_SEC_APPS) s = DASH_SEC_HOME;
	for (i = 0; i < DASH_VISIBLE_SEC_COUNT; i++) {
		if (!sectionTabEnabled(visible_sections[i]))
			continue;
		if (visible_sections[i] == s)
			return n;
		n++;
	}
	return 0;
}

/* Where Circle goes when leaving a tab: the first tab still enabled, which is
 * HOME unless the Home tab toggle is off (issue #343). */
int dashBackSection(void)
{
	return dashVisibleSectionAt(0);
}

const char *dashVisibleSectionName(int index)
{
	return dashSectionName(dashVisibleSectionAt(index));
}

int dashAdjacentSection(int s, int direction)
{
	/* All four tabs now have real section state, including the File Browser. */
	int count = dashVisibleSectionCount();
	int i = dashVisibleSectionIndex(s) + direction;
	if (i < 0) i = count - 1;
	if (i >= count) i = 0;
	return dashVisibleSectionAt(i);
}

float dashTime(void)
{
	return anim_time;
}

float dashFrameDelta(void)
{
	return frame_dt;
}

u64 dashFrameTimeMs(void)
{
	return last_frame_ms;
}

/* Main, modal and tool loops share the same clock. Nested dialogs consume
 * elapsed time here, so returning to their caller never counts it twice.
 * Keep this visual-only: no section input/update, device polling or IO. */
float dashVisualUpdate(void)
{
	u64 now = Timer();
	float dt = now >= last_frame_ms ? (now - last_frame_ms) / 1000.0f : 0.0f;

	last_frame_ms = now;
	if (dt > 0.1f)
		dt = 0.1f; /* do not jump after a blocking legacy operation */
	frame_dt = dt;
	anim_time += dt;
	dashBgUpdate(dt);
	dashUiUpdate(dt);
	section_anim = dashApproach(section_anim, 1.0f, 9.0f * dashAnimSpeed(), dt);
	fade_in = dashApproach(fade_in, 1.0f, 5.0f * dashAnimSpeed(), dt);
	return dt;
}

float dashAnimSpeed(void)
{
	/* Existing callers multiply their approach speed by this value.
	 * 0% is instant, 100% is normal, and 200% doubles transition duration. */
	if (dashCfg.anim <= 0)
		return 1000.0f;
	return 100.0f / (float)dashCfg.anim;
}

float dashSectionAnim(void)
{
	return section_anim;
}

const MainExecuteContext *dashExecContext(void)
{
	return &exec_ctx;
}

int DashIsActive(void)
{
	return dash_active;
}

const char *DashMiscCommandName(void)
{
	return "Dashboard";
}

int DashIsEnabled(void)
{
	dashStoreInit();
	return dashCfg.enabled;
}

void dashSwitchSection(int s)
{
	if (s == DASH_SEC_APPS)
		s = DASH_SEC_HOME; /* legacy callers use Home's library */
	if (s == DASH_SEC_DEVICES)
		s = DASH_SEC_FILES;
	if (s == DASH_START_LAUNCH_KEYS)
		s = DASH_SEC_SETTINGS;
	if (s < 0 || s >= DASH_SEC_COUNT)
		s = DASH_SEC_HOME;
	if (s == section)
		return;
	if (!dashConfirmLeave())
		return;
	/* Discarding Settings can switch a tab off again after the caller chose it. */
	if (s != DASH_SEC_SETTINGS && !sectionTabEnabled(s)) {
		s = dashBackSection();
		if (s == section) {
			if (section == DASH_SEC_SETTINGS && screens[section]->enter)
				screens[section]->enter(); /* Discard ended its session; other tabs stay as they are */
			return;
		}
	}
	/* Trigger feedback before the potentially slow File Browser tab close.
	 * Confirmation/cancel dialogs still resolve before a transition sound. */
	dashSoundPlay(DASH_SND_TRANSITION);
	/* Leave the tab's browser session before another section takes focus. */
	if (section == DASH_SEC_FILES)
		dashFileBrowserTabClose();
	section_dir = (dashVisibleSectionIndex(s) > dashVisibleSectionIndex(section)) ? 1 : -1;
	prev_section = section;
	section = s;
	section_anim = 0.0f;
	dashUiFocusPoke();
	if (screens[section]->enter)
		screens[section]->enter();
}

int dashConfirmLeave(void)
{
	if (screens[section]->leave == NULL)
		return 1;
	return screens[section]->leave();
}

//--------------------------------------------------------------
// Legacy message hook: driver loads and other drawMsg() calls made while
// the dashboard owns the screen are shown in the loading overlay.
//--------------------------------------------------------------
static void dashMsgHook(const char *msg)
{
	if (dash_active && !isStartupDriverStatusQuiet())
		dashLoadingStatus(msg, 0, 0);
}

static void dashLaunchHook(const char *path)
{
	/* Called for every ELF launched through ExecuteMainAction while the
	 * dashboard is active (library, FileBrowser, launch keys). */
	if (path != NULL && strchr(path, ':') != NULL && strlen(path) < DASH_PATH_MAX && dashCfg.recent_count > 0)
		dashStorePushRecent(path);
}

extern u32 paddata;

/* Holding the confirm button while an application launches does the opposite of
 * "Reset IOP before launch" for that one launch (Settings > Startup). A plain tap
 * is released long before the launcher decides, so ordinary launches are unchanged. */
int DashChooseElfIopMode(int configured)
{
	DashInput input;
	u32 confirm = swapKeys ? PAD_CROSS : PAD_CIRCLE;
	u64 started, elapsed;
	int mode = !!configured;

	/* Keyboard/automatic launches have no physical held Confirm. Read before
	 * storage preparation so an ordinary tap need only wait for its release. */
	if (!dash_active || dashWorkerOnThread() || !(paddata & confirm))
		return mode;
	started = Timer();
	for (;;) {
		dashWorkerParkPoint();
		/* A fresh physical sample is required, even if a worker/IOP operation
		 * delayed us past the threshold. Never infer a hold from stale PAD data. */
		if (!dashWorkerIoBusy() && !dashIopParked()) {
			int sampled = dashInputPollPhysical(&input);
			if (sampled && !dashIopParked()) {
				if (!(paddata & confirm))
					break;
				elapsed = Timer() - started;
				if (elapsed >= 1000) {
					mode = !mode;
					break;
				}
			}
		}
		/* A broken/busy input stack must not trap launch preparation forever.
		 * Keep the saved policy when no usable sample arrives within five seconds. */
		if (Timer() - started >= 5000)
			break;
		/* Keep the current dashboard visible while sampling the hold. */
		dashVisualUpdate();
		dashRenderScene();
		dashGfxPresent();
	}
	return mode;
}

/* Once exec cleanup commits, mark the dashboard inactive before freeing
 * setting/fonts so drawMsgHook and DashIsActive-gated overlays stop drawing. */
void DashStopUiForExec(void)
{
	dash_active = 0;
	boot_init_pending = 0;
}

/* Everything the background worker is doing (saves, scans, driver starts)
 * finishes before classic code gets the screen: it is not thread-safe and
 * may reboot the IOP. Returns 0 when the user backed out of the wait. */
static int settleBackgroundWork(const char *title)
{
	dashThemeSavePending(1 << 30); /* never lose theme edits */
	return dashStoreFlushWait(title);
}

int DashPrepareKeepIopHandoff(const char *title)
{
	if (!dash_active)
		return 1;

	/*
	 * RiptOPL's Ember launch drains every background IO user before its
	 * keep-IOP ExecPS2. Do the same here: a worker left inside fileXio RPC
	 * would be destroyed with this EE process while Ember inherits the same
	 * IOP-side RPC/device state. Also end audsrv cleanly rather than leaving
	 * our dashboard audio client/server state behind for Ember to inherit.
	 */
	if (!settleBackgroundWork(title != NULL ? title : "Preparing application"))
		return 0;
	filerRootMcPollIdle();
	dashSoundShutdown();
	return 1;
}

/* After a command that may have rebooted the IOP (network, reboot IOP, a
 * launch that failed): sound and the auto-started devices come back. */
static void afterMiscCommand(void)
{
	drawMsgOverride = dashMsgHook;
	dashClassicUiInstall(1);
	dashInputFlush();
	last_frame_ms = Timer();
	dashSoundMaintain(); /* recover only when the IOP actually changed */
	dashSoundApplyVolume();
	dashBgmStart();
	/* Restart auto-start devices (an IOP reset may have dropped them) from
	 * the main loop. */
	autoprobe_pending = 1;
	dashDevicesResetBaseline(); /* whatever is attached now stays silent */
}

static void showActionMessage(void)
{
	const char *msg = exec_ctx.main_msg;

	if (msg != NULL && msg[0]) {
		dashToast(DASH_TOAST_INFO, msg);
		exec_ctx.main_msg[0] = '\0';
	}
}

/* The MISC commands without a screen of their own (start disc, OSDSYS, PS2
 * browser, network, power off, reboot IOP...) run behind the loading
 * overlay; the ones that leave wLaunchELF hand the screen to the loader. */
static void runMiscCommand(const char *misc_path)
{
	char path[MAX_PATH];
	MainExecuteContext launch_ctx = exec_ctx;
	const char *title = "Working";
	int leaves = 0;
	int network_command = 0;

	if (!stricmp(misc_path, setting->Misc_PS2Disc))
		title = "Starting the disc", leaves = 1;
	else if (!stricmp(misc_path, setting->Misc_OSDSYS))
		title = "Starting OSDSYS", leaves = 1;
	else if (!stricmp(misc_path, setting->Misc_PS2Browser))
		title = "Opening the PS2 browser", leaves = 1;
	else if (!stricmp(misc_path, setting->Misc_PS2PowerOff))
		title = "Powering off", leaves = 1;
	else if (!stricmp(misc_path, setting->Misc_PS2Net))
		title = "Starting FTP / remote access", network_command = 1;
	else if (!stricmp(misc_path, setting->Misc_Reboot_IOP))
		title = "Rebooting the IOP";
	else if (!stricmp(misc_path, setting->Misc_Configure) || !stricmp(misc_path, setting->Misc_Exploit_Installer))
		return; /* handled natively by dashRunMisc() */

	/* Resolve only ELF/disc launch policies while dashboard graphics are
	 * still active. OSDSYS, power-off and other commands need no hold wait. */
	if (!setting->Misc[0] || strncasecmp(misc_path, setting->Misc, strlen(setting->Misc)) ||
	    !stricmp(misc_path, setting->Misc_PS2Disc)) {
		int mode = DashChooseElfIopMode(setting->reboot_iop_elf_load);
		launch_ctx.elf_iop_mode = mode ? MAIN_ELF_IOP_REBOOT : MAIN_ELF_IOP_KEEP;
	}
	dashStrCopy(path, misc_path, sizeof(path));
	/* saves, scans and driver work finish first: the command may reboot
	 * the IOP or leave wLaunchELF */
	if (!settleBackgroundWork(title))
		return;
	filerRootMcPollIdle();
	dashLoadingBegin(title);
	exec_ctx.main_msg[0] = '\0';
#ifdef ETH
#ifdef EXFAT
	/* MrRexD's PC command protocol uses ata0:/PS2-COMANDO.TXT. Keep the
	 * device demand-driven: only bring ATA up when the user explicitly starts
	 * FTP / remote access, and do it before the network so a storage-stack
	 * reset cannot immediately tear FTP back down. FTP itself still starts
	 * even when no internal exFAT HDD is present. */
	if (network_command) {
		dashLoadingStatus("Preparing HDD command inbox", 0, 0);
		ensurePathDeviceStackReady("ata0:/");
	}
#endif
#endif
	if (leaves) {
		/*
		 * Any successful handoff destroys this EE process. Stop audsrv/BGM
		 * before entering the legacy launcher. Mute returnable launches here;
		 * final cleanup quits audsrv once the handoff is committed. Poweroff
		 * has no launch cleanup, so it performs the full teardown here.
		 */
		if (!stricmp(misc_path, setting->Misc_PS2PowerOff))
			dashSoundShutdown();
		else
			dashSoundSuspend();
		dashGfxRestoreLegacyState();
	}
	ExecuteMainAction(path, &launch_ctx);
	/* back here: the command finished, or leaving failed */
	if (leaves)
		dashGfxCheckScreenChange();
	afterMiscCommand();
	dashLoadingEnd();
	showActionMessage();
}

void dashRunMisc(const char *misc_path)
{
	if (misc_path == NULL || misc_path[0] == '\0')
		return;
	/* screens and tools that have a native dashboard version */
	if (!stricmp(misc_path, setting->Misc_Configure)) {
		/* every classic configuration option lives in SETTINGS now */
		dashSwitchSection(DASH_SEC_SETTINGS);
		return;
	}
	if (!stricmp(misc_path, setting->Misc_HddManager)) {
		/* PSX too: it manages hdd0: (no formatting) */
		dashHddManager();
		return;
	}
	if (!stricmp(misc_path, setting->Misc_FileBrowser)) {
		dashOpenBrowser("");
		return;
	}
	if (!stricmp(misc_path, setting->Misc_TextEditor)) {
		dashOpenTextEditor(NULL);
		return;
	}
	if (!stricmp(misc_path, setting->Misc_Exploit_Installer)) {
		dashExploitInstaller();
		return;
	}
	if (!stricmp(misc_path, setting->Misc_About_uLE)) {
		dashShowAbout();
		return;
	}
	if (!stricmp(misc_path, setting->Misc_Show_Build_Info)) {
		dashShowBuildInfo();
		return;
	}
	if (!stricmp(misc_path, setting->Misc_Debug_Info)) {
		dashShowSystemInfo();
		return;
	}
	if (!stricmp(misc_path, setting->Misc_ShowFont)) {
		dashShowFontViewer();
		return;
	}
	runMiscCommand(misc_path);
}

void dashOpenBrowser(const char *start_dir)
{
	dashSwitchSection(DASH_SEC_FILES);
	if (section == DASH_SEC_FILES)
		dashFileBrowserTabOpen(start_dir != NULL ? start_dir : "");
}

/* All user-facing File Browser shortcuts enter the same Files tab. */
void dashNavigateFilesTab(const char *start_dir)
{
	dashSwitchSection(DASH_SEC_FILES);
	if (section == DASH_SEC_FILES && start_dir != NULL && start_dir[0])
		dashFileBrowserTabOpen(start_dir);
}


int dashOpenTextEditor(const char *file)
{
	if (dashTextEditor(file) == TEXTEDITOR_RESULT_LAUNCH_ARGS) {
		/* like the classic File Browser: the arguments wait for an ELF */
		char elf[MAX_PATH], dir[MAX_PATH];
		const char *slash;
		DashApp tmp;

		dir[0] = '\0';
		if (file != NULL) {
			dashStrCopy(dir, file, sizeof(dir));
			slash = strrchr(dir, '/');
			if (slash != NULL)
				dir[slash - dir + 1] = '\0';
			else
				dir[0] = '\0';
		}
		elf[0] = '\0';
		if (dashPickPath("Start which application with these arguments?", dir, DASH_PICK_FILE, "ELF", elf, sizeof(elf))) {
			dashLaunchApp(dashLibResolve(elf, &tmp), DASH_LAUNCH_PENDING_ARGS);
		}
		LaunchArgsClear();
	}
	return 1;
}

//--------------------------------------------------------------
// Launching
//--------------------------------------------------------------
static int argSidecarExists(const char *elf)
{
	char arg[MAX_PATH], fixed[MAX_PATH];
	const char *slash = strrchr(elf, '/');
	const char *dot = strrchr(slash ? slash : elf, '.');
	int base = dot ? (int)(dot - elf) : (int)strlen(elf);
	int fd;

	if (base + 5 >= (int)sizeof(arg))
		return 0;
	snprintf(arg, sizeof(arg), "%.*s.arg", base, elf);
	if (genFixPath(arg, fixed) < 0)
		return 0;
	fd = genOpen(fixed, FIO_O_RDONLY);
	if (fd < 0)
		return 0;
	genClose(fd);
	return 1;
}

static void friendlyLaunchError(const DashApp *app, const char *tech)
{
	char dev[48], body[200];
	/* Neutrino options cancellation deliberately returns an empty message.
	 * Keep the generic fallback warning for other failed launch routes. */
	if (IsNeutrinoIsoPath(app->path) && (tech == NULL || tech[0] == '\0'))
		return;
	int not_found = (tech != NULL && strstr(tech, LNG(is_Not_Found)) != NULL);
	int not_elf = (tech != NULL && strstr(tech, LNG(This_file_isnt_an_ELF)) != NULL);

	dashLibDeviceLabel(app->path, dev, sizeof(dev));
	if (not_elf)
		snprintf(body, sizeof(body), "\"%s\" is not a valid PlayStation 2 executable, or it is damaged.", app->title);
	else if (not_found || tech == NULL || tech[0] == '\0')
		snprintf(body, sizeof(body), "\"%s\" could not be found. Make sure the %s is connected and the file has not been moved.", app->title, dev);
	else
		snprintf(body, sizeof(body), "\"%s\" could not be started.", app->title);
	dashModalMessage(DI_WARNING, not_elf ? "Not an application" : "Application unavailable", body,
	                 (tech && tech[0]) ? tech : app->path);
	/* Only a device that is there shows the file is gone: a missing card or
	 * drive, or a stack that is not running, says nothing about the shortcut.
	 * A server that does not answer reads as a missing file too, so Cancel is
	 * preselected. */
	if (not_found && dashDevicePathReady(app->path) &&
	    (dashStoreIsFavorite(app->path) || dashStoreIsPinned(app->path) || (app->flags & DASH_APP_TRANSIENT))) {
		if (dashModalConfirm("Remove shortcut?", "Remove this application from Home, Favorites and Recent?", localizeDashboardText("Remove"), 1))
			dashStoreRemoveEverywhere(app->path);
	}
}

/* A disc in the drive: RiptOPL (the pad-emulating loader) is started with the "disc" argument and boots
 * it through its own core, which keeps PADEMU alive across the game's IOP resets. The app, from the
 * menu, only sees Start. */
/* A RiptOPL launch runs RIPTOPL.ELF through dashLaunchApp; Recent must still list the game it started,
 * because replaying RIPTOPL.ELF alone cannot boot the game. Set just before the call, used once. */
static char recent_as[MAX_PATH];
static int recent_as_set;

void dashLaunchDisc(const char *title, const char *game_id)
{
	char elf[MAX_PATH], msg[MAX_PATH], arg_line[64];
	DashApp tmp, launch;
	DashApp *resolved;

	msg[0] = '\0';
	LaunchArgsClear();
	if (!settleBackgroundWork("Finishing up"))
		return;
	arg_line[0] = '\0';
	if (!riptoplDiscArgLine(game_id, arg_line, sizeof(arg_line)))
		snprintf(arg_line, sizeof(arg_line), "disc");
	if (!RiptoplPrepareDiscLaunch(elf, sizeof(elf), arg_line, msg, sizeof(msg))) {
		LaunchArgsClear();
		dashModalMessage(DI_WARNING, "RiptOPL", "The disc could not be started with RiptOPL.", msg[0] ? msg : NULL);
		return;
	}
	resolved = dashLibResolve(elf, &tmp);
	if (resolved == NULL) {
		LaunchArgsClear();
		dashModalMessage(DI_WARNING, "RiptOPL", "RIPTOPL.ELF could not be opened.", elf);
		return;
	}
	memcpy(&launch, resolved, sizeof(launch));
	if (title != NULL && title[0] != '\0')
		dashStrCopy(launch.title, title, sizeof(launch.title));
	recent_as_set = 1;
	snprintf(recent_as, sizeof(recent_as), "%s", "cdrom0:/DISC");
	dashLaunchApp(&launch, DASH_LAUNCH_PENDING_ARGS);
}

void dashLaunchApp(DashApp *app, int with_args_prompt)
{
	char recent_game[MAX_PATH];
	int use_recent_game;

	use_recent_game = recent_as_set;
	if (use_recent_game)
		snprintf(recent_game, sizeof(recent_game), "%s", recent_as);
	recent_as_set = 0;
	char path[MAX_PATH];
	char title[DASH_TITLE_MAX + 16];
	DashApp copy;
	MainExecuteContext launch_ctx = exec_ctx;

	if (app == NULL)
		return;
	memcpy(&copy, app, sizeof(copy));
	dashStrCopy(path, copy.path, sizeof(path));
	/* A GAMES entry for a disc: starting it is the next step (RiptOPL). With RiptOPL off there is no
	 * loader for it, so refuse it outright rather than fall through to ExecuteMainAction("cdrom0:/DISC"). */
	if (!strcmp(path, "cdrom0:/DISC")) {
		if (setting != NULL && setting->disable_riptopl)
			dashModalMessage(DI_WARNING, copy.title[0] ? copy.title : "Disc",
			                 "Starting a disc needs RiptOPL, which is turned off in Launching settings.", NULL);
		else
			dashLaunchDisc(copy.title, copy.category);
		return;
	}
	/* A game whose RiptOPL settings choose RiptOPL starts there; everything else stays on Neutrino.
	 * riptoplGameUsesRiptopl opens the ISO and reads its CFG, so drain background scan/artwork I/O
	 * first (the same "Finishing up" settle the normal launch does below, pulled ahead of the CFG
	 * read): reading on the UI thread while an MMCE/USB worker is mid-operation can collide. The
	 * settle is not repeated below once it has run here. */
	int settled = 0;
	if (with_args_prompt == 0 && IsNeutrinoIsoPath(path)) {
		if (!settleBackgroundWork("Finishing up"))
			return; /* the user backed out while background work finished */
		settled = 1;
		ensurePathDeviceStackReady(path); /* a Recent/Home entry's device may not be loaded yet */
		if (riptoplGameUsesRiptopl(path)) {
			dashLaunchIsoWithRiptopl(path, copy.title);
			return;
		}
	}
	if (with_args_prompt != DASH_LAUNCH_PENDING_ARGS)
		LaunchArgsClear();

	if (with_args_prompt == 1) {
		char argp[MAX_PATH];
		const char *slash = strrchr(path, '/');
		const char *dot = strrchr(slash ? slash : path, '.');
		int base = dot ? (int)(dot - path) : (int)strlen(path);
		int r;

		snprintf(argp, sizeof(argp), "%.*s.arg", base, path);
		dashModalMessage(DI_EDIT, "Launch with arguments",
		                 "Write one argument per line, then choose \"Launch with these arguments\" "
		                 "in the Text Editor menu (START). Save keeps them next to the application.",
		                 argp);
		/* the sidecar is opened, or started as a new document with its name */
		r = dashTextEditorEx(argp, 1);
		if (r != TEXTEDITOR_RESULT_LAUNCH_ARGS) {
			LaunchArgsClear();
			return;
		}
	}
	/* Disc-image loaders own their IOP policy. Ordinary ELF/KELF/XLF paths,
	 * including ELFs with a nonstandard filename, use this one-launch choice. */
	if (!IsPopstarterVcdPath(path) && !IsNeutrinoIsoPath(path) &&
	    !genCmpFileExt(path, "CUE") && !IsEmberGamePath(path)) {
		int mode = DashChooseElfIopMode(setting->reboot_iop_elf_load);
		launch_ctx.elf_iop_mode = mode ? MAIN_ELF_IOP_REBOOT : MAIN_ELF_IOP_KEEP;
	}
	if (with_args_prompt == 1 || with_args_prompt == DASH_LAUNCH_PENDING_ARGS) {
		/* arguments already loaded by the editor or its "Use" action */
	} else if (!settled && !settleBackgroundWork("Finishing up")) {
		return; /* the user backed out while saves/driver work finished */
	} else if ((copy.flags & DASH_APP_HAS_ARGS) && !argSidecarExists(path)) {
		char args[1024];
		int n = dashLibLoadArgs(&copy, args, sizeof(args));
		if (n > 0 && LaunchArgsLoadFromBuffer(copy.path, args, strlen(args), exec_ctx.main_msg, MAX_PATH) < 0) {
			dashModalMessage(DI_WARNING, "Invalid arguments", "The arguments in this application's metadata could not be used.", exec_ctx.main_msg);
			LaunchArgsClear();
			return;
		}
	}

	snprintf(title, sizeof(title), "Starting %s", copy.title);
	if (dashArtTakeDirty())
		dashLibSaveCache();
	if (dashCfg.recent_count > 0)
		dashStorePushRecent(use_recent_game ? recent_game : copy.path);
	/* the recent list, cache and anything the worker picked up meanwhile
	 * (e.g. drivers restarted after the Text Editor) are written first */
	if (!settleBackgroundWork(title)) {
		LaunchArgsClear();
		return;
	}
	filerRootMcPollIdle();
	dashBgFlash(0.8f);
	dashLoadingBegin(title);
	dashLoadingStatus(copy.path, 0, 0);
	exec_ctx.main_msg[0] = '\0';
	mainActionLaunchHook = NULL; /* already recorded */
	/* Mute ordinary launches until target validation; final cleanup stops
	 * audsrv, and a failed launch restores it below. Neutrino opens interactive
	 * options first: keep audio there until its keep-IOP cleanup after Run game. */
	if (!IsNeutrinoIsoPath(path))
		dashSoundSuspend();
	dashGfxRestoreLegacyState();
	dashClassicUiInstall(0); /* launch-time prompts stay classic */
	ExecuteMainAction(path, &launch_ctx);
	/* Only reached when the launch failed. */
	mainActionLaunchHook = dashLaunchHook;
	LaunchArgsClear();
	dashGfxCheckScreenChange();
	drawMsgOverride = dashMsgHook;
	dashClassicUiInstall(1);
	dashSoundMaintain();
	dashSoundApplyVolume();
	dashBgmStart();
	dashLoadingEnd();
	friendlyLaunchError(&copy, exec_ctx.main_msg);
	exec_ctx.main_msg[0] = '\0';
}

/* Start a PS2 ISO through RiptOPL instead of Neutrino: a separate choice, not a replacement.
 * RiptOPL boots the game from four launch arguments (see riptopl_iso.c), so this loads them and starts
 * RIPTOPL.ELF the same way "Start with arguments" starts any application. */
void dashLaunchIsoWithRiptopl(const char *iso_path, const char *title)
{
	char elf[MAX_PATH], msg[MAX_PATH];
	DashApp tmp, launch;
	DashApp *resolved;

	if (iso_path == NULL)
		return;
	msg[0] = '\0';
	LaunchArgsClear();
	if (!settleBackgroundWork("Finishing up"))
		return; /* the user backed out while saves/driver work finished */
	if (!RiptoplPrepareIsoLaunch(iso_path, elf, sizeof(elf), msg, sizeof(msg))) {
		LaunchArgsClear();
		dashModalMessage(DI_WARNING, "RiptOPL", "This game could not be started with RiptOPL.", msg[0] ? msg : NULL);
		return;
	}
	resolved = dashLibResolve(elf, &tmp);
	if (resolved == NULL) {
		LaunchArgsClear();
		dashModalMessage(DI_WARNING, "RiptOPL", "RIPTOPL.ELF could not be opened.", elf);
		return;
	}
	/* Work on a copy: the library entry for RIPTOPL.ELF must keep its own title. */
	memcpy(&launch, resolved, sizeof(launch));
	if (title != NULL && title[0] != '\0')
		dashStrCopy(launch.title, title, sizeof(launch.title));
	recent_as_set = 1;
	snprintf(recent_as, sizeof(recent_as), "%s", iso_path);
	dashLaunchApp(&launch, DASH_LAUNCH_PENDING_ARGS);
}

//--------------------------------------------------------------
// Library refresh
//--------------------------------------------------------------
/* The scan runs in the background (activity indicator); the library is
 * swapped in by applyScanResult() from the main loop. */
static int scan_count_before = -1;

void dashRescanLibrary(int interactive)
{
	if (dashLibScanRunning() && !interactive)
		return;
	if (interactive && !dashLibScanRunning())
		scan_count_before = dashAppCount;
	if (interactive) {
		/* a full refresh looks everywhere: start the drivers it needs here,
		 * the background scan only reads devices that are running */
		int i;
		unsigned int tried_hdd_units = 0;
		unsigned int tried_hdd_generation = getIopResetGeneration();
#ifdef EXFAT
		unsigned int tried_ata_units = 0;
		unsigned int tried_ata_generation = getIopResetGeneration();
#endif
		for (i = 0; i < dashCfg.nscan; i++) {
			const char *path = dashCfg.scan[i];
			/* Only probe each HDD unit once per refresh/IOP generation. */
			if (tried_hdd_generation != getIopResetGeneration()) {
				tried_hdd_units = 0;
				tried_hdd_generation = getIopResetGeneration();
			}
			if (!strncmp(path, "hdd", 3) &&
			    (path[3] == '0' || path[3] == '1') && path[4] == ':') {
				unsigned int bit = 1u << (path[3] == '1');
				if (tried_hdd_units & bit)
					continue;
				tried_hdd_units |= bit;
			}
#ifdef EXFAT
			/* A driver reset invalidates earlier startup attempts. */
			if (tried_ata_generation != getIopResetGeneration()) {
				tried_ata_units = 0;
				tried_ata_generation = getIopResetGeneration();
			}
			/* ata:/ aliases ata0:/; both share a retry bit. */
			if (!strncmp(path, "ata", 3) &&
			    (path[3] == ':' || ((path[3] == '0' || path[3] == '1') && path[4] == ':'))) {
				unsigned int bit = 1u << (path[3] == '1');
				if (tried_ata_units & bit)
					continue;
				tried_ata_units |= bit;
			}
#endif
			if (dashDevicesStartForPath(path) < 0) {
				scan_count_before = -1;
				return; /* Back cancelled device startup. */
			}
		}
	}
	if (dashLibScanStart(interactive) < 0)
		dashToast(DASH_TOAST_ERROR, "Application scan failed (out of memory)");
	else if (interactive)
		dashToast(DASH_TOAST_INFO, "Looking for applications...");
}

static void applyScanResult(void)
{
	int interactive = 0, n;
	char msg[64];

	n = dashLibApplyScan(&interactive);
	if (n == -2)
		return;
	dashAppsRebuildView();
	dashHomeRebuild();
	if (n < 0)
		dashToast(DASH_TOAST_ERROR, "Application scan failed");
	else if (interactive) {
		int before = scan_count_before;
		snprintf(msg, sizeof(msg), "%d application%s found", n, n == 1 ? "" : "s");
		dashToast(before >= 0 && n > before ? DASH_TOAST_OK : DASH_TOAST_INFO, msg);
		scan_count_before = -1;
	}
}

//--------------------------------------------------------------
// MrRexD-compatible PC game receiver. A complete PS2-RECEBER.TXT switches
// FTP -> UDPFS, streams into the HDD staging directory, writes the result,
// then restores FTP. Only HOME polls it, and only after remote access is on.
//--------------------------------------------------------------
static void pollPcGameReceiverImpl(void)
{
#if defined(ETH) && defined(UDPFS) && defined(EXFAT)
	char msg[MAX_PATH];
	int r;

	if (boot_phase || dashWorkerIoBusy() || dashIopParked() || !isFtpNetworkReady())
		return;

	r = pcGameReceiverPoll(msg, sizeof(msg));
	if (r < 0) {
		dashToast(DASH_TOAST_ERROR, msg[0] ? msg : "Invalid PC game-transfer request");
		return;
	}
	if (r == 0)
		return;

	/* Switching between the ETH and UDPFS IOP stacks invalidates dashboard
	 * audio/device state even though the receiver restores FTP before return. */
	afterMiscCommand();
	if (msg[0])
		dashToast(DASH_TOAST_INFO, msg);
#endif
}

//--------------------------------------------------------------
// MrRexD-compatible PC remote commands. The file protocol is polled only on
// HOME after FTP has explicitly been started; no network or HDD work occurs
// during ordinary dashboard boot.
//--------------------------------------------------------------
static void pollRemotePcCommandImpl(void)
{
#ifdef ETH
	char path[MAX_PATH], msg[128];
	DashApp tmp;
	int r;

	if (boot_phase || dashWorkerIoBusy() || dashIopParked() || !isFtpNetworkReady())
		return;

	r = remoteCommandPoll(path, sizeof(path), msg, sizeof(msg));
	if (r < 0) {
		dashToast(DASH_TOAST_ERROR, msg[0] ? msg : "Invalid PC command");
		return;
	}
	if (r == 0)
		return;

	if (!stricmp(path, setting->Misc_OSDSYS) || !stricmp(path, setting->Misc_PS2PowerOff)) {
		dashRunMisc(path);
		return;
	}
	if (strchr(path, ':') != NULL) {
		dashToast(DASH_TOAST_INFO, "PC requested application launch");
		dashLaunchApp(dashLibResolve(path, &tmp), 0);
		return;
	}
	dashToast(DASH_TOAST_ERROR, "PC command path is not launchable");
#endif
}

/* The main dashboard loop polls remote commands and the PC game receiver on
 * HOME only; keep that ordinary-operation restriction as wrappers. */
static void pollPcGameReceiver(void)
{
	if (section != DASH_SEC_HOME)
		return;
	pollPcGameReceiverImpl();
}

static void pollRemotePcCommand(void)
{
	if (section != DASH_SEC_HOME)
		return;
	pollRemotePcCommandImpl();
}

/* Also used by the FTP status panel: retain remote commands and ISO reception.
 * The panel is modal -- the section loop is suspended while it runs -- so the
 * HOME gate would silently disable exactly the polling this call exists to
 * keep alive whenever FTP was opened over another section. Poll ungated. */
int dashFtpPollRemote(void)
{
    unsigned int generation = getIopResetGeneration();
    pollPcGameReceiverImpl();
    pollRemotePcCommandImpl();
    return generation != getIopResetGeneration() || dashDashboardPending();
}

//--------------------------------------------------------------
// Global (START) menu
//--------------------------------------------------------------
static int dashboard_action = -1;
static int dashboard_menu_open;
static int dashboard_leave_guard;
static int ql_down, ql_used;
static u64 ql_since;

int dashDashboardMenuIsOpen(void)
{
	return dashboard_menu_open;
}

int dashDashboardPending(void)
{
	return dashboard_action >= 0 && !dashboard_leave_guard;
}

int dashDashboardConfirmLeave(int (*leave)(void))
{
	int ok;
	/* Save/Discard dialogs must remain usable while the editor unwinds. */
	dashboard_leave_guard++;
	ok = leave();
	dashboard_leave_guard--;
	if (!ok)
		dashboard_action = -1;
	return ok;
}

void dashDashboardMenu(void)
{
	DashMenuItem items[] = {
	    {DI_HOME, "Home", NULL, 0},
	    {DI_REFRESH, "Refresh application library", NULL, 0},
	    {DI_SETTINGS, "Settings", NULL, 0},
	    {DI_REFRESH, "Reboot IOP (reset drivers)", NULL, 0},
	    {DI_POWER, "Power off", NULL, 0}};
	int r;

	if (!dash_active || dashboard_menu_open || dashboard_action >= 0 || dashboard_leave_guard)
		return;
	background_only = 0;
	boot_phase = 0;
	ql_down = ql_used = 0;
	dashboard_menu_open = 1;
	r = dashModalMenu("Dashboard", NULL, items, sizeof(items) / sizeof(items[0]), 0);
	dashboard_menu_open = 0;
	if (r >= 0)
		dashboard_action = r;
}

static void globalMenu(void)
{
	int r = dashboard_action;
	/* Dispatch only in DashRun, after modal resources and scene overrides
	 * have been released. Clear first so Settings leave dialogs can run. */
	dashboard_action = -1;
	if (r < 0)
		return;

	/* Switching tabs handles any unsaved Settings confirmation inside
	 * dashSwitchSection(). System actions require their own leave guard. */
	if ((r == 3 || r == 4) && !dashConfirmLeave())
		return;
	switch (r) {
		case 0:
			dashSwitchSection(DASH_SEC_HOME);
			break;
		case 1:
			dashRescanLibrary(1);
			break;
		case 2:
			dashSwitchSection(DASH_SEC_SETTINGS);
			break;
		case 3:
			if (dashModalConfirm(localizeDashboardText("Reboot IOP"), "All loaded device drivers will be restarted. Devices will be detected again when used.", "Reboot", 0))
				dashRunMisc(setting->Misc_Reboot_IOP);
			break;
		case 4:
			if (dashModalConfirm(localizeDashboardText("Power off"), "Turn off the PlayStation 2 now?", localizeDashboardText("Power off"), 1))
				dashRunMisc(setting->Misc_PS2PowerOff);
			break;
	}
}

//--------------------------------------------------------------
// Boot behaviour (mirrors the classic menu's Init_Delay / LK_auto logic)
//--------------------------------------------------------------
extern u32 paddata;

/* launch-key buttons, in the classic menu's order */
static const struct
{
	u32 mask;
	int lk;
	int icon;
} lk_map[] = {
    {PAD_CIRCLE, SETTING_LK_CIRCLE, DI_BTN_CIRCLE},
    {PAD_CROSS, SETTING_LK_CROSS, DI_BTN_CROSS},
    {PAD_SQUARE, SETTING_LK_SQUARE, DI_BTN_SQUARE},
    {PAD_TRIANGLE, SETTING_LK_TRIANGLE, DI_BTN_TRIANGLE},
    {PAD_L1, SETTING_LK_L1, DI_BTN_L1},
    {PAD_R1, SETTING_LK_R1, DI_BTN_R1},
    {PAD_L2, SETTING_LK_L2, DI_BTN_L2},
    {PAD_R2, SETTING_LK_R2, DI_BTN_R2},
    {PAD_L3, SETTING_LK_L3, DI_BTN_L3},
    {PAD_R3, SETTING_LK_R3, DI_BTN_R3},
    {PAD_START, SETTING_LK_START, DI_BTN_START},
    {PAD_SELECT, SETTING_LK_SELECT, DI_BTN_SELECT},
    {PAD_LEFT, SETTING_LK_LEFT, DI_BTN_LEFT},
    {PAD_RIGHT, SETTING_LK_RIGHT, DI_BTN_RIGHT}};
#define LK_MAP_N ((int)(sizeof(lk_map) / sizeof(lk_map[0])))

/* a launch key is usable: a path is set (LEFT/RIGHT only when enabled) */
static int lkUsable(int lk)
{
	if ((lk == SETTING_LK_LEFT || lk == SETTING_LK_RIGHT) && !setting->LK_Flag[lk])
		return 0;
	return setting->LK_Path[lk][0] != '\0';
}

static int bootHeldLaunchKey(void)
{
	int i;

	waitAnyPadReady();
	readpad_no_KB();
	for (i = 0; i < LK_MAP_N; i++)
		if ((paddata & lk_map[i].mask) && lkUsable(lk_map[i].lk))
			return lk_map[i].lk;
	return -1;
}

static void runLaunchKey(int lk)
{
	DashApp tmp;

	if (lk < 0 || !setting->LK_Path[lk][0])
		return;
	if (strchr(setting->LK_Path[lk], ':') != NULL && genCmpFileExt(setting->LK_Path[lk], "ELF")) {
		DashApp *a = dashLibResolve(setting->LK_Path[lk], &tmp);
		if (lk < SETTING_LK_BTN_COUNT && setting->LK_Title[lk][0])
			dashStrCopy(a->title, setting->LK_Title[lk], sizeof(a->title));
		dashLaunchApp(a, 0);
	} else
		dashRunMisc(setting->LK_Path[lk]);
}

//--------------------------------------------------------------
// Quick launch: the classic menu's "press a button to start its
// application". Hold SELECT: the launch keys appear, and a button starts
// its application. A short SELECT tap keeps its normal meaning.
//--------------------------------------------------------------
static void quickLaunchInput(DashInput *in)
{
	int i;

	if (in->raw_new & PAD_SELECT) {
		ql_down = 1;
		ql_used = 0;
		ql_since = Timer();
		in->pressed &= ~DASH_IN_SELECT;
	}
	if (!ql_down)
		return;
	if (paddata & PAD_SELECT) {
		u32 other = in->raw_new & ~PAD_SELECT;
		/* while SELECT is held the buttons are launch keys, not navigation */
		in->pressed = 0;
		in->any = 0;
		if (!other)
			return;
		ql_used = 1;
		for (i = 0; i < LK_MAP_N; i++) {
			if (lk_map[i].mask == PAD_SELECT || !(other & lk_map[i].mask))
				continue;
			if (lkUsable(lk_map[i].lk)) {
				ql_down = 0;
				dashSoundPlay(DASH_SND_CONFIRM);
				runLaunchKey(lk_map[i].lk);
				dashInputFlush();
				return;
			}
		}
		dashToast(DASH_TOAST_INFO, "No application on that button (Settings > Launching > Launch keys)");
		return;
	}
	/* released: a short tap without another button is a normal SELECT */
	ql_down = 0;
	if (!ql_used && Timer() - ql_since < 500) {
		in->pressed |= DASH_IN_SELECT;
		in->any = 1;
	}
}

static void lkLabel(int lk, char *out, int size)
{
	const char *p = setting->LK_Path[lk], *s;

	if (setting->LK_Title[lk][0]) {
		dashStrCopy(out, setting->LK_Title[lk], size);
		return;
	}
	s = strrchr(p, '/');
	if (s == NULL)
		s = strrchr(p, ':');
	dashStrCopy(out, s != NULL ? s + 1 : p, size);
}

static void quickLaunchDraw(void)
{
	int i, n = 0, col;
	float w = 560.0f, h, x, y, row_h = 28.0f, k;
	char label[64];

	if (!ql_down || !(paddata & PAD_SELECT) || Timer() - ql_since < 250)
		return;
	for (i = 0; i < LK_MAP_N; i++)
		if (lk_map[i].mask != PAD_SELECT && lkUsable(lk_map[i].lk))
			n++;
	h = 70.0f + (n > 0 ? ((n + 1) / 2) * row_h : row_h) + 12.0f;
	x = (DASH_VW - w) * 0.5f;
	y = (DASH_VH - h) * 0.5f;
	k = dashClampf((Timer() - ql_since - 250) / 120.0f, 0.0f, 1.0f);
	dashModalBackdrop(k * 0.8f);
	dashGfxPushAlpha(k);
	dashModalPanel(x, y, w, h, k);
	dashIcon(DI_KEY, x + 24, y + 18, 24, DASH_C_ACCENT);
	dashTextS(x + 58, y + 20, localizeDashboardText("Launch keys"), DASH_FS_LABEL, DASH_C_TEXT);
	dashText(x + 58, y + 44, "Keep SELECT held and press a button", DASH_FS_CAPTION, DASH_C_TEXT3);
	if (n == 0)
		dashText(x + 28, y + 72, "Set launch keys in Settings > Launching > Launch keys.", DASH_FS_SMALL, DASH_C_TEXT2);
	for (i = 0, col = 0; i < LK_MAP_N; i++) {
		float bx, by;
		if (lk_map[i].mask == PAD_SELECT || !lkUsable(lk_map[i].lk))
			continue;
		bx = x + 24 + (col % 2) * (w - 48) * 0.5f;
		by = y + 70 + (col / 2) * row_h;
		bx += dashDrawButton(bx, by, lk_map[i].icon, NULL) + 8;
		lkLabel(lk_map[i].lk, label, sizeof(label));
		dashTextFit(bx, dashButtonTextY(by, DASH_FS_SMALL), (w - 48) * 0.5f - 30, label, DASH_FS_SMALL, DASH_C_TEXT);
		col++;
	}
	dashGfxPopAlpha();
}

static void bootBegin(void)
{
	boot_phase = 0;
	if (setting->Init_Delay > 0) {
		boot_phase = 1;
		boot_phase_end = Timer() + setting->Init_Delay * 1000;
	} else {
		int lk = bootHeldLaunchKey();
		if (lk >= 0) {
			runLaunchKey(lk);
			return;
		}
		if (setting->LK_Path[SETTING_LK_AUTO][0]) {
			boot_phase = 2;
			boot_phase_end = Timer() + (setting->timeout + 1) * 1000;
		}
	}
	if (setting->LK_Path[SETTING_LK_AUTO][0]) {
		const char *p = setting->LK_Path[SETTING_LK_AUTO];
		if (setting->LK_Title[SETTING_LK_AUTO][0])
			dashStrCopy(boot_auto_title, setting->LK_Title[SETTING_LK_AUTO], sizeof(boot_auto_title));
		else if (strchr(p, ':') != NULL)
			dashLibPrettyName(p, boot_auto_title, sizeof(boot_auto_title));
		else {
			const char *slash = strrchr(p, '/');
			dashStrCopy(boot_auto_title, slash ? slash + 1 : p, sizeof(boot_auto_title));
		}
	}
}

static void bootUpdate(const DashInput *in)
{
	u64 now = Timer();

	if (boot_phase == 1) {
		if (now >= boot_phase_end) {
			int lk = bootHeldLaunchKey();
			boot_phase = 0;
			if (lk >= 0) {
				runLaunchKey(lk);
				return;
			}
			if (setting->LK_Path[SETTING_LK_AUTO][0]) {
				boot_phase = 2;
				boot_phase_end = now + (setting->timeout + 1) * 1000;
			}
		}
	} else if (boot_phase == 2) {
		if (in->any) {
			boot_phase = 0;
			dashToast(DASH_TOAST_INFO, "Automatic start cancelled");
		} else if (now >= boot_phase_end) {
			boot_phase = 0;
			runLaunchKey(SETTING_LK_AUTO);
		}
	}
}

static void bootDraw(void)
{
	char msg[128];
	float w, x, y = 72.0f;
	u64 now = Timer();
	int secs;

	if (boot_phase != 2)
		return;
	secs = (int)((boot_phase_end > now ? boot_phase_end - now : 0) / 1000);
	snprintf(msg, sizeof(msg), "Starting %s in %d", boot_auto_title, secs);
	w = dashTextWidth(msg, DASH_FS_BODY) + 230.0f;
	x = (DASH_VW - w) * 0.5f;
	dashShadow(x, y, w, 40, 14, 0.7f);
	{
		DashColor c = dashColorMix(DASH_C_PANEL_HI, DASH_C_SELECT, 0.6f);
		c.a = 235;
		dashPanel(x, y, w, 40, 14, c);
		dashPanelBorder(x, y, w, 40, 14, DASH_C_SELEDGE);
	}
	dashIcon(DI_CLOCK, x + 14, y + 10, 20, DASH_C_ACCENT);
	dashText(x + 44, y + 8, msg, DASH_FS_BODY, DASH_C_TEXT);
	dashTextRight(x + w - 16, y + 11, "Press any button to stay", DASH_FS_SMALL, DASH_C_TEXT2);
}

//--------------------------------------------------------------
// Rendering
//--------------------------------------------------------------
/* A full-screen tool (the Text Editor) draws its own scene underneath the
 * dialogs it opens. Tools nest (the File Browser opens the Text Editor), so
 * leaving one must restore the scene of the tool that opened it rather than
 * the dashboard: otherwise the browser keeps reading input underneath a
 * dashboard scene and the console looks frozen. */
#define SCENE_OVERRIDE_DEPTH 8
static void (*scene_override)(void);
static void (*scene_override_stack[SCENE_OVERRIDE_DEPTH])(void);
static int scene_override_depth;

void dashPushSceneOverride(void (*fn)(void))
{
	if (scene_override_depth < SCENE_OVERRIDE_DEPTH)
		scene_override_stack[scene_override_depth] = scene_override;
	scene_override_depth++;
	scene_override = fn;
}

void dashPopSceneOverride(void)
{
	if (scene_override_depth <= 0) {
		scene_override = NULL;
		return;
	}
	scene_override_depth--;
	scene_override = (scene_override_depth < SCENE_OVERRIDE_DEPTH) ? scene_override_stack[scene_override_depth] : NULL;
}

void dashRenderScene(void)
{
	float e;

	if (scene_override != NULL) {
		scene_override();
		return;
	}
	dashArtBeginFrame();
	dashGfxBeginFrame();
	dashBgDraw();
	if (background_only) {
		/* background scene only; keep the footer hint so the way back is
		 * visible (#137) */
		DashHint h[] = {{-1, "R3", "Show interface"}};
		dashDrawHints(h, 1);
		return;
	}

	dashDrawHeader(section, section_anim);

	e = dashEaseOutCubic(section_anim);
	dashGfxPushAlpha(e);
	dashGfxPushOffset(28.0f * (1.0f - e) * section_dir, 0);
	screens[section]->draw();
	dashGfxPopOffset();
	dashGfxPopAlpha();

	if (screens[section]->hints)
		screens[section]->hints();
	bootDraw();
	dashDrawToasts();
	dashDrawActivity();

	if (fade_in < 1.0f)
		dashRect(0, 0, DASH_VW, DASH_VH, DC(0, 0, 0, (int)(255 * (1.0f - fade_in))));
}

//--------------------------------------------------------------
// Entry
//--------------------------------------------------------------
/* IPCONFIG.DAT / SMB2.CNF reads (with mc?:/SYS-CONF fallbacks) warm the
 * network display strings and the smbold: device entry. They probe both memory
 * cards when no file sits beside the ELF, so they run on the worker instead
 * of blocking boot (they used to run in initializeRuntimeInputModules). */
static void dashNetConfigWarmJob(void *arg)
{
	(void)arg;
	getIpConfig();
#ifdef SMB
	smbSharesConfigured(SMB_PATH_V1);
#endif
}

/* Runs on the UI thread once the reads above are cached: a Files root that
 * was already built now learns whether smbold: exists. */
static void dashNetConfigWarmDone(void *arg)
{
	(void)arg;
	dashBrowserRefreshRoot();
}

static int net_warm_job; /* the start-up "net config" job, 0 if it was never queued */

static void dashIpConfigJob(void *arg)
{
	(void)arg;
	getIpConfig();
}

/* getIpConfig probes both memory cards when no IPCONFIG.DAT sits beside the
 * ELF, so it must not run on the UI thread while the worker owns IO (see
 * dashWorkerIoBusy). Queue behind the busy worker and await instead; the
 * scene stays visible and quick reads never raise a loading popup. */
void dashEnsureIpConfig(void)
{
	int job;

	if (dashWorkerOnThread()) {
		getIpConfig();
		return;
	}
	/* Already read: nothing to wait for. Without this, opening Settings
	 * during a library scan waited for the whole scan (issue 394). */
	if (ipConfigCached()) {
		getIpConfig();
		return;
	}
	if (dashWorkerIoBusy()) {
		/* The start-up read is queued ahead of the library scan: wait for
		 * that one, not for a new read queued behind the scan. */
		dashWorkerAwait(net_warm_job, NULL, 0);
		if (ipConfigCached()) {
			getIpConfig();
			return;
		}
		/* Not cached only while MX4SIO owns slot 2: the start-up read has
		 * filled in what it could, and one behind the scan would read no more. */
		if (net_warm_job > 0 && mc1AccessRefused())
			return;
		job = dashWorkerSubmit("ip config", DASH_JOB_DEVICE, dashIpConfigJob, NULL, NULL);
		if (job > 0)
			dashWorkerAwait(job, NULL, 0);
		return; /* a full queue leaves the cache cold rather than racing the worker */
	}
	if (!dashIopParked())
		getIpConfig();
}

static void firstInit(void)
{
	int rescan;

	dashStoreInit();
	dashLibInit();
	dashArtInit();
	dashUiInit();
	dashBgInit();
	dashDevicesInit();
	dashGfxInit();
	clearScreenToBlack();
	dashFontInit();
	dashIconsInit();
	dashWorkerInit();
	if (boot_safe_mode)
		dashToast(DASH_TOAST_WARN,
		          "Safe mode: DASHBOARD.CNF skipped for this boot; saved settings were not changed");
	/* First run (no cache) or auto-scan enabled: look at locations whose
	 * drivers are already running, starting the auto-start devices first
	 * so they contribute applications too. Drivers load here, on the UI
	 * thread; the scan itself runs in the background. */
	rescan = dashLibLoadCache() < 0 || (dashCfg.autoscan && dashAppCount >= 0);
	dashDevicesAutoStart();
	/* Queued after the auto-start driver loads above: those run on the UI
	 * thread and must not overlap worker IO. Ahead of the scan, so Settings
	 * never waits for the scan to learn the network settings (issue 394). */
	net_warm_job = dashWorkerSubmit("net config", DASH_JOB_DEVICE, dashNetConfigWarmJob, dashNetConfigWarmDone, NULL);
	if (rescan)
		dashRescanLibrary(0);
#ifdef DASH_AUTOTEST
	/* development-only sample library (see include/dash_autotest.h) */
	{
		static const char *const demo[] = {
		    "mass:/APPS/OPL/OPNPS2LD.ELF", "mc0:/APPS/SMS/SMS.ELF", "mass:/APPS/NHDDL/nhddl.elf", "mc0:/BOOT/ESR.ELF",
		    "mass:/APPS/APP_RetroArch/BOOT.ELF", "hdd0:/+OPL/APPS/GSM.ELF", "mc1:/APPS/WLE/BOOT.ELF", "mass:/APPS/PS2Ident/PS2IDENT.ELF",
		    "mass:/APPS/HDLGameInstaller/HDLGAMEINSTALLER.ELF", "mmce0:/APPS/Neutrino/NEUTRINO.ELF", "mass:/APPS/Doom/PS2DOOM.ELF", "mc0:/APPS/Cheat_Device/CHEATDEVICE.ELF"};
		unsigned int i;
		for (i = 0; i < sizeof(demo) / sizeof(demo[0]) && dashAppCount < DASH_MAX_APPS; i++) {
			dashLibMakeTransient(&dashApps[dashAppCount], demo[i]);
			dashApps[dashAppCount].flags = 0;
			dashApps[dashAppCount].art_state = (i == 0) ? DASH_ART_UNKNOWN : DASH_ART_NONE;
			if (i == 0)
				dashStrCopy(dashApps[dashAppCount].desc, "Game loader for USB, HDD, SMB and MX4SIO. Metadata sidecars make descriptions like this appear.", DASH_DESC_MAX);
			dashAppCount++;
		}
		dashStorePushRecent(demo[0]);
		dashStorePushRecent(demo[3]);
	}
#endif
	section = dashCfg.start_section;
	/* Apps now lives inside Home; Files and old Devices startup values
	 * both open the real File Browser tab instead of a modal. */
	if (section == DASH_SEC_APPS)
		section = DASH_SEC_HOME;
	else if (section == DASH_SEC_DEVICES)
		section = DASH_SEC_FILES;
	else if (section == DASH_START_LAUNCH_KEYS)
		section = DASH_SEC_SETTINGS; /* the Launch keys page is opened in DashRun */
	else if (section < 0 || section >= DASH_SEC_COUNT)
		section = DASH_SEC_HOME;
	if (!sectionTabEnabled(section) && dashCfg.start_section != DASH_START_LAUNCH_KEYS)
		section = dashVisibleSectionAt(0);
	dash_inited = 1;
}

void DashRun(const MainExecuteContext *ctx, int from_boot)
{
	DashInput in;
	u64 next_device_poll;
	int section_before;
	u64 next_disc_poll;
	u64 next_remote_poll;

	if (dash_active || ctx == NULL)
		return;
	dash_active = 1;
	background_only = 0; /* never persist hidden UI across launches/restarts */
	exec_ctx = *ctx;

	dashGfxCheckScreenChange();
#ifdef WLE_BOOT_DIAGNOSTICS
	drawMsg("Boot check 5: entering dashboard initialization");
#endif
	drawMsgOverride = dashMsgHook;
	dashClassicUiInstall(1);
	if (!dash_inited)
		firstInit();
	else {
		dashGfxInit();
		clearScreenToBlack();
		dashFontInit();
	}
	DashThemeSetLegacyEnabled(1);
	mainActionLaunchHook = dashLaunchHook;
#ifdef WLE_BOOT_DIAGNOSTICS
	drawMsg("Boot check 6: dashboard initialized");
#endif
	/* Nothing on the first screen needs the console identity (ADDDRV +
	 * MECHACON polling) or the audio driver: both run once the fade is done. */
	boot_init_pending = 1;

	section_anim = 1.0f;
	fade_in = 0.0f;
	if (screens[section]->enter)
		screens[section]->enter();
	dashAppsRebuildView();
	if (section == DASH_SEC_HOME && dashCfg.start_section == DASH_SEC_APPS) {
		dashHomeOpenApplications();
		dashAppsShowAll();
	} else if (section == DASH_SEC_SETTINGS && dashCfg.start_section == DASH_START_LAUNCH_KEYS) {
		dashSettingsOpenLaunchKeys();
	}
	dashInputFlush();
	/* Include the initial Files/Devices entry in startup presentation.
	 * Runtime/manual device actions restore detailed feedback. */
	setStartupDriverStatusQuiet(0);
	last_frame_ms = Timer();
	next_device_poll = last_frame_ms;
	next_disc_poll = last_frame_ms + 750;
	next_remote_poll = last_frame_ms;
	if (from_boot)
		bootBegin();
	/* the dashboard is the only shell: it never returns */
	while (1) {
		float dt = dashVisualUpdate();
		u64 now = Timer();
		u64 idle_ms;

		if (dashGfxCheckScreenChange())
			dashArtInvalidateVram();

		/* USB fileXio completion can outlive its Files tab; serialize PAD
		 * input across all dashboard sections until the final USB read ends. */
		if (!dashBrowserPadInputReady())
			memset(&in, 0, sizeof(in));
		else
			dashInputPoll(&in);
		if (boot_phase) {
			bootUpdate(&in);
			if (boot_phase == 1)
				memset(&in, 0, sizeof(in));
		}
		/* Ordinary L3 previews animated backgrounds without editing or saving
		 * the theme. Boot input and SELECT chords keep their launch-key meaning. */
		if (!boot_phase && !ql_down && !(paddata & PAD_SELECT) && (in.pressed & DASH_IN_L3)) {
			DashTheme palette;

			dashTheme.bg = dashThemeNextBackground(dashTheme.bg);
			dashThemeLoadPreset(dashThemeBackgroundPreset(dashTheme.bg), &palette);
			dashTheme.bg1 = palette.bg1;
			dashTheme.bg2 = palette.bg2;
			dashToast(DASH_TOAST_INFO, localizeDashboardText(dashThemeBgName(dashTheme.bg)));
			dashInputFlush();
			memset(&in, 0, sizeof(in));
		}
		/* R3 is unused by HOME navigation; SELECT+R3 remains a launch key
		 * because quick-launch intercepts it before dashboard dispatch. */
		if (!boot_phase && section == DASH_SEC_HOME && !ql_down &&
		    !(paddata & PAD_SELECT) && (in.pressed & DASH_IN_R3)) {
			background_only = !background_only;
			dashInputFlush();
			memset(&in, 0, sizeof(in));
		}
		/* Preserve SELECT+button launch keys even with the HOME chrome hidden.
		 * Process SELECT edges/held chords before filtering ordinary input. */
		if (!boot_phase && (!background_only || ql_down ||
		    (paddata & PAD_SELECT) || (in.raw_new & PAD_SELECT)))
			quickLaunchInput(&in);
		if (background_only)
			memset(&in, 0, sizeof(in));
		/* Main dashboard screens do not run through the modal helpers, so give
		 * their ordinary navigation/activation inputs the same UI feedback. */
		if (in.pressed & (DASH_IN_UP | DASH_IN_DOWN | DASH_IN_LEFT | DASH_IN_RIGHT))
			dashSoundPlay(DASH_SND_CURSOR);
		if (in.pressed & DASH_IN_OK)
			dashSoundPlay(DASH_SND_CONFIRM);
		section_before = section;
		if (in.pressed & DASH_IN_L1)
			dashSwitchSection(dashAdjacentSection(section, -1));
		else if (in.pressed & DASH_IN_R1)
			dashSwitchSection(dashAdjacentSection(section, 1));
		else if (in.any && screens[section]->input)
			screens[section]->input(&in);
		/* A tab change never waits on the root card poll: its multitap RPCs
		 * are synchronous. Run the poll on a later frame instead. */
		if (section != section_before)
			next_device_poll = now + 250;
		if (dashDashboardPending())
			globalMenu();
		if (screens[section]->update)
			screens[section]->update(dt);

		/* Results of background work that change what screens point at. */
		applyScanResult();
		/*
		 * Remote-control and receiver probes touch the network filesystem.
		 * Polling them every rendered frame was needlessly hammering the IOP
		 * once FTP/network access was enabled and showed up as animation/input
		 * stutter. Half-second latency is still effectively immediate for a
		 * file-based command inbox.
		 */
		if (now >= next_remote_poll) {
			pollPcGameReceiver();
			pollRemotePcCommand();
			next_remote_poll = now + 500;
		}
		if (autoprobe_pending) {
			autoprobe_pending = 0;
			dashDevicesAutoStart();
		}

		/* Housekeeping is wall-clock throttled. The old per-frame device poll
		 * and frame-count CD probe caused regular IOP RPC traffic even when
		 * nothing changed. Keep hotplug responsive without spending render time
		 * polling hardware tens of times per second. */
		if (!dashWorkerIoBusy() && !dashIopParked()) {
			if (now >= next_disc_poll) {
				uLE_cdStop();
				next_disc_poll = now + 1000;
			}
			else if (now >= next_device_poll) {
				dashDevicesPoll();
				next_device_poll = now + 250;
			}
		}
		idle_ms = dashInputIdleMs();
		if (!boot_init_pending)
			dashSoundMaintain();
		dashThemeSavePending((int)idle_ms);
		if (!boot_phase)
			dashArtStep((int)idle_ms);
		if (idle_ms > 6000 && dashArtTakeDirty())
			dashLibSaveCache();
		dashStoreFlush(0);

#ifdef DASH_THEME_TOUR
		/* development only: show every preset for five seconds */
		{
			static u64 tour_next;
			static int tour_idx = -1;
			u64 now = Timer();
			if (now >= tour_next) {
				tour_idx = (tour_idx + 1) % dashThemePresetCount();
				dashThemeSetPreset(tour_idx);
				dashToast(DASH_TOAST_INFO, dashThemePresetInfo(tour_idx)->name);
				tour_next = now + 5000;
			}
			dashCfg.intro_done = 1;
		}
#endif
		dashRenderScene();
		if (!background_only)
			quickLaunchDraw();
		dashGfxPresent();

		/* after the first frame is on screen: run during the Init_Delay window
		 * (boot_phase 1 holds all input anyway) instead of freezing the UI right
		 * when it becomes interactive; still deferred past the auto-launch
		 * countdown (boot_phase 2), whose cancel input must stay responsive.
		 * CDVD RPC and module loads must not overlap worker IOP file work */
		if (boot_init_pending && boot_phase != 2 && fade_in > 0.95f && !dashWorkerIoBusy() && !dashIopParked()) {
			boot_init_pending = 0;
			dashConsoleIdentityInit();
			dashSoundInit();
			dashBgmStart();
			if (from_boot)
				dashSoundPlay(DASH_SND_BOOT);
		}

		/* first run: short introduction once the dashboard has faded in */
		if (!dashCfg.intro_done && boot_phase != 1 && fade_in > 0.95f) {
			dashModalMessage(DI_APP, "Welcome to Launchstation",
			                 "HOME contains Continue, your full application library and Last folder. "
			                 "Use the confirm button to open, Triangle for options and Square for favorites. "
			                 "L1/R1 switch sections; FILES goes directly to File Browser and MISC commands are in TOOLS.",
			                 NULL);
			dashCfg.intro_done = 1;
			dashStoreSaveSettings();
			last_frame_ms = Timer();
		}
	}
}
//--------------------------------------------------------------
//End of file: dash_main.c
//--------------------------------------------------------------

