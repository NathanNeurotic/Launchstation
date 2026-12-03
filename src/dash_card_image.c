//--------------------------------------------------------------
//File name:   dash_card_image.c
//Dump a real memory card (mc0:-mc7:) to an image file, and write a PS2 card
//image back to a real card. File Browser rows "Back up a memory card here..."
//(in the folder being browsed) and "Write to a real memory card..." (on a card
//image). The card logic is src/mc_image.c, the card access mcimage.irx
//(src/mc_image_rpc.c).
//
//Dump: .ps2 with ECC (PCSX2 format), .mcd without ECC, or .mcr for a PS1
//card. A new file only, never over one; read back and compared to what was
//read from the card.
//Restore, in this order, so no check comes after the first erase:
//  1. the card in the slot is a PS2 card of exactly the image's size and the
//     image is a formatted PS2 card image of exactly that size;
//  2. the image is read to its end;
//  3. the user confirms, naming the slot and that everything on it goes;
//  4. the card is dumped to WLE-Safety/ beside the image and the copy read
//     back; when that cannot be done the user is asked again;
//  5. every block is erased, written and read back.
//Idea and flow after bucanero's Apollo Save Tool for PS2 (apollo-ps2 v1.5.0);
//this code is new.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "filer_shared.h"
#include "init.h"
#include "mc_unit.h"
#include "mc_card_export.h"
#include "mc_image.h"
#include "mc_image_rpc.h"
#include "mc_sha256.h"
#include "mmce_card_switch.h"
#include "dash_card_tool.h"
#include "debug_log.h"

/* Where a card image too large for a memory card can go, naming only devices in this build. */
#if defined(MMCE) && defined(ETH)
#define DASH_IMAGE_FOLDER_HINT "Choose a folder on USB, HDD, MMCE or the network."
#elif defined(MMCE)
#define DASH_IMAGE_FOLDER_HINT "Choose a folder on USB, HDD or MMCE."
#elif defined(ETH)
#define DASH_IMAGE_FOLDER_HINT "Choose a folder on USB, HDD or the network."
#else
#define DASH_IMAGE_FOLDER_HINT "Choose a folder on USB or HDD."
#endif

#define CI_CHUNK 8448 /* one erase block with its spare bytes */

typedef struct {
	int fd;
	int failed;
	McSha256 *sha; /* when set, what is read is hashed too */
} CiFile;

static uint8_t ci_back[CI_CHUNK] __attribute__((aligned(64)));
static uint8_t ci_page[MCI_PAGE] __attribute__((aligned(64)));

static int ciSinkWrite(void *ctx, const uint8_t *buf, uint32_t len)
{
	CiFile *f = ctx;
	uint32_t done = 0;

	while (done < len) {
		int n = genWrite(f->fd, (void *)(buf + done), (int)(len - done));

		if (n <= 0) {
			f->failed = 1;
			return -1;
		}
		done += (uint32_t)n;
	}
	return 0;
}

static int ciSourceRead(void *ctx, uint8_t *buf, uint32_t len)
{
	CiFile *f = ctx;
	uint32_t done = 0;

	while (done < len) {
		int n = genRead(f->fd, buf + done, (int)(len - done));

		if (n <= 0) {
			f->failed = 1;
			return -1;
		}
		done += (uint32_t)n;
	}
	if (f->sha != NULL)
		mcSha256Update(f->sha, buf, len);
	return 0;
}

static const char *ciTitle;

static void ciProgress(void *ctx, uint32_t done, uint32_t total)
{
	(void)ctx;
	if (done % 16 == 0 || done == total) /* every frame is a full redraw */
		dashLoadingStatus(ciTitle, (int)done, (int)total);
}

/* mcN:, the kind of card there and its size, for the rows of the slot list */
static void ciCardLabel(int unit, char *out, int size)
{
	int type = 0, free_kb = 0, present = filerRootMcPresent(unit, &type, &free_kb);

	if (present > 0)
		snprintf(out, size, "mc%d:  %s card", unit, type == 2 ? "PS2" : type == 1 ? "PS1" : "memory");
	else
		snprintf(out, size, "mc%d:  %s", unit, present < 0 ? "not checked yet" : "no card");
}

