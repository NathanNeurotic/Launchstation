# HDD formatting

HDD Manager offers four destructive whole-drive formats. All formats erase
existing partitions and require the existing two confirmations, after the
format and its capacity summary have been selected.

| Format | Layout |
| --- | --- |
| APA | Existing APA formatter and PFS system partitions |
| exFAT | MBR, one partition starting at 1 MiB, label `PS2`, 32 KiB clusters |
| APA Jail (APA + exFAT) | A2 marker, MBR APA area, 32 MiB ext2 `RECOVERY`, then exFAT `OPL` with 32 KiB clusters |
| APA Jail type D (APA + exFAT) | `APAJ-D` marker, APA area, one MBR entry for exFAT `GAMES` with 32 KiB clusters, 124 MiB FAT16 `RECOVERY` inside the `__.recovery` partition |

Both APA Jail formats write a non-zero MBR disk signature (offset 0x1B8, from
the format time), as sfdisk does for PS2 HDD Helper and PSBBN Definitive
Project. Sector 0 is also the APA header and its checksum covers those four
bytes. Windows treats a zero signature as missing and can write its own, and
the PS2 would then see a damaged APA header.

A2 drives formatted by an older build left that ID at zero. HDD Manager >
Options > **Repair A2 disk ID...** fixes such a drive: after confirmation it
checks that the APA header (both header sectors) verifies and carries the A2
marker, and if the ID is zero it writes a non-zero ID and the recomputed APA
checksum into sector 0, reads it back, and changes nothing else. A drive that
is not A2, already has an ID or has a header that does not verify is left
alone, with a message saying which. A drive where Windows has already written
its own ID has a bad checksum and is refused too: this repair does not guess.

## APA Jail type D

Type D is the current APA Jail layout by **Berion**, as written by the PS2 HDD
Formatter of PS2 HDD Helper. Launchstation recreates it on the console:

- The standard system partitions (2 GiB), then `__.recovery` (128 MiB, CFS) and
  `+OPL` (128 MiB, PFS), then any additional APA space chosen in 128 MiB steps.
  `+OPL` is there so that an old Open PS2 Loader does not create it on top of
  the exFAT volume. `__common/OPL/conf_hdd.cfg` points OPL at `__common`.
- Sector 0 carries `APAJ-D` at offset 0xE0 and **one** MBR entry, type `07`,
  for the exFAT volume. There are no hidden entries for the APA area. The
  eight bytes at 0xE8 are left zero; a reader should take the APA size from
  the start of that entry or from the APA chain.
- The recovery volume is FAT16 at byte offset 2,151,677,952 (2 GiB + 4 MiB),
  inside `__.recovery` behind its 4 MiB attribute area. It holds
  `apa_index.gz`, a gzip copy of the first 128 MiB taken at format time, and
  `README.TXT`. PS2 HDD Helper writes `apa_index.xz`; the console has no xz
  compressor.
- It needs a drive larger than 32 GiB, because the layout assumes the full
  2 GiB of system partitions. Formatting on the console is limited to 2 TiB.

Fresh Type D setup is **format only**. Launchstation installs PSBBN DP on the
A2 layout, where PSBBN Definitive Project's PC tools mount the third MBR
partition. HOSDMenu setup on an existing Type D drive is still pending.

HDD Manager also recognises drives made by PS2 HDD Helper as type D or type E
(protective MBR and GPT, for drives over 2 TiB on a PC) and keeps new APA
partitions in front of the PC volume. Launchstation does not format type E.
Any other partition map on an APA drive disables new APA allocations.

On a type E drive within the ATA driver's address range, HDD Manager can
identify the PC filesystem from the backup GPT after the APA journal modifies
the primary entry array. Both GPT headers must validate and identify the same
disk, geometry and table checksum. This probe only reads sectors. The APA
driver still uses its normal journal, and the backup GPT check does not certify
file mounting or make type E eligible for the HDD Manager software installers.

Not tested on a PS2. Verified on disk images only.

The APA Jail size selector reserves **additional** space after the standard
APA system partitions. It uses 128 MiB increments and permits zero additional
space. The maximum keeps the APA area within half of the drive. The system
partition sizes follow the existing driver's capacity-dependent size cap;
on most drives they occupy 2 GiB. Creating APA layouts requires at least
8 GiB, so that the driver's cap does not fall below 128 MiB. Plain exFAT
requires at least a 64 MiB volume plus alignment and metadata space.

