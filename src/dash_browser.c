//--------------------------------------------------------------
//File name:   dash_browser.c
//Native dashboard File Browser. Replaces the classic getFilePath() browser
//whenever the dashboard opens a folder (FILES, DEVICES, Tools, "Show in
//File Browser").
//
//* Folders are read by the background worker; the list stays usable and
//  a spinner shows while a slow device answers.
//* File operations reuse the proven classic code: copy/paste (also with
//  new names), PSU, delete, rename, new folder, size, title.cfg, VMC
//  mounting, folder icons and folder dates. Their questions and progress
//  use dashboard dialogs (dashClassicUiInstall, filerTimestampUi), so
//  nothing drops to a classic screen. Which operations are offered
//  follows the classic rules (filerMenuEnables).
//--------------------------------------------------------------
#include "dash_internal.h"
#include "hdd_app.h"
#include "filer_size_cache.h"
#include "dash_sound.h"
#include "filer_shared.h"
#include "filer_actions.h"
#include "filer_copy.h"
#include "bdmfs_reserve.h"
#include "mc_card_export.h"
#include "mc_card_write.h"
#include "mc_save_formats.h"
#include "mmce_backup.h"
#include "dash_card_tool.h"
#include "mmce_card_switch.h"
#include "main_title.h"
#include "gui_sort.h"
#include "init.h"

int IsTextEditorFileType(const char *path);

#define FB_ROWS 10
#define FB_ROW_H 25.0f
#define FB_X DASH_SAFE_L
#define FB_Y 100.0f
#define FB_W (DASH_SAFE_R - DASH_SAFE_L)

static struct
{
	char dir[MAX_PATH]; /* "" = devices, setting->Misc = built-in commands */
	FILEINFO *files;    /* listing (sorted), MAX_ENTRY */
	u8 *mark;
	int n, nmarked;
	int loading;
	int gen;
	int sel, top;
	float sel_anim, top_anim;
	char want_sel[MAX_NAME]; /* select this name once the listing arrives */
	DashDevice devs[DASH_MAX_DEVICES];
	int ndevs;
	char msg[MAX_PATH]; /* result text from classic operations */
	u64 free_bytes;     /* free space of this folder's device */
	int free_valid;
	int args_loaded;    /* launch arguments loaded here, not started yet */
	int pad_state[2], pad_request[2]; /* UI-thread DMA snapshot, no recovery RPC */
	unsigned int pad_generation;
	int pad_snapshot_valid;
} fb;

/* View and sort choices last the session, like the classic browser's
 * L1 pop-up (they are the classic file_show / file_sort values). */
static int fb_show = 1; /* 0 names, 1 names + details, 2 titles + details, 3 titles */
static int fbShowsTitles(int mode)
{
	return mode == 2 || mode == 3;
}

static int fbShowsDetails(int mode)
{
	return mode == 1 || mode == 2;
}
enum {
	FB_SORT_STORED = 0,
	FB_SORT_NAME,
	FB_SORT_TITLE,
	FB_SORT_SIZE,
	FB_SORT_DATE,
	FB_SORT_KIND,
	FB_SORT_TYPE,
	FB_SORT_COUNT
};
static int fb_sort = FB_SORT_TYPE;
static int fb_sort_desc;

/* The Files tab reuses the native browser engine, but owns no private frame
 * loop. The modal browser remains available for Tools / launch-key callers. */
static int fb_tab_active;
static char fb_tab_resume[MAX_PATH];
static char fb_tab_selection[MAX_NAME];

/* Async USB reads can finish AFTER the Files tab has been closed and
 * reopened. A per-browser counter is unsafe: resetting it on a tab switch
 * lets old completions consume the new session's count and can poll PAD while
 * fileXio is still active. Keep the count and the final input-rearm flag
 * independent of any browser session (modal or tab). */
static int browser_usb_jobs;
static int browser_usb_input_rearm;

//--------------------------------------------------------------
// Listing
//--------------------------------------------------------------
typedef struct
{
	int gen;
	char path[MAX_PATH];
	FILEINFO *files;
	int n;
	int abandoned;
	int titles; /* read the game titles (saves, PSU files) */
	int quiet_input;
	u64 free_bytes;
	int free_valid;
} FbListJob;

static int isDir(const FILEINFO *f)
{
	return (f->stats.AttrFile & sceMcFileAttrSubdir) != 0;
}

static int isImageFile(const FILEINFO *f)
{
	if (f == NULL || isDir(f))
		return 0;
	return genCmpFileExt(f->name, "PNG") ||
	       genCmpFileExt(f->name, "JPG") ||
	       genCmpFileExt(f->name, "JPEG");
}

static int nextImageIndex(int from, int dir)
{
	int step;

	if (fb.n <= 1)
		return -1;
	for (step = 1; step < fb.n; step++) {
		int idx = (from + dir * step) % fb.n;
		if (idx < 0)
			idx += fb.n;
		if (isImageFile(&fb.files[idx]))
			return idx;
	}
	return -1;
}

static int wrapIndex(int index, int total)
{
	if (total <= 0)
		return 0;
	index %= total;
	if (index < 0)
		index += total;
	return index;
}

static void revealSelection(void)
{
	int total = fb.dir[0] ? fb.n : fb.ndevs;
	fb.top = listCenteredTop(fb.sel, total, FB_ROWS);
	if (fb.sel_anim < fb.top || fb.sel_anim >= fb.top + FB_ROWS)
		fb.sel_anim = (float)fb.sel;
}

/* A page reaches the boundary before a subsequent press wraps. */
static int pageIndex(int selected, int total, int direction)
{
	if (total <= 0)
		return 0;
	if (direction < 0)
		return selected == 0 ? total - 1 : (selected < FB_ROWS ? 0 : selected - FB_ROWS);
	return selected == total - 1 ? 0 : (selected + FB_ROWS >= total ? total - 1 : selected + FB_ROWS);
}

static u64 fbFileBytes(const FILEINFO *f)
{
	return ((u64)f->stats.Reserve2 << 32) | f->stats.FileSizeByte;
}

static u64 fbFileTime(const FILEINFO *f)
{
	return ((u64)f->stats._Modify.Year << 40) |
	       ((u64)f->stats._Modify.Month << 32) |
	       ((u64)f->stats._Modify.Day << 24) |
	       ((u64)f->stats._Modify.Hour << 16) |
	       ((u64)f->stats._Modify.Min << 8) |
	       (u64)f->stats._Modify.Sec;
}

static const char *fbFileKind(const FILEINFO *f)
{
	const char *dot;

	if (isDir(f))
		return "";
	dot = strrchr(f->name, '.');
	return (dot != NULL && dot[1] != '\0') ? dot + 1 : "";
}

/* Keep folders first for navigation. Descending reverses only the ordering
 * inside the folder/file groups, never the groups themselves. */
enum {
	FB_TYPE_FOLDER,
	FB_TYPE_ELF,
	FB_TYPE_TEXT,
	FB_TYPE_OTHER
};

/* Type sorting uses directory attributes and filename extensions only. */
static int fbFileType(const FILEINFO *f)
{
	if (isDir(f))
		return FB_TYPE_FOLDER;
	if (genCmpFileExt(f->name, "ELF") || genCmpFileExt(f->name, "XLF") || genCmpFileExt(f->name, "KELF"))
		return FB_TYPE_ELF;
	if (IsTextEditorFileType(f->name))
		return FB_TYPE_TEXT;
	return FB_TYPE_OTHER;
}

static int fbCompare(const FILEINFO *a, const FILEINFO *b)
{
	int ad = isDir(a), bd = isDir(b), r = 0;
	u64 av, bv;
	const char *as, *bs;

	if (ad != bd)
		return ad ? -1 : 1;
	switch (fb_sort) {
		case FB_SORT_TITLE:
			as = a->title[0] ? (const char *)a->title : a->name;
			bs = b->title[0] ? (const char *)b->title : b->name;
			r = stricmp(as, bs);
			break;
		case FB_SORT_SIZE:
			av = fbFileBytes(a), bv = fbFileBytes(b);
			r = av < bv ? -1 : av > bv ? 1 : 0;
			break;
		case FB_SORT_DATE:
			av = fbFileTime(a), bv = fbFileTime(b);
			r = av < bv ? -1 : av > bv ? 1 : 0;
			break;
		case FB_SORT_KIND:
			r = stricmp(fbFileKind(a), fbFileKind(b));
			break;
		case FB_SORT_TYPE:
			ad = fbFileType(a), bd = fbFileType(b);
			if (ad != bd)
				return ad < bd ? -1 : 1;
			if (ad == FB_TYPE_TEXT || ad == FB_TYPE_OTHER) {
				r = stricmp(fbFileKind(a), fbFileKind(b));
				if (r != 0)
					return r;
			}
			return stricmp(a->name, b->name);
		case FB_SORT_NAME:
		default:
			r = stricmp(a->name, b->name);
			break;
	}
	if (r == 0)
		r = stricmp(a->name, b->name);
	return fb_sort_desc ? -r : r;
}

static void fbSortFiles(FILEINFO *files, int n)
{
	int i;

	for (i = 1; i < n; i++) {
		FILEINFO key = files[i];
		int j = i - 1;
		while (j >= 0 && fbCompare(&key, &files[j]) < 0) {
			files[j + 1] = files[j];
			j--;
		}
		files[j + 1] = key;
	}
}

/* partition lists keep the drive's order, as in the classic browser */
static int isPartitionList(const char *dir)
{
	return (!strncmp(dir, "hdd", 3) && dir[3] >= '0' && dir[3] <= '9' && !strcmp(dir + 4, ":/")) ||
	       !strcmp(dir, "dvr_hdd0:/");
}

static int isUsbBrowsePath(const char *dir)
{
	return dir != NULL && (!strncmp(dir, "usb", 3) || !strncmp(dir, "mass", 4));
}

static void listRun(void *arg)
{
	FbListJob *j = (FbListJob *)arg;
	int i;

	dashWorkerStatus(j->path, 0, 0);
	j->n = getDir(j->path, j->files);
	if (j->n == 0 && mcPathUnit(j->path) >= 0 && !filerDirOpened())
		j->n = -1;
#ifdef DVRP
	if (j->n == 0 && !strncmp(j->path, "dvr_hdd", 7) && !filerDirOpened())
		j->n = -1;
#endif
#ifdef SMB
	if (smbSharesV1Name() != NULL && smbPathKind(j->path) == SMB_PATH_V2 && smbIsRootPath(j->path) &&
	    smbSharesConnectedCount(SMB_PATH_V1) > 0) {
		/* the SMB1 share is a folder of the one SMB device; fullPath opens smbold:/ */
		if (j->n < 0)
			j->n = 0;
		if (j->n < MAX_ENTRY) {
			memset(&j->files[j->n], 0, sizeof(j->files[0]));
			snprintf((char *)j->files[j->n].name, sizeof(j->files[0].name), "%s", smbSharesV1Name());
			j->files[j->n++].stats.AttrFile = sceMcFileAttrSubdir;
		}
	}
#endif
	if (j->titles && j->n > 0)
		filerEnsureElisaFont();
	/* right after the read: for the HDD this asks the partition just mounted */
	j->free_valid = j->n >= 0 ? filerFreeSpace(j->path, &j->free_bytes) : 0;
	for (i = 0; i < j->n; i++) {
		j->files[i].title[0] = '\0';
		if (j->titles && !isPartitionList(j->path)) {
			dashWorkerStatus(j->files[i].name, i, j->n);
			if (filerGetGameTitle(j->path, &j->files[i], j->files[i].title) < 0)
				j->files[i].title[0] = '\0';
		}
	}
}

static void selectName(const char *name)
{
	int i;

	for (i = 0; i < fb.n; i++)
		if (!strcmp(fb.files[i].name, name)) {
			fb.sel = i;
			return;
		}
}

#ifdef SMB
/** Format the actionable reason an SMB device probe or listing failed. */
static void smbStatusMessage(int version, char *out, int out_size)
{
	if (version == SMB_PATH_V2) {
		int v2_cfg = smbSharesKnown(SMB_PATH_V2);
		int v1_cfg = smbSharesKnown(SMB_PATH_V1);

		if (v2_cfg == 0 && v1_cfg > 0) {
			smbStatusMessage(SMB_PATH_V1, out, out_size);
			return;
		}
		if (v2_cfg == 0 && v1_cfg == 0) {
			if (!isSmbDriverLoaded(SMB_PATH_V2) && smbLoadError(SMB_PATH_V2)[0]) {
				dashStrCopy(out, smbLoadError(SMB_PATH_V2), out_size);
				return;
			}
			smbSharesCombinedStatus(out, out_size);
			return;
		}
		if (v1_cfg > 0) {
			if (!isSmbDriverLoaded(SMB_PATH_V2) && smbLoadError(SMB_PATH_V2)[0]) {
				dashStrCopy(out, smbLoadError(SMB_PATH_V2), out_size);
				return;
			}
			if (!isSmbDriverLoaded(SMB_PATH_V1) && smbLoadError(SMB_PATH_V1)[0]) {
				dashStrCopy(out, smbLoadError(SMB_PATH_V1), out_size);
				return;
			}
			if (!isSmbDriverLoaded(SMB_PATH_V2) && !isSmbDriverLoaded(SMB_PATH_V1)) {
				dashStrCopy(out, "SMB driver is not ready; reopen this device to retry.", out_size);
				return;
			}
			smbSharesCombinedStatus(out, out_size);
			return;
		}
	}
	if (!isSmbDriverLoaded(version)) {
		const char *error = smbLoadError(version);

		if (error[0])
			dashStrCopy(out, error, out_size);
		else
			dashStrCopy(out, "SMB driver is not ready; reopen this device to retry.", out_size);
		return;
	}
	smbSharesStatus(version, out, out_size);
}
#endif

/** Finish a folder listing and report SMB or physical-card failures to the user. */
static void openDir(const char *dir, const char *select);

static void listDone(void *arg)
{
	FbListJob *j = (FbListJob *)arg;
	int i, o = 0;

	if (!j->abandoned && j->gen == fb.gen && fb.files != NULL) {
		if (j->n < 0 && mcPathUnit(j->path) >= 0) {
			char card[8];
			snprintf(card, sizeof(card), "mc%c:/", j->path[2]);
			free(j->files);
			free(j);
			openDir("", card);
			dashToast(DASH_TOAST_WARN, "Memory card could not be read. Try opening it again.");
			return;
		}
#ifdef DVRP
		if (j->n < 0 && !strncmp(j->path, "dvr_hdd", 7))
			dashToast(DASH_TOAST_WARN, "PSX DVR HDD could not be read. Try opening it again.");
#endif
		for (i = 0; i < j->n && o < MAX_ENTRY; i++) {
			FILEINFO *f = &j->files[i];
			if (f->name[0] == '\0' || !strcmp(f->name, ".") || !strcmp(f->name, ".."))
				continue;
			fb.files[o++] = *f;
		}
		fb.n = o;
		file_show = fbShowsTitles(fb_show) ? 2 : fb_show;
		/* Shared operations still inspect the legacy globals; native sorting is
		 * broader and handled here. */
		file_sort = (fb_sort == FB_SORT_TITLE) ? 2 : (fb_sort == FB_SORT_DATE) ? 3 : 1;
		if (fb_sort != FB_SORT_STORED && fb.n > 1 && !isPartitionList(j->path))
			fbSortFiles(fb.files, fb.n);
		fb.free_valid = j->free_valid;
		fb.free_bytes = j->free_bytes;
		memset(fb.mark, 0, MAX_ENTRY);
		fb.nmarked = 0;
		fb.loading = 0;
		fb.sel = 0;
		if (fb.want_sel[0])
			selectName(fb.want_sel);
		fb.want_sel[0] = '\0';
		/* Completion can arrive with no new pad input. Restore the viewport
		 * and highlight now, before the first frame of the parent listing. */
		revealSelection();
		fb.sel_anim = (float)fb.sel;
		fb.top_anim = -1.0f;
#ifdef SMB
		/* say why an smb: or smbold: listing is empty or failed */
		if (smb_dir_open_failed && smbPathKind(j->path) != SMB_PATH_NONE) {
			int v = smbPathKind(j->path);
			char why[96];

			smbStatusMessage(v, why, sizeof(why));
			dashToast(DASH_TOAST_WARN, why);
		}
#endif
	}
#ifdef SMB
	smb_dir_open_failed = 0;
#endif
	if (j->quiet_input && browser_usb_jobs > 0) {
		browser_usb_jobs--;
		if (browser_usb_jobs == 0)
			browser_usb_input_rearm = 1;
	}
	free(j->files);
	free(j);
}

static int isMisc(const char *dir)
{
	return setting->Misc[0] && !strcmp(dir, setting->Misc);
}

static void listMisc(void)
{
	const char *cmds[] = {setting->Misc_PS2Disc, setting->Misc_FileBrowser, setting->Misc_PS2Browser,
#ifdef ETH
	                      setting->Misc_PS2Net,
#endif
	                      setting->Misc_PS2PowerOff, setting->Misc_HddManager,
	                      setting->Misc_TextEditor, setting->Misc_Configure, setting->Misc_ShowFont,
	                      setting->Misc_Debug_Info, setting->Misc_About_uLE, setting->Misc_Show_Build_Info,
	                      setting->Misc_OSDSYS, setting->Misc_Exploit_Installer, setting->Misc_Reboot_IOP};
	int misc_len = strlen(setting->Misc);
	unsigned int i;

	fb.n = 0;
	for (i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
		if (strncmp(cmds[i], setting->Misc, misc_len) || cmds[i][misc_len] == '\0')
			continue;
		memset(&fb.files[fb.n], 0, sizeof(FILEINFO));
		dashStrCopy(fb.files[fb.n].name, cmds[i] + misc_len, MAX_NAME);
		fb.n++;
	}
}

static int fb_root_refresh; /* set while dashBrowserRefreshRoot rebuilds the root */

static void openDir(const char *dir, const char *select)
{
	FbListJob *j;
	char usb_dir[8] = "usb0:/";

	/* Match the classic browser: the unnumbered USB root is a request to
	 * discover a drive, not an alias for unit 0. Do this before submitting
	 * the folder read so driver loads and discovery stay on the UI thread. */
	if (!strcmp(dir, "usb:") || !strcmp(dir, "usb:/") ||
	    !strcmp(dir, "mass:") || !strcmp(dir, "mass:/")) {
		int unit;

		if (!dashWorkerAwaitAll("Finishing up"))
			return;
		dashLoadingBegin("Finding USB storage");
		unit = prepareUsbRootBrowse();
		dashLoadingEnd();
		if (unit < 0) {
			dashToast(DASH_TOAST_WARN, "No USB storage device was found");
			if (fb.dir[0] == '\0')
				openDir("", NULL);
			return;
		}
		usb_dir[3] = '0' + unit; /* prepareUsbRootBrowse returns units 0 or 1 */
		dir = usb_dir;
	}

	/* Showing the Devices list: check USB once, so a stick that mounted since
	 * the last look joins it. A rebuild in place (dashBrowserRefreshRoot, which
	 * the check itself calls on a change) does not ask again. */
	if (dir[0] == '\0' && !fb_root_refresh)
		dashDevicesRequestUsbRecheck();

	fb.gen++;
	fb.n = 0;
	fb.nmarked = 0;
	fb.free_valid = 0;
	fb.sel = fb.top = 0;
	fb.sel_anim = 0.0f;
	fb.top_anim = -1.0f;
	fb.want_sel[0] = '\0';
	if (select != NULL)
		dashStrCopy(fb.want_sel, select, sizeof(fb.want_sel));
	dashStrCopy(fb.dir, dir, sizeof(fb.dir));
	if (dir[0] == '\0') {
		/* the device model already lists mounted memory card images */
		fb.ndevs = dashDevicesList(fb.devs, DASH_MAX_DEVICES - 1);
		/* the built-in commands, like the classic device list */
		if (setting->Misc[0]) {
			DashDevice *d = &fb.devs[fb.ndevs++];
			memset(d, 0, sizeof(*d));
			d->icon = DI_TOOLS;
			d->state = DASH_DEV_READY;
			dashStrCopy(d->name, "Built-in commands", sizeof(d->name));
			dashStrCopy(d->browse, setting->Misc, sizeof(d->browse));
			dashStrCopy(d->status, "MISC", sizeof(d->status));
		}
		fb.loading = 0;
		if (select != NULL) {
			int i;
			for (i = 0; i < fb.ndevs; i++)
				if (!strcmp(fb.devs[i].browse, select))
					fb.sel = i;
		}
		revealSelection();
		fb.sel_anim = (float)fb.sel;
		fb.top_anim = -1.0f;
		return;
	}
	if (isMisc(dir)) {
		listMisc();
		fb.loading = 0;
		if (select != NULL)
			selectName(select);
		revealSelection();
		fb.sel_anim = (float)fb.sel;
		fb.top_anim = -1.0f;
		return;
	}
	/* drivers and the HDD partition list are set up here on the UI thread;
	 * the worker only reads (it must never load IOP modules) */
	if (filerDirReadNeedsPrep(dir)) {
		int ready;

		if (!dashWorkerAwaitAll("Finishing up")) {
			/* Backed out before the device was prepared: show the device
			 * list rather than a folder that was never read. */
			char canceled[MAX_PATH];
			dashStrCopy(canceled, dir, sizeof(canceled));
			openDir("", canceled);
			return;
		}
		dashLoadingBegin("Starting device");
		ready = filerPrepareDirRead(dir);
		dashLoadingEnd();
		/* A refused IOP reset (MX4SIO still owning slot 2) or a driver that
		 * would not start: show the device list instead of reading the
		 * folder through the wrong stack. */
		if (!ready) {
			char failed[MAX_PATH];
			dashStrCopy(failed, dir, sizeof(failed));
			openDir("", failed);
#ifdef SMB
			if (smbPathKind(failed) != SMB_PATH_NONE) {
				char why[96];
				smbStatusMessage(smbPathKind(failed), why, sizeof(why));
				dashToast(DASH_TOAST_WARN, why);
				return;
			}
#endif
			dashToast(DASH_TOAST_WARN, "Device could not be opened");
			return;
		}
	}
	/* the classic browser remembers where it was: "Last folder" in FILES */
	if (strlen(dir) < MAX_NAME)
		dashStrCopy(LastDir, dir, MAX_NAME);
	j = (FbListJob *)malloc(sizeof(FbListJob));
	if (j != NULL)
		j->files = (FILEINFO *)malloc(sizeof(FILEINFO) * MAX_ENTRY);
	if (j == NULL || j->files == NULL) {
		free(j);
		fb.loading = 0;
		dashToast(DASH_TOAST_ERROR, "Not enough memory to read this folder");
		return;
	}
	j->gen = fb.gen;
	j->n = 0;
	j->abandoned = 0;
	j->titles = (fbShowsTitles(fb_show) || fb_sort == FB_SORT_TITLE);
	j->quiet_input = isUsbBrowsePath(dir);
	j->free_valid = 0;
	dashStrCopy(j->path, dir, sizeof(j->path));
	fb.loading = 1;
	if (dashWorkerSubmit("Reading folder", DASH_JOB_VISIBLE, listRun, listDone, j) < 0) {
		free(j->files);
		free(j);
		fb.loading = 0;
		dashToast(DASH_TOAST_WARN, "Busy, try again in a moment");
	} else if (j->quiet_input) {
		browser_usb_jobs++;
	}
}

