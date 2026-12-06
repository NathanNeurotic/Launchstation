# Launchstation HDD installation plan and handoff

Checkpoint on 2026-12-02. The goal is to support preparing a fresh HDD and
working with an existing installation across APA Jail, PSBBN Definitive Project,
HOSDMenu and standalone HDD-OSD. Users should be able to choose their boot
environment, install compatible content and recover from an interrupted install.
Existing-drive actions must preserve the user's data and boot configuration unless
the user explicitly chooses to replace them.

## Landed in this branch

- The fresh A2 PSBBN installer resolves `PS2Linux.tar.gz` separately from the
  current PSBBN system release. The checked v5 release has the system assets.
  CosmicScale's Extras script points to the v4.1 Linux archive. The installer
  still checks the selected version, size and digest. Journal v4 records the
  additional release selection and reads v2/v3 journals.
- The HDD filesystem probe recognizes APA Jail type E and can use the backup
  GPT when the primary entry array fails validation. It checks both headers'
  CRCs, disk ID, geometry, reciprocal pointers and expected table CRC before
  following backup volume offsets. The probe itself performs only reads.
  HDD Manager skips software install and repair actions that would otherwise
  become newly eligible. The APA driver's normal journal activity and existing
  partition operations are separate.
- HDD Manager checks for the RiptOPL runtime before showing the ISO picker.
  Each game install rechecks the runtime on its worker. The probe opens a
  temporary read-only PFS mount when one is needed. The separately installable
  runtime and HOSDMenu setup on existing drives are still open.
- The host formatter tests now use NTFS sparse files on Windows. Setting the
  sparse attribute and extending the logical length with the native file API
  avoids the Windows CRT zero-filling a multi-gigabyte fixture.
- IOP `installBoundary()` in `iop/hdd_format/main.c` accepts `APAJ-D\0\0`
  hybrid layouts (MBR entry 0 type `0x07`, entries 1 to 3 zeroed, write limit
  aligned to the 128 MiB APA boundary) while rejecting `APAJ-E`.
- Existing-drive HOSDMenu install and repair landed across
  `src/hdd_install_existing.c`, `src/hdd_format_ps2.c`, `src/hdd_install_ps2.c`,
  and `src/dash_hdd.c` (`include/hdd_format.h`, `include/hdd_install.h`). The
  inspector classifies plain APA, legacy/modern A2, and Type D layouts (rejecting
  Type E and damaged MBRs), stages and hashes payloads before target writes,
  backs up existing `hdd0:__mbr` boot sectors to `pfs1:/osdmenu/OSDMBR.XLF.bak`
  and overwritten `hosdmenu.elf` to `.bak` once, preserves existing `OSDMBR.CNF`
  and `OSDMENU.CNF`, and leaves the console HDD boot flag as a separate action.
- Explicit, idempotent RiptOPL game-launcher setup (`hddInstallRiptoplResolve`,
  `hddInstallRiptoplDownload`, `hddInstallRiptoplApply`, and
  `hddExistingMergeMenuRiptopl`) installs the launcher runtime on A2 or Type D,
  preserves `ata0:/settings_riptopl.cfg` and existing `OSDMENU.CNF` items, and
  creates or updates `PP.LAUNCHER` only when requested.
- Existing-drive installer fixes landed on top of `9a2fade`:
  - `hddExistingMbrInfo()` in `src/hdd_format_ps2.c` derives `HDD_FS_APA` from
    `HDIOC_STATUS == 0` and combines it with `hddProbeFilesystem()` (which
    reports only non-APA filesystems), using `total >= -4095 && total <= 0` for
    capacity validation above `1 TiB` (matched in `hddBackupExistingMbr()`).
  - `HddInstall.no_resume` (`include/hdd_install.h`,
    `src/hdd_install_resume_ps2.c`, `src/dash_hdd.c`) skips format-resume
    journal writes and removals for standalone existing-drive HOSDMenu and
    RiptOPL actions (`actExistingHosd`, `actRiptoplSetup`), cleans up owned
    temporary staging folders on failure via `cleanupOwnedStage()`, and populates
    `in->error` with the failing status code when empty.
  - `hddInstallExistingMbr()` in `src/hdd_format_ps2.c` fixed the inverted
    `hddInstallHex(mbr_sha1, 40)` return check (`!hddInstallHex(...)`, since
    `hddInstallHex()` returns `1` on valid hex).

