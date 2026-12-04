# Launchstation dashboard

> Maintainer reference for the current dashboard. The user-facing version of
> most of this is the documentation site (`docs-site/`, published at
> <https://nathanneurotic.github.io/Launchstation/>): Dashboard, File Browser,
> Applications, Text Editor, Launch Arguments, Controls, Settings,
> Configuration and Themes pages. Last verified against the source on 2026-10-26.

The dashboard is the only shell of this build; the classic launch-key
menu and the classic screens are gone. Underneath it still uses the proven
underlying wLaunchELF code: every launch goes through `ExecuteMainAction()`, and file
operations, the HDD tools and the exploit installer run the same logic as
before. Settings, the File Browser, the Text Editor, the HDD Manager (PSX
included), the memory card exploit installer, the information screens and
the file/folder picker are all dashboard screens, and the questions those
tools ask (yes/no, names, progress) are dashboard dialogs. Commands with no
screen of their own (start disc, OSDSYS, PS2 browser, network, power off,
reboot IOP) run behind the loading overlay.

File Browser: Confirm opens a folder, previews PNG/JPG/JPEG images, starts an ELF/KELF/VCD/ISO or opens a
text file in the Text Editor. The image viewer supports sibling-image browsing,
90-degree rotation, 1x-4x zoom, left-stick panning, fullscreen mode and a
configurable 1-60 second slideshow (R3 starts/stops it); Square selects; Triangle has copy, cut,
paste (also with new names), PSU create/extract, **Extract to…** straight
from a `.psu` file, delete, rename, new
folder, folder icon (icon.sys), size, start with arguments, title.cfg,
mount as vmc0:/vmc1: (for .bin/.vmc/.mc2/.ps2 images; mounted images
appear in the device list), the memory card *Tuna date and *Folder
dates* (memory card roots and `hdd0:/__common`: edit dates by hand or
order the saves A-Z, Z-A or the SAS way). The offered operations follow
the classic rules (nothing that writes on a disc or read-only host, no
file operations in the partition list).

To make a PSU on a PS2 memory card, copy the save **folder**, open the
destination card or a folder on it, and choose **Create PSU**. This uses
the same menu on `mc0:/` through `mc7:/`. The multitap slots appear once
their cards respond. While the FTP or SMB server is running, card polling
pauses, so a multitap plugged in meanwhile shows up after the server stops.
`mc7:/` is port 2, slot D. Choose **Paste here** to
copy the playable save folder. **Extract to…** restores a PSU directly to
a detected, formatted PS2 memory card.

Also in the File Browser menu, as in the classic browser:

* *Show*: four modes: file names, names and details (size and date-time;
  the default), game titles and details, and game titles only (the title of
  each save or PSU file; names are the fallback). The choice lasts for the
  session and is not written to a config file.
* *Sort by*: type (default: folders, executables, text files, then
  everything else by extension and name), as stored, name, game title,
  size, date-time or kind, then ascending or descending (As stored and Type have no
  direction). Folders always stay first, and HDD partition lists keep the
  drive's order.
* *Bookmarks...*: the PathPad. Jump to a bookmarked folder, bookmark the
  current one or remove one (saved in LAUNCHELF.CNF; *Lock shortcuts & bookmarks*
  under Settings > Launching locks them).
* *Go to Launchstation's folder*, *Invert selection*.
* *Use as launch arguments* on a text file: its lines become the
  arguments of the application you start next from the browser.
* The header shows the free space of memory cards and HDD partitions. The tab strip and main panes share the File Browser's left/right bounds, and the console temperature (cached sensor sample) is appended to the clock when the console has a sensor.

In file pickers (Settings, launch keys) R3 chooses the highlighted file as
a `uLE:/` path, relative to Launchstation's own folder, like the classic R3;
elsewhere R3 opens that folder.

File reads and writes (artwork, saves, library scans, folder listings)
run on a background thread, and a small indicator above the button hints
shows what is being worked on. Starting a device's drivers happens in the
foreground behind a short loading overlay, and synchronous device
initialization and IOP requests can still block on slow or failing
hardware.

## Sections

![Default theme (Crystal): floating application icons on a dark blue starfield, thin Emotion Engine lettering and a light-blue selected tab](../docs-site/static/assets/ui/theme-crystal.png)

The five top-level tabs are **HOME, GAMES, FILES, TOOLS, SETTINGS**. Unlike the
earlier modal browser shortcut, **FILES is now a full dashboard section**.
Its file list is drawn inside the ordinary dashboard frame with the section
selector, L1/R1 shoulder navigation, animated background and status bar still
visible. Entering Files does not start a second independent input/draw loop.
L1/R1 moves between adjacent tabs even when browsing a folder. On returning
to Files, the browser restores the previous folder and highlighted entry.

HOME includes both Continue and the entire application library. Use the
**Applications** shortcut in Home's **Browse & shortcuts** row to enter
the full library (Grid, List, Carousel, filters, favorites/pins and refresh).
Back returns to Home. ("APPS" elsewhere in this file means that nested
Home > Applications library.) The Home **Last folder** chip refreshes when Home
becomes active, without device-readiness probes during Files I/O. Other enabled
launch-key targets appear as chips, except **FileBrowser**, which remains
available through **Files** and its configured launch key.

Within Files, **Back** moves to the parent folder. Back from the device
root returns to Home, but Files remains available as a regular tab. The file
operations, browse/view/sort modes, copy/paste, VMC backup operations and
PathPad features remain in the same browser. The directory reader keeps its
USB/PAD serialization across all tabs (including reads started before a tab switch) and invalidates in-flight results when switching tabs.

**MISC commands** (the classic built-in commands) open as a popup menu from
**Tools > Storage > MISC commands** and also appear as a **Built-in
commands** entry at the end of the Files device root and under
**Settings > Built-in commands**. Other launch actions that request an
independent File Browser still use the modal implementation of the same
native browser; the original classic `getFilePath()` browser code remains in
the source but no dashboard entry point opens it.

| Tab | Contents |
| --- | --- |
| HOME | Continue carousel, full Applications library shortcut, Last folder, optional launch-key shortcuts. |
| GAMES | PS2 ISOs from the OPL `DVD` and `CD` folders of running Neutrino devices, with OPL cover art; OK starts Neutrino with the saved per-game options. |
| FILES | Native File Browser as an actual tab, with shared header and L1/R1 navigation. |
| TOOLS | MISC commands, storage/device utilities, application and disc launch helpers, information and power commands. |
| SETTINGS | Appearance, Home & applications, Sound, Input, Launching, Storage & devices, Network and System; unchanged save/discard behavior. |

Startup can now select any of the five tabs, including Files and Games. Older startup
values pointing to the separate Apps page still open Home, and the old
Devices page points to Files; no app metadata or favorites are rewritten.

On HOME, a small console label uses the ROM region already read at boot. It
does not probe hardware while drawing. **Tools > System information**
opens the System information sheet; that explicit action may query CDVD for
the exact console model. Once read, the model is cached for the small label.
Until then it shows PS2 or PSX and the available ROM region rather than
guessing a model. (The separate DEVICES grid no longer exists as a tab; its
device list is the Files root.)

## Dashboard top-edge flicker / tearing

The classic wLE GS renderer uses a single framebuffer. This is suitable for
mostly static screens but causes horizontal tear bands when the animated
dashboard draws into the same image being scanned by the TV. The earlier
header-selector smoothing removed a high-frequency highlight animation but
did not fix that scanout race.

Launchstation now enables **gsKit double buffering when the dashboard starts**,
without altering the classic GS initialization routine. It renders the next
complete frame into the hidden buffer and flips buffers at VBLANK. It retains
GS screen offsets and refreshes the texture manager after the framebuffer
layout changes, including when changing the video mode. When file I/O is
running in the background, the renderer continues yielding during VBLANK but
uses exactly the same display/active-buffer progression as gsKit's standard
double-buffer flip. Standard and DS34 builds use the same path.

Trade-off: the second frame consumes approximately 1.1 MiB (NTSC/480p)
or 1.25 MiB (PAL) of the PS2's 4 MiB GS VRAM, leaving less room for
cached artwork. The existing small (128px) art thumbnails and texture-manager
eviction are retained. This is a code-level anti-tearing correction; actual
console output still needs verification across video modes before concluding
that every source of interlaced display shimmer has been eliminated.

## Intermittent USB stalls (standard build)

Launchstation limits USB-startup media discovery to four spaced scans, accepting
late first and second drives without probing an absent port twenty times.
The checks use synchronous IOP filesystem RPC: a single stalled request
cannot be interrupted by the retry timer, so this is containment, **not a
proven fix for every USB hang**. A pending async memory-card poll is drained
before any deliberate IOP reset closes/reopens PADMAN, to avoid an outstanding
SIO2 request crossing a reset. This applies to the standard and DS34 build;
the user-reported failure was on the standard build, not yet on DS34.

When a controller's analog LED goes dark as the USB screen stalls, suspect
an IOP/PADMAN/SIO2 session disruption or a console USB power issue; the LED
alone does not identify which. If the issue persists, checking the same drive
on one port, the second port, and through a **powered USB hub** can help
isolate electrical loading. With two devices, compare drive combinations.
Do not unplug drives during active writes. No automatic IOP reset is attempted
as a recovery from a blocked USB filesystem RPC.

**Explicit two-drive diagnosis:** Open **Tools > Storage > USB unit
diagnostics**. **Show cached units** reads only the previous detection result
without performing USB I/O. Select **Probe logical unit 0 once** or
**Probe logical unit 1 once** to issue exactly one filesystem root-stat RPC
(after the worker and outstanding memory-card status request have finished).
A confirmation warns that the console can lock up within this synchronous
request; no timeout or automatic IOP reset can recover a wedged RPC. The
diagnostic shows which request begins before it enters the RPC and displays
its return code if it completes. It does **not** rescan both units, change
auto-start settings, reset the IOP, write to USB, or alter the cached device
list. A successful root stat alone is not a completed file-read test.

For two attached drives, first capture the cache, then probe logical unit 0
and 1 separately. Repeat with only the FAT32 drive, only the exFAT drive, both
connected but swapped between physical ports, and (when available) through a
powered USB hub. Record the last on-screen probe path, whether the clock
freezes, whether the controller's analog light stays on, and which drive
was plugged into which *physical* port. **usb0/usb1 are logical enumeration
units, not guaranteed physical port numbers.** On a frozen screen, power-cycle
safely rather than unplugging a drive during an active transfer.

## Settings navigation

Settings opens at the overview. Confirm opens a group; Back returns to the
previous page with its selection and scroll position intact. Back at the
overview returns Home through the normal save decision. Confirm also changes a
row: choices flip or open a list, numbers open a small editor (Left/Right step,
Confirm or Back closes). Left/Right jump up/down a screen of rows, wrapping at
the ends. L2/R2 jump to the first/last row. Beside the title, a sub-page shows the pages it lives under.

| Group | Contents |
|-------|----------|
| Appearance | Theme preset, customization groups, screen calibration, motion, animation, panel transparency, control icon backings, theme files and resets. |
| Home & applications | Start screen (Home, Applications, Files, Tools, Settings, Launch keys), view, artwork, recent count/history and Application library (folders and refresh). |
| Sound | Interface effects, music and their separate volumes. |
| Input | Confirm button, vibration (off by default: a short pulse on cursor moves and confirmations, saved as `Dash_Vibration`), on-screen keyboard and USB keyboard (driver and map). |
| Launching | Automatic start & boot, Launch keys, shortcut/bookmark lock, disc/PS1 loaders, IOP reset and game IDs. |
| Storage & devices | MMCE backups, HDD/ATA visibility, empty slots, unavailable devices and device auto-start preferences. |
| Network | IP address, netmask, gateway, network write access, clock sync, the SMB share list and the SMB server login. |
| System | Language, memory card backup-file rules, classic screen settings, software/hardware clock, temperature units (50K and later; shown beside the header clock), configuration folder, alternate launch/tool settings save location, welcome message, Check for updates and About Launchstation. |

Unavailable dependent options remain visible with help explaining what to
enable first. Path rows open a Choose/Clear dialog. Launch-key rows open
Choose target/Edit title/Clear target; Square edits a title directly.
Square resets a highlighted theme option to its preset default (and edits the
title on launch-key rows). Every option, value and default is listed on the
site's Settings page.

Previewed changes share the existing Save/Discard session, including themes
and network addresses. Unchanged sessions and changes returned to their
original values do not prompt. Triangle's Changes menu is global to Settings;
it is not buried in a configuration group. LAUNCHELF.CNF and IPCONFIG.DAT keep
their existing save targets; System's alternate save action writes only
LAUNCHELF.CNF. Theme export writes a separate theme folder immediately.

An earlier failed automatic/bookmark save is reported separately as *save
failed*, with an explicit *Retry failed saves* action. It does not turn an
untouched visit into changes or force a leave prompt. Failed saves requested
during the current visit still keep that visit unsaved until retried or
discarded; Discard does not claim the failed write succeeded.

Clearing history and refreshing the library are immediate maintenance actions;
Discard does not undo them. Discard restores device startup preferences but
does not unload drivers that have already started.

## Controls

Animated backgrounds continue behind menus, theme previews, dialogs and
native full-screen tools. These frames share the dashboard's measured visual
clock; motion and menu easing do not assume 60 frames per second. Opening a
menu does not run dashboard input, device polling or library scans behind it.
Background motion at 0% still intentionally freezes the scene. Long blocking
operations retain the existing 100 ms visual-step limit rather than jumping
the animation forward on return.

OSD orb/clock-background phase is RTC-anchored but continues on the shared
visual clock if RTC fields stop changing or become invalid. That keeps
these effects moving with a dead/stalled console clock; it does not invent
an accurate date/time or replace the footer clock. A valid RTC tick
re-anchors the effect. Motion at 0% still holds the scene.

Confirm/cancel follow the existing `GUI_Swap_Keys` setting (Settings >
Input > Confirm button), as the classic browser did.

| Button | Action |
|--------|--------|
| D-pad / left stick | Navigate |
| Confirm (Circle or Cross) | Start / open / select |
| Cancel | Back / close |
| Triangle | Options for the focused item |
| Square | Add to / remove from Favorites |
| L1 / R1 | Previous / next section |
| L2 / R2 | Page jump |
| START | Dashboard menu from any native screen (home, refresh library, settings, reboot IOP, power off; Files is a tab); START again closes it. SELECT + START keeps the START launch key |
| SELECT | Tap: switch application view (APPS). Hold: your launch keys appear; press a button to start its application |
| L3 | Preview the next animated background and its preset colours; tiles/text/other customization and the saved theme stay unchanged |
| R3 (HOME) | Hide/show the interface to see only the animated background |

Legacy boot behaviour is kept: `Init_Delay` (default 1 s) is honoured,
a launch key held when the delay ends starts its application, and a
configured `LK_auto` path starts after the classic timeout (default 10 s)
unless a button is pressed (a countdown banner is shown). Holding SELECT
while Launchstation starts is a recovery boot: `DASHBOARD.CNF` is ignored for
that session (nothing saved is changed) and all device families are listed.
The same buttons work from a USB keyboard when it is enabled; the key map is
in `keyboard.txt`.

## Language

Settings > System > Language selects English, Spanish, French, Italian,
Polish, Portuguese, Brazilian Portuguese, German or Hungarian. Dashboard
navigation, Settings labels, common actions and copy/delete progress use the
selected language. An optional external `.LNG` file can override the same
message IDs; existing files remain compatible. Some extended help and
specialist dialogs still use English.

Filenames, application titles and descriptions, bookmarks, paths and protocol
identifiers retain their original text. `Network Host (host:)` means files
shared by a computer running the PS2Link host service over the network. It is
separate from the UDPFS server entry.

## Themes

Settings > Appearance chooses among 18 built-in theme presets (OSD Classic, PS2
Towers, Disc Error Red, System Clock and more) and opens the theme editor,
where the background, every colour, selection style, corners, font, text
size, icons, clock and app-artwork wallpaper can be changed with the
controller. Themes can be saved to and loaded from
`THEMES/<name>/theme.cfg` folders. See **[themes.md](themes.md)**.

## Application discovery

Only the configured folders are scanned (Settings > Home & applications >
Application library > Application folders). The defaults are `mc:/APPS/`,
`mc:/BOOT/`, `mass:/APPS/`, and `mass:/BOOT/`; Launchstation does not
silently scan every folder on every device. Each configured folder is searched
one sub-folder deep (`APPS/<folder>/*.ELF`). The settings screen shows the
active list and lets the user add or remove exact scan roots.

* At startup only memory cards and devices whose driver is already running
  are refreshed (Settings > Home & applications > Application library >
  Refresh at startup). Nothing else is
  initialised for the dashboard.
* *Refresh library* (APPS > Triangle, START menu or Settings) scans every
  folder, starting the drivers it needs first; the search itself runs in
  the background while you keep using the dashboard.
* Results are cached in `DASHLIB.CNF` and shown instantly next boot.
  Apps that disappeared (device removed) stay usable as shortcuts and fail
  with a friendly message instead of a crash.

## Metadata (optional)

Plain `key = value` text; every key is optional; `#` starts a comment.

* `<dir>/<ELFNAME>.cfg` (e.g. `OPNPS2LD.cfg` next to `OPNPS2LD.ELF`)
* `<dir>/title.cfg` in OPL application format (`title=`, `boot=`); applied
  only when `boot=` matches the ELF

```
title = Open PS2 Loader
description = Game loader for USB, HDD, SMB and MX4SIO.
author = ifcaro & contributors
version = 1.2.0
category = Loader
cover = cover.png          # relative to the ELF folder, or a full path
arg = -some-option         # one argument per line, repeatable
pinned = 1                 # show on HOME
```

Arguments: a classic `<ELFNAME>.arg` sidecar always wins; metadata `arg`
lines are used only when no `.arg` exists. *Start with arguments...* uses
the Text Editor's "Launch with args" flow. APPS > Triangle > *Edit metadata*
opens the OPL-format `title.cfg` in the ELF's folder in the Text Editor,
creating a starter (`title=`, `boot=`) if there is none. An existing
`<ELFNAME>.cfg` is still read, but no second file is created.

## Artwork (optional)

First match wins; nothing is required.

1. `cover =` from the metadata
2. `<dir>/<ELFNAME>.ELF_COV.png` (OPL naming, e.g. `OPNPS2LD.ELF_COV.png`)
3. `<dir>/<ELFNAME>_COV.png`, `<dir>/<ELFNAME>.png`
4. `<dir>/cover.png`, `<dir>/icon.png` (only for per-app folders)
5. `<dir>/<ELFNAME>_ICO.png`
6. `<device>/ART/<ELFNAME>.ELF_COV.png`, `<device>/ART/<ELFNAME>_COV.png`
   (OPL ART folder; `hdd0:/+OPL/ART/` on the internal HDD)
7. `<dashboard folder>/ART/` with the same names
8. the theme's default application icon (a PS2-style program tile with a
   device badge; a theme may use its own PNG, or the device icon or the
   old initials tile instead, see [themes.md](themes.md#icons))

Any PNG size up to 2048x2048 / 1.5 MB is accepted and box-filtered down to
at most 128x128 while decoding. Artwork on a device whose driver is not
running is looked up later, when that device is opened.

## Files written by the dashboard

Next to LAUNCHELF.CNF when it was loaded from a writable device, otherwise
beside the ELF or in `mc0:/SYS-CONF/`: `DASHBOARD.CNF` (settings, scan folders),
`DASHAPPS.CNF` (favorites, pins, recents), `DASHLIB.CNF` (library cache).
The active theme is part of DASHBOARD.CNF (`Theme_*` keys); saved themes
go to `THEMES/<name>/theme.cfg`, only when you choose
*Export theme to folder* — in the ELF's own folder when writable, else the
dashboard folder (see [themes.md](themes.md#theme-folders-user-created-themes)).
LAUNCHELF.CNF itself is never modified behind your
back.

## Interface sounds

The dashboard plays short sound effects through the PS2BUILD SDK `audio`
driver (via the `audsrv-compat` client): cursor moves, confirm/cancel in dialogs, section switches,
toasts, the startup boot sound, and device connect/disconnect. There is one
built-in set, original tones synthesized by `scripts/gen_sfx.py` (not Sony
samples) and embedded in the ELF, so no files are needed at runtime.

Settings > Sound has *Interface sounds* (the UI effects) and
*Background music* (the music track), each with its own volume
(`Dash_Sound` / `Dash_SoundVolume` / `Dash_BGM` / `Dash_BGMVolume` in
DASHBOARD.CNF, all on at 80% by default). The two switches are independent;
turning off interface effects keeps enabled music playing. When the audio driver cannot
start, everything stays silent — the dashboard works normally without
sound (a toast says why).

### Custom sounds

*Custom sounds* (`Dash_CustomSounds`, off by default) replaces built-in effects
with your own files. Put them in the folder Launchstation runs from, the same
folder as `BGM.ADP`, with these exact names (upper case):

| File | Plays on |
|---|---|
| `CURSOR.ADP` | cursor moves |
| `CONFIRM.ADP` | confirm |
| `CANCEL.ADP` | cancel / back |
| `TRANSITION.ADP` | L1/R1 section switch |
| `MESSAGE.ADP` | notifications (toasts) |
| `BOOT.ADP` | startup |
| `CONNECT.ADP` | a device is plugged in |
| `DISCONNECT.ADP` | a device is removed |

Each file must be a mono PS-ADPCM file with the 16-byte `APCM` header that
ps2sdk's `adpenc` writes (encode without looping: a looping file is refused), made of whole 16-byte
blocks, at most 256 KB, with a valid SPU2 pitch. A file that is missing, too
big or in another format (Ogg/WAV/MP3 renamed to `.ADP`) keeps the built-in
effect, so you can replace only some of them. Effects and music share the
2 MB of SPU2 sound memory: keep effects short, or the music may not fit.
Files are read only from an already running boot device; until it runs the
built-in effects play. They are read when sound starts and when the setting
is switched on, so after changing a file switch *Custom sounds* off and on.
The old `Dash_SoundTheme` setting (Classic/PS2) is gone; a saved value is
ignored.

## MMCE backup status reliability

The MMCE management page distinguishes an unreadable card source from an empty
one. **MMCE unavailable** means neither card unit could be scanned successfully;
**No cards** appears only after at least one reachable unit was scanned and no
card images or scan errors were found. An unavailable status does not establish
that the adapter's cards have been removed or erased. Retry after checking the
device and driver settings. Pending counts and scan errors remain separate.

## Recovering local MMCE backup images

From **Settings > Storage & devices > MMCE backups**, choose **Recover saved
card image...** to open the local `WLE-MMCE-Backups` history picker. Choose
a complete `.mcd` or PCSX2 `.ps2` snapshot, then a writable USB/HDD folder.
The same recovery engine is also available from the File Browser's
**Recover as new .mcd...** action on a selected snapshot.

To back up one particular card without scanning every MMCE image, browse to
its `.mcd` file under `mmce0:/MemoryCards` or `mmce1:/MemoryCards`
and choose **Back up selected MMCE card to history...**. The selected card
is validated, its verified history is stored on USB/HDD and unchanged card
images are not duplicated. This action never overwrites or activates cards.

The File Browser options for a PS2 memory-card `.mcd` or PCSX2 `.ps2`
include **Recover as new .mcd...**. It validates the complete card geometry
before writing, converts PCSX2 spare/ECC pages when needed, and compares the
new image to the source after writing. It uses a unique `RECOVER-###.mcd.PART`
temporary name and only publishes the matching `.mcd` after verification.
A failed or interrupted recovery does not replace an existing image.

The existing sd2psXtd firmware supports filesystem create, write and read;
rename may be unsupported or fail on some adapter configurations (as also
observed by SD2Cloud). Launchstation first attempts rename when publishing a
new image in the inactive holding folder, then falls back to a separate,
read-back-verified copy **only if no final image exists and the stage remains**.
Neither method replaces a selectable card. It does **not** provide a safe
transaction for replacing an actively emulated card. No adapter firmware changes are needed for the
supported non-destructive workflow.

To store a recovered card image **on the adapter itself**, first place the
verified `.mcd` or `.ps2` backup on USB/HDD (including cloud recovery files).
In **File Browser**, highlight the file and choose **Store NEW snapshot on
MMCE...**, then choose `mmce0:` or `mmce1:`. Launchstation creates
`mmceN:/WLE-Recovered/RECOVER-###.mcd.PART`, verifies its contents,
and publishes a new `RECOVER-###.mcd` in that folder. Interrupted `.PART`
files and existing outputs are not reused. The holding area is intentionally
**outside** `MemoryCards/PS2`, `BOOT`, GameID or named card directories;
the adapter will **not** automatically select or mount it as a game card.
The user must explicitly install or organize that image later, with card
emulation safely inactive. Never overwrite a currently emulated card.

**New numbered card installation:** Highlight a valid local `.mcd`/`.ps2` or a
completed `mmceN:/WLE-Recovered` image in File Browser and choose **Install as
NEW selectable MMCE card...**. Select the adapter unit; Launchstation scans
`MemoryCards/PS2` for an entirely unused numeric `CardN` directory, creates
`CardN/CardN-1.mcd.PART`, verifies the data and publishes `CardN-1.mcd`.
It does not request a card switch or replace any existing numbered, GameID,
BootCard, or named card. If rename is unsupported, a new-file verified copy
may be used; power loss during that copy can leave a partial selectable-name
file in the newly allocated directory. Never select a failed or interrupted
install until the new directory has been inspected and cleaned up. This is
not an atomic power-loss-safe card publication guarantee. Original cards
and source snapshots remain untouched. On firmware configurations that return
success when an existing directory is passed to mkdir, Launchstation additionally
checks the candidate folder's contents and refuses an occupied directory.
New MMCE stage and final outputs are opened with exclusive creation so a
late-arriving existing file cannot be truncated; if another process claims the
name, installation fails without replacing it.

The USB/HDD recovery action remains unchanged. Direct overwrite of an
existing MMCE backing image is still unavailable; that is distinct from
copying a **new** snapshot to inactive MMCE storage. The standard upstream
firmware remains unmodified, and Google Drive downloads still produce
verified local images before the optional MMCE storage step.

## Optional background music

Music is no longer embedded in the ELF. Installable ZIP/PSU packages now
include `BGM.ADP` beside the ELF automatically. For an ELF-only installation,
you can add the optional `BGM.ADP` beside the ELF, for example:

```text
usb0:/BOOT/BOOT.ELF
usb0:/BOOT/BGM.ADP
```

Local builders can copy `res/music.sad` unchanged as `BGM.ADP`. It is a
mono PS-ADPCM file with the `APCM` header produced by ps2sdk's `adpenc`,
not an Ogg/WAV/MP3 file renamed to `.ADP`. Custom tracks must be at most
1 MiB, have a 16-byte header and complete 16-byte ADPCM blocks, and use
mono format/version 1 with a valid SPU2 pitch. Use loop-enabled encoding
for continuous music.

The file is read from the actual boot folder, not the folder of an imported
LAUNCHELF.CNF. If no boot folder is known, the existing Launchstation folder
is the fallback. Disc boots preserve the disc folder for sidecar reads
while keeping the writable memory-card configuration fallback.

Missing, malformed or unreadable music leaves the dashboard and embedded
interface effects usable. A missing/invalid sidecar is tried only once per
audio session; turn Background music off and on to retry after adding it.
The loader waits until worker IO is idle and the boot device's drivers are
already active. It never starts a storage stack just to look for music.
IOP resets discard the uploaded track; it reloads when audio and the boot
storage stack become available again. The original track is 284,656 bytes;
omitting it saves that much storage in addition to the smaller packed ELF.

## Devices and the applications filter

Driver residency alone does not mean that storage is attached. Optional
HDD/ATA, MMCE (each slot separately), MX4SIO and UDPFS cards are dimmed and
marked *Not checked yet* until a root check succeeds. Failed explicit
checks remain dimmed and hide that storage's cached applications. Checks
are user/auto-start initiated; there are no blocking root probes during
drawing. Results expire on IOP reset, but are not continuous hotplug
monitoring for these optional families: select *Check again* after changing
the attached device/server. USB and memory cards retain their existing
live discovery. Storage free-space labels use MB/GB; file sizes still use
B/KB where appropriate.

Settings > Storage & devices > Start devices automatically has an *Auto-start*
switch per device family (USB
storage, internal HDD, exFAT HDD, MMCE SD, MX4SIO, UDPFS network and, in
iLink builds, iLink / FireWire): ON
loads that device's drivers when the dashboard starts, so the device is
ready immediately and its applications are found by the startup scan
(`Dash_DevAuto` bitmask, all off by default; the boot device is always on). OFF never loads the driver
by itself — the Files device root can still start it manually, and drivers
already loaded stay loaded until the next IOP reboot. The device the ELF
booted from is always on (its driver is already running) and cannot be
switched off.

On APPS, the *Show* choice (Triangle menu) filters the list — All,
**Favorites** (favorites and pinned), Memory Cards, MASS, HDD, Other devices, All including hidden — and the choice is
remembered across restarts (`Dash_AppFilter`). *Hide from view* / *Show in view*
(application options or Triangle menu) dims an application out of every filter
except *All including hidden*; hidden paths are stored in `DASHAPPS.CNF`.

## Optional PSBBN layers (Crystal background)

With the *Crystal* background, `<dashboard folder>/THEME/background.png`,
`stars1.png`, `stars2.png` are used when present (backdrop plus two
additive star layers). Build them from a PSBBN texture pack you own with:

```
python scripts/prepare_psbbn_theme.py PSBBN-Texture-PNGs.zip
```

No third-party artwork is embedded in the ELF.

## Typography

Dashboard text defaults to Roboto Regular (Copyright 2015 Google Inc., Apache
License 2.0, see `docs/licenses/Roboto-COPYRIGHT.txt`). Font choices also include
System and Emotion Engine by Pixel Sagas. Style offers Regular and Bold. Each smooth font has
three PSMT8 alpha atlases (14, 20 and 32 px em), generated on a PC by
`scripts/gen_dash_font.py`; the PS2 needs no font engine. The two Emotion
Engine styles cover the full printable ASCII/Latin-1 set used by the renderer.
Emotion Engine uses its original regular/bold faces; Roboto and System use
the existing extra stroke pass for Bold style. Themes can scale text from
90 to 115 percent and use the System bitmap font as well.

The renderer shares three smooth-font texture slots across families and
releases old VRAM mappings when switching families or Emotion Engine styles. See [font-generation.md](font-generation.md)
for regeneration commands, source checksums, license notices and memory sizes.

## Memory and VRAM budget

* Framebuffer: double buffered CT32 while the dashboard is active (see
  "Dashboard top-edge flicker / tearing" above); the classic single-buffer
  initialisation is untouched.
* Dashboard font atlases ~215 KB, bitmap-font atlas 512x340 PSMT8 (~170 KB,
  only with the *System* font), icon atlas 512x408 PSMT8 (~204 KB),
  five tiny CT32 helper textures. All textures are owned by gsKit's texture
  manager (inline uploads, LRU eviction) above the framebuffer.
* Artwork: at most 40 thumbnails (<= 64 KB each) in EE RAM; one probe or
  one decode per frame, only after the pad has been idle ~110 ms (focused
  item) or ~260 ms (neighbours). Slots drawn in the current or previous
  frame are never evicted.
* Library: 512 entries x ~850 bytes. Scans temporarily allocate one
  FileBrowser listing buffer (~800 KB) and free it afterwards.
* Themes: the theme itself is ~700 bytes. Theme images (wallpaper decoded
  into a 640x512 box, at most 1.25 MiB; default app icon <= 64 KB; PSBBN
  layers) share 8 slots and are loaded once on first use. The Brushed background builds one 32 KB texture on
  first use; every other background is pure geometry. Listing theme
  folders temporarily allocates one FileBrowser listing buffer.

## Developer aid

Defining `DASH_AUTOTEST` (add it to the `wLaunchELF` target's `defines` in
ps2.yaml) replays the timed button script in `include/dash_autotest.h` and
seeds a sample library, so every screen can be exercised in an emulator.
`DASH_THEME_TOUR` shows every theme preset for five seconds. Never ship
such builds.


## File Browser metadata and sorting

Detailed rows keep full date/time precision, including seconds. Size and
date-time are laid out as independent columns so the timestamp does not have
to be shortened to fit. The dashboard browser can sort by type, as stored, name, game
title, size, date-time, or kind; all but type and as stored also take
ascending or descending order. Folders remain grouped first for predictable
navigation.

Demand-loaded storage such as the internal APA HDD and iLink/FireWire is
selectable while its state is `Not checked`. Opening it runs the existing
lazy loader/probe. Only a device that was explicitly checked and found absent
is skipped by navigation.

### Video mode confirmation

Changing **Settings > Screen calibration > Video mode** previews the new mode
and asks **Keep this video mode?**. Select Keep within 10 seconds to accept it.
Revert is selected initially; Cancel or timeout restores the previous mode and
screen offsets. Saving Settings is still required to persist an accepted mode.

Sound effects retry only voices 0–22 when their preferred voice is busy; voice
23 remains reserved for background music. These changes adapt [saildot4k](https://github.com/saildot4k)'s
Launchstation fixes. Console display resync and audio behavior require hardware
validation.

### Text entry and list scrolling

Hold Type or Delete to repeat text edits in the on-screen keyboard and editor.
Caps, Done, Cancel and ordinary menu actions still require a fresh press. A
screen change clears repeat until the button is released and pressed again.

Rename, New folder and the editor's Save As use filename prompts showing the
destination directory. Filename-invalid characters are dimmed and cannot be
entered with the controller or USB keyboard. Empty names, dot entries, and names
ending in a dot or space cannot be submitted. Free-form text prompts retain
punctuation. Device-specific name limits still apply when writing.

Lists keep selection near the upper middle of the viewport and clamp at the
start and end. Applications, Files, Tools, Settings, HDD Manager, modal lists,
date fields and path pickers use the same scrolling rule. Adapted from
[saildot4k](https://github.com/saildot4k)'s input and scrolling work; console validation remains pending.

The larger save-management follow-ups are tracked in
[issue #232](https://github.com/NathanNeurotic/Launchstation/issues/232).
