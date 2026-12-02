//--------------------------------------------------------------
//File name:   dash_devices.c
//Device model for the dashboard DEVICES / FILES screens.
//
//Only information wLaunchELF already has is shown; nothing here loads an
//IOP driver on its own. Devices whose driver is not running yet are listed
//as "not checked" and are only probed (through the regular lazy loaders in
//init.c) when the user explicitly selects them. Memory card presence/free
//space comes from the FileBrowser's asynchronous root poller, disc state
//from the classic uLE_cdStop() tracking.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "filer_size_cache.h"
#include "dash_sound.h"
#include "init.h"
#include <delaythread.h>
#ifdef MMCE
#include "../iop/mmceman/include/mmce_cmds.h"
#endif

extern int cdmode;
extern int vmcMounted[2];

/* Driver residency does not establish that a card, disk or server exists.
 * Cache explicit root checks; never do blocking device IO from drawing. */
enum { PROBE_HDD, PROBE_HDD1, PROBE_ATA, PROBE_ATA1, PROBE_PCCF, PROBE_MX4SIO, PROBE_ILINK, PROBE_MMCE0, PROBE_MMCE1, PROBE_UDPFS, PROBE_SMB, PROBE_SMB1, PROBE_NFS };
static u32 probe_checked, probe_present;
static unsigned int probe_reset_generation = (unsigned int)-1;
/* First four probe indices are HDD0, HDD1, ATA0, ATA1. */
static unsigned int disk_probe_revisions[4];

/* Each probe is a synchronous IOP RPC that may never return for a
 * wedged/missing USB slot. Bounded retries limit repeated exposure; the
 * wall-clock backoff is NOT an RPC timeout. */
#define DASH_USB_PROBE_ATTEMPTS 4
#define DASH_USB_PROBE_DELAY_US 600000

static int probeIndex(const char *mount)
{
	if (!strncmp(mount, "hdd0:", 5)) return PROBE_HDD;
	if (!strncmp(mount, "hdd1:", 5)) return PROBE_HDD1;
	if (!strncmp(mount, "ata0:", 5) || !strncmp(mount, "ata:", 4)) return PROBE_ATA;
	if (!strncmp(mount, "ata1:", 5)) return PROBE_ATA1;
	if (isPcCardCfPath(mount)) return PROBE_PCCF;
	if (!strncmp(mount, "mx4sio", 6)) return PROBE_MX4SIO;
	if (!strncmp(mount, "ilink", 5)) return PROBE_ILINK;
	if (!strncmp(mount, "mmce", 4)) return mount[4] == '1' ? PROBE_MMCE1 : PROBE_MMCE0;
	if (!strncmp(mount, "udpfs:", 6)) return PROBE_UDPFS;
#ifdef SMB
	if (smbPathKind(mount) == SMB_PATH_V1) return PROBE_SMB1;
	if (smbPathKind(mount) == SMB_PATH_V2) return PROBE_SMB;
	if (smbPathKind(mount) == SMB_PATH_NFS) return PROBE_NFS;
#endif
	return -1;
}

static void syncProbeSession(void)
{
	if (probe_reset_generation != getIopResetGeneration()) {
		probe_checked = probe_present = 0;
		memset(disk_probe_revisions, 0, sizeof(disk_probe_revisions));
		probe_reset_generation = getIopResetGeneration();
	}
}

static void recordProbe(const char *mount, int ok)
{
	int i = probeIndex(mount);
	syncProbeSession();
	if (i < 0) return;
	probe_checked |= 1u << i;
	if (i <= PROBE_ATA1)
		disk_probe_revisions[i]++;
	if (ok) probe_present |= 1u << i;
	else probe_present &= ~(1u << i);
}

/* Snapshot on the UI thread before the worker begins; successful reads cannot
 * supersede a newer probe of the same unit, even in the same IOP session. */
void dashDevicesSnapshotDiskProbes(unsigned int revisions[4])
{
	syncProbeSession();
	memcpy(revisions, disk_probe_revisions, sizeof(disk_probe_revisions));
}

/* Reconcile worker read evidence on the UI thread, never from the worker.
 * An IOP reset or subsequent per-unit probe invalidates older evidence. */
void dashDevicesConfirmScannedDisks(unsigned int units, unsigned int generation,
                                    const unsigned int revisions[4])
{
	if (generation != getIopResetGeneration())
		return;
	syncProbeSession();
	if ((units & DASH_SCANNED_HDD0) && disk_probe_revisions[PROBE_HDD] == revisions[PROBE_HDD])
		recordProbe("hdd0:", 1);
	if ((units & DASH_SCANNED_HDD1) && disk_probe_revisions[PROBE_HDD1] == revisions[PROBE_HDD1])
		recordProbe("hdd1:", 1);
#ifdef EXFAT
	if ((units & DASH_SCANNED_ATA0) && disk_probe_revisions[PROBE_ATA] == revisions[PROBE_ATA])
		recordProbe("ata0:", 1);
	if ((units & DASH_SCANNED_ATA1) && disk_probe_revisions[PROBE_ATA1] == revisions[PROBE_ATA1])
		recordProbe("ata1:", 1);
#endif
}

static int storageState(const char *mount)
{
	int i = probeIndex(mount);
	syncProbeSession();
	if (i >= 0 && (probe_checked & (1u << i))) {
		if (!(probe_present & (1u << i))) return DASH_DEV_ABSENT;
#ifdef SMB
		if (i == PROBE_SMB) {
			int has_v2 = smbSharesConnectedCount(SMB_PATH_V2) > 0 && isSmbDriverLoaded(SMB_PATH_V2);
			int has_v1 = smbSharesConnectedCount(SMB_PATH_V1) > 0 && isSmbDriverLoaded(SMB_PATH_V1);
			return (has_v2 || has_v1) ? DASH_DEV_READY : DASH_DEV_PROBE;
		}
		if (i == PROBE_SMB1)
			return (smbSharesConnectedCount(SMB_PATH_V1) > 0 && isSmbDriverLoaded(SMB_PATH_V1))
			       ? DASH_DEV_READY : DASH_DEV_PROBE;
		if (i == PROBE_NFS)
			return (smbSharesConnectedCount(SMB_PATH_NFS) > 0 && isSmbDriverLoaded(SMB_PATH_NFS))
			       ? DASH_DEV_READY : DASH_DEV_PROBE;
#endif
		if (isPathDeviceStackLoaded(mount)) return DASH_DEV_READY;
	}
	return DASH_DEV_PROBE;
}

