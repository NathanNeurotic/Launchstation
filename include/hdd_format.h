#ifndef HDD_FORMAT_H
#define HDD_FORMAT_H

#include <stdint.h>
#include "hdd_filesystem.h"

/* APA_JAIL is PSBBN DP's A2 layout, which its PC tools need. APA_JAIL_D is
 * Berion's type D from the PS2 HDD Formatter of PS2 HDD Helper. */
enum { HDD_FORMAT_APA, HDD_FORMAT_EXFAT, HDD_FORMAT_APA_JAIL, HDD_FORMAT_APA_JAIL_D };
#define HDD_FORMAT_RECOVERY_MB 32u
/* Type D: 128 MiB __.recovery and 128 MiB +OPL after the system partitions. */
#define HDD_FORMAT_D_EXTRA_MB 256u
#define HDD_FORMAT_CLUSTER_BYTES 32768u

typedef struct {
    uint32_t kind, sectors, reserve_mb, serial;
    uint32_t apa_sectors, recovery_start, exfat_start, exfat_sectors;
} HddFormatPlan;

/* Every operation returns zero or a negative errno. Sector size is 512 bytes.
 * Callbacks must check errors and must not silently truncate transfers. */
typedef struct {
    void *context;
    int (*read)(void *, uint32_t, unsigned, void *);
    int (*write)(void *, uint32_t, unsigned, const void *);
    int (*zero)(void *, uint32_t, uint32_t);
    int (*flush)(void *);
    /* Runs the existing APA formatter. For type D it also creates __.recovery
     * (128 MiB, CFS) and +OPL (128 MiB, PFS) directly after __common. */
    int (*apa)(void *, const HddFormatPlan *);
    void (*progress)(void *, const char *, uint32_t, uint32_t);
} HddFormatIo;

uint32_t hddFormatMaxReserve(uint32_t sectors);
int hddFormatPlan(HddFormatPlan *plan, unsigned kind, uint32_t sectors,
                  uint32_t reserve_mb, uint32_t serial);
int hddFormatExecute(const HddFormatPlan *plan, const HddFormatIo *io);
/* Internal recovery writer, also exercised with a host filesystem checker. */
int hddFormatRecovery(const HddFormatPlan *plan, const HddFormatIo *io);
uint32_t hddFormatUpper(uint32_t value);

/* Existing driver, read-only raw I/O: determine the APA allocation boundary
 * and predict the driver's first eligible free slot / aligned append. */
int hddApaLimit(HddFsReadSector read, void *context, uint32_t sectors, uint32_t *limit);
int hddApaCanAllocate(HddFsReadSector read, void *context, uint32_t sectors, uint32_t size);
/* Read-only check of an APA-Jail drive's exFAT label: 0 when it is OPL, 1
 * with the corrected root directory sector for *lba when it is not. */
int hddFormatLabelFix(HddFsReadSector read, void *context, uint32_t sectors,
                      unsigned char sector[512], uint32_t *lba, uint32_t *apa);
/* Read-only check of an A2 drive's MBR disk ID: 0 when it is set, 1 with the
 * corrected sector 0 in sector when it is zero, negative when the APA header
 * does not verify or the drive is not A2. */
int hddFormatDiskIdFix(HddFsReadSector read, void *context, uint32_t serial, unsigned char sector[512]);
/* Returns 0 when the exFAT label is OPL and 1 when it is not; with apply the
 * label is then rewritten. The UI reloads the IOP when started is set. */
int hddFormatRelabel(int apply, int *started, uint32_t *apa);
/* Same for the disk ID: 0 when set, 1 when it was (or with apply, now is)
 * zero and is fixed by rewriting sector 0 only. */
int hddFormatDiskId(int apply, int *started);
/* Partition dates (src/hdd_part_dates.c). The HDD-OSD Browser 2.0 and PSBBN
 * DP list PP.* partitions by their APA creation time, newest first. */
typedef struct {
    char name[33];
    uint32_t lba;
    int64_t seconds; /* creation time in seconds since 1970, -1 unreadable */
} HddPartDate;
int64_t hddPartTimeSeconds(const unsigned char t[8]);
void hddPartTimeSet(unsigned char t[8], int64_t seconds);
void hddPartTimeFormat(int64_t seconds, char *out, int size);
/* Main PP.* partitions in the APA chain, newest first: count or -errno. */
int hddPartDatesList(HddFsReadSector read, void *context, uint32_t sectors, HddPartDate *out, int max);
/* New times for `order` (newest first) into want[]: how many top rows change. */
int hddPartDatesPlan(const HddPartDate *order, int n, int64_t now, int64_t *want);
/* New first header sector for p: 1 built, 0 time already set, <0 refused. */
int hddPartDateSector(const unsigned char header[1024], const HddPartDate *p, int64_t seconds, unsigned char sector[512]);
/* Reordering: gather the held rows into one block at the cursor (tmp holds
 * n rows; returns the block's first index), then move that block a row. */
int hddPartDatesGather(HddPartDate *p, const unsigned char *held, int n, int cursor, HddPartDate *tmp);
int hddPartDatesMove(HddPartDate *p, int n, int first, int count, int dir);
/* EE adapter: reads the PP.* list and the APA driver clock. */
int hddPartDatesRead(HddPartDate *out, int max, int64_t *now);
/* EE adapter: writes the first `count` rows of order with want[]. The UI
 * reloads the IOP when started is set. Returns rows written or -errno. */
int hddFormatPartDates(const HddPartDate *order, const int64_t *want, int count, int *started);
/* EE adapter. Call only with the HDD stack loaded. */
int hddCheckAllocation(uint32_t sectors);
int hddGetApaCapacity(uint32_t *sectors);
int hddFormatLoad(void);
int hddFormatDisk(const HddFormatPlan *plan, int *started);
/* Commit a downloaded MBR only after its files/configs have been installed.
 * Preserve the creation-time A2 recovery volume. An optional populate callback
 * runs inside the raw session before activation. NULL mbr skips boot
 * activation. The UI reloads the IOP when started is set. */
int hddInstallFinish(const HddFormatPlan *plan, const char *mbr, const char *mbr_sha1, int *started,
                     int (*populate)(void *, const HddFormatIo *), void *context);
/* A raw session on an existing drive (plain APA, A2 or Type D), for work
 * that writes inside existing APA partitions. The UI reloads the IOP when
 * started is set. */
int hddExistingRaw(int (*work)(void *, const HddFormatIo *), void *context, int *started);
/* Inspect an existing formatted drive from sector 0 (plain APA, A2, or
 * Type D; rejects Type E and damaged/unknown layouts). */
int hddExistingMbrInfo(unsigned *layout, uint32_t *sectors,
                       uint32_t *apa_sectors, uint32_t *write_limit,
                       uint32_t *mbr_start, uint32_t *mbr_sectors);
/* Read-only copy of an existing MBR payload to path if path is absent.
 * Returns 1 when written, 0 when skipped, or a negative errno. */
int hddBackupExistingMbr(uint32_t start, uint32_t sectors, const char *path);
/* Install/update verified OSDMBR.XLF at LBA 8192 on an existing plain APA,
 * A2, or Type D drive, preserving MBR partitions and APA/exFAT limits. */
int hddInstallExistingMbr(const char *mbr, const char *mbr_sha1, int *started);

#endif