static void refresh(void)
{
	char keep[MAX_NAME];

	keep[0] = '\0';
	if (fb.dir[0] && fb.n > 0 && fb.sel < fb.n)
		dashStrCopy(keep, fb.files[fb.sel].name, sizeof(keep));
	openDir(fb.dir, keep[0] ? keep : NULL);
}

/* "mc0:/APPS/FOO/" -> "mc0:/APPS/", "mc0:/" -> "" (devices); the folder
 * left is returned in `child` so it can be selected again */
static void parentOf(const char *dir, char *out, int size, char *child, int child_size)
{
	int len;
	char *colon;

	dashStrCopy(out, dir, size);
	child[0] = '\0';
	if (isMisc(out)) {
		out[0] = '\0';
		dashStrCopy(child, setting->Misc, child_size);
		return;
	}
	colon = strchr(out, ':');
	if (colon == NULL || colon[1] == '\0' || (colon[1] == '/' && colon[2] == '\0')) {
#ifdef SMB
		if (smbPathKind(out) == SMB_PATH_V1 && smbSharesV1Name() != NULL) { /* a folder of smb:/ */
			dashStrCopy(child, smbSharesV1Name(), child_size);
			dashStrCopy(out, "smb:/", size);
			return;
		}
#endif
		dashStrCopy(child, dir, child_size);
		out[0] = '\0';
		return;
	}
	len = strlen(out);
	if (len > 0 && out[len - 1] == '/')
		out[--len] = '\0';
	while (len > 0 && out[len - 1] != '/') {
		len--;
	}
	dashStrCopy(child, out + len, child_size);
	out[len] = '\0';
}

//--------------------------------------------------------------
// Opening things
//--------------------------------------------------------------
static int fullPath(const FILEINFO *f, char *out, int size)
{
#ifdef SMB
	/* the SMB1 share listed in smb:/ (listRun) is the smbold: device */
	const char *v1 = smbSharesV1Name();
	if (v1 != NULL && smbPathKind(fb.dir) == SMB_PATH_V2 && smbIsRootPath(fb.dir) && !strcmp(f->name, v1))
		return snprintf(out, size, "%s/", SMB_DEVICE_V1) < size;
#endif
	return snprintf(out, size, "%s%s%s", fb.dir, f->name, isDir(f) ? "/" : "") < size;
}

static void launchPath(const char *path, int with_args)
{
	DashApp tmp;

	/* arguments loaded with "Use as launch arguments" go with this start */
	if (!with_args && LaunchArgsPending())
		with_args = DASH_LAUNCH_PENDING_ARGS;
	dashLaunchApp(dashLibResolve(path, &tmp), with_args);
	fb.args_loaded = LaunchArgsPending(); /* only still set when the start failed */
}

/* Why a device the user opened is missing: its name and what to check, never
 * an internal mount ID (from the old Devices view, issues #172-#175). */
static void deviceNotFoundText(const DashDevice *d, char *body, int size)
{
	if (d->icon == DI_USB)
		snprintf(body, size, "No USB storage device was found. Connect a USB drive and try again.");
	else if (d->icon == DI_NETWORK || d->icon == DI_SHARE)
		snprintf(body, size, "%s could not be reached. Check the cable, IP settings and that the server is running.", d->name);
	else if (isPcCardCfPath(d->mount))
		snprintf(body, size, "%s: %s", d->name, d->status[0] ? d->status : "CF card not detected or incompatible.");
	else
		snprintf(body, size, "%s is not available on this console, or it is not connected.", d->name);
}

/** Activate the selected device or file, reporting SMB probe failures. */
static void activate(void)
{
	char path[MAX_PATH];
	FILEINFO *f;

	if (fb.dir[0] == '\0') {
		DashDevice *d;
		if (fb.sel >= fb.ndevs)
			return;
		d = &fb.devs[fb.sel];
		if (d->icon == DI_MC) {
			dashStrCopy(path, d->browse, sizeof(path));
			openDir(path, NULL); /* recheck the actual card, even after cached absence */
			return;
		}
		if (d->icon == DI_DISC && d->state != DASH_DEV_READY) {
			dashToast(DASH_TOAST_INFO, "Insert a disc");
			return;
		}
		/* openDir("") rebuilds fb.devs, so keep a copy of the target */
		dashStrCopy(path, d->browse, sizeof(path));
		if (d->state == DASH_DEV_PROBE || d->state == DASH_DEV_ABSENT) {
			int mask, unit;
			char why[160];

			if (dashDevicesStart(d, NULL, NULL) != 0)
				return;
			if (!dashDevicePathReady(path)) {
				deviceNotFoundText(d, why, sizeof(why)); /* before openDir rebuilds fb.devs */
				openDir("", path); /* the list shows the new state */
#ifdef SMB
				int smb_version = smbPathKind(path);
				if (smb_version != SMB_PATH_NONE) {
					smbStatusMessage(smb_version, why, sizeof(why));
					dashToast(DASH_TOAST_WARN, why);
					return;
				}
#endif
				dashToast(DASH_TOAST_WARN, why);
				return;
			}
			/* The USB probe has already discovered the units. Open its first
			 * available unit directly instead of rescanning the generic root. */
			if (!strcmp(path, "usb:/")) {
				mask = filerUsbDriveMask();
				for (unit = 0; unit < 10; unit++)
					if (mask & (1 << unit))
						break;
				if (unit < 10)
					snprintf(path, sizeof(path), "usb%d:/", unit);
			}
		}
		openDir(path, NULL);
		return;
	}
	if (fb.loading || fb.sel >= fb.n)
		return;
	f = &fb.files[fb.sel];
	if (isMisc(fb.dir)) {
		snprintf(path, sizeof(path), "%s%s", setting->Misc, f->name);
		dashRunMisc(path);
		return;
	}
	if (!fullPath(f, path, sizeof(path))) {
		dashToast(DASH_TOAST_WARN, "Path too long");
		return;
	}
	if (isDir(f)) {
		openDir(path, NULL);
		return;
	}
	if (isImageFile(f)) {
		DashImageViewerState iv;
		int nav;

		memset(&iv, 0, sizeof(iv));
		iv.slide_seconds = 5;
		for (;;) {
			int next;

			f = &fb.files[fb.sel];
			if (!fullPath(f, path, sizeof(path)))
				break;
			nav = dashShowImageViewer(path, f->name, &iv);
			if (nav == DASH_IMAGE_EXIT)
				break;
			next = nextImageIndex(fb.sel, nav);
			if (next < 0) {
				iv.slideshow = 0;
				dashToast(DASH_TOAST_INFO, "No other images in this folder");
				break;
			}
			fb.sel = next;
			revealSelection();
		}
		return;
	}
	if (IsTextEditorFileType(path)) {
		dashOpenTextEditor(path);
		refresh();
		return;
	}
	/* Executables and external-core game images use the shared launch path.
	 * Ember is structure-aware so arbitrary .BIN/.EXE files do not get hijacked. */
	if (genCmpFileExt(path, "ELF") || genCmpFileExt(path, "XLF") || genCmpFileExt(path, "KELF") ||
	    genCmpFileExt(path, "VCD") || genCmpFileExt(path, "ISO") ||
	    genCmpFileExt(path, "CUE") || IsEmberGamePath(path)) {
		if (isPcCardCfPath(path)) {
			dashModalMessage(DI_WARNING, "Direct launch unsupported",
			                 "Launching executables or game images directly from PC CARD CF (cf:/) is not supported yet. Copy the file to another storage device first.",
			                 path);
			return;
		}
		launchPath(path, 0);
		return;
	}
	dashModalMessage(DI_FILE, f->name, "Launchstation cannot open this type of file. Use the menu to copy, move or rename it.", path);
}

//--------------------------------------------------------------
// Operations (classic code, dashboard dialogs)
//--------------------------------------------------------------
static int prepareOp(void)
{
	/* classic file operations run on the UI thread with the worker idle */
	if (!dashWorkerAwaitAll("Finishing up"))
		return 0;
	filerRootMcPollIdle();
	return 1;
}

static void opDone(void)
{
	dashClassicUiDone();
	dashLoadingEnd();
}

/* the entries an operation applies to: the marked ones, or the focused */
static int targets(int *idx, int max)
{
	int i, n = 0;

	if (fb.nmarked > 0) {
		for (i = 0; i < fb.n && n < max; i++)
			if (fb.mark[i])
				idx[n++] = i;
	} else if (fb.sel < fb.n)
		idx[n++] = fb.sel;
	return n;
}

static void opCopy(int cut)
{
	static int idx[MAX_ENTRY];
	int n = targets(idx, MAX_ENTRY), i;

	if (n == 0)
		return;
	if (cut) {
		for (i = 0; i < n; i++)
			if (filerIsExploitProtectedPath(fb.dir, &fb.files[idx[i]]) &&
			    filerConfirmExploitModify(fb.dir, &fb.files[idx[i]]) < 0)
				return;
	}
	if (!clipReserve(n)) {
		dashModalMessage(DI_WARNING, "Not enough memory", "The clipboard cannot hold this selection.", NULL);
		return;
	}
	dashStrCopy(clipPath, fb.dir, MAX_PATH);
	for (i = 0; i < n; i++)
		clipFiles[i] = fb.files[idx[i]];
	nclipFiles = n;
	browser_cut = cut;
	clipIopResetGeneration = getIopResetGeneration();
	memset(fb.mark, 0, MAX_ENTRY);
	fb.nmarked = 0;
	{
		char msg[64];
		snprintf(msg, sizeof(msg), "%d item%s ready to %s", n, n == 1 ? "" : "s", cut ? "move" : "paste");
		dashToast(DASH_TOAST_INFO, msg);
	}
}

enum {
	PASTE_NORMAL = 0,
	PASTE_RENAME, /* asks for a new name for each item */
	PASTE_PSU
};

static void showPasteFailure(int psu)
{
	char *detail = strchr(fb.msg, '\n');
	char *p;

	/* The copy diagnostic begins with stage/code and a readable reason.
	 * Keep those in the body; scroll the remaining context on the detail
	 * line so the six-line body limit cannot hide it. */
	if (detail != NULL)
		detail = strchr(detail + 1, '\n');
	if (detail != NULL) {
		*detail++ = '\0';
		for (p = detail; *p; p++)
			if (*p == '\n' || *p == '\r')
				*p = ' ';
	}
	dashModalMessage(DI_WARNING, psu ? "PSU failed" : localizeDashboardText("Paste failed"), fb.msg, detail);
}

static void opPaste(int mode)
{
	int psu = (mode == PASTE_PSU);

	if (nclipFiles <= 0) {
		dashToast(DASH_TOAST_INFO, "The clipboard is empty");
		return;
	}
	if (!prepareOp())
		return;
	if (filerConfirmExploitModify(fb.dir, NULL) <= 0)
		return;
	fb.msg[0] = '\0';
	dashFileLoadingBegin(psu ? "PSU" : (browser_cut ? localizeDashboardText("Moving file") : localizeDashboardText("Pasting file")));
	if (psu)
		filerPsuPasteInto(fb.msg, fb.dir);
	else
		filerPasteModeInto(fb.msg, fb.dir, mode == PASTE_RENAME);
	opDone();
	if (fb.msg[0] && filerPasteKeptCount() > 0) /* a Move kept items already at the destination: a note */
		dashModalMessage(DI_INFO, psu && !browser_cut ? "Skipped" : localizeDashboardText("Not moved"), fb.msg, NULL);
	else if (fb.msg[0]) /* otherwise the classic paste only leaves a message when it failed */
		showPasteFailure(psu);
	else
		dashToast(DASH_TOAST_OK, browser_cut ? "Moved" : "Pasted");
	{ /* the items that were written are checked whatever happened to the others */
		char note[MAX_PATH + 256];

		if (!psu && filerCopyLayoutNote(note, sizeof(note)))
			dashModalMessage(DI_WARNING, "Game image in pieces", note, NULL);
	}
	refresh();
}

/* The .psu files an operation applies to (marked, or the focused one), or 0
 * when any target is a folder or another kind of file. */
static int psuTargets(int *idx, int max)
{
	int n = targets(idx, max), i;

	for (i = 0; i < n; i++)
		if (isDir(&fb.files[idx[i]]) || !genCmpFileExt(fb.files[idx[i]].name, "PSU"))
			return 0;
	return n;
}

/* The marked files, when every one is a PS2 save file Import save... reads
 * (by extension, or any file in a Blaze MCM folder); 0 otherwise. Content
 * is checked when the import runs. */
static int saveFileTargets(int *idx, int max)
{
	char path[MAX_PATH];
	int n = fb.nmarked > 0 ? targets(idx, max) : 0, i;
	const char *dot;

	for (i = 0; i < n; i++) {
		const FILEINFO *e = &fb.files[idx[i]];

		dot = strrchr(e->name, '.');
		if (isDir(e) || !((dot != NULL && mcSaveFormatKnownExt(dot)) ||
		                  (fullPath(e, path, sizeof(path)) && mcSaveFormatBlazePath(path))))
			return 0;
	}
	return n;
}

/* The marked entries' names for a batch tool, *n of them (free() it), or
 * NULL when nothing is marked or there is no memory for the list. */
/* 1 when the clipboard holds only folders: the save folders Create archive takes. */
static int clipFoldersOnly(void)
{
	int i;

	for (i = 0; i < nclipFiles; i++)
		if (!(clipFiles[i].stats.AttrFile & sceMcFileAttrSubdir))
			return 0;
	return nclipFiles > 0;
}

static void opCreateArchive(void)
{
	const char **names = (const char **)malloc((size_t)nclipFiles * sizeof(*names));
	int i;

	if (names == NULL) {
		dashModalMessage(DI_WARNING, "Not enough memory", "The clipboard is too large.", NULL);
		return;
	}
	for (i = 0; i < nclipFiles; i++)
		names[i] = clipFiles[i].name;
	if (prepareOp())
		dashCardArchiveFolders(clipPath, names, nclipFiles, fb.dir);
	free(names);
	refresh();
}

static const char **markedNames(int *n)
{
	const char **names = fb.nmarked > 0 ? (const char **)malloc((size_t)fb.nmarked * sizeof(*names)) : NULL;
	int i;

	*n = 0;
	if (names == NULL && fb.nmarked > 0)
		dashModalMessage(DI_WARNING, "Not enough memory", "The selection is too large.", NULL);
	for (i = 0; names != NULL && i < fb.n && *n < fb.nmarked; i++)
		if (fb.mark[i])
			names[(*n)++] = fb.files[i].name;
	return names;
}

/* The marked PS1 save files (.mcs, .psv, .psx, .ps1, .mcb, .pda or raw,
 * which has no extension), at most a card's 15; 0 when any is not one. */
static int ps1SaveTargets(int *idx, int max)
{
	static const char *const exts[] = {"MCS", "PSV", "PSX", "PS1", "MCB", "PDA"};
	int n = fb.nmarked > 0 ? targets(idx, max) : 0, i, j, ok;

	for (i = 0; i < n; i++) {
		const char *name = fb.files[idx[i]].name;

		ok = !isDir(&fb.files[idx[i]]) && strchr(name, '.') == NULL;
		for (j = 0; j < 6 && !ok; j++)
			ok = genCmpFileExt(name, exts[j]);
		if (!ok)
			return 0;
	}
	return n;
}

/* Use the classic PSU restore directly on the chosen memory card. The
 * clipboard is borrowed for the restore and put back. */
static void opExtractPsuTo(int unit)
{
	static int idx[MAX_ENTRY];
	int n = psuTargets(idx, MAX_ENTRY), i, saved_n = nclipFiles, saved_cut = browser_cut, type = 0;
	unsigned int saved_gen = clipIopResetGeneration;
	char saved_path[MAX_PATH], dest[8], msg[96];
	FILEINFO *saved = NULL;
	int clipboard_lost;

	if (n == 0 || unit < 0 || unit >= MC_UNITS || !prepareOp())
		return;
	snprintf(dest, sizeof(dest), "mc%d:/", unit);
	if (filerRootMcPresent(unit, &type, NULL) <= 0 || type != sceMcTypePS2) {
		dashModalMessage(DI_WARNING, "No PS2 memory card", "Insert a PS2 memory card in that slot and try again.", dest);
		return;
	}
	if (!clipReserve(n)) {
		dashModalMessage(DI_WARNING, "Not enough memory", "The clipboard cannot hold this selection.", NULL);
		return;
	}
	if (filerConfirmExploitModify(dest, NULL) <= 0)
		return;
	if (saved_n > 0) {
		saved = (FILEINFO *)malloc((size_t)saved_n * sizeof(FILEINFO));
		if (saved != NULL) {
			memcpy(saved, clipFiles, (size_t)saved_n * sizeof(FILEINFO));
			dashStrCopy(saved_path, clipPath, MAX_PATH);
		}
	}
	dashStrCopy(clipPath, fb.dir, MAX_PATH);
	for (i = 0; i < n; i++)
		clipFiles[i] = fb.files[idx[i]];
	nclipFiles = n;
	browser_cut = 0;
	clipIopResetGeneration = getIopResetGeneration();
	fb.msg[0] = '\0';
	dashFileLoadingBegin("Extracting save");
	filerPsuPasteInto(fb.msg, dest);
	opDone();
	clipboard_lost = (saved == NULL && saved_n > 0); /* the backup could not be made */
	if (saved != NULL) { /* the user's own clipboard, as it was */
		memcpy(clipFiles, saved, (size_t)saved_n * sizeof(FILEINFO));
		dashStrCopy(clipPath, saved_path, MAX_PATH);
		nclipFiles = saved_n;
		browser_cut = saved_cut;
		clipIopResetGeneration = saved_gen;
		free(saved);
	} else {
		nclipFiles = 0;
		browser_cut = 0;
	}
	if (fb.msg[0] && filerPasteKeptCount() > 0) { /* saves the user skipped: a note */
		dashModalMessage(DI_INFO, "Skipped", fb.msg, dest);
		if (clipboard_lost)
			dashToast(DASH_TOAST_INFO, "The clipboard was cleared");
		return;
	}
	if (fb.msg[0]) {
		showPasteFailure(1);
		if (clipboard_lost)
			dashToast(DASH_TOAST_INFO, "The clipboard was cleared");
		return;
	}
	if (n == 1)
		snprintf(msg, sizeof(msg), "%s extracted to %s", fb.files[idx[0]].name, dest);
	else
		snprintf(msg, sizeof(msg), "%d saves extracted to %s", n, dest);
	dashToast(DASH_TOAST_OK, msg);
	if (clipboard_lost)
		dashToast(DASH_TOAST_INFO, "The clipboard was cleared");
}

/* Marked save files of any format Import save... reads, mixed, straight
 * onto the PS2 card in mc<port>: (wLaunchELF_R3Z's "Extract saves..."). */
