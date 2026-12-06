/* Tools > CDVD Ripper: copies the game disc in the drive to an image.
 * PS2 discs become an ISO (2048-byte sectors). PS1 discs become BIN+CUE or a
 * POPStarter VCD (raw 2352-byte sectors, every track). The disc is read on
 * the dashboard worker and written to the folder the user picks. Back while
 * it runs offers to keep ripping in the background or to cancel; a cancelled
 * or failed rip removes its partial file. */
#include "launchelf.h"
#include "dash_internal.h"
#include "filer_shared.h"
#include "init.h"
#include "cdvd_rip.h"
#include "cdvd_hdl.h"
#include "hdd_format.h"
#include <hdd-ioctl.h>
#include <errno.h>
#include <stdlib.h>
#if defined(ETH) && defined(WLE_NATIVE_CLOUD)
#include "cloud_http.h"
#endif

#define RIP_CHUNK 32     /* PS2 sectors per read: 64 KB */
#define RIP_CHUNK_RAW 16 /* PS1 raw sectors per read: 37 KB */

typedef struct {
	int kind;             /* 0 probe the disc, 1 rip, 2 fetch the title list */
	volatile int cancel;  /* set by the UI thread */
	int type, ret, background;
	int ps1, vcd, hdl, ntracks, cleanup_failed;
	uint32_t sectors, layer, done;
	CdvdRipTrack tracks[99];
	char id[16], path[MAX_PATH], cue[MAX_PATH], error[128];
	char hdl_title[65];
	char *list;
	int list_size;
} RipJob;

static RipJob rip;
static int rip_running;
static unsigned char rip_buf[RIP_CHUNK * 2048] __attribute__((aligned(64)));
static unsigned char rip_raw[RIP_CHUNK_RAW * CDVD_RIP_RAW] __attribute__((aligned(64)));
static unsigned char rip_toc[1024] __attribute__((aligned(64)));

static int ripRead(uint32_t lsn, uint32_t n, void *buf, int pattern, int cdda)
{
	sceCdRMode mode;
	int tries;

	mode.trycount = 5;
	mode.spindlctrl = SCECdSpinNom;
	mode.datapattern = pattern;
	mode.pad = 0;
	for (tries = 0; tries < 3; tries++) {
		int ok = cdda ? sceCdReadCDDA(lsn, n, buf, &mode) : sceCdRead(lsn, n, buf, &mode);
		if (ok && !sceCdSync(0) && sceCdGetError() == SCECdErNO)
			return 0;
	}
	return -1;
}

static void ripProbe(RipJob *j)
{
	j->ret = -1;
	j->type = sceCdGetDiskType();
	j->ps1 = j->type == SCECdPSCD || j->type == SCECdPSCDDA;
	if (!j->ps1 && j->type != SCECdPS2CD && j->type != SCECdPS2CDDA && j->type != SCECdPS2DVD)
		return;
	sceCdMmode(j->type == SCECdPS2DVD ? SCECdMmodeDvd : SCECdMmodeCd);
	sceCdDiskReady(0);
	if (j->ps1) {
		if (!sceCdGetToc(rip_toc) || !(j->ntracks = cdvdRipTocParse(rip_toc, j->tracks, &j->sectors))) {
			snprintf(j->error, sizeof(j->error), "The disc's track list could not be read.");
			return;
		}
	} else {
		if (ripRead(16, 1, rip_buf, SCECdSecS2048, 0) || !(j->sectors = cdvdRipVolumeSectors(rip_buf))) {
			snprintf(j->error, sizeof(j->error), "The disc's volume descriptor could not be read.");
			return;
		}
		/* A dual-layer DVD has a second volume descriptor at the first
		 * layer's volume size (layer 1 starts 16 sectors before it), as OPL
		 * finds it in a DVD9 ISO. No descriptor there: single layer. */
		if (j->type == SCECdPS2DVD && j->sectors > 16 && !ripRead(j->sectors, 1, rip_buf, SCECdSecS2048, 0)) {
			uint32_t more = cdvdRipVolumeSectors(rip_buf);
			if (more > 16 && more <= UINT32_MAX - j->sectors + 16) {
				j->layer = j->sectors - 16;
				j->sectors = j->layer + more;
			}
		}
	}
	j->id[0] = '\0';
	if (readSystemCnf() == (j->ps1 ? 1 : 2))
		cdvdRipTitleId(j->ps1 ? SystemCnf_BOOT : SystemCnf_BOOT2, j->id, sizeof(j->id));
	j->ret = 0;
}

