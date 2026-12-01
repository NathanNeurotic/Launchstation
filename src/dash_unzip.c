//--------------------------------------------------------------
//File name:   dash_unzip.c
//"Extract .zip here..." in the File Browser: every file of a .zip goes into
//a folder named after it, next to it. Reuses the installer's reader
//(install_archive.c): stored and deflate entries, CRC checked, no ZIP64, no
//encryption, at most 1024 entries. Names that would leave the folder, or are
//over 255 bytes, are skipped. A file is opened only when its first bytes
//arrive, after the reader's checks of its entry; one that fails after that is
//removed. A file already there with the same name is replaced only after a
//first pass over the entry, writing nothing, has passed every check, CRC too.
//What mkdir answers is not trusted (smb:, nfs: and MMCE answer 0 for a name
//already there): a folder is checked by opening it as one and, as nfs: and
//MMCE open a file that way too, by what the device calls it.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "filer_shared.h"
#include "install_archive.h"
#include <errno.h>

#define UNZIP_TAIL (128u * 1024u)     /* the end of the archive kept in memory */
#define UNZIP_LIST_MAX (512u * 1024u) /* a longer name list is kept too, up to this */

typedef struct {
	int input, output, at, total; /* at: the entry being extracted, of total */
	u32 tail_start, tail_size;    /* the end of the archive (its name list), kept in memory */
	unsigned char *tail;
	char *dest; /* the file being written, opened at its first bytes; NULL: drop them */
} Unzip;

static int unzipRead(void *ctx, uint32_t offset, void *data, unsigned size)
{
	Unzip *z = ctx;
	unsigned done = 0;

	if (offset >= z->tail_start && size <= z->tail_size && offset - z->tail_start <= z->tail_size - size) {
		memcpy(data, z->tail + (offset - z->tail_start), size);
		return 0;
	}
	if (genLseek(z->input, offset, SEEK_SET) != offset)
		return -EIO;
	while (done < size) {
		int n = genRead(z->input, (unsigned char *)data + done, size - done);

		if (n <= 0 || (unsigned)n > size - done)
			return n < 0 ? n : -EIO;
		done += n;
	}
	return 0;
}

static int unzipWrite(void *ctx, const void *data, unsigned size)
{
	Unzip *z = ctx;
	unsigned done = 0;

	dashLoadingStatus(NULL, z->at, z->total); /* keeps the screen moving through a large file */
	if (z->dest == NULL)
		return 0;
	if (z->output < 0) {
		z->output = genOpen(z->dest, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC);
		if (z->output < 0)
			return z->output;
	}
	while (done < size) {
		int n = genWrite(z->output, (void *)((const unsigned char *)data + done), size - done);

		if (n <= 0 || (unsigned)n > size - done)
			return n < 0 ? n : -EIO;
		done += n;
	}
	return 0;
}

/* 1 when path opens as a folder and the device does not call it a file (nfs:
 * and MMCE open a file as a folder too). */
static int unzipIsFolder(char *path)
{
	iox_stat_t st;
	int fd = genDopen(path);

	if (fd < 0)
		return 0;
	genDclose(fd);
	return genGetStat(path, &st) < 0 || !FIO_S_ISREG(st.mode);
}

/* Makes each folder of path up to its last '/', from byte base on (the
 * folders before base exist). What mkdir answers says nothing (some devices
 * answer 0 for a name already there), so a caller that needs a folder checks
 * with unzipIsFolder; for a file, its open reports a missing folder. */
static void unzipMakeFolders(char *path, size_t base)
{
	char *p;

	for (p = path + base; (p = strchr(p, '/')) != NULL; p++) {
		*p = '\0';
		genMkdir(path, fileMode);
		*p = '/';
	}
}

/* One file entry into dest: opened by unzipWrite, or here for an empty file
 * once its entry has passed, and removed if it fails after being opened. A
 * file already at dest (an earlier entry's too, where names match without
 * case) is touched only after a first pass. It is looked for with genOpen, as
 * it is written: on MMCE a 255-byte name opens only in genOpen's second try. */
static int unzipFile(const InstallArchiveIo *io, Unzip *z, u32 size, const char *entry, char *dest)
{
	int r, opened, fd = genOpen(dest, FIO_O_RDONLY);

	z->output = -1;
	if (fd >= 0) {
		genClose(fd);
		z->dest = NULL;
		r = installZipExtract(io, size, entry, 0xFFFFFFFEu, NULL);
		if (r < 0)
			return r;
	}
	z->dest = dest;
	r = installZipExtract(io, size, entry, 0xFFFFFFFEu, NULL);
	if (r == 0 && z->output < 0) {
		z->output = genOpen(dest, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC);
		if (z->output < 0)
			return z->output;
	}
	opened = z->output >= 0;
	if (opened && genClose(z->output) < 0 && r == 0)
		r = -EIO;
	z->output = -1;
	if (r < 0 && opened)
		genRemove(dest);
	return r;
}

