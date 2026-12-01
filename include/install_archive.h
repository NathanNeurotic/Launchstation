#ifndef INSTALL_ARCHIVE_H
#define INSTALL_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

/* Read the complete requested range or return a negative errno. Writers
 * receive only decompressed bytes; an error leaves the output unpublished. */
typedef struct {
    void *context;
    int (*read)(void *, uint32_t offset, void *, unsigned size);
    int (*write)(void *, const void *, unsigned size);
} InstallArchiveIo;

/* An empty entry is checked like any other and writes nothing. */
int installZipExtract(const InstallArchiveIo *io, uint32_t archive_size,
                        const char *entry_name, uint32_t maximum, uint32_t *written);

/* Walks the names in an archive, in stored order. installZipFirst returns the
 * entry count or a negative errno; installZipNext returns 1 for a file, 2 for
 * a folder (name ends in '/'), 3 for a name over 255 bytes (passed over, name
 * left empty), 0 after the last one, or a negative errno. */
typedef struct { uint32_t pos, end; unsigned left; } InstallZipCursor;
int installZipFirst(const InstallArchiveIo *io, uint32_t archive_size, InstallZipCursor *cursor);
int installZipNext(const InstallArchiveIo *io, InstallZipCursor *cursor, char name[256], uint32_t *size);
/* 1 when every part of an entry name stays inside the folder it is extracted
 * to: relative, no "." or ".." part, no backslash, colon or control byte. */
int installZipNameSafe(const char *name);

#endif
