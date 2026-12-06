# FAT/exFAT driver provenance

Source: ps2build/sdk-core tag `v2026.11.11` (commit `053450c`), `core/bdmfs_fatfs/src`, the
driver Launchstation embedded before this copy: the PS2SDK filesystem layer over FatFs R0.16
(ChaN, its own licence in `src/fatfs/ff.c`). Copyright notices are kept; licence AFL-2.0
(LICENSE). The first commit of this folder is that source byte for byte.

Built by the `bdmfs_fatfs_fork` target in ps2.yaml and embedded in Launchstation under the SDK
name `bdmfs_fatfs`. It serves every FAT32 and exFAT volume: `mass:`/`usb:`, `mx4sio:`, `ilink:`,
`ata:` and `cf:`. The wLE IGR helper keeps the SDK binary; it copies no files.

Change: one request, `BDMFS_IOCTL2_RESERVE` (`include/bdmfs_reserve.h`), that gives a new, empty
file one unbroken run of clusters of its final size.

- `src/fatfs/include/ffconf.h`: `FF_USE_EXPAND 1`, which builds FatFs's own `f_expand`.
- `src/reserve.c` (new): `fs_reserve_contiguous`, a call to `f_expand(file, size, 1)`.
- `src/fs_driver.c`, `src/include/fs_driver.h`: the `ioctl2` case, under the filesystem lock,
  for a handle open for writing only.

- `src/fatfs/ff.c`: two corrections to FatFs's search for a free run, each marked
  "Launchstation". The search walks the volume in a circle, and upstream counted free clusters
  at the end of the volume and free clusters at its start as one run although they are not
  neighbours (`f_expand` for FAT32, `find_bitmap` for exFAT). The count now restarts where the
  walk wraps to the first cluster.
- `src/reserve.c` also refuses, with answer 0, a size larger than the volume, because FatFs
  keeps the cluster count in 32 bits and a huge exFAT size would wrap it to a small one.

The request answers why it allocated nothing (`include/bdmfs_reserve.h`): `-ENOSPC` when no free
run is long enough (the file manager then writes the file in pieces), `-EFBIG` when the file cannot
be stored at all (it stops before writing), `-EEXIST` for a file that is not empty, `-EINVAL` for a
handle not open for writing, `0` for size 0. A disk error during the request answers `-EIO`; the file
manager then stops the copy and removes the unfinished file instead of writing on. On FAT a disk error
partway through the chain write can leave the clusters written so far marked in use with no file
(FatFs's `f_expand`); a PC check disk frees them.

- `src/fs_driver.c` `get_frag_list`: RiptOPL's guarded walker (RiptOPL
  `modules/bdm/bdmfs_fatfs/src/fs_driver.c`, from NathanNeurotic/Open-PS2-Loader #991) replaces the
  SDK's. The SDK walker ended at the first value it did not take for a link, so a failed FAT read
  (FatFs answers `0xFFFFFFFF`) looked like the end of the file and gave a short count. Now a failed
  read, an invalid link and an early end of chain are errors, and the
  walk is bounded by the file's length. The error says which: `-EIO` only
  when a read of the table failed, `-EBADMSG` when the table does not describe the file (free, bad or
  out-of-range cluster, a cluster repeated within the file, early end, file bigger than the volume).
  The map ends with the file's last cluster without reading its entry, as FatFs reads a file, so a
  chain a PC tool left longer than the file is accepted (RiptOPL #681, including its repeat check). `USBMASS_IOCTL_CHECK_CHAIN` passes
  the error on. `USBMASS_IOCTL_GETDRIVERNAME` no longer copies from a device that has gone away.
- `src/fs_driver.c` `BDMFS_IOCTL2_LAYOUT` (new): the file's size, the volume's type and cluster size
  and the walker's count, for the File Browser's **File layout** and the paste's check of game images.
  Test: `tests/test_bdmfs_frag_walk.py` (fault injection on the walker itself, host only).

Why: FatFs's ordinary allocator takes the next free cluster after the last one it handed out,
one cluster at a time, and never looks for a run long enough for the file. On a volume with
holes left by deleted files, a large file is spread over those holes. Neutrino reads game
images through a table of at most 64 runs and refuses a file in more pieces. The file manager
(`src/filer_copy.c`) and the PC game receiver now ask for the run before the first write. When
the volume has no free run that long the request answers 0, the file is still empty, and it is
written as before.

The directory entry keeps size 0 until the file is closed, as with ordinary writes, so a copy cut
short by power loss is not left looking complete.

`tests/test_contiguous_copy.py` runs these FatFs sources on the host on FAT32 and exFAT volumes
with holes: 82 and 81 runs without the request, 1 with it. It also checks that free space at the two ends of a volume is not
taken for one run, and that an oversized request is refused. That is a host test of the allocator.
It is not a console, card or i.LINK test.

Remove this copy when the SDK driver offers contiguous allocation itself.
