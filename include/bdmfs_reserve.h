/* Contiguous allocation and layout requests of Launchstation's copy of the FAT/exFAT driver
 * (iop/bdmfs_fatfs/ORIGIN.md). Shared by the EE and the driver. */
#ifndef BDMFS_RESERVE_H
#define BDMFS_RESERVE_H

/* ioctl2 on a file just created for writing and still empty. data: the final size in bytes, one
 * unsigned 64-bit value. The driver gives the file one unbroken run of clusters of that size, so
 * the writes that follow fill it in place.
 * Returns BDMFS_RESERVE_OK when the run was allocated. Otherwise the file is still empty and nothing
 * was allocated, and the answer says why:
 *   0        size 0, or the driver is the stock one, which answers 0 to requests it does not know;
 *   -ENOSPC  the volume has no free run that long (the file still fits if it is written in pieces);
 *   -EFBIG   the file cannot be stored at all: bigger than the volume, or 4 GB or more on FAT;
 *   -EEXIST  the file is not empty;  -EINVAL  the handle is not a file open for writing.
 * -EIO reports a disk error during the allocation: the allocation table may be half written. */
#define BDMFS_IOCTL2_RESERVE 0x4C535201
#define BDMFS_RESERVE_OK     0x4C535201

/* ioctl2 on any open file. rdata: one BdmfsLayout, filled when the answer is BDMFS_LAYOUT_OK. The
 * stock driver answers 0 and fills nothing. 'fragments' counts the runs of clusters the file takes,
 * the way Neutrino and the OPL core count them (0 for an empty file), or is a negative errno when the
 * cluster chain could not be followed: a disk or transport error, or a damaged allocation table. A
 * negative count is never a fragmented file. */
#define BDMFS_IOCTL2_LAYOUT 0x4C535202
#define BDMFS_LAYOUT_OK     0x4C535202
typedef struct
{
    unsigned int fs_type;       /* FatFs FS_*: 1 FAT12, 2 FAT16, 3 FAT32, 4 exFAT */
    unsigned int cluster_bytes;
    int fragments;
    unsigned int reserved;
    unsigned long long size;
} BdmfsLayout;

#endif