The formatter uses the ATA driver's existing 32-bit sector capacity. It rejects
the driver's saturated-capacity sentinel for larger drives; this is not a
formatter for disks beyond the current 2 TiB addressing limit. Disks whose
capacity cannot be distinguished from a driver error are also refused.
PSX/DESR internal-drive formatting remains unavailable.

## Driver lifetime

The HDD driver enables its existing 8 MiB allocation mode with the OSD access
policy. The HDD and ATA driver ABIs are unchanged. The separate
`iop/hdd_format` service provides checked raw transfers in 32 KiB chunks.
Before writing, Launchstation stops audio, checks VMC/PFS unmount results,
refuses an active FTP server, and detaches the ATA0 BDM root and its mounted
volumes. The normal runtime IOP reset reloads controllers and the storage stack
after the worker finishes, including after a failed format. This drops stale
APA and FAT caches before the drive is accessed again. Builds that disable
IOP reset cannot use this formatter.

The portable writer in `src/hdd_format.c` validates its plan before writing,
builds exFAT allocation metadata and both boot regions, checks the generated
boot regions and final MBR by reading them back, repairs the hybrid APA header
checksum, and flushes writes. Errors are reported as partial-format failures;
they never produce a success notification.

## APA allocation boundary

`src/hdd_apa_boundary.c` reads and validates the root APA header and MBR ranges.
The shared EE HDD library checks each main/subpartition allocation against the
APA boundary before asking the driver to allocate it. It follows
the driver's first eligible free-size slot, then its aligned append policy.
Both build systems use that library. Reported APA free space excludes recovery
and exFAT space. Unknown or damaged hybrid maps disable allocations rather
than treating the rest of the physical disk as available APA space.