/* Reads n raw PS1 sectors into rip_raw. Data sectors come as 2340 bytes and
 * get their sync pattern back; audio is read as CD-DA. A data read that fails
 * is tried as CD-DA, for audio pregap sectors listed under the data track. */
static int ripReadRaw(uint32_t lsn, uint32_t n, int audio)
{
	uint32_t i;

	if (!audio && !ripRead(lsn, n, rip_buf, SCECdSecS2340, 0)) {
		for (i = n; i-- > 0;)
			cdvdRipRawSector(rip_buf + i * 2340, rip_raw + i * CDVD_RIP_RAW);
		return 0;
	}
	return ripRead(lsn, n, rip_raw, SCECdSecS2352, 1);
}

static int ripWriteVcdHeader(int fd)
{
	int i;

	memset(rip_buf, 0, sizeof(rip_buf));
	cdvdRipVcdHeader(rip_toc, rip.sectors, rip_buf);
	for (i = 0; i < CDVD_RIP_VCD_HEADER / (int)sizeof(rip_buf); i++) {
		if (genWrite(fd, rip_buf, sizeof(rip_buf)) != (int)sizeof(rip_buf))
			return -1;
		if (i == 0)
			memset(rip_buf, 0, 0x410);
	}
	return 0;
}

static int ripWriteCue(RipJob *j)
{
	const char *bin = strrchr(j->path, '/');
	char *text = (char *)rip_buf;
	int fd, len, ok;

	bin = bin ? bin + 1 : j->path;
	len = cdvdRipCueSheet(bin, j->tracks, j->ntracks, text, sizeof(rip_buf));
	if (len < 0 || (fd = genOpen(j->cue, FIO_O_WRONLY | FIO_O_TRUNC | FIO_O_CREAT)) < 0)
		return -1;
	ok = genWrite(fd, text, len) == len;
	return genClose(fd) < 0 || !ok ? -1 : 0;
}

static int ripHdlDriveReady(uint32_t *apa)
{
	if (console_is_PSX || isFtpServerRunning() || isSmbServerRunning())
		return -ENOTSUP;
	return hddExistingMbrInfo(NULL, NULL, apa, NULL, NULL, NULL);
}

static int ripHdlAllocate(RipJob *j, uint32_t apa, CdvdHdlExtent *parts, unsigned *count, int *fd)
{
	static const char *const sizes[] = {"128M", "256M", "512M", "1G", "2G"};
	uint32_t remaining = j->sectors;
	unsigned part;
	int max = fileXioDevctl("hdd0:", HDIOC_MAXSECTOR, NULL, 0, NULL, 0);

	for (part = 0; part < CDVD_HDL_MAX_PARTS && remaining; part++) {
		uint32_t skip = part ? CDVD_HDL_SUB_SKIP : CDVD_HDL_MAIN_SKIP;
		unsigned size = 0;
		int ret, start, length;

		if (j->cancel)
			return -ECANCELED;
		while (size + 1 < sizeof(sizes) / sizeof(sizes[0]) &&
		       remaining > ((262144u << size) - skip) / 4 && (262144 << (size + 1)) <= max)
			size++;
		while ((ret = hddCheckAllocation(262144u << size)) == -ENOSPC && size)
			size--;
		if (ret < 0)
			return ret;
		if (!part) {
			char create[64];
			snprintf(create, sizeof(create), "%s,,,%s,CFS", j->path, sizes[size]);
			*fd = fileXioOpen(create, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL, 0);
			if (*fd < 0)
				return *fd;
		} else {
			ret = fileXioIoctl2(*fd, HIOCADDSUB, (void *)sizes[size], strlen(sizes[size]) + 1, NULL, 0);
			if (ret < 0)
				return ret;
			if (fileXioIoctl2(*fd, HIOCNSUB, NULL, 0, NULL, 0) != (int)part)
				return -EIO;
		}
		start = fileXioIoctl2(*fd, HIOCGETPARTSTART, &part, sizeof(part), NULL, 0);
		length = fileXioIoctl2(*fd, HIOCGETSIZE, &part, sizeof(part), NULL, 0);
		if ((start <= 0 && start >= -4095) || length != (int)(262144u << size) ||
		    (uint64_t)(uint32_t)start + length > apa)
			return -EIO;
		parts[part].start = (uint32_t)start;
		parts[part].sectors = (uint32_t)length;
		uint32_t usable = ((uint32_t)length - skip) / 4;
		remaining -= remaining < usable ? remaining : usable;
	}
	if (remaining)
		return -ENOSPC;
	*count = part;
	if (cdvdHdlHeader(rip_buf, j->hdl_title, j->id, j->type == SCECdPS2DVD, j->layer, j->sectors, parts, part) < 0)
		return -EINVAL;
	int offset = (CDVD_HDL_HEADER_LBA - 8) * 512;
	return fileXioLseek(*fd, offset, FIO_SEEK_SET) == offset && fileXioWrite(*fd, rip_buf, 1024) == 1024 ? 0 : -EIO;
}