static void opImportSavesTo(int unit)
{
	static int idx[MAX_ENTRY];
	const char **names;
	char dest[8];
	int n = saveFileTargets(idx, MAX_ENTRY), k, type = 0;

	if (n == 0 || unit < 0 || unit >= MC_UNITS || !prepareOp())
		return;
	snprintf(dest, sizeof(dest), "mc%d:/", unit);
	if (filerRootMcPresent(unit, &type, NULL) <= 0 || type != sceMcTypePS2) {
		dashModalMessage(DI_WARNING, "No PS2 memory card", "Insert a PS2 memory card in that slot and try again.", dest);
		return;
	}
	if (filerConfirmExploitModify(dest, NULL) <= 0)
		return;
	if ((names = (const char **)malloc((size_t)n * sizeof(*names))) == NULL) {
		dashModalMessage(DI_WARNING, "Not enough memory", "The selection is too large.", NULL);
		return;
	}
	for (k = 0; k < n; k++)
		names[k] = fb.files[idx[k]].name;
	dashCardImportMany(fb.dir, names, n, unit);
	free(names);
	refresh();
}

static void opDelete(void)
{
	static int idx[MAX_ENTRY];
	int n = targets(idx, MAX_ENTRY), i, ret = 0, done = 0;
	char body[MAX_NAME + 64];

	if (n == 0)
		return;
	if (n == 1)
		snprintf(body, sizeof(body), "Delete %s%s? This cannot be undone.", fb.files[idx[0]].name, isDir(&fb.files[idx[0]]) ? "/ and everything in it" : "");
	else
		snprintf(body, sizeof(body), "Delete the %d selected items? This cannot be undone.", n);
	if (!dashModalConfirm(localizeDashboardText("Delete"), body, localizeDashboardText("Delete"), 1))
		return;
	if (!prepareOp())
		return;
	dashFileLoadingBegin(localizeDashboardText("Deleting file"));
	for (i = 0; i < n; i++) {
		FILEINFO *f = &fb.files[idx[i]];
		if (filerIsExploitProtectedPath(fb.dir, f) && filerConfirmExploitDelete(fb.dir, f) < 0)
			continue;
		dashLoadingStatus(f->name, done, n);
		dashLoadingFrame(f->name, done, n);
		ret = delete (fb.dir, f);
		if (ret < 0)
			break;
		done++;
		dashLoadingFrame(f->name, done, n);
	}
	opDone();
	if (ret < 0) {
		char d[32];
		snprintf(d, sizeof(d), "error %d", ret);
		dashModalMessage(DI_WARNING, "Delete failed", "Not everything could be deleted.", d);
	} else {
		char msg[48];
		snprintf(msg, sizeof(msg), "%d item%s deleted", done, done == 1 ? "" : "s");
		dashToast(DASH_TOAST_OK, msg);
	}
	refresh();
}

static void opRename(void)
{
	FILEINFO *f;
	char name[MAX_NAME];

	if (fb.sel >= fb.n)
		return;
	f = &fb.files[fb.sel];
	if (filerIsExploitProtectedPath(fb.dir, f)) {
		dashModalMessage(DI_WARNING, "Protected folder", "This system folder cannot be renamed from here.", f->name);
		return;
	}
	dashStrCopy(name, f->name, sizeof(name));
	if (!dashModalFilename("New name", name, 36, fb.dir) || name[0] == '\0' || !strcmp(name, f->name))
		return;
	if (!prepareOp())
		return;
	if (Rename(fb.dir, f, name) < 0)
		dashModalMessage(DI_WARNING, "Rename failed", "The name may be in use or not allowed on this device.", name);
	else {
		dashStrCopy(fb.want_sel, name, sizeof(fb.want_sel));
		openDir(fb.dir, name);
	}
	opDone();
}

static void opNewFolder(void)
{
	char name[MAX_NAME];
	int ret;

	name[0] = '\0';
	if (!dashModalFilename("Folder name", name, 36, fb.dir) || name[0] == '\0')
		return;
	if (!prepareOp())
		return;
	if (filerConfirmExploitModify(fb.dir, NULL) <= 0)
		return;
	ret = newdir(fb.dir, name);
	opDone();
	if (ret == -17)
		dashModalMessage(DI_WARNING, "Folder exists", "A folder with that name already exists.", name);
	else if (ret < 0)
		dashModalMessage(DI_WARNING, "Folder not created", "The device may be read-only or full.", name);
	else
		openDir(fb.dir, name);
}

/* getFileSize() may start drivers, which only the UI thread may do, so it
 * runs here and not on the worker. Each folder level it lists is on the heap;
 * its recursion keeps only paths on the stack. */
static void opSize(void)
{
	static int idx[MAX_ENTRY];
	int n = targets(idx, MAX_ENTRY), i, ret, status = 0;
	u64 total = 0;
	const char *title, *at_least;
	char body[96], detail[40];

	if (n == 0 || !prepareOp())
		return;
	dashLoadingBegin("Measuring size");
	for (i = 0; i < n; i++) {
		dashLoadingStatus(fb.files[idx[i]].name, i, n);
		ret = getFileSize(fb.dir, &fb.files[idx[i]], &total);
		if (ret < 0) {
			status = ret;
			if (ret != -E2BIG)
				break;  //a device error: the rest would likely fail too
		}
	}
	opDone();
	title = n == 1 ? fb.files[idx[0]].name : "Selected items";
	if (status < 0 && total == 0) {
		snprintf(detail, sizeof(detail), "error %d", status);
		dashModalMessage(DI_WARNING, title, "The size could not be measured.", detail);
		return;
	}
	/* a total that is missing something is never shown as exact */
	at_least = (status < 0) ? "At least " : "";
	if (total >= (u64)1024 * 1024 * 1024)
		snprintf(body, sizeof(body), "%s%.2f GB  (%llu bytes)", at_least, (double)total / (1024.0 * 1024.0 * 1024.0), (unsigned long long)total);
	else if (total >= 1024 * 1024)
		snprintf(body, sizeof(body), "%s%.2f MB  (%llu bytes)", at_least, (double)total / (1024.0 * 1024.0), (unsigned long long)total);
	else
		snprintf(body, sizeof(body), "%s%llu bytes", at_least, (unsigned long long)total);
	if (status == -E2BIG)
		snprintf(detail, sizeof(detail), "A folder holds over %d items", MAX_ENTRY - 2);
	else if (status < 0)
		snprintf(detail, sizeof(detail), "Stopped by error %d", status);
	dashModalMessage(status < 0 ? DI_WARNING : DI_INFO, title, body, status < 0 ? detail : NULL);
}

static void opTitleCfg(void)
{
	if (fb.sel >= fb.n || !prepareOp())
		return;
	fb.msg[0] = '\0';
	make_title_cfg(fb.dir, &fb.files[fb.sel], fb.msg);
	opDone();
	if (fb.msg[0])
		dashToast(DASH_TOAST_INFO, fb.msg);
	refresh();
}

/* the image extensions offered for "Mount as vmc0:/vmc1:" */
static int isVmcImage(const char *name)
{
	return genCmpFileExt(name, "BIN") || genCmpFileExt(name, "VMC") || genCmpFileExt(name, "MC2") ||
	       genCmpFileExt(name, "PS2") || genCmpFileExt(name, "VM2") || genCmpFileExt(name, "CARD");
}

static void opMountVmc(int slot)
{
	char dev[8];

	if (fb.sel >= fb.n || !prepareOp())
		return;
	fb.msg[0] = '\0';
	dashLoadingBegin("Mounting");
	if (filerMountVmc(fb.dir, &fb.files[fb.sel], slot, fb.msg, sizeof(fb.msg)) < 0) {
		opDone();
		dashModalMessage(DI_WARNING, "Not mounted", fb.msg, fb.files[fb.sel].name);
		return;
	}
	opDone();
	snprintf(dev, sizeof(dev), "vmc%d:/", slot);
	dashToast(DASH_TOAST_OK, "Mounted: the image is open as a memory card");
	openDir(dev, NULL);
}

static void cardExportProgress(int phase, u64 done, u64 total)
{
	int scaled = total ? (int)((done * 1000) / total) : 0;
	dashLoadingStatus(phase == MC_CARD_EXPORT_VERIFY ? "Verifying memory card image" : "Writing memory card image", scaled, 1000);
}


static int dashBcdToInt(u8 value)
{
	return ((value >> 4) * 10) + (value & 0x0F);
}

static int activeBackupStamp(char *out, size_t out_size)
{
	sceCdCLOCK clock;
	int year, month, day, hour, minute, second;

	if (out == NULL || out_size == 0)
		return 0;

	memset(&clock, 0, sizeof(clock));
	if (sceCdReadClock(&clock) == 0 || clock.stat != 0) {
		/* A missing/invalid RTC should not prevent a backup. Timer() is only
		 * a per-boot fallback; uniqueness is still enforced against the folder. */
		snprintf(out, out_size, "00000000-000000-S%010llu", (unsigned long long)(Timer() / 1000));
		return 1;
	}

	year = 2000 + dashBcdToInt(clock.year);
	month = dashBcdToInt(clock.month & 0x7F);
	day = dashBcdToInt(clock.day);
	hour = dashBcdToInt(clock.hour);
	minute = dashBcdToInt(clock.minute);
	second = dashBcdToInt(clock.second);
	menuTitleConvertTimestampToLocalTime(&year, &month, &day, &hour, &minute, &second);
	snprintf(out, out_size, "%04d%02d%02d-%02d%02d%02d",
	         year, month, day, hour, minute, second);
	return 1;
}

static int activeHistoryMatch(int unit, const char *name)
{
	char prefix[32];
	const char *dot;

	if (name == NULL)
		return 0;
	snprintf(prefix, sizeof(prefix), "MMCE%d-ActiveCard-", unit);
	if (strncmp(name, prefix, strlen(prefix)) != 0)
		return 0;
	dot = strrchr(name, '.');
	return dot != NULL && !stricmp(dot, ".mcd");
}

static int joinBackupPath(char *out, size_t out_size, const char *folder, const char *name)
{
	int len;

	if (out == NULL || out_size == 0 || folder == NULL || name == NULL)
		return 0;
	len = strlen(folder);
	if (len > 0 && folder[len - 1] != '/' && folder[len - 1] != ':')
		return snprintf(out, out_size, "%s/%s", folder, name) < (int)out_size;
	return snprintf(out, out_size, "%s%s", folder, name) < (int)out_size;
}

static int activeStampedName(int unit, const char *folder, const char *ext,
                             char *name, size_t name_size)
{
	char stamp[32], candidate[MAX_PATH];
	int suffix;

	if (!activeBackupStamp(stamp, sizeof(stamp)) || ext == NULL || ext[0] == '\0')
		return 0;

	for (suffix = 0; suffix < 100; suffix++) {
		if (suffix == 0)
			snprintf(name, name_size, "MMCE%d-ActiveCard-%s.%s", unit, stamp, ext);
		else
			snprintf(name, name_size, "MMCE%d-ActiveCard-%s-%02d.%s", unit, stamp, suffix, ext);
		if (!joinBackupPath(candidate, sizeof(candidate), folder, name))
			return 0;
		if (!wleExists(candidate))
			return 1;
	}
	return 0;
}

static int activeHistoryName(int unit, const char *folder, char *name, size_t name_size)
{
	return activeStampedName(unit, folder, "mcd", name, name_size);
}

static int activeHistoryScan(const char *folder, int unit, char *oldest, size_t oldest_size)
{
	iox_dirent_t ent;
	char path[MAX_PATH];
	int fd, count = 0;

	if (oldest != NULL && oldest_size > 0)
		oldest[0] = '\0';
	dashStrCopy(path, folder, sizeof(path));
	fd = genDopen(path);
	if (fd < 0)
		return -1;

	memset(&ent, 0, sizeof(ent));
	while (fileXioDread(fd, &ent) > 0) {
		if (!activeHistoryMatch(unit, ent.name))
			continue;
		count++;
		if (oldest != NULL && oldest_size > 0 &&
		    (oldest[0] == '\0' || strcmp(ent.name, oldest) < 0))
			dashStrCopy(oldest, ent.name, oldest_size);
		memset(&ent, 0, sizeof(ent));
	}
	genDclose(fd);
	return count;
}

static int activeHistoryNewestOther(const char *folder, int unit, const char *exclude,
                                    char *newest, size_t newest_size)
{
	iox_dirent_t ent;
	char path[MAX_PATH];
	int fd;

	if (newest == NULL || newest_size == 0)
		return -1;
	newest[0] = '\0';
	dashStrCopy(path, folder, sizeof(path));
	fd = genDopen(path);
	if (fd < 0)
		return -1;

	memset(&ent, 0, sizeof(ent));
	while (fileXioDread(fd, &ent) > 0) {
		if (!activeHistoryMatch(unit, ent.name) ||
		    (exclude != NULL && !strcmp(ent.name, exclude))) {
			memset(&ent, 0, sizeof(ent));
			continue;
		}
		if (newest[0] == '\0' || strcmp(ent.name, newest) > 0)
			dashStrCopy(newest, ent.name, newest_size);
		memset(&ent, 0, sizeof(ent));
	}
	genDclose(fd);
	return newest[0] != '\0' ? 1 : 0;
}

static int activeHistoryFilesEqual(const char *a, const char *b)
{
	static u8 buf_a[16384] __attribute__((aligned(64)));
	static u8 buf_b[16384] __attribute__((aligned(64)));
	int fa = -1, fbk = -1, result = -1;
	s64 size_a, size_b;

	fa = genOpen(a, FIO_O_RDONLY);
	if (fa < 0)
		goto done;
	fbk = genOpen(b, FIO_O_RDONLY);
	if (fbk < 0)
		goto done;

	size_a = genLseek(fa, 0, SEEK_END);
	size_b = genLseek(fbk, 0, SEEK_END);
	if (size_a < 0 || size_b < 0)
		goto done;
	if (size_a != size_b) {
		result = 0;
		goto done;
	}
	if (genLseek(fa, 0, SEEK_SET) != 0 || genLseek(fbk, 0, SEEK_SET) != 0)
		goto done;

	result = 1;
	while (size_a > 0) {
		int want = size_a > (s64)sizeof(buf_a) ? (int)sizeof(buf_a) : (int)size_a;
		int ra = genRead(fa, buf_a, want);
		int rb = genRead(fbk, buf_b, want);
		if (ra != want || rb != want) {
			result = -1;
			break;
		}
		if (memcmp(buf_a, buf_b, want) != 0) {
			result = 0;
			break;
		}
		size_a -= want;
	}

done:
	if (fbk >= 0)
		genClose(fbk);
	if (fa >= 0)
		genClose(fa);
	return result;
}

static int activeHistoryPrune(const char *folder, int unit, int keep)
{
	char oldest[MAX_NAME], path[MAX_PATH];
	int count, guard = 0;

	while (guard++ < 256) {
		count = activeHistoryScan(folder, unit, oldest, sizeof(oldest));
		if (count < 0)
			return -1;
		if (keep == 0 || count <= keep)
			return 0;
		if (oldest[0] == '\0' || !joinBackupPath(path, sizeof(path), folder, oldest))
			return -1;
		if (genRemove(path) < 0)
			return -1;
	}
	return -1;
}

static int mmceUnitFromPath(const char *path)
{
	if (path == NULL || strncmp(path, "mmce", 4) != 0 ||
	    path[4] < '0' || path[4] > '1' || path[5] != ':')
		return -1;
	return path[4] - '0';
}

static void mmceTreeBackupProgress(const char *source, int done, int total, int permille)
{
	char line[112];
	const char *name = source != NULL ? strrchr(source, '/') : NULL;

	if (name != NULL)
		name++;
	else if (source != NULL)
		name = source;
	else
		name = "card";

	if (total <= 0) {
		/* still counting the cards: spinner plus the folder being read */
		snprintf(line, sizeof(line), "Finding MMCE cards: %s", name);
		dashLoadingStatus(line, 0, 0);
		return;
	}
	snprintf(line, sizeof(line), "MMCE cards %d/%d: %s", done, total, name);
	/* the bar moves through each card, not only between cards */
	dashLoadingStatus(line, (done > 0 ? done - 1 : 0) * 1000 + permille, total * 1000);
}

static void opBackupAllMmceCards(void)
{
	MmceBackupStats stats;
	char source[MAX_PATH], folder[MAX_PATH], msg[192];
	int unit = mmceUnitFromPath(fb.dir);
	int r, prep;

	if (unit < 0)
		return;

	snprintf(source, sizeof(source), "mmce%d:/MemoryCards", unit);
	dashStrCopy(folder, fb.dir, sizeof(folder));
	if (!dashPickPath("Back up all MMCE cards to", folder, DASH_PICK_FOLDER, NULL, folder, sizeof(folder)))
		return;
	if (!prepareOp())
		return;

	prep = prepareTransferDeviceStacks(source, folder);
	if (prep != TRANSFER_STACK_READY) {
		dashModalMessage(DI_WARNING, "Cannot back up there",
		                 prep == TRANSFER_STACK_INCOMPATIBLE ?
		                     "The MMCE source and destination require device stacks that cannot stay active together." :
		                     "The MMCE source or destination device could not be started.",
		                 folder);
		return;
	}

	dashLoadingBegin("Backing up all MMCE cards");
	{
		/* An explicit backup compares every byte (verify = 1), which also
		 * catches raw-page writes the IGR fingerprint cannot see. */
		MmceBackupOptions options = {dashCfg.mmce_backup_keep, dashCfg.mmce_backup_format, 1, dashCfg.mmce_backup_saves};
		r = mmceBackupAllCards(unit, folder, &options, &stats, mmceTreeBackupProgress);
	}
	dashLoadingEnd();

	if (r < 0) {
		dashModalMessage(DI_WARNING, "MMCE card backup failed",
		                 "The MemoryCards tree could not be read or the selected destination is not safe for this backup.",
		                 folder);
		return;
	}

	if (stats.candidates == 0) {
		dashToast(DASH_TOAST_INFO, "No .mcd card images found under MemoryCards");
		return;
	}

	snprintf(msg, sizeof(msg), "%d changed backed up, %d unchanged, %d failed (%d card images found).",
	         stats.backed_up, stats.unchanged, stats.failed, stats.candidates);
	if (dashCfg.mmce_backup_saves) {
		int used = (int)strlen(msg);
		snprintf(msg + used, sizeof(msg) - used, " Saves: %d new .psu, %d failed.", stats.save_versions,
		         stats.save_failed);
	}
	if (stats.failed || stats.save_failed)
		dashModalMessage(DI_WARNING, "MMCE backup completed with errors", msg,
		                 "Verified successful backups were kept; failed card images were not.");
	else
		dashToast(DASH_TOAST_OK, msg);
	refresh();
}

static void opBackupActiveMmce(void)
{
	char source[MAX_PATH], folder[MAX_PATH], dest[MAX_PATH], name[40];
	int unit = mmceUnitFromPath(fb.dir);
	int r, prep;

	if (unit < 0)
		return;

	snprintf(source, sizeof(source), "mmce%d:/__active_card__.mcd", unit);
	dashStrCopy(folder, fb.dir, sizeof(folder));
	if (!dashPickPath("Back up active MMCE card to", folder, DASH_PICK_FOLDER, NULL, folder, sizeof(folder)))
		return;

	if (!activeHistoryName(unit, folder, name, sizeof(name)) ||
	    !joinBackupPath(dest, sizeof(dest), folder, name)) {
		dashToast(DASH_TOAST_WARN, "Could not create a unique backup history name");
		return;
	}
	if (!prepareOp())
		return;

	prep = prepareTransferDeviceStacks(source, dest);
	if (prep != TRANSFER_STACK_READY) {
		dashModalMessage(DI_WARNING, "Cannot back up there",
		                 prep == TRANSFER_STACK_INCOMPATIBLE ?
		                     "The source and destination require device stacks that cannot stay active together." :
		                     "The source or destination device could not be started.",
		                 dest);
		return;
	}

	dashLoadingBegin("Backing up active MMCE card");
	r = mcCardBackupActiveMmce(source, dest, cardExportProgress);
	dashLoadingEnd();

	if (r == MC_CARD_EXPORT_OK) {
		char previous_name[MAX_NAME], previous_path[MAX_PATH];
		int newest = activeHistoryNewestOther(folder, unit, name, previous_name, sizeof(previous_name));
		int same = -1;

		if (newest > 0 && joinBackupPath(previous_path, sizeof(previous_path), folder, previous_name))
			same = activeHistoryFilesEqual(dest, previous_path);

		if (same == 1) {
			if (genRemove(dest) < 0)
				dashToast(DASH_TOAST_WARN, "Card is unchanged, but the duplicate backup could not be removed");
			else if (activeHistoryPrune(folder, unit, dashCfg.mmce_backup_keep) < 0)
				dashToast(DASH_TOAST_WARN, "Card unchanged; duplicate removed, but old history could not be pruned");
			else
				dashToast(DASH_TOAST_INFO, "Active MMCE card unchanged; no duplicate history saved");
		} else if (activeHistoryPrune(folder, unit, dashCfg.mmce_backup_keep) < 0) {
			dashToast(DASH_TOAST_WARN, "Backup verified, but old history could not be pruned");
		} else {
			dashToast(DASH_TOAST_OK, "Active MMCE card changed; verified backup added to history");
		}
		refresh();
	} else if (r == MC_CARD_EXPORT_FORMAT) {
		dashModalMessage(DI_WARNING, "Not backed up",
		                 "The active MMCE backing file is not a valid PS2 memory-card image.", source);
	} else if (r == MC_CARD_EXPORT_VERIFY_FAILED) {
		dashModalMessage(DI_WARNING, "Verification failed",
		                 "The backup did not match the active card and was removed.", dest);
	} else {
		dashModalMessage(DI_WARNING, "Active-card backup failed",
		                 "The exact active backing image could not be read, or the destination could not be written. Any incomplete backup was removed.",
		                 dest);
	}
}

