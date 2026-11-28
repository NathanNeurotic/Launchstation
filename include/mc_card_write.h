//--------------------------------------------------------------
//File name:   mc_card_write.h
//Copies and deletes saves inside a PS2 memory card image (.mcd/.bin/.mc2
//without ECC). Pure C over read/write callbacks, host-testable like
//mc_card_view.c, which it uses for every read.
//
//Crash safety comes from the order of writes. Adding a save: plan and check
//free space; write the file data and the save's directory into free
//clusters; write the FAT; then publish with one 512-byte page (the save's
//root entry, or the root's entry count). Until that last page the card reads
//exactly as before, so an interrupted write leaves lost clusters at worst,
//never a half-written save. Deleting: clear the root entry's exists bit
//first (one page), then free the chains. Every change is read back.
//
//Never use this on the image the MMCE device is serving to the console.
//
//Written from Ross Ridge's format description and the ps2sdk mcman
//structure definitions; no GPL code was used.
//--------------------------------------------------------------
#ifndef MC_CARD_WRITE_H
#define MC_CARD_WRITE_H

#include <stdint.h>
#include "mc_card_view.h"

enum {
	MCW_OK = 0,
	/* MCV_ERR_* (-1..-5) pass through unchanged */
	MCW_ERR_EXISTS = -10,      /* a save with that name is already on the card */
	MCW_ERR_NOT_FOUND = -11,   /* no save with that name */
	MCW_ERR_FULL = -12,        /* not enough free clusters; nothing was written */
	MCW_ERR_UNSUPPORTED = -13, /* ECC image, or a save holding sub-folders */
	MCW_ERR_VERIFY = -14,      /* written, but the read-back differs */
	MCW_ERR_NOMEM = -15,
	MCW_ERR_INVALID = -16,     /* bad name, duplicate file names, sizes */
	MCW_ERR_DAMAGED = -17      /* a .max whose checksum does not match: cut short or changed */
};

typedef int (*McWriteFn)(void *ctx, uint64_t offset, const void *buf, uint32_t len); /* 0 = ok */

typedef struct McSaveFile {
	uint8_t entry[512]; /* the file's directory entry: mode, times, attributes, name */
	uint8_t *data;
	uint32_t size;
} McSaveFile;

typedef struct McSaveData {
	uint8_t entry[512];  /* the save folder's root entry */
	uint8_t dot[512];    /* its "." and ".." entries */
	uint8_t dotdot[512];
	uint32_t nfiles;
	McSaveFile *files;
} McSaveData;

/* MCW_ERR_EXISTS when the root holds an entry with that name (up to 32 bytes),
 * MCW_ERR_NOT_FOUND when not, or a read error. No limit on the save count. */
int mcCardFindSave(McView *v, const char *name);

/* Reads a whole save (a root folder of files) into memory. Free with mcCardFreeSave. */
/* 1 when a 32-byte name field holds a usable card name: 1..31 printable
 * ASCII bytes, not "." or "..", without / \ * or ?. */
int mcCardNameOk(const uint8_t *name);
int mcCardReadSave(McView *v, const char *name, McSaveData *out);
void mcCardFreeSave(McSaveData *s);

/* Clusters a save needs on a card, not counting a new root directory cluster. */
uint32_t mcCardSaveClusters(const McSaveData *s);

/* Adds the save to the card under its own name, then reads it back.
 * v must be open on a no-ECC image; it is reopened afterwards. */
int mcCardWriteSave(McView *v, McWriteFn write, void *wctx, const McSaveData *s);

/* Removes a save and frees its clusters, then checks it is gone. Refuses if
 * any of its clusters is also used elsewhere (a damaged card). */
int mcCardDeleteSave(McView *v, McWriteFn write, void *wctx, const char *name);

/* Sets (lock = 1) or clears (lock = 0) the copy-protection flag of a save: bit
 * 0x0008 of its folder entry's mode, in the root directory and in the save's own
 * "." entry. Two single-page writes, nothing else touched; reads it back. The
 * save's files are not changed. MCW_ERR_NOT_FOUND when there is no such save. */