/* 1 when the card in that slot says it is a PS2 card, formatted or not. The
 * browser's presence cache only counts formatted cards, and a card left
 * unformatted by a stopped restore has to be offered again. */
static int ciHasPs2Card(int unit)
{
	const McImgCardOps *ops = mcImgRealCards();
	McImgCard card;

	return ops != NULL && ops->spec(ops->ctx, unit, &card) == MCI_OK && card.type == MCI_TYPE_PS2;
}

/* Pick the slot: only slots that exist are listed. Returns the unit, or -1. */
static int ciPickSlot(const char *title, int want_type)
{
	static char labels[MC_UNITS][40];
	const char *rows[MC_UNITS];
	int unit_of[MC_UNITS], n = 0, unit, pick, any = 0;

	for (unit = 0; unit < MC_UNITS; unit++) {
		int type = 0, present;

		if (!mcUnitAvailable(unit))
			continue;
		present = filerRootMcPresent(unit, &type, NULL);
		ciCardLabel(unit, labels[n], sizeof(labels[n]));
		if (present > 0 && (want_type == 0 || type == want_type)) {
			any = 1;
		} else if (want_type == 2 && present <= 0 && ciHasPs2Card(unit)) {
			any = 1;
			snprintf(labels[n], sizeof(labels[n]), "mc%d:  PS2 card, not formatted", unit);
		}
		rows[n] = labels[n];
		unit_of[n++] = unit;
	}
	if (!n || !any) {
		dashModalMessage(DI_WARNING, "No memory card",
		                 want_type == 2 ? "There is no PS2 memory card in a slot." : "There is no memory card in a slot.", NULL);
		return -1;
	}
	pick = dashModalChoice(title, rows, n, 0);
	return pick < 0 ? -1 : unit_of[pick];
}

/* The memory card file servers share mcman's state with this tool */
static int ciServersIdle(void)
{
#ifdef ETH
	if (isFtpServerRunning() || isSmbServerRunning()) {
		dashModalMessage(DI_WARNING, "Stop the servers first",
		                 "The FTP or SMB server is running and can reach the memory cards. Stop it in Network settings, then try again.",
		                 NULL);
		return 0;
	}
#endif
	return 1;
}

static void ciSpare(const uint8_t page[MCI_PAGE], uint8_t spare[MCI_SPARE])
{
	uint8_t out[MCI_PAGE + MCI_SPARE];

	mcCardPcsx2Page(page, out);
	memcpy(spare, out + MCI_PAGE, MCI_SPARE);
}

/* "<folder><stem>-NNNN<ext>" not yet there; 0 on success */
static int ciNewName(const char *folder, const char *stem, const char *ext, char *dest, int size)
{
	int i;

	for (i = 1; i < 10000; i++) {
		if (snprintf(dest, size, "%s%s-%04d%s", folder, stem, i, ext) >= size)
			return -1;
		if (!wleExists(dest))
			return 0;
	}
	return -1;
}

/* Read the file back and hash it: the copy on disk must be what was read from the card */
static int ciVerifyFile(const char *path, uint64_t bytes, const uint8_t want[32])
{
	McSha256 sha;
	uint8_t got[32];
	uint64_t done = 0;
	int fd = genOpen(path, FIO_O_RDONLY), ok = fd >= 0, chunks = 0;

	if (!ok)
		return -1;
	mcSha256Init(&sha);
	while (ok && done < bytes) {
		uint32_t want_len = bytes - done > sizeof(ci_back) ? (uint32_t)sizeof(ci_back) : (uint32_t)(bytes - done);
		int n = genRead(fd, ci_back, (int)want_len);

		ok = n > 0;
		if (ok) {
			mcSha256Update(&sha, ci_back, (size_t)n);
			done += (uint64_t)n;
		}
		if (ok && ++chunks % 16 == 0)
			dashLoadingStatus("Checking the copy", (int)(done >> 10), (int)(bytes >> 10));
	}
	if (ok) /* nothing may follow */
		ok = genRead(fd, ci_back, 1) <= 0;
	genClose(fd);
	if (!ok)
		return -1;
	mcSha256Final(&sha, got);
	return memcmp(got, want, 32) == 0 ? 0 : -1;
}