static void opExportActiveMmcePcsx2(void)
{
	char source[MAX_PATH], folder[MAX_PATH], dest[MAX_PATH], name[48];
	int unit = mmceUnitFromPath(fb.dir);
	int r, prep;

	if (unit < 0)
		return;

	snprintf(source, sizeof(source), "mmce%d:/__active_card__.mcd", unit);
	dashStrCopy(folder, fb.dir, sizeof(folder));
	if (!dashPickPath("Export active MMCE card as PCSX2 .ps2 to",
	                  folder, DASH_PICK_FOLDER, NULL, folder, sizeof(folder)))
		return;

	if (!activeStampedName(unit, folder, "ps2", name, sizeof(name)) ||
	    !joinBackupPath(dest, sizeof(dest), folder, name)) {
		dashToast(DASH_TOAST_WARN, "Could not create a unique PCSX2 export name");
		return;
	}
	if (!prepareOp())
		return;

	prep = prepareTransferDeviceStacks(source, dest);
	if (prep != TRANSFER_STACK_READY) {
		dashModalMessage(DI_WARNING, "Cannot export there",
		                 prep == TRANSFER_STACK_INCOMPATIBLE ?
		                     "The source and destination require device stacks that cannot stay active together." :
		                     "The source or destination device could not be started.",
		                 dest);
		return;
	}

	dashLoadingBegin("Exporting active MMCE card to PCSX2");
	r = mcCardExportActiveMmcePcsx2(source, dest, cardExportProgress);
	dashLoadingEnd();

	if (r == MC_CARD_EXPORT_OK) {
		dashToast(DASH_TOAST_OK, "Active MMCE card exported to verified PCSX2 .ps2");
		refresh();
	} else if (r == MC_CARD_EXPORT_FORMAT) {
		dashModalMessage(DI_WARNING, "Not exported",
		                 "The active MMCE backing file is not a valid PS2 memory-card image.", source);
	} else if (r == MC_CARD_EXPORT_VERIFY_FAILED) {
		dashModalMessage(DI_WARNING, "Verification failed",
		                 "The PCSX2 export did not match the active card conversion and was removed.", dest);
	} else {
		dashModalMessage(DI_WARNING, "Active-card export failed",
		                 "The active card could not be read or the PCSX2 image could not be written. Any incomplete export was removed.",
		                 dest);
	}
}

static void opBackupCard(void)
{
	FILEINFO *f;
	char source[MAX_PATH], folder[MAX_PATH], dest[MAX_PATH];
	int r, prep;

	if (fb.sel >= fb.n)
		return;
	f = &fb.files[fb.sel];
	if (isDir(f) || !genCmpFileExt(f->name, "MCD") || !fullPath(f, source, sizeof(source)))
		return;

	dashStrCopy(folder, fb.dir, sizeof(folder));
	if (!dashPickPath("Back up memory card to", folder, DASH_PICK_FOLDER, NULL, folder, sizeof(folder)))
		return;
	if (snprintf(dest, sizeof(dest), "%s%s", folder, f->name) >= (int)sizeof(dest)) {
		dashToast(DASH_TOAST_WARN, "Destination path is too long");
		return;
	}
	if (!strcmp(source, dest)) {
		dashModalMessage(DI_WARNING, "Choose another folder",
		                 "The backup destination is the source card image itself.", source);
		return;
	}
	if (wleExists(dest) && !dashModalConfirm("Replace existing card backup?", dest, "Replace", 1))
		return;
	if (!prepareOp())
		return;

	prep = prepareTransferDeviceStacks(source, dest);
	if (prep != TRANSFER_STACK_READY) {
		dashModalMessage(DI_WARNING, "Cannot back up there",
		                 prep == TRANSFER_STACK_INCOMPATIBLE ?
		                     "The source and destination require device stacks that cannot stay active together." :
		                     "The source or destination device could not be started.",
		                 dest);
		return;
	}

	dashLoadingBegin("Backing up memory card");
	r = mcCardBackupNoEcc(source, dest, cardExportProgress);
	dashLoadingEnd();

	if (r == MC_CARD_EXPORT_OK) {
		dashToast(DASH_TOAST_OK, "Native .mcd backup written and verified");
		refresh();
	} else if (r == MC_CARD_EXPORT_FORMAT) {
		dashModalMessage(DI_WARNING, "Not backed up",
		                 "This is not a valid no-ECC PS2 memory-card image.", source);
	} else if (r == MC_CARD_EXPORT_SAME_PATH) {
		dashModalMessage(DI_WARNING, "Choose another folder",
		                 "The backup destination is the source card image itself.", source);
	} else if (r == MC_CARD_EXPORT_VERIFY_FAILED) {
		dashModalMessage(DI_WARNING, "Verification failed",
		                 "The backup did not match the source and was removed.", dest);
	} else {
		dashModalMessage(DI_WARNING, "Backup failed",
		                 "The source could not be read or the destination could not be written. Any incomplete backup was removed.",
		                 dest);
	}
}

static void opConvertCard(int to_pcsx2)
{
	FILEINFO *f;
	char source[MAX_PATH], folder[MAX_PATH], dest[MAX_PATH], name[MAX_NAME], *dot;
	const char *want_ext = to_pcsx2 ? "MCD" : "PS2";
	const char *new_ext = to_pcsx2 ? ".ps2" : ".mcd";
	int r, prep;

	if (fb.sel >= fb.n)
		return;
	f = &fb.files[fb.sel];
	if (isDir(f) || !genCmpFileExt(f->name, want_ext) || !fullPath(f, source, sizeof(source)))
		return;

	dashStrCopy(folder, fb.dir, sizeof(folder));
	if (!dashPickPath(to_pcsx2 ? "Export PCSX2 memory card to" : "Convert PCSX2 card to .mcd in",
	                  folder, DASH_PICK_FOLDER, NULL, folder, sizeof(folder)))
		return;

	dashStrCopy(name, f->name, sizeof(name));
	dot = strrchr(name, '.');
	if (dot == NULL)
		return;
	strcpy(dot, new_ext);
	if (snprintf(dest, sizeof(dest), "%s%s", folder, name) >= (int)sizeof(dest)) {
		dashToast(DASH_TOAST_WARN, "Destination path is too long");
		return;
	}
	if (wleExists(dest) && !dashModalConfirm("Replace existing card image?", dest, "Replace", 1))
		return;
	if (!prepareOp())
		return;

	prep = prepareTransferDeviceStacks(source, dest);
	if (prep != TRANSFER_STACK_READY) {
		dashModalMessage(DI_WARNING, "Cannot convert there",
		                 prep == TRANSFER_STACK_INCOMPATIBLE ?
		                     "The source and destination require device stacks that cannot stay active together." :
		                     "The source or destination device could not be started.",
		                 dest);
		return;
	}

	dashLoadingBegin(to_pcsx2 ? "Exporting PCSX2 memory card" : "Creating no-ECC memory card");
	r = to_pcsx2 ? mcCardExportPcsx2(source, dest, cardExportProgress) :
	               mcCardImportPcsx2(source, dest, cardExportProgress);
	dashLoadingEnd();

	if (r == MC_CARD_EXPORT_OK) {
		dashToast(DASH_TOAST_OK, to_pcsx2 ?
		          "PCSX2 .ps2 export written and verified" :
		          "No-ECC .mcd image written and verified");
		refresh();
	} else if (r == MC_CARD_EXPORT_FORMAT) {
		dashModalMessage(DI_WARNING, "Not converted",
		                 to_pcsx2 ?
		                     "This is not a valid no-ECC PS2 memory-card image." :
		                     "This is not a valid PCSX2 528-byte/page memory-card image.",
		                 source);
	} else if (r == MC_CARD_EXPORT_VERIFY_FAILED) {
		dashModalMessage(DI_WARNING, "Verification failed",
		                 "The converted file did not match the source data and was removed.", dest);
	} else {
		dashModalMessage(DI_WARNING, "Conversion failed",
		                 "The source could not be read or the destination could not be written. Any incomplete output was removed.",
		                 dest);
	}
}


/* Non-destructive local backup recovery. Never overwrite an emulated card.
 * The MMCE driver does not guarantee safe rename semantics, so recover to
 * a new image on USB/HDD and use explicit separate card management later. */
static int recoveryTargetPath(const char *folder, char *dest, int capacity,
                              char *stage, int stage_capacity)
{
    int i, n, m;
    if (folder == NULL || !folder[0] || !strchr(folder, ':') ||
        (strncmp(folder, "mass", 4) && strncmp(folder, "usb", 3) &&
         strncmp(folder, "ata", 3) && strncmp(folder, "hdd", 3)))
        return 0;
    for (i = 1; i <= 999; i++) {
        size_t len = strlen(folder);
        n = snprintf(dest, capacity, "%s%sRECOVER-%03d.mcd",
                     folder, (len && folder[len - 1] != '/' &&
                              folder[len - 1] != ':') ? "/" : "", i);
        if (n <= 0 || n >= capacity)
            return 0;
        m = snprintf(stage, stage_capacity, "%s.PART", dest);
        if (m <= 0 || m >= stage_capacity)
            return 0;
        /* An interrupted recovery leaves .PART; never truncate it on retry. */
        if (!wleExists(dest) && !wleExists(stage))
            return 1;
    }
    return 0;
}

/* The firmware already supports ordinary MMCE filesystem file creation,
 * readback, and rename. Use ONLY a dedicated staging/holding directory:
 * this must never overlap the firmware's active MemoryCards/PS2 tree.
 * The produced snapshot is not installed or automatically activated. */
static int mmceImportCandidate(int unit, char *folder, int folder_size,
                               char *dest, int dest_size,
                               char *stage, int stage_size)
{
    int i, a, b, c;
    if (unit < 0 || unit > 1 || folder == NULL || dest == NULL ||
        stage == NULL || folder_size <= 0 || dest_size <= 0 || stage_size <= 0)
        return 0;
    a = snprintf(folder, folder_size, "mmce%d:/WLE-Recovered", unit);
    if (a <= 0 || a >= folder_size)
        return 0;
    for (i = 1; i <= 999; ++i) {
        b = snprintf(dest, dest_size, "%s/RECOVER-%03d.mcd", folder, i);
        if (b <= 0 || b >= dest_size)
            return 0;
        c = snprintf(stage, stage_size, "%s.PART", dest);
        if (c <= 0 || c >= stage_size)
            return 0;
        /* Never reuse a completed image or interrupted staging file. */
        if (!wleExists(dest) && !wleExists(stage))
            return 1;
    }
    return 0;
}

/* Publishing a NEW recovery file on stock sd2psXtd. A rename may be
 * unsupported even when the card permits create/read/write/close.
 * Never fall back if a destination exists or the stage disappeared. */
static int mmcePublishInactiveSnapshot(const char *stage, const char *dest)
{
    int copied;
    char remove_path[MAX_PATH];

    if (!stage || !dest || wleExists(dest))
        return 0;
    if (fileXioRename(stage, dest) >= 0)
        return mcCardValidateNoEcc(dest) == MC_CARD_EXPORT_OK;

    if (wleExists(dest) || !wleExists(stage))
        return 0;
    copied = mcCardBackupNoEccNewFile(stage, dest, cardExportProgress) ==
             MC_CARD_EXPORT_OK;
    if (!copied || mcCardValidateNoEcc(dest) != MC_CARD_EXPORT_OK)
        return 0;

    dashStrCopy(remove_path, stage, sizeof(remove_path));
    genRemove(remove_path); /* preserve verified output if cleanup fails */
    return 1;
}

static void opImportCardToMmce(void)
{
    static const char *const slots[] = {
        "MMCE slot 1 (mmce0:)", "MMCE slot 2 (mmce1:)"
    };
    FILEINFO *f;
    char source[MAX_PATH], folder[MAX_PATH], dest[MAX_PATH], stage[MAX_PATH];
    int unit, prep, r, pcsx2, fd;

    if (fb.files == NULL || fb.sel >= fb.n || fb.nmarked)
        return;
    f = &fb.files[fb.sel];
    if (isDir(f) || !fullPath(f, source, sizeof(source)))
        return;
    pcsx2 = genCmpFileExt(source, "PS2");
    if (!pcsx2 && !genCmpFileExt(source, "MCD"))
        return;

    /* Normal file transfer works through the shipped MMCE FS, but do not
     * read and write the same adapter or import from a live card image. */
    if (strncmp(source, "mass", 4) && strncmp(source, "usb", 3) &&
        strncmp(source, "ata", 3) && strncmp(source, "hdd", 3)) {
        dashModalMessage(DI_WARNING, "Use a verified external backup",
                         "Import from a local USB/HDD .mcd or .ps2. Back up a card outside MMCE first.",
                         source);
        return;
    }
    unit = dashModalChoice("Save a NEW image on which MMCE adapter?",
                           slots, 2, 0);
    if (unit < 0)
        return;
    if (snprintf(folder, sizeof(folder), "mmce%d:/WLE-Recovered", unit) >=
        (int)sizeof(folder))
        return;
    if (!dashModalConfirm("Import snapshot to the adapter?",
                          "Creates a new verified .mcd in MMCE's WLE-Recovered holding folder. It will NOT overwrite, switch or activate any memory card.",
                          "Import as new", 0))
        return;
    if (!prepareOp())
        return;
    prep = prepareTransferDeviceStacks(source, folder);
    if (prep != TRANSFER_STACK_READY) {
        dashModalMessage(DI_WARNING, "MMCE import unavailable",
                         prep == TRANSFER_STACK_INCOMPATIBLE ?
                         "Source and MMCE drivers cannot run together. Copy the snapshot to another USB/HDD device first." :
                         "Source or MMCE adapter could not be started.",
                         folder);
        return;
    }

    /* A dedicated folder outside MemoryCards/PS2 cannot become an active
     * backing file through ordinary numeric/GameID card selection. */
    fd = genDopen(folder);
    if (fd >= 0) {
        genDclose(fd);
    } else {
        if (genMkdir(folder, fileMode) < 0) {
            dashModalMessage(DI_WARNING, "Cannot create recovery folder",
                             "MMCE could not create WLE-Recovered. The adapter has not been changed otherwise.",
                             folder);
            return;
        }
        fd = genDopen(folder);
        if (fd < 0) {
            dashModalMessage(DI_WARNING, "Cannot open recovery folder",
                             "The MMCE recovery folder could not be verified.", folder);
            return;
        }
        genDclose(fd);
    }
    /* The folder may have been created while we were selecting the slot. */
    if (!mmceImportCandidate(unit, folder, sizeof(folder), dest,
                             sizeof(dest), stage, sizeof(stage))) {
        dashModalMessage(DI_WARNING, "No free MMCE recovery filename",
                         "No existing .mcd or .PART image was replaced.", folder);
        return;
    }

    dashLoadingBegin("Copying and verifying an inactive MMCE snapshot");
    r = pcsx2 ? mcCardImportPcsx2NewFile(source, stage, cardExportProgress) :
                mcCardBackupNoEccNewFile(source, stage, cardExportProgress);
    if (r == MC_CARD_EXPORT_OK &&
        mmcePublishInactiveSnapshot(stage, dest)) {
        dashLoadingEnd();
        dashModalMessage(DI_CHECK, "Snapshot stored on MMCE",
                         "Verified image saved in WLE-Recovered. This inactive holding area is not a selected game memory card.",
                         dest);
        return;
    }
    /* A partially written or ambiguous file remains in the holding area,
     * never in a firmware-selectable MemoryCards path. No auto-activation. */
    dashLoadingEnd();
    dashModalMessage(DI_WARNING, "MMCE import was not verified",
                     "The adapter's WLE-Recovered folder may contain an incomplete .PART or image. No active card was touched; inspect before retrying.",
                     dest);
}


/* Install a NEW numeric card without replacing any existing backing file.
 * SD2Cloud documents the stock sd2psXtd CardN/CardN-1.mcd layout. An
 * entire CardN directory must be absent before we claim its number:
 * another channel, unknown file or interrupted import reserves it. */
static int mmceSelectableCandidate(int unit, char *folder, int folder_size,
                                   char *dest, int dest_size,
                                   char *stage, int stage_size)
{
    int number, n, m, p, fd;
    if (unit < 0 || unit > 1 || !folder || !dest || !stage ||
        folder_size <= 0 || dest_size <= 0 || stage_size <= 0)
        return 0;
    for (number = 1; number <= 255; ++number) {
        n = snprintf(folder, folder_size, "mmce%d:/MemoryCards/PS2/Card%d",
                     unit, number);
        m = snprintf(dest, dest_size, "%s/Card%d-1.mcd", folder, number);
        p = snprintf(stage, stage_size, "%s.PART", dest);
        if (n <= 0 || n >= folder_size || m <= 0 || m >= dest_size ||
            p <= 0 || p >= stage_size)
            return 0;
        fd = genDopen(folder);
        if (fd >= 0) {
            genDclose(fd);
            continue; /* directory present, even if expected image is not */
        }
        if (!wleExists(dest) && !wleExists(stage))
            return number;
    }
    return 0;
}

/* The Game ID an image is named after: "SLUS-21050-1.mcd" or "SLUS-21050.mcd"
 * (the split's <ID>/<ID>-1.mcd). 0 for any other name. */
static int gameIdFromImageName(const char *path, char id[11])
{
    const char *name = strrchr(path, '/');
    char t[11];

    name = name != NULL ? name + 1 : path;
    if (strlen(name) < 11 || (name[10] != '.' && strncmp(name + 10, "-1.", 3) != 0))
        return 0;
    memcpy(t, name, 10);
    t[10] = 0;
    if (!mcGameIdValid(t))
        return 0;
    memcpy(id, t, 11);
    return 1;
}

/* Install a NEW card without replacing any existing backing file: a
 * numbered CardN (game_card 0) or the Game ID card the image is named
 * after (MemoryCards/PS2/<ID>/<ID>-1.mcd, game_card 1). Either way the
 * whole folder must be absent before it is claimed. */
