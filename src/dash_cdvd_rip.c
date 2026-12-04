/* Tools > CDVD Ripper: copies the PS2 disc in the drive to an ISO image.
 * The disc is read with sceCdRead on the dashboard worker, 32 sectors at a
 * time, and written to the folder the user picks. Back while it runs offers
 * to keep ripping in the background or to cancel; a cancelled or failed rip
 * removes its partial file. */
#include "launchelf.h"
#include "dash_internal.h"
#include "filer_shared.h"
#include "init.h"
#include "cdvd_rip.h"
#include <errno.h>
#include <stdlib.h>
#if defined(ETH) && defined(WLE_NATIVE_CLOUD)
#include "cloud_http.h"
#endif

#define RIP_CHUNK 32 /* sectors per read: 64 KB */

typedef struct {
	int kind;             /* 0 probe the disc, 1 rip, 2 fetch the title list */
	volatile int cancel;  /* set by the UI thread */
	int type, ret, background;
	uint32_t sectors, done;
	char id[16], path[MAX_PATH], error[128];
	char *list;
	int list_size;
} RipJob;

static RipJob rip;
static int rip_running;
static unsigned char rip_buf[RIP_CHUNK * 2048] __attribute__((aligned(64)));

static int ripRead(uint32_t lsn, uint32_t n, void *buf)
{
	sceCdRMode mode;
	int tries;

	mode.trycount = 5;
	mode.spindlctrl = SCECdSpinNom;
	mode.datapattern = SCECdSecS2048;
	mode.pad = 0;
	for (tries = 0; tries < 3; tries++) {
		if (sceCdRead(lsn, n, buf, &mode) && !sceCdSync(0) && sceCdGetError() == SCECdErNO)
			return 0;
	}
	return -1;
}

static void ripProbe(RipJob *j)
{
	int dual = 0;
	unsigned int layer1 = 0;

	j->ret = -1;
	j->type = sceCdGetDiskType();
	if (j->type != SCECdPS2CD && j->type != SCECdPS2CDDA && j->type != SCECdPS2DVD)
		return;
	sceCdMmode(j->type == SCECdPS2DVD ? SCECdMmodeDvd : SCECdMmodeCd);
	sceCdDiskReady(0);
	if (ripRead(16, 1, rip_buf) || !(j->sectors = cdvdRipVolumeSectors(rip_buf))) {
		snprintf(j->error, sizeof(j->error), "The disc's volume descriptor could not be read.");
		return;
	}
	/* a dual-layer DVD: the second layer has its own volume descriptor */
	if (j->type == SCECdPS2DVD && sceCdReadDvdDualInfo(&dual, &layer1) && dual && layer1) {
		uint32_t more;
		if (ripRead(layer1 + 16, 1, rip_buf) || !(more = cdvdRipVolumeSectors(rip_buf))) {
			snprintf(j->error, sizeof(j->error), "The second layer could not be read.");
			return;
		}
		if (layer1 + more > j->sectors)
			j->sectors = layer1 + more;
	}
	j->id[0] = '\0';
	if (readSystemCnf() == 2)
		cdvdRipTitleId(SystemCnf_BOOT2, j->id, sizeof(j->id));
	j->ret = 0;
}