/* Device-presence snapshot for connect/disconnect sounds.
 *
 * Mount discovery is asynchronous: MC/USB state can continue changing for a
 * short time after the dashboard starts. A single silent first poll is not
 * enough because a boot-mounted device that appears on the second/third poll
 * would look exactly like a real hotplug. Keep hotplug sounds disarmed until
 * the snapshot has stayed unchanged for a settling period; all boot-time
 * mount transitions are folded into the baseline silently. */
#define DEV_HOTPLUG_SETTLE_MS 2000

/* A second USB stick can enumerate after the boot probe's short acceptance
 * window. While fewer than two USB units are mounted, let the worker refresh
 * the cached drive mask (paced, non-blocking) every 500 ms until the hotplug
 * baseline is armed. After that, check once each time the Devices list is
 * opened (dashDevicesRequestUsbRecheck), and never on a timer: a stick that
 * mounts late, or one that was pulled out, shows the next time the list is
 * opened, whatever the number of sticks. A change made while the list stays
 * open waits for that, and an idle dashboard does no USB I/O. */
#define DEV_USB_RESCAN_MS 500
static u64 usb_rescan_next;
static int usb_rescan_changed;
static int usb_recheck_requested;

void dashDevicesRequestUsbRecheck(void)
{
	usb_recheck_requested = 1;
}

static void usbMaskRescanJob(void *arg)
{
	int before = filerUsbDriveMask();
	(void)arg;
	filerUsbRefreshDriveMask();
	usb_rescan_changed = filerUsbDriveMask() != before;
}

static void usbMaskRescanDone(void *arg)
{
	(void)arg;
	if (usb_rescan_changed)
		dashBrowserRefreshRoot();
}
static u32 dev_snapshot = 0xFFFFFFFFu;
static u64 dev_snapshot_changed_ms;
static int dev_hotplug_armed;

void dashDevicesInit(void)
{
	dev_snapshot = 0xFFFFFFFFu;
	dev_snapshot_changed_ms = Timer();
	dev_hotplug_armed = 0;
	syncProbeSession();
	/* The executing ELF is evidence for its own boot storage, even before a
	 * manual check. Use the boot directory, not a SYS-CONF fallback directory. */
	if (LaunchElfBootDir[0] && isPathDeviceStackLoaded(LaunchElfBootDir))
		recordProbe(LaunchElfBootDir, 1);
}

/* Re-arm the silent baseline (used when the dash (re)starts, so devices that
 * are already attached - the boot device, memory cards - never play
 * connect sounds; only later hot-plug/unplug events do). */
void dashDevicesResetBaseline(void)
{
	dev_snapshot = 0xFFFFFFFFu;
	dev_snapshot_changed_ms = Timer();
	dev_hotplug_armed = 0;
	usb_rescan_next = 0;
}

void dashDevicesPoll(void)
{
	u32 now = 0;
	int i, view_changed = 0;

	pollRootMemoryCardDevices();
	for (i = 0; i < MC_UNITS; i++)
		if (filerRootMcPresent(i, NULL, NULL) > 0)
			now |= 1u << i;
	if (filerUsbDriversLoaded()) {
		int m = filerUsbDriveMask();
		for (i = 0; i < 10; i++)
			if (m & (1 << i))
				now |= 1u << (MC_UNITS + i);
	}
	if (dev_snapshot != 0xFFFFFFFFu && now != dev_snapshot) {
		u32 changed = now ^ dev_snapshot;
		char root[12];
		for (i = 0; i < MC_UNITS + 10; i++)
			if (changed & (1u << i)) {
				snprintf(root, sizeof(root), i < MC_UNITS ? "mc%d:/" : "usb%d:/",
				         i < MC_UNITS ? i : i - MC_UNITS);
				filerSizeCacheInvalidate(root);
			}
	}
	if (!dev_hotplug_armed) {
		u64 ms = Timer();

		/* Boot mounts and post-IOP-reset rediscovery are baseline changes, not
		 * user hotplugs. Any change restarts the quiet settling timer. */
		if (dev_snapshot == 0xFFFFFFFFu || now != dev_snapshot) {
			/* The first poll also refreshes the cache-backed UI: USB/MC mount
			 * state may finish populating just after DASHLIB.CNF was loaded. */
			view_changed = 1;
			dev_snapshot = now;
			dev_snapshot_changed_ms = ms;
		} else if (ms - dev_snapshot_changed_ms >= DEV_HOTPLUG_SETTLE_MS) {
			/* From this point onward, changes are genuine runtime hotplug events. */
			dev_hotplug_armed = 1;
		}
	} else if (now != dev_snapshot) {
		if (now & ~dev_snapshot)
			dashSoundPlay(DASH_SND_CONNECT);
		if (dev_snapshot & ~now)
			dashSoundPlay(DASH_SND_DISCONNECT);
		dev_snapshot = now;
		view_changed = 1;
	}
	if ((usb_recheck_requested || (!dev_hotplug_armed && (filerUsbDriveMask() & 3) != 3)) &&
	    filerUsbDriversLoaded() && Timer() >= usb_rescan_next &&
	    !dashWorkerQueued(DASH_JOB_DEVICE)) {
		usb_rescan_next = Timer() + DEV_USB_RESCAN_MS;
		if (dashWorkerSubmit("usb rescan", DASH_JOB_DEVICE, usbMaskRescanJob, usbMaskRescanDone, NULL) > 0)
			usb_recheck_requested = 0; /* a full queue keeps the request for the next try */
	}
	if (view_changed)
		dashAppsRebuildView();
}

int dashMcPresent(int port)
{
	return filerRootMcPresent(port, NULL, NULL) > 0;
}

/* True only when the storage backing an application path is currently
 * usable. The library cache deliberately survives device disconnects, so UI
 * code must use this before exposing a cached application. This check never
 * loads a driver: an inactive device stays inactive and its apps stay hidden. */
