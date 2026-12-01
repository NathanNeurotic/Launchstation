//--------------------------------------------------------------
//File name:   dash_unzip.c
//"Extract .zip here..." in the File Browser: every file of a .zip goes into
//a folder named after it, next to it. Reuses the installer's reader
//(install_archive.c): stored and deflate entries, CRC checked, no ZIP64, no
//encryption, at most 1024 entries. Names that would leave the folder are
//skipped. A file is opened only when its first bytes are ready, so an entry
//the reader refuses leaves a same-named file alone; one that fails its
//check after that is removed.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "filer_shared.h"
#include "install_archive.h"
#include <errno.h>

#define UNZIP_TAIL (128u * 1024u)
#define UNZIP_LIST_MAX (1024u * 1024u) /* every file's lookup reads the whole name list */
#define UNZIP_SHOW_BYTES (1024u * 1024u) /* files this big show their own progress */

typedef struct {
	int input, output;
	u32 tail_start, tail_size; /* the end of the archive (its name list), kept in memory */
	unsigned char *tail;
	const char *path, *name; /* the file being written: opened at its first write */
	u32 left, size;          /* its bytes still to come; size 0 when too small to show */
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

	if (z->output < 0 && (z->output = genOpen(z->path, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC)) < 0)
		return z->output;
	while (done < size) {
		int n = genWrite(z->output, (void *)((const unsigned char *)data + done), size - done);

		if (n <= 0 || (unsigned)n > size - done)
			return n < 0 ? n : -EIO;
		done += n;
	}
	if (z->size) {
		z->left -= size < z->left ? size : z->left;
		DashFileProgress("Extracting .zip", z->name, z->left, z->size);
	}
	return 0;
}

/* Makes each folder of path up to its last '/', below the first base bytes
 * (which exist). A folder that is already there is fine: the open that
 * follows reports a real failure. */
static void unzipMakeFolders(char *path, size_t base)
{
	char *p;

	for (p = path + base; (p = strchr(p, '/')) != NULL; p++) {
		*p = '\0';
		genMkdir(path, fileMode);
		*p = '/';
	}
}

void dashZipExtractHere(const char *dir, const char *name)
{
	Unzip z = {-1, -1, 0, 0, NULL, NULL, NULL, 0, 0};
	InstallArchiveIo io = {&z, unzipRead, unzipWrite};
	InstallZipCursor cursor;
	char path[MAX_PATH], dest[MAX_PATH], entry[256], first[256] = "", body[MAX_PATH + 160];
	const char *dot = strrchr(name, '.');
	size_t base;
	s64 size;
	u32 entry_size;
	int total, kind, at = 0, done = 0, failed = 0, skipped = 0, r;

	if (dot == NULL || dot == name ||
	    snprintf(path, sizeof(path), "%s%s", dir, name) >= (int)sizeof(path) ||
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
		/* a name list that starts before the tail is held whole, so the lookup
		 * for each file reads memory rather than the device; without the
		 * memory it is read from the device as before */
		if (total > 0 && cursor.pos < z.tail_start && (u32)size - cursor.pos <= UNZIP_LIST_MAX) {
			unsigned char *list = malloc((u32)size - cursor.pos);

			z.tail_size = 0;
			if (list != NULL && unzipRead(&z, cursor.pos, list, (u32)size - cursor.pos) == 0) {
				free(z.tail);
				z.tail = list;
				z.tail_start = cursor.pos;
				keep = (u32)size - cursor.pos;
			} else
				free(list);
			z.tail_size = keep;
		}
	}
	if (total <= 0) {
		if (z.input >= 0)
			genClose(z.input);
		free(z.tail);
		dashLoadingEnd();
		dashModalMessage(DI_WARNING, "Not extracted",
		                 "Not a .zip this can read. ZIP64, split and empty archives, and archives with more "
		                 "than 1024 files and folders, are not supported.", name);
		return;
	}

	genMkdir(dest, fileMode);
	while ((kind = installZipNext(&io, &cursor, entry, &entry_size)) > 0) {
		dashLoadingStatus(entry, at++, total);
		if (!installZipNameSafe(entry) || base + strlen(entry) >= sizeof(dest)) {
			skipped++;
			continue;
		}
		strcpy(dest + base, entry);
		unzipMakeFolders(dest, base);
		if (kind == 2)
			continue;
		z.path = dest;
		z.name = entry;
		z.left = entry_size;
		z.size = entry_size >= UNZIP_SHOW_BYTES ? entry_size : 0;
		if (entry_size > 0) {
			r = installZipExtract(&io, (u32)size, entry, 0xFFFFFFFEu, NULL);
		} else {
			z.output = genOpen(dest, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC);
			r = z.output < 0 ? z.output : 0;
		}
		if (z.output >= 0) { /* only a file this opened is closed, and removed on failure */
			if (genClose(z.output) < 0 && r == 0)
				r = -EIO;
			if (r != 0)
				genRemove(dest);
		}
		z.output = -1;
		if (r == 0)
			done++;
		else if (!failed++)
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