static void ripCopy(RipJob *j)
{
	u64 start = Timer();
	uint64_t total = (uint64_t)j->sectors * 2048;
	char text[96];
	int fd, r;

	j->ret = -1;
	j->done = 0;
	fd = genOpen(j->path, FIO_O_WRONLY | FIO_O_TRUNC | FIO_O_CREAT);
	if (fd < 0) {
		snprintf(j->error, sizeof(j->error), "The ISO file could not be created (%d).", fd);
		return;
	}
	if (genReserveContiguous(fd, j->path, total) == -EIO) {
		snprintf(j->error, sizeof(j->error), "The destination failed while making room for the ISO.");
		goto out;
	}
	while (j->done < j->sectors) {
		uint32_t n = j->sectors - j->done < RIP_CHUNK ? j->sectors - j->done : RIP_CHUNK;
		if (j->cancel) {
			snprintf(j->error, sizeof(j->error), "Cancelled.");
			goto out;
		}
		if (ripRead(j->done, n, rip_buf)) {
			snprintf(j->error, sizeof(j->error), "The disc could not be read at sector %u.", (unsigned)j->done);
			goto out;
		}
		if ((r = genWrite(fd, rip_buf, (int)n * 2048)) != (int)n * 2048) {
			if ((uint64_t)j->done * 2048 + (uint64_t)n * 2048 > 0xFFFFFFFFULL)
				snprintf(j->error, sizeof(j->error), "Writing stopped at 4 GB. FAT32 can't hold larger files; use exFAT or the HDD.");
			else
				snprintf(j->error, sizeof(j->error), "Writing the ISO failed (%d). The destination may be full.", r);
			goto out;
		}
		j->done += n;
		cdvdRipProgressText((uint64_t)j->done * 2048, total, (uint32_t)(Timer() - start), text, sizeof(text));
		dashWorkerStatus(text, (int)(j->done >> 9), (int)(j->sectors >> 9));
	}
	j->ret = 0;
out:
	if (genClose(fd) < 0 && j->ret == 0) {
		snprintf(j->error, sizeof(j->error), "Closing the ISO failed.");
		j->ret = -1;
	}
	if (j->ret)
		genRemove(j->path);
	sceCdStop();
	sceCdSync(0);
}

#if defined(ETH) && defined(WLE_NATIVE_CLOUD)
static void ripFetchTitles(RipJob *j)
{
	char ca[MAX_PATH];

	j->ret = -1;
	if (!dashHttpsCaPath(ca, sizeof(ca))) {
		snprintf(j->error, sizeof(j->error), "WLE-UPDATE-CA.PEM was not found.");
		return;
	}
	j->list = malloc(CDVD_RIP_TITLES_MAX);
	if (!j->list) {
		snprintf(j->error, sizeof(j->error), "Not enough memory for the title list.");
		return;
	}
	dashWorkerStatus("Downloading the PSBBN title list", 0, 0);
	j->ret = cloudHttpDownloadMem(CDVD_RIP_TITLES_URL, (unsigned char *)j->list, CDVD_RIP_TITLES_MAX,
	                              ca, &j->list_size, NULL, j->error, sizeof(j->error)) < 0 ? -1 : 0;
}
#endif

static void ripJobRun(void *arg)
{
	RipJob *j = arg;

	if (j->kind == 0)
		ripProbe(j);
	else if (j->kind == 1)
		ripCopy(j);
#if defined(ETH) && defined(WLE_NATIVE_CLOUD)
	else
		ripFetchTitles(j);
#endif
}

/* Runs on the UI thread when a rip left in the background ends. */
static void ripJobDone(void *arg)
{
	RipJob *j = arg;
	char msg[160];

	if (j->kind != 1)
		return;
	rip_running = 0;
	if (!j->background)
		return; /* the Tools screen reports it */
	if (j->ret == 0)
		snprintf(msg, sizeof(msg), "ISO saved: %s", j->path);
	else
		snprintf(msg, sizeof(msg), "Rip stopped: %s", j->error);
	dashToast(j->ret ? DASH_TOAST_ERROR : DASH_TOAST_OK, msg);
}

static int ripRun(int kind, const char *title)
{
	int id;

	rip.kind = kind;
	rip.error[0] = '\0';
	id = dashWorkerSubmit(title, kind == 1 ? DASH_JOB_VISIBLE : 0, ripJobRun, ripJobDone, &rip);
	if (id < 0) {
		ripJobRun(&rip);
		return rip.ret;
	}
	if (kind != 1) {
		dashWorkerAwait(id, title, 0);
		return rip.ret;
	}
	rip_running = 1;
	while (!dashWorkerAwait(id, title, 1)) {
		static const char *const opts[] = {"Keep watching", "Continue in background", "Cancel the rip"};
		int c = dashModalSelect("Ripping the disc", opts, 3, 0);
		if (c == 1 && !dashWorkerDone(id)) {
			rip.background = 1;
			return 1; /* the toast reports the result */
		}
		if (c == 2)
			rip.cancel = 1;
	}
	return rip.ret;
}