Base at the start of the work was `master` at `d54e93d`. Type D format-only
support and the A2 nonzero disk ID fix were already on that base. The latter
also includes an explicit repair for older A2 disks whose headers still verify.

## Validation results by environment

Use only new, disposable regular files in a private test directory. Never pass
a raw disk, a host volume, a mounted image, or an existing emulator HDD to the
formatter or any reference installer. Before starting an emulator, verify that
the configured DEV9 target resolves to the private test file. Use a portable
profile with separate BIOS, settings, logs and memory-card paths, with shared
folders, network adapters and memory cards disabled for local disk testing.
Keep an immutable image baseline and use a fresh sparse fixture for every
destructive or interruption case. Avoid ordinary Windows file copies of large
sparse images unless the copy operation preserves sparse ranges (such as Win32
`FSCTL_QUERY_ALLOCATED_RANGES` / `FSCTL_SET_SPARSE` on NTFS).

### Host verification

- All 31 `tests/test_hdd_*.py` host suites (including `test_hdd_existing_hosd.py`
  and `test_hdd_riptopl_setup.py`) passed under WSL2 `python3` with `gcc` and
  `zlib`. Windows `python tests/test_hdd_format.py` passed on the earlier
  checkpoint against `libz.dll`.
- Standard PS2 LLVM build (`ps2build v2026.11.06`) passed after the final edits
  and produced `wLaunchELF-packed.elf` (`2,038,352` bytes packed). The docs site
  build passed on `e0ba663`.
- Two 40 GiB Type D sparse baselines formatted in patched PCSX2
  (`type-d-patched-min.raw` with `0 MiB` additional reserve and
  `type-d-patched-res2g.raw` with `2048 MiB` additional reserve) passed host
  inspection on fresh sparse clones (`type-d-patched-min-clone.raw`,
  `type-d-patched-res2g-clone.raw`):
  - `hddProbeFilesystem` + `hddApaLimit`: returned `fs=2 (exFAT)` and exact
    boundary limits (`4718592` sectors / `2304 MiB` minimal; `8912896` sectors /
    `4352 MiB` with +2 GiB reserve).
  - `sfdisk -l`: MBR partition 1 type `0x07` starts at sector `4718592`
    (`79167488` sectors / `37.8 GiB`) and sector `8912896` (`74973184` sectors /
    `35.8 GiB`), both ending at sector `83886079`.
  - `dosfstools` `fsck.fat 4.2 -n`: clean (`3 files, 33/31707 clusters`) on the
    `124 MiB` FAT16 `RECOVERY` partition at byte offset `2151677952`.
    `apa_index.gz` (`130,724` bytes on min; `130,726` bytes on +2 GiB)
    decompresses byte-for-byte equal to the first `128 MiB` (`SHA-1`
    `97ff5b96082192190095f241672cc8f1252763fd` on min;
    `7b03d981345aabf13243813b85b91712df36faa7` on +2 GiB).
  - Recovery test on `type-d-patched-min-corrupt.raw`: wiping LBA `0..7` broke
    the probe (`probe_rc=0 fs=0`, `apa_limit_rc=-5`), and extracting and
    gunzipping `apa_index.gz` from FAT16 `RECOVERY` back to LBA `0` restored
    the exact 128 MiB SHA-1 and probe output.
  - Berion `ps2hdh_dlc22` read-only scripts (`PS2 APA Chain List.py` and
    `PS2 APA Chain Analysis.py`): validated all 7 APA partitions (`__mbr`,
    `__net`, `__system`, `__sysconf`, `__common`, `__.recovery`, `+OPL`), last
    occupied LBA `4718591`, APA size `2304 MiB`. Note an interoperability gap:
    Launchstation writes `apa_index.gz` and `README.TXT` in `__.recovery`, while
    `ps2hdh_dlc22` `PS2 HDD Tasker.sh` Option C reads `apa_index.xz`.
  - `exfatprogs 1.2.2` (`fsck.exfat -n`): clean on initial exFAT slices and clean
    (`directories 2, files 0`) after creating `ata0:/qw` from the PS2 UI.
  - Berion `PFS Shell.elf` inspection on `type-d-hosd-test.raw` (with
    `cd /path` before `ls`): confirmed `hddInstallExistingHosdCopy()` populated
    `__system:/osdmenu/hosdmenu.elf` and `version.txt`, all 7 files in
    `__system:/osd100` (`OSDSYS_A.XLF`, `FNTOSD`, `ICOIMAGE`, `JISUCS`,
    `SKBIMAGE`, `SNDIMAGE`, `TEXIMAGE`), and `__sysconf:/osdmenu/OSDMBR.CNF` +
    `OSDMENU.CNF` before `hddInstallExistingMbr()` hit the pre-fix `-EINVAL`
    hex check; `fsck.exfat -n` stayed clean with `ata0:/qw` intact.

