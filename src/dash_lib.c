//--------------------------------------------------------------
//File name:   dash_lib.c
//Dashboard application (ELF) library.
//
//Discovery never walks whole filesystems. Only the configured scan
//locations are listed (default mc:/APPS, mc:/BOOT, mass:/APPS, mass:/BOOT),
//each to a depth of one sub-folder (APPS/<folder>/*.ELF). Directory listing
//goes through the FileBrowser's getDir(), so every device, partition mount
//and driver quirk handled there is handled here too. Results are cached in
//DASHLIB.CNF and shown instantly on the next boot.
//
//Optional metadata sidecars (plain "key = value" text, all keys optional):
//  <dir>/<ELFNAME>.cfg   e.g. OPNPS2LD.cfg next to OPNPS2LD.ELF
//  <dir>/title.cfg       OPL application format (title=..., boot=...)
//Keys: title (or name), description, author, version, category,
//      cover/art, arg (repeatable, one argument per line), pinned.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "filer_shared.h"
#include "main_startup.h"
#include "init.h"

DashApp *dashApps;
int dashAppCount;

static int lib_ready;

typedef struct
{
	const char *key;
	const char *name;
} KnownName;

/* Friendly names for well-known PS2 homebrew executables. */
static const KnownName known_names[] = {
    {"OPNPS2LD", "Open PS2 Loader"},
    {"OPL", "Open PS2 Loader"},
    {"ULE", "uLaunchELF"},
    {"WLE", "wLaunchELF"},
    {"WLAUNCHELF", "wLaunchELF"},
    {"ULAUNCHELF", "uLaunchELF"},
    {"ESR", "ESR"},
    {"SMS", "Simple Media System"},
    {"NHDDL", "NHDDL"},
    {"NEUTRINO", "Neutrino"},
    {"HDLDUMP", "HDL Dump"},
    {"HDLGAMEINSTALLER", "HDL Game Installer"},
    {"GSM", "GS Mode Selector"},
    {"PS2ESDL", "PS2ESDL"},
    {"FMCB", "Free McBoot"},
    {"FREEMCBOOT", "Free McBoot"},
    {"FMCBCFG", "FMCB Configurator"},
    {"OSDMENU", "OSDMenu"},
    {"PS2LINK", "PS2Link"},
    {"RETROARCH", "RetroArch"},
    {"PICODRIVE", "PicoDrive"},
    {"INFOGB", "InfoGB"},
    {"FCEUMM", "FCEUmm"},
    {"SNES9X", "Snes9x"},
    {"SNESSTATION", "SNES Station"},
    {"PS2DOOM", "PS2 Doom"},
    {"LUNA", "LUNA"},
    {"XEB", "XEB+"},
    {"CHEATDEVICE", "Cheat Device"},
    {"POPSTARTER", "POPStarter"},
    {"PS2BBL", "PS2BBL"},
    {"KELFBINDER", "KELFBinder"},
    {"MCTOOLS", "Memory Card Tools"},
    {"HDDCHECKER", "HDD Checker"},
    {"PS2IDENT", "PS2Ident"},
    {"SYSTEMINFO", "System Info"},
    {NULL, NULL}};

/* File names too generic to be shown; the parent folder name is used. */
static const char *const generic_names[] = {
    "BOOT", "MAIN", "EXECUTE", "RUN", "START", "APP", "LAUNCHER", "ELF", "PROGRAM", "GAME", NULL};

//--------------------------------------------------------------
// Naming
//--------------------------------------------------------------
static void upperCopy(char *dst, const char *src, int n)
{
	int i;

	for (i = 0; i < n - 1 && src[i]; i++)
		dst[i] = (src[i] >= 'a' && src[i] <= 'z') ? src[i] - 32 : src[i];
	dst[i] = '\0';
}

static void cleanName(char *s)
{
	char *p;
	int i;

	/* OPL application folders are often "APP_<name>" */
	if (!strncmp(s, "APP_", 4) || !strncmp(s, "app_", 4))
		memmove(s, s + 4, strlen(s + 4) + 1);
	for (p = s; *p; p++)
		if (*p == '_')
			*p = ' ';
	i = strlen(s);
	while (i > 0 && s[i - 1] == ' ')
		s[--i] = '\0';
}

