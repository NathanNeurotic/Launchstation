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