static void opInstallMmceCard(int game_card)
{
    static const char *const slots[] = {
        "MMCE slot 1 (mmce0:)", "MMCE slot 2 (mmce1:)"
    };
    FILEINFO *f;
    char source[MAX_PATH], parent[MAX_PATH], folder[MAX_PATH];
    char dest[MAX_PATH], stage[MAX_PATH], message[256], id[11];
    int unit, number = 0, pcsx2, fd, prep, result;

    if (!fb.files || fb.sel >= fb.n || fb.nmarked)
        return;
    f = &fb.files[fb.sel];
    if (isDir(f) || !fullPath(f, source, sizeof(source)))
        return;
    pcsx2 = genCmpFileExt(source, "PS2");
    if (!pcsx2 && !genCmpFileExt(source, "MCD"))
        return;
    if (game_card && !gameIdFromImageName(source, id))
        return;

    /* Only external snapshots and the known neutral holding areas
     * (recovered snapshots, resized copies, new blank cards and Game ID
     * splits). Never read a card backing file through this action. */
    if (strncmp(source, "mass", 4) && strncmp(source, "usb", 3) &&
        strncmp(source, "ata", 3) && strncmp(source, "hdd", 3) &&
        strncmp(source, "mmce0:/WLE-Recovered/", 21) &&
        strncmp(source, "mmce1:/WLE-Recovered/", 21) &&
        strncmp(source, "mmce0:/WLE-Resized/", 19) &&
        strncmp(source, "mmce1:/WLE-Resized/", 19) &&
        strncmp(source, "mmce0:/WLE-New/", 15) &&
        strncmp(source, "mmce1:/WLE-New/", 15) &&
        strncmp(source, "mmce0:/WLE-GameID/", 18) &&
        strncmp(source, "mmce1:/WLE-GameID/", 18)) {
        dashModalMessage(DI_WARNING, "Use a recovered snapshot",
                         "Choose a USB/HDD .mcd/.ps2 or an image in WLE-Recovered, WLE-Resized, WLE-New or WLE-GameID. Never install from a live card file.",
                         source);
        return;
    }
    unit = dashModalChoice(game_card ? "Install the Game ID card on which MMCE adapter?" :
                                       "Install a NEW card on which MMCE adapter?",
                           slots, 2, 0);
    if (unit < 0)
        return;
    if (snprintf(parent, sizeof(parent), "mmce%d:/MemoryCards/PS2", unit) >=
        (int)sizeof(parent))
        return;
    if (game_card)
        snprintf(message, sizeof(message),
                 "Adds MemoryCards/PS2/%s/%s-1.mcd, which the adapter serves when that game starts. Only when %s has no card yet; nothing is replaced or selected. Do not remove power during installation.",
                 id, id, id);
    if (!dashModalConfirm(game_card ? "Install as a Game ID card?" : "Create a NEW selectable MMCE card?",
                          game_card ? message :
                          "Adds an unused numbered CardN-1.mcd; never replaces an existing card. Selection stays unchanged. Do not remove power during installation.",
                          game_card ? "Install" : "Create new card", 0))
        return;
    if (!prepareOp())
        return;
    prep = prepareTransferDeviceStacks(source, parent);
    if (prep != TRANSFER_STACK_READY) {
        dashModalMessage(DI_WARNING, "MMCE card installation unavailable",
                         prep == TRANSFER_STACK_INCOMPATIBLE ?
                         "The source and adapter require incompatible driver stacks." :
                         "Could not start the source or adapter driver.",
                         parent);
        return;
    }
    result = pcsx2 ? mcCardValidatePcsx2(source) : mcCardValidateNoEcc(source);
    if (result != MC_CARD_EXPORT_OK) {
        dashModalMessage(DI_WARNING, "Invalid source memory card",
                         "The selected image does not have valid PS2 memory card geometry and size.",
                         source);
        return;
    }
    fd = genDopen(parent);
    if (fd < 0) {
        dashModalMessage(DI_WARNING, "MMCE card hierarchy unavailable",
                         "Cannot inspect MemoryCards/PS2; no new card was created.",
                         parent);
        return;
    }
    genDclose(fd);

    if (game_card) {
        if (snprintf(folder, sizeof(folder), "%s/%s", parent, id) >= (int)sizeof(folder) ||
            snprintf(dest, sizeof(dest), "%s/%s-1.mcd", folder, id) >= (int)sizeof(dest) ||
            snprintf(stage, sizeof(stage), "%s.PART", dest) >= (int)sizeof(stage))
            return;
        fd = genDopen(folder);
        if (fd >= 0) {
            genDclose(fd);
            dashModalMessage(DI_WARNING, "This game already has a card",
                             "The adapter already holds a folder for this Game ID. Nothing was replaced; to use this card, install it as a NEW numbered card instead.",
                             folder);
            return;
        }
        if (wleExists(dest) || wleExists(stage) || genMkdir(folder, fileMode) < 0) {
            dashModalMessage(DI_WARNING, "Cannot reserve the Game ID folder",
                             "No existing card has been replaced.", folder);
            return;
        }
    } else {
        number = mmceSelectableCandidate(unit, folder, sizeof(folder),
                                         dest, sizeof(dest), stage, sizeof(stage));
        if (!number || genMkdir(folder, fileMode) < 0) {
            dashModalMessage(DI_WARNING, "Cannot reserve unused card number",
                             "No existing numbered card has been replaced.",
                             parent);
            return;
        }
    }
    fd = genDopen(folder);
    if (fd < 0) {
        dashModalMessage(DI_WARNING, "New card folder unavailable",
                         "The newly allocated folder could not be reopened.",
                         folder);
        return;
    }
    /* The stock firmware mkdir returns success even for an existing
     * directory. Refuse a card folder containing any prior entry. */
    {
        iox_dirent_t ent;
        int occupied;
        memset(&ent, 0, sizeof(ent));
        occupied = fileXioDread(fd, &ent) > 0;
        genDclose(fd);
        if (occupied) {
            dashModalMessage(DI_WARNING, "Card folder already occupied",
                             "This card folder contains data despite mkdir success; existing card data was left untouched.",
                             folder);
            return;
        }
    }
    if (wleExists(dest) || wleExists(stage)) {
        dashModalMessage(DI_WARNING, "Card filename already claimed",
                         "The adapter created a file during allocation. No existing image was overwritten.",
                         dest);
        return;
    }

    dashLoadingBegin("Installing verified NEW MMCE memory card");
    result = pcsx2 ? mcCardImportPcsx2NewFile(source, stage, cardExportProgress) :
                     mcCardBackupNoEccNewFile(source, stage, cardExportProgress);
    if (result == MC_CARD_EXPORT_OK &&
        mmcePublishInactiveSnapshot(stage, dest)) {
        dashLoadingEnd();
        if (game_card)
            snprintf(message, sizeof(message),
                     "Game ID card %s installed and verified. The adapter serves it when that game starts.", id);
        else
            snprintf(message, sizeof(message),
                     "New Card%d installed and verified. It is selectable but has NOT been activated.", number);
        dashModalMessage(DI_CHECK, "New MMCE card installed", message, dest);
        return;
    }
    dashLoadingEnd();
    /* The new directory is retained intentionally: an ambiguous write
     * must never be retried against a possibly existing backing image. */
    dashModalMessage(DI_WARNING, "New card installation unverified",
                     "Card folder may contain a partial .PART or .mcd. Do NOT select that card or start that game; inspect or back it up before cleanup.",
                     folder);
}

/* Reuse the same verified recovery path from MMCE Settings and the
 * File Browser. Neither entry point targets an emulated MMCE image. */
static void recoverCardFromPath(const char *chosen_source, const char *start_dir)
{
    char source[MAX_PATH], folder[MAX_PATH], dest[MAX_PATH], stage[MAX_PATH];
    int r, prep, pcsx2;
    char clean[MAX_PATH];

    if (chosen_source == NULL || chosen_source[0] == '\0' ||
        !strchr(chosen_source, ':') || strlen(chosen_source) >= sizeof(source))
        return;
    dashStrCopy(source, chosen_source, sizeof(source));
    pcsx2 = genCmpFileExt(source, "PS2");
    if (!pcsx2 && !genCmpFileExt(source, "MCD")) {
        dashModalMessage(DI_WARNING, "Choose a memory-card snapshot",
                         "Select a complete .mcd or PCSX2 .ps2 card image.", source);
        return;
    }
    if (!prepareOp())
        return;
    if (!ensurePathDeviceStackReady(source)) {
        dashModalMessage(DI_WARNING, "Source is unavailable",
                         "Could not start the device containing the selected card image.",
                         source);
        return;
    }
    r = pcsx2 ? mcCardValidatePcsx2(source) : mcCardValidateNoEcc(source);
    if (r != MC_CARD_EXPORT_OK) {
        dashModalMessage(DI_WARNING, "Invalid memory-card image",
                         "The file's PS2 memory-card header, geometry or size is invalid. No recovery file was created.",
                         source);
        return;
    }

    dashStrCopy(folder, start_dir != NULL ? start_dir : "", sizeof(folder));
    if (!dashPickPath("Recover to a new image on USB / HDD",
                      folder, DASH_PICK_FOLDER, NULL, folder, sizeof(folder)))
        return;
    if (!recoveryTargetPath(folder, dest, sizeof(dest), stage, sizeof(stage))) {
        dashModalMessage(DI_WARNING, "Choose a different recovery folder",
                         "Recovery requires a writable USB/HDD folder with a free filename. MMCE and memory-card destinations are excluded.",
                         folder);
        return;
    }
    if (!dashModalConfirm("Recover backup as a separate card image?",
                          "A new verified .mcd will be created. No existing or active MMCE card image will be replaced or selected.",
                          "Recover", 0))
        return;
    prep = prepareTransferDeviceStacks(source, dest);
    if (prep != TRANSFER_STACK_READY) {
        dashModalMessage(DI_WARNING, "Recovery device unavailable",
                         prep == TRANSFER_STACK_INCOMPATIBLE ?
                         "The source and recovery devices require incompatible driver stacks." :
                         "The recovery destination could not be started.", folder);
        return;
    }
    /* Recheck the chosen name: device state may change while picker is open. */
    if (wleExists(dest) || wleExists(stage)) {
        dashModalMessage(DI_WARNING, "Recovery filename already exists",
                         "The selected name was claimed. Nothing was replaced; retry to select a fresh name.",
                         dest);
        return;
    }

    dashLoadingBegin("Recovering verified memory-card image");
    r = pcsx2 ? mcCardImportPcsx2(source, stage, cardExportProgress) :
                mcCardBackupNoEcc(source, stage, cardExportProgress);
    /* Export has already compared the complete output to its source.
     * Publish only after read-back verification succeeds. */
    if (r == MC_CARD_EXPORT_OK &&
        !wleExists(dest) && fileXioRename(stage, dest) >= 0) {
        dashLoadingEnd();
        dashModalMessage(DI_CHECK, "Card image recovered and verified",
                         "The recovered card is a new .mcd file. Existing and active cards were not changed.",
                         dest);
        return;
    }
    snprintf(clean, sizeof(clean), "%s", stage);
    genRemove(clean);
    dashLoadingEnd();
    dashModalMessage(DI_WARNING, "Card recovery failed",
                     "No existing card was changed. The incomplete recovery image was removed if possible.",
                     dest);
}

static void opRecoverCard(void)
{
    FILEINFO *f;
    char source[MAX_PATH];

    if (fb.files == NULL || fb.sel >= fb.n)
        return;
    f = &fb.files[fb.sel];
    if (isDir(f) || fb.nmarked || !fullPath(f, source, sizeof(source)))
        return;
    recoverCardFromPath(source, fb.dir);
    refresh();
}

/* MMCE Settings selects a source snapshot first; the common File Browser
 * implementation then validates and publishes a separate verified copy. */
void dashBrowserRecoverCardPath(const char *source)
{
    recoverCardFromPath(source, dashCfg.igr_backup_path);
}

static void opBackupSelectedMmceCard(void)
{
    MmceBackupStats stats;
    MmceBackupOptions options = {dashCfg.mmce_backup_keep, dashCfg.mmce_backup_format, 1, dashCfg.mmce_backup_saves};
    char source[MAX_PATH], folder[MAX_PATH], msg[192];
    int unit = mmceUnitFromPath(fb.dir), prep, r;
    FILEINFO *f;

    if (unit < 0 || fb.files == NULL || fb.sel >= fb.n || fb.nmarked)
        return;
    f = &fb.files[fb.sel];
    if (isDir(f) || !genCmpFileExt(f->name, "MCD") ||
        !fullPath(f, source, sizeof(source)))
        return;

    dashStrCopy(folder, dashCfg.igr_backup_path[0] ?
                dashCfg.igr_backup_path : "", sizeof(folder));
    if (!dashPickPath("Parent folder for MMCE card history", folder,
                      DASH_PICK_FOLDER, NULL, folder, sizeof(folder)))
        return;
    if (strncmp(folder, "mass", 4) && strncmp(folder, "usb", 3) &&
        strncmp(folder, "ata", 3) && strncmp(folder, "hdd", 3)) {
        dashModalMessage(DI_WARNING, "Choose USB or HDD storage",
                         "Card history must be written outside MMCE, on USB or HDD.",
                         folder);
        return;
    }
    if (!prepareOp())
        return;
    prep = prepareTransferDeviceStacks(source, folder);
    if (prep != TRANSFER_STACK_READY) {
        dashModalMessage(DI_WARNING, "Card backup device unavailable",
                         prep == TRANSFER_STACK_INCOMPATIBLE ?
                         "The MMCE card and backup destination need incompatible drivers." :
                         "The source or backup destination could not be started.",
                         folder);
        return;
    }

    dashLoadingBegin("Backing up selected MMCE card");
    r = mmceBackupCardPath(unit, source, folder, &options, NULL, &stats);
    dashLoadingEnd();
    if (r < 0 || stats.failed) {
        dashModalMessage(DI_WARNING, "Card history backup failed",
                         "No MMCE card was changed. Check the card image and destination.",
                         source);
    } else if (stats.save_failed) {
        dashModalMessage(DI_WARNING, "Card backed up; some save versions failed",
                         "The card's history is current. Saves that could not be kept as .psu versions are tried again next time.",
                         source);
    } else if (stats.unchanged) {
        dashToast(DASH_TOAST_INFO, "Card unchanged; existing verified history retained");
    } else {
        snprintf(msg, sizeof(msg), "%d verified snapshot added to MMCE backup history.",
                 stats.backed_up);
        dashToast(DASH_TOAST_OK, msg);
    }
    refresh();
}

static void opNewIcon(void)
{
	char title[40], text[40];
	int r;

	if (filerConfirmExploitModify(fb.dir, NULL) <= 0)
		return;
	dashStrCopy(title, LNG(Icon_Title), sizeof(title));
	if (!dashModalKeyboard("Icon title (shown in the browser)", title, 32) || title[0] == '\0')
		return;
	dashStrCopy(text, LNG(IconText), sizeof(text));
	if (!dashModalKeyboard("Icon text (drawn on the icon)", text, 32))
		return;
	if (!prepareOp())
		return;
	fb.msg[0] = '\0';
	dashLoadingBegin("Creating the icon");
	r = filerCreateFolderIcon(fb.dir, title, text, fb.msg, sizeof(fb.msg));
	opDone();
	if (r < 0)
		dashModalMessage(DI_WARNING, "Icon not created", fb.msg, fb.dir);
	else if (r > 0)
		dashToast(DASH_TOAST_OK, "icon.sys and icon.icn created");
	refresh();
}

//--------------------------------------------------------------
// Folder dates (memory card roots and hdd0:/__common)
//--------------------------------------------------------------
static int tsChoose(const char *title, const char **labels, int count)
{
	static const char *const details[] = {"edit dates yourself", "oldest first by name", "newest first by name", "SAS layout", "set selected MC folder to 2099"};
	DashMenuItem items[8];
	int i;

	if (count > 8)
		count = 8;
	for (i = 0; i < count; i++) {
		items[i].icon = DI_CLOCK;
		items[i].label = labels[i];
		items[i].detail = i < 4 ? details[i] : NULL;
		items[i].disabled = 0;
	}
	return dashModalMenu(title, fb.dir, items, count, 0);
}

static void tsProgress(int done, int total, const char *folder)
{
	if (!dashLoadingActive())
		dashLoadingBegin("Updating folder dates");
	dashLoadingStatus(folder ? folder : "", done, total);
}

#define TS_ROWS 9
#define TS_ROW_H 22.0f
#define TS_LIST_H ((TS_ROWS + 1) * TS_ROW_H)

/* The selected folder owns half a blank row on each side, including edges. */
static float tsRowY(float list_y, int index, int top, int selected)
{
	float extra = index < selected ? 0.0f : index == selected ? 0.5f : 1.0f;
	return list_y + (index - top + extra) * TS_ROW_H;
}

/* Only the edited folder changes rank. Carry its current visual position
 * through that move so every row keeps its identity while the model sorts. */
static void tsMoveRow(float *rows, int from, int to)
{
	float moving;

	if (rows == NULL || from == to)
		return;
	moving = rows[from];
	if (from < to)
		memmove(&rows[from], &rows[from + 1], (to - from) * sizeof(*rows));
	else
		memmove(&rows[to + 1], &rows[to], (from - to) * sizeof(*rows));
	rows[to] = moving;
}

/* native date editor: the folders newest first, the edited one moving as
 * its date changes */
static void tsDrawHints(float x, float y, float w)
{
	const DashHint hints[] = {
	    {DI_DPAD_UD, NULL, "Date value"},
	    {DI_BTN_L1, NULL, "Prev folder"}, {DI_BTN_L2, NULL, "Next folder"},
	    {DI_BTN_R1, NULL, "Move up"}, {DI_BTN_R2, NULL, "Move down"},
	    {dashOkIcon(), NULL, "Apply"}, {dashBackIcon(), NULL, "Cancel"}
	};
	int i;

	/* Two compact rows keep controls and long translations inside the panel.
	 * Upper row sits below the list, lower row stays at the bottom margin. */
	for (i = 0; i < (int)(sizeof(hints) / sizeof(hints[0])); i++) {
		int upper = i < 3;
		int col = upper ? i : i - 3;
		float slot = w / (upper ? 3.0f : 4.0f);
		float bx = x + slot * col;
		float by = upper ? y - 22.0f : y;
		float button = dashDrawButton(bx, by, hints[i].button, NULL);

		dashTextFit(bx + button + 4.0f, dashButtonTextY(by, DASH_FS_SMALL),
		            slot - button - 8.0f, localizeDashboardText(hints[i].label),
		            DASH_FS_SMALL, DASH_C_TEXT2);
	}
}

static void tsDrawFolderRow(const FilerDateEditor *e, int index, int selected, float x, float y, float w)
{
	const FILEINFO *folder = &e->folders[index];
	float center_y = y + TS_ROW_H * 0.5f;
	float text_y = center_y - 16.0f * DASH_FS_SMALL;
	char date[40];
	int offset = 0, length = 0;
	float date_x, field_x = 0.0f, field_w = 0.0f;
	int changed = filerDateEditorChanged(e, index);
	DashColor col = selected ? DASH_C_TEXT : DASH_C_TEXT2;

	filerDateEditorFormat(&folder->stats._Modify, date, sizeof(date));
	date_x = x + w - 28 - dashTextWidth(date, DASH_FS_SMALL);
	if (selected) {
		dashDrawSelection(x + 16, y + 1, w - 32, TS_ROW_H - 2, 6, 1.0f);
		filerDateEditorFieldRange(e->position, &offset, &length);
		if (offset >= 0 && length > 0 && offset + length <= (int)strlen(date)) {
			field_x = date_x + dashTextWidthN(date, offset, DASH_FS_SMALL);
			field_w = dashTextWidthN(date + offset, length, DASH_FS_SMALL);
			dashPanel(field_x - 2, y + 1, field_w + 4, TS_ROW_H - 2, 3,
			          dashColorA(DASH_C_ACCENT, 0.20f));
			dashPanelBorder(field_x - 2, y + 1, field_w + 4, TS_ROW_H - 2, 3,
			                dashColorA(DASH_C_ACCENT, 0.90f));
		}
	}
	dashIcon(changed ? DI_CLOCK : DI_FOLDER, x + 24, center_y - 7, 14, changed ? DASH_C_OK : col);
	dashTextFit(x + 46, text_y, date_x - (x + 46) - 16, folder->name, DASH_FS_SMALL, col);
	dashTextRight(x + w - 28, text_y, date, DASH_FS_SMALL, col);
}

/* Edit directly in the selected folder's existing timestamp column. */
static int tsEdit(FilerDateEditor *e)
{
	const float w = 580.0f, h = 372.0f;
	const float x = (DASH_VW - w) * 0.5f, y = (DASH_VH - h) * 0.5f;
	const float list_y = y + 70.0f;
	int nfields = filerDateEditorFieldCount(), top = 0, idx, i;
	float open = 0.0f, camera;
	float *rows = e->count > 0 ? (float *)calloc((size_t)e->count, sizeof(*rows)) : NULL;
	DashInput in;

	idx = filerDateEditorSync(e);
	if (idx < 0)
		idx = 0;
	top = listCenteredTop(idx, e->count, TS_ROWS);
	camera = top * TS_ROW_H;
	if (rows != NULL) {
		for (i = 0; i < e->count; i++)
			rows[i] = tsRowY(0, i, 0, idx);
	}
	dashInputFlush();
	while (1) {
		u32 edits;
		int from, navigation_wrap;
		float dt, speed, blend;

		dashInputPoll(&in);
		if (dashDashboardPending()) {
			free(rows);
			return 0;
		}
		if (in.pressed & DASH_IN_BACK) {
			free(rows);
			dashSoundPlay(DASH_SND_CANCEL);
			dashInputFlush();
			return 0;
		}
		if (in.pressed & DASH_IN_OK) {
			free(rows);
			dashSoundPlay(DASH_SND_CONFIRM);
			dashInputFlush();
			return 1;
		}
		navigation_wrap = e->count > 1 &&
		                  (((in.pressed & DASH_IN_L1) && idx == 0) ||
		                   (!(in.pressed & DASH_IN_L1) && (in.pressed & DASH_IN_L2) && idx == e->count - 1));
		if (in.pressed & DASH_IN_L1)
			filerDateEditorSelect(e, -1);
		else if (in.pressed & DASH_IN_L2)
			filerDateEditorSelect(e, 1);
		if (in.pressed & (DASH_IN_L1 | DASH_IN_L2)) {
			idx = filerDateEditorSync(e);
			if (idx < 0)
				idx = 0;
		}
		from = idx;
		if (in.pressed & DASH_IN_LEFT)
			e->position = (e->position + nfields - 1) % nfields;
		if (in.pressed & DASH_IN_RIGHT)
			e->position = (e->position + 1) % nfields;
		edits = in.pressed | in.text_repeat;
		if (edits & DASH_IN_UP)
			filerDateEditorAdjust(e, 1);
		else if (edits & DASH_IN_DOWN)
			filerDateEditorAdjust(e, -1);
		if (in.pressed & DASH_IN_R1)
			filerDateEditorMoveNextTo(e, 1);
		if (in.pressed & DASH_IN_R2)
			filerDateEditorMoveNextTo(e, 0);
		if ((in.pressed & (DASH_IN_LEFT | DASH_IN_RIGHT | DASH_IN_L1 | DASH_IN_R1 | DASH_IN_L2 | DASH_IN_R2)) ||
		    (edits & (DASH_IN_UP | DASH_IN_DOWN)))
			dashSoundPlay(DASH_SND_CURSOR);

		idx = filerDateEditorSync(e);
		if (idx < 0)
			idx = 0;
		tsMoveRow(rows, from, idx);
		top = listCenteredTop(idx, e->count, TS_ROWS);
		dt = dashVisualUpdate();
		speed = 14.0f * dashAnimSpeed();
		open = dashApproach(open, 1.0f, 16.0f * dashAnimSpeed(), dt);
		if (rows != NULL) {
			/* Navigation wraps directly to the other endpoint; timestamp
			 * edits still animate through the folders whose order changes. */
			if (navigation_wrap) {
				camera = top * TS_ROW_H;
				for (i = 0; i < e->count; i++)
					rows[i] = tsRowY(0, i, 0, idx);
			}
			/* Share one easing factor across the list, even for large folders. */
			blend = dashApproach(0.0f, 1.0f, speed, dt);
			camera = dashApproach(camera, top * TS_ROW_H, speed, dt);
			for (i = 0; i < e->count; i++) {
				float target = tsRowY(0, i, 0, idx);
				float delta = target - rows[i];
				rows[i] = delta > -0.01f && delta < 0.01f ? target : rows[i] + delta * blend;
			}
		} else
			camera = top * TS_ROW_H;
		{
			float oe = dashEaseOutCubic(open);

			dashRenderScene();
			dashModalBackdrop(oe);
			dashGfxPushAlpha(oe);
			dashModalPanel(x, y, w, h, oe);
			dashIcon(DI_CLOCK, x + 24, y + 18, 24, DASH_C_ACCENT);
			dashTextS(x + 58, y + 20, "Folder dates", DASH_FS_LABEL, DASH_C_TEXT);
			dashTextFit(x + 58, y + 46, w - 82, fb.dir, DASH_FS_CAPTION, DASH_C_TEXT3);
			dashGfxScissor(x + 14, list_y, w - 28, TS_LIST_H);
			/* Include rows entering/leaving the viewport until their slide ends.
			 * Draw the edited folder last to keep it visible during crossings. */
			for (i = 0; i < e->count; i++) {
				float ry = rows != NULL ? list_y + rows[i] - camera : tsRowY(list_y, i, top, idx);
				if (i != idx && ry + TS_ROW_H > list_y && ry < list_y + TS_LIST_H)
					tsDrawFolderRow(e, i, 0, x, ry, w);
			}
			if (idx < e->count) {
				float ry = rows != NULL ? list_y + rows[idx] - camera : tsRowY(list_y, idx, top, idx);
				tsDrawFolderRow(e, idx, 1, x, ry, w);
			}
			dashGfxScissorReset();
			dashDrawScrollbar(x + w - 16, list_y, TS_LIST_H, camera / TS_ROW_H, TS_ROWS, e->count);
			tsDrawHints(x + 24, y + h - 36, w - 48);
			dashGfxPopAlpha();
		}
		dashGfxPresent();
	}
}

