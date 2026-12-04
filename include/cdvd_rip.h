#ifndef CDVD_RIP_H
#define CDVD_RIP_H

#include <stddef.h>
#include <stdint.h>

/* Game names for the ISO file name: PSBBN Definitive Project's title list,
 * one "ID|Title|Publisher|..." line per game. Fetched only when asked. */
#define CDVD_RIP_TITLES_URL \
	"https://raw.githubusercontent.com/CosmicScale/PSBBN-Definitive-Project/main/scripts/assets/database/TitlesDB_PS2.csv"
#define CDVD_RIP_TITLES_MAX (2 * 1024 * 1024)

/* Sectors in the ISO 9660 volume whose primary volume descriptor (LSN 16)
 * is in pvd; 0 when it is not one. */
uint32_t cdvdRipVolumeSectors(const unsigned char pvd[2048]);

/* "SLUS_203.27" from a SYSTEM.CNF boot path such as "cdrom0:\SLUS_203.27;1".
 * Returns 1 with the ID in out (12 bytes or more). */
int cdvdRipTitleId(const char *boot, char *out, size_t size);

/* Finds id in the title list. Returns 1 with the title in out. */
int cdvdRipTitleLookup(const char *list, size_t len, const char *id, char *out, size_t size);

/* "ID.Title.iso" (or "ID.iso" with no title), with characters that FAT and
 * exFAT refuse taken out. */
void cdvdRipFileName(const char *id, const char *title, char *out, size_t size);

/* "1,204 of 4,370 MB  5.2 MB/s  10:09 left" */
void cdvdRipProgressText(uint64_t done, uint64_t total, uint32_t elapsed_ms, char *out, size_t size);

#endif
