/* Launchstation addition to bdmfs_fatfs (ORIGIN.md). Academic Free License 2.0. */
#include <errno.h>

#include "ff.h"
#include "bdmfs_reserve.h"

#if FF_MAX_SS != FF_MIN_SS
#error fs_reserve_contiguous computes the cluster size from the fixed sector size
#endif

/* BDMFS_IOCTL2_RESERVE. Called under the filesystem lock. f_expand looks for the first free run of
 * clusters that holds the whole file, starting at the volume's allocation hint and wrapping, and
 * allocates it. The ordinary allocator takes the next free cluster instead, whatever follows it,
 * so a file written on a volume with holes left by deleted files is spread over those holes.
 * The directory entry keeps size 0 until the file is closed, as with ordinary writes. */
int fs_reserve_contiguous(FIL *file, unsigned long long bytes)
{
    FRESULT result;
    FATFS *fs = file->obj.fs;

    if (bytes == 0)
        return 0;
    if (!fs || fs->csize == 0 || !(file->flag & FA_WRITE))
        return -EINVAL;
    if (file->obj.objsize != 0)
        return -EEXIST;
    /* f_expand keeps the cluster count in 32 bits and would allocate a wrapped, smaller count for a
     * size beyond that. No volume holds more clusters than it has, and FAT files stop below 4 GB. */
    if ((FSIZE_t)bytes != bytes || (fs->fs_type != FS_EXFAT && bytes > 0xFFFFFFFFULL) ||
        (bytes - 1) / ((unsigned long long)fs->csize * FF_MAX_SS) + 1 > fs->n_fatent - 2)
        return -EFBIG;
    result = f_expand(file, (FSIZE_t)bytes, 1);
    if (result == FR_OK)
        return BDMFS_RESERVE_OK;
    /* With the checks above, FR_DENIED means only that no free run is long enough. */
    return result == FR_DENIED ? -ENOSPC : -EIO;
}