static const FilerTimestampUi dash_timestamp_ui = {tsChoose, tsProgress, tsEdit};

/* The root-safe *Tuna Date option is nested under Folder dates, alongside
 * manual editing and automatic ordering, like upstream wLaunchELF_R3Z. */
static void opTimestamps(void)
{
	FILEINFO *f = fb.sel < fb.n ? &fb.files[fb.sel] : NULL;
	int r;

	if (!prepareOp())
		return;
	fb.msg[0] = '\0';
	filerTimestampUi = &dash_timestamp_ui;
	r = time_manip_organize(fb.dir, f, fb.msg);
	filerTimestampUi = NULL;
	opDone();
	if (fb.msg[0])
		dashToast(r < 0 || strstr(fb.msg, "error") || strstr(fb.msg, "failed") ? DASH_TOAST_WARN : DASH_TOAST_OK, fb.msg);
	refresh();
}

/* The classic "launch with arguments": the text file's lines become the
 * arguments of the next application started from here. */
static void opUseArgs(const FILEINFO *f)
{
	char path[MAX_PATH];

	if (f == NULL || !fullPath(f, path, sizeof(path)))
		return;
	fb.msg[0] = '\0';
	if (LaunchArgsLoadFromFile(path, fb.msg, sizeof(fb.msg)) > 0) {
		fb.args_loaded = 1;
		dashToast(DASH_TOAST_OK, "Arguments loaded: now choose the application to start");
	} else
		dashModalMessage(DI_WARNING, "No arguments loaded", fb.msg[0] ? fb.msg : "The file has no usable arguments.", f->name);
}

#define PATHPAD_SLOTS 30

/* the bookmarked folders; returns how many, with their slots in idx */
static int bookmarkItems(DashMenuItem *items, int *idx, int first)
{
	int n = first, i;

	for (i = 0; i < PATHPAD_SLOTS; i++) {
		if (!PathPad[i][0])
			continue;
		items[n].icon = DI_STAR;
		items[n].label = PathPad[i];
		items[n].detail = NULL;
		items[n].disabled = 0;
		idx[n++] = i;
	}
	return n - first;
}

static void addBookmark(void)
{
	DashMenuItem items[PATHPAD_SLOTS];
	int idx[PATHPAD_SLOTS], i, slot = -1, n, r;

	for (i = 0; i < PATHPAD_SLOTS; i++) {
		if (!strcmp(PathPad[i], fb.dir)) {
			dashToast(DASH_TOAST_INFO, "This folder is already bookmarked");
			return;
		}
		if (slot < 0 && !PathPad[i][0])
			slot = i;
	}
	if (slot < 0) {
		/* all 30 slots used: replace one */
		n = bookmarkItems(items, idx, 0);
		r = dashModalMenu("Replace which bookmark?", fb.dir, items, n, 0);
		if (r < 0)
			return;
		slot = idx[r];
	}
	dashStrCopy(PathPad[slot], fb.dir, MAX_PATH);
	if (dashSettingsSaveCnf())
		dashToast(DASH_TOAST_OK, "Folder bookmarked");
}

static void removeBookmark(void)
{
	DashMenuItem items[PATHPAD_SLOTS];
	int idx[PATHPAD_SLOTS], n, r;

	n = bookmarkItems(items, idx, 0);
	r = dashModalMenu("Remove which bookmark?", NULL, items, n, 0);
	if (r < 0)
		return;
	PathPad[idx[r]][0] = '\0';
	if (dashSettingsSaveCnf())
		dashToast(DASH_TOAST_OK, "Bookmark removed");
}

/* the PathPad bookmarks: jump to one, bookmark this folder, remove one */
static void opBookmark(void)
{
	DashMenuItem items[PATHPAD_SLOTS + 2];
	int idx[PATHPAD_SLOTS + 2], n = 0, count, r;
	int can_edit = !setting->PathPad_Lock;
	int in_folder = fb.dir[0] && !isMisc(fb.dir);

	if (can_edit && in_folder) {
		items[n].icon = DI_PLUS, items[n].label = "Bookmark this folder", items[n].detail = NULL, items[n].disabled = 0;
		idx[n++] = -1;
	}
	count = bookmarkItems(items, idx, n + (can_edit ? 1 : 0));
	if (can_edit && count > 0) {
		items[n].icon = DI_CLOSE, items[n].label = "Remove a bookmark...", items[n].detail = NULL, items[n].disabled = 0;
		idx[n++] = -2;
	}
	n += count;
	if (n == 0) {
		dashModalMessage(DI_STAR, "No bookmarks", setting->PathPad_Lock ? "Bookmarks are locked (Settings > Launching)." : "Open a folder, then choose Bookmark this folder.", NULL);
		return;
	}
	r = dashModalMenu("Bookmarks", setting->PathPad_Lock ? "locked" : NULL, items, n, 0);
	if (r < 0)
		return;
	if (idx[r] == -1) {
		addBookmark();
		return;
	}
	if (idx[r] == -2) {
		removeBookmark();
		return;
	}
	r = idx[r];
	if (strchr(PathPad[r], ':') == NULL) {
		dashToast(DASH_TOAST_WARN, "This bookmark is not a folder path");
		return;
	}
	{
		char dir[MAX_PATH];
		int len;

		dashStrCopy(dir, PathPad[r], sizeof(dir) - 1);
		len = strlen(dir);
		if (len > 0 && dir[len - 1] != '/' && dir[len - 1] != ':')
			strcat(dir, "/");
		else if (len > 0 && dir[len - 1] == ':')
			strcat(dir, "/");
		openDir(dir, NULL);
	}
}

#if defined(ETH) && defined(WLE_NATIVE_CLOUD) && defined(EXFAT)
static int hddAppTarget(char *path, int size)
{
	int idx[2];
	if (targets(idx, 2) != 1) return 0;
	const FILEINFO *file = &fb.files[idx[0]];
	return !isDir(file) && fullPath(file, path, size) && genCmpFileExt(path, "PSU");
}
#endif

/* Where a file on a FAT or exFAT volume sits: how many runs of clusters it takes, and for a game
 * image, whether Neutrino and the OPL core can start it. A chain that could not be followed is a read
 * or allocation-table problem, never shown as fragmentation. */
static void opFileLayout(const char *path, const char *name)
{
	static const char *const types[] = {"?", "FAT12", "FAT16", "FAT32", "exFAT"};
	char body[640];
	BdmfsLayout layout;
	int fd, n, known;

	fd = genOpen(path, FIO_O_RDONLY);
	if (fd < 0) {
		snprintf(body, sizeof(body), "%s could not be opened (error %d).", name, fd);
		dashModalMessage(DI_WARNING, "File layout", body, NULL);
		return;
	}
	known = genFileLayout(fd, path, &layout);
	genClose(fd);
	if (!known) {
		dashModalMessage(DI_INFO, "File layout", "This drive's file system cannot report where the file sits.", NULL);
		return;
	}
	n = snprintf(body, sizeof(body), "%s\n%llu bytes\n%s, clusters of %u KB\n", name, (unsigned long long)layout.size,
	             layout.fs_type < 5 ? types[layout.fs_type] : types[0], layout.cluster_bytes / 1024);
	if (layout.fragments == -EIO)
		snprintf(body + n, sizeof(body) - n,
		         "The drive did not answer a read of its allocation table (error %d). This is not fragmentation: "
		         "check the drive's cable and power, then try again.", layout.fragments);
	else if (layout.fragments == -ENODEV)
		snprintf(body + n, sizeof(body) - n,
		         "The drive is no longer available (error %d). Reconnect the drive, then try again.", layout.fragments);
	else if (layout.fragments < 0)
		snprintf(body + n, sizeof(body) - n,
		         "The drive's allocation table does not match this file (error %d). This is not fragmentation: "
		         "run a disk check on a PC before you use this file.", layout.fragments);
	else if (layout.fragments == 0)
		snprintf(body + n, sizeof(body) - n, "Empty: it takes no space on the drive.");
	else if (genIsGameImage(path))
		snprintf(body + n, sizeof(body) - n, "%d piece%s on the drive. Neutrino and the OPL core start a game image in at most %d: %s",
		         layout.fragments, layout.fragments == 1 ? "" : "s", GEN_LOADER_MAX_FRAGMENTS,
		         layout.fragments <= GEN_LOADER_MAX_FRAGMENTS ? "that is within the limit." : "defragment the drive on a PC.");
	else
		snprintf(body + n, sizeof(body) - n, "%d piece%s on the drive.", layout.fragments, layout.fragments == 1 ? "" : "s");
	dashModalMessage(layout.fragments < 0 || (genIsGameImage(path) && layout.fragments > GEN_LOADER_MAX_FRAGMENTS) ? DI_WARNING : DI_INFO,
	                 "File layout", body, NULL);
}

static void actionsMenu(void)
{
	FILEINFO *f = (fb.dir[0] && !isMisc(fb.dir) && fb.sel < fb.n) ? &fb.files[fb.sel] : NULL;
	FILEINFO none;
	char path[MAX_PATH], en[NUM_MENU];
	const char *psu_label;
	int in_folder = fb.dir[0] && !isMisc(fb.dir);
	int is_elf = 0, has_target = (fb.nmarked > 0 || f != NULL);
	DashMenuItem items[70 + MC_UNITS];
	int ids[sizeof(items) / sizeof(items[0])], n = 0, r, ps1_type = 0;
	char extract_labels[MC_UNITS][32];
	char marked[24], sort_detail[48];
#ifdef MMCE
	int sw_card, sw_chan;
	char game_id[11];
#endif
	int ps1_idx[16], nsave = 0, npsu = 0;
	static int sv_idx[MAX_ENTRY];
	enum {
		F_OPEN,
		F_RIPTOPL,
		F_COPY,
		F_CUT,
		F_PASTE,
		F_PASTE_RENAME,
		F_ARCHIVE,
		F_PSU,
		F_IMPORT_SAVES,
		F_DELETE,
		F_RENAME,
		F_NEWDIR,
		F_NEW_BLANK_CARD,
		F_PS1_CARD_FROM,
		F_ALL_SAVES,
		F_BACKUP_REAL_CARD,
		F_RESTORE_REAL_CARD,
		F_PROTECT_SAVE,
		F_SAVE_LIBRARY,
		F_NEWICON,
		F_SIZE,
		F_LAYOUT,
		F_EDIT,
		F_HEX,
		F_ARGS,
		F_TITLECFG,
		F_VMC0,
		F_VMC1,
		F_BACKUP_ALL_MMCE,
		F_BACKUP_SELECTED_MMCE,
		F_BACKUP_ACTIVE_MMCE,
		F_EXPORT_ACTIVE_MMCE_PS2,
		F_CARD_CONTENTS,
		F_CONVERT_SAVE,
		F_UNZIP,
		F_CONVERT_PS1,
		F_RESTORE_PS1,
		F_MMCE_ACTIVE,
		F_MMCE_SWITCH,
		F_BACKUP_MCD,
		F_EXPORT_PS2,
		F_IMPORT_MCD,
		F_RECOVER_NEW_MCD,
		F_IMPORT_TO_MMCE_NEW,
		F_INSTALL_NEW_MMCE_CARD,
		F_INSTALL_GAMEID_MMCE_CARD,
		F_DATES,
		F_SELALL,
		F_INVERT,
		F_CLEARSEL,
		F_USE_ARGS,
		F_CLEAR_ARGS,
		F_VIEW,
		F_SORT,
		F_BOOKMARK,
		F_HOME,
		F_REFRESH,
		F_HDD_APP,
		F_EXTRACT_SAVE_TO_MC /* The MC_UNITS IDs starting here encode the target unit. */
	};
	static const char *const show_names[] = {"File names", "Names and details", "Game titles and details", "Game titles"};
	static const char *const sort_names[FB_SORT_COUNT] = {"As stored", "Name", "Game title", "Size", "Date-Time", "Kind", "Type"};
	static const char *const direction_names[] = {"Ascending", "Descending"};

	/* the same rules as the classic menu: read-only devices, partition
	 * lists, the clipboard, protected system folders */
	memset(&none, 0, sizeof(none));
	strcpy(none.name, "..");
	memset(en, 0, sizeof(en));
	if (in_folder)
		filerMenuEnables(fb.dir, f != NULL ? f : &none, fb.nmarked, en);
	psu_label = in_folder ? filerPsuPasteLabel(fb.dir) : NULL;
	if (f != NULL && !isDir(f) && fullPath(f, path, sizeof(path)))
		is_elf = genCmpFileExt(path, "ELF");
	snprintf(marked, sizeof(marked), "%d selected", fb.nmarked);
	if (fb_sort == FB_SORT_STORED || fb_sort == FB_SORT_TYPE)
		snprintf(sort_detail, sizeof(sort_detail), "%s", sort_names[fb_sort]);
	else
		snprintf(sort_detail, sizeof(sort_detail), "%s, %s", sort_names[fb_sort], direction_names[fb_sort_desc ? 1 : 0]);
#define ADD(ic, lab, det, dis, id) \
	(items[n].icon = (ic), items[n].label = (lab), items[n].detail = (det), items[n].disabled = (dis), ids[n++] = (id))
	if (f != NULL) {
		int open_disabled = 0;
		if (!isDir(f) && isPcCardCfPath(fb.dir)) {
			if (genCmpFileExt(f->name, "ELF") || genCmpFileExt(f->name, "XLF") ||
			    genCmpFileExt(f->name, "KELF") || genCmpFileExt(f->name, "VCD") ||
			    genCmpFileExt(f->name, "ISO") || genCmpFileExt(f->name, "CUE"))
				open_disabled = 1;
		}
		ADD(isDir(f) ? DI_FOLDER : DI_PLAY, isDir(f) ? "Open" : "Open / start",
		    open_disabled ? "Direct launch unsupported" : NULL, open_disabled, F_OPEN);
		/* A separate loader next to Neutrino, set per game in RiptOPL settings; Open / start follows it. */
		if (!isDir(f) && fb.nmarked == 0 && IsNeutrinoIsoPath(f->name) && !(setting != NULL && setting->disable_riptopl))
			ADD(DI_SETTINGS, "RiptOPL settings", "loader and pad options", 0, F_RIPTOPL);
	}
	if (in_folder) {
		ADD(DI_COPY, "Copy", fb.nmarked ? marked : NULL, !has_target || !en[COPY], F_COPY);
		ADD(DI_CUT, "Cut", fb.nmarked ? marked : NULL, !has_target || !en[CUT], F_CUT);
		ADD(DI_PLUS, "Paste here", nclipFiles > 0 ? (browser_cut ? "move" : "copy") : NULL, !en[PASTE], F_PASTE);
		if (en[PASTE])
			ADD(DI_PASTE_RENAME, "Paste with new names...", NULL, 0, F_PASTE_RENAME);
		if (psu_label != NULL && en[PSUPASTE])
			ADD(DI_ARCHIVE_EXTRACT, psu_label, NULL, 0, F_PSU);
		/* copied save folders, each as its own archive here (saildot4k's Create archive) */
		if (en[PASTE] && clipFoldersOnly() && strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3))
			ADD(DI_ARCHIVE_CREATE, "Create archive...", nclipFiles > 1 ? "One .psu, .psv, .cbs or .zip per copied save" :
			                                                 ".psu, .psv, .cbs or .zip of the copied save", 0, F_ARCHIVE);
		{
			static int psu_idx[MAX_ENTRY];
			int count, unit, source_unit = mcPathUnit(fb.dir);

			npsu = psuTargets(psu_idx, MAX_ENTRY);
			count = npsu;
			if (count == 0 && source_unit < 0 && strncmp(fb.dir, "vmc", 3))
				count = saveFileTargets(psu_idx, MAX_ENTRY);
			/* Show empty built-in slots as before. Extra slots follow the
			 * device list and appear only when a card has answered. */
			for (unit = 0; count > 0 && unit < MC_UNITS; unit++) {
				int type = 0, present, ok;

				if (unit == source_unit)
					continue;
				present = filerRootMcPresent(unit, &type, NULL);
				ok = present > 0 && type == sceMcTypePS2;
				if (MC_UNIT_SLOT(unit) == 0)
					snprintf(extract_labels[unit], sizeof(extract_labels[unit]), "Extract to mc%d:/", unit);
				else if (present == 1)
					snprintf(extract_labels[unit], sizeof(extract_labels[unit]), "Extract to mc%d:/ (%d-%c)",
					         unit, MC_UNIT_PORT(unit) + 1, 'A' + MC_UNIT_SLOT(unit));
				else
					continue;
				ADD(DI_MC, extract_labels[unit],
				    ok ? (count > 1 ? marked : "straight onto the card") : present > 0 ? "not a PS2 card" : "no card",
				    !ok, F_EXTRACT_SAVE_TO_MC + unit);
			}
		}
		if ((nsave = saveFileTargets(sv_idx, MAX_ENTRY)) > 0)
			ADD(DI_PLUS, "Import into a card image...", ".psu, .max, .cbs, .sps, .xps, .psv, Blaze; mixed", 0,
			    F_IMPORT_SAVES);
		ADD(DI_WARNING, "Delete...", fb.nmarked ? marked : NULL, !has_target || !en[DELETE], F_DELETE);
		ADD(DI_EDIT, "Rename...", NULL, f == NULL || !en[RENAME], F_RENAME);
		ADD(DI_NEW_FOLDER, "New folder...", NULL, !en[NEWDIR], F_NEWDIR);
		if (en[NEWDIR] && strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3))
			ADD(DI_MC, "New blank card...", "empty 1 to 64 MB .mcd, or a PS1 card", 0, F_NEW_BLANK_CARD);
		if (en[NEWDIR] && strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3) && ps1SaveTargets(ps1_idx, 16) > 0)
			ADD(DI_MC, "PS1 card from these saves...", fb.nmarked > 15 ? "a card holds 15 at most" : "Ember, POPStarter or any PS1 card",
			    fb.nmarked > 15, F_PS1_CARD_FROM);
		if (strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3))
			ADD(DI_MC, "All saves here...", "every card image in this folder and the ones inside it", 0, F_ALL_SAVES);
		if (en[NEWDIR] && strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3))
			ADD(DI_MC, "Back up a memory card here...", "a real card in mc0: to mc7: as a new .ps2, .mcd or .mcr", 0,
			    F_BACKUP_REAL_CARD);
		if (strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3))
			ADD(DI_FOLDER, "Save library here...", ".psu saves here and in the folders inside it", 0, F_SAVE_LIBRARY);
		if (en[NEWICON])
			ADD(DI_IMAGE, "Create folder icon...", "icon.sys", 0, F_NEWICON);
		ADD(DI_INFO, "Size", NULL, !has_target || !en[GETSIZE], F_SIZE);
		if (f != NULL && !isDir(f) && fb.nmarked == 0 && genIsBdmFatPath(fb.dir))
			ADD(DI_INFO, "File layout", "pieces on the drive, file system, loader limit", 0, F_LAYOUT);
		if (f != NULL && !isDir(f) && en[OPEN_TEXTEDITOR])
			ADD(DI_TEXT, "Open in Text Editor", NULL, 0, F_EDIT);
#if defined(ETH) && defined(WLE_NATIVE_CLOUD) && defined(EXFAT)
		if (hddAppTarget(path, sizeof(path)))
			ADD(DI_ARCHIVE_EXTRACT, "Install app to HDD...", "APA Jail; Internet required", 0, F_HDD_APP);