/* Dump mcN: to path (a new file) and read it back. *res gets the dump's totals. */
static int ciDumpToFile(int unit, int ps1, int ecc, const char *path, McImgDumpResult *res)
{
	const McImgCardOps *ops = mcImgRealCards();
	CiFile f;
	int r;

	if (ops == NULL)
		return MCI_ERR_NOCARD;
	f.failed = 0;
	f.sha = NULL;
	f.fd = genOpen(path, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL);
	if (f.fd < 0)
		return MCI_ERR_FILE;
	ciTitle = ps1 ? "Reading the PS1 card" : "Reading the card";
	debugLog("card backup: mc%d (%s) to %s", unit, ps1 ? "PS1" : ecc ? "PS2, with ECC" : "PS2", path);
	r = ps1 ? mcImgDumpPs1(ops, unit, ciSinkWrite, &f, ciProgress, NULL, res) :
	          mcImgDumpPs2(ops, unit, ecc ? ciSpare : NULL, ciSinkWrite, &f, ciProgress, NULL, res);
	if (genClose(f.fd) < 0 && r == MCI_OK)
		r = MCI_ERR_FILE;
	if (r == MCI_OK && ciVerifyFile(path, res->bytes, res->sha256) != 0)
		r = MCI_ERR_FILE;
	debugLog("card backup: mc%d result %d (%s), %u bytes, %u pages with ECC errors", unit, r, mcImgError(r),
	         (unsigned)res->bytes, (unsigned)res->ecc_errors);
	if (r != MCI_OK)
		genRemove((char *)path);
	return r;
}

void dashCardBackupReal(const char *folder)
{
	static const char *const formats[] = {".ps2 with ECC (PCSX2 and other tools)", ".mcd without ECC (Launchstation, OPL, MMCE)"};
	McImgCard card;
	McImgDumpResult res;
	char where[MAX_PATH], dest[MAX_PATH], body[256], stem[16];
	const McImgCardOps *ops;
	const char *ext;
	int unit, type = 0, ps1, ecc = 0, r, mmce = mmceCardUnit(folder);
	size_t len;

	if (!strncmp(folder, "mc", 2) || !strncmp(folder, "vmc", 3)) {
		dashModalMessage(DI_WARNING, "Choose another folder",
		                 "A card image does not fit on a memory card. " DASH_IMAGE_FOLDER_HINT, folder);
		return;
	}
	/* Outside MemoryCards/ on MMCE, where the firmware never looks for cards */
	if (mmce >= 0)
		snprintf(where, sizeof(where), "mmce%d:/WLE-Backup/", mmce);
	else {
		dashStrCopy(where, folder, sizeof(where));
		len = strlen(where);
		if (len == 0 || len + 2 >= sizeof(where))
			return;
		if (where[len - 1] != '/' && where[len - 1] != ':') {
			where[len] = '/';
			where[len + 1] = 0;
		}
	}
	if (!ciServersIdle())
		return;
	unit = ciPickSlot("Back up which memory card?", 0);
	if (unit < 0)
		return;
	dashLoadingBegin("Looking at the card");
	ops = mcImgRealCards();
	r = ops != NULL ? ops->spec(ops->ctx, unit, &card) : MCI_ERR_NOCARD;
	dashLoadingEnd();
	if (r != MCI_OK) {
		dashModalMessage(DI_WARNING, "Cannot read the card", mcImgError(r), NULL);
		return;
	}
	type = card.type;
	ps1 = type == MCI_TYPE_PS1 || type == MCI_TYPE_PDA;
	if (!ps1) {
		int choice = dashModalChoice("Image format", formats, 2, 0);

		if (choice < 0)
			return;
		ecc = choice == 0;
	}
	ext = ps1 ? ".mcr" : ecc ? ".ps2" : ".mcd";
	snprintf(stem, sizeof(stem), "mc%d-card", unit);
	if (ciNewName(where, stem, ext, dest, sizeof(dest)) != 0) {
		dashModalMessage(DI_WARNING, "Cannot name the copy", "Every name from 0001 to 9999 is taken here.", where);
		return;
	}
	if (ps1)
		snprintf(body, sizeof(body), "The whole PS1 card in mc%d: (128 KB) is copied to a new file. The card is only read.", unit);
	else
		snprintf(body, sizeof(body), "The whole PS2 card in mc%d: (%u MB) is copied to a new file%s. The card is only read.", unit,
		         (unsigned)(card.pages / 2048), ecc ? ", with the spare bytes PCSX2 stores" : "");
	if (!dashModalConfirm("Back up this card?", body, "Back up", 0))
		return;

	if (mmce >= 0) { /* the folder is only made once the user said yes */
		char dir[MAX_PATH];

		dashStrCopy(dir, where, sizeof(dir));
		dir[strlen(dir) - 1] = 0;
		genMkdir(dir, fileMode);
	}
	dashLoadingBegin("Backing up the memory card");
	r = ciDumpToFile(unit, ps1, ecc, dest, &res);
	dashLoadingEnd();
	if (r != MCI_OK) {
		dashModalMessage(DI_WARNING, "Backup failed", mcImgError(r), dest);
		return;
	}
	if (res.ecc_errors)
		snprintf(body, sizeof(body),
		         "Written and read back. %u page%s had a bad ECC the card could not correct; they are copied as the card holds them.",
		         (unsigned)res.ecc_errors, res.ecc_errors == 1 ? "" : "s");
	else
		snprintf(body, sizeof(body), "Written and read back; every byte matches what the card returned.");
	dashModalMessage(res.ecc_errors ? DI_WARNING : DI_MC, "Memory card backed up", body, dest);
}