int dashDevicePathReady(const char *path)
{
	int mask;

	if (path == NULL || path[0] == '\0')
		return 0;

	/* Memory-card services are always loaded, so test actual card presence. */
	if (mcPathUnit(path) >= 0)
		return filerRootMcPresent(mcPathUnit(path), NULL, NULL) > 0;
	if (!strncmp(path, "mc:", 3))
		return filerRootMcPresent(0, NULL, NULL) > 0 ||
		       filerRootMcPresent(1, NULL, NULL) > 0;

#ifdef EXFAT
	/* Numbered massN: is the shared BDM namespace (USB, ATA, MX4SIO,
	 * iLink), not a USB drive ID. Its transport must not be inferred
	 * from the spelling of the path. A subsequent open checks the medium. */
	if (!strncmp(path, "mass", 4) && path[4] >= '0' && path[4] <= '9' && path[5] == ':')
		return isPathDeviceStackLoaded(path);
#endif
	/* USB's driver can remain resident with no drive inserted, so require a
	 * mounted unit as well. "mass:" is the legacy alias for USB storage. */
	if (!strncmp(path, "mass", 4) || !strncmp(path, "usb", 3)) {
		if (!isUsbMassStackLoaded())
			return 0;
		mask = filerUsbDriveMask();
		if (!strncmp(path, "usb", 3) && path[3] >= '0' && path[3] <= '9' && path[4] == ':')
			return (mask & (1 << (path[3] - '0'))) != 0;
		return mask != 0;
	}

	/* A VMC path is valid only while that image is actually mounted. */
	if (!strncmp(path, "vmc0:", 5))
		return vmcMounted[0] != 0;
	if (!strncmp(path, "vmc1:", 5))
		return vmcMounted[1] != 0;

	/* Do not show disc-backed cached entries when the tray is empty. */
	if (!strncmp(path, "cdfs:", 5) || !strncmp(path, "cdrom", 5))
		return cdmode > 0 && uLE_cdmode != SCECdNODISC;

	/* ROM is intrinsic storage. All other supported dashboard storage families
	 * (HDD, ATA/exFAT, MMCE, MX4SIO, UDPFS) are ready only when their existing
	 * IOP stack is active. isPathDeviceStackLoaded() has no side effects. */
	if (!strncmp(path, "rom", 3))
		return 1;
	if (isPcCardCfPath(path))
		return storageState(path) != DASH_DEV_ABSENT &&
		       isPathDeviceStackLoaded(path) && isPcCardCfOnline();
	/* A failed explicit check must also hide cached apps from that storage. */
	if (storageState(path) == DASH_DEV_ABSENT)
		return 0;
	return isPathDeviceStackLoaded(path);
}

const char *dashDiscStatus(void)
{
	switch (uLE_cdmode) {
		case SCECdNODISC:
			return "No disc";
		case SCECdDETCT:
		case SCECdDETCTCD:
		case SCECdDETCTDVDS:
		case SCECdDETCTDVDD:
			return "Reading disc...";
		case SCECdPSCD:
		case SCECdPSCDDA:
			return "PlayStation disc";
		case SCECdPS2CD:
		case SCECdPS2CDDA:
			return "PlayStation 2 CD";
		case SCECdPS2DVD:
			return "PlayStation 2 DVD";
		case SCECdESRDVD_0:
		case SCECdESRDVD_1:
			return "ESR disc";
		case SCECdCDDA:
			return "Audio CD";
		case SCECdDVDV:
			return "DVD Video";
		case SCECdIllegalMedia:
			return "Unsupported disc";
		default:
			return (cdmode > 0) ? "Disc inserted" : "No disc";
	}
}

static DashDevice *add(DashDevice *out, int *n, int max, int icon, int state,
                       const char *name, const char *mount, const char *browse,
                       const char *status)
{
	DashDevice *d;

	if (*n >= max)
		return NULL;
	d = &out[(*n)++];
	memset(d, 0, sizeof(*d));
	d->icon = icon;
	d->state = state;
	d->fill = -1.0f;
	/* "What it is (where it is)": the device's name, then the path it opens,
	 * with USB's usbN: shown as massN:, the way the browser shows it */
	if (!strncmp(browse, "usb", 3))
		snprintf(d->name, sizeof(d->name), "%s (mass%s)", localizeDashboardText(name), browse + 3);
	else
		snprintf(d->name, sizeof(d->name), "%s (%s)", localizeDashboardText(name), browse);
	dashStrCopy(d->mount, mount, sizeof(d->mount));
	dashStrCopy(d->browse, browse, sizeof(d->browse));
	dashStrCopy(d->status, localizeDashboardText(status), sizeof(d->status));
	return d;
}

static void addStorage(DashDevice *out, int *n, int max, int icon,
                       const char *name, const char *mount, const char *browse,
                       const char *ready, const char *absent)
{
	int state = storageState(mount);
	add(out, n, max, icon, state, name, mount, browse,
	    state == DASH_DEV_READY ? ready : state == DASH_DEV_ABSENT ? absent : "Not connected");
}

/* Memory-card rows from the cached poll, without card I/O. Views that keep
 * their device list open (browser, folder picker) call it to stay current.
 * From saildot4k/Launchstation 9372a47. */
void dashDevicesRefreshMemoryCards(DashDevice *devs, int count)
{
	int i;

	for (i = 0; i < count; i++) {
		DashDevice *d = &devs[i];
		int port, type = 0, free_kb = -1, present;
		const char *status;

		if (d->icon != DI_MC || (port = mcPathUnit(d->mount)) < 0 || d->mount[4] != '\0')
			continue;
		present = filerRootMcPresent(port, &type, &free_kb);
		d->detail[0] = '\0';
		d->fill = -1.0f;
		d->state = present < 0 ? DASH_DEV_BUSY : present ? DASH_DEV_READY : DASH_DEV_ABSENT;
		if (present == -2 && MC_UNIT_PORT(port) == 1 && !isPathDeviceStackLoaded("mc1:/"))
			/* MX4SIO owns slot 2's SIO2 port; opening it resets the IOP first. */
			status = "Used by MX4SIO - open to switch";
		else if (present < 0)
			status = present == -2 ? "Not responding - open to retry" : "Checking...";
		else if (!present)
			status = "Slot empty";
		else {
			status = type == 1 ? "PS1 memory card" : "PS2 memory card";
			if (free_kb >= 0) {
				if (type == 2 && free_kb <= 8 * 1024) {
					snprintf(d->detail, sizeof(d->detail), "%.2f MB free of 8 MB", free_kb / 1024.0f);
					d->fill = 1.0f - free_kb / 8192.0f;
				} else
					snprintf(d->detail, sizeof(d->detail), "%.2f MB free", free_kb / 1024.0f);
			}
		}
		dashStrCopy(d->status, localizeDashboardText(status), sizeof(d->status));
	}
}