void dashLibPrettyName(const char *path, char *out, int out_size)
{
	char base[DASH_PATH_MAX], folder[DASH_PATH_MAX], up[DASH_PATH_MAX];
	const char *slash, *name;
	char *dot;
	int i, generic = 0;

	slash = strrchr(path, '/');
	name = slash ? slash + 1 : path;
	if (!slash) {
		const char *colon = strchr(path, ':');
		name = colon ? colon + 1 : path;
	}
	dashStrCopy(base, name, sizeof(base));
	dot = strrchr(base, '.');
	if (dot != NULL)
		*dot = '\0';

	folder[0] = '\0';
	if (slash != NULL && slash > path) {
		const char *p = slash - 1;
		while (p > path && *p != '/' && *p != ':')
			p--;
		if (*p == '/' || *p == ':')
			p++;
		i = (int)(slash - p);
		if (i > 0 && i < (int)sizeof(folder)) {
			memcpy(folder, p, i);
			folder[i] = '\0';
		}
	}

	upperCopy(up, base, sizeof(up));
	for (i = 0; generic_names[i]; i++)
		if (!strcmp(up, generic_names[i]))
			generic = 1;
	if (generic && folder[0] && stricmp(folder, "APPS") && stricmp(folder, "BOOT"))
		dashStrCopy(base, folder, sizeof(base));

	upperCopy(up, base, sizeof(up));
	for (i = 0; known_names[i].key; i++) {
		if (!strcmp(up, known_names[i].key) ||
		    (!strncmp(up, known_names[i].key, strlen(known_names[i].key)) && up[strlen(known_names[i].key)] >= '0' &&
		     up[strlen(known_names[i].key)] <= '9' && strlen(known_names[i].key) > 3)) {
			dashStrCopy(out, known_names[i].name, out_size);
			return;
		}
	}
	cleanName(base);
	dashStrCopy(out, base[0] ? base : name, out_size);
}

static u16 hashHue(const char *s)
{
	u32 h = 5381;

	while (*s)
		h = ((h << 5) + h) ^ (u8)(*s++);
	return (u16)(h % 360);
}

void dashLibDeviceLabel(const char *path, char *out, int out_size)
{
	/* Same wording as the Files tab: device name plus physical slot (#141). */
	if (!strncmp(path, "mc0", 3))
		dashStrCopy(out, "mc0 (Slot 1)", out_size);
	else if (!strncmp(path, "mc1", 3))
		dashStrCopy(out, "mc1 (Slot 2)", out_size);
	else if (!strncmp(path, "mc:", 3))
		dashStrCopy(out, "Memory Card", out_size);
	else if (!strncmp(path, "mass", 4) || !strncmp(path, "usb", 3))
		dashStrCopy(out, "MASS Storage", out_size);
	else if (!strncmp(path, "hdd", 3)) {
		char part[40];
		const char *p = strchr(path, '/');
		int i = 0;

		if (p != NULL) {
			p++;
			while (*p && *p != '/' && i < (int)sizeof(part) - 1)
				part[i++] = *p++;
		}
		part[i] = '\0';
		if (i > 0)
			snprintf(out, out_size, "Internal HDD: %s", part);
		else
			dashStrCopy(out, "Internal HDD", out_size);
	} else if (!strncmp(path, "mmce", 4))
		snprintf(out, out_size, "MMCE Slot %c", (path[4] == '1') ? '2' : '1');
	else if (!strncmp(path, "mx4sio", 6))
		dashStrCopy(out, "MX4SIO SD Card Slot 2", out_size);
	else if (!strncmp(path, "ilink", 5))
		dashStrCopy(out, "iLink / FireWire", out_size);
	else if (!strncmp(path, "ata", 3))
		dashStrCopy(out, "exFAT HDD", out_size);
	else if (isPcCardCfPath(path))
		dashStrCopy(out, "PC CARD CF", out_size);
	else if (!strncmp(path, "cdfs", 4) || !strncmp(path, "cdrom", 5))
		dashStrCopy(out, "Disc", out_size);
	else if (!strncmp(path, "udpfs", 5))
		dashStrCopy(out, "Network (UDPFS)", out_size);
#ifdef SMB
	else if (smbPathKind(path) == SMB_PATH_V1)
		dashStrCopy(out, "Network (SMB1)", out_size);
	else if (smbPathKind(path) == SMB_PATH_V2)
		dashStrCopy(out, "Network (SMB)", out_size);
	else if (smbPathKind(path) == SMB_PATH_NFS)
		dashStrCopy(out, "Network (NFS)", out_size);
#endif
	else if (!strncmp(path, "host", 4))
		dashStrCopy(out, "Network Host", out_size);
	else if (!strncmp(path, "xfrom", 5))
		dashStrCopy(out, "PSX Flash", out_size);
	else if (!strncmp(path, "dvr_hdd", 7))
		dashStrCopy(out, "PSX DVR HDD", out_size);
	else if (!strncmp(path, "vmc", 3))
		dashStrCopy(out, "Virtual MC", out_size);
	else if (!strncmp(path, "rom", 3))
		dashStrCopy(out, "System ROM", out_size);
	else
		dashStrCopy(out, "Storage", out_size);
}

