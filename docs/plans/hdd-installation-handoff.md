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

Base at the start of the work was `master` at `d54e93d`. Type D format-only
support and the A2 nonzero disk ID fix were already on that base. The latter
also includes an explicit repair for older A2 disks whose headers still verify.

## Image-only validation

Use only new, disposable regular files in a private test directory. Never pass
a raw disk, a host volume, a mounted image, or an existing emulator HDD to the
formatter or any reference installer. Before starting an emulator, verify that
the configured DEV9 target resolves to the private test file. Use a portable
profile with separate BIOS, settings, logs and memory-card paths, with shared
folders, network adapters and memory cards disabled for local disk testing.
Keep an immutable image baseline and use a fresh sparse fixture for every
destructive or interruption case. Avoid ordinary Windows file copies of large
sparse images unless the copy operation has verified it preserves sparse ranges.

Host checks passed for the 64 GiB sparse-image formatter and allocation suite,
Type E primary and backup GPT validation, HDD Manager action gating, PSU and game
metadata, and PSBBN language and resume behavior.
The standard LLVM PS2 build passed with the installed local SDK, as did the docs
site build. The Windows runs for Linux-oriented test harnesses used the local
GCC/zlib dependencies and, where needed, launcher shims. These checks cover
structure and selected failure paths. Record emulator and real-console boot
results separately.

The 40 GiB image reached the Type D format screen in RIPPCSX2
(`v2.9.96-rippcsx2.2`) and upstream PCSX2 (`v2.9.168`). Both returned
`-EIO` during the final GPT-area clear. Both DEV9 logs report an invalid LBA
at `83886080`, the exclusive sector count. The current emulator source
compares an exclusive transfer end with an inclusive maximum LBA. The
Launchstation build used in these runs contains the PSBBN download fix.
The newer Type E and RiptOPL changes have passed host checks and compilation.

- Local evidence is in the sibling `launchstation-hdd-lab-20261202` directory.
  See `logs/type-d-format.log` and `logs/newer/emulog.txt`. Its `control.py`
  checks the exact per-profile sparse file before launching DEV9.
- For an end-to-end rerun, use a separate emulator build with the LBA-range
  correction. Verify last-sector single and multi-sector reads and writes,
  plus rejection of requests starting at the exclusive sector count. Preserve
  Launchstation's tail cleanup and use disposable images for all reruns.
- While the emulator build is pending, seed sparse images on the host and
  boot them to exercise existing-drive behavior independently of the format
  wizard. For payload-writing tests, use a pinned reference manifest,
  temporary files and generated test content or locally supplied assets.
  Stage network inputs before writes. Use an isolated guest that can see only
  its test disk if a reference tool genuinely requires a block device.

## Remaining work in dependency order

| Area | Remaining implementation and acceptance |
| --- | --- |
| Shared disk compatibility | Contain every allocation within the verified APA reservation. Test plain APA, legacy A2, Berion D/E and unknown or damaged layouts, including reduced reserves and mixed 8/128 MiB extents. Verify labels and read-back without trusting the advisory word at 0xE8. Preserve in-place data and identify nonstandard variants without silently repairing them. |
| APA Jail D | Run Launchstation's existing D formatter end to end on the corrected emulator. Reopen it, confirm recovery FAT16 at 2 GiB + 4 MiB, `__.recovery`, `+OPL`, the `GAMES` exFAT volume, and repeat reads and writes across restarts. Confirm PS2 HDD Helper can restore the Launchstation gzip snapshot or negotiate its recovery file handling with Berion. Cover both minimal reserve and sufficient room for app/game entries. |
| PSBBN DP on A2 | Complete fresh install from the CosmicScale package, then boot PSBBN, enter HOSDMenu and launch an installed item. Test resume before payload publication, during payload writes, during bootstrap publication and after publication before cleanup. Run minimal and ample reserve cases. Check CosmicScale's PC tooling against a clone of the finished disk, including MBR partition 3, `OPL`, `version.txt`, restore metadata and preservation of games, apps and saves. Keep PSBBN's own online updater as the update path once installed. |
| HOSDMenu on an existing drive | Add explicit install and repair actions on validated plain APA, A2 and D. Reuse payload and read-back logic from the fresh installer. Inventory existing boot code, HOSDMenu files and alternate boot routes before writes. Stage and verify payloads before commit, preserve existing settings, back up overwritten files and bootstrap, and leave the console HDD boot flag as a separate action. Verify clean, existing, interrupted and retry cases. |
| HOSDMenu games and apps | Reuse the PSBBN runtime installer for an explicit, idempotent RiptOPL setup action and preserve existing launcher configuration. Use the bounded allocator to plan the 8 MiB entries, retaining retry and skip behavior when a launcher already exists. Verify install, display, rename, hide, removal and actual boot on A2/D. Investigate a PFS-backed PSU workflow for plain APA, which has no `ata0:/APPS` FAT/exFAT area. Validate a plain-APA content path before advertising it. |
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