/* Nonzero when the multitap rows in devs no longer match the cards that
 * answer behind a multitap: the list needs rebuilding. Cached, no I/O. */
int dashDevicesMultitapChanged(const DashDevice *devs, int count)
{
	int i, unit, listed = 0, present = 0;

	for (i = 0; i < count; i++)
		if (devs[i].icon == DI_MC && (unit = mcPathUnit(devs[i].mount)) > 1 && devs[i].mount[4] == '\0')
			listed |= 1 << unit;
	for (unit = 2; unit < MC_UNITS; unit++)
		if (filerRootMcPresent(unit, NULL, NULL) == 1)
			present |= 1 << unit;
	return listed != present;
}

#ifdef SMB
static const char *smbProtocolLabel(void)
{
	int v1 = smbSharesConnectedCount(SMB_PATH_V1) > 0;
	int v2 = smbSharesConnectedCount(SMB_PATH_V2) > 0;

	if (v1 && v2) return "SMB1 + SMB2/3 Enabled";
	if (v1) return "SMB1 Enabled";
	if (v2) return "SMB2/3 Enabled";
	return "No SMB Enabled";
}

static void smbProtocolStatus(DashDevice *d)
{
	if (d->state == DASH_DEV_PROBE || d->state == DASH_DEV_READY)
		dashStrCopy(d->status, smbProtocolLabel(), sizeof(d->status));
}
#endif

int dashDevicesList(DashDevice *out, int max)
{
	int n = 0, port, i;
	DashDevice *d;

	/* Picks up a multitap plugged in since the last list. */
	mcMultitapRefresh();
	for (port = 0; port < MC_UNITS; port++) {
		char name[32], mount[8], browse[8];

		/* PS2 port 0 is mc0 (physical slot 1); port 1 is mc1 (slot 2).
		 * Keep the label and actual filesystem mount tied to the same port.
		 * Behind a multitap, mc2-mc7 are its slots B-D:
		 * "Multitap Memory Card Slot 1-B (mc2:/)". The port's own unit
		 * keeps its plain name with or without a multitap. */
		if (!mcUnitAvailable(port))
			continue;
		/* A multitap slot is listed only once a card answers in it, so
		 * an empty multitap (or a false detection) adds no rows. */
		if (MC_UNIT_SLOT(port) != 0 && filerRootMcPresent(port, NULL, NULL) != 1)
			continue;
		if (MC_UNIT_SLOT(port) == 0)
			snprintf(name, sizeof(name), "Memory Card Slot %d", port + 1);
		else
			snprintf(name, sizeof(name), "Multitap Memory Card Slot %d-%c", MC_UNIT_PORT(port) + 1, 'A' + MC_UNIT_SLOT(port));
		snprintf(mount, sizeof(mount), "mc%d:", port);
		snprintf(browse, sizeof(browse), "mc%d:/", port);
		d = add(out, &n, max, DI_MC, DASH_DEV_BUSY, name, mount, browse, "Checking...");
		if (d != NULL)
			dashDevicesRefreshMemoryCards(d, 1);
	}

	if (isUsbMassStackLoaded()) {
		int mask = filerUsbDriveMask();
		if (mask == 0)
			add(out, &n, max, DI_USB, DASH_DEV_ABSENT, "USB Mass Storage Port", "usb:", "usb:/", "Connect a USB storage device");
		for (i = 0; i < 10; i++) {
			char mount[8], browse[8];
			if (!(mask & (1 << i)))
				continue;
			snprintf(mount, sizeof(mount), "usb%d:", i);
			snprintf(browse, sizeof(browse), "usb%d:/", i);
			add(out, &n, max, DI_USB, DASH_DEV_READY, "USB Mass Storage Port", mount, browse, "Ready");
		}
	} else
		add(out, &n, max, DI_USB, DASH_DEV_PROBE, "USB Mass Storage Port", "usb:", "usb:/", "Not connected");

#ifdef MMCE
	addStorage(out, &n, max, DI_MICROSD, "MMCE SD Slot 1", "mmce0:", "mmce0:/", "SD2PSX / MemCard PRO2", "No MMCE storage found");
	addStorage(out, &n, max, DI_MICROSD, "MMCE SD Slot 2", "mmce1:", "mmce1:/", "SD2PSX / MemCard PRO2", "No MMCE storage found");
#endif
#ifdef MX4SIO
	addStorage(out, &n, max, DI_MICROSD, "MX4SIO SD Slot 2", "mx4sio:", "mx4sio:/", "Ready (slot 2)", "No MX4SIO storage found");
#endif
#ifdef ILINK
	if (consoleHasIlink())
		addStorage(out, &n, max, DI_HDD, "FireWire iLink Port", "ilink:", "ilink:/", "IEEE1394 storage ready", "No iLink storage found");
#endif

	if (filerShowHddUnit(0) && !console_is_PSX) {
		addStorage(out, &n, max, DI_HDD, "Internal APA HDD", "hdd0:", "hdd0:/", "APA partitions", "No browsable APA storage found");
	}
	if (filerShowHddUnit(1) && !console_is_PSX) {
		addStorage(out, &n, max, DI_HDD, "Internal APA HDD 2", "hdd1:", "hdd1:/", "APA partitions", "No browsable APA storage found");
	}
#ifdef EXFAT
	if (isPcCardCfEligible() || boot_show_all_devices) {
		if (!isPcCardCfEligible()) {
			add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_ABSENT, "PC Card CompactFlash", "cf0:", "cf0:/", "Unsupported console model");
		} else if (boot_safe_mode) {
			add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_ABSENT, "PC Card CompactFlash", "cf0:", "cf0:/", "Disabled in safe mode");
		} else if (isPcCardCfBusBusy()) {
			add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_ABSENT, "PC Card CompactFlash", "cf0:", "cf0:/", "PC CARD / DEV9 bus busy");
		} else if (isPcCardCfLoaded()) {
			u32 sectors = 0;
			int st_ret = getPcCardCfCapacitySectors(&sectors);
			if (st_ret < 0 || sectors == 0) {
				add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_ABSENT, "PC Card CompactFlash", "cf0:", "cf0:/", "CF card offline or I/O fault");
			} else if ((probe_checked & (1u << PROBE_PCCF)) && !(probe_present & (1u << PROBE_PCCF))) {
				add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_ABSENT, "PC Card CompactFlash", "cf0:", "cf0:/", "FAT32/exFAT volume not found");
			} else {
				DashDevice *cd = add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_READY, "PC Card CompactFlash", "cf0:", "cf0:/", "Ready (PCMCIA)");
				if (cd != NULL && sectors > 0) {
					u64 bytes = (u64)sectors * 512ULL;
					if (bytes >= (1024ULL * 1024ULL * 1024ULL))
						snprintf(cd->detail, sizeof(cd->detail), "%.1f GB capacity", (double)bytes / (1024.0 * 1024.0 * 1024.0));
					else
						snprintf(cd->detail, sizeof(cd->detail), "%u MB capacity", (unsigned int)(bytes / (1024ULL * 1024ULL)));
				}
			}
		} else {
			if (probe_checked & (1u << PROBE_PCCF))
				add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_ABSENT, "PC Card CompactFlash", "cf0:", "cf0:/", "No compatible CF adapter");
			else
				add(out, &n, max, DI_COMPACTFLASH, DASH_DEV_PROBE, "PC Card CompactFlash", "cf0:", "cf0:/", "Not connected");
		}
	}
