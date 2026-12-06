//--------------------------------------------------------------
//File name:   dash_store.c
//Dashboard persistence.
//
//The dashboard never modifies LAUNCHSTATION.CNF on its own. Its state lives in
//separate files next to the loaded configuration (or mc0:/SYS-CONF/):
//  DASHBOARD.CNF  settings and application scan locations
//  DASHAPPS.CNF   favorites, pinned/recent apps and hidden paths
//  DASHLIB.CNF    cached application library (dash_lib.c)
//Older wLaunchELF builds simply ignore these files, missing keys fall back
//to defaults, and unknown keys are skipped.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "config_private.h"
#include "main_title.h"
#ifdef SMB
#include "smb_shares.h"
#endif

DashSettings dashCfg = {.analog_sensitivity = 1};
DashUserLists dashLists;

static char store_dir[MAX_PATH];
static int store_loaded;
static int store_initialized;
static DashSettings persisted; /* last committed settings (see Saving) */
/* Allocate only paths the user hides; independent of scans and cache rebuilds. */
static char *hidden_apps[DASH_MAX_APPS];
static int nhidden;
static int setHidden(const char *path, int hidden);

static const char *const default_scan[] = {
    "mc:/APPS/",
    "mc:/BOOT/",
    "mass:/APPS/",
    "mass:/BOOT/"};

//--------------------------------------------------------------
// Small string / file helpers
//--------------------------------------------------------------
void dashStrCopy(char *dst, const char *src, int dst_size)
{
	int i;

	if (dst == NULL || dst_size <= 0)
		return;
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	for (i = 0; i < dst_size - 1 && src[i]; i++)
		dst[i] = src[i];
	dst[i] = '\0';
}

char *dashTrim(char *s)
{
	char *e;

	while (*s == ' ' || *s == '\t')
		s++;
	e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		*--e = '\0';
	return s;
}

int dashKvParse(char *text, DashKvCallback cb, void *user)
{
	char *line = text;
	int count = 0;

	if (text == NULL)
		return 0;
	/* Skip a UTF-8 BOM written by some PC editors. */
	if ((u8)line[0] == 0xEF && (u8)line[1] == 0xBB && (u8)line[2] == 0xBF)
		line += 3;
	while (*line) {
		char *next = line;
		char *eq, *key, *val;

		while (*next && *next != '\n' && *next != '\r')
			next++;
		if (*next) {
			*next++ = '\0';
			while (*next == '\n' || *next == '\r')
				next++;
		}
		key = dashTrim(line);
		if (key[0] != '\0' && key[0] != '#' && key[0] != ';' && key[0] != '[' && !(key[0] == '/' && key[1] == '/')) {
			eq = strchr(key, '=');
			if (eq != NULL) {
				*eq = '\0';
				val = dashTrim(eq + 1);
				key = dashTrim(key);
				if (key[0] != '\0') {
					count++;
					if (cb(key, val, user))
						break;
				}
			}
		}
		line = next;
	}
	return count;
}

static char *loadTextFile(const char *path, int max_size, int *out_len, int whole)
{
	char fixed[MAX_PATH];
	int fd, size, rd, total;
	char *buf;

	if (out_len != NULL)
		*out_len = 0;
	if (path == NULL || path[0] == '\0')
		return NULL;
	if (genFixPath(path, fixed) < 0)
		return NULL;
	fd = genOpen(fixed, FIO_O_RDONLY);
	if (fd < 0)
		return NULL;
	size = (int)genLseek(fd, 0, SEEK_END);
	if (size <= 0 || size > max_size || genLseek(fd, 0, SEEK_SET) < 0) {
		genClose(fd);
		return NULL;
	}
	buf = (char *)memalign(64, size + 1);
	if (buf == NULL) {
		genClose(fd);
		return NULL;
	}
	total = 0;
	while (total < size) {
		rd = genRead(fd, buf + total, size - total);
		if (rd <= 0)
			break;
		total += rd;
	}
	genClose(fd);
	if (total <= 0 || (whole && total != size)) {
		free(buf);
		return NULL;
	}
	buf[total] = '\0';
	if (out_len != NULL)
		*out_len = total;
	return buf;
}

char *dashLoadTextFile(const char *path, int max_size, int *out_len)
{
	return loadTextFile(path, max_size, out_len, 0);
}

/* NULL unless every byte was read: a read error cannot pass off part of a file as all of it. */
char *dashLoadWholeTextFile(const char *path, int max_size, int *out_len)
{
	return loadTextFile(path, max_size, out_len, 1);
}