#endif
		/* any file, .elf/.icn/.sys too; not the built-in commands or an offline PC card */
		if (f != NULL && !isDir(f) && !isMisc(fb.dir) && (!isPcCardCfPath(fb.dir) || isPcCardCfOnline()))
			ADD(DI_EDIT, "Open in Hex Editor", "change bytes, up to 512 KB", 0, F_HEX);
		if (is_elf) {
			int args_disabled = isPcCardCfPath(fb.dir) ? 1 : 0;
			ADD(DI_EDIT, "Start with arguments...", args_disabled ? "Direct launch unsupported" : NULL,
			    args_disabled, F_ARGS);
			if (en[TITLE_CFG])
				ADD(DI_SETTINGS, "Create title.cfg", NULL, 0, F_TITLECFG);
		}
		if (f != NULL && !isDir(f) && isVmcImage(f->name) && en[MOUNTVMC0]) {
			ADD(DI_MC, "Mount as vmc0:", vmcMounted[0] ? "replaces the mounted one" : NULL, 0, F_VMC0);
			ADD(DI_MC, "Mount as vmc1:", vmcMounted[1] ? "replaces the mounted one" : NULL, !en[MOUNTVMC1], F_VMC1);
		}
#ifdef MMCE
		if (mmceUnitFromPath(fb.dir) >= 0) {
			if (f != NULL && !isDir(f) && !fb.nmarked &&
			    genCmpFileExt(f->name, "MCD"))
				ADD(DI_MC, "Back up selected MMCE card to history...",
				    "verified individual snapshot; never writes to card", 0, F_BACKUP_SELECTED_MMCE);
			ADD(DI_MC, "Which MMCE card is in use?", "checked by content, not only by number", 0, F_MMCE_ACTIVE);
			if (f != NULL && !isDir(f) && !fb.nmarked && genCmpFileExt(f->name, "MCD") &&
			    fullPath(f, path, sizeof(path)) && mmceCardParsePath(path, &sw_card, &sw_chan))
				ADD(DI_MC, "Make this the active MMCE card...", "switch and confirm by content", 0, F_MMCE_SWITCH);
			ADD(DI_MC, "Back up all MMCE cards...", "normal, named, GameID and BootCard images", 0, F_BACKUP_ALL_MMCE);
			ADD(DI_MC, "Back up active MMCE card...", "reads the exact firmware-selected backing image", 0, F_BACKUP_ACTIVE_MMCE);
			ADD(DI_MC, "Export active MMCE card as PCSX2 .ps2...", "adds ECC/spare bytes and verifies", 0, F_EXPORT_ACTIVE_MMCE_PS2);
		}
#endif
		if (f != NULL && !isDir(f) && fb.nmarked == 0 &&
		    (genCmpFileExt(f->name, "MCD") || isVmcImage(f->name) || genCmpFileExt(f->name, "MCR") || genCmpFileExt(f->name, "VM1") ||
		     genCmpFileExt(f->name, "GME") || genCmpFileExt(f->name, "VGS") || genCmpFileExt(f->name, "MEM") ||
		     genCmpFileExt(f->name, "VMP") || genCmpFileExt(f->name, "MCX") || genCmpFileExt(f->name, "SRM")))
			ADD(DI_MC, "Card contents...", "PS2 and PS1 saves: copy, import, export, delete", 0, F_CARD_CONTENTS);
		if (f != NULL && !isDir(f) && fb.nmarked == 0 && en[NEWDIR] && genCmpFileExt(f->name, "ZIP") &&
		    strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3))
			ADD(DI_ARCHIVE_EXTRACT, "Extract .zip here...", "into a folder named after it", 0, F_UNZIP);
		if (f != NULL && isDir(f) && fb.nmarked == 0 && strncmp(fb.dir, "mc", 2) == 0 && fb.dir[2] >= '0' &&
		    fb.dir[2] <= '7' && fb.dir[3] == ':' && fb.dir[4] == '/' && fb.dir[5] == 0 && strcmp(f->name, "..") != 0)
			ADD(DI_KEY, "Copy protection...", "set or remove it on this save (real card)", 0, F_PROTECT_SAVE);
		if (f != NULL && !isDir(f) && fb.nmarked == 0 && strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3) &&
		    (genCmpFileExt(f->name, "MCD") || genCmpFileExt(f->name, "PS2") || isVmcImage(f->name) ||
		     genCmpFileExt(f->name, "BIN")))
			ADD(DI_MC, "Write to a real memory card...", "ERASES the card; checked first, a copy of the card kept", 0,
			    F_RESTORE_REAL_CARD);
		/* Other tools' save files by extension off the cards, plus Blaze's
		 * extensionless files in a card's (or any) MCM folder. */
		if (f != NULL && !isDir(f) && fb.nmarked == 0 && genCmpFileExt(f->name, "PSU") && strncmp(fb.dir, "mc", 2) &&
		    strncmp(fb.dir, "vmc", 3))
			ADD(DI_MC, "Convert to .psv, .cbs or .zip...", "PS3, CodeBreaker or a PC folder, written next to it", 0, F_CONVERT_SAVE);
		else if (f != NULL && !isDir(f) && fb.nmarked == 0 && !genCmpFileExt(f->name, "PSU") &&
		    (((genCmpFileExt(f->name, "MCM") || genCmpFileExt(f->name, "MAX") || genCmpFileExt(f->name, "CBS") ||
		       genCmpFileExt(f->name, "SPS") || genCmpFileExt(f->name, "XPS") || genCmpFileExt(f->name, "PSV")) &&
		      strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3)) ||
		     (fullPath(f, path, sizeof(path)) && mcSaveFormatBlazePath(path))))
			ADD(DI_MC, "Convert to .psu, .psv, .cbs or .zip...",
			    "Blaze (MCM folder), MAX, CodeBreaker, SharkPort, PS3 save", 0, F_CONVERT_SAVE);
		else if (nsave > 0) /* marked saves, one file each (wLaunchELF_R3Z's archive from several saves) */
			ADD(DI_MC, "Convert to .psu, .psv, .cbs or .zip...", marked, 0, F_CONVERT_SAVE);
		/* PS1 single saves by extension, and every save on a real PS1 card,
		 * which lists each one as a raw file; marked ones all go the same way */
		if (((f != NULL && !isDir(f) && fb.nmarked == 0) || fb.nmarked > 0) &&
		    ((strncmp(fb.dir, "mc", 2) && strncmp(fb.dir, "vmc", 3) &&
		      (fb.nmarked ? ps1SaveTargets(sv_idx, MAX_ENTRY) > 0 :
		       genCmpFileExt(f->name, "MCS") || genCmpFileExt(f->name, "PS1") || genCmpFileExt(f->name, "MCB") ||
		       genCmpFileExt(f->name, "PDA") || genCmpFileExt(f->name, "PSX"))) ||
		     (!strncmp(fb.dir, "mc", 2) && fb.dir[3] == ':' && fb.dir[4] == '/' && !fb.dir[5] &&
		      filerRootMcPresent(fb.dir[2] - '0', &ps1_type, NULL) > 0 && ps1_type == 1)))
			ADD(DI_MC, "Convert to .mcs, .psv, .psx or raw...", fb.nmarked ? marked : "PS1 save; the original is only read", 0,
			    F_CONVERT_PS1);
		if (f != NULL && !isDir(f) && fb.nmarked == 0 &&
		    (genCmpFileExt(f->name, "MCS") || genCmpFileExt(f->name, "PS1") || genCmpFileExt(f->name, "PSX") ||
		     genCmpFileExt(f->name, "MCB") || genCmpFileExt(f->name, "PDA") || genCmpFileExt(f->name, "PSV")))
			ADD(DI_MC, "Restore to PS1 memory card...", "Add a save to a physical PS1 card", 0, F_RESTORE_PS1);
		if (f != NULL && !isDir(f) && fb.nmarked == 0 && genCmpFileExt(f->name, "MCD")) {
			ADD(DI_MC, "Back up .mcd...", "verified byte-for-byte copy", 0, F_BACKUP_MCD);
			ADD(DI_MC, "Export as PCSX2 .ps2...", "adds ECC and verifies the copy", 0, F_EXPORT_PS2);
		}
		if (f != NULL && !isDir(f) && fb.nmarked == 0 && genCmpFileExt(f->name, "PS2"))
			ADD(DI_MC, "Convert to no-ECC .mcd...", "strips PCSX2 spare bytes and verifies", 0, F_IMPORT_MCD);
		if (f != NULL && !isDir(f) && fb.nmarked == 0 &&
		    (genCmpFileExt(f->name, "PS2") || genCmpFileExt(f->name, "MCD"))) {
			ADD(DI_MC, "Recover as new .mcd...", "verified separate copy; never overwrites active cards", 0, F_RECOVER_NEW_MCD);
#ifdef MMCE
			ADD(DI_MC, "Store NEW snapshot on MMCE...",
			    "copy to inactive WLE-Recovered folder; does not install/activate a card",
			    0, F_IMPORT_TO_MMCE_NEW);
			ADD(DI_MC, "Install as NEW selectable MMCE card...",
			    "creates an unused CardN; never replaces or selects existing cards",
			    0, F_INSTALL_NEW_MMCE_CARD);
			if (gameIdFromImageName(f->name, game_id))
				ADD(DI_MC, "Install as MMCE Game ID card...",
				    "only when that game has no card on the adapter yet",
				    0, F_INSTALL_GAMEID_MMCE_CARD);
#endif
		}
		if (en[TIMEMANIP_CUSTOM])
			ADD(DI_CLOCK, "Folder dates...", "order the saves", 0, F_DATES);
		if (f != NULL && !isDir(f) && en[LAUNCH_ELF_ARGS] && !is_elf)
			ADD(DI_EDIT, "Use as launch arguments", "then choose the application", 0, F_USE_ARGS);
		ADD(DI_SELECT_ALL, "Select all", NULL, fb.n == 0, F_SELALL);
		ADD(DI_INVERT_SELECTION, "Invert selection", NULL, fb.n == 0, F_INVERT);
		if (fb.nmarked)
			ADD(DI_CLEAR_SELECTION, "Clear selection", NULL, 0, F_CLEARSEL);
		ADD(DI_VIEW_LIST, "Show", show_names[fb_show], 0, F_VIEW);
		ADD(DI_VIEW_GRID, "Sort by", sort_detail, 0, F_SORT);
	}
	if (LaunchArgsPending())
		ADD(DI_CLOSE, "Clear launch arguments", NULL, 0, F_CLEAR_ARGS);
	ADD(DI_STAR, "Bookmarks...", "PathPad", 0, F_BOOKMARK);
	ADD(DI_HOME, "Go to Launchstation's folder", NULL, 0, F_HOME);
	ADD(DI_REFRESH, "Refresh", NULL, 0, F_REFRESH);
#undef ADD
	r = dashModalMenu(localizeDashboardText("File Browser"), fb.dir[0] ? fb.dir : localizeDashboardText("Devices"), items, n, 0);
	if (r < 0 || items[r].disabled)
		return;
	if (ids[r] >= F_EXTRACT_SAVE_TO_MC) {
		int unit = ids[r] - F_EXTRACT_SAVE_TO_MC;

		if (npsu > 0)
			opExtractPsuTo(unit);
		else
			opImportSavesTo(unit);
		return;
	}
	switch (ids[r]) {
		case F_OPEN:
			activate();
			break;
		case F_RIPTOPL:
			/* dashRiptoplSettings reads and writes the loader CFG on the UI thread; a dashboard
			 * worker must not still be touching those files. Wait for it, and skip opening the
			 * dialog if the wait is cancelled, like every other UI-thread CFG path. */
			if (f != NULL && fullPath(f, path, sizeof(path)) && dashWorkerAwaitAll("Finishing up"))
				dashRiptoplSettings(path, f->name);
			break;
		case F_COPY:
			opCopy(0);
			break;
		case F_CUT:
			opCopy(1);
			break;
		case F_PASTE:
			opPaste(PASTE_NORMAL);
			break;
		case F_PASTE_RENAME:
			opPaste(PASTE_RENAME);
			break;
		case F_ARCHIVE:
			opCreateArchive();
			break;
		case F_PSU:
			opPaste(PASTE_PSU);
			break;
		case F_DELETE:
			opDelete();
			break;
		case F_RENAME:
			opRename();
			break;
		case F_NEWDIR:
			opNewFolder();
			break;
		case F_NEW_BLANK_CARD:
			if (prepareOp()) {
				dashCardNewBlank(fb.dir);
				refresh();
			}
			break;
		case F_PS1_CARD_FROM:
			if (prepareOp()) {
				const char *names[15];
				int k, m = ps1SaveTargets(ps1_idx, 15);

				for (k = 0; k < m; k++)
					names[k] = fb.files[ps1_idx[k]].name;
				if (m > 0)
					dashPs1CardNew(fb.dir, names, m);
				refresh();
			}
			break;
		case F_ALL_SAVES:
			if (prepareOp()) {
				dashCardAllSaves(fb.dir);
				refresh();
			}
			break;
		case F_BACKUP_REAL_CARD:
			if (prepareOp()) {
				dashCardBackupReal(fb.dir);
				refresh();
			}
			break;
		case F_PROTECT_SAVE:
			if (fullPath(f, path, sizeof(path)) && prepareOp()) {
				dashCardProtectSave(path);
				refresh();
			}
			break;
		case F_RESTORE_REAL_CARD:
			if (fullPath(f, path, sizeof(path)) && prepareOp()) {
				dashCardRestoreReal(path);
				refresh();
			}
			break;
		case F_SAVE_LIBRARY:
			if (prepareOp()) {
				dashCardSaveLibrary(fb.dir);
				refresh();
			}
			break;
		case F_NEWICON:
			opNewIcon();
			break;
		case F_SIZE:
			opSize();
			break;
		case F_LAYOUT:
			if (fullPath(f, path, sizeof(path)))
				opFileLayout(path, f->name);
			break;
		case F_EDIT:
			if (fullPath(f, path, sizeof(path))) {
				dashOpenTextEditor(path);
				refresh();
			}
			break;
		case F_HEX:
			if (fullPath(f, path, sizeof(path))) {
				dashHexEditor(path);
				refresh();
			}
			break;
		case F_ARGS:
			if (fullPath(f, path, sizeof(path)))
				launchPath(path, 1);
			break;
		case F_TITLECFG:
			opTitleCfg();
			break;
		case F_VMC0:
			opMountVmc(0);
			break;
		case F_VMC1:
			opMountVmc(1);
			break;
		case F_BACKUP_ALL_MMCE:
			opBackupAllMmceCards();
			break;
		case F_BACKUP_SELECTED_MMCE:
			opBackupSelectedMmceCard();
			break;
		case F_BACKUP_ACTIVE_MMCE:
			opBackupActiveMmce();
			break;
		case F_EXPORT_ACTIVE_MMCE_PS2:
			opExportActiveMmcePcsx2();
			break;
		case F_CARD_CONTENTS:
			if (fullPath(f, path, sizeof(path)) && prepareOp()) {
				dashCardTool(path);
				refresh();
			}
			break;
		case F_IMPORT_SAVES: {
			static int sv_idx[MAX_ENTRY];
			int m = saveFileTargets(sv_idx, MAX_ENTRY), k;
			const char **names = m > 0 ? (const char **)malloc((size_t)m * sizeof(*names)) : NULL;

			if (names == NULL) {
				if (m > 0)
					dashModalMessage(DI_WARNING, "Not enough memory", "The selection is too large.", NULL);
				break;
			}
			for (k = 0; k < m; k++)
				names[k] = fb.files[sv_idx[k]].name;
			if (prepareOp())
				dashCardImportMany(fb.dir, names, m, -1);
			free(names);
			refresh();
			break;
		}
		case F_UNZIP:
			if (prepareOp())
				dashZipExtractHere(fb.dir, f->name);
			refresh();
			break;
		case F_RESTORE_PS1:
			if (fullPath(f, path, sizeof(path)) && prepareOp())
				dashPs1SaveRestore(path);
			refresh();
			break;
		case F_CONVERT_SAVE:
		case F_CONVERT_PS1:
			if (fb.nmarked > 0) {
				int m;
				const char **names = markedNames(&m);

				if (names != NULL && m > 0 && prepareOp()) {
					if (ids[r] == F_CONVERT_PS1)
						dashPs1SaveConvertMany(fb.dir, names, m);
					else
						dashCardConvertMany(fb.dir, names, m);
				}
				free(names);
				refresh();
			} else if (fullPath(f, path, sizeof(path)) && prepareOp()) {
				if (ids[r] == F_CONVERT_PS1)
					dashPs1SaveConvert(path);
				else
					dashCardConvertSave(path);
				refresh();
			}
			break;
		case F_MMCE_ACTIVE:
			if (prepareOp())
				dashMmceShowActive(mmceUnitFromPath(fb.dir));
			break;
		case F_MMCE_SWITCH:
			if (fullPath(f, path, sizeof(path)) && prepareOp())
				dashMmceSwitch(path);
			break;
		case F_BACKUP_MCD:
			opBackupCard();
			break;
		case F_EXPORT_PS2:
			opConvertCard(1);
			break;
		case F_IMPORT_MCD:
			opConvertCard(0);
			break;
		case F_RECOVER_NEW_MCD:
			opRecoverCard();
			break;
		case F_IMPORT_TO_MMCE_NEW:
			opImportCardToMmce();
			break;
		case F_INSTALL_NEW_MMCE_CARD:
			opInstallMmceCard(0);
			break;
		case F_INSTALL_GAMEID_MMCE_CARD:
			opInstallMmceCard(1);
			break;
		case F_DATES:
			opTimestamps();
			break;
		case F_SELALL:
			memset(fb.mark, 1, fb.n);
			fb.nmarked = fb.n;
			break;
		case F_INVERT:
			for (r = 0; r < fb.n; r++)
				fb.mark[r] = !fb.mark[r];
			fb.nmarked = fb.n - fb.nmarked;
			break;
		case F_CLEARSEL:
			memset(fb.mark, 0, MAX_ENTRY);
			fb.nmarked = 0;
			break;
		case F_USE_ARGS:
			opUseArgs(f);
			break;
		case F_CLEAR_ARGS:
			LaunchArgsClear();
			fb.args_loaded = 0;
			dashToast(DASH_TOAST_INFO, "Launch arguments cleared");
			break;
		case F_VIEW:
			r = dashModalChoice("Show", show_names, 4, fb_show);
			if (r >= 0 && r != fb_show) {
				fb_show = r;
				refresh();
			}
			break;
		case F_SORT: {
			int next_sort = dashModalChoice("Sort by", sort_names, FB_SORT_COUNT, fb_sort);
			int next_desc = next_sort == FB_SORT_TYPE ? 0 : fb_sort_desc;
			if (next_sort < 0)
				break;
			if (next_sort != FB_SORT_STORED && next_sort != FB_SORT_TYPE) {
				r = dashModalChoice("Sort direction", direction_names, 2, fb_sort_desc ? 1 : 0);
				if (r < 0)
					break;
				next_desc = r != 0;
			}
			if (next_sort != fb_sort || next_desc != fb_sort_desc) {
				fb_sort = next_sort;
				fb_sort_desc = next_desc;
				refresh();
			}
			break;
		}
		case F_BOOKMARK:
			opBookmark();
			break;
		case F_HOME: {
			char dir[MAX_PATH];
			filerLaunchElfFolder(dir, sizeof(dir));
			if (dir[0] && strchr(dir, ':') != NULL)
				openDir(dir, NULL);
			break;
		}
		case F_HDD_APP:
#if defined(ETH) && defined(WLE_NATIVE_CLOUD) && defined(EXFAT)
			if (hddAppTarget(path, sizeof(path))) dashHddInstallApp(path);
#endif
			refresh();
			break;
		case F_REFRESH:
			refresh();
			break;
	}
}

//--------------------------------------------------------------
// Drawing
//--------------------------------------------------------------
static int fileIcon(const FILEINFO *f)
{
	if (isDir(f))
		return isPartitionList(fb.dir) ? DI_PARTITION : DI_FOLDER;
	if (genCmpFileExt(f->name, "ELF") || genCmpFileExt(f->name, "KELF") || genCmpFileExt(f->name, "XLF"))
		return DI_APP;
	if (genCmpFileExt(f->name, "PNG") || genCmpFileExt(f->name, "JPG") || genCmpFileExt(f->name, "JPEG"))
		return DI_IMAGE;
	if (genCmpFileExt(f->name, "VCD") || genCmpFileExt(f->name, "ISO") ||
	    genCmpFileExt(f->name, "CUE") || genCmpFileExt(f->name, "BIN"))
		return DI_DISC;
	if (IsTextEditorFileType(f->name))
		return DI_TEXT;
	return DI_FILE;
}

static void fmtBytes(char *out, int size, u64 b)
{
	if (b >= (u64)1024 * 1024 * 1024)
		snprintf(out, size, "%.2f GB", (double)b / (1024.0 * 1024.0 * 1024.0));
	else
		snprintf(out, size, "%.2f MB", (double)b / (1024.0 * 1024.0));
}