#endif
#ifdef DVRP
	if (console_is_PSX || boot_show_all_devices)
		add(out, &n, max, DI_HDD, DASH_DEV_PROBE, "PSX DVR HDD", "dvr_hdd0:", "dvr_hdd0:/", "DESR recorder HDD");
#endif
#ifdef XFROM
	if (console_is_PSX || boot_show_all_devices)
		add(out, &n, max, DI_CHIP, DASH_DEV_PROBE, "PSX Internal Flash", "xfrom0:", "xfrom0:/", "DESR internal flash");
#endif
#ifdef EXFAT
	if (filerShowAtaUnit(0) && !console_is_PSX) {
		addStorage(out, &n, max, DI_HDD, "Internal exFAT HDD", "ata0:", "ata0:/", "Ready", "No exFAT storage found");
	}
	if (filerShowAtaUnit(1) && !console_is_PSX) {
		addStorage(out, &n, max, DI_HDD, "Internal exFAT HDD 2", "ata1:", "ata1:/", "Ready", "No exFAT storage found");
	}
#endif

	{
		int has_disc = (cdmode > 0 && uLE_cdmode != SCECdNODISC);
		add(out, &n, max, DI_DISC, has_disc ? DASH_DEV_READY : DASH_DEV_ABSENT, "Disc Drive", "cdfs:", "cdfs:/", dashDiscStatus());
	}

#ifdef UDPFS
	addStorage(out, &n, max, DI_SHARE, "Network", "udpfs:", "udpfs:/", netConfig[0] ? netConfig : "Connected", "UDPFS server not found - open to retry");
#endif
#ifdef SMB
	{
		/* One row: opening it starts the network and connects the saved
		 * SMB2/3 shares; an SMB1 share is a folder in it. Listing reads no
		 * file and no network. */
		static char smb_ready[32], smb_absent[96];
		int v2_cfg = smbSharesKnown(SMB_PATH_V2);
		int v1_cfg = smbSharesKnown(SMB_PATH_V1);

		smbSharesCombinedStatus(smb_absent, sizeof(smb_absent));
		if (v2_cfg > 0 && !isSmbDriverLoaded(SMB_PATH_V2) && smbLoadError(SMB_PATH_V2)[0])
			snprintf(smb_absent, sizeof(smb_absent), "%s", smbLoadError(SMB_PATH_V2));
		else if (v1_cfg > 0 && !isSmbDriverLoaded(SMB_PATH_V1) && smbLoadError(SMB_PATH_V1)[0])
			snprintf(smb_absent, sizeof(smb_absent), "%s", smbLoadError(SMB_PATH_V1));
		else if (v2_cfg == 0 && v1_cfg == 0 && !isSmbDriverLoaded(SMB_PATH_V2) && smbLoadError(SMB_PATH_V2)[0])
			snprintf(smb_absent, sizeof(smb_absent), "%s", smbLoadError(SMB_PATH_V2));
		snprintf(smb_ready, sizeof(smb_ready), "%s", smbProtocolLabel());
		{
			int before = n;
			addStorage(out, &n, max, DI_SHARE, "Network", SMB_DEVICE_V2, "smb:/", smb_ready, smb_absent);
			if (n > before)
				smbProtocolStatus(&out[n - 1]);
		}
	}
	/* NFS exports, listed once one is saved (the config is read at boot). */
	if (smbSharesKnown(SMB_PATH_NFS) > 0) {
		static char nfs_ready[32], nfs_absent[96];

		smbSharesStatus(SMB_PATH_NFS, nfs_absent, sizeof(nfs_absent));
		if (!isSmbDriverLoaded(SMB_PATH_NFS) && smbLoadError(SMB_PATH_NFS)[0])
			snprintf(nfs_absent, sizeof(nfs_absent), "%s", smbLoadError(SMB_PATH_NFS));
		snprintf(nfs_ready, sizeof(nfs_ready), "%d share(s) connected", smbSharesConnectedCount(SMB_PATH_NFS));
		addStorage(out, &n, max, DI_SHARE, "Network", SMB_DEVICE_NFS, "nfs:/", nfs_ready, nfs_absent);
	}
#endif
#ifdef ETH
	add(out, &n, max, DI_SHARE, DASH_DEV_PROBE, "Network", "host:", "host:/", "PS2Link host");
#endif
	for (i = 0; i < 2; i++) {
		if (vmcMounted[i]) {
			char mount[8], browse[8];
			snprintf(mount, sizeof(mount), "vmc%d:", i);
			snprintf(browse, sizeof(browse), "vmc%d:/", i);
			add(out, &n, max, DI_MC, DASH_DEV_READY, "Virtual Memory Card", mount, browse, "Mounted image");
		}
	}
	if (!dashCfg.show_unavailable_devices) {
		int write = 0;
		for (i = 0; i < n; i++)
			if (out[i].state == DASH_DEV_READY) {
				if (write != i)
					out[write] = out[i];
				write++;
			}
		n = write;
	}
	return n;
}