int dashWriteFile(const char *path, const void *data, int size)
{
	char fixed[MAX_PATH];
	unsigned char verify[1024];
	int fd, wr, closed, offset = 0;

	if (genFixPath(path, fixed) < 0)
		return -1;
	configEnsureSysconfDir(fixed);
	fd = genOpen(fixed, FIO_O_CREAT | FIO_O_WRONLY | FIO_O_TRUNC);
	if (fd < 0)
		return -1;
	wr = genWrite(fd, (void *)data, size);
	closed = genClose(fd);
	if (wr != size || closed < 0) return -1;
	fd = genOpen(fixed, FIO_O_RDONLY);
	if (fd < 0) return -1;
	while (offset < size) {
		int amount = size - offset;
		if (amount > (int)sizeof(verify)) amount = sizeof(verify);
		wr = genRead(fd, verify, amount);
		if (wr <= 0 || wr > amount || memcmp(verify, (const unsigned char *)data + offset, wr)) break;
		offset += wr;
	}
	wr = offset == size ? genRead(fd, verify, 1) : -1;
	closed = genClose(fd);
	return offset == size && wr == 0 && closed >= 0 ? 0 : -1;
}

//--------------------------------------------------------------
// Storage location
//--------------------------------------------------------------
static int isWritableDevice(const char *path)
{
	if (path == NULL || path[0] == '\0')
		return 0;
	return (!strncmp(path, "mc", 2) || !strncmp(path, "mass", 4) || !strncmp(path, "usb", 3) ||
	        !strncmp(path, "hdd", 3) || !strncmp(path, "mmce", 4) || !strncmp(path, "mx4sio", 6) ||
	        !strncmp(path, "ilink", 5) || !strncmp(path, "ata", 3));
}

static void dirOf(const char *path, char *out, int out_size)
{
	const char *slash;

	dashStrCopy(out, path, out_size);
	slash = strrchr(out, '/');
	if (slash != NULL)
		out[slash - out + 1] = '\0';
	else {
		char *colon = strchr(out, ':');
		if (colon != NULL)
			colon[1] = '\0';
	}
}

static int candidateDirs(char dirs[3][MAX_PATH])
{
	int n = 0;

	if (LoadedConfigPath[0] && isWritableDevice(LoadedConfigPath))
		dirOf(LoadedConfigPath, dirs[n++], MAX_PATH);
	if (LaunchElfDir[0] && isWritableDevice(LaunchElfDir) && (n == 0 || strcmp(dirs[0], LaunchElfDir)))
		dashStrCopy(dirs[n++], LaunchElfDir, MAX_PATH);
	dashStrCopy(dirs[n++], "mc0:/SYS-CONF/", MAX_PATH);
	return n;
}

const char *dashStoreDir(void)
{
	return store_dir;
}

int dashStoreBuildPath(char *out, int out_size, const char *file)
{
	int len;

	if (store_dir[0] == '\0')
		return -1;
	len = snprintf(out, out_size, "%s%s", store_dir, file);
	return (len > 0 && len < out_size) ? 0 : -1;
}

//--------------------------------------------------------------
// Settings
//--------------------------------------------------------------
void dashStoreDefaults(void)
{
	int i;

	memset(&dashCfg, 0, sizeof(dashCfg));
	dashCfg.enabled = 1;
	dashCfg.start_section = DASH_SEC_HOME;
	dashCfg.view = DASH_VIEW_LIST;
	dashCfg.effects = 100;
	dashCfg.bg_detail = 1;
	dashCfg.anim = 100;
	dashCfg.autoscan = 1;
	dashCfg.artwork = 1;
	dashCfg.recent_count = 8;
	dashCfg.legacy_theme = 1;
	dashCfg.intro_done = 0;
	dashCfg.sound = 1;
	dashCfg.sound_vol = 80;
	dashCfg.analog_sensitivity = 1;
	dashCfg.custom_sounds = 0;
	dashCfg.bgm = 1;
	dashCfg.bgm_vol = 80;
	dashCfg.app_filter = 0;
	dashCfg.files_mode = 0;
	dashCfg.home_shortcuts = 1;
	dashCfg.icon_backing = 0;
	dashCfg.show_unavailable_devices = 1;
	dashCfg.clock_zone = DASH_CLOCK_ZONE_CONSOLE;
	dashCfg.dev_auto = 0; /* devices start manually; only the boot device is always on */
	dashCfg.mmce_backup_keep = 10;
	dashCfg.mmce_backup_format = 0; /* native .mcd */
	dashCfg.mmce_backup_saves = 0;  /* cards only */
	dashCfg.igr_auto_backup = 1;
	dashCfg.igr_cloud_sync = 0;
	dashCfg.igr_after = DASH_IGR_AFTER_DASHBOARD;
	dashCfg.igr_backup_path[0] = '\0';
	dashCfg.igr_after_path[0] = '\0';
	for (i = 0; i < (int)(sizeof(default_scan) / sizeof(default_scan[0])); i++)
		dashStrCopy(dashCfg.scan[dashCfg.nscan++], default_scan[i], DASH_PATH_MAX);
}