int dashLibDeviceIcon(const char *path)
{
	if (!strncmp(path, "mc", 2) || !strncmp(path, "vmc", 3))
		return DI_MC;
	if (!strncmp(path, "mass", 4) || !strncmp(path, "usb", 3))
		return DI_USB;
	if (!strncmp(path, "hdd", 3) || !strncmp(path, "ata", 3) || !strncmp(path, "dvr_hdd", 7))
		return DI_HDD;
	if (!strncmp(path, "mmce", 4) || !strncmp(path, "mx4sio", 6))
		return DI_MICROSD;
	if (isPcCardCfPath(path))
		return DI_COMPACTFLASH;
	if (!strncmp(path, "ilink", 5))
		return DI_HDD;
	if (!strncmp(path, "cdfs", 4) || !strncmp(path, "cdrom", 5))
		return DI_DISC;
	if (!strncmp(path, "udpfs", 5) || !strncmp(path, "host", 4))
		return DI_SHARE;
#ifdef SMB
	if (smbPathKind(path) != SMB_PATH_NONE)
		return DI_SHARE;
#endif
	if (!strncmp(path, "xfrom", 5) || !strncmp(path, "rom", 3))
		return DI_CHIP;
	return DI_FOLDER;
}

//--------------------------------------------------------------
// Metadata
//--------------------------------------------------------------
typedef struct
{
	DashApp *app;
	const char *elf_name;
	int opl_style;
	int boot_mismatch;
	char *args;
	int args_size;
	int args_len;
	int nargs;
} MetaCtx;

static void sanitizeField(char *s)
{
	for (; *s; s++)
		if (*s == '|' || *s == '\t')
			*s = ' ';
}

static int metaKv(const char *key, char *value, void *user)
{
	MetaCtx *m = (MetaCtx *)user;
	DashApp *a = m->app;

	/* OPL title.cfg keys are case-sensitive: lowercase "title" and "boot".
	 * Some packages also contain a separate "Title" description field; do
	 * not let that replace the program name. Dedicated wLE sidecars remain
	 * case-insensitive for backward compatibility. */
	if (m->opl_style && !strcmp(key, "boot")) {
		if (m->elf_name && value[0] && stricmp(value, m->elf_name))
			m->boot_mismatch = 1;
		return 0;
	}
	if (a != NULL) {
		sanitizeField(value);
		if ((m->opl_style && !strcmp(key, "title")) ||
		    (!m->opl_style && (!stricmp(key, "title") || !stricmp(key, "name")))) {
			if (value[0])
				dashStrCopy(a->title, value, sizeof(a->title));
		} else if (!stricmp(key, "description") || !stricmp(key, "desc"))
			dashStrCopy(a->desc, value, sizeof(a->desc));
		else if (!stricmp(key, "author") || !stricmp(key, "developer"))
			dashStrCopy(a->author, value, sizeof(a->author));
		else if (!stricmp(key, "version"))
			dashStrCopy(a->version, value, sizeof(a->version));
		else if (!stricmp(key, "category") || !stricmp(key, "genre"))
			dashStrCopy(a->category, value, sizeof(a->category));
		else if (!stricmp(key, "cover") || !stricmp(key, "art") || !stricmp(key, "icon")) {
			if (value[0] && a->art_state != DASH_ART_FOUND) {
				/* relative paths resolve against the ELF folder */
				if (strchr(value, ':') == NULL) {
					char dir[DASH_PATH_MAX];
					const char *slash = strrchr(a->path, '/');
					int n = slash ? (int)(slash - a->path) + 1 : 0;
					if (n > 0 && n < (int)sizeof(dir)) {
						memcpy(dir, a->path, n);
						dir[n] = '\0';
						snprintf(a->art, sizeof(a->art), "%s%s", dir, value);
					}
				} else
					dashStrCopy(a->art, value, sizeof(a->art));
				a->art_state = DASH_ART_UNKNOWN; /* verified by the art loader */
			}
		} else if (!stricmp(key, "pinned") || !stricmp(key, "favorite")) {
			if (atoi(value))
				a->flags |= DASH_APP_META_PIN;
		} else if (!stricmp(key, "arg") || !stricmp(key, "args"))
			a->flags |= DASH_APP_HAS_ARGS;
	}
	if (m->args != NULL && (!stricmp(key, "arg") || !stricmp(key, "args")) && value[0]) {
		int len = strlen(value);
		if (m->args_len + len + 2 < m->args_size) {
			memcpy(m->args + m->args_len, value, len);
			m->args_len += len;
			m->args[m->args_len++] = '\n';
			m->args[m->args_len] = '\0';
			m->nargs++;
		}
	}
	return 0;
}

static void splitPath(const char *path, char *dir, int dir_size, char *file, int file_size, char *base, int base_size)
{
	const char *slash = strrchr(path, '/');
	const char *name;
	char *dot;
	int n;

	if (slash == NULL)
		slash = strrchr(path, ':'); /* "host:APP.ELF" has no slash */
	name = slash ? slash + 1 : path;
	n = (int)(name - path);
	if (n >= dir_size)
		n = dir_size - 1;
	memcpy(dir, path, n);
	dir[n] = '\0';
	dashStrCopy(file, name, file_size);
	dashStrCopy(base, name, base_size);
	dot = strrchr(base, '.');
	if (dot != NULL)
		*dot = '\0';
}

int dashLibMetadataPath(const DashApp *app, char *out, int out_size)
{
	char dir[DASH_PATH_MAX], file[DASH_PATH_MAX], base[DASH_PATH_MAX];

	splitPath(app->path, dir, sizeof(dir), file, sizeof(file), base, sizeof(base));
	return snprintf(out, out_size, "%stitle.cfg", dir) < out_size ? 0 : -1;
}