static int probeRoot(const char *path, int wait_ms)
{
	u64 deadline = Timer() + wait_ms;
	while (1) {
		u64 retry_at;
		/* Keep the 100 ms mount-check cadence, while presenting the scene
		 * between returned calls rather than sleeping for six frames. */
		int dd = fileXioDopen(path);
		if (dd >= 0) {
			fileXioDclose(dd);
			return 1;
		}
		if (Timer() >= deadline)
			return 0;
		retry_at = Timer() + 100;
		if (retry_at > deadline) retry_at = deadline;
		do {
			if (dashLoadingActive()) {
				dashLoadingFrame("Waiting for storage...", 0, 0);
				DelayThread(1000); /* Present already waits for the frame. */
			} else
				DelayThread(16000);
		} while (Timer() < retry_at);
	}
}

#ifdef MMCE
/* An absent MMCE root starts with a long filesystem request. A short
 * per-slot presence command avoids that RPC when the card is absent.
 * Presence never implies a mounted/usable filesystem. */
static int probeMmceRoot(const char *path)
{
	int attempt;
	for (attempt = 0; attempt < 2; attempt++) {
		if (dashLoadingActive())
			dashLoadingFrame("Checking memory card...", 0, 0);
		if (fileXioDevctl(path, MMCE_CMD_PING, NULL, 0, NULL, 0) >= 0)
			return probeRoot(path, 0);
	}
	return 0;
}
#endif

static int probeUsbMediaAnimated(void)
{
	int quiet = isStartupDriverStatusQuiet();
	int fast_boot_probe = quiet && dashBootDeviceBit() != DASH_DEVA_USB;
	int attempts = fast_boot_probe ? 2 : DASH_USB_PROBE_ATTEMPTS;
	int delay_us = fast_boot_probe ? 250000 : DASH_USB_PROBE_DELAY_US;
	int attempt, mask = 0, first_seen = -1;
	char waiting[64];

	for (attempt = 0; attempt < attempts; attempt++) {
		/* After the first miss the text stays on the waiting line through the next probe;
		 * the per-root "Checking USB root"/"returned -19" lines would flicker between waits. */
		if (dashLoadingActive())
			dashLoadingStatus(attempt ? waiting : "Checking USB media...", attempt + 1, attempts);
		/* USB root stats go through fileXioGetStatBounded: a wedged slot
		 * fails fast instead of hanging the whole probe on one RPC. Do not
		 * probe an absent second slot twenty times merely because only one
		 * drive is connected. */
		dashLoadingHoldProbeStatus(attempt > 0);
		mask = filerUsbRefreshDriveMask();
		dashLoadingHoldProbeStatus(0);
		if ((mask & 3) == 3 || (mask && quiet))
			return 1;
		if (mask) {
			/* Preserve the older 1.8-second late-mount acceptance window,
			 * with at most four IOP probes instead of twenty. Allow up to
			 * two more spaced probes after the first device arrives to see
			 * the second drive; never require both to consider USB ready. */
			if (first_seen < 0)
				first_seen = attempt;
			else if (attempt - first_seen >= 2)
				return 1;
		}
		if (attempt == attempts - 1)
			break;

		snprintf(waiting, sizeof(waiting), "Waiting for USB storage... (attempt %d/%d)", attempt + 2, attempts);
		if (dashLoadingActive())
			dashLoadingFrame(waiting, attempt + 1, attempts);
		DashPause(delay_us);
	}
	return mask != 0;
}

static int probeMount(const char *m)
{
	int ok = 1;

	filerRootMcPollIdle();
	if (!strncmp(m, "usb", 3)) {
		loadUsbModules();
		/* Missing media and a failed module load both return a failed probe.
		 * Neither authorizes destroying every other resident IOP service. */
		ok = isUsbMassStackLoaded() && probeUsbMediaAnimated();
	} else if (!strncmp(m, "hdd", 3)) {
		ok = loadHddModules();
		if (ok) ok = probeRoot(m[3] == '1' ? "hdd1:" : "hdd0:", 0);
	}
#ifdef EXFAT
	else if (!strncmp(m, "ata", 3)) {
		ok = loadAtaModules();
		if (ok) ok = probeRoot(m[3] == '1' ? "ata1:/" : "ata0:/", 2000);
	}
	else if (isPcCardCfPath(m)) {
		ok = loadPcCardCfModules() && isPcCardCfOnline();
		if (ok) ok = probeRoot("cf0:/", 2000) && isPcCardCfOnline();
	}
#endif
#ifdef MMCE
	else if (!strncmp(m, "mmce", 4)) {
		ok = loadMmceModules();
		if (ok) ok = probeMmceRoot(m[4] == '1' ? "mmce1:/" : "mmce0:/");
	}
#endif
#ifdef MX4SIO
	else if (!strncmp(m, "mx4sio", 6)) {
		ok = loadMx4sioModules();
		if (ok) ok = probeRoot("mx4sio:/", 2000);
	}
#endif
#ifdef ILINK
	else if (!strncmp(m, "ilink", 5)) {
		ok = loadIlinkModules();
		if (ok) ok = probeRoot("ilink:/", 3000);
	}
#endif
#ifdef UDPFS
	else if (!strncmp(m, "udpfs", 5)) {
		ok = load_udpfs();
		if (ok) ok = probeRoot("udpfs:/", 0);
	}
#endif
#ifdef SMB
	else if (smbPathKind(m) != SMB_PATH_NONE) {
		int v = smbPathKind(m);

		if (v == SMB_PATH_V2) {
			int has_v2 = smbSharesConfigured(SMB_PATH_V2) > 0;
			int has_v1 = smbSharesV1Name() != NULL;

			if (has_v2 && (isSmbDriverLoaded(SMB_PATH_V2) || load_smb(SMB_PATH_V2)))
				smbSharesConnect(SMB_PATH_V2, 1); /* rate limited */
			/* the SMB1 share is a folder of the one SMB device: connect it
			 * independently so SMB1-only configs never depend on smb2man */
			if (has_v1 && (isSmbDriverLoaded(SMB_PATH_V1) || load_smb(SMB_PATH_V1)))
				smbSharesConnect(SMB_PATH_V1, 1);
			ok = smbSharesConnectedCount(SMB_PATH_V2) > 0 ||
			     (v == SMB_PATH_V2 && smbSharesConnectedCount(SMB_PATH_V1) > 0);
		} else {
			ok = isSmbDriverLoaded(v) || load_smb(v);
			if (ok) {
				smbSharesConnect(v, 1); /* rate limited */
				ok = smbSharesConnectedCount(v) > 0;
			}
		}
	}
#endif
#ifdef XFROM
	else if (!strncmp(m, "xfrom", 5))
		ok = loadFlashModules();
#endif
#ifdef DVRP
	else if (!strncmp(m, "dvr_hdd", 7))
		ok = loadDVRPHddModules();
#endif
	recordProbe(m, ok);
	return ok;
}