/* Reject malformed values for the newly changed view/detail settings,
 * while preserving legacy parsing for established configuration keys. */
static int strictClampInt(const char *v, int lo, int hi, int def)
{
	char *end;
	long x;

	if (v == NULL || *v == '\0')
		return def;
	errno = 0;
	x = strtol(v, &end, 10);
	while (*end == ' ' || *end == '\t')
		end++;
	if (end == v || *end != '\0' || errno == ERANGE || x < lo || x > hi)
		return def;
	return (int)x;
}

static int clampInt(const char *v, int lo, int hi, int def)
{
	int x;

	if (v == NULL || v[0] == '\0')
		return def;
	x = atoi(v);
	if (x < lo || x > hi)
		return def;
	return x;
}

/* Dash_Effects / Dash_Animations used to be enum values 0/1/2.
 * Keep those files compatible while storing the new 0..200 percentages. */
static int percentSetting(const char *v, int def)
{
	int x;

	if (v == NULL || v[0] == '\0')
		return def;
	x = atoi(v);
	if (x == 0)
		return 0;
	if (x == 1)
		return 50;
	if (x == 2)
		return 100;
	if (x < 0 || x > 200)
		return def;
	return x;
}

static int settingsKv(const char *key, char *value, void *user)
{
	int *scan_reset = (int *)user;

	if (!stricmp(key, "Dash_Enabled"))
		dashCfg.enabled = 1; /* the dashboard is the only shell now */
	else if (!stricmp(key, "Dash_StartSection"))
		dashCfg.start_section = clampInt(value, 0, DASH_SEC_COUNT - 1, DASH_SEC_HOME);
	else if (!stricmp(key, "Dash_View"))
		dashCfg.view = strictClampInt(value, 0, DASH_VIEW_COUNT - 1, DASH_VIEW_LIST);
	else if (!stricmp(key, "Dash_Effects"))
		dashCfg.effects = percentSetting(value, 100);
	else if (!stricmp(key, "Dash_BackgroundDetail"))
		dashCfg.bg_detail = strictClampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_Animations"))
		dashCfg.anim = percentSetting(value, 100);
	else if (!stricmp(key, "Dash_AutoScan"))
		dashCfg.autoscan = clampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_Artwork"))
		dashCfg.artwork = clampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_RecentCount"))
		dashCfg.recent_count = clampInt(value, 0, DASH_MAX_RECENT, 8);
	else if (!stricmp(key, "Dash_LegacyTheme"))
		dashCfg.legacy_theme = 1; /* no unstyled classic look any more */
	else if (!stricmp(key, "Dash_IntroDone"))
		dashCfg.intro_done = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_SoftwareClock"))
		dashStrCopy(dashCfg.software_clock, value, sizeof(dashCfg.software_clock));
	else if (!stricmp(key, "Dash_Sound"))
		dashCfg.sound = clampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_SoundVolume"))
		dashCfg.sound_vol = clampInt(value, 0, 100, 80);
	else if (!stricmp(key, "Dash_CustomSounds"))
		dashCfg.custom_sounds = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_BiosSounds"))
		dashCfg.bios_sounds = strictClampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_BGM"))
		dashCfg.bgm = clampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_BGMVolume"))
		dashCfg.bgm_vol = clampInt(value, 0, 100, 80);
	else if (!stricmp(key, "Dash_AppFilter"))
		dashCfg.app_filter = clampInt(value, 0, 6, 0);
	else if (!stricmp(key, "Dash_FilesMode"))
		dashCfg.files_mode = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_HomeShortcuts"))
		dashCfg.home_shortcuts = clampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_IconBacking"))
		dashCfg.icon_backing = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_Disabled_Tabs")) {
		dashCfg.disabled_tabs = clampInt(value, 0, DASH_TAB_MASK, 0) & DASH_TAB_MASK;
		if (dashCfg.disabled_tabs == DASH_TAB_MASK)
			dashCfg.disabled_tabs = 0;
	}
	else if (!stricmp(key, "Dash_Vibration"))
		dashCfg.rumble = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_AnalogSensitivity"))
		dashCfg.analog_sensitivity = strictClampInt(value, 0, 3, 1);
	else if (!stricmp(key, "Dash_TemperatureFahrenheit"))
		dashCfg.temp_fahrenheit = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_ClockZone"))
		dashCfg.clock_zone = strictClampInt(value, -720, 840, DASH_CLOCK_ZONE_CONSOLE); /* off the list: used as Console */
	else if (!stricmp(key, "Dash_ClockSummer"))
		dashCfg.clock_summer = strictClampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_ShowUnavailableDevices"))
		dashCfg.show_unavailable_devices = clampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_DevAuto"))
		dashCfg.dev_auto = clampInt(value, 0, DASH_DEVA_ALL, 0);
	else if (!stricmp(key, "Dash_MMCEBackupKeep"))
		dashCfg.mmce_backup_keep = clampInt(value, 0, 99, 10);
	else if (!stricmp(key, "Dash_MMCEBackupFormat"))
		dashCfg.mmce_backup_format = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_MMCEBackupSaves"))
		dashCfg.mmce_backup_saves = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_IGRAutoBackup"))
		dashCfg.igr_auto_backup = clampInt(value, 0, 1, 1);
	else if (!stricmp(key, "Dash_IGRCloudSync"))
		dashCfg.igr_cloud_sync = clampInt(value, 0, 1, 0);
	else if (!stricmp(key, "Dash_IGRBackupPath")) {
		if (strlen(value) < sizeof(dashCfg.igr_backup_path))
			dashStrCopy(dashCfg.igr_backup_path, value, sizeof(dashCfg.igr_backup_path));
	}
	else if (!stricmp(key, "Dash_IGRAfter"))
		dashCfg.igr_after = clampInt(value, 0, DASH_IGR_AFTER_COUNT - 1, DASH_IGR_AFTER_DASHBOARD);
	else if (!stricmp(key, "Dash_IGRAfterPath")) {
		if (strlen(value) < sizeof(dashCfg.igr_after_path))
			dashStrCopy(dashCfg.igr_after_path, value, sizeof(dashCfg.igr_after_path));
	}
	else if (dashThemeStoreKey(key, value))
		;
	else if (!stricmp(key, "Dash_Scan")) {
		if (!*scan_reset) {
			dashCfg.nscan = 0;
			*scan_reset = 1;
		}
		if (value[0] != '\0' && dashCfg.nscan < DASH_MAX_SCAN && strlen(value) < DASH_PATH_MAX)
			dashStrCopy(dashCfg.scan[dashCfg.nscan++], value, DASH_PATH_MAX);
	}
	return 0;
}