### Emulator verification

Initial 40 GiB runs in RIPPCSX2 (`v2.9.96-rippcsx2.2`) and upstream PCSX2
(`v2.9.168`) returned `-EIO` (`Invalid LBA 83886080`) during the final GPT-area
clear. A private PCSX2 build (`pcsx2-private-src`, Qt `6.11.2`) running in an
isolated portable profile (`emu-patched`, `HostFs=false`, `EthEnable=false`,
memory cards disabled) uncovered and fixed two DEV9 ATA bugs:

1. `ATA_State.cpp` (`HDD_CanAccess`) and `ATA_Transfer.cpp`
   (`HDD_SetErrorAtTransferEnd`): compared exclusive transfer ends against the
   inclusive maximum LBA and advanced `currSect++` past the valid sector count.
   A standalone bounds check verified single- and multi-sector transfers ending
   at `maxLBA` and rejection of transfers starting at `totalSectors`.
2. `ATA_Transfer.cpp` (`IO_Thread` and `HDD_ReadSync`): checked pending reads
   before pending writes and cleared `ioWrite` while paused in `HDD_ReadSync`,
   causing read-after-write verification (such as `src/hdd_format.c` exFAT boot
   sector readback) to see stale zeros and fail with `-EIO`. Draining
   `writeQueue` before `IO_Read` resolved it.

With both fixes, PCSX2 `unittests` (`common_test`, `core_test`) passed (`2/2`),
and `emu-patched` verified:

- Fresh Type D format completed end-to-end with `0` DEV9/ATA errors on both
  `type-d-patched-min.raw` (`2.2 GB used | 0 MB APA free | 40.0 GB | 7 partitions`)
  and `type-d-patched-res2g.raw` (`2.2 GB used | 2.0 GB APA free | 40.0 GB | 7 partitions`).
- Cold restart reopen on sparse clones (`type-d-patched-min-clone.raw`,
  `type-d-patched-res2g-clone.raw`, and restored `type-d-patched-min-corrupt.raw`)
  preserved `APA Jail (APA + exFAT)`, all 7 APA partitions, and `ata0:/` (`GAMES`)
  mounting with `0` DEV9/ATA errors.
- HDD Manager Options displayed `Install HOSDMenu...` active on Type D while
  keeping `Enable HDD boot flag...` separate. Opening `ata0:/` in the File
  Browser created folder `qw`, which persisted across a second cold restart.