int mcCardSetProtection(McView *v, McWriteFn write, void *wctx, const char *name, int lock);

/* Overwrites the bytes of one file inside a save with data, which must be
 * exactly as long as the file is (len = its length in the directory entry): the
 * file's own clusters are rewritten, only those that differ, and the directory
 * and FAT are not touched. Reads the file back and compares. MCW_ERR_NOT_FOUND
 * when the save or the file is not there, MCW_ERR_INVALID when len differs. */
int mcCardPatchFile(McView *v, McWriteFn write, void *wctx, const char *save, const char *file,
                    const uint8_t *data, uint32_t len);

/* 1 when both hold the same save name and the same files with the same data. */
int mcCardSameSave(const McSaveData *a, const McSaveData *b);

/* .psu (EMS / uLaunchELF save export): bytes a save takes as a .psu, and the
 * conversions both ways. mcCardSaveToPsu mallocs *out. mcCardSaveFromPsu
 * checks the whole file (entry kinds, names, unique names, sizes against the
 * file length, nothing trailing) and returns MCW_ERR_INVALID for anything
 * else, or MCW_ERR_UNSUPPORTED for a save holding sub-folders. */
uint32_t mcCardPsuSize(const McSaveData *s);
/* Hands the output on in order, piece by piece; emit returns 0 = ok. The
 * same bytes as the buffer versions, without a copy of the whole save. */
typedef int (*McEmitFn)(void *ctx, const uint8_t *buf, uint32_t len);
typedef struct McEmitBuffer {
	uint8_t *data;
	uint32_t size, used;
} McEmitBuffer;
int mcEmitToBuffer(void *ctx, const uint8_t *buf, uint32_t len); /* ctx: McEmitBuffer */
int mcCardEmitPsu(const McSaveData *s, McEmitFn emit, void *ctx);
int mcCardSaveToPsu(const McSaveData *s, uint8_t **out, uint32_t *len);
int mcCardSaveFromPsu(const uint8_t *buf, uint32_t len, McSaveData *out);

/* The superblock page and first root cluster of a card, for mcCardFormat.
 * Read them, close that card, then open the new file: one file at a time. */
int mcCardReadIdentity(McView *v, uint8_t sb[512], uint8_t root[1024]);

/* Writes a complete, empty card image of size_mb (1, 2, 4, 8, 16, 32 or 64;
 * the sizes sd2psXtd-style MMCE devices offer) from
 * offset 0 upwards in 32 KiB pieces, so write may append to a new file.
 * Identity bytes (version, card type, flags) and the root's "." and ".."
 * come from the source card; the geometry is computed for the new size the
 * way the PS2 lays out an 8 MB card. */
int mcCardFormat(const uint8_t like_sb[512], const uint8_t like_root[1024], uint32_t size_mb, McWriteFn write,
                 void *wctx);

/* Identity for a card made from nothing, to pass to mcCardFormat: a PS2
 * card (type 2, flags 0x52, 512-byte pages, 16 pages per block, format
 * 1.2.0.0) whose root holds "." and a hidden "..". stamp is the creation
 * and modification time in card order (unused, sec, min, hour, day, month,
 * year low, year high; console RTC time), or NULL for zero. */
void mcCardBlankIdentity(uint8_t sb[512], uint8_t root[1024], const uint8_t stamp[8]);

/* 1 when id names a Game ID card the way sd2psXtd-style MMCE devices file
 * them (MemoryCards/PS2/<id>/<id>-1.mcd): four capitals, '-', five digits. */
int mcGameIdValid(const char *id);

/* The game a PS2 save folder belongs to, from its name: "BASLUS-21050SAVE"
 * gives "SLUS-21050". 0 for system folders (BADATA-SYSTEM) and for names
 * that do not start with a region letter and a serial. */
int mcSaveGameId(const char *save_name, char id[11]);

#endif