static int listsKv(const char *key, char *value, void *user)
{
	char path[DASH_PATH_MAX];

	(void)user;
	if (value[0] == '\0' || strlen(value) >= DASH_PATH_MAX)
		return 0;
	dashStrCopy(path, value, sizeof(path));
	if (!dashAppNormalizeUsbPath(path, sizeof(path)))
		return 0;
	value = path;
	if (!stricmp(key, "Favorite") && dashLists.nfav < DASH_MAX_FAV)
		dashStrCopy(dashLists.fav[dashLists.nfav++], value, DASH_PATH_MAX);
	else if (!stricmp(key, "Pinned") && dashLists.npin < DASH_MAX_FAV)
		dashStrCopy(dashLists.pin[dashLists.npin++], value, DASH_PATH_MAX);
	else if (!stricmp(key, "Recent") && dashLists.nrecent < DASH_MAX_RECENT)
		dashStrCopy(dashLists.recent[dashLists.nrecent++], value, DASH_PATH_MAX);
	else if (!stricmp(key, "Hidden"))
		setHidden(value, 1);
	return 0;
}

#ifdef SMB
static void dashStoreLegacySmbPaths(void)
{
	int i;

	smbLegacyPath(dashCfg.igr_backup_path, sizeof(dashCfg.igr_backup_path));
	smbLegacyPath(dashCfg.igr_after_path, sizeof(dashCfg.igr_after_path));
	for (i = 0; i < dashCfg.nscan && i < DASH_MAX_SCAN; i++)
		smbLegacyPath(dashCfg.scan[i], DASH_PATH_MAX);
	for (i = 0; i < dashLists.nfav && i < DASH_MAX_FAV; i++)
		smbLegacyPath(dashLists.fav[i], DASH_PATH_MAX);
	for (i = 0; i < dashLists.npin && i < DASH_MAX_FAV; i++)
		smbLegacyPath(dashLists.pin[i], DASH_PATH_MAX);
	for (i = 0; i < dashLists.nrecent && i < DASH_MAX_RECENT; i++)
		smbLegacyPath(dashLists.recent[i], DASH_PATH_MAX);
	for (i = 0; i < nhidden && i < DASH_MAX_APPS; i++) {
		char *old = hidden_apps[i];
		char *replacement;
		size_t size;
		if (old == NULL || strncmp(old, "smb1:", 5))
			continue;
		size = strlen(old) + 3; /* smbold adds two bytes, plus the terminator */
		replacement = malloc(size);
		if (replacement == NULL)
			continue;
		memcpy(replacement, old, size - 2);
		smbLegacyPath(replacement, size);
		hidden_apps[i] = replacement;
		free(old);
	}
}
#endif