//--------------------------------------------------------------
// Starting drivers. This runs on the UI thread behind a loading overlay:
// loading IOP modules from the background worker hung on real hardware
// (the worker only does file IO, like OPL's IO thread). Whatever the
// worker is doing finishes first, so the two never overlap.
//--------------------------------------------------------------
static int safeAutoStartMask(void)
{
	int mask = dashCfg.dev_auto;

#ifdef DVRP
	if (console_is_PSX)
		mask &= ~DASH_DEVA_ATA; /* DESR has no ordinary exFAT ATA path */
#endif
#ifdef ILINK
	if (!consoleHasIlink())
		mask &= ~DASH_DEVA_ILINK; /* e.g. PSX DESR: camcorder-only port */
#endif
	/* Defense in depth: these two are mutually exclusive even if some
	 * caller bypassed settings validation or an old/corrupt config survived.
	 * Never let the automatic startup walker switch between them mid-pass. */
	if ((mask & (DASH_DEVA_MMCE | DASH_DEVA_MX4SIO)) ==
	    (DASH_DEVA_MMCE | DASH_DEVA_MX4SIO)) {
		if (dashBootDeviceBit() == DASH_DEVA_MX4SIO)
			mask &= ~DASH_DEVA_MMCE;
		else
			mask &= ~DASH_DEVA_MX4SIO;
	}
	return mask;
}

static int autoStartNeeded(void)
{
	const int mask = safeAutoStartMask();

	return ((mask & DASH_DEVA_USB) && !isUsbMassStackLoaded()) ||
	       ((mask & DASH_DEVA_HDD) &&
#ifdef DVRP
	        (console_is_PSX ? !isPathDeviceStackLoaded("dvr_hdd0:") :
#endif
	        (!isPathDeviceStackLoaded("hdd0:") ||
	         storageState("hdd0:") == DASH_DEV_PROBE ||
	         (filerShowHddUnit(1) && !console_is_PSX &&
	          storageState("hdd1:") == DASH_DEV_PROBE))
#ifdef DVRP
	        )
#endif
	       )
#ifdef EXFAT
	       || ((mask & DASH_DEVA_ATA) &&
	           (!isPathDeviceStackLoaded("ata0:") ||
	            storageState("ata0:") == DASH_DEV_PROBE ||
	            (filerShowAtaUnit(1) && !console_is_PSX &&
	             storageState("ata1:") == DASH_DEV_PROBE)))
#endif
#ifdef MMCE
	       || ((mask & DASH_DEVA_MMCE) && !isPathDeviceStackLoaded("mmce0:"))
#endif
#ifdef MX4SIO
	       || ((mask & DASH_DEVA_MX4SIO) && !isPathDeviceStackLoaded("mx4sio:"))
#endif
#ifdef ILINK
	       || ((mask & DASH_DEVA_ILINK) && !isPathDeviceStackLoaded("ilink:"))
#endif
#ifdef UDPFS
	       || ((mask & DASH_DEVA_UDPFS) && !isPathDeviceStackLoaded("udpfs:"))
#endif
	    ;
}

/* -1: the user backed out while background work finished */
static int startSync(const char *mount, const char *title)
{
	int ok;

	if (!dashWorkerAwaitAll("Finishing up"))
		return -1;
	dashLoadingBegin(title);
	/* Present the status before a synchronous IOP module call can block
	 * the UI thread. This cannot animate during the call itself. */
	dashLoadingFrame("Starting device drivers...", 0, 0);
	ok = probeMount(mount);
	dashLoadingEnd();
	return ok;
}

int dashDevicesStart(const DashDevice *dev, DashProbeDone cb, void *user)
{
	char title[64];
	int ok;

	snprintf(title, sizeof(title), "Starting %s", dev->name);
#ifdef UDPFS
	/* Opening a failed UDPFS row retries it. The failed discovery stays
	 * latched in the resident stack, so a server started since needs a fresh
	 * IOP, as the classic browser does. Only this explicit open resets. */
	if (!strcmp(dev->mount, "udpfs:") && storageState(dev->mount) == DASH_DEV_ABSENT) {
		if (!dashWorkerAwaitAll("Finishing up"))
			return -1;
		dashLoadingBegin(title);
		unsigned int generation = getIopResetGeneration();

		dashLoadingFrame("Restarting the network...", 0, 0);
		reloadUdpfsModules();
		dashLoadingEnd();
		if (getIopResetGeneration() == generation) {
			/* The reset was refused (FTP still closing files): the old
			 * discovery result stands, so do not probe it again. */
			dashToast(DASH_TOAST_WARN, "Could not restart the network. Stop FTP and try again.");
			return 1;
		}
	}
#endif
	ok = startSync(dev->mount, title);
	if (ok < 0)
		return -1;
	/* A newly activated device may already have applications in DASHLIB.CNF.
	 * Reveal them immediately without forcing a rescan. */
	dashAppsRebuildView(); /* failed checks must also hide stale cached apps */
	if (cb != NULL)
		cb(dev->mount, ok, user);
	return 0;
}

/* Boot auto-start shows branded progress without driver or probe details.
 * Manually started devices retain their status and retry feedback. */
static void quietDriverMsg(const char *msg)
{
	(void)msg;
	dashLoadingStatus(NULL, 0, 0);
}

void dashDevicesAutoStart(void)
{
	void (*prev)(const char *msg);
	int previous_quiet;

	if (!autoStartNeeded() || !dashWorkerAwaitAll("Finishing up"))
		return;
	dashLoadingBegin("Starting Launchstation");
	previous_quiet = isStartupDriverStatusQuiet();
	setStartupDriverStatusQuiet(1);
	prev = drawMsgOverride;
	drawMsgOverride = quietDriverMsg;
	dashDevicesAutoProbe();
	drawMsgOverride = prev;
	setStartupDriverStatusQuiet(previous_quiet);
	dashLoadingEnd();
	dashAppsRebuildView();
}