/* "<image folder>WLE-Safety/", like the card tool's safety copies */
static int ciSafetyFolder(const char *image, char *out, int size)
{
	const char *slash = strrchr(image, '/'), *colon = strrchr(image, ':');
	int unit = mmceCardUnit(image), len;

	if (unit >= 0) /* outside MemoryCards/, where the firmware never looks */
		return snprintf(out, size, "mmce%d:/WLE-Safety/", unit) < size;
	if (slash == NULL)
		slash = colon;
	if (slash == NULL)
		return 0;
	len = (int)(slash - image) + 1;
	if (len <= 0 || len + 12 >= size)
		return 0;
	memcpy(out, image, len);
	strcpy(out + len, "WLE-Safety/");
	return 1;
}

void dashCardRestoreReal(const char *image)
{
	McImgPlan plan;
	McImgDumpResult res;
	McSha256 sha;
	uint8_t seen[32], again[32];
	CiFile f;
	char safety[MAX_PATH], folder[MAX_PATH], body[320], stem[24], title[48];
	const McImgCardOps *ops;
	int unit, r, fd, safety_made = 0, mc_type = 0, mc_fmt = 0, mc_free = 0, ret = 0;
	s64 size;

	if (!ciServersIdle())
		return;
	/* An image the MMCE device serves may be the very card in the chosen slot:
	 * the erase would destroy the file it is read from. */
	if (mmceCardMaybeServed(image) != MMCE_SERVED_NO) {
		dashModalMessage(DI_WARNING, "This card image is in use",
		                 "An MMCE device is serving this image, or Launchstation cannot rule that out. Copy it to another folder first, then write the copy.",
		                 image);
		return;
	}
	unit = ciPickSlot("Write the image to which card?", 2);
	if (unit < 0)
		return;

	/* 1. both ends must agree, before anything is touched */
	dashLoadingBegin("Checking the image and the card");
	fd = genOpen(image, FIO_O_RDONLY);
	size = fd >= 0 ? genLseek(fd, 0, SEEK_END) : -1;
	r = size > 0 && genLseek(fd, 0, SEEK_SET) == 0 ? MCI_OK : MCI_ERR_FILE;
	f.fd = fd;
	f.failed = 0;
	f.sha = NULL;
	if (r == MCI_OK && ciSourceRead(&f, ci_page, MCI_PAGE) != 0)
		r = MCI_ERR_BADIMAGE; /* shorter than a page */
	ops = r == MCI_OK ? mcImgRealCards() : NULL;
	if (r == MCI_OK)
		r = ops != NULL ? mcImgRestoreCheck(ops, unit, ci_page, (uint64_t)size, &plan) : MCI_ERR_NOCARD;

	/* 2. the whole file reads */
	if (r == MCI_OK && genLseek(fd, 0, SEEK_SET) == 0) {
		ciTitle = "Reading the image";
		mcSha256Init(&sha);
		f.sha = &sha;
		r = mcImgRestoreScan(&plan, ciSourceRead, &f, ciProgress, NULL);
		f.sha = NULL;
		mcSha256Final(&sha, seen);
	} else if (r == MCI_OK) {
		r = MCI_ERR_FILE;
	}
	if (fd >= 0)
		genClose(fd);
	dashLoadingEnd();
	if (r != MCI_OK) {
		dashModalMessage(DI_WARNING, "Cannot write this image", mcImgError(r), image);
		return;
	}

	/* 3. the user decides, knowing what goes */
	snprintf(body, sizeof(body),
	         "Everything on the memory card in mc%d: is ERASED and replaced by this %u MB image%s. "
	         "A copy of the card is saved first when it can be read.",
	         unit, (unsigned)(plan.pages / 2048), plan.has_spare ? " (its ECC bytes are not written; the card makes its own)" : "");
	snprintf(title, sizeof(title), "Erase mc%d: and write this image?", unit);
	if (!dashModalConfirm(title, body, "Erase and write", 1))
		return;

	/* 4. a safety copy of what is on the card now */
	if (ciSafetyFolder(image, folder, sizeof(folder))) {
		char dir[MAX_PATH];

		dashStrCopy(dir, folder, sizeof(dir));
		dir[strlen(dir) - 1] = 0;
		genMkdir(dir, fileMode);
		snprintf(stem, sizeof(stem), "mc%d-before-restore", unit);
		if (ciNewName(folder, stem, ".mcd", safety, sizeof(safety)) == 0) {
			dashLoadingBegin("Saving a copy of the card first");
			r = ciDumpToFile(unit, 0, 0, safety, &res);
			dashLoadingEnd();
			safety_made = r == MCI_OK;
		} else {
			r = MCI_ERR_FILE;
		}
	} else {
		r = MCI_ERR_FILE;
	}
	if (!safety_made) {
		snprintf(body, sizeof(body), "The card could not be copied first: %s. If you go on, what is on it now is lost for good.",
		         mcImgError(r));
		if (!dashModalConfirm("No safety copy", body, "Write anyway", 1))
			return;
	}

	/* 5. erase, write, read back */
	dashLoadingBegin("Writing the memory card");
	fd = genOpen(image, FIO_O_RDONLY);
	f.fd = fd;
	f.failed = 0;
	f.sha = NULL;
	/* Time has passed since the image was checked (the questions, the safety
	 * copy), and a network folder can change a file meanwhile. Read it once more
	 * through this very handle and go on only when it is the same bytes. */
	r = fd >= 0 && genLseek(fd, 0, SEEK_SET) == 0 ? MCI_OK : MCI_ERR_FILE;
	if (r == MCI_OK) {
		ciTitle = "Checking the image once more";
		mcSha256Init(&sha);
		f.sha = &sha;
		r = mcImgRestoreScan(&plan, ciSourceRead, &f, ciProgress, NULL);
		f.sha = NULL;
		mcSha256Final(&sha, again);
		if (r == MCI_OK && memcmp(seen, again, sizeof(seen)) != 0)
			r = MCI_ERR_BADIMAGE;
		if (r == MCI_OK && genLseek(fd, 0, SEEK_SET) != 0)
			r = MCI_ERR_FILE;
	}
	if (r != MCI_OK) {
		if (fd >= 0)
			genClose(fd);
		dashLoadingEnd();
		dashModalMessage(DI_WARNING, "Nothing was written",
		                 r == MCI_ERR_BADIMAGE ? "The image file changed while Launchstation was waiting. The card was not touched." : mcImgError(r),
		                 image);
		return;
	}
	ciTitle = "Writing the card";
	debugLog("card restore: %s to mc%d, %u pages", image, unit, (unsigned)plan.pages);
	r = mcImgRestorePs2(ops, unit, &plan, ciSourceRead, &f, ciProgress, NULL);
	genClose(fd);
	debugLog("card restore: mc%d result %d (%s)", unit, r, mcImgError(r));
	dashLoadingEnd();
	if (r != MCI_OK) {
		snprintf(body, sizeof(body), "%s. The card is now partly written and will not work until it is written again or formatted.%s",
		         mcImgError(r), safety_made ? " Its earlier contents are in the safety copy:" : "");
		dashModalMessage(DI_WARNING, "Writing stopped", body, safety_made ? safety : image);
		return;
	}

	/* 6. does the system see a card now */
	dashLoadingBegin("Reading the card again");
	if (filerPrepareMemoryCardRead(unit) == sceMcResSucceed &&
	    mcGetInfo(MC_UNIT_PORT(unit), MC_UNIT_SLOT(unit), &mc_type, &mc_free, &mc_fmt) == 0) {
		mcSync(0, NULL, &ret);
		(void)ret;
	} else {
		mc_fmt = 0;
	}
	dashLoadingEnd();
	if (mc_type == sceMcTypePS2 && mc_fmt)
		snprintf(body, sizeof(body), "Every block was written and read back. The card is formatted again with %d KB free.%s",
		         mc_free, safety_made ? " The copy of what it held before is beside the image." : "");
	else
		snprintf(body, sizeof(body),
		         "Every block was written and read back, but the system does not report a formatted card yet. Take the card out and put it back in.");
	dashModalMessage(mc_fmt ? DI_MC : DI_WARNING, "Memory card written", body, safety_made ? safety : NULL);
}