void dashStoreInit(void)
{
	char dirs[3][MAX_PATH];
	char path[MAX_PATH];
	int n, i, len;
	char *text;
	int scan_reset = 0;

	if (store_initialized)
		return;
	store_initialized = 1;
	dashStoreDefaults();
	memset(&dashLists, 0, sizeof(dashLists));
	store_dir[0] = '\0';
	dashThemeStoreBegin();

	n = candidateDirs(dirs);
	for (i = 0; i < n; i++) {
		if (snprintf(path, sizeof(path), "%.*sDASHBOARD.CNF", (int)sizeof(path) - 16, dirs[i]) >= (int)sizeof(path))
			continue;
		text = dashLoadTextFile(path, 64 * 1024, &len);
		if (text != NULL) {
			dashStrCopy(store_dir, dirs[i], sizeof(store_dir));
			if (!boot_safe_mode) {
				dashKvParse(text, settingsKv, &scan_reset);
				store_loaded = 1;
			}
			free(text);
			break;
		}
	}
	if (store_dir[0] == '\0')
		dashStrCopy(store_dir, dirs[0], sizeof(store_dir));
	dashThemeStoreEnd();

	/* MMCE and MX4SIO are alternate SIO2 storage stacks. Older settings
	 * could enable both, which made automatic startup load one and then
	 * reboot the IOP while switching to the other. Normalize that invalid
	 * combination before anything starts: the boot device wins; otherwise
	 * prefer MMCE and leave MX4SIO available for explicit/manual startup. */
	if ((dashCfg.dev_auto & (DASH_DEVA_MMCE | DASH_DEVA_MX4SIO)) ==
	    (DASH_DEVA_MMCE | DASH_DEVA_MX4SIO)) {
		if (dashBootDeviceBit() == DASH_DEVA_MX4SIO)
			dashCfg.dev_auto &= ~DASH_DEVA_MMCE;
		else
			dashCfg.dev_auto &= ~DASH_DEVA_MX4SIO;
	}
	persisted = dashCfg;
	padRumbleEnable(dashCfg.rumble);

	if (dashStoreBuildPath(path, sizeof(path), "DASHAPPS.CNF") == 0) {
		text = dashLoadTextFile(path, 256 * 1024, &len); /* room for Hidden paths */
		if (text != NULL) {
			dashKvParse(text, listsKv, NULL);
			free(text);
		}
	}
#ifdef SMB
	dashStoreLegacySmbPaths();
#endif
}

int dashStoreLoaded(void)
{
	return store_loaded;
}

//--------------------------------------------------------------
// Saving. Nothing is written from the UI thread: a save only marks the
// file dirty. dashStoreFlush() (main loop, and before any hand-off) turns
// dirty files into background jobs once the pad has been idle for a
// moment, so a burst of changes becomes one memory card write and the
// cursor never waits for the card.
//
// DASHBOARD.CNF is written from `persisted`, the last committed settings,
// not from dashCfg: SETTINGS edits dashCfg live and commits (or discards)
// the edits when the user leaves the section. Theme edits are always
// written (they are part of the same file).
//--------------------------------------------------------------
enum {
	SAVE_SETTINGS = 0,
	SAVE_LISTS,
	SAVE_CACHE,
	SAVE_KINDS
};

typedef struct
{
	int kind;
	char path[MAX_PATH];
	char *buf;
	int len;
	int ret;
} SaveJob;

static int save_dirty[SAVE_KINDS];
static int save_inflight[SAVE_KINDS];
static int save_error_shown[SAVE_KINDS];
static int save_failed[SAVE_KINDS]; /* the last write of that file failed */