This protects allocations made through Launchstation. Other applications and
drivers can still allocate beyond the reserved APA area. The
[PSBBN Definitive Project documentation](https://github.com/CosmicScale/PSBBN-Definitive-Project#apa-jail)
describes the same risk of overwriting exFAT when APA allocations exceed their
reserved space.

New PFS partitions can be as small as **8 MiB**. Each extent uses a power-of-two
size and is aligned to that size. The allocator reuses eligible free extents
or pads the end of the chain before a larger append. APA Jail reservations and
system partitions still use 128 MiB alignment. Use an allocator that supports
mixed mini extents before creating or resizing partitions on these disks from
another PS2 utility.

The create and header-import size pickers offer **8 MiB**, followed by
multiples of **128 MiB**. Smaller extents remain available to the allocator
when it needs to reuse free space.

## Install an app from a PSU

On an APA Jail HDD with HOSDMenu, choose **Install apps from PSU…** in HDD Manager
or **Install app to HDD…** on a PSU in File Browser. The HDD Manager picker can
select several PSUs, even from different folders: Square or Confirm toggles a
file and Start installs the selection. Apps install one at a time, each with
its own review. An error or cancel stops the queue and reports how many apps
finished; finished apps stay installed. Launchstation inspects the
package for a PS2 ELF, reads its title and boot filename from `title.cfg` when
present, and prompts if more than one ELF can be used. Internet access is
required for HDD icons and artwork. Missing PSBBN DP artwork is looked up in CosmicScale's psbbn-art-database before generic artwork is used.
HTTP and TLS failures stop installation.

The HDD Manager action appears when the installed HOSDMenu ELF is present.
A PSBBN DP installation is optional. Dot-prefixed files such as
POPSLOADER's `.pldrs` are included with the other PSU files.

The app is published under `ata0:/APPS/` with an 8 MiB HOSDMenu launcher
partition. The review shows the chosen ELF and assets before publishing.
Updates only replace a managed app and preserve user files outside the PSU.
After an interruption, selecting the original PSU or the cached `PACKAGE.PSU`
continues the transaction. Launchstation retains the cache and the previous
app until publication completes. With no valid journal, staging may restart
if it contains only installer files. Unknown files and staged app or backup
directories are kept. A pending launcher without durable ownership evidence
is left untouched.

## Add PS2 games to the HDD menu

On an APA Jail HDD with HOSDMenu, **Add PS2 games to the HDD menu…** in HDD
Manager picks one or more `.iso` files from `ata0:/DVD/` or `ata0:/CD/` and
gives each an 8 MiB `PP.<game ID>.01.<TITLE>` launcher partition in the layout
PSBBN DP's PC Game Installer writes, so the game shows in the HDD menu and
starts through the RiptOPL launcher that the PSBBN DP install put in
`hdd0:__system` (`/launcher/RIPTOPL-RA-UNPAKT.ELF`). HDD Manager checks for
the launcher before opening the ISO picker. The game file itself is not moved or
changed.

The game ID is read from the disc image. The title is taken from the file
name (without the extension and an optional leading game ID); there is no
title database on the console. Internet access is required: the icon comes
from CosmicScale's HDD-OSD-Icon-Database and the cover from
psbbn-art-database, with PSBBN DP's generic disc icon and cover used when a
game has none. A game that already has a launcher is skipped. The partition
is created under a temporary name and renamed once complete, so an
interrupted run leaves no half-made entry in the menu; selecting the game
again finishes it. `.zso` files are not offered. PSBBN DP's PC Game Installer
rebuilds all launchers on its next run and replaces these with its own.

APA header writes report their failures, and the HDD driver keeps its
recovery journal until every header is written. After a create or format I/O
error, the installer reloads the IOP and storage drivers so that journal is
replayed before you retry. If a launcher partition went missing after an
older checkpoint, a resume recreates only that new launcher after checking
the app files' ownership. A published partition is never recreated.

## Partition names and HOSDMenu visibility

HDD Manager accepts APA names up to 32 bytes and refuses a name already in
use. A rename leaves other partitions mounted and refuses to disconnect an
active VMC on the target. When HOSDMenu is installed, its HDD Browser visibility
can be changed for non-system PFS partitions by adding or removing `.HIDDEN`.
Managed app updates preserve a hidden launcher's name. PSBBN shortcuts and
other saved paths retain the old ID.

The File Browser can display a partition path as `hdd0:__common:pfs:/APPS/`.
That is the same folder shown as `hdd0:/__common/APPS/` during navigation.
The display format leaves file operations and clipboard paths unchanged.

## Recovery volume

The A2 recovery partition contains a creation-time snapshot of the first
128 MiB (`apa_index.gz`), the cleared final 33 sectors (`gpt_2nd.bin`), and a
`README.txt`. These files do not track later APA changes or back up user files.
The snapshot uses the existing zlib dependency and gzip instead of PSBBN DP's
xz. Decompress it before using raw recovery tools; do not pass it to a tool
that specifically expects `apa_index.xz`.

The layout is based on the
[PSBBN DP installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/PSBBN-Installer.sh).
The filesystem writer follows the
[Microsoft exFAT specification](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification).
Unicode upper-case mappings are the standalone `ff_wtoupper` function and its
tables from ChaN's FatFs, under its permissive notice retained in
`src/hdd_format_upcase.c`; no code-page conversion tables are included.

## Verification

`tests/test_hdd_format.py` formats sparse host disk images and checks partition
bounds, exFAT boot/upcase checksums, metadata allocation, decompressed recovery
data, capacity limits and injected I/O failures. It runs `fsck.exfat` and
`e2fsck` when installed. `tests/test_hdd_format_ui.py` exercises the actual
format action, cancellation at both confirmations, failure handling and cache
reload. No test opens a physical disk. PS2 hardware validation is still needed.

The formatter suite uses sparse regular files for its virtual drives. On
Windows, run it on NTFS so the 64 GiB test images only allocate the regions
the tests write. The suite needs a native C compiler and zlib. The optional
filesystem checks run when their tools are available.

For PCSX2, use a separate portable profile and attach a sparse raw image
as the DEV9 HDD. A blank 40 GiB image meets the Type D size requirement.
Boot the tested Launchstation ELF, format through HDD Manager, then shut down
the VM before inspecting the image on the host. Use a separate image for each
layout. An ELF boot from `host:` verifies the emulator setup. Test disk boot
separately by starting the BIOS with the prepared image attached.


## Online software installer

Native HTTPS builds offer software installation as part of formatting. All
application binaries, icons and system resources are downloaded; none are
bundled in Launchstation. A working network connection and
`WLE-UPDATE-CA.PEM` are required. After the two erase confirmations the HDD is
formatted, then installer files are downloaded to `ata0:/PSBBN_DP_TEMP` for
APA-Jail. Pure APA uses `__common/PSBBN_DP_TEMP` through a temporary PFS mount.
The installer keeps a read-only CA snapshot in EE memory across the IOP reset,
so HTTPS still works when the original CA file was on the formatted HDD. Use the matching release CA
bundle; it includes the Go Daddy G2 root required by Archive.org.

The HTTPS downloader combines arbitrary TLS/HTTP fragments into 16 KiB file
writes from a 64-byte-aligned buffer. Writes start at sector boundaries and use
DMA-aligned source buffers for direct FatFs/ATA transfers; the filesystem handles
the final partial sector. Short writes finish the current sector before continuing.
This avoids the one-to-three-byte shifts caused by unaligned ATA DMA pointers.
Progress counts bytes accepted by storage, including the final buffered flush.

- **Pure APA:** format only, install WLE-R3Z/R3CONFIGURATOR, install OSDMenu MBR
  and HOSDMenu, or install both. Apps share `__common/APPS`, with the HDD-OSD
  visibility attribute `0xc4a7` on APPS and each application folder. Each app
  also gets an **8 MiB PFS launcher partition** with PATINFO and its HDD icon,
  pointing at its lasting `hdd0:__common:pfs:/APPS/...` path. No PSBBN/Linux
  partitions are created.
- **APA Jail:** format only; install OSDMenu MBR, HOSDMenu, WLE-R3Z and
  R3CONFIGURATOR without PSBBN; or install English PSBBN DP, OSDMenu MBR,
  HOSDMenu, WLE-R3Z, R3CONFIGURATOR, OPL, and NHDDL with Neutrino. Apps live on exFAT under `ata0:/APPS`.
  Each has an 8 MiB PFS launcher partition with PATINFO and HDD icons; PSBBN
  installs also add PSBBN browser metadata. Without PSBBN, HOSDMenu is the boot
  target and only the user's additional APA space is reserved.

APA-Jail PSBBN DP installs create DP's required Linux system/swap/data partitions.
The user chooses Music and Contents sizes (both default to 1 GiB), whether to
install standalone PS2 Linux (default Off), and additional APA space to leave
free for future use (default zero). The required allocation is calculated from
the selected volumes, app launchers and standard APA allocator alignment, then
the future reserve is added. The default PSBBN/media/apps layout requires
**6272 MiB beyond the standard APA system partitions**, before any future reserve.
The total is rounded up to 128 MiB because the APA-Jail boundary is.
The APA region is capped at 128 GiB for PSBBN. The existing driver must support a
single 2 GiB APA extent (checked before download/format); smaller-capacity
configurations are refused rather than inventing a subpartition mapping.
PSBBN needs a compatible Sony Network Adapter. Before the erase confirmations,
the installer resolves the DP Git revision and reads its language choices and
English display names from the upstream installer and UI data. It offers only
languages with a published pack in the Archive.org item referenced by that
installer. English is selected initially when available. New language entries
in the same upstream format appear without rebuilding Launchstation; unavailable
packs are omitted. A network or metadata failure stops before formatting.
Downloaded scripts are parsed as data and are never executed.

Music and Contents offer power-of-two sizes from 1 GiB up to the driver's
single-extent limit (at most 32 GiB). Optional PS2 Linux adds a fixed 2 GiB
`__linux.3` root and a user-selected `__linux.10` home partition from 1 GiB up
to the lesser of 16 GiB and the driver's single-extent limit. The limits keep
the PS2 Linux mapping to one validated APA extent per filesystem. Oversized
combinations return to the size choices before any erase confirmation.
The review is a borderless two-column table containing the format, capacity,
software, language, default launcher, media/Linux sizes and future reserve.
It uses 24-pixel rows and scrolls with Up/Down or Left/Right for a visible page
when the current video mode cannot fit every row. The separate final erase
confirmation remains.

Japanese also installs DP's Japanese PSBBN kernel and latest Japanese channel
archive into `__linux.9`. Its download can approach 1 GiB and is included in
overall/file progress and has a 1 GiB compressed input limit. OSDMenu uses DP's corresponding
supported language code (Japanese maps to `jap`; unsupported OSD languages use
English). OPL selects the matching installed language file when available.

Enabling PS2 Linux downloads `PS2Linux.tar.gz` from CosmicScale's separate
PS2 Linux source in the v4.1 Archive.org item. The installer records that source
in the checkpoint, verifies the published size and hash and validates the archive
during extraction. Both Linux kernels come from the pinned DP
Git revision. Permissions, links and device nodes are preserved; the home
filesystem is prepared for first boot. Holding Circle boots the installed NTSC
Linux kernel, matching DP's default configuration. Linux requires a USB keyboard.
With Linux Off, its archive/kernels and both extra partitions are omitted.

The system archive's Unix permissions, owners, hard links, symlinks and device
nodes are preserved in ext2. The music volume is FAT32, matching DP's Linux
layout; the external-facing APA-Jail partition is exFAT with label `OPL`, the
label PSBBN DP's PC tools search for.
Boot configuration is generated for the actual installed components and paths.
Once PSBBN is running, use the Definitive Project's own online system update
flow. Launchstation handles initial installation and interrupted-install resume.

APA-Jail installs with HOSDMenu also write `version.txt` to the exFAT root, in
the format of PSBBN DP's own installers: the installed PSBBN DP, language and
OSDMenu versions, `LANG`, and `APA_SIZE` (the APA area in MiB). PSBBN DP's PC
Game Installer and updater read those values, use `APA_SIZE` to stay inside the
APA area, and stop with an error when the file or its values are missing.
Drives formatted by an earlier Launchstation build have the label `PS2` and no
`version.txt`, so those PC tools do not detect them. On such a drive, with
HOSDMenu installed, HDD Manager's Options show **Repair for PSBBN DP PC
tools...**. It adds what is missing and changes nothing else:

- `version.txt`, only when the exFAT root has none. `APA_SIZE` is read from
  the drive's own partition table, `OSDMenu` from the installed HOSDMenu, and
  `LANG` from the installed boot settings. The earlier build did not record
  which PSBBN DP release it installed, so the first line is `4.0.0`, the oldest
  release DP's PC Game Installer accepts, and the language and channel versions
  are left empty. DP's own updater will therefore offer its update once, and
  that update writes the real versions.
- The exFAT label, rewritten from `PS2` to `OPL` as one directory sector that
  is read back and compared. The IOP is then reset so every driver sees the
  new label.

Stop the FTP and SMB servers first. A drive that is already correct reports
that there is nothing to repair.
Pure APA boots HOSDMenu; PSBBN installs boot PSBBN with `-dev9=NICHDD` and offer
HOSDMenu on Cross. Start/Select hotkeys launch the included apps when present.

New PSBBN installations follow DP's November 2026 runtime layout. RiptOPL is
the game frontend, with **Neutrino (RiptOPL)** listed first (the default) and
**OPL (RiptOPL)** as the other PS2 core. Both choices install the same pinned
RiptOPL, Neutrino and Ember files. RiptOPL's ELF goes to
`__system/launcher/RIPTOPL-RA-UNPAKT.ELF`; Neutrino's complete runtime goes to
`ata0:/neutrino`, language assets to `ata0:/LNG`, and Ember to `ata0:/Ember`,
with `ata0:/Ember/games` created for PS1 titles. `ata0:/settings_riptopl.cfg`
uses the same settings as DP's game installer, selects the installed language,
and sets `default_core=1` for Neutrino or `0` for OPL.

Like DP, the installer downloads `dep.zip` from the
`psbbn-definitive-project-dependencies` Archive.org item and extracts only
`dep/bios.bin` (512 KiB) to `ata0:/Ember/bios.bin`. Archive.org metadata gives
its size and SHA-1. `ata0:/Ember/README.txt` credits Gageformer and links
[Ember's releases](https://github.com/Gageformer/Ember/releases). DP no longer
ships per-launcher license files, so none are downloaded for this layout.
Installations resumed from an older checkpoint keep the OPL/NHDDL layout they
started with. These binaries are copied after archive extraction to replace any
older copies.

The choice controls the Square boot shortcut, the first HOSDMenu launcher entry,
and DP's standard `PP.LAUNCHER` partition, including its icon, artwork, and PSBBN
Navigator shortcut. NHDDL receives `-mode=ata`. The other launcher remains in the
HOSDMenu menu. `PP.LAUNCHER` uses an 8 MiB APA partition and is
included in allocation calculations. Pure APA profiles are unchanged.

### Download and failure behavior

Repository assets come from
[PSBBN DP](https://github.com/CosmicScale/PSBBN-Definitive-Project) at one
resolved Git commit. The installer resolves selected package metadata before
asking to erase and checks the staged assets against the published hashes.
HDD-OSD-only installs
fetch DP's referenced `extras.zip`. PSBBN installations fetch the newest
complete system and selected language versions from DP's
[Archive.org collection](https://archive.org/details/psbbn-definitive-patch-v4.1),
using its published sizes and SHA-1 hashes. Staged files are verified before
applying the payload. Archives are decompressed once. CRC, path, filesystem
capacity and required-file checks run during extraction, before the filesystem
is marked clean or the MBR is activated. A failed extraction can leave a
partially populated filesystem.

Aligned installer downloads reuse a TLS connection for fully framed responses
from the same host within a download batch. If a reused connection fails before
the response body, it gets one fresh attempt. The ext2 writer batches adjacent data
blocks into 32 KiB writes and flushes them before publishing completed inodes.
Downloads and verification show DNS, connection, TLS, HTTP headers, and file
progress.

An ownership marker protects cleanup. Successful installation removes the
temporary files; a failed download or install leaves the folder for inspection.
Because formatting now happens first, download/verification failure leaves a
formatted HDD with an incomplete software installation. The UI reports this
explicitly. Network setup and CA readability are checked before the erase prompts.

### Recovering an interrupted installer

An ATA timeout or installer RPC stalled for 60 seconds triggers a bounded IOP
reset. The worker keeps its old buffers until the IOP acknowledges reboot.
Launchstation then restores controller and storage services and retries the
interrupted stage up to twice. It retains verified downloads and restarts
partial files. An interrupted filesystem population is rebuilt from the cached
archives. The drive format is never repeated.

HDD Manager's **Resume installation…** can also continue after a console restart.
It reads the owned installation folder and validates the saved layout against
the actual disk before showing a confirmation. Alternating, checksummed
checkpoints record completed stages. Cached downloads are checked against the
saved digests, and HTTPS uses the CA bundle from the running installation or its
settings device. Resume verifies the start sectors of PFS partitions created by
this installation. If a timeout interrupts the first staging-folder claim,
retry uses a separate folder and leaves the original untouched. Older
checkpoints without the partition identity fields cannot be resumed.

The installer activates the downloaded MBR only after files/configuration
succeed, after flushing the payload and verifying its readback. APA-Jail recovery metadata remains the creation-time snapshot.
After that commit succeeds, MBR/HOSDMenu installs also enable the console's
persistent HDD boot setting through the MECHACON configuration service, using
the same set-0 boot flags as FreeMcBoot. All unrelated configuration bits are
preserved and the entire 15-byte block is read back for verification. An already
enabled console needs no write. Format-only and apps-only installs leave the
console setting alone. A configuration read/write/verification failure is
reported explicitly and retains the staged files and diagnostic log; the
installed software and MBR remain on disk.
Installation keeps the ATA filesystem mounted so archives can be read from
the same drive. The private raw service validates the on-disk APA-Jail boundary
and refuses writes into exFAT. Installation transfers use the existing HDD
driver's devctl semaphore; reads/copies/raw writes run sequentially on the EE
worker. The destructive formatter still detaches ATA before formatting. The
HDD and ATA driver sources/ABIs are unchanged. Storage is reset/reloaded after
raw writes, including errors. A failed software install reports the incomplete
installation and retains the download folder; it does not silently reformat or
report success. Cancellation or preparation failure before formatting leaves
the HDD untouched.

### Installer verification

`tests/test_hdd_installer.py` checks bounded metadata/archive parsing, layout
settings, Unix metadata, language overlays, allocation cleanup, music/swap
filesystems, and injected errors. `e2fsck`, `debugfs` and `fsck.fat` validate the
output independently. `tests/test_hdd_installer_apply.py` exercises the production
app/HOSD copy path against a host storage facade, including visibility flags
and PSBBN browser resources. `tests/test_hdd_installer_partitions.py` runs all
default and optional Linux partition requests against the actual HDD driver's
size parser, including its required `1G`/`2G` syntax, custom media/home sizes,
extent validation and injected errors. `tests/test_hdd_installer_choices.py`
checks choice defaults/cancellation, allocation and reserve bounds, optional
asset metadata and the Linux boot hotkey.
`tests/test_hdd_installer_launchers.py` runs production package discovery and
downloads against a local HTTPS facade, checking pinned URLs, recursive runtime
trees, staged file integrity, short I/O, missing files, duplicate/traversal/symlink
metadata, and network/storage failures. Apply tests cover both defaults, archive
replacement, runtime modules/configuration, OPL settings, and launcher resources.
The stage test checks internal folder creation,
the CA snapshot across format and ownership-checked cleanup. `tests/test_hdd_installer_finish.py` verifies software
and flush/readback checks precede MBR activation, with failure cleanup.
`tests/test_hdd_installer_boot.py` checks console configuration preservation,
already-enabled behavior, bounded service failures and readback verification,
and exercises the installation job's ordering and component/failure guards.
The format UI test also exercises format-before-download and failed-install
cache retention. Raw-session tests verify the ATA source remains available,
HDD/PFS serialization and exFAT write bounds; transport tests verify status
callbacks and cleanup. Host tests never open a physical disk. PS2 hardware boot
and network/storage validation are still required.

`tests/test_cloud_download_alignment.py` checks fragment lengths, source alignment,
sector boundaries, buffer tails, short writes and write failures against the
production aligned downloader.


### Temporary verbose PSBBN diagnostics

APA-Jail PSBBN installs show a scrolling installation log throughout
preparation, formatting, downloading, checks and installation. It includes
elapsed time, time since the last activity, progress counts, the last raw-disk
command (including its LBA, sector count and result), and a timestamped log.
An outstanding raw command shows how long it has been waiting.
Up/Down scroll by line, Left/Right by a visible page, and Square returns
to the latest messages. The shared scrollbar tracks the visible position within
the retained log history, including during installation. A review screen stays
open at completion or failure.

Two progress bars stay visible from preparation through completion. The upper
bar is a monotonic, weighted estimate across preparation, formatting, downloading,
checks, installation and final boot/storage setup. Download progress adds bytes
across all selected files; archive checks/extraction add compressed bytes across
the selected system, language and optional Linux archives. Starting a new file
does not reset overall progress. Only a successful final result reaches 100%;
failures retain the last overall value, and IOP resets preserve it in EE memory.

The lower bar tracks the current file or operation independently. Extracted
files show their names and uncompressed write progress. Operations whose size
is unknown show an animated segment rather than a misleading percentage.

The log records the Launchstation build, disk layout and LBAs, Git revision,
downloaded files, partition creation, filesystem setup, archive completion,
MBR activation, recovery and errors. Byte counters and transient DNS/TLS/header
status update the live display without adding history entries or disk checkpoints.
Repeated status counters and sampled archive-entry records are omitted.
It never records certificate contents, credentials,
request headers or response bodies.

After the temporary folder exists, checkpoints append diagnostics to
`ata0:/PSBBN_DP_TEMP/INSTALLER.LOG`. Successful installs remove downloaded
payloads but retain this log and its ownership marker. Failed installs retain
the entire temporary folder. If the drive cannot write the log, the GUI reports
the write error and keeps the latest 256 display lines in RAM. Before a log
file can be created, diagnostics are available in the GUI only.

TLS validation, staged digest checks, transfer/file-size bounds, archive
CRC/format checks and MBR/NVRAM readback checks are all enforced.

`tests/test_hdd_installer_log.py` checks the bounded history, timestamps,
progress/idle snapshots, raw command snapshots, file checkpoints, short writes
and error handling. `tests/test_hdd_installer_log_view.py` checks log navigation
and that the diagnostic layout stays within its panel across display heights.
`tests/test_hdd_installer_progress.py` checks cumulative archive progress with
and without Linux, individual file-write progress, and I/O errors. Log/view tests
check both bars, large byte counters, phase transitions, file resets and the
success-only completion rule.