/* Reads sidecar metadata into app (and optionally args). Returns number of
 * metadata files found. */
static int readMetadata(DashApp *app, char *args, int args_size, int *nargs)
{
	char dir[DASH_PATH_MAX], file[DASH_PATH_MAX], base[DASH_PATH_MAX];
	char path[MAX_PATH];
	char *text;
	int len, found = 0;
	MetaCtx ctx;

	splitPath(app->path, dir, sizeof(dir), file, sizeof(file), base, sizeof(base));
	memset(&ctx, 0, sizeof(ctx));
	ctx.app = app;
	ctx.elf_name = file;
	ctx.args = args;
	ctx.args_size = args_size;
	if (args != NULL && args_size > 0)
		args[0] = '\0';

	/* OPL-style title.cfg first, so a dedicated sidecar can override it. */
	snprintf(path, sizeof(path), "%stitle.cfg", dir);
	text = dashLoadTextFile(path, 16 * 1024, &len);
	if (text != NULL) {
		MetaCtx pc;

		/* Check boot= first so a folder-level title.cfg for another ELF is
		 * not applied to this one. */
		memset(&pc, 0, sizeof(pc));
		pc.elf_name = file;
		pc.opl_style = 1;
		{
			char *copy = strdup(text);
			if (copy != NULL) {
				dashKvParse(copy, metaKv, &pc);
				free(copy);
			}
		}
		if (!pc.boot_mismatch) {
			ctx.opl_style = 1;
			dashKvParse(text, metaKv, &ctx);
			found++;
		}
		free(text);
	}

	snprintf(path, sizeof(path), "%s%s.cfg", dir, base);
	text = dashLoadTextFile(path, 16 * 1024, &len);
	if (text != NULL) {
		ctx.opl_style = 0;
		dashKvParse(text, metaKv, &ctx);
		free(text);
		found++;
	}
	if (found)
		app->flags |= DASH_APP_HAS_META;
	if (nargs != NULL)
		*nargs = ctx.nargs;
	return found;
}

int dashLibLoadArgs(const DashApp *app, char *buf, int buf_size)
{
	DashApp tmp;
	int nargs = 0;

	memcpy(&tmp, app, sizeof(tmp));
	readMetadata(&tmp, buf, buf_size, &nargs);
	return nargs;
}

//--------------------------------------------------------------
// Library management
//--------------------------------------------------------------
void dashLibMakeTransient(DashApp *app, const char *path)
{
	memset(app, 0, sizeof(*app));
	dashStrCopy(app->path, path, sizeof(app->path));
	dashLibPrettyName(path, app->title, sizeof(app->title));
	app->hue = hashHue(path);
	app->flags = DASH_APP_TRANSIENT;
	app->art_state = DASH_ART_UNKNOWN;
}

DashApp *dashLibFind(const char *path)
{
	int i;

	for (i = 0; i < dashAppCount; i++)
		if (!stricmp(dashApps[i].path, path))
			return &dashApps[i];
	return NULL;
}

int dashLibIndexOf(const DashApp *app)
{
	if (app == NULL || app < dashApps || app >= dashApps + dashAppCount)
		return -1;
	return (int)(app - dashApps);
}

DashApp *dashLibResolve(const char *path, DashApp *transient)
{
	DashApp *a = dashLibFind(path);

	if (a != NULL)
		return a;
	if (transient != NULL) {
		dashLibMakeTransient(transient, path);
		return transient;
	}
	return NULL;
}

static int titleCmp(const void *pa, const void *pb)
{
	const DashApp *a = (const DashApp *)pa, *b = (const DashApp *)pb;
	int c = stricmp(a->title, b->title);

	return c ? c : stricmp(a->path, b->path);
}

void dashLibInit(void)
{
	if (lib_ready)
		return;
	dashApps = (DashApp *)malloc(sizeof(DashApp) * DASH_MAX_APPS);
	dashAppCount = 0;
	lib_ready = (dashApps != NULL);
}

void dashLibShutdown(void)
{
}

void dashLibRefreshApp(DashApp *a)
{
	a->title[0] = a->desc[0] = a->author[0] = a->version[0] = a->category[0] = '\0';
	a->flags &= ~(DASH_APP_HAS_META | DASH_APP_HAS_ARGS | DASH_APP_META_PIN | DASH_APP_MISSING);
	a->art[0] = '\0';
	a->art_state = DASH_ART_UNKNOWN;
	dashLibPrettyName(a->path, a->title, sizeof(a->title));
	readMetadata(a, NULL, 0, NULL);
	dashArtForget(a);
	dashLibSaveCache();
}

int dashLibRemove(int index)
{
	if (index < 0 || index >= dashAppCount)
		return -1;
	dashArtForget(&dashApps[index]);
	memmove(&dashApps[index], &dashApps[index + 1], sizeof(DashApp) * (dashAppCount - index - 1));
	dashAppCount--;
	dashLibSaveCache();
	return 0;
}