/* DASHBOARD.CNF text for `c` and the current theme */
char *dashStoreSettingsText(const DashSettings *c, int *out_len)
{
	char *buf;
	int len = 0, i;
	const int cap = 2048 + DASH_MAX_SCAN * (DASH_PATH_MAX + 16) + 4096;

	buf = (char *)malloc(cap);
	if (buf == NULL)
		return NULL;
	len += snprintf(buf + len, cap - len,
	                "# Launchstation dashboard settings (LAUNCHSTATION.CNF is not modified)\r\n"
	                "Dash_Enabled = %d\r\n"
	                "Dash_StartSection = %d\r\n"
	                "Dash_View = %d\r\n"
	                "Dash_Effects = %d\r\n"
	                "Dash_BackgroundDetail = %d\r\n"
	                "Dash_Animations = %d\r\n"
	                "Dash_AutoScan = %d\r\n"
	                "Dash_Artwork = %d\r\n"
	                "Dash_RecentCount = %d\r\n"
	                "Dash_LegacyTheme = %d\r\n"
	                "Dash_IntroDone = %d\r\n"
	                "Dash_SoftwareClock = %s\r\n"
	                "Dash_Sound = %d\r\n"
	                "Dash_SoundVolume = %d\r\n"
	                "Dash_CustomSounds = %d\r\n"
	                "Dash_BiosSounds = %d\r\n"
	                "Dash_BGM = %d\r\n"
	                "Dash_BGMVolume = %d\r\n"
	                "Dash_AppFilter = %d\r\n"
	                "Dash_FilesMode = %d\r\n"
	                "Dash_HomeShortcuts = %d\r\n"
	                "Dash_IconBacking = %d\r\n"
	                "Dash_Disabled_Tabs = %d\r\n"
	                "Dash_ShowUnavailableDevices = %d\r\n"
	                "Dash_DevAuto = %d\r\n"
	                "Dash_MMCEBackupKeep = %d\r\n"
	                "Dash_MMCEBackupFormat = %d\r\n"
	                "Dash_MMCEBackupSaves = %d\r\n"
	                "Dash_IGRAutoBackup = %d\r\n"
	                "Dash_IGRCloudSync = %d\r\n"
	                "Dash_IGRBackupPath = %s\r\n"
	                "Dash_IGRAfter = %d\r\n"
	                "Dash_IGRAfterPath = %s\r\n"
	                "Dash_TemperatureFahrenheit = %d\r\n"
	                "Dash_ClockZone = %d\r\n"
	                "Dash_ClockSummer = %d\r\n"
	                "Dash_Vibration = %d\r\n"
	                "Dash_AnalogSensitivity = %d\r\n",
	                c->enabled, c->start_section, c->view, c->effects, c->bg_detail,
	                c->anim, c->autoscan, c->artwork, c->recent_count,
	                c->legacy_theme, c->intro_done, c->software_clock, c->sound, c->sound_vol, c->custom_sounds, c->bios_sounds,
	                c->bgm, c->bgm_vol, c->app_filter, c->files_mode,
	                c->home_shortcuts, c->icon_backing, c->disabled_tabs & DASH_TAB_MASK, c->show_unavailable_devices, c->dev_auto,
	                c->mmce_backup_keep, c->mmce_backup_format, c->mmce_backup_saves,
	                c->igr_auto_backup, c->igr_cloud_sync, c->igr_backup_path,
	                c->igr_after, c->igr_after_path, c->temp_fahrenheit, c->clock_zone, c->clock_summer, c->rumble,
	                c->analog_sensitivity);
	for (i = 0; i < c->nscan && len < cap - DASH_PATH_MAX - 16; i++)
		len += snprintf(buf + len, cap - len, "Dash_Scan = %s\r\n", c->scan[i]);
	/* theme: preset name, plus a full snapshot once customised */
	len += dashThemeStoreWrite(buf + len, cap - len);
	*out_len = len;
	return buf;
}

static char *buildSettings(int *out_len)
{
	return dashStoreSettingsText(&persisted, out_len);
}

static char *buildLists(int *out_len)
{
	char *buf;
	int len = 0, i;
	const int cap = 256 + (DASH_MAX_FAV * 2 + DASH_MAX_RECENT + nhidden) * (DASH_PATH_MAX + 16);

	buf = (char *)malloc(cap);
	if (buf == NULL)
		return NULL;
	len += snprintf(buf + len, cap - len, "# Launchstation dashboard: favorites, pinned and recent apps\r\n");
	for (i = 0; i < dashLists.npin; i++)
		len += snprintf(buf + len, cap - len, "Pinned = %s\r\n", dashLists.pin[i]);
	for (i = 0; i < dashLists.nfav; i++)
		len += snprintf(buf + len, cap - len, "Favorite = %s\r\n", dashLists.fav[i]);
	for (i = 0; i < dashLists.nrecent; i++)
		len += snprintf(buf + len, cap - len, "Recent = %s\r\n", dashLists.recent[i]);
	for (i = 0; i < nhidden; i++)
		len += snprintf(buf + len, cap - len, "Hidden = %s\r\n", hidden_apps[i]);
	*out_len = len;
	return buf;
}

static void saveRun(void *arg)
{
	SaveJob *j = (SaveJob *)arg;

	j->ret = dashWriteFile(j->path, j->buf, j->len);
	if (j->ret == 0 && j->kind == SAVE_SETTINGS)
		configStampMcFolderIcon();
}