static void ripHdlCopy(RipJob *j)
{
	CdvdHdlExtent parts[CDVD_HDL_MAX_PARTS];
	uint64_t total = (uint64_t)j->sectors * 2048;
	u64 start = Timer();
	uint32_t apa;
	unsigned part, count = 0;
	int fd = -1, publish = 0, ret = ripHdlDriveReady(&apa);
	char text[96];

	j->ret = -1;
	if (ret >= 0)
		ret = ripHdlAllocate(j, apa, parts, &count, &fd);
	if (ret < 0) {
		if (ret == -EEXIST)
			snprintf(j->error, sizeof(j->error), "A partition already has this name. Choose a different title.");
		else if (ret == -ECANCELED)
			snprintf(j->error, sizeof(j->error), "Cancelled.");
		else
			snprintf(j->error, sizeof(j->error), "Could not prepare the HDL partition (%d). Check the APA layout and available space.", ret);
		goto done;
	}
	for (part = 0; part < count; part++) {
		uint32_t skip = part ? CDVD_HDL_SUB_SKIP : CDVD_HDL_MAIN_SKIP;
		uint32_t end = j->done + (parts[part].sectors - skip) / 4;
		if (end > j->sectors)
			end = j->sectors;
		ret = fileXioIoctl2(fd, HIOC_RIP_EXTENT, &part, sizeof(part), NULL, 0);
		if (ret < 0) {
			snprintf(j->error, sizeof(j->error), "Could not open HDL extent %u (%d).", part + 1, ret);
			goto done;
		}
		while (j->done < end) {
			uint32_t n = end - j->done;
			if (j->cancel)
				goto cancelled;
			if (n > RIP_CHUNK)
				n = RIP_CHUNK;
			if (ripRead(j->done, n, rip_buf, SCECdSecS2048, 0)) {
				snprintf(j->error, sizeof(j->error), "The disc could not be read at sector %u.", (unsigned)j->done);
				goto done;
			}
			if (fileXioWrite(fd, rip_buf, n * 2048) != (int)(n * 2048)) {
				snprintf(j->error, sizeof(j->error), "The HDD could not write sector %u.", (unsigned)j->done);
				goto done;
			}
			j->done += n;
			cdvdRipProgressText((uint64_t)j->done * 2048, total, (uint32_t)(Timer() - start), text, sizeof(text));
			dashWorkerStatus(text, j->done >> 9, (int)(total >> 20));
		}
	}
	if (j->cancel)
		goto cancelled;
	/* Once the journal write starts its result can be ambiguous after I/O failure. */
	publish = 1;
	ret = fileXioIoctl2(fd, HIOC_RIP_PUBLISH, NULL, 0, NULL, 0);
	if (ret == 0)
		j->ret = 0;
	else
		snprintf(j->error, sizeof(j->error), "Could not confirm the HDL partition was saved (%d). Check HDD Manager.", ret);
	goto done;
cancelled:
	snprintf(j->error, sizeof(j->error), "Cancelled.");
done:
	if (fd >= 0) {
		ret = fileXioClose(fd);
		if (!publish && (ret < 0 || fileXioRemove(j->path) < 0))
			j->cleanup_failed = 1;
	}
	sceCdStop();
	sceCdSync(0);
}