/* Copy protection of a save folder on a real card (mcN:/NAME): the flag the
 * console's own memory card browser sets, kept in the folder's attributes.
 * Only that one attribute is written, with the entry mcGetDir returned. */
void dashCardProtectSave(const char *path)
{
	static sceMcTblGetDir table __attribute__((aligned(64)));
	char name[40], title[48];
	int unit, port, slot, ret = -1, want;

	if (strncmp(path, "mc", 2) != 0 || path[2] < '0' || path[2] > '7' || path[3] != ':' || path[4] != '/' ||
	    path[5] == 0 || strlen(path + 5) > 33)
		return;
	dashStrCopy(name, path + 4, sizeof(name)); /* "/NAME" */
	if (name[strlen(name) - 1] == '/')
		name[strlen(name) - 1] = 0;
	if (strchr(name + 1, '/') != NULL || name[1] == 0)
		return;
	unit = path[2] - '0';
	port = MC_UNIT_PORT(unit);
	slot = MC_UNIT_SLOT(unit);
	if (!ciServersIdle())
		return;

	dashLoadingBegin("Reading the save");
	memset(&table, 0, sizeof(table));
	if (filerPrepareMemoryCardRead(unit) == sceMcResSucceed && mcGetDir(port, slot, name, 0, 1, &table) == 0) {
		mcSync(0, NULL, &ret);
	}
	dashLoadingEnd();
	if (ret != 1 || !(table.AttrFile & sceMcFileAttrSubdir)) {
		dashModalMessage(DI_WARNING, "Not done", "That save could not be read from the card.", path);
		return;
	}
	want = (table.AttrFile & sceMcFileAttrDupProhibit) ? 0 : 1;
	snprintf(title, sizeof(title), want ? "Copy-protect this save?" : "Remove copy protection?");
	if (!dashModalConfirm(title,
	                      want ? "The console will not copy this save to another card. Only its attribute changes."
	                           : "The console can copy this save again. Only its attribute changes.",
	                      want ? "Protect" : "Remove", 0))
		return;

	dashLoadingBegin(want ? "Protecting save" : "Unprotecting save");
	table.AttrFile = want ? (table.AttrFile | sceMcFileAttrDupProhibit) : (table.AttrFile & ~sceMcFileAttrDupProhibit);
	ret = -1;
	if (mcSetFileInfo(port, slot, name, &table, sceMcFileInfoAttr) == 0)
		mcSync(0, NULL, &ret);
	if (ret == 0) { /* read it back */
		memset(&table, 0, sizeof(table));
		ret = -1;
		if (mcGetDir(port, slot, name, 0, 1, &table) == 0)
			mcSync(0, NULL, &ret);
		if (ret != 1 || ((table.AttrFile & sceMcFileAttrDupProhibit) != 0) != (want != 0))
			ret = -1;
		else
			ret = 0;
	}
	dashLoadingEnd();
	if (ret == 0)
		dashToast(DASH_TOAST_OK, want ? "Save is now copy-protected" : "Copy protection removed");
	else
		dashModalMessage(DI_WARNING, "Not done", "The card did not take the change.", path);
}