static void saveDone(void *arg)
{
	static const char *const what[SAVE_KINDS] = {"Dashboard settings", "Favorites", "Application list"};
	SaveJob *j = (SaveJob *)arg;

	save_inflight[j->kind] = 0;
	save_failed[j->kind] = (j->ret != 0);
	if (j->ret == 0) {
		save_error_shown[j->kind] = 0;
		if (j->kind == SAVE_SETTINGS)
			store_loaded = 1;
	} else if (!save_error_shown[j->kind]) {
		char msg[96];
		/* once per failure streak; the next change retries */
		save_error_shown[j->kind] = 1;
		snprintf(msg, sizeof(msg), "%s could not be saved to %s", what[j->kind], store_dir);
		dashToast(DASH_TOAST_ERROR, msg);
	}
	free(j->buf);
	free(j);
}

static void submitSave(int kind)
{
	static const char *const files[SAVE_KINDS] = {"DASHBOARD.CNF", "DASHAPPS.CNF", "DASHLIB.CNF"};
	static const char *const labels[SAVE_KINDS] = {"Saving settings", "Saving favorites", "Updating library"};
	SaveJob *j;

	j = (SaveJob *)malloc(sizeof(SaveJob));
	if (j == NULL)
		return;
	memset(j, 0, sizeof(*j));
	j->kind = kind;
	if (dashStoreBuildPath(j->path, sizeof(j->path), files[kind]) < 0) {
		free(j);
		save_dirty[kind] = 0;
		save_failed[kind] = 1;
		return;
	}
	if (kind == SAVE_SETTINGS)
		j->buf = buildSettings(&j->len);
	else if (kind == SAVE_LISTS)
		j->buf = buildLists(&j->len);
	else
		j->buf = dashLibBuildCache(&j->len);
	if (j->buf == NULL) {
		free(j);
		return;
	}
	save_dirty[kind] = 0;
	save_inflight[kind] = 1;
	if (dashWorkerSubmit(labels[kind], DASH_JOB_SAVE | DASH_JOB_VISIBLE, saveRun, saveDone, j) < 0) {
		save_dirty[kind] = 1;
		save_inflight[kind] = 0;
		free(j->buf);
		free(j);
	}
}

void dashStoreFlush(int force)
{
	int k;

	if (!force && dashInputIdleMs() < 700)
		return;
	for (k = 0; k < SAVE_KINDS; k++)
		if (save_dirty[k] && !save_inflight[k])
			submitSave(k);
}

int dashStoreFlushWait(const char *title)
{
	dashStoreFlush(1);
	if (!dashWorkerAwaitAll(title))
		return 0;
	/* changes that arrived while an earlier save of the same file ran */
	if (save_dirty[SAVE_SETTINGS] || save_dirty[SAVE_LISTS] || save_dirty[SAVE_CACHE]) {
		dashStoreFlush(1);
		return dashWorkerAwaitAll(title);
	}
	return 1;
}

int dashStoreSaveSettings(void)
{
	/* Checkpoint only on an explicit settings save, never write every tick.
	 * The running clock keeps its sub-second phase (#198). */
	if (dashCfg.software_clock[0])
		menuTitleSoftwareClockCheckpoint(dashCfg.software_clock, sizeof(dashCfg.software_clock));
	persisted = dashCfg;
	save_dirty[SAVE_SETTINGS] = 1;
	return 0;
}

void dashStoreSaveTheme(void)
{
	save_dirty[SAVE_SETTINGS] = 1;
}

const DashSettings *dashStorePersisted(void)
{
	return &persisted;
}

/* DASHBOARD.CNF: a write is queued or running */
int dashStoreSettingsPending(void)
{
	return save_dirty[SAVE_SETTINGS] || save_inflight[SAVE_SETTINGS];
}

/* DASHBOARD.CNF: the last write failed and nothing newer is on its way */
int dashStoreSettingsFailed(void)
{
	return save_failed[SAVE_SETTINGS] && !dashStoreSettingsPending();
}

int dashStoreSaveLists(void)
{
	save_dirty[SAVE_LISTS] = 1;
	return 0;
}

void dashStoreSaveCache(void)
{
	save_dirty[SAVE_CACHE] = 1;
}

//--------------------------------------------------------------
// Favorites / pins / recents
//--------------------------------------------------------------
static int listFind(char list[][DASH_PATH_MAX], int n, const char *path)
{
	int i;

	for (i = 0; i < n; i++)
		if (!stricmp(list[i], path))
			return i;
	return -1;
}

int dashStoreIsHidden(const char *path)
{
	int i;
	if (path == NULL)
		return 0;
	for (i = 0; i < nhidden; i++)
		if (!stricmp(hidden_apps[i], path))
			return 1;
	return 0;
}