//--------------------------------------------------------------
// Cache file
//--------------------------------------------------------------
static int nextField(char **p, char *out, int out_size)
{
	char *s = *p, *e;
	int n;

	if (s == NULL)
		return 0;
	e = strchr(s, '|');
	n = e ? (int)(e - s) : (int)strlen(s);
	if (n >= out_size)
		n = out_size - 1;
	memcpy(out, s, n);
	out[n] = '\0';
	*p = e ? e + 1 : NULL;
	return 1;
}

/* Old scan roots and saved applications may omit the slash after usb0:.
 * mass: is also the first USB volume; numbered mass mounts have their own meanings. */
int dashAppNormalizeUsbPath(char *path, size_t cap)
{
	if (strncasecmp(path, "usb0:", 5) && strncasecmp(path, "mass:", 5))
		return 1;
	if (path[5] != '/') {
		size_t len = strlen(path);
		if (len + 1 >= cap)
			return 0;
		memmove(path + 6, path + 5, len - 4);
		path[5] = '/';
	}
	memcpy(path, "usb0:", 5);
	return 1;
}

static int cacheKv(const char *key, char *value, void *user)
{
	char num[16];
	DashApp *a;
	char *p = value;

	(void)user;
	if (stricmp(key, "App") || dashAppCount >= DASH_MAX_APPS)
		return 0;
	a = &dashApps[dashAppCount];
	memset(a, 0, sizeof(*a));
	nextField(&p, a->path, sizeof(a->path));
	if (a->path[0] == '\0' || strchr(a->path, ':') == NULL ||
	    !dashAppNormalizeUsbPath(a->path, sizeof(a->path)) || dashLibFind(a->path) != NULL)
		return 0;
	nextField(&p, a->title, sizeof(a->title));
	nextField(&p, a->author, sizeof(a->author));
	nextField(&p, a->version, sizeof(a->version));
	nextField(&p, a->category, sizeof(a->category));
	nextField(&p, num, sizeof(num));
	a->flags = (u8)(atoi(num) & (DASH_APP_HAS_META | DASH_APP_HAS_ARGS | DASH_APP_META_PIN));
	nextField(&p, num, sizeof(num));
	a->art_state = (u8)atoi(num);
	if (a->art_state > DASH_ART_NONE)
		a->art_state = DASH_ART_UNKNOWN;
	nextField(&p, a->art, sizeof(a->art));
	if (a->art_state == DASH_ART_FOUND && a->art[0] == '\0')
		a->art_state = DASH_ART_UNKNOWN;
	nextField(&p, a->desc, sizeof(a->desc));
	if (a->title[0] == '\0')
		dashLibPrettyName(a->path, a->title, sizeof(a->title));
	a->hue = hashHue(a->path);
	dashAppCount++;
	return 0;
}

int dashLibLoadCache(void)
{
	char path[MAX_PATH];
	char *text;
	int len;

	if (!lib_ready)
		return -1;
	dashAppCount = 0;
	if (dashStoreBuildPath(path, sizeof(path), "DASHLIB.CNF") < 0)
		return -1;
	text = dashLoadTextFile(path, 512 * 1024, &len);
	if (text == NULL)
		return -1;
	dashKvParse(text, cacheKv, NULL);
	free(text);
	qsort(dashApps, dashAppCount, sizeof(DashApp), titleCmp);
	return dashAppCount;
}

/* The cache is written by the background worker (dash_store.c). */
int dashLibSaveCache(void)
{
	if (!lib_ready)
		return -1;
	dashStoreSaveCache();
	return 0;
}

char *dashLibBuildCache(int *out_len)
{
	char *buf;
	int cap, len = 0, i;

	if (!lib_ready)
		return NULL;
	cap = 128 + dashAppCount * (int)(sizeof(DashApp) + 32);
	buf = (char *)malloc(cap);
	if (buf == NULL)
		return NULL;
	len += snprintf(buf + len, cap - len, "# Launchstation dashboard application cache (safe to delete)\r\n");
	for (i = 0; i < dashAppCount; i++) {
		DashApp *a = &dashApps[i];
		if (a->flags & DASH_APP_TRANSIENT)
			continue;
		len += snprintf(buf + len, cap - len, "App = %s|%s|%s|%s|%s|%d|%d|%s|%s\r\n",
		                a->path, a->title, a->author, a->version, a->category,
		                a->flags & (DASH_APP_HAS_META | DASH_APP_HAS_ARGS | DASH_APP_META_PIN),
		                (a->art_state == DASH_ART_FOUND || a->art_state == DASH_ART_NONE) ? a->art_state : 0,
		                a->art, a->desc);
		if (len >= cap - 1) {
			len = cap - 1;
			break;
		}
	}
	*out_len = len;
	return buf;
}