/* Starts the driver for the device a path lives on, if it is not running
 * (used before a full library refresh, which only reads running devices). */
int dashDevicesStartForPath(const char *path)
{
	const char *mount = NULL;

	if (path == NULL || !strncmp(path, "mc", 2))
		return 0;
#ifdef EXFAT
	if (!strncmp(path, "mass", 4) && path[4] >= '0' && path[4] <= '9' && path[5] == ':')
		return 0; /* mount order cannot identify which driver should be started */
#endif
	if (!strncmp(path, "mass", 4) || !strncmp(path, "usb", 3))
		mount = "usb:";
	else if (!strncmp(path, "hdd", 3))
		mount = path[3] == '1' ? "hdd1:" : "hdd0:";
#ifdef DVRP
	else if (console_is_PSX && !strncmp(path, "dvr_hdd", 7))
		mount = "dvr_hdd0:";
#endif
#ifdef EXFAT
	else if (!strncmp(path, "ata", 3))
		mount = path[3] == '1' ? "ata1:" : "ata0:";
	else if (isPcCardCfPath(path))
		mount = "cf0:";
#endif
#ifdef MMCE
	else if (!strncmp(path, "mmce", 4))
		mount = "mmce0:";
#endif
#ifdef MX4SIO
	else if (!strncmp(path, "mx4sio", 6))
		mount = "mx4sio:";
#endif
#ifdef ILINK
	else if (!strncmp(path, "ilink", 5))
		mount = "ilink:";
#endif
#ifdef UDPFS
	else if (!strncmp(path, "udpfs", 5))
		mount = "udpfs:";
#endif
#ifdef SMB
	else if (smbPathKind(path) == SMB_PATH_V1)
		mount = SMB_DEVICE_V1;
	else if (smbPathKind(path) == SMB_PATH_V2)
		mount = SMB_DEVICE_V2;
	else if (smbPathKind(path) == SMB_PATH_NFS)
		mount = SMB_DEVICE_NFS;
#endif
	/* hddN:/ataN: share a driver stack; a loaded driver alone does not
	 * mean this particular unit has passed its root probe. A user-requested
	 * rescan retries an absent unit without changing the other families. */
	if (mount != NULL &&
	    (!isPathDeviceStackLoaded(path) ||
	     ((!strncmp(mount, "hdd", 3) || !strncmp(mount, "ata", 3)) &&
	      storageState(mount) != DASH_DEV_READY)) &&
	    startSync(mount, "Starting devices") < 0)
		return -1; /* Back cancelled the worker wait; do not start a scan. */
	return 0;
}

/* Load the requested device families. A stack switch can reset earlier
 * loaders, so replay once after a changed IOP generation. USB discovery runs
 * last because another BDM loader may invalidate its mount cache. */
void dashDevicesAutoProbe(void)
{
	const int mask = safeAutoStartMask();
	int pass;

	for (pass = 0; pass < 2; pass++) {
		unsigned int generation = getIopResetGeneration();
		if (mask & DASH_DEVA_HDD) {
#ifdef DVRP
			if (console_is_PSX) {
				if (!isPathDeviceStackLoaded("dvr_hdd0:"))
					probeMount("dvr_hdd0:");
			} else
#endif
			{
				if (!isPathDeviceStackLoaded("hdd0:") ||
				    storageState("hdd0:") == DASH_DEV_PROBE)
					probeMount("hdd0:");
				/* Unit 1 has independent presence state despite sharing the IOP stack. */
				if (filerShowHddUnit(1) && !console_is_PSX &&
				    isPathDeviceStackLoaded("hdd0:") &&
				    storageState("hdd1:") == DASH_DEV_PROBE)
					probeMount("hdd1:");
			}
		}
#ifdef EXFAT
		if (mask & DASH_DEVA_ATA) {
			if (!isPathDeviceStackLoaded("ata0:") ||
			    storageState("ata0:") == DASH_DEV_PROBE)
				probeMount("ata0:");
			if (filerShowAtaUnit(1) && !console_is_PSX &&
			    isPathDeviceStackLoaded("ata0:") &&
			    storageState("ata1:") == DASH_DEV_PROBE)
				probeMount("ata1:");
		}
#endif
#ifdef MMCE
		if ((mask & DASH_DEVA_MMCE) && !isPathDeviceStackLoaded("mmce0:"))
			probeMount("mmce0:");
#endif
#ifdef MX4SIO
		if ((mask & DASH_DEVA_MX4SIO) && !isPathDeviceStackLoaded("mx4sio:"))
			probeMount("mx4sio:");
#endif
#ifdef ILINK
		if ((mask & DASH_DEVA_ILINK) && !isPathDeviceStackLoaded("ilink:"))
			probeMount("ilink:");
#endif
#ifdef UDPFS
		if ((mask & DASH_DEVA_UDPFS) && !isPathDeviceStackLoaded("udpfs:"))
			probeMount("udpfs:");
#endif
		if (mask & DASH_DEVA_USB)
			probeMount("usb:");
		if (getIopResetGeneration() == generation)
			break;
	}
}

/* The DASH_DEVA_* bit of the device the ELF was launched from, 0 when it
 * has no toggle (memory cards, host) or cannot be determined. The boot
 * device is always available: its driver is already running. */
int dashBootDeviceBit(void)
{
	const char *p = LaunchElfBootDir[0] ? LaunchElfBootDir : LaunchElfDir;

#ifdef EXFAT
	/* A numbered massN: boot path can be assigned by any BDM transport.
	 * Do not force USB autostart merely because the namespace says mass. */
	if (!strncmp(p, "mass", 4) && p[4] >= '0' && p[4] <= '9' && p[5] == ':')
		return 0;
#endif
	if (!strncmp(p, "mass", 4) || !strncmp(p, "usb", 3))
		return DASH_DEVA_USB;
	if (!strncmp(p, "hdd", 3))
		return DASH_DEVA_HDD;
	if (!strncmp(p, "ata", 3))
		return DASH_DEVA_ATA;
	if (!strncmp(p, "mmce", 4))
		return DASH_DEVA_MMCE;
	if (!strncmp(p, "mx4sio", 6))
		return DASH_DEVA_MX4SIO;
	if (!strncmp(p, "ilink", 5))
		return DASH_DEVA_ILINK;
	return 0;
}
//--------------------------------------------------------------
//End of file: dash_devices.c
//--------------------------------------------------------------