void dashToolsCdvdRip(void)
{
	static const char *const pick[] = {"Save with this name", "Look up the game name online", "Type a name"};
	char name[128], dir[MAX_PATH], body[256];
	iox_stat_t st;
	int c;

	if (rip_running) {
		if (dashModalConfirm("CDVD Ripper", "A rip is running in the background.", "Cancel the rip", 1))
			rip.cancel = 1;
		return;
	}
	if (!dashWorkerAwaitAll("CDVD Ripper"))
		return;
	memset(&rip, 0, sizeof(rip));
	if (ripRun(0, "Reading the disc")) {
		if (rip.type == SCECdPSCD || rip.type == SCECdPSCDDA)
			dashModalMessage(DI_DISC, "CDVD Ripper", "This is a PS1 disc. PS1 ripping is not available yet.", NULL);
		else
			dashModalMessage(DI_WARNING, "CDVD Ripper", rip.error[0] ? rip.error : "Insert a PS2 game disc.", NULL);
		return;
	}
	if (!rip.id[0])
		snprintf(rip.id, sizeof(rip.id), "DISC");
	cdvdRipFileName(rip.id, NULL, name, sizeof(name));
	for (;;) {
		snprintf(body, sizeof(body), "%s (%u MB)", name, (unsigned)(rip.sectors >> 9));
		c = dashModalSelect(body, pick, 3, 0);
		if (c < 0)
			return;
		if (c == 0)
			break;
		if (c == 2) {
			if (dashModalKeyboard("ISO name", name, sizeof(name) - 1) && !genCmpFileExt(name, "iso"))
				strncat(name, ".iso", sizeof(name) - strlen(name) - 1);
			continue;
		}
#if defined(ETH) && defined(WLE_NATIVE_CLOUD)
		char title[96];

		if (!ensureDashboardIpNetworkReady()) {
			dashModalMessage(DI_WARNING, "No network", dashboardIpNetworkError(), NULL);
			continue;
		}
		if (ripRun(2, "Looking up the game name") == 0 &&
		    cdvdRipTitleLookup(rip.list, (size_t)rip.list_size, rip.id, title, sizeof(title)))
			cdvdRipFileName(rip.id, title, name, sizeof(name));
		else
			dashModalMessage(DI_WARNING, "Name not found", rip.error[0] ? rip.error : "This title ID is not in the list.", NULL);
		free(rip.list);
		rip.list = NULL;
#else
		dashModalMessage(DI_WARNING, "Not in this build", "This build has no network support.", NULL);
#endif
	}
	if (!dashPickPath("Where to save the ISO", "", DASH_PICK_FOLDER, NULL, dir, sizeof(dir)))
		return;
	if (!strncmp(dir, "mc", 2) || !strncmp(dir, "vmc", 3) || !strncmp(dir, "cdrom", 5) || !strncmp(dir, "rom", 3)) {
		dashModalMessage(DI_WARNING, "Pick another place", "ISOs go to USB, HDD, MX4SIO, MMCE or a network share.", NULL);
		return;
	}
	if (snprintf(rip.path, sizeof(rip.path), "%s%s", dir, name) >= (int)sizeof(rip.path))
		return;
	if (!ensurePathDeviceStackReady(rip.path))
		return;
	if (genGetStat(rip.path, &st) >= 0 &&
	    !dashModalConfirm("Replace the ISO?", rip.path, "Replace", 1))
		return;
	if (ripRun(1, "Ripping the disc") == 1)
		return;
	if (rip.ret == 0)
		dashModalMessage(DI_DISC, "ISO saved", rip.path, NULL);
	else
		dashModalMessage(DI_WARNING, "Rip stopped", rip.error, rip.cancel ? "The partial ISO was removed." : NULL);
}