//--------------------------------------------------------------
// Scanning
//--------------------------------------------------------------
typedef struct
{
	DashApp *old;
	int nold;
	DashApp *fresh;
	int nfresh;
	FILEINFO *files;
	int dirs_done;
	int dirs_total;
} ScanCtx;

#define SCAN_MAX_SUBDIRS 48

static int isElfName(const char *name)
{
	return genCmpFileExt(name, "ELF");
}

static void scanAddElf(ScanCtx *sc, const char *dir, const char *name)
{
	DashApp *a;
	int i;
	char full[MAX_PATH];

	if (sc->nfresh >= DASH_MAX_APPS)
		return;
	if (snprintf(full, sizeof(full), "%s%s", dir, name) >= DASH_PATH_MAX)
		return;
	for (i = 0; i < sc->nfresh; i++)
		if (!stricmp(sc->fresh[i].path, full))
			return;

	a = &sc->fresh[sc->nfresh];
	memset(a, 0, sizeof(*a));
	dashStrCopy(a->path, full, sizeof(a->path));
	/* keep previously resolved artwork across rescans */
	for (i = 0; i < sc->nold; i++) {
		if (!stricmp(sc->old[i].path, full)) {
			if (sc->old[i].art_state == DASH_ART_FOUND) {
				dashStrCopy(a->art, sc->old[i].art, sizeof(a->art));
				a->art_state = DASH_ART_FOUND;
			}
			break;
		}
	}
	dashLibPrettyName(full, a->title, sizeof(a->title));
	a->hue = hashHue(full);
	readMetadata(a, NULL, 0, NULL);
	sc->nfresh++;
}

static int scanDir(ScanCtx *sc, const char *dir, int depth, unsigned int *successful_disk_units)
{
	char subdirs[SCAN_MAX_SUBDIRS][MAX_NAME];
	int nsub = 0, n, i, more = 0;
	char status[DASH_PATH_MAX + 32];

	snprintf(status, sizeof(status), "%s", dir);
	dashWorkerStatus(status, sc->dirs_done, sc->dirs_total);
	n = getDirComplete(dir, sc->files, &more);
	/* A real partition-directory read proves the HDD unit, even at depth 1;
	 * the bare hddN:/ partition index may be cached and proves nothing. */
	if (n >= 0 && !strncmp(dir, "hdd", 3) &&
	    (dir[3] == '0' || dir[3] == '1') && dir[4] == ':' &&
	    dir[5] == '/' && dir[6] != '\0')
		*successful_disk_units |= dir[3] == '1' ? DASH_SCANNED_HDD1 : DASH_SCANNED_HDD0;
	if (depth == 0 && n < 0)
		return 0;
	for (i = 0; i < n && i < MAX_ENTRY - 2; i++) {
		FILEINFO *f = &sc->files[i];

		if (f->name[0] == '\0' || f->name[0] == '.')
			continue;
		if (f->stats.AttrFile & sceMcFileAttrSubdir) {
			if (depth < 1 && nsub < SCAN_MAX_SUBDIRS && strlen(f->name) < MAX_NAME - 2)
				dashStrCopy(subdirs[nsub++], f->name, MAX_NAME);
		} else if (isElfName(f->name))
			scanAddElf(sc, dir, f->name);
	}
	for (i = 0; i < nsub; i++) {
		char sub[MAX_PATH];
		if (snprintf(sub, sizeof(sub), "%s%s/", dir, subdirs[i]) < DASH_PATH_MAX - 16)
			scanDir(sc, sub, depth + 1, successful_disk_units);
	}
	return 1;
}

/* Devices whose driver stack is already running can be listed at boot
 * without side effects. Anything else waits for an explicit scan. */
static int cheapToScan(const char *dir)
{
	if (!strncmp(dir, "mc", 2)) {
#ifdef MX4SIO
		/* A background scan cannot reset the IOP to reclaim slot 2. */
		if (mcPathUnit(dir) >= 0 && MC_UNIT_PORT(mcPathUnit(dir)) == 1 && isPathDeviceStackLoaded("mx4sio:/"))
			return 0;
#endif
		return 1;
	}
	return isPathDeviceStackLoaded(dir);
}

static int prefixMatchNoCase(const char *s, const char *prefix)
{
	while (*prefix) {
		if (wle_ascii_tolower((unsigned char)*s) != wle_ascii_tolower((unsigned char)*prefix))
			return 0;
		s++;
		prefix++;
	}
	return 1;
}

static int dirPrefixMatch(const char *path, char dirs[][DASH_PATH_MAX], int ndirs)
{
	int i;

	for (i = 0; i < ndirs; i++)
		if (prefixMatchNoCase(path, dirs[i]))
			return 1;
	return 0;
}

/* A scan runs on the background worker against a snapshot of the library.
 * Its result waits in `scan_result` until the main loop applies it with
 * dashLibApplyScan(), so screens and dialogs never see the array change
 * under a DashApp pointer they hold. */
typedef struct
{
	char dirs[DASH_MAX_SCAN * 2][DASH_PATH_MAX];
	int ndirs;
	int interactive;
	ScanCtx sc;
	unsigned int successful_disk_units;
	unsigned int iop_generation;
	unsigned int probe_revisions[4];
	int ok;
} ScanJob;

