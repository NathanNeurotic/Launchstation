#ifndef CDVD_RIP_H
#define CDVD_RIP_H

#include <stddef.h>
#include <stdint.h>

/* Game names for the ISO file name: PSBBN Definitive Project's title list,
 * one "ID|Title|Publisher|..." line per game. Fetched only when asked. */
#define CDVD_RIP_TITLES_URL \
	"https://raw.githubusercontent.com/CosmicScale/PSBBN-Definitive-Project/main/scripts/assets/database/TitlesDB_PS2.csv"
#define CDVD_RIP_TITLES_PS1_URL \
	"https://raw.githubusercontent.com/CosmicScale/PSBBN-Definitive-Project/main/scripts/assets/database/TitlesDB_PS1.csv"
#define CDVD_RIP_TITLES_MAX (2 * 1024 * 1024)

/* PS1 discs: raw 2352-byte sectors. A POPStarter VCD is a 1 MiB header
 * (the disc's 1024-byte TOC, then the sector count twice at 0x408 and 0x40C)
 * followed by the sectors. */
#define CDVD_RIP_RAW 2352
#define CDVD_RIP_VCD_HEADER 0x100000

typedef struct {
	int number;   /* 1-99 */
	int audio;
	uint32_t lba; /* INDEX 01 */
} CdvdRipTrack;

/* Sectors in the ISO 9660 volume whose primary volume descriptor (LSN 16)
 * is in pvd; 0 when it is not one. */
uint32_t cdvdRipVolumeSectors(const unsigned char pvd[2048]);

/* "SLUS_203.27" from a SYSTEM.CNF boot path such as "cdrom0:\SLUS_203.27;1".
 * Returns 1 with the ID in out (12 bytes or more). */
int cdvdRipTitleId(const char *boot, char *out, size_t size);

/* Finds id in the title list. Returns 1 with the title in out. */
int cdvdRipTitleLookup(const char *list, size_t len, const char *id, char *out, size_t size);

/* "ID.Title.ext" (or "ID.ext" with no title), with characters that FAT and
 * exFAT refuse taken out. ext is "iso", "bin" or "VCD". */
void cdvdRipFileName(const char *id, const char *title, const char *ext, char *out, size_t size);

/* Tracks from the 1024-byte CD TOC that sceCdGetToc returns (10-byte Q
 * entries: A0 first track, A1 last track, A2 lead-out, one per track with
 * BCD absolute times). Returns the track count with the lead-out LBA (the
 * disc's sector count), or 0 when the TOC does not hold together. */
int cdvdRipTocParse(const unsigned char toc[1024], CdvdRipTrack tracks[99], uint32_t *leadout);

/* The .cue for one .bin holding every track. Returns its length, or -1. */
int cdvdRipCueSheet(const char *bin, const CdvdRipTrack *tracks, int n, char *out, size_t size);

/* The first 0x410 bytes of a VCD header; the rest of the 1 MiB is zero. */
void cdvdRipVcdHeader(const unsigned char toc[1024], uint32_t sectors, unsigned char out[0x410]);

/* A 2340-byte data sector (as read with SCECdSecS2340) as the full 2352
 * bytes: the 12-byte sync pattern is the same on every sector. */
void cdvdRipRawSector(const unsigned char in[2340], unsigned char out[2352]);

/* "1,204 of 4,370 MB  5.2 MB/s  10:09 left" */
void cdvdRipProgressText(uint64_t done, uint64_t total, uint32_t elapsed_ms, char *out, size_t size);

#endif