Still pending in the emulator (next checkpoint):

- Isolated networked profile `emu-patched-net` (`HostFs=false`,
  `EthEnable=true`, `EthApi=Sockets`, `InterceptDHCP=true`, isolated profile
  BIOS copy so boot-flag NVM tests never touch shared lab BIOS files) works
  with an unfiltered 8 MiB `.ps2` memory card (`ca-mc0.ps2`, valid Sony
  inverted Hamming ECC and `0xFF`-erased backup blocks 1022/1023) holding
  `/SYS-CONF/WLE-UPDATE-CA.PEM` and `/SYS-CONF/IPCONFIG.DAT` set to
  `192.0.2.100 255.255.255.0 192.0.2.1` to match PCSX2's Sockets NAT
  endpoints (PCSX2 Folder Memory Cards filter out `SYS-CONF`).
- TLS 1.3 `-29056` (`MBEDTLS_ERR_SSL_INVALID_MAC`) isolation: PCSX2's EE
  Recompiler (`EnableEE = true`, both with and without `EnableFastmem`) fails
  TLS 1.3 handshake MAC verification against `api.github.com`. Switching to the
  EE Interpreter (`EnableEE = false`) passes TLS 1.3, CA verification, and
  HTTPS transfers cleanly (`Check for updates` reached the commit-history modal;
  `Install HOSDMenu...` downloaded all 6 assets on `type-d-hosd-test.raw` and
  wrote the PFS files and configs before hitting the inverted
  `hddInstallExistingMbr()` hex check, now fixed). Use `EnableEE = false` for
  emulator runs that make HTTPS requests and `EnableEE = true` for pure local
  formatting and cold HDD boots.
- Two minor Type D UI items remain to fix and test in `src/dash_hdd.c`:
  `Resume installation...` displays `"Check failed. Reopen Options."` when
  `ata0:` is probed before BDM attachment finishes (`findResume()` in
  `src/hdd_install_resume_ps2.c` maps non-`-ENOENT` errors to `-EINVAL`), and
  `Repair A2 disk ID...` (`dp_repair`) appears on Type D instead of A2 only. Also
  confirm `ata0:/PSBBN_DP_TEMP/owner.bin` removal after a passing standalone
  HOSDMenu run.
- Pending live emulator verification: rerun `Install HOSDMenu...` from a fresh
  Type D clone using the rebuilt ELF (`2,038,352` bytes), verify `Repair / update HOSDMenu...`,
  idempotent `Set up RiptOPL game launcher...` twice, boot flag, and cold HDD
  boot + launch; repeat on fresh plain APA and existing A2 clones; complete
  fresh PSBBN DP install on A2, interruption and resume across stages, cold
  PSBBN boot -> HOSDMenu -> launch item, CosmicScale PC-tool validation on a
  clone, standalone HDD-OSD, and Type E journal and `>2 TiB` tests.

### Real-console verification

All fresh formats, installers, boot flags, HOSDMenu/RiptOPL launches, standalone
HDD-OSD, physical adapters and `>2 TiB` support remain pending on real console
hardware. Local evidence from the virtual-drive runs is kept out of Git in the
sibling `launchstation-hdd-lab-20261202` directory.

## Remaining work in dependency order

