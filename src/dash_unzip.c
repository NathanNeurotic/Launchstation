//--------------------------------------------------------------
//File name:   dash_unzip.c
//"Extract .zip here..." in the File Browser: every file of a .zip goes into
//a folder named after it, next to it. Reuses the installer's reader
//(install_archive.c): stored and deflate entries, CRC checked, no ZIP64, no
//encryption, at most 1024 entries. Names that would leave the folder are
//skipped. A file is opened only when its first bytes arrive, after the
//reader's checks of its entry; one that fails after that is removed. In a
//folder that was already there, a same-named file is replaced only after a
//first pass over the entry, writing nothing, has passed every check, CRC too.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "filer_shared.h"
#include "install_archive.h"
#include <errno.h>

#define UNZIP_TAIL (128u * 1024u)

typedef struct {
	int input, output;
	u32 tail_start, tail_size; /* the end of the archive (its name list), kept in memory */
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

/* 1 when path is a folder that can be listed. */
static int unzipIsFolder(char *path)
{
	int fd = genDopen(path);

	if (fd < 0)
		return 0;
	genDclose(fd);
	return 1;
}

/* Makes each folder of path up to its last '/', from byte base on (the
 * folders before base exist). Returns the last make's result: below 0 also
 * when that folder is already there, so a caller that needs it checks with
 * unzipIsFolder; for a file, its open reports a missing folder. */
static int unzipMakeFolders(char *path, size_t base)
{
	char *p;
	int ret = 0;

	for (p = path + base; (p = strchr(p, '/')) != NULL; p++) {
		*p = '\0';
		ret = genMkdir(path, fileMode);
		*p = '/';
	}
	return ret;
}

/* One file entry into dest: opened by unzipWrite, or here for an empty file
 * once its entry has passed, and removed if it fails after being opened.
 * With check, a file already at dest is touched only after a first pass. */
static int unzipFile(const InstallArchiveIo *io, Unzip *z, u32 size, const char *entry, char *dest, int check)
{
	int r, opened;

	z->output = -1;
	if (check) {
		int fd = genOpen(dest, FIO_O_RDONLY);

		if (fd >= 0) {
			genClose(fd);
			z->dest = NULL;
			r = installZipExtract(io, size, entry, 0xFFFFFFFEu, NULL);
			if (r < 0)
				return r;
		}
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
	Unzip z = {-1, -1, 0, 0, NULL, NULL};
	InstallArchiveIo io = {&z, unzipRead, unzipWrite};
	InstallZipCursor cursor;
	char path[MAX_PATH], dest[MAX_PATH], entry[256], first[256] = "", body[MAX_PATH + 160];
	const char *dot = strrchr(name, '.'), *refuse = NULL;
	size_t base;
	s64 size;
	int total, kind, existed = 0, at = 0, done = 0, failed = 0, skipped = 0, r;

	/* the folder is the name without its extension: never empty, "." or ".."
	 * (strncmp matches ".." only for a stem of "." or "..") */
	if (dot == NULL || dot == name || !strncmp(name, "..", (size_t)(dot - name))) {
		dashModalMessage(DI_WARNING, "Not extracted", "A folder cannot have this name. Rename the .zip first.", name);
		return;
	}
	if (snprintf(path, sizeof(path), "%s%s", dir, name) >= (int)sizeof(path) ||
	    snprintf(dest, sizeof(dest), "%s%.*s/", dir, (int)(dot - name), name) >= (int)sizeof(dest) - 256) {
		dashModalMessage(DI_WARNING, "Not extracted", "The path is too long.", name);
		return;
	}
	base = strlen(dest);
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
	total = -EINVAL;
	if (z.tail != NULL) {
		u32 keep = z.tail_size;

		z.tail_size = 0; /* read from the file this once */
		total = unzipRead(&z, z.tail_start, z.tail, keep);
		z.tail_size = keep;
		if (total == 0)
			total = installZipFirst(&io, (u32)size, &cursor);
	}
	/* the folder is made without its last '/', as every folder below it is;
	 * when it was already there, its files may be replaced */
	if (total <= 0) {
		refuse = "Not a .zip this can read. ZIP64, split and empty archives are not supported.";
	} else {
		existed = unzipMakeFolders(dest, strlen(dir)) < 0;
		if (existed && !unzipIsFolder(dest))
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

	while ((kind = installZipNext(&io, &cursor, entry, NULL)) > 0) {
		dashLoadingStatus(entry, at++, total);
		if (!installZipNameSafe(entry) || base + strlen(entry) >= sizeof(dest)) {
			skipped++;
			continue;
		}
		strcpy(dest + base, entry);
		r = unzipMakeFolders(dest, base);
		if (kind == 2) { /* a folder: it has to be there now */
			if (r >= 0 || unzipIsFolder(dest))
				continue;
		} else if (unzipFile(&io, &z, (u32)size, entry, dest, existed) == 0) {
			done++;
			continue;
		}
		if (!failed++)
			dashStrCopy(first, entry, sizeof(first));
	}
	dest[base] = '\0';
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
	dashModalMessage(failed || skipped || kind < 0 ? DI_WARNING : DI_ARCHIVE_EXTRACT,
	                 failed || skipped || kind < 0 ? "Not everything extracted" : "Extracted", body, dest);
}