static ScanJob *scan_job;    /* queued or running */
static ScanJob *scan_result; /* finished, not applied yet */
static int scan_again;       /* an interactive scan was requested meanwhile */

static void scanRun(void *arg)
{
	ScanJob *j = (ScanJob *)arg;
	ScanCtx *sc = &j->sc;
	char scanned[DASH_MAX_SCAN * 2][DASH_PATH_MAX];
	int nscanned = 0, i;
	int usb0_is_mass0 = 0, mass0_is_usb = 0;

#ifdef EXFAT
	/* A volume exposed only under its shared mount can still back an old
	 * USB shortcut. Never point one at an ATA, MX4SIO or iLink volume. */
	if (isUsbMassStackLoaded()) {
		int dd = fileXioDopen("usb0:/");
		mass0_is_usb = isUsbStoragePath("mass0:/");
		if (dd >= 0)
			fileXioDclose(dd);
		else
			usb0_is_mass0 = mass0_is_usb;
	}
#endif

	sc->dirs_total = j->ndirs;
	for (i = 0; i < j->ndirs; i++) {
		const char *dir = j->dirs[i];
		char mass_dir[DASH_PATH_MAX];

		sc->dirs_done = i;
		/* never start a driver here: IOP modules are loaded on the UI thread
		 * (dashRescanLibrary does it first for a full refresh) */
		if (!cheapToScan(j->dirs[i]))
			continue;
		/* Probe the card afresh, just like opening it in Files. An early
		 * absence snapshot must not block this scan. If the handshake fails,
		 * leave this root unscanned so its cached entries survive. */
		if (!strncmp(j->dirs[i], "mc", 2) &&
		    filerPrepareMemoryCardRead(j->dirs[i][2] - '0') != 0)
			continue;
		if (usb0_is_mass0 && !strncmp(dir, "usb0:/", 6)) {
			if (snprintf(mass_dir, sizeof(mass_dir), "mass0:%s", dir + 5) >= (int)sizeof(mass_dir))
				continue;
			dir = mass_dir;
		}
		if (scanDir(sc, dir, 0, &j->successful_disk_units)) {
			dashStrCopy(scanned[nscanned++], j->dirs[i], DASH_PATH_MAX);
			/* Record unit evidence locally; the worker must not mutate UI state. */
			/* A bare hddN:/ partition listing may come from a stale APA
			 * cache. Only actual partition-directory reads prove the unit. */
			if (!strncmp(dir, "hdd", 3) && (dir[3] == '0' || dir[3] == '1') &&
			    dir[4] == ':' && dir[5] == '/' && dir[6] != '\0')
				j->successful_disk_units |= dir[3] == '1' ? DASH_SCANNED_HDD1 : DASH_SCANNED_HDD0;
#ifdef EXFAT
			/* ata:/ and ata0:/ name the same unit. */
			if (!strncmp(dir, "ata", 3) &&
			    (dir[3] == ':' || ((dir[3] == '0' || dir[3] == '1') && dir[4] == ':')))
				j->successful_disk_units |= dir[3] == '1' ? DASH_SCANNED_ATA1 : DASH_SCANNED_ATA0;
#endif
		}
	}

	/* Keep cached entries that live on locations we did not look at
	 * (e.g. USB not yet initialised during a boot-time scan). */
	for (i = 0; i < sc->nold && sc->nfresh < DASH_MAX_APPS; i++) {
		DashApp *o = &sc->old[i];
		int k, dup = 0;

		if (o->flags & DASH_APP_TRANSIENT)
			continue;
		/* An entry kept through the mass0: alias is the same USB file as usb0:.
		 * Once usb0: answers again, compare and validate it under that name. */
		if (!usb0_is_mass0 && mass0_is_usb && !strncmp(o->path, "mass0:/", 7)) {
			char usb_path[DASH_PATH_MAX];
			if (snprintf(usb_path, sizeof(usb_path), "usb0:%s", o->path + 6) < (int)sizeof(usb_path))
				dashStrCopy(o->path, usb_path, sizeof(o->path));
		}
		if (dirPrefixMatch(o->path, scanned, nscanned))
			continue;
		/* Also check retained USB applications outside the configured scan
		 * roots. A disconnected volume or a read error is not proof of deletion. */
		int usb0 = !strncmp(o->path, "usb0:/", 6);
		int mass0_alias = usb0_is_mass0 && !strncmp(o->path, "mass0:/", 7);
		if ((usb0 || mass0_alias) && (usb0_is_mass0 || dashDevicePathReady(o->path))) {
			iox_stat_t st;
			char mass_path[DASH_PATH_MAX];
			const char *path = o->path;
			if (usb0 && usb0_is_mass0 && snprintf(mass_path, sizeof(mass_path), "mass0:%s", path + 5) < (int)sizeof(mass_path))
				path = mass_path;
			int status = genGetStat(path, &st);
			if (status == -ENOENT || (status == 0 && FIO_S_ISDIR(st.mode)))
				continue;
			if (status == 0 && path != o->path)
				dashStrCopy(o->path, path, sizeof(o->path));
		}
		for (k = 0; k < sc->nfresh; k++)
			if (!stricmp(sc->fresh[k].path, o->path))
				dup = 1;
		if (!dup)
			sc->fresh[sc->nfresh++] = *o;
	}
	qsort(sc->fresh, sc->nfresh, sizeof(DashApp), titleCmp);
	j->ok = 1;
}