| Area | Remaining implementation and acceptance |
| --- | --- |
| Shared disk compatibility | Contain every allocation within the verified APA reservation. Test plain APA, legacy A2, Berion D/E and unknown or damaged layouts, including reduced reserves and mixed 8/128 MiB extents. Verify labels and read-back without trusting the advisory word at 0xE8. Preserve in-place data and identify nonstandard variants without silently repairing them. |
| APA Jail D | Fresh formatting (0 MiB and +2048 MiB reserves), cold reopen across restarts, `GAMES` exFAT R/W (`ata0:`), `fsck.fat`/`fsck.exfat`, FAT16 `__.recovery` at `2151677952`, `apa_index.gz` byte-for-byte restore, and Berion chain checks passed on host and patched PCSX2. Remaining: decide whether to also emit or support `apa_index.xz` for `ps2hdh_dlc22` `PS2 HDD Tasker.sh` interoperability, and test on real console hardware. |
| PSBBN DP on A2 | Complete fresh install from the CosmicScale package, then boot PSBBN, enter HOSDMenu and launch an installed item. Test resume before payload publication, during payload writes, during bootstrap publication and after publication before cleanup. Run minimal and ample reserve cases. Check CosmicScale's PC tooling against a clone of the finished disk, including MBR partition 3, `OPL`, `version.txt`, restore metadata and preservation of games, apps and saves. Keep PSBBN's own online updater as the update path once installed. |
| HOSDMenu on an existing drive | Implemented and host-tested on plain APA, A2 and Type D (`src/hdd_install_existing.c`, `test_hdd_existing_hosd.py`); Type D confirmation dialog, HTTPS download, and PFS file/config population verified in emulator (with `hddExistingMbrInfo()`, `no_resume`, and `!hddInstallHex()` fixed). Remaining: rerun Type D MBR activation and repair (`OSDMBR.XLF.bak`/`hosdmenu.elf.bak`), verify clean `PSBBN_DP_TEMP` removal, test interruption, retry and HOSDMenu cold boot on existing plain APA, A2 and Type D drives, plus real console tests. |
| HOSDMenu games and apps | Explicit, idempotent RiptOPL setup implemented and host-tested (`hddInstallRiptoplApply`, `test_hdd_riptopl_setup.py`). Remaining: live emulator RiptOPL setup, ISO entry display/rename/hide/removal and launch verification on A2/D, plain-APA PFS-backed PSU workflow investigation, and real console tests. |
| HDD-OSD | Identify the supported Sony HDD-OSD versions, BIOS/region combinations, startup entry and required on-disk files from available reference installations. First test adding a native Browser entry to an existing installation through its own install path. Then implement standalone install and restore using user-supplied payloads and verified backups. Test icons, list entries, launch/return, cold boot and recovery from an interrupted write. Verify which entries require native executable metadata instead of HOSDMenu's PATINFO launch convention. |
| APA Jail E creation and use | Confirm the scope of journal overlap and how the actual PS2/PC readers behave after boots, writes and recovery. Berion's journal backup range is 254 sectors starting at LBA 8 (8–261 inclusive). Verify restore and allocator behavior before exposing any new write path. Widen capacity and sector addressing through the ATA, BDM and format paths before offering full E format and mounting above 2 TiB. Exercise small, exact-boundary and >2 TiB sparse fixtures before console acceptance. |

For each fresh profile, use two checkpoints. First require a valid partition
map, independently checked payloads and a recovery image. Then require a cold
boot into the selected environment and a content launch through its normal menu.
For each existing-drive action, verify that unrelated partition data, titles,
settings and boot routes survive install, interruption, retry and restore.
Emulator coverage can validate workflows and image layout. Sony boot behavior,
console HDD boot flags, physical adapters and >2 TiB support need separate
hardware evidence. Do not mark formats or installers console-verified until
those results exist.

## Parity goals added 2026-12-03

These come from tester screenshots of another dashboard's HDD Manager and
Tools > CDVD Ripper, and from a tester chat (R3Z3N, Berion). They are goals for
this PR. Everything is written here from scratch; no code is taken from that
dashboard. Status is against `master` at `328ff07`.