static int setHidden(const char *path, int hidden)
{
	int i;
	size_t len;
	if (path == NULL || path[0] == '\0' || (len = strlen(path)) >= DASH_PATH_MAX)
		return -1;
	for (i = 0; i < nhidden; i++)
		if (!stricmp(hidden_apps[i], path))
			break;
	if (hidden) {
		char *copy;
		if (i < nhidden)
			return 0;
		if (nhidden >= DASH_MAX_APPS || (copy = malloc(len + 1)) == NULL)
			return -1;
		memcpy(copy, path, len + 1);
		hidden_apps[nhidden++] = copy;
	} else {
		if (i == nhidden)
			return 0;
		free(hidden_apps[i]);
		memmove(hidden_apps + i, hidden_apps + i + 1, (nhidden - i - 1) * sizeof(*hidden_apps));
		hidden_apps[--nhidden] = NULL;
	}
	return 1;
}

int dashStoreSetHidden(const char *path, int hidden)
{
	int ret = setHidden(path, hidden);
	if (ret > 0)
		dashStoreSaveLists();
	return ret;
}

static void listRemoveAt(char list[][DASH_PATH_MAX], int *n, int idx)
{
	int i;

	if (idx < 0 || idx >= *n)
		return;
	for (i = idx; i < *n - 1; i++)
		memcpy(list[i], list[i + 1], DASH_PATH_MAX);
	(*n)--;
}

int dashStoreIsFavorite(const char *path)
{
	return listFind(dashLists.fav, dashLists.nfav, path) >= 0;
}

int dashStoreIsPinned(const char *path)
{
	return listFind(dashLists.pin, dashLists.npin, path) >= 0;
}

int dashStoreToggleFavorite(const char *path)
{
	int idx = listFind(dashLists.fav, dashLists.nfav, path);

	if (idx >= 0)
		listRemoveAt(dashLists.fav, &dashLists.nfav, idx);
	else if (dashLists.nfav < DASH_MAX_FAV && strlen(path) < DASH_PATH_MAX)
		dashStrCopy(dashLists.fav[dashLists.nfav++], path, DASH_PATH_MAX);
	else
		return -1;
	dashStoreSaveLists();
	return idx < 0;
}

int dashStoreTogglePinned(const char *path)
{
	int idx = listFind(dashLists.pin, dashLists.npin, path);

	if (idx >= 0)
		listRemoveAt(dashLists.pin, &dashLists.npin, idx);
	else if (dashLists.npin < DASH_MAX_FAV && strlen(path) < DASH_PATH_MAX)
		dashStrCopy(dashLists.pin[dashLists.npin++], path, DASH_PATH_MAX);
	else
		return -1;
	dashStoreSaveLists();
	return idx < 0;
}

void dashStoreRemoveEverywhere(const char *path)
{
	listRemoveAt(dashLists.fav, &dashLists.nfav, listFind(dashLists.fav, dashLists.nfav, path));
	listRemoveAt(dashLists.pin, &dashLists.npin, listFind(dashLists.pin, dashLists.npin, path));
	listRemoveAt(dashLists.recent, &dashLists.nrecent, listFind(dashLists.recent, dashLists.nrecent, path));
	dashStoreSaveLists();
}

void dashStorePushRecent(const char *path)
{
	int idx, i;

	/* Game images are launched through the application path but are not
	 * applications; keep them out of Recent (and its shared list save). The disc entry (cdrom0:/DISC)
	 * is the same: relaunching it from Recent loses its per-disc pad settings and, with RiptOPL off,
	 * would fall through to ExecuteMainAction, so it is filtered here with the game images. */
	if (path == NULL || strlen(path) >= DASH_PATH_MAX ||
	    !strcmp(path, "cdrom0:/DISC") ||
	    genCmpFileExt(path, "BIN") || genCmpFileExt(path, "CUE") ||
	    genCmpFileExt(path, "VCD") || genCmpFileExt(path, "ISO"))
		return;
	idx = listFind(dashLists.recent, dashLists.nrecent, path);
	/* Already the newest entry: nothing changes, so no list save holds the
	 * launch up, unless the last list save failed and is still owed. */
	if (idx == 0 && !save_failed[SAVE_LISTS])
		return;
	if (idx < 0) {
		idx = (dashLists.nrecent < DASH_MAX_RECENT) ? dashLists.nrecent++ : DASH_MAX_RECENT - 1;
	}
	for (i = idx; i > 0; i--)
		memcpy(dashLists.recent[i], dashLists.recent[i - 1], DASH_PATH_MAX);
	dashStrCopy(dashLists.recent[0], path, DASH_PATH_MAX);
	dashStoreSaveLists();
}

void dashStoreClearRecent(void)
{
	dashLists.nrecent = 0;
	dashStoreSaveLists();
}
//--------------------------------------------------------------
//End of file: dash_store.c
//--------------------------------------------------------------