static void scanFree(ScanJob *j)
{
	if (j == NULL)
		return;
	free(j->sc.old);
	free(j->sc.fresh);
	free(j->sc.files);
	free(j);
}

static void scanDone(void *arg)
{
	ScanJob *j = (ScanJob *)arg;

	scan_job = NULL;
	/* the fresh list is applied by the main loop; the big buffers go now */
	free(j->sc.files);
	j->sc.files = NULL;
	free(j->sc.old);
	j->sc.old = NULL;
	scanFree(scan_result); /* an older unapplied result is superseded */
	scan_result = j;
}

int dashLibScanRunning(void)
{
	/* The viewer still has the old index until the main loop applies it. */
	return scan_job != NULL || scan_result != NULL;
}

int dashLibScanStart(int interactive)
{
	ScanJob *j;
	int i;

	if (!lib_ready)
		return -1;
	if (scan_job != NULL) {
		/* one scan at a time; an explicit refresh during a boot scan runs
		 * right after it (the boot scan skips devices that are not started) */
		if (interactive && !scan_job->interactive)
			scan_again = 1;
		return 0;
	}
	j = (ScanJob *)malloc(sizeof(ScanJob));
	if (j == NULL)
		return -1;
	memset(j, 0, sizeof(*j));
	j->interactive = interactive;
	j->iop_generation = getIopResetGeneration();
	dashDevicesSnapshotDiskProbes(j->probe_revisions);
	for (i = 0; i < dashCfg.nscan; i++) {
		char d[DASH_PATH_MAX];
		int len;

		dashStrCopy(d, dashCfg.scan[i], sizeof(d));
		if (!dashAppNormalizeUsbPath(d, sizeof(d)))
			continue;
		len = strlen(d);
		if (len == 0 || len >= DASH_PATH_MAX - 2)
			continue;
		if (d[len - 1] != '/' && d[len - 1] != ':')
			strcat(d, "/");
		if (!strncmp(d, "mc:", 3)) {
			snprintf(j->dirs[j->ndirs++], DASH_PATH_MAX, "mc0:%.*s", DASH_PATH_MAX - 8, d + 3);
			snprintf(j->dirs[j->ndirs++], DASH_PATH_MAX, "mc1:%.*s", DASH_PATH_MAX - 8, d + 3);
		} else
			dashStrCopy(j->dirs[j->ndirs++], d, DASH_PATH_MAX);
	}

	j->sc.fresh = (DashApp *)malloc(sizeof(DashApp) * DASH_MAX_APPS);
	j->sc.files = (FILEINFO *)malloc(sizeof(FILEINFO) * MAX_ENTRY);
	j->sc.old = (DashApp *)malloc(sizeof(DashApp) * (dashAppCount > 0 ? dashAppCount : 1));
	if (j->sc.fresh == NULL || j->sc.files == NULL || j->sc.old == NULL) {
		scanFree(j);
		return -1;
	}
	/* snapshot: the worker never reads the live library */
	memcpy(j->sc.old, dashApps, sizeof(DashApp) * dashAppCount);
	j->sc.nold = dashAppCount;
	scan_job = j;
	if (dashWorkerSubmit(interactive ? "Refreshing applications" : "Looking for applications",
	                     DASH_JOB_SCAN | DASH_JOB_VISIBLE, scanRun, scanDone, j) < 0) {
		scan_job = NULL;
		scanFree(j);
		return -1;
	}
	return 0;
}

int dashLibApplyScan(int *interactive)
{
	ScanJob *j = scan_result;
	int n;

	if (j == NULL)
		return -2;
	scan_result = NULL;
	if (interactive != NULL)
		*interactive = j->interactive;
	if (scan_again) {
		scan_again = 0;
		dashLibScanStart(1);
	}
	if (!j->ok) {
		scanFree(j);
		return -1;
	}
	/* A successful directory read supersedes an earlier failed quick probe,
	 * but never across an IOP reset or for an unscanned cached folder. */
	dashDevicesConfirmScannedDisks(j->successful_disk_units, j->iop_generation,
	                               j->probe_revisions);
	dashArtFlushAll();
	memcpy(dashApps, j->sc.fresh, sizeof(DashApp) * j->sc.nfresh);
	dashAppCount = j->sc.nfresh;
	n = dashAppCount;
	scanFree(j);
	dashLibSaveCache();
	return n;
}
//--------------------------------------------------------------
//End of file: dash_lib.c
//--------------------------------------------------------------