| Goal | Status | Notes and acceptance |
| --- | --- | --- |
| Rename partition | PRESENT | `A_RENAME` in `src/dash_hdd.c`. |
| Hide / show in HOSDMenu HDD Browser | PRESENT | `A_VISIBILITY`. |
| Install apps from PSU (8 MiB launcher) | PRESENT | `A_INSTALL_APP`. |
| Game mini partitions (8 MiB launcher per game) | PRESENT | `A_INSTALL_GAME`, "Add PS2 games to the HDD menu...". Check that a multi-select of many games makes one launcher each and skips games that already have one. |
| Inject APA header, Edit SYSTEM.CNF, HDD status, Refresh | PRESENT | Format is shown in the header and in HDD status, e.g. "APA-Jail (APA + exFAT)". |
| Enable console HDD boot flag | PRESENT | `hddEnableBootFlag` (`src/hdd_install_boot.c`), same config write as FMCB's `EnableHDDBooting`; opt-in row with read-back. Some phats ship with it off. |
| HDD-OSD save attributes on `hdd0:__common` | DONE in this branch | Paste sets 0xC4A7 / 0xC4AF only on the second-level folder (as wLaunchELF_ISR PR 100). Berion found HDD OSD 1.10U also needs it on the parent (e.g. `APPS`). This branch also gives the parent 0xC4A7 (`setHddOsdSaveAttributes`, `tests/test_hdd_osd_save_attr.py`). |
| Partition dates | DONE in this branch (`src/hdd_part_dates.c`, `tests/test_hdd_part_dates.py`) | List `PP.*` partitions newest first; pick up and move, mark several, save. Writes only the creation time of `PP.*` partitions (never `__*` or other partitions) so PSBBN DP and HDD-OSD Browser 2.0 show apps in the chosen order. Read each header back after writing. |
| Update PSBBN DP | DONE in this branch (`actPsbbnUpdate` in `src/dash_hdd.c`, `hddInstallPsbbnUpdate` in `src/hdd_install_psbbn.c`, `installExt2Open` in `src/install_ext2.c`; tests `tests/test_ext2_update.py`, `tests/test_hdd_psbbn_update.py`, `tests/test_hdd_psbbn_update_plan.py`) | Does what DP's `PSBBN-Installer.sh -update` does, read from its script: only archives newer than `version.txt` (line 1, `LANG_VER`, `CHAN_VER`, compared like `sort -V`), written over `__linux.1`, `.4`, `.5`, `.6`, `.9` (Japanese only), `__system` and `__sysconf`; `__linux.7` (PSBBN settings), the music volume and `__contents` are never written. Below 4.1.0 `__linux.6` and `.9` are recreated, as DP does. Then the Enter button (DP's `kernel/vmlinux` or `vmlinux_jpn`, `o.tm2`/`x.tm2`) and screen size (`sysconf.xml`) from `version.txt`, and `version.txt` is edited line for line as DP edits it. Language is the installed one. Refused: releases below 4.0.0 (need DP's PC clean-up), a volume Linux did not shut down cleanly. A power cut can be finished by running it again; at most the files in flight stay marked in use (lost space, e2fsck shows `-` bitmap differences). LEFT: HOSDMenu is updated by its own row; DP's removal of `PP.SYS_OSDMENU-CONFIGURATOR` and its R3Config refresh are not done. NOT TESTED on PCSX2 or a real PS2. |
| CDVD Ripper: PS2 disc to ISO | DONE in this branch (`src/dash_cdvd_rip.c`, `src/cdvd_rip.c`, `tests/test_cdvd_rip.py`) | Tools > CDVD Ripper. Any writable folder the picker offers (USB, `ata0:` exFAT, HDD PFS, MX4SIO, MMCE, network shares); memory cards and discs are refused. Name pre-filled from the title ID (e.g. `SCES_527.58.iso`); "Look up the game name online" downloads PSBBN DP's `TitlesDB_PS2.csv` once per lookup and gives `SCES_527.58.The Getaway - Black Monday.iso`; or type a name. Dual-layer DVDs: a second volume descriptor at LBA = layer 0 volume size marks layer 1 (starting 16 sectors earlier), the same check OPL uses on DVD9 ISOs; INFERENCE that the drive gives continuous LSNs across the layer break on every PS2 DVD9. Progress shows MB done, average speed and time left; Back offers Keep watching, Continue in background (the worker stays busy, a toast reports the end) or Cancel. A cancelled or failed rip removes its partial file. Read errors are retried and then reported with the sector number, never padded. FAT32 stops at 4 GB and says so. See Direct HDL ripping for the internal HDD target. |
| PS1 disc to BIN+CUE or VCD | DONE in this branch (same files as the ripper) | Tracks come from the disc TOC (`sceCdGetToc`, 10-byte Q entries A0/A1/A2 plus one per track). Data sectors are read as 2340 bytes and get the 12-byte sync back; audio tracks are read as CD-DA 2352; a data read that fails is retried as CD-DA (audio pregaps listed under the data track). BIN+CUE: one `.bin` with every track and a `.cue` with `MODE2/2352`/`AUDIO` and INDEX 01 only (pregaps stay inside the previous track). VCD: 1 MiB header = the disc's 1024-byte TOC as returned by the drive, sector count at 0x408 and 0x40C (little-endian), the rest zero, then the raw sectors. Layout from krHACKen's description (REPOP `docs/POPSTARTER_PFS_WRAP_EVIDENCE.md`); that the drive's TOC bytes are exactly what POPStarter wants, and the byte order of the counts, are INFERENCE until a ripped VCD boots. Name from the PS1 SYSTEM.CNF ID, optionally PSBBN DP's `TitlesDB_PS1.csv`. NOT TESTED: whether every PS2 drive returns 2340-byte reads and CD-DA for PS1 discs, LibCrypt discs (subchannel is not copied). |

None of this is tested on PCSX2 or a real PS2 yet.

### Direct HDL ripping

The CDVD Ripper can stream an identified PS2 game disc directly to an HDL game
on an existing plain APA, APA Jail A2 or Type D drive. It uses the APA driver's
exclusive creation and allocation checks for each extent. The partition keeps
its staging type until the driver flushes the image and commits the main and
subpartition type changes in one journal transaction. After a power loss, an
interrupted rip can leave a CFS partition under the name shown at confirmation.
Check that exact partition in HDD Manager before removing it and retrying.

The HDL descriptor harness checks a CD and three noncontiguous DVD9 extents.
On a disposable disk, verify a completed rip with `hdl_dump` or RiptOPL, compare
the extracted sectors with an ISO of the same disc, and boot the result. Test
duplicate names, cancellation and write errors across a subpartition boundary.
For DVD9, confirm the layer break on the actual console drive. The ISO, BIN+CUE
and VCD paths remain available through the same ripper.

## References and entry points

- Berion's PS2 HDD Helper DLC22 formatter and Tasker, the supplied R4D archives,
  and Berion's follow-up are reference material for D/E, journal and recovery
  conventions. Use the included scripts as data for inspection.
- [CosmicScale's PSBBN installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/PSBBN-Installer.sh)
  is the reference for PSBBN DP's A2 layout and system files.
  [The extras installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/Extras.sh)
  has the separate Linux archive reference.
  [The games and apps installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/Game-Installer.sh)
  has the RiptOPL and HDD menu entry conventions.
- [RIPPCSX2 ATA bounds check](https://github.com/akilluminati47/RIPPCSX2/blob/82f1ed26cfceb6db0b1a788c78d0fa36fb583328/pcsx2/DEV9/ATA/ATA_State.cpp#L622)
  and [upstream PCSX2 ATA bounds check](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/DEV9/ATA/ATA_State.cpp#L624).
- Launchstation's entry points are `src/dash_hdd.c`, `src/hdd_filesystem.c`,
  `src/hdd_apa_boundary.c`, `src/hdd_format_ps2.c`,
  `src/hdd_install_ps2.c`, `src/hdd_install_psbbn.c` and `src/dash_hdd_app.c`.
  See [HDD formatting](../hdd-formatting.md) for layout details and current
  UI behavior.