void dashZipExtractHere(const char *dir, const char *name)
{
	Unzip z = {-1, -1, 0, 0, 0, 0, NULL, NULL};
	InstallArchiveIo io = {&z, unzipRead, unzipWrite};
	InstallZipCursor cursor;
	char fixed[MAX_PATH], path[MAX_PATH], dest[MAX_PATH], entry[256], first[256] = "", body[MAX_PATH + 160];
	const char *dot = strrchr(name, '.'), *refuse = NULL;
	size_t base;
	s64 size;
	int kind, done = 0, failed = 0, skipped = 0, r;

	/* the folder is the name without its extension: never empty, nor only
	 * dots and spaces, which a device may take as this folder or the one above */
	if (dot == NULL || strspn(name, ". ") >= (size_t)(dot - name)) {
		dashModalMessage(DI_WARNING, "Not extracted", "A folder cannot have this name. Rename the .zip first.", name);
		return;
	}
	/* the device's own name for the folder: hdd0:/PART/x/ is pfsN:/x/ */
	if (genFixPath(dir, fixed) < 0) {
		dashModalMessage(DI_WARNING, "Not extracted", "This folder's device could not be reached.", name);
		return;
	}
	if (snprintf(path, sizeof(path), "%s%s", fixed, name) >= (int)sizeof(path) ||
	    snprintf(dest, sizeof(dest), "%s%.*s/", fixed, (int)(dot - name), name) >= (int)sizeof(dest) - 256) {
		dashModalMessage(DI_WARNING, "Not extracted", "The path is too long.", name);
		return;
	}
	base = strlen(dest); /* with any entry name (at most 255 bytes), dest still fits */
	snprintf(body, sizeof(body), "Into the folder %.*s/ here. Files already in it with the same names are replaced.",
	         (int)(dot - name), name);
	if (!dashModalConfirm("Extract this .zip?", body, "Extract", 0))
		return;

	dashFileLoadingBegin("Extracting .zip");
	z.input = genOpen(path, FIO_O_RDONLY);
	size = z.input >= 0 ? genLseek(z.input, 0, SEEK_END) : -1;
	if (size >= 22 && size < 0xFFFFFFFFll) {
		z.tail_size = size < UNZIP_TAIL ? (u32)size : UNZIP_TAIL;
		z.tail_start = (u32)size - z.tail_size;
		z.tail = malloc(z.tail_size);
	}
	z.total = -EINVAL;
	if (z.tail != NULL) {
		u32 keep = z.tail_size;

		z.tail_size = 0; /* read from the file this once */
		z.total = unzipRead(&z, z.tail_start, z.tail, keep);
		z.tail_size = keep;
		if (z.total == 0)
			z.total = installZipFirst(&io, (u32)size, &cursor);
	}
	/* a name list that starts before the end kept in memory is kept whole, or
	 * every entry's lookup would read it from the device again */
	if (z.total > 0 && cursor.pos < z.tail_start && (u32)size - cursor.pos <= UNZIP_LIST_MAX) {
		unsigned char *list = malloc((u32)size - cursor.pos);

		if (list != NULL && unzipRead(&z, cursor.pos, list, (u32)size - cursor.pos) == 0) {
			free(z.tail);
			z.tail = list;
			z.tail_start = cursor.pos;
			z.tail_size = (u32)size - cursor.pos;
		} else {
			free(list);
		}
	}
	/* the folder is made without its last '/', as every folder below it is */
	if (z.total <= 0) {
		refuse = "Not a .zip this can read. ZIP64, split and empty archives, and archives of over 1024 files "
		         "and folders, are not supported.";
	} else {
		unzipMakeFolders(dest, strlen(fixed));
		if (!unzipIsFolder(dest))
			refuse = "The folder to extract into could not be made.";
	}
	if (refuse != NULL) {
		if (z.input >= 0)
			genClose(z.input);
		free(z.tail);
		dashLoadingEnd();
		dashModalMessage(DI_WARNING, "Not extracted", refuse, name);
		return;
	}

	for (z.at = 0; (kind = installZipNext(&io, &cursor, entry, NULL)) > 0; z.at++) {
		if (kind == 3 || !installZipNameSafe(entry)) { /* 3: a name over 255 bytes */
			skipped++;
			continue;
		}
		dashLoadingStatus(entry, z.at, z.total);
		strcpy(dest + base, entry);
		unzipMakeFolders(dest, base);
		if (kind == 2) { /* a folder: it has to be there now */
			if (unzipIsFolder(dest))
				continue;
		} else if (unzipFile(&io, &z, (u32)size, entry, dest) == 0) {
			done++;
			continue;
		}
		if (!failed++)
			dashStrCopy(first, entry, sizeof(first));
	}
	genClose(z.input);
	free(z.tail);
	dashLoadingEnd();

	r = snprintf(body, sizeof(body), "%d file%s extracted.", done, done == 1 ? "" : "s");
	if (skipped)
		r += snprintf(body + r, sizeof(body) - r, " %d skipped: unsafe or too long a name.", skipped);
	if (failed)
		r += snprintf(body + r, sizeof(body) - r, " %d failed. First: %s", failed, first);
	if (kind < 0)
		snprintf(body + r, sizeof(body) - r, " The archive's file list is damaged; stopped early.");
	/* the folder as the File Browser shows it */
	snprintf(path, sizeof(path), "%s%.*s/", dir, (int)(dot - name), name);
	dashModalMessage(failed || skipped || kind < 0 ? DI_WARNING : DI_ARCHIVE_EXTRACT,
	                 failed || skipped || kind < 0 ? "Not everything extracted" : "Extracted", body, path);
}