static void fmtSize(char *out, int size, const FILEINFO *f)
{
	u64 b = ((u64)f->stats.Reserve2 << 32) | f->stats.FileSizeByte;

	if (isDir(f) ? !filerSizeCacheGet(fb.dir, f, &b) : !size_valid)
		out[0] = '\0';
	else if (b >= (u64)1024 * 1024 * 1024)
		snprintf(out, size, "%.2f GB", (double)b / (1024.0 * 1024.0 * 1024.0));
	else if (b >= 1024 * 1024)
		snprintf(out, size, "%.2f MB", (double)b / (1024.0 * 1024.0));
	else if (b >= 1024)
		snprintf(out, size, "%u KB", (unsigned)(b / 1024));
	else
		snprintf(out, size, "%u B", (unsigned)b);
}

/* Display the public MASS label without changing the path used for I/O. */
static void browserDisplayPath(const char *path, char *out, int size)
{
	if (!strncmp(path, "usb", 3) && path[3] >= '0' && path[3] <= '9' && path[4] == ':')
		snprintf(out, size, "mass%s", path + 3);
	else
		dashStrCopy(out, path, size);
}

/* Display the saved source, independently of the folder now being browsed.
 * Keep native HDD/VMC device paths; this formatter must never resolve them. */
static void clipboardSummary(char *out, int size)
{
	char display[MAX_PATH + 2];

	if (nclipFiles <= 0) {
		out[0] = '\0';
		return;
	}
	browserDisplayPath(clipPath, display, sizeof(display));
	if (nclipFiles > 1)
		snprintf(out, size, "Assortment in %s", display);
	else {
		size_t len = strlen(display);
		const char *separator = len && display[len - 1] != '/' && display[len - 1] != ':' ? "/" : "";

		snprintf(out, size, "%s%s%s", display, separator, clipFiles[0].name);
	}
}

static void browserDrawBody(void)
{
	int i, rows_total = fb.dir[0] ? fb.n : fb.ndevs;
	char info[64], display_path[MAX_PATH + 6];

	if (isUsbBrowsePath(fb.dir)) browserDisplayPath(fb.dir, display_path, sizeof(display_path));
	else filerFormatBrowserPathForDisplay(fb.dir, display_path, sizeof(display_path));

	/* A dashboard tab must not overwrite the shared header or render its
	 * background a second time; modal callers still get a complete scene. */
	if (!fb_tab_active) {
		dashIcon(DI_FOLDER, FB_X, 20, 24, DASH_C_ACCENT);
		dashTextS(FB_X + 32, 20, localizeDashboardText("File Browser"), DASH_FS_TITLE, DASH_C_TEXT);
	}
	/* Give the current folder its own aligned lane above the file list. */
	dashDrawPanelBox(DASH_PANE_L, fb_tab_active ? 68 : 52, DASH_PANE_W, 24, 6);
	dashTextScroll(FB_X + 6, fb_tab_active ? 74 : 58,
	               fb_tab_active ? FB_W - 227 : FB_W - 162,
	               fb.dir[0] ? display_path : "Choose a device", DASH_FS_SMALL, DASH_C_TEXT2);
	if (fb.dir[0]) {
		char space[24];

		space[0] = '\0';
		if (fb.free_valid == 2) /* PS1 card: 15 blocks of 8 KB */
			snprintf(space, sizeof(space), "%d/15 blocks", (int)(fb.free_bytes / 8192));
		else if (fb.free_valid)
			fmtBytes(space, sizeof(space), fb.free_bytes);
		if (fb.nmarked)
			snprintf(info, sizeof(info), "%d of %d selected", fb.nmarked, fb.n);
		else if (space[0])
			snprintf(info, sizeof(info), "%d item%s   %s free", fb.n, fb.n == 1 ? "" : "s", space);
		else
			snprintf(info, sizeof(info), "%d item%s", fb.n, fb.n == 1 ? "" : "s");
		dashTextRight(FB_X + FB_W, fb_tab_active ? 76 : 60, info, DASH_FS_CAPTION, DASH_C_TEXT3);
	}
	if (LaunchArgsPending()) {
		snprintf(info, sizeof(info), "%d launch argument%s loaded: choose the application", LaunchArgsGetCount(),
		         LaunchArgsGetCount() == 1 ? "" : "s");
		if (!fb_tab_active)
			dashTextRight(FB_X + FB_W, 42, info, DASH_FS_CAPTION, DASH_C_ACCENT);
		else
			dashText(FB_X, FB_Y + FB_ROWS * FB_ROW_H + 14, info, DASH_FS_CAPTION, DASH_C_ACCENT);
	}
	if (nclipFiles > 0 && (!fb_tab_active || !LaunchArgsPending())) {
		char clipboard[MAX_PATH + MAX_NAME + 32];
		float status_y = FB_Y + FB_ROWS * FB_ROW_H + 14;
		float x = fb_tab_active ? FB_X : FB_X + 200;
		float y = fb_tab_active ? status_y : 26;
		float width = fb_tab_active ? FB_W : FB_W - 200;
		const float icon_size = 16.0f, text_offset = icon_size + 8.0f;
		float icon_xy[] = {x, y + 16.0f * DASH_FS_CAPTION - icon_size * 0.5f};

		clipboardSummary(clipboard, sizeof(clipboard));
		/* Explicit-color batching keeps this status icon identical to its text,
		 * including themes that normally tint icons to accent or monochrome. */
		dashIconMany(browser_cut ? DI_CUT : DI_COPY, icon_xy, 1, icon_size, DASH_C_ACCENT);
		dashTextScroll(x + text_offset, y, width - text_offset, clipboard, DASH_FS_CAPTION, DASH_C_ACCENT);
	}

	fb.top_anim = listSlideTop(fb.top_anim, fb.top, fb.sel, rows_total, FB_ROWS,
	                           dashApproach(0.0f, 1.0f, 14.0f * dashAnimSpeed(), dashFrameDelta()));
	dashDrawPanelBox(DASH_PANE_L, FB_Y - 6, DASH_PANE_W, FB_ROWS * FB_ROW_H + 12, 14);
	dashGfxScissor(FB_X - 4, FB_Y - 4, FB_W + 8, FB_ROWS * FB_ROW_H + 8);
	if (rows_total > 0 && !fb.loading)
		dashDrawSelection(FB_X, FB_Y + (fb.sel_anim - fb.top_anim) * FB_ROW_H, FB_W, FB_ROW_H - 3, 8, 1.0f);
	for (i = (int)fb.top_anim; i < rows_total && i < fb.top_anim + FB_ROWS && !fb.loading; i++) {
		float y = FB_Y + (i - fb.top_anim) * FB_ROW_H;
		DashColor col = dashItemColor(i == fb.sel);

		if (fb.dir[0] == '\0') {
			DashDevice *d = &fb.devs[i];
			if (d->state != DASH_DEV_READY && i != fb.sel)
				col = DASH_C_TEXT3;
			dashIcon(d->icon, FB_X + 10, y + 3, 16, col);
			if (i == fb.sel)
				dashTextScroll(FB_X + 36, y + 1, FB_W - 220, d->name, DASH_FS_SMALL, col);
			else
				dashTextFit(FB_X + 36, y + 1, FB_W - 220, d->name, DASH_FS_SMALL, col);
			dashTextRight(FB_X + FB_W - 12, y + 2, d->status, DASH_FS_CAPTION, DASH_C_TEXT3);
		} else {
			FILEINFO *f = &fb.files[i];
			char sz[24], date[40], label[MAX_NAME + 8];
			int details = fbShowsDetails(fb_show) && !isMisc(fb.dir);
			float label_w = FB_W - 60;
			float meta_right = FB_X + FB_W - 12;
			float meta_left = meta_right;
			date[0] = '\0';
			sz[0] = '\0';
			if (details) {
				fmtSize(sz, sizeof(sz), f);
				if (!isPartitionList(fb.dir) && time_valid && f->stats._Modify.Year)
					filerDateEditorFormat(&f->stats._Modify, date, sizeof(date));
				if (date[0])
					meta_left -= dashTextWidth(date, DASH_FS_CAPTION);
				if (sz[0]) {
					if (date[0])
						meta_left -= 16.0f; /* explicit size/date-time gap */
					meta_left -= dashTextWidth(sz, DASH_FS_CAPTION);
				}
				label_w = meta_left - (FB_X + 34) - 14.0f;
				if (label_w < 72.0f)
					label_w = 72.0f;
			}
			if (fb.mark[i])
				dashIcon(DI_CHECK, FB_X + 8, y + 3, 16, DASH_C_OK);
			else
				dashIcon(isMisc(fb.dir) ? DI_TOOLS : fileIcon(f), FB_X + 8, y + 3, 16, col);
			/* Only icon.sys/save titles are Shift-JIS; filenames remain literal. */
			if (fbShowsTitles(fb_show) && f->title[0])
				dashSjisTitle(label, sizeof(label), f->title);
			else
				dashStrCopy(label, f->name, sizeof(label));
			if (i == fb.sel)
				dashTextScroll(FB_X + 34, y + 1, label_w, label, DASH_FS_SMALL, fb.mark[i] ? DASH_C_OK : col);
			else
				dashTextFit(FB_X + 34, y + 1, label_w, label, DASH_FS_SMALL, fb.mark[i] ? DASH_C_OK : col);
			if (details) {
				if (date[0])
					dashTextRight(meta_right, y + 2, date, DASH_FS_CAPTION, DASH_C_TEXT3);
				if (sz[0]) {
					float size_right = date[0] ? meta_right - dashTextWidth(date, DASH_FS_CAPTION) - 16.0f : meta_right;
					dashTextRight(size_right, y + 2, sz, DASH_FS_CAPTION, DASH_C_TEXT3);
				}
			}
		}
	}
	dashGfxScissorReset();
	if (fb.loading) {
		dashGfxBlend(DASH_BLEND_ADD);
		dashDrawSpinner(FB_X + FB_W * 0.5f - 60, FB_Y + 58, 8, DASH_C_ACCENT);
		dashGfxBlend(DASH_BLEND_NORMAL);
		dashText(FB_X + FB_W * 0.5f - 44, FB_Y + 49, "Reading folder...", DASH_FS_SMALL, DASH_C_TEXT2);
	} else if (rows_total == 0)
		dashTextCenter(FB_X + FB_W * 0.5f, FB_Y + 50, "This folder is empty", DASH_FS_SMALL, DASH_C_TEXT3);
	dashDrawScrollbar(FB_X + FB_W + 10, FB_Y, FB_ROWS * FB_ROW_H, fb.top_anim, FB_ROWS, rows_total);
	{
		DashHint h[5];
		int n = 0;
		h[n].button = dashOkIcon(), h[n].key = NULL, h[n].label = "Open", n++;
		if (fb.dir[0] && !isMisc(fb.dir))
			h[n].button = DI_BTN_SQUARE, h[n].key = NULL, h[n].label = "Select", n++;
		h[n].button = DI_BTN_TRIANGLE, h[n].key = NULL, h[n].label = "Options", n++;
		if (fb.dir[0] || !fb_tab_active || dashBackSection() != DASH_SEC_FILES)
			h[n].button = dashBackIcon(), h[n].key = NULL, h[n].label = fb.dir[0] ? "Up" : (fb_tab_active ? dashSectionLabel(dashBackSection()) : "Close"), n++;
		dashDrawHints(h, n);
	}
	/* Temporary hardware diagnostic for the completed USB listing/input-loss
	 * report. Rendering uses the cached UI snapshot, never polls the IOP. */
	if (fb.pad_snapshot_valid && isUsbBrowsePath(fb.dir)) {
		char status[96];
		snprintf(status, sizeof(status), "PAD 0:%d/%d  1:%d/%d  IOP:%u  IO:%d",
		         fb.pad_state[0], fb.pad_request[0], fb.pad_state[1], fb.pad_request[1],
		         fb.pad_generation, dashWorkerIoBusy());
		dashText(FB_X, FB_Y + FB_ROWS * FB_ROW_H + 20, status, DASH_FS_CAPTION, DASH_C_TEXT2);
	}
}

/* The modal still supplies its own scene, while the tab is drawn as one
 * component of dashRenderScene() with the shared header and footer. */
static void browserScene(void)
{
	dashGfxBeginFrame();
	dashBgDraw();
	browserDrawBody();
	dashDrawToasts();
	dashDrawActivity();
}

static int browserOpenState(const char *start_dir, const char *select)
{
	int gen = fb.gen;
	if (fb.files != NULL)
		return 0;
	memset(&fb, 0, sizeof(fb));
	elisa_failed = FALSE; /* retry a missing font when a new browser opens */
	fb.gen = gen;
	fb.files = (FILEINFO *)malloc(sizeof(FILEINFO) * MAX_ENTRY);
	fb.mark = (u8 *)malloc(MAX_ENTRY);
	if (fb.files == NULL || fb.mark == NULL) {
		free(fb.files);
		free(fb.mark);
		fb.files = NULL;
		fb.mark = NULL;
		dashToast(DASH_TOAST_ERROR, "Not enough memory for the File Browser");
		return 0;
	}
	memset(fb.mark, 0, MAX_ENTRY);
	if (start_dir != NULL && start_dir[0] &&
	    (isMisc(start_dir) || (strchr(start_dir, ':') &&
	     (mcPathUnit(start_dir) >= 0 || dashDevicePathReady(start_dir)))))
		openDir(start_dir, select);
	else
		openDir("", select);
	return 1;
}

static void browserCloseState(void)
{
	fb.gen++; /* outstanding worker listings no longer apply to this browser */
	if (fb.args_loaded && LaunchArgsPending())
		LaunchArgsClear();
	free(fb.files);
	free(fb.mark);
	fb.files = NULL;
	fb.mark = NULL;
	fb.loading = 0;
	/* Never reset global pending-USB reads or the PAD flush on tab close. */
}

static void browserSnapshotPad(void)
{
	/* Cached EE DMA reads only; no IOP pad RPC during worker/device jobs. */
	if (!dashWorkerIoBusy() && !dashIopParked()) {
		int port;
		for (port = 0; port < 2; port++) {
			fb.pad_state[port] = padGetState(port, 0);
			fb.pad_request[port] = padGetReqState(port, 0);
		}
		fb.pad_generation = getIopResetGeneration();
		fb.pad_snapshot_valid = 1;
	}
}

/* The device list stays open: keep its memory-card rows current. Runs every
 * frame (standalone loop, or the Files tab's update), not only on input. */
static void browserRefreshRootCards(void)
{
	if (fb.files != NULL && !fb.dir[0] && !fb.loading && !dashWorkerIoBusy() && !dashIopParked()) {
		pollRootMemoryCardDevices();
		dashDevicesRefreshMemoryCards(fb.devs, fb.ndevs);
		/* a card answered, or left, behind a multitap: add or drop its row */
		if (dashDevicesMultitapChanged(fb.devs, fb.ndevs))
			dashBrowserRefreshRoot(); /* a rebuild in place: no USB re-check */
	}
}

static void browserProcessInput(const DashInput *in, int *running)
{
	int total, prev;
	if (fb.files == NULL)
		return;
	if (running)
		browserRefreshRootCards();
	total = fb.dir[0] ? fb.n : fb.ndevs;
	prev = fb.sel;
	if (!fb.loading) {
		if (total > 0) {
			if (in->pressed & DASH_IN_UP)
				fb.sel = wrapIndex(fb.sel - 1, total);
			if (in->pressed & DASH_IN_DOWN)
				fb.sel = wrapIndex(fb.sel + 1, total);
			if (in->pressed & (DASH_IN_L2 | DASH_IN_LEFT))
				fb.sel = pageIndex(fb.sel, total, -1);
			if (in->pressed & (DASH_IN_R2 | DASH_IN_RIGHT))
				fb.sel = pageIndex(fb.sel, total, 1);
		}
		if (fb.sel != prev && running != NULL)
			dashSoundPlay(DASH_SND_CURSOR);
		if ((in->pressed & DASH_IN_OK) && total > 0) {
			if (running != NULL)
				dashSoundPlay(DASH_SND_CONFIRM);
			activate();
		}
		if ((in->pressed & DASH_IN_FAV) && fb.dir[0] && !isMisc(fb.dir) && fb.sel < fb.n) {
			fb.mark[fb.sel] = !fb.mark[fb.sel];
			fb.nmarked += fb.mark[fb.sel] ? 1 : -1;
			if (fb.n > 0)
				fb.sel = wrapIndex(fb.sel + 1, fb.n);
		}
		if (in->pressed & DASH_IN_MENU)
			actionsMenu();
	}
	if (in->pressed & DASH_IN_BACK) {
		dashSoundPlay(DASH_SND_CANCEL);
		if (fb.dir[0] == '\0') {
			if (running != NULL)
				*running = 0;
			else {
				dashSwitchSection(dashBackSection());
				return;
			}
		} else {
			char parent[MAX_PATH], child[MAX_NAME];
			parentOf(fb.dir, parent, sizeof(parent), child, sizeof(child));
			openDir(parent, child[0] ? child : NULL);
		}
	}

	total = fb.dir[0] ? fb.n : fb.ndevs;
	if (total > 0)
		fb.sel = wrapIndex(fb.sel, total);
	else
		fb.sel = 0;
	revealSelection();

}

static void browserTabEnter(void)
{
	fb_tab_active = 1;
	if (!browserOpenState(fb_tab_resume,
	                      fb_tab_selection[0] ? fb_tab_selection : NULL))
		fb_tab_active = 0;
}

static void browserTabInput(const DashInput *in)
{
	browserProcessInput(in, NULL);
}

static void browserTabUpdate(float dt)
{
	if (!fb_tab_active)
		return;
	browserRefreshRootCards();
	browserSnapshotPad();
	fb.sel_anim = dashApproach(fb.sel_anim, (float)fb.sel, 22.0f * dashAnimSpeed(), dt);
}

static void browserTabDraw(void)
{
	if (fb_tab_active)
		browserDrawBody();
}

/* A background job that changes what the root lists (the boot-time network
 * config read adding smbold:) can finish after the root was built. Rebuild a
 * visible root in place; anywhere else the next openDir builds it fresh. */
void dashBrowserRefreshRoot(void)
{
	char keep[MAX_NAME];

	if (fb.files == NULL || fb.dir[0] != '\0' || fb.loading)
		return;
	keep[0] = '\0';
	if (fb.sel < fb.ndevs)
		dashStrCopy(keep, fb.devs[fb.sel].browse, sizeof(keep));
	fb_root_refresh = 1;
	openDir("", keep[0] ? keep : NULL);
	fb_root_refresh = 0;
}

void dashFileBrowserTabClose(void)
{
	if (!fb_tab_active)
		return;
	/* Preserve the folder when navigating to another tab. An explicit
	 * return to the device root clears this remembered location. */
	dashStrCopy(fb_tab_resume, fb.dir, sizeof(fb_tab_resume));
	fb_tab_selection[0] = '\0';
	if (fb.dir[0] && fb.sel < fb.n && fb.files != NULL)
		dashStrCopy(fb_tab_selection, fb.files[fb.sel].name, sizeof(fb_tab_selection));
	else if (!fb.dir[0] && fb.sel < fb.ndevs)
		dashStrCopy(fb_tab_selection, fb.devs[fb.sel].browse, sizeof(fb_tab_selection));
	browserCloseState();
	fb_tab_active = 0;
	/* Home's enter() rebuilds its shortcuts on demand. Running a rebuild
	 * here could probe game-device readiness while an old USB job is active. */
}

int dashBrowserPadInputReady(void)
{
	/* Applies to ALL dashboard sections: a prior Files tab's USB read may
	 * still be running after the user navigates away. */
	if (browser_usb_jobs > 0 && dashWorkerIoBusy())
		return 0;
	if (browser_usb_input_rearm && !dashWorkerIoBusy()) {
		dashInputFlush();
		browser_usb_input_rearm = 0;
		return 0; /* do not replay stale PAD transitions into another tab */
	}
	return 1;
}

void dashFileBrowserTabOpen(const char *start_dir)
{
	if (!fb_tab_active || start_dir == NULL)
		return;
	openDir(start_dir, NULL);
}

const DashScreen dashFilesScreen = {
	browserTabEnter, browserTabInput, browserTabUpdate, browserTabDraw, NULL
};

//--------------------------------------------------------------
// Entry
//--------------------------------------------------------------
void dashFileBrowser(const char *start_dir)
{
	DashInput in;
	int running = 1;

	if (!browserOpenState(start_dir, NULL))
		return;
	dashPushSceneOverride(browserScene);
	dashInputFlush();

	while (running) {
		/* The classic wLaunchELF browser serializes USB directory I/O and PAD
		 * polling. Keep the dashboard animated, but preserve that ordering for
		 * USB: fileXio runs on the worker while input stays untouched. Once the
		 * listing completion is applied, re-anchor the pad state before accepting
		 * a new action so the confirm press that opened USB cannot leak through. */
		if (!dashBrowserPadInputReady())
			memset(&in, 0, sizeof(in));
		else
			dashInputPoll(&in);
		if (dashDashboardPending())
			break;
		browserSnapshotPad();
		browserProcessInput(&in, &running);
		fb.sel_anim = dashApproach(fb.sel_anim, (float)fb.sel, 22.0f * dashAnimSpeed(), dashVisualUpdate());
		dashRenderScene();
		dashGfxPresent();
	}
	browserCloseState();
	dashPopSceneOverride();
	dashInputFlush();
}
//--------------------------------------------------------------
//End of file: dash_browser.c
//--------------------------------------------------------------