static void ripCopy(RipJob *j)
{
	u64 start = Timer();
	int unit = j->ps1 ? CDVD_RIP_RAW : 2048, track = 0;
	uint64_t total = (uint64_t)j->sectors * unit + (j->vcd ? CDVD_RIP_VCD_HEADER : 0);
	char text[96];
	int fd, r;

	j->ret = -1;
	j->done = 0;
	fd = genOpen(j->path, FIO_O_WRONLY | FIO_O_TRUNC | FIO_O_CREAT);
	if (fd < 0) {
		snprintf(j->error, sizeof(j->error), "The image file could not be created (%d).", fd);
		return;
	}
	if (genReserveContiguous(fd, j->path, total) == -EIO) {
		snprintf(j->error, sizeof(j->error), "The destination failed while making room for the image.");
		goto out;
	}
	if (j->vcd && ripWriteVcdHeader(fd)) {
		snprintf(j->error, sizeof(j->error), "Writing the VCD header failed.");
		goto out;
	}
	while (j->done < j->sectors) {
		uint32_t n = j->sectors - j->done, end;
		unsigned char *buf = rip_buf;
		if (j->cancel) {
			snprintf(j->error, sizeof(j->error), "Cancelled.");
			goto out;
		}
		if (j->ps1) {
			while (track + 1 < j->ntracks && j->done >= j->tracks[track + 1].lba)
				track++;
			/* one read never spans two tracks */
			end = track + 1 < j->ntracks ? j->tracks[track + 1].lba : j->sectors;
			if (n > end - j->done)
				n = end - j->done;
			if (n > RIP_CHUNK_RAW)
				n = RIP_CHUNK_RAW;
			r = ripReadRaw(j->done, n, j->tracks[track].audio);
			buf = rip_raw;
		} else {
			if (n > RIP_CHUNK)
				n = RIP_CHUNK;
			r = ripRead(j->done, n, rip_buf, SCECdSecS2048, 0);
		}
		if (r) {
			snprintf(j->error, sizeof(j->error), "The disc could not be read at sector %u.", (unsigned)j->done);
			goto out;
		}
		if ((r = genWrite(fd, buf, (int)n * unit)) != (int)n * unit) {
			if ((uint64_t)(j->done + n) * unit > 0xFFFFFFFFULL)
				snprintf(j->error, sizeof(j->error), "Writing stopped at 4 GB. FAT32 can't hold larger files; use exFAT or the HDD.");
			else
				snprintf(j->error, sizeof(j->error), "Writing the image failed (%d). The destination may be full.", r);
			goto out;
		}
		j->done += n;
		cdvdRipProgressText((uint64_t)j->done * unit, total, (uint32_t)(Timer() - start), text, sizeof(text));
		dashWorkerStatus(text, (int)((uint64_t)j->done * unit >> 20), (int)(total >> 20));
	}
	j->ret = 0;
out:
	if (genClose(fd) < 0 && j->ret == 0) {
		snprintf(j->error, sizeof(j->error), "Closing the image failed.");
		j->ret = -1;
	}
	if (j->ret == 0 && j->ps1 && !j->vcd && ripWriteCue(j)) {
		snprintf(j->error, sizeof(j->error), "Writing the .cue failed.");
		genRemove(j->cue);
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
	j->ret = cloudHttpDownloadMem(j->ps1 ? CDVD_RIP_TITLES_PS1_URL : CDVD_RIP_TITLES_URL, (unsigned char *)j->list,
	                              CDVD_RIP_TITLES_MAX, ca, &j->list_size, NULL, j->error, sizeof(j->error)) < 0 ? -1 : 0;
}
#endif

static void ripJobRun(void *arg)
{
	RipJob *j = arg;

	if (j->kind == 0)
		ripProbe(j);
	else if (j->kind == 1) {
		if (j->hdl)
			ripHdlCopy(j);
		else
			ripCopy(j);
	}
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
		snprintf(msg, sizeof(msg), "%s saved: %s", j->hdl ? "HDL game" : "Disc image", j->path);
	else
		snprintf(msg, sizeof(msg), "Rip stopped: %s%s", j->error, j->cleanup_failed ? " Check HDD Manager." : "");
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
	static const char *const formats[] = {"BIN + CUE", "VCD for POPStarter"};
	static const char *const ps2_formats[] = {"ISO file", "HDL game on the internal HDD"};
	char name[128], dir[MAX_PATH], body[256];
	const char *ext = "iso";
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
		dashModalMessage(DI_WARNING, "CDVD Ripper", rip.error[0] ? rip.error : "Insert a PS2 or PS1 game disc.", NULL);
		return;
	}
	if (rip.ps1) {
		if ((c = dashModalSelect("PS1 disc: save as", formats, 2, 0)) < 0)
			return;
		rip.vcd = c == 1;
		ext = rip.vcd ? "VCD" : "bin";
	} else if (!console_is_PSX && cdvdHdlValidId(rip.id)) {
		c = dashModalSelect("PS2 disc: save as", ps2_formats, 2, 0);
		if (c < 0)
			return;
		rip.hdl = c == 1;
	}
	if (!rip.id[0])
		snprintf(rip.id, sizeof(rip.id), "DISC");
	if (rip.hdl)
		snprintf(name, sizeof(name), "%s", rip.id);
	else
		cdvdRipFileName(rip.id, NULL, ext, name, sizeof(name));
	for (;;) {
		snprintf(body, sizeof(body), "%s (%u MB)", name, (unsigned)((uint64_t)rip.sectors * (rip.ps1 ? CDVD_RIP_RAW : 2048) >> 20));
		c = dashModalSelect(body, pick, 3, 0);
		if (c < 0)
			return;
		if (c == 0)
			break;
		if (c == 2) {
			if (rip.hdl)
				dashModalKeyboard("Game title", name, 65);
			else if (dashModalKeyboard("File name", name, sizeof(name) - 5) && !genCmpFileExt(name, ext)) {
				strcat(name, ".");
				strcat(name, ext);
			}
			continue;
		}
#if defined(ETH) && defined(WLE_NATIVE_CLOUD)
		char title[96];

		if (!ensureDashboardIpNetworkReady()) {
			dashModalMessage(DI_WARNING, "No network", dashboardIpNetworkError(), NULL);
			continue;
		}
		if (ripRun(2, "Looking up the game name") == 0 &&
		    cdvdRipTitleLookup(rip.list, (size_t)rip.list_size, rip.id, title, sizeof(title))) {
			if (rip.hdl)
				snprintf(name, sizeof(name), "%.64s", title);
			else
				cdvdRipFileName(rip.id, title, ext, name, sizeof(name));
		}
		else
			dashModalMessage(DI_WARNING, "Name not found", rip.error[0] ? rip.error : "This title ID is not in the list.", NULL);
		free(rip.list);
		rip.list = NULL;
#else
		dashModalMessage(DI_WARNING, "Not in this build", "This build has no network support.", NULL);
#endif
	}
	if (rip.hdl) {
		const char *part_name = name[0] ? name : rip.id;
		char suffix[17];
		unsigned i;

		for (i = 0; part_name[i] && i < sizeof(suffix) - 1; i++) {
			unsigned char ch = part_name[i];
			suffix[i] = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
			            (ch >= '0' && ch <= '9') || ch == '-' ? ch : '_';
		}
		suffix[i] = '\0';
		snprintf(rip.path, sizeof(rip.path), "hdd0:PP.%s..%s", rip.id, suffix);
		snprintf(rip.hdl_title, sizeof(rip.hdl_title), "%.64s", part_name);
		if (isFtpServerRunning() || isSmbServerRunning() || !loadHddModules() || ripHdlDriveReady(NULL) < 0) {
			dashModalMessage(DI_WARNING, "HDL unavailable", "Use a formatted APA, APA Jail A2 or Type D drive and stop the FTP and SMB servers.", NULL);
			return;
		}
		if (!dashModalConfirm("Install HDL game?", rip.path, "Rip to HDD", 0) || ripRun(1, "Ripping to the HDD") == 1)
			return;
		if (rip.ret == 0)
			dashModalMessage(DI_DISC, "HDL game saved", rip.path, NULL);
		else
			dashModalMessage(DI_WARNING, "Rip stopped", rip.error, rip.cleanup_failed ? "Check HDD Manager for the incomplete partition." : NULL);
		return;
	}
	if (!dashPickPath("Where to save the image", "", DASH_PICK_FOLDER, NULL, dir, sizeof(dir)))
		return;
	if (!strncmp(dir, "mc", 2) || !strncmp(dir, "vmc", 3) || !strncmp(dir, "cdrom", 5) || !strncmp(dir, "rom", 3)) {
		dashModalMessage(DI_WARNING, "Pick another place", "Disc images go to USB, HDD, MX4SIO, MMCE or a network share.", NULL);
		return;
	}
	if (snprintf(rip.path, sizeof(rip.path), "%s%s", dir, name) >= (int)sizeof(rip.path))
		return;
	snprintf(rip.cue, sizeof(rip.cue), "%.*s.cue", (int)(strlen(rip.path) - strlen(ext) - 1), rip.path);
	if (!ensurePathDeviceStackReady(rip.path))
		return;
	if (genGetStat(rip.path, &st) >= 0 &&
	    !dashModalConfirm("Replace the file?", rip.path, "Replace", 1))
		return;
	if (ripRun(1, "Ripping the disc") == 1)
		return;
	if (rip.ret == 0)
		dashModalMessage(DI_DISC, "Disc image saved", rip.path, rip.ps1 && !rip.vcd ? rip.cue : NULL);
	else
		dashModalMessage(DI_WARNING, "Rip stopped", rip.error, "The partial file was removed.");
}
