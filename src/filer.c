//--------------------------------------------------------------
//File name:   filer.c
//--------------------------------------------------------------
#include "launchelf.h"
#include "filer_copy.h"
#include "gui_hdd0_format.h"
#include "gui_sort.h"
#include "filer_shared.h"
#include "filer_internal.h"
#include "init.h"
#include "main_startup.h"
#include "dash.h"
#include "debug_log.h"

#define MC_ATTR_norm_folder 0x8427  //Normal folder on PS2 MC
#define MC_ATTR_norm_file 0x8497    //file (PS2/PS1) on PS2 MC

static int getHideHddMode(void)
{
	int mode = (setting != NULL) ? setting->Hide_Hdd : HIDE_HDD_HDD1_ATA1;

	if (boot_show_all_devices)
		return HIDE_HDD_SHOW_ALL;

	if (shouldHideHddAtaDevices())
		return HIDE_HDD_HDD01_ATA01;

	return (mode >= 0 && mode < HIDE_HDD_COUNT) ? mode : HIDE_HDD_HDD1_ATA1;
}

static const unsigned char hide_hdd_unit_masks[HIDE_HDD_COUNT] = {0, 2, 3, 0, 0, 2, 3};
static const unsigned char hide_ata_unit_masks[HIDE_HDD_COUNT] = {0, 0, 0, 2, 3, 2, 3};

static int shouldShowHddDevice(int unit)
{
	return (unit >= 0 && unit < 2 && !(hide_hdd_unit_masks[getHideHddMode()] & (1 << unit)));
}

static int shouldShowAtaDevice(int unit)
{
	return (unit >= 0 && unit < 2 && !(hide_ata_unit_masks[getHideHddMode()] & (1 << unit)));
}

static void clearMcTable(sceMcTblGetDir *mcT)
{
	memset((void *)mcT, 0, sizeof(sceMcTblGetDir));
}






int PasteProgress_f = 0;   //Flags progress report having been made in Pasting
int PasteMode;             //Top-level PasteMode flag
int PM_flag[MAX_RECURSE];  //PasteMode flag for each 'copy' recursion level
int PM_file[MAX_RECURSE];  //PasteMode attribute file descriptors

char mountedParty[MOUNT_LIMIT][MAX_NAME];
int latestMount = -1;
int vmcMounted[2] = {0, 0};                          //flags true for mounted VMC false for unmounted
int vmc_PartyIndex[2] = {-1, -1};                    //PFS index for each VMC, unless -1
int Party_vmcIndex[MOUNT_LIMIT] = {-1, -1, -1, -1};  //VMC for each PFS, unless -1
unsigned char *elisaFnt = NULL;
int elisa_failed = FALSE;  //Set at failure to load font, cleared at browser entry

/* Called by the serialized browser reader, never while drawing. Publish only
 * a complete font so the UI cannot observe a partially filled allocation. */
int filerEnsureElisaFont(void)
{
	char path[MAX_PATH];
	unsigned char *font;
	int fd, total = 0, count;
	if (elisaFnt != NULL)
		return 1;
	if (elisa_failed)
		return 0;
	elisa_failed = TRUE;
	if (genFixPath("uLE:/ELISA100.FNT", path) < 0)
		return 0;
	if (!strncmp(path, "cdrom", 5)) {
		if (strlen(path) + 2 >= sizeof(path))
			return 0;
		strcat(path, ";1");
	}
	fd = genOpen(path, FIO_O_RDONLY);
	if (fd < 0)
		return 0;
	if (genLseek(fd, 0, SEEK_END) != 55016 || genLseek(fd, 0, SEEK_SET) < 0) {
		genClose(fd);
		return 0;
	}
	font = memalign(64, 55016);
	if (font == NULL) {
		genClose(fd);
		return 0;
	}
	while (total < 55016) {
		count = genRead(fd, font + total, 55016 - total);
		if (count <= 0 || count > 55016 - total)
			break;
		total += count;
	}
	genClose(fd);
	if (total != 55016) {
		free(font);
		return 0;
	}
	elisaFnt = font;
	elisa_failed = FALSE;
	return 1;
}
u64 freeSpace;
int mcfreeSpace;
int mctype_PSx;  //dlanor: Needed for proper scaling of mcfreespace
int vfreeSpace;  //flags validity of freespace value
int browser_cut;
int nclipFiles, nmarks;
unsigned int clipIopResetGeneration;
#ifdef DVRP
static int ndvrpparties;
static int dvrpListRead; /* the list opened completely, even with no PFS partition in it */
static int setDVRPPartyList(int log);
char mountedDVRPParty[MOUNT_LIMIT][MAX_NAME];
int latestDVRPMount = -1;
#endif

int file_show = FILE_SHOW_NAME_DETAILS;
int file_sort = 1;  //dlanor: 0==none, 1==name, 2==title, 3==mtime
int file_sort_descending = FALSE; // inverse order within folder/ELF grouping
int size_valid = 0;
int time_valid = 0;
static char hddParties[2][MAX_PARTITIONS][MAX_PART_NAME + 1];
static int hddNparties[2] = {0, 0};
#ifdef DVRP
static char dvrParties[MAX_PARTITIONS][MAX_PART_NAME + 1];
#endif
char clipPath[MAX_PATH], LastDir[MAX_NAME], marks[MAX_ENTRY];
FILEINFO *clipFiles;
static int clipCapacity;

/* The clipboard is allocated on first copy and grows to the largest selection
 * copied so far. Returns 0, leaving the clipboard unchanged, when memory is short. */
int clipReserve(int count)
{
	FILEINFO *grown;

	if (count <= clipCapacity)
		return 1;
	grown = (FILEINFO *)realloc(clipFiles, (size_t)count * sizeof(FILEINFO));
	if (grown == NULL)
		return 0;
	clipFiles = grown;
	clipCapacity = count;
	return 1;
}
int fileMode = FIO_S_IRUSR | FIO_S_IWUSR | FIO_S_IXUSR | FIO_S_IRGRP | FIO_S_IWGRP | FIO_S_IXGRP | FIO_S_IROTH | FIO_S_IWOTH | FIO_S_IXOTH;

#ifdef ULE_DEBUG_BUILD
#ifndef FILEOP_TRACE
#define FILEOP_TRACE 1
#endif
#else
#undef FILEOP_TRACE
#define FILEOP_TRACE 0
#endif

char cnfmode_extU[CNFMODE_CNT][4] = {
    "*",    // cnfmode FALSE
    "ELF",  // cnfmode TRUE
    "IRX",  // cnfmode USBD_IRX_CNF
    "IRX",  // cnfmode USBKBD_IRX_CNF
    "KBD",  // cnfmode KBDMAP_FILE_CNF
    "CNF",  // cnfmode CNF_PATH_CNF
    "*",    // cnfmode TEXT_CNF
    "",     // cnfmode DIR_CNF
    "IRX",  // cnfmode USBMASS_IRX_CNF
    "LNG",  // cnfmode LANG_CNF
    "FNT",  // cnfmode FONT_CNF
    "*",    // cnfmode SAVE_CNF
    "ELF"   // cnfmode ELF_FILE_CNF
};

char cnfmode_extL[CNFMODE_CNT][4] = {
    "*",    // cnfmode FALSE
    "elf",  // cnfmode TRUE
    "irx",  // cnfmode USBD_IRX_CNF
    "irx",  // cnfmode USBKBD_IRX_CNF
    "kbd",  // cnfmode KBDMAP_FILE_CNF
    "cnf",  // cnfmode CNF_PATH_CNF
    "*",    // cnfmode TEXT_CNF
    "",     // cnfmode DIR_CNF
    "irx",  // cnfmode USBMASS_IRX_CNF
    "lng",  // cnfmode LANG_CNF
    "fnt",  // cnfmode FONT_CNF
    "*",    // cnfmode SAVE_CNF
    "elf"   // cnfmode ELF_FILE_CNF
};
#if defined(ETH) || defined(UDPFS)
int host_ready = 0;
int host_error = 0;
int host_elflist = 0;
int host_use_Bsl = 1;  //By default assume that host paths use backslash
#endif
#ifdef UDPFS
int udpfs_dir_open_failed = 0;
#endif
#ifdef SMB
int smb_dir_open_failed = 0;
#endif
u64 written_size;            //Used for pasting progress report
u64 PasteTime;               //Used for pasting progress report

int PSU_content;  //Used to count PSU content headers for the main header

//USB_mass definitions for multiple drive usage
char USB_mass_ix[10] = {'0', 0, 0, 0, 0, 0, 0, 0, 0, 0};
int USB_mass_max_drives = USB_MASS_MAX_DRIVES;
u64 USB_mass_scan_time = 0;
int USB_mass_scanned = 0;  //0==Not_found_OR_No_Multi 1==found_Multi_mass_once
int USB_mass_loaded = 0;   //0==none, 1==internal, 2==external

int readGENERIC(const char *path, FILEINFO *info, int max);
#ifdef SMB
int dashWorkerOnThread(void); /* dash_internal.h */
#endif

/* How the listing listDir() is making went, beyond its entries, for
 * getDirComplete(). The readers record each attempt to open the folder
 * (dir_opened once any attempt succeeds, else the last attempt's error) and
 * the error of a read that fails after the folder opened. A browser listing
 * ignores them: an unreadable folder still shows as empty there. */
static int dir_opened, dir_open_error, dir_read_error;
static int dir_complete;

int filerDirReadComplete(void)
{
	return dir_complete;
}

int filerDirOpened(void)
{
	return dir_opened;
}

static void dirOpenResult(int fd)
{
	if (fd >= 0)
		dir_opened = 1;
	else
		dir_open_error = fd;
}

static void dirReadFailed(int error)
{
	dir_read_error = (error < 0) ? error : -EIO;
}

#define USB_BROWSER_MAX_DRIVES 2
#define USB_DISCOVERY_ATTEMPTS 3
#define USB_DISCOVERY_SETTLE_MS 500
#define ROOT_MC_POLL_INTERVAL_MS 500
#define ROOT_MC_POLL_FAIL_LIMIT 3
#define MC_BROWSER_RETRY_COUNT 4
#define MC_BROWSER_RETRY_DELAY_US 100000

static int root_mc_present[MC_UNITS] = {1, 1};
static int root_mc_poll_active = 0;
static int root_mc_poll_port = 0;
static int root_mc_poll_type = 0;
static int root_mc_poll_free = 0;
static int root_mc_poll_format = 0;
static int root_mc_known_type[MC_UNITS];
static int root_mc_known_free[MC_UNITS] = {-1, -1, -1, -1, -1, -1, -1, -1};
static int root_mc_polled[MC_UNITS];
static int root_mc_failures[MC_UNITS];
static u64 root_mc_next_poll_time = 0;
static int discard_next_mx4sio_root_listing = 0;

/* The USB scanner must drain any outstanding root MC request first. */
void filerRootMcPollIdle(void);

static int mapUsbPathToFatFsPath(const char *usb_path, char *fatfs_path)
{
	const char *suffix;
	int unit = 0;

	if (strncmp(usb_path, "usb", 3))
		return -1;

	if (usb_path[3] == ':')
		suffix = usb_path + 4;
	else if (usb_path[3] >= '0' && usb_path[3] <= '9' && usb_path[4] == ':') {
		unit = usb_path[3] - '0';
		suffix = usb_path + 5;
	} else
		return -1;

	if (*suffix == 0)
		suffix = "/";

#ifdef EXFAT
	snprintf(fatfs_path, MAX_PATH, "usb%d:%s", unit, suffix);
#else
	if (unit == 0)
		snprintf(fatfs_path, MAX_PATH, "mass:%s", suffix);
	else
		snprintf(fatfs_path, MAX_PATH, "mass%d:%s", unit, suffix);
#endif

	return 0;
}

#ifdef EXFAT
static int mapMassPathToFatFsPath(const char *mass_path, char *fatfs_path)
{
	const char *suffix;
	int unit = 0;

	if (strncmp(mass_path, "mass", 4))
		return -1;

	if (mass_path[4] == ':')
		suffix = mass_path + 5;
	else if (mass_path[4] >= '0' && mass_path[4] <= '9' && mass_path[5] == ':') {
		unit = mass_path[4] - '0';
		suffix = mass_path + 6;
	} else
		return -1;

	if (*suffix == 0)
		suffix = "/";

	/* Only the unnumbered legacy alias denotes USB. Numbered mass slots
	 * belong to shared BDM mount order, which can include ATA and MX4SIO. */
	snprintf(fatfs_path, MAX_PATH, mass_path[4] == ':' ? "usb%d:%s" : "mass%d:%s", unit, suffix);
	return 0;
}
#endif

static int isSimpleDeviceRootPath(const char *path)
{
	const char *colon = strchr(path, ':');

	return (colon != NULL && (colon[1] == '\0' || (colon[1] == '/' && colon[2] == '\0')));
}

static int readGENERICWithFirstOpenRetry(const char *path, FILEINFO *info, int max, int wait_budget_ms)
{
	u64 wait_start, backoff_start;
	int dd, is_root, n;

	n = readGENERIC(path, info, max);
	if (n > 0 || wait_budget_ms <= 0)
		return n;

	is_root = isSimpleDeviceRootPath(path);
	if (!is_root) {
		dd = fileXioDopen(path);
		if (dd >= 0) {
			fileXioDclose(dd);
			return n;
		}
	}

	wait_start = Timer();
	while (Timer() < wait_start + wait_budget_ms) {
		if (isPcCardCfPath(path) && !isPcCardCfOnline())
			break;
		dd = fileXioDopen(path);
		if (dd >= 0) {
			fileXioDclose(dd);
			n = readGENERIC(path, info, max);
			if (n > 0 || !is_root)
				break;
		}

		backoff_start = Timer();
		while (Timer() < backoff_start + 100) {
		}
	}

	return n;
}

//char debugs[4096]; //For debug display strings. Comment it out when unused
//--------------------------------------------------------------
//executable code
//--------------------------------------------------------------
//--------------------------------------------------------------
#ifdef DVRP
//--------------------------------------------------------------
// The above modified for the DVRP.
//--------------------------------------------------------------
//--------------------------------------------------------------
//--------------------------------------------------------------
#endif
//--------------------------------------------------------------
// unmountAll can unmount all mountpoints from 0 to MOUNT_LIMIT,
// but unlike the individual unmountParty, it will only do so
// for mountpoints indicated as used by the matching string in
// the string array 'mountedParty'.
// From v4.23 this routine is also used to unmount VMC devices
//------------------------------
//ends unmountAll
//--------------------------------------------------------------


//--------------------------------------------------------------
//--------------------------------------------------------------
static int waitMemoryCardReadyForBrowse(int port)
{
	int attempt, start_ret, ret;

	ret = sceMcResFailDetect;
	for (attempt = 0; attempt < MC_BROWSER_RETRY_COUNT; attempt++) {
		mcSync(0, NULL, NULL);
		start_ret = mcGetInfo(MC_UNIT_PORT(port), MC_UNIT_SLOT(port), &mctype_PSx, NULL, NULL);
		if (start_ret < 0)
			ret = start_ret;
		else if (mcSync(0, NULL, &ret) <= 0)
			ret = sceMcResFailDetect;

		if (ret == sceMcResSucceed)
			return sceMcResSucceed;
		if (ret == sceMcResChangedCard) {
			if (attempt + 1 == MC_BROWSER_RETRY_COUNT)
				return sceMcResSucceed;
		} else if (ret != sceMcResFailDetect && ret != sceMcResFailDetect2)
			break;
		/* A physical PS1 card can fail detection while it settles after
		 * insertion or an IOP reset (saildot4k f4605ad9). Retry within the
		 * same bounded window; format and permission errors stay final. */
		if (attempt + 1 < MC_BROWSER_RETRY_COUNT)
			DelayThread(MC_BROWSER_RETRY_DELAY_US);
	}

	return ret;
}

int filerPrepareMemoryCardRead(int port)
{
	int ret;

	if (!mcUnitAvailable(port))
		return sceMcResFailDetect;
	filerRootMcPollIdle();
	ensureMemoryCardPortAccessible(port);
	/* Directory workers cannot reset the IOP. Never issue libmc requests
	 * against slot 2 if the foreground handoff failed or was skipped. */
	if (MC_UNIT_PORT(port) == 1 && !isPathDeviceStackLoaded("mc1:/"))
		return sceMcResFailDetect;
	/* Retry a failed card RPC start, but only on the UI thread: the
	 * library-scan worker must never load IOP modules, so it skips the card. */
	if (!isMemoryCardRpcReady() && !dashWorkerOnThread())
		ensureCoreIoStackReady();
	if (!isMemoryCardRpcReady())
		return sceMcResFailDetect;
	ret = waitMemoryCardReadyForBrowse(port);
	if (ret != sceMcResSucceed)
		return ret;
	/* A fresh handshake supersedes an unresolved or stale presence snapshot.
	 * Failed checks leave cached applications intact for a later retry. */
	if (!root_mc_polled[port] || !root_mc_present[port] || root_mc_known_type[port] != mctype_PSx)
		root_mc_known_free[port] = -1; /* the next root poll supplies free space */
	root_mc_present[port] = 1;
	root_mc_polled[port] = 1;
	root_mc_failures[port] = 0;
	root_mc_known_type[port] = mctype_PSx;
	return sceMcResSucceed;
}

/* Free 1 KB clusters on the formatted PS2 card in mc<port>:, asked now
 * (not the root poll's cached value); <0 when there is none. */
int filerMcFreeClusters(int port)
{
	int type = 0, freec = 0, fmt = 0, ret = sceMcResFailDetect;

	if (filerPrepareMemoryCardRead(port) != sceMcResSucceed)
		return -1;
	if (mcGetInfo(MC_UNIT_PORT(port), MC_UNIT_SLOT(port), &type, &freec, &fmt) < 0)
		return -1;
	mcSync(0, NULL, &ret);
	if ((ret != sceMcResSucceed && ret != sceMcResChangedCard) || type != sceMcTypePS2 || !fmt)
		return -1;
	return freec;
}

/* One directory table for readMC() and readXFROM(): getDir() runs one of them at a time.
 * Holds max entries besides "." and "..", for the largest max (getDirComplete). */
static sceMcTblGetDir mcDir[MAX_ENTRY + 1] __attribute__((aligned(64)));

int readMC(const char *path, FILEINFO *info, int max)
{
	char dir[MAX_PATH];
	int i, j, port, ret, limit;

	port = mcPathUnit(path);
	if (port < 0)
		return 0;
	ret = filerPrepareMemoryCardRead(port);
	if (mctype_PSx == 2)  //PS2 MC ?
		time_valid = 1;
	size_valid = 1;
	if (ret != sceMcResSucceed)
		return 0;

	strcpy(dir, &path[4]);
	strcat(dir, "*");
	limit = (max < MAX_ENTRY - 1) ? max + 2 : MAX_ENTRY + 1;
	for (i = 0; i < MC_BROWSER_RETRY_COUNT; i++) {
		ret = mcGetDir(MC_UNIT_PORT(port), MC_UNIT_SLOT(port), dir, 0, limit, mcDir);
		if (ret < 0)
			break;
		if (mcSync(0, NULL, &ret) <= 0) {
			ret = sceMcResFailDetect;
			break;
		}
		if (ret >= 0)
			break;
		if (ret != sceMcResChangedCard && ret != sceMcResFailDetect && ret != sceMcResFailDetect2)
			break;
		if (i + 1 == MC_BROWSER_RETRY_COUNT)
			break;
		{
			int ready_ret = waitMemoryCardReadyForBrowse(port);

			if (ready_ret != sceMcResSucceed) {
				ret = ready_ret;
				break;
			}
		}
		DelayThread(MC_BROWSER_RETRY_DELAY_US);
	}
	if (ret < 0) {
		dirOpenResult(ret == sceMcResNoEntry ? -ENOENT : -EIO);
		return 0;
	}
	dirOpenResult(0);

	for (i = j = 0; i < ret && j < max; i++) {
		if (mcDir[i].AttrFile & sceMcFileAttrSubdir &&
		    (!strcmp((char *)mcDir[i].EntryName, ".") || !strcmp((char *)mcDir[i].EntryName, "..")))
			continue;  //Skip pseudopaths "." and ".."
		/* PS1 directory names may use all 32 bytes without a NUL. */
		memcpy(info[j].name, mcDir[i].EntryName, sizeof(mcDir[i].EntryName));
		info[j].name[sizeof(mcDir[i].EntryName)] = '\0';
		info[j].stats = mcDir[i];
		j++;
	}

	return j;
}
//------------------------------
//endfunc readMC
//--------------------------------------------------------------
#ifdef XFROM
static const char *getXfromRelativePath(const char *path)
{
	const char *relative_path = strchr(path, ':');

	if (relative_path == NULL)
		return path;
	relative_path++;
	if (*relative_path == '/')
		relative_path++;
	return relative_path;
}

int readXFROM(const char *path, FILEINFO *info, int max)
{
	char dir[MAX_PATH];
	int i, j, ret, limit;

	if (!console_is_PSX || !loadFlashModules())
		return 0;

	xfromSync(0, NULL, NULL);

	xfromGetInfo(0, 0, &mctype_PSx, NULL, NULL);
	xfromSync(0, NULL, &ret);
	if (mctype_PSx == 2)  //PS2 MC ?
		time_valid = 1;
	size_valid = 1;

	strncpy(dir, getXfromRelativePath(path), sizeof(dir) - 2);
	dir[sizeof(dir) - 2] = '\0';
	strcat(dir, "*");

	limit = (max < MAX_ENTRY - 1) ? max + 2 : MAX_ENTRY + 1;
	xfromGetDir(0, 0, dir, 0, limit, mcDir);
	xfromSync(0, NULL, &ret);
	if (ret < 0) {
		dirOpenResult(ret == sceMcResNoEntry ? -ENOENT : -EIO);
		return 0;
	}
	dirOpenResult(0);

	for (i = j = 0; i < ret && j < max; i++) {
		if (mcDir[i].AttrFile & sceMcFileAttrSubdir &&
		    (!strcmp((char *)mcDir[i].EntryName, ".") || !strcmp((char *)mcDir[i].EntryName, "..")))
			continue;  //Skip pseudopaths "." and ".."
		strcpy(info[j].name, (char *)mcDir[i].EntryName);
		info[j].stats = mcDir[i];
		j++;
	}

	return j;
}
//------------------------------
//endfunc readXFROM
//--------------------------------------------------------------
#endif
#ifndef LIBCDVD_LEGACY
int readCD(const char *path, FILEINFO *info, int max)
{
	iox_dirent_t record;
	int n = 0, dd = -1;
	u64 wait_start;

	if (sceCdGetDiskType() <= SCECdUNKNOWN) {
		wait_start = Timer();
		while ((Timer() < wait_start + 500) && !uLE_cdDiscValid()) {
			if (cdmode == SCECdNODISC)
				return 0;
		}
		if (cdmode == SCECdNODISC)
			return 0;
		if ((cdmode < SCECdPSCD) || (cdmode > SCECdPS2DVD)) {
			uLE_cdStop();
			return 0;
		}
	}
	dd = fileXioDopen(path);
	dirOpenResult(dd);
	if (dd < 0)
		goto exit;  //exit if error opening directory
	/* cdfs ends a folder with -EPERM, so a failed read looks like its end */
	while (fileXioDread(dd, &record) > 0) {
		/* a driver that fills the whole name leaves no terminator */
		if (!memchr(record.name, 0, sizeof(record.name))) {
			dirReadFailed(-EINVAL);
			break;
		}
		if ((FIO_S_ISDIR(record.stat.mode)) && (!strcmp(record.name, ".") || !strcmp(record.name, "..")))
			continue;  //Skip entry if pseudo-folder "." or ".."
		strcpy(info[n].name, record.name);
		clearMcTable(&info[n].stats);
		if (FIO_S_ISDIR(record.stat.mode)) {
			info[n].stats.AttrFile = MC_ATTR_norm_folder;
		} else if (FIO_S_ISREG(record.stat.mode)) {
			info[n].stats.AttrFile = MC_ATTR_norm_file;
			info[n].stats.FileSizeByte = record.stat.size;
			info[n].stats.Reserve2 = 0;
		} else
			continue;  //Skip entry which is neither a file nor a folder
		snprintf((char *)info[n].stats.EntryName, 32, "%.31s", info[n].name);
		memcpy((void *)&info[n].stats._Create, record.stat.ctime, 8);
		memcpy((void *)&info[n].stats._Modify, record.stat.mtime, 8);
		n++;
		if (n == max)
			break;
	}  //ends while
	size_valid = 1;

exit:
	if (dd >= 0)
		fileXioDclose(dd);  //Close directory if opened above
	return n;
}
#else
#include "snippets/readCD.h"
#endif
//------------------------------
//endfunc readCD
//--------------------------------------------------------------
static int getHddDeviceFromPath(const char *path, char *device)
{
	if (strncmp(path, "hdd", 3) || path[3] < '0' || path[3] > '9' || path[4] != ':')
		return -1;

	if (device != NULL) {
		memcpy(device, path, 5);
		device[5] = '\0';
	}
	return 0;
}

static int isHddRootPath(const char *path)
{
	return (getHddDeviceFromPath(path, NULL) >= 0 && path[5] == '/' && path[6] == '\0');
}

static int isAtaPath(const char *path)
{
	return (!strncmp(path, "ata", 3) && ((path[3] >= '0' && path[3] <= '9' && path[4] == ':') || path[3] == ':'));
}

static const char *canonicalizeAtaPath(const char *path, char *buffer)
{
	if (!strncmp(path, "ata:", 4)) {
		if (path[4] == '\0')
			strcpy(buffer, "ata0:/");
		else
			snprintf(buffer, MAX_PATH, "ata0:%s", path + 4);
		return buffer;
	}
	if (!strncmp(path, "ata", 3) && path[3] >= '0' && path[3] <= '9' && path[4] == ':' && path[5] == '\0') {
		snprintf(buffer, MAX_PATH, "ata%c:/", path[3]);
		return buffer;
	}

	return path;
}

static const char *canonicalizePcCardCfPath(const char *path, char *buffer)
{
	if (!strncmp(path, "cf:", 3)) {
		if (path[3] == '\0')
			strcpy(buffer, "cf0:/");
		else
			snprintf(buffer, MAX_PATH, "cf0:%s", path + 3);
		return buffer;
	}
	if (!strncmp(path, "cf", 2) && path[2] >= '0' && path[2] <= '9' && path[3] == ':' && path[4] == '\0') {
		snprintf(buffer, MAX_PATH, "cf%c:/", path[2]);
		return buffer;
	}

	return path;
}

static int getHddUnitFromDevice(const char *device)
{
	if (device == NULL || strncmp(device, "hdd", 3) || device[3] < '0' || device[3] > '1' || device[4] != ':')
		return -1;

	return device[3] - '0';
}

/* Fixed system partition order shared with HDD Manager. */
static int hddPartyNameCmp(const void *a, const void *b)
{
	const char *x = (const char *)a, *y = (const char *)b;
	int rank = hddPartitionPriority(x) - hddPartitionPriority(y);

	return rank ? rank : stricmp(x, y);
}

static void setPartyListForDevice(const char *device)
{
	iox_dirent_t dirEnt;
	int hddFd, unit;

	unit = getHddUnitFromDevice(device);
	if (unit < 0)
		return;

	hddNparties[unit] = 0;

	if ((hddFd = fileXioDopen(device)) < 0)
		return;
	while (fileXioDread(hddFd, &dirEnt) > 0) {
		if (hddNparties[unit] >= MAX_PARTITIONS)
			break;
		if ((dirEnt.stat.attr != ATTR_MAIN_PARTITION) || (dirEnt.stat.mode != FS_TYPE_PFS))
			continue;
		/* The boot record is not a browsable filesystem. */
		if (!strncmp(dirEnt.name, "__mbr", 6))
			continue;

		//Patch this to see if new CB versions use valid PFS format
		//NB: All CodeBreaker versions up to v9.3 use invalid formats
		/*	if(!strncmp(dirEnt.name, "PP.",3)){
			int len = strlen(dirEnt.name);
			if(!strcmp(dirEnt.name+len-4, ".PCB"))
				continue;
		}

		if(!strncmp(dirEnt.name, "__", 2) &&
			strcmp(dirEnt.name, "__boot") &&
			strcmp(dirEnt.name, "__net") &&
			strcmp(dirEnt.name, "__system") &&
			strcmp(dirEnt.name, "__sysconf") &&
			strcmp(dirEnt.name, "__contents") &&   // this is where PSBBN used to store it's downloaded contents. Adding it is useful.
			strcmp(dirEnt.name, "__common"))
			continue;
	*/
		{
			size_t len = 0;
			while ((len < MAX_PART_NAME) && (dirEnt.name[len] != '\0')) {
				len++;
			}
			memcpy(hddParties[unit][hddNparties[unit]], dirEnt.name, len);
			hddParties[unit][hddNparties[unit]][len] = '\0';
			hddNparties[unit]++;
		}
	}
	fileXioDclose(hddFd);
	if (hddNparties[unit] > 1)
		qsort(hddParties[unit], hddNparties[unit], sizeof(hddParties[unit][0]), hddPartyNameCmp);
}

void setPartyList(void)
{
	setPartyListForDevice("hdd0:");
}

/* Prepare drivers, HDD partitions, and unresolved/reinserted physical cards
 * on the UI thread before getDir() runs on the dashboard's worker. Unknown
 * or cached-absent cards need a fresh handshake before browsing. */
int filerDirReadNeedsPrep(const char *path)
{
	char dev[6];
	int unit;

	if (path == NULL || path[0] == '\0' || !strncmp(path, "vmc", 3))
		return FALSE;
	if (!strncmp(path, "mc", 2) && !isMemoryCardRpcReady())
		return TRUE; /* the card RPC start failed: retry it on the UI thread */
	if (!isPathDeviceStackLoaded(path))
		return TRUE;
	if (mcPathUnit(path) >= 0 &&
	    (!isMemoryCardRpcReady() || filerRootMcPresent(mcPathUnit(path), NULL, NULL) <= 0))
		return TRUE;
#ifdef SMB
	if (smbIsRootPath(path)) {
		int kind = smbPathKind(path);
		if (kind == SMB_PATH_V2) {
			int has_v2 = smbSharesKnown(SMB_PATH_V2) > 0;
			int has_v1 = smbSharesKnown(SMB_PATH_V1) > 0;
			if (!has_v2 && !has_v1)
				return TRUE;
			if (has_v2 && smbSharesConnectedCount(SMB_PATH_V2) == 0)
				return TRUE;
			if (has_v1 && smbSharesConnectedCount(SMB_PATH_V1) == 0)
				return TRUE;
		} else if (smbSharesConnectedCount(kind) == 0) {
			return TRUE;
		}
	}
#endif
	if (!strncmp(path, "hdd", 3) && getHddDeviceFromPath(path, dev) >= 0 &&
	    (unit = getHddUnitFromDevice(dev)) >= 0 && hddNparties[unit] == 0)
		return TRUE;
#ifdef DVRP
	if (console_is_PSX && !strcmp(path, "dvr_hdd0:/") && !dvrpListRead)
		return TRUE;
#endif
	return FALSE;
}

/* UI thread only, with the background worker idle. FALSE = device unusable. */
int filerPrepareDirRead(const char *path)
{
	char dev[6];
	int unit;

	if (!filerDirReadNeedsPrep(path))
		return TRUE;
	if (!strncmp(path, "mc", 2) && !isMemoryCardRpcReady()) {
		ensureCoreIoStackReady(); /* retries a failed card RPC start */
		if (!isMemoryCardRpcReady())
			return FALSE;
	}
	if (!ensurePathDeviceStackReady(path))
		return FALSE;
	if (mcPathUnit(path) >= 0)
		return filerPrepareMemoryCardRead(mcPathUnit(path)) == sceMcResSucceed;
#ifdef SMB
	if (smbIsRootPath(path)) {
		int kind = smbPathKind(path);
		if (kind == SMB_PATH_V2) {
			if (smbSharesConfigured(SMB_PATH_V2) > 0 && smbSharesConnectedCount(SMB_PATH_V2) == 0 &&
			    (isSmbDriverLoaded(SMB_PATH_V2) || load_smb(SMB_PATH_V2)))
				smbSharesConnect(SMB_PATH_V2, 1);
			if (smbSharesConfigured(SMB_PATH_V1) > 0 && smbSharesConnectedCount(SMB_PATH_V1) == 0 &&
			    (isSmbDriverLoaded(SMB_PATH_V1) || load_smb(SMB_PATH_V1)))
				smbSharesConnect(SMB_PATH_V1, 1);
			return (smbSharesConnectedCount(SMB_PATH_V2) > 0) ||
			       (smbSharesConnectedCount(SMB_PATH_V1) > 0);
		}
		if (smbSharesConnectedCount(kind) == 0)
			smbSharesConnect(kind, 1);
	}
#endif
	if (!strncmp(path, "hdd", 3) && getHddDeviceFromPath(path, dev) >= 0 &&
	    (unit = getHddUnitFromDevice(dev)) >= 0 && hddNparties[unit] == 0)
		setPartyListForDevice(dev);
#ifdef DVRP
	/* As for hdd0: the recorder's partition list is read here, not on the
	 * dashboard worker (wLaunchELF reads it on its only thread). */
	if (console_is_PSX && !strcmp(path, "dvr_hdd0:/") && !dvrpListRead &&
	    setDVRPPartyList(1) < 0)
		return FALSE;
#endif
	return TRUE;
}
#ifdef DVRP
/* Read-only enumeration; the caller must have prepared the driver stack.
 * Publish the cache only after a complete successful read.
 * log: write each step to the Debug log (UI thread callers only) */
static int setDVRPPartyList(int log)
{
	iox_dirent_t dirEnt;
	int hddFd, ret, close_ret, entries = 0;

	ndvrpparties = 0;
	dvrpListRead = 0;
	DPRINTF(" [DVR] dopen begin\n");
	if (log) {
		DashStorageProbeStatus("Opening the DVR partition list...");
		debugLog("DVR HDD: opening the partition list");
	}
	hddFd = fileXioDopen("dvr_hdd0:");
	DPRINTF(" [DVR] dopen result=%d\n", hddFd);
	if (log)
		debugLog("DVR HDD: open returned %d", hddFd);
	if (hddFd < 0)
		return hddFd;

	if (log)
		DashStorageProbeStatus("Reading DVR partitions...");
	while (1) {
		DPRINTF(" [DVR] dread begin\n");
		ret = fileXioDread(hddFd, &dirEnt);
		DPRINTF(" [DVR] dread result=%d\n", ret);
		if (ret <= 0)
			break;
		entries++;
		if (log)
			debugLog("DVR HDD: entry %d: %.32s attr 0x%x mode 0x%x", entries, dirEnt.name,
			         (unsigned)dirEnt.stat.attr, (unsigned)dirEnt.stat.mode);
		if ((dirEnt.stat.attr != ATTR_MAIN_PARTITION) || (dirEnt.stat.mode != FS_TYPE_PFS))
			continue;
		if (ndvrpparties >= MAX_PARTITIONS) {
			ret = -E2BIG;
			break;
		}
		{
			size_t len = 0;
			while ((len < MAX_PART_NAME) && (dirEnt.name[len] != '\0'))
				len++;
			memcpy(dvrParties[ndvrpparties], dirEnt.name, len);
			dvrParties[ndvrpparties][len] = '\0';
			ndvrpparties++;
		}
	}
	if (log)
		debugLog("DVR HDD: last read returned %d, %d PFS partitions", ret, ndvrpparties);
	DPRINTF(" [DVR] dclose begin\n");
	close_ret = fileXioDclose(hddFd);
	DPRINTF(" [DVR] dclose result=%d\n", close_ret);
	if (log)
		debugLog("DVR HDD: close returned %d", close_ret);
	if (ret < 0 || close_ret < 0) {
		ndvrpparties = 0;
		return ret < 0 ? ret : close_ret;
	}
	dvrpListRead = 1;
	return ndvrpparties;
}
//--------------------------------------------------------------
#endif

void invalidatePartitionCaches(void)
{
	hddNparties[0] = 0;
	hddNparties[1] = 0;
#ifdef DVRP
	ndvrpparties = 0;
	dvrpListRead = 0;
#endif
}

//--------------------------------------------------------------
// The following group of file handling functions are used to allow
// the main program to access files without having to deal with the
// difference between device-specific needs directly in each call.
// Even so, special paths are assumed to be already prepared so
// as to be accepted by fileXio calls (so HDD file access use "pfs")
// Generic functions for this purpose that have been added so far are:
// genInit(void), genLimObjName(uLE_path, reserve),
// genFixPath(uLE_path, gen_path),
// genOpen(path, mode), genClose(fd), genDopen(path), genDclose(fd),
// genLseek(fd,where,how), genRead(fd,buf,size), genWrite(fd,buf,size)
// genRemove(path), genRmdir(path)
//--------------------------------------------------------------
//------------------------------
//endfunc genLimObjName
//--------------------------------------------------------------
/* loadUsbModules returns as soon as the drivers link; a target on a stick
 * that has not enumerated yet needs one bounded wait so the open that
 * follows does not fail outright (the pre-#277 code hid this behind fixed
 * boot settles). Once any scan has run, the unit table is authoritative and
 * discovery belongs to the browser/dashboard rescans. Each unit gets the
 * wait once per IOP session, so a genuinely absent stick fails fast
 * afterwards; an IOP reset re-enumerates everything, so the mask is keyed
 * to the reset generation and each unit earns its wait again. */
static int usb_target_waited;
static unsigned int usb_target_waited_gen;

static void waitUsbTargetReady(const char *gen_path)
{
	char root[12];
	const char *colon;
	int devlen, unit;

	if (!USB_mass_loaded || USB_mass_scanned)
		return;
	colon = strchr(gen_path, ':');
	if (colon == NULL || colon == gen_path)
		return;
	unit = colon[-1] - '0';
	if (unit < 0 || unit > 9)
		return; /* an unnumbered alias maps nowhere waitable */
	if (usb_target_waited_gen != getIopResetGeneration()) {
		usb_target_waited = 0;
		usb_target_waited_gen = getIopResetGeneration();
	}
	if (usb_target_waited & (1 << unit))
		return;
	usb_target_waited |= 1 << unit;
	devlen = colon - gen_path + 1;
	if (devlen + 2 > (int)sizeof(root))
		return;
	memcpy(root, gen_path, devlen);
	root[devlen] = '/';
	root[devlen + 1] = '\0';
	waitForUsbMassPath(root);
}

int genFixPath(const char *inp_path, char *gen_path)
{
	char uLE_path[MAX_PATH], loc_path[MAX_PATH], ata_path[MAX_PATH], hdd_device[6], party[MAX_NAME], *p;
	const char *canonical_path;
	char *pathSep;
	int part_ix, hdd_unit;

	part_ix = 99;  //Assume valid non-HDD path
	if (!uLE_related(uLE_path, inp_path))
		part_ix = -99;           //Assume invalid uLE_related path
	strcpy(gen_path, uLE_path);  //Assume no path patching needed
	pathSep = strchr(uLE_path, '/');

	if (mcPathUnit(uLE_path) >= 0 && MC_UNIT_PORT(mcPathUnit(uLE_path)) == 1) {
		ensureMemoryCardPortAccessible(1);
	} else if (!strncmp(uLE_path, "cdfs", 4)) {  //if using CD or DVD disc path
		LCDVD_FLUSHCACHE();
		LCDVD_DISKREADY(0);
		//end of clause for using a CD or DVD path

	} else if (!strncmp(uLE_path, "usb", 3)) {  //if using USB alias path
		char fatfs_path[MAX_PATH];
		char *fatfs_sep;

		loadUsbModules();
		if (mapUsbPathToFatFsPath(uLE_path, fatfs_path) < 0) {
			part_ix = -1;
		} else {
			strcpy(gen_path, fatfs_path);
			fatfs_sep = strchr(gen_path, '/');
			if (fatfs_sep && (fatfs_sep - gen_path < 7) && fatfs_sep[-1] == ':')
				strcpy(gen_path + (fatfs_sep - gen_path), fatfs_sep + 1);
			waitUsbTargetReady(gen_path);
		}
		//end of clause for using a USB alias path

	} else if (!strncmp(uLE_path, "mass", 4)) {
#ifdef EXFAT
		if (uLE_path[4] == ':')
			loadUsbModules();
		if (mapMassPathToFatFsPath(uLE_path, gen_path) < 0)
			part_ix = -1;
		else {
			pathSep = strchr(gen_path, '/');
			if (pathSep && (pathSep - gen_path < 7) && pathSep[-1] == ':')
				strcpy(gen_path + (pathSep - gen_path), pathSep + 1);
			waitUsbTargetReady(gen_path);
		}
#else
		loadUsbModules();
		if (pathSep && (pathSep - uLE_path < 7) && pathSep[-1] == ':')
			strcpy(gen_path + (pathSep - uLE_path), pathSep + 1);
		waitUsbTargetReady(gen_path);
#endif
		//end of clause for using a USB mass: path

	}
#if defined(ETH) || defined(UDPFS)
	else if (!strncmp(uLE_path, "host", 4) || !strncmp(uLE_path, "udpfs", 5)) {
		makeHostPath(gen_path, uLE_path);
	}
#endif
	else if (isAtaPath(uLE_path)) {  //if using ATA BDM path
#ifdef EXFAT
		loadAtaModules();
#endif
		canonical_path = canonicalizeAtaPath(uLE_path, ata_path);
		strcpy(gen_path, canonical_path);
		pathSep = strchr(gen_path, '/');
		if (pathSep && (pathSep - gen_path < 7) && pathSep[-1] == ':')
			strcpy(gen_path + (pathSep - gen_path), pathSep + 1);

	} else if (isPcCardCfPath(uLE_path)) {
		if (!loadPcCardCfModules() || !isPcCardCfOnline())
			part_ix = -1;
		canonical_path = canonicalizePcCardCfPath(uLE_path, ata_path);
		strcpy(gen_path, canonical_path);
		pathSep = strchr(gen_path, '/');
		if (pathSep && (pathSep - gen_path < 7) && pathSep[-1] == ':')
			strcpy(gen_path + (pathSep - gen_path), pathSep + 1);

#ifdef MX4SIO
	} else if (!strncmp(uLE_path, "mx4sio", 6)) {
		if (!mx4sio_driver_running && !loadMx4sioModules())
			part_ix = -1;
		if ((part_ix >= 0) && pathSep && (pathSep - uLE_path < 10) && pathSep[-1] == ':')
			strcpy(gen_path + (pathSep - uLE_path), pathSep + 1);
#endif
#ifdef ILINK
	} else if (!strncmp(uLE_path, "ilink", 5)) {
		if (!loadIlinkModules())
			part_ix = -1;
#endif
#ifdef MMCE
	} else if (!strncmp(uLE_path, "mmce", 4)) {
		loadMmceModules();
#endif
	} else if (getHddDeviceFromPath(uLE_path, hdd_device) >= 0 && uLE_path[5] == '/') {  //If using HDD path
		hdd_unit = getHddUnitFromDevice(hdd_device);
		if (hdd_unit < 0) {
			part_ix = -1;
			genLimObjName(gen_path, 0);
			return part_ix;
		}
		//Get path on HDD unit, LaunchELF's format (e.g. hdd0:/partition/path/to/file)
		strcpy(loc_path, uLE_path + 6);
		if ((p = strchr(loc_path, '/')) != NULL) {
			//Extract path to file within partition. Make a new path, relative to the filesystem root.
			//hddN:/partition/path/to/file becomes pfs0:/path/to/file.
			sprintf(gen_path, "pfs0:%s", p);
			*p = 0;  //null-terminate the block device path (hddN:/partition).
		} else {
			//Otherwise, default to /
			strcpy(gen_path, "pfs0:/");
		}
		//Generate standard path to the block device (i.e. hddN:/partition results in hddN:partition)
		sprintf(party, "%s%s", hdd_device, loc_path);
		if (hddNparties[hdd_unit] == 0) {
			//No partitions recognized? Load modules & populate partition list.
			loadHddModules();
			setPartyListForDevice(hdd_device);
		}
		//Mount the partition.
		if ((part_ix = mountParty(party)) >= 0)
			gen_path[3] = part_ix + '0';
#ifdef DVRP
	} else if (!strncmp(uLE_path, "dvr_hdd0:/", 10)) {  //If using DVRP HDD path
		if (!console_is_PSX) {
			part_ix = -1;
			genLimObjName(gen_path, 0);
			return part_ix;
		}
		//Get path on DVR HDD unit, LaunchELF's format (e.g. dvr_hdd0:/partition/path/to/file)
		strcpy(loc_path, uLE_path + 10);
		if ((p = strchr(loc_path, '/')) != NULL) {
			//Extract path to file within partition. Make a new path, relative to the filesystem root.
			//dvr_hdd0:/partition/path/to/file becomes dvr_pfs0:/path/to/file.
			sprintf(gen_path, "dvr_pfs0:%s", p);
			*p = 0;  //null-terminate the block device path (dvr_hdd0:/partition).
		} else {
			//Otherwise, default to /
			strcpy(gen_path, "dvr_pfs0:/");
		}
		//Generate standard path to the block device (i.e. dvr_hdd0:/partition results in hdd0:partition)
		sprintf(party, "dvr_hdd0:%s", loc_path);
		//If partition is __xdata, use dvr_pfs1:
		gen_path[7] = (getDVRPPartyMountIndex(party) == 1) ? '1' : '0';
		/* DVR partitions have fixed device mappings. Resolving a file path
		 * does not require enumerating the recorder disk. */
		if (!isPathDeviceStackLoaded(uLE_path) &&
		    ((iopResetBlocked != NULL && iopResetBlocked()) || !loadDVRPHddModules())) {
			genLimObjName(gen_path, 0);
			return -1;
		}
		//Mount the partition.
		if ((part_ix = mountDVRPParty(party)) >= 0)
			gen_path[7] = part_ix + '0';
		//end of clause for using an HDD path
#endif
	}
	genLimObjName(gen_path, 0);
	return part_ix;
	//non-HDD Path => 99, Good HDD Path => 0-3, Bad Path => negative
}
//------------------------------
//endfunc genFixPath
//--------------------------------------------------------------
//--------------------------------------------------------------
int readVMC(const char *path, FILEINFO *info, int max)
{
	iox_dirent_t dirbuf;
	char dir[MAX_PATH];
	int i = 0, fd, ret;

	strcpy(dir, path);
	fd = fileXioDopen(dir);
	dirOpenResult(fd);
	if (fd < 0)
		return 0;

	/* vmcman ends a folder with 0, so a negative result is a failed read */
	while ((ret = fileXioDread(fd, &dirbuf)) > 0) {
		/* a driver that fills the whole name leaves no terminator */
		if (!memchr(dirbuf.name, 0, sizeof(dirbuf.name))) {
			dirReadFailed(-EINVAL);
			break;
		}
		unsigned int vmc_mc_mode = dirbuf.stat.private_0;

		if (!strcmp(dirbuf.name, ".") || !strcmp(dirbuf.name, ".."))
			continue;  //Skip pseudopaths "." and ".."

		strcpy(info[i].name, dirbuf.name);
		clearMcTable(&info[i].stats);
		if (vmc_mc_mode & sceMcFileAttrExists) {
			info[i].stats.AttrFile = vmc_mc_mode;
			info[i].stats.Reserve1 = (u16)dirbuf.stat.private_1;
			info[i].stats.Reserve2 = dirbuf.stat.private_2;
			if (!(vmc_mc_mode & sceMcFileAttrSubdir))
				info[i].stats.FileSizeByte = dirbuf.stat.size;
		} else if (FIO_S_ISDIR(dirbuf.stat.mode)) {
			info[i].stats.AttrFile = MC_ATTR_norm_folder;
		} else if (FIO_S_ISREG(dirbuf.stat.mode)) {
			info[i].stats.AttrFile = MC_ATTR_norm_file;
			info[i].stats.FileSizeByte = dirbuf.stat.size;
		} else if (dirbuf.stat.mode & sceMcFileAttrSubdir) {
			info[i].stats.AttrFile = dirbuf.stat.mode;
		} else if (dirbuf.stat.mode & sceMcFileAttrFile) {
			info[i].stats.AttrFile = dirbuf.stat.mode;
			info[i].stats.FileSizeByte = dirbuf.stat.size;
		} else
			continue;  //Skip entry which is neither a file nor a folder
		snprintf((char *)info[i].stats.EntryName, 32, "%.31s", info[i].name);
		memcpy((void *)&info[i].stats._Create, dirbuf.stat.ctime, 8);
		memcpy((void *)&info[i].stats._Modify, dirbuf.stat.mtime, 8);
		i++;
		if (i == max)
			break;
	}
	if (ret < 0)
		dirReadFailed(ret);

	fileXioDclose(fd);

	size_valid = 1;
	time_valid = 1;

	return i;
}
//------------------------------
//endfunc readVMC
//--------------------------------------------------------------
int readHDD(const char *path, FILEINFO *info, int max)
{
	iox_dirent_t dirbuf;
	char hdd_device[6], party[MAX_PATH], dir[MAX_PATH];
	int i = 0, fd, ret, hdd_unit;

	if (getHddDeviceFromPath(path, hdd_device) < 0)
		return 0;

	hdd_unit = getHddUnitFromDevice(hdd_device);
	if (hdd_unit < 0)
		return 0;

	if (hddNparties[hdd_unit] == 0) {
		/* the dashboard reads folders on a background thread, which must
		 * never load IOP modules; it prepares them first (filerPrepareDirRead) */
		if (iopResetBlocked == NULL || !iopResetBlocked())
			loadHddModules();
		setPartyListForDevice(hdd_device);
	}

	if (isHddRootPath(path)) {
		unmountHddPartiesNotNeededByClipboard();
		for (i = 0; i < hddNparties[hdd_unit]; i++) {
			strcpy(info[i].name, hddParties[hdd_unit][i]);
			/* no size or date for a partition: clear what a previous
			 * listing left in this buffer */
			clearMcTable(&info[i].stats);
			info[i].stats.AttrFile = MC_ATTR_norm_folder;
		}
		/* the partition list stands in for the folder; it is empty when the
		 * drive could not be read */
		dirOpenResult(hddNparties[hdd_unit] > 0 ? 0 : -ENODEV);
		return hddNparties[hdd_unit];
	}

	getHddParty(path, NULL, party, dir);
	ret = mountParty(party);
	if (ret < 0)
		return 0;
	dir[3] = ret + '0';

	fd = fileXioDopen(dir);
	dirOpenResult(fd);
	if (fd < 0)
		return 0;

	/* pfs ends a folder with 0, so a negative result is a failed read */
	while ((ret = fileXioDread(fd, &dirbuf)) > 0) {
		/* a driver that fills the whole name leaves no terminator */
		if (!memchr(dirbuf.name, 0, sizeof(dirbuf.name))) {
			dirReadFailed(-EINVAL);
			break;
		}
		if (dirbuf.stat.mode & FIO_S_IFDIR &&
		    (!strcmp(dirbuf.name, ".") || !strcmp(dirbuf.name, "..")))
			continue;  //Skip pseudopaths "." and ".."

		strcpy(info[i].name, dirbuf.name);
		clearMcTable(&info[i].stats);
		if (dirbuf.stat.mode & FIO_S_IFDIR) {
			info[i].stats.AttrFile = MC_ATTR_norm_folder;
		} else if (dirbuf.stat.mode & FIO_S_IFREG) {
			info[i].stats.AttrFile = MC_ATTR_norm_file;
			info[i].stats.FileSizeByte = dirbuf.stat.size;
			info[i].stats.Reserve2 = dirbuf.stat.hisize;
		} else
			continue;  //Skip entry which is neither a file nor a folder
		snprintf((char *)info[i].stats.EntryName, 32, "%.31s", info[i].name);
		memcpy((void *)&info[i].stats._Create, dirbuf.stat.ctime, 8);
		memcpy((void *)&info[i].stats._Modify, dirbuf.stat.mtime, 8);
		i++;
		if (i == max)
			break;
	}
	if (ret < 0)
		dirReadFailed(ret);

	fileXioDclose(fd);

	size_valid = 1;
	time_valid = 1;

	return i;
}
//------------------------------
//endfunc readHDD
//--------------------------------------------------------------
#ifdef DVRP
int readHDDDVRP(const char *path, FILEINFO *info, int max)
{
	iox_dirent_t dirbuf;
	char party[MAX_PATH], dir[MAX_PATH];
	int i = 0, fd, ret;

	if (!console_is_PSX)
		return 0;

	/* Driver initialization belongs to the UI thread. A background
	 * reader with no prepared stack must fail without changing the IOP. */
	if (!isPathDeviceStackLoaded(path) &&
	    ((iopResetBlocked != NULL && iopResetBlocked()) || !loadDVRPHddModules())) {
		dirOpenResult(-ENODEV);
		return 0;
	}

	if (!strcmp(path, "dvr_hdd0:/")) {
		if (!dvrpListRead) {
			ret = setDVRPPartyList(0);
			if (ret < 0) {
				dirOpenResult(ret);
				return 0;
			}
		}
		dirOpenResult(0);
		for (i = 0; i < ndvrpparties && i < max; i++) {
			strcpy(info[i].name, dvrParties[i]);
			clearMcTable(&info[i].stats);
			info[i].stats.AttrFile = MC_ATTR_norm_folder;
		}
		if (i < ndvrpparties)
			dirReadFailed(-E2BIG);
		return i;
	}

	if (max <= 0)
		return 0;
	if (getHddDVRPParty(path, NULL, party, dir) < 0) {
		dirOpenResult(-EINVAL);
		return 0;
	}
	ret = mountDVRPParty(party);
	if (ret < 0) {
		dirOpenResult(-ENODEV);
		return 0;
	}
	dir[7] = ret + '0';

	fd = fileXioDopen(dir);
	dirOpenResult(fd);
	if (fd < 0)
		return 0;

	while ((ret = fileXioDread(fd, &dirbuf)) > 0) {
		/* a driver that fills the whole name leaves no terminator */
		if (!memchr(dirbuf.name, 0, sizeof(dirbuf.name))) {
			dirReadFailed(-EINVAL);
			break;
		}
		if (dirbuf.stat.mode & FIO_S_IFDIR &&
		    (!strcmp(dirbuf.name, ".") || !strcmp(dirbuf.name, "..")))
			continue;  //Skip pseudopaths "." and ".."

		strcpy(info[i].name, dirbuf.name);
		clearMcTable(&info[i].stats);
		if (dirbuf.stat.mode & FIO_S_IFDIR) {
			info[i].stats.AttrFile = MC_ATTR_norm_folder;
		} else if (dirbuf.stat.mode & FIO_S_IFREG) {
			info[i].stats.AttrFile = MC_ATTR_norm_file;
			info[i].stats.FileSizeByte = dirbuf.stat.size;
			info[i].stats.Reserve2 = dirbuf.stat.hisize;
		} else
			continue;  //Skip entry which is neither a file nor a folder
		snprintf((char *)info[i].stats.EntryName, 32, "%.31s", info[i].name);
		memcpy((void *)&info[i].stats._Create, dirbuf.stat.ctime, 8);
		memcpy((void *)&info[i].stats._Modify, dirbuf.stat.mtime, 8);
		i++;
		if (i == max)
			break;
	}
	if (ret < 0)
		dirReadFailed(ret);

	fileXioDclose(fd);

	size_valid = 1;
	time_valid = 1;

	return i;
}
//------------------------------
//endfunc readHDDDVRP
//--------------------------------------------------------------
#endif

static void waitUsbDiscoverySettle(void)
{
	/* USB enumeration happens on the IOP. Do not burn the EE in a spin loop
	 * while waiting for the next discovery pass. */
	DashPause(USB_DISCOVERY_SETTLE_MS * 1000);
}

static void scanUsbMassDevices(int force)
{
	int i, found, max_drives;
	int stat_result;
	char probe_status[80];
	iox_stat_t chk_stat;
#ifdef EXFAT
	char usb_path[8] = "usb0:/";
#else
	char usb_path[8] = "mass0:/";
#endif

	/* Classic direct USB browsing and refreshes can bypass probeMount().
	 * Never overlap the first synchronous USB RPC with a pending libmc poll. */
	filerRootMcPollIdle();

	/* A scan only inspects media. Driver bring-up is required once, not on
	 * every per-port stat during the dashboard's twenty-pass USB probe. */
	if (!USB_mass_loaded)
		loadUsbModules();
	if (!USB_mass_loaded) {
		if (force) {
			for (i = 0; i < 10; i++)
				USB_mass_ix[i] = 0;
			USB_mass_scanned = 0;
		}
		return;
	}

	if ((USB_mass_max_drives < 1)
	    || (!force && ((USB_mass_max_drives < 2)  //No need for dynamic lists with only one drive
	                  /* Freshness skip applies only once every browsable unit is
	                   * known: with a drive missing, entry re-probes so a late
	                   * or hot-plugged second stick shows up without a manual
	                   * refresh (prepareUsbRootBrowse no longer waits for it). */
	                  || (USB_mass_scanned && USB_mass_ix[0] && USB_mass_ix[1]
	                      && ((Timer() - USB_mass_scan_time) < 5000)))))
		return;

	max_drives = USB_mass_max_drives;
	if (max_drives > USB_BROWSER_MAX_DRIVES)
		max_drives = USB_BROWSER_MAX_DRIVES;

	found = 0;
	for (i = 0; i < max_drives; i++) {
#ifdef EXFAT
		usb_path[3] = '0' + i;
#else
		usb_path[4] = '0' + i;
#endif
		snprintf(probe_status, sizeof(probe_status), "Checking USB root %s", usb_path);
		DashStorageProbeStatus(probe_status);
		DPRINTF("[USB probe] begin %s\n", usb_path);
		stat_result = fileXioGetStatBounded(usb_path, &chk_stat, FILEXIO_STAT_TIMEOUT_MS);
		DPRINTF("[USB probe] end %s result=%d\n", usb_path, stat_result);
		snprintf(probe_status, sizeof(probe_status), "USB root %s returned %d", usb_path, stat_result);
		DashStorageProbeStatus(probe_status);
		if (stat_result < 0) {
			USB_mass_ix[i] = 0;
			continue;
		}
		USB_mass_ix[i] = '0' + i;
		found = 1;
	}  //ends for loop
	for (i = max_drives; i < 10; i++)
		USB_mass_ix[i] = 0;

	USB_mass_scanned = found;
	if (found)
		USB_mass_scan_time = Timer();
}

void scan_USB_mass(void)
{
	scanUsbMassDevices(0);
}
//------------------------------
//endfunc scan_USB_mass
//--------------------------------------------------------------
int prepareUsbRootBrowse(void)
{
	int attempt, first_unit, unit;
	u64 now = Timer();

	/* A completed two-drive probe already validated both mounts. When the
	 * dashboard immediately opens the generic USB root, don't issue another
	 * pair of fileXioGetStat probes just to repeat that discovery.
	 * Keep this fast path short-lived: hotplug and stale mounts still probe. */
	if (USB_mass_scanned && USB_mass_ix[0] && USB_mass_ix[1] &&
	    now >= USB_mass_scan_time &&
	    now - USB_mass_scan_time <= USB_DISCOVERY_SETTLE_MS)
		return 0;

	first_unit = -1;
	for (attempt = 0; attempt < USB_DISCOVERY_ATTEMPTS; attempt++) {
		scanUsbMassDevices(1);
		first_unit = -1;
		for (unit = 0; unit < USB_BROWSER_MAX_DRIVES; unit++) {
			if (USB_mass_ix[unit]) {
				first_unit = unit;
				break;
			}
		}
		/* One mounted unit is enough to open the USB root. A second drive is
		 * picked up by the regular refresh on entry instead of costing every
		 * single-drive boot two extra settle rounds. */
		if (first_unit >= 0 || attempt == USB_DISCOVERY_ATTEMPTS - 1)
			break;
		waitUsbDiscoverySettle();
	}

	return first_unit;
}

//------------------------------
//endfunc prepareUsbRootBrowse
//--------------------------------------------------------------
static int addRootUsbDeviceEntry(FILEINFO *files, int nfiles, int unit)
{
	if (unit < 0) {
		strcpy(files[nfiles].name, "usb:");
	} else if (unit <= 9) {
		snprintf(files[nfiles].name, sizeof(files[nfiles].name), "usb%d:", unit);
	} else
		return nfiles;

	files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;

	return nfiles;
}

static int addRootUsbDeviceEntries(FILEINFO *files, int nfiles)
{
	int i, added;

	added = 0;
	if (USB_mass_scanned) {
		for (i = 0; (i < USB_mass_max_drives) && (i < USB_BROWSER_MAX_DRIVES); i++) {
			if (USB_mass_ix[i] == 0)
				continue;

			nfiles = addRootUsbDeviceEntry(files, nfiles, i);
			added = 1;
		}
	}

	if (!added)
		nfiles = addRootUsbDeviceEntry(files, nfiles, -1);

	return nfiles;
}

static int isMx4sioRootPath(const char *path)
{
	if (path == NULL)
		return FALSE;

	return (!strcmp(path, "mx4sio:") || !strcmp(path, "mx4sio:/") ||
	        !strcmp(path, "mx4sio0:") || !strcmp(path, "mx4sio0:/"));
}

void discardNextMx4sioRootListing(const char *path)
{
	if (isMx4sioRootPath(path))
		discard_next_mx4sio_root_listing = 1;
}

static int memoryCardResultIndicatesPresent(int ret)
{
	return (ret == -1 || ret == 0);
}

static int rootMemoryCardExists(int port)
{
	if (port < 0 || port > 1)
		return FALSE;

	if (boot_show_all_devices || setting == NULL || !setting->Hide_MCMMCE)
		return TRUE;

	return root_mc_present[port];
}

/* The next card to poll: mc0 and mc1, plus mc2-mc7 behind an open multitap. */
static void rootMcPollNext(void)
{
	do
		root_mc_poll_port = (root_mc_poll_port + 1) % MC_UNITS;
	while (!mcUnitAvailable(root_mc_poll_port));
}

/* A request with no trustworthy result keeps the slot's last-known state but
 * still moves on to the other slot, so one unresponsive slot (for example
 * slot 2 while the MX4SIO stack owns it) can never starve the other. */
static void rootMcPollFailed(void)
{
	if (root_mc_failures[root_mc_poll_port] < ROOT_MC_POLL_FAIL_LIMIT)
		root_mc_failures[root_mc_poll_port]++;
	rootMcPollNext();
}

int pollRootMemoryCardDevices(void)
{
	int result, sync, changed, start_ret;

	if (root_mc_poll_active) {
		sync = mcSync(1, NULL, &result);
		if (sync == 0)
			return FALSE;

		root_mc_poll_active = 0;
		root_mc_next_poll_time = Timer() + ROOT_MC_POLL_INTERVAL_MS;
		if (sync < 0) {
			rootMcPollFailed();
			return FALSE;
		}

		changed = (root_mc_present[root_mc_poll_port] != memoryCardResultIndicatesPresent(result));
		root_mc_present[root_mc_poll_port] = memoryCardResultIndicatesPresent(result);
		root_mc_polled[root_mc_poll_port] = 1;
		root_mc_failures[root_mc_poll_port] = 0;
		root_mc_known_type[root_mc_poll_port] = root_mc_present[root_mc_poll_port] ? root_mc_poll_type : 0;
		root_mc_known_free[root_mc_poll_port] = root_mc_present[root_mc_poll_port] ? root_mc_poll_free : -1;
		rootMcPollNext();
		return changed;
	}

#ifdef ETH
	/* FTP's filesystem calls and MCSERV share MCMAN's card/cache state, and
	 * FTP keeps running behind the dashboard. A request already in flight may
	 * finish above; start no new one while FTP is resident. Presence stays
	 * cached. From saildot4k/Launchstation 7b2c2cd. */
	if (isFtpServerRunning() || isSmbServerRunning())
		return FALSE;
#endif
	if (Timer() < root_mc_next_poll_time)
		return FALSE;
	/* Never poll through an unbound card client. Opening a card retries the
	 * start; presence stays as last known meanwhile. */
	if (!isMemoryCardRpcReady())
		return FALSE;
	/* The device list can outlive an initial busy-skip in mcMultitapRefresh().
	 * Retry at this poll boundary or its multitap units stay unavailable. */
	mcMultitapRefresh();
	/* Polling must never reset MX4SIO or send mc1 requests through its
	 * SIO2 hooks. Explicit browsing performs the foreground stack switch. */
	if (!mcUnitAvailable(root_mc_poll_port) ||
	    (MC_UNIT_PORT(root_mc_poll_port) == 1 && !isPathDeviceStackLoaded("mc1:/"))) {
		rootMcPollNext(); /* reach mc2/mc4/mc6 behind a multitap on the other port */
		return FALSE;
	}

	start_ret = mcGetInfo(MC_UNIT_PORT(root_mc_poll_port), MC_UNIT_SLOT(root_mc_poll_port),
	                      &root_mc_poll_type, &root_mc_poll_free, &root_mc_poll_format);
	if (start_ret == 0)
		root_mc_poll_active = 1;
	else {
		root_mc_next_poll_time = Timer() + ROOT_MC_POLL_INTERVAL_MS;
		rootMcPollFailed();
	}

	return FALSE;
}

//------------------------------
//endfunc addRootUsbDeviceEntries
//--------------------------------------------------------------
int readGENERIC(const char *path, FILEINFO *info, int max)
{
	iox_dirent_t record;
	int n = 0, dd = -1, read_ret = 0;
	dir_complete = 0;  //These drivers cannot distinguish a short read from EOF.

	dd = fileXioDopen(path);
	dirOpenResult(dd);
	if (dd < 0)
		goto exit;  //exit if error opening directory
	/* BDM (FAT, exFAT) ends a folder with 0, while MMCE ends every folder
	 * with -1. Record negative dread results on non-MMCE paths as read errors. */
	while ((read_ret = fileXioDread(dd, &record)) > 0) {
		/* a driver that fills the whole name leaves no terminator */
		if (!memchr(record.name, 0, sizeof(record.name))) {
			dirReadFailed(-EINVAL);
			break;
		}
		if ((FIO_S_ISDIR(record.stat.mode)) && (!strcmp(record.name, ".") || !strcmp(record.name, "..")))
			continue;  //Skip entry if pseudo-folder "." or ".."

		strcpy(info[n].name, record.name);
		clearMcTable(&info[n].stats);
		if (FIO_S_ISDIR(record.stat.mode)) {
			info[n].stats.AttrFile = MC_ATTR_norm_folder;
		} else if (FIO_S_ISREG(record.stat.mode)) {
			info[n].stats.AttrFile = MC_ATTR_norm_file;
			info[n].stats.FileSizeByte = record.stat.size;
			info[n].stats.Reserve2 = record.stat.hisize;
		} else {
			DPRINTF("%s:UNKNOWN_FILEMODE:('%s', 0x%x, siz:%d, attr:%d)\n", record.name, record.stat.mode, record.stat.size, record.stat.attr);
			continue;  //Skip entry which is neither a file nor a folder
		}
		snprintf((char *)info[n].stats.EntryName, 32, "%.31s", info[n].name);
		memcpy((void *)&info[n].stats._Create, record.stat.ctime, 8);
		memcpy((void *)&info[n].stats._Modify, record.stat.mtime, 8);
		n++;
		if (n == max)
			break;
	}  //ends while
	if (read_ret < 0 && strncmp(path, "mmce", 4) != 0)
		dirReadFailed(read_ret);
	size_valid = 1;
	time_valid = 1;

exit:
	if (dd >= 0)
		fileXioDclose(dd);  //Close directory if opened above
	return n;
}
//------------------------------
//endfunc readGENERIC
//--------------------------------------------------------------
#ifdef MX4SIO
static void drainGENERIC(const char *path)
{
	iox_dirent_t record;
	int dd;

	if ((dd = fileXioDopen(path)) < 0)
		return;
	while (fileXioDread(dd, &record) > 0) {
	}
	fileXioDclose(dd);
}
#endif

#if defined(ETH) || defined(UDPFS)
char *makeHostPath(char *dp, char *sp)
{
#ifdef ETH
	int i;
	const char *src;
	char tmp[MAX_PATH];

	if (!strncmp(sp, "host:", 5)) {
		src = sp + 5;
		if (*src == '/')
			src++;
		snprintf(tmp, sizeof(tmp), "host:%s", src);

		if (!host_use_Bsl)
			return strcpy(dp, tmp);

		strcpy(dp, tmp);
		for (i = 5; dp[i] != '\0'; i++)
			if (dp[i] == '/')
				dp[i] = '\\';
		return dp;
	}
#endif
#ifdef UDPFS
	if (!strncmp(sp, "udpfs:", 6))
		goto copy_passthrough;
#endif

copy_passthrough:
	if (dp != sp)
		strcpy(dp, sp);
	return dp;
}
#endif
//--------------------------------------------------------------
char *makeFslPath(char *dp, char *sp)
{
	int i;
	char ch;

	for (i = 0; i < MAX_PATH - 1; i++) {
		ch = sp[i];
		if (ch == '\\')
			dp[i] = '/';
		else
			dp[i] = ch;
		if (!ch)
			break;
	}
	return dp;
}
//--------------------------------------------------------------
#if defined(ETH) || defined(UDPFS)
#ifdef UDPFS
static int initUDPFS(void)
{
	int fd, ret;

	ret = load_udpfs();
	host_error = 1;
	host_elflist = 0;
	host_ready = 1;
	if (!ret) return -ENODEV;
	fd = fileXioDopen("udpfs:/");
	if (fd < 0) return fd;
	ret = fileXioDclose(fd);
	if (ret < 0) return ret;
	host_error = 0;
	return 0;
}
#endif

#ifdef ETH
void initHOST(void)
{
	int fd;

	load_ps2host();
	host_error = 0;
	if ((fd = fileXioOpen("host:elflist.txt", FIO_O_RDONLY, 0)) >= 0) {
		fileXioClose(fd);
		host_elflist = 1;
	} else {
		host_elflist = 0;
		if ((fd = fileXioDopen("host:")) >= 0)
			fileXioDclose(fd);
		else
			host_error = 1;
	}
	host_ready = 1;
}
#endif
#ifdef ETH
int readHOST(const char *path, FILEINFO *info, int max)
{
	iox_dirent_t hostcontent;
	int hfd, rv, hostcount = 0;
	char host_path[MAX_PATH];
	char Win_path[MAX_PATH];

	initHOST();
	snprintf(host_path, MAX_PATH, "%s", path);

	if (!strncmp(path, "host:/", 6))
		strcpy(host_path + 5, path + 6);
	if (host_elflist && !strcmp(host_path, "host:")) {
		int size, contentptr;
		char *elflisttxt, elflistchar;
		char host_next[MAX_PATH];

		hfd = fileXioOpen("host:elflist.txt", FIO_O_RDONLY, 0);
		dirOpenResult(hfd);  //the list stands in for the root folder
		if (hfd < 0)
			return 0;
		if ((size = fileXioLseek(hfd, 0, SEEK_END)) <= 0) {
			if (size < 0)
				dirReadFailed(size);
			fileXioClose(hfd);
			return 0;
		}
		if ((elflisttxt = (char *)memalign(64, size)) == NULL) {
			dirReadFailed(-ENOMEM);
			fileXioClose(hfd);
			return 0;
		}
		if ((rv = fileXioLseek(hfd, 0, SEEK_SET)) >= 0)
			rv = fileXioRead(hfd, elflisttxt, size);
		fileXioClose(hfd);
		if (rv != size) {  //a failed seek or read, or a short read
			dirReadFailed(rv);
			free(elflisttxt);
			return 0;
		}
		contentptr = 0;
		for (rv = 0; rv <= size; rv++) {
			elflistchar = (rv < size) ? elflisttxt[rv] : 0x0a;  //the end of the list ends its last line
			if (elflistchar == 0x0a) {
				host_next[contentptr] = 0;
				snprintf(host_path, sizeof(host_path), "host:%.*s", (int)(sizeof(host_path) - sizeof("host:")), host_next);
				clearMcTable(&info[hostcount].stats);
				if ((hfd = fileXioOpen(makeHostPath(Win_path, host_path), FIO_O_RDONLY, 0)) >= 0) {
					fileXioClose(hfd);
					info[hostcount].stats.AttrFile = MC_ATTR_norm_file;
					makeFslPath(info[hostcount++].name, host_next);
				} else if ((hfd = fileXioDopen(Win_path)) >= 0) {
					fileXioDclose(hfd);
					info[hostcount].stats.AttrFile = MC_ATTR_norm_folder;
					makeFslPath(info[hostcount++].name, host_next);
				}
				contentptr = 0;
				if (hostcount > max)
					break;
			} else if ((elflistchar != 0x0d) && (contentptr < (MAX_PATH - 1))) {
				host_next[contentptr++] = elflistchar;
			}
		}
		free(elflisttxt);
		return hostcount - 1;
	}

	hfd = fileXioDopen(makeHostPath(Win_path, host_path));
	dirOpenResult(hfd);
	if (hfd < 0)
		return 0;
	strcpy(host_path, Win_path);
	/* The host returns 1 per entry and 0 at the end. A negative result (-1
	 * when the network is down) is a failed read and leaves no new entry. */
	while ((rv = fileXioDread(hfd, &hostcontent)) > 0) {
		/* a driver that fills the whole name leaves no terminator */
		if (!memchr(hostcontent.name, 0, sizeof(hostcontent.name))) {
			dirReadFailed(-EINVAL);
			break;
		}
		if (strcmp(hostcontent.name, ".") && strcmp(hostcontent.name, "..")) {
			size_valid = 1;
			time_valid = 1;
			snprintf(Win_path, MAX_PATH - 1, "%s%s", host_path, hostcontent.name);
			strcpy(info[hostcount].name, hostcontent.name);
			clearMcTable(&info[hostcount].stats);

			if (!(hostcontent.stat.mode & FIO_S_IFDIR))  //if not a directory
				info[hostcount].stats.AttrFile = MC_ATTR_norm_file;
			else
				info[hostcount].stats.AttrFile = MC_ATTR_norm_folder;

			info[hostcount].stats.FileSizeByte = hostcontent.stat.size;
			info[hostcount].stats.Reserve2 = hostcontent.stat.hisize;  //taking an unused(?) unknown for the high bits
			memcpy((void *)&info[hostcount].stats._Create, hostcontent.stat.ctime, 8);
			info[hostcount].stats._Create.Year += 1900;
			memcpy((void *)&info[hostcount].stats._Modify, hostcontent.stat.mtime, 8);
			info[hostcount].stats._Modify.Year += 1900;
			hostcount++;
			if (hostcount >= max)
				break;
		}
	}
	if (rv < 0)
		dirReadFailed(rv);
	fileXioDclose(hfd);
	strcpy(info[hostcount].name, "\0");
	return hostcount;
}
#endif
#if defined(UDPFS) || defined(SMB)
/* Lists a network folder. Unlike readGENERIC it returns the error of a
 * failed open or read, so a partial listing is never taken as complete. */
static int readNetDir(const char *path, FILEINFO *info, int max, int *open_failed)
{
	iox_dirent_t dirent;
	int fd, ret, close_ret, count = 0;

	if ((fd = fileXioDopen(path)) < 0) {
		*open_failed = 1;
		return fd;
	}
	dirOpenResult(fd);

	while ((ret = fileXioDread(fd, &dirent)) > 0) {
		/* a driver that fills the whole name leaves no terminator */
		if (!memchr(dirent.name, 0, sizeof(dirent.name))) {
			ret = -EINVAL;
			break;
		}
		if (strcmp(dirent.name, ".") && strcmp(dirent.name, "..")) {
			size_valid = 1;
			time_valid = 1;
			strcpy(info[count].name, dirent.name);
			clearMcTable(&info[count].stats);

			if (!(dirent.stat.mode & FIO_S_IFDIR))
				info[count].stats.AttrFile = MC_ATTR_norm_file;
			else
				info[count].stats.AttrFile = MC_ATTR_norm_folder;

			info[count].stats.FileSizeByte = dirent.stat.size;
			info[count].stats.Reserve2 = dirent.stat.hisize;
			memcpy((void *)&info[count].stats._Create, dirent.stat.ctime, 8);
			memcpy((void *)&info[count].stats._Modify, dirent.stat.mtime, 8);
			count++;
			if (count >= max)
				break;
		}
	}
	close_ret = fileXioDclose(fd);
	/* A partial listing cannot authorize a successful copy or move. */
	if (ret < 0) return ret;
	if (close_ret < 0) return close_ret;
	strcpy(info[count].name, "\0");
	return count;
}
#endif
#ifdef UDPFS
int readUDPFS(const char *path, FILEINFO *info, int max)
{
	int ret;

	udpfs_dir_open_failed = 0;
	ret = initUDPFS();
	if (ret < 0) {
		udpfs_dir_open_failed = 1;
		return ret;
	}
	return readNetDir(path, info, max, &udpfs_dir_open_failed);
}
#endif
#ifdef SMB
/* smb: (SMB2/SMB3), smbold: (SMB1) and nfs: (NFSv4.0). The drivers are loaded on the UI
 * thread only (filerPrepareDirRead); a dashboard worker listing an
 * unloaded device gets -ENODEV rather than loading IOP modules itself. */
int readSMB(const char *path, FILEINFO *info, int max)
{
	char active[MAX_PATH];
	int version = smbPathKind(path);
	int root;
	int n;

	smb_dir_open_failed = 0;
	if (version == SMB_PATH_V2) {
		if (!smbSharesActivePath(path, active, sizeof(active))) {
			smb_dir_open_failed = 1;
			return -ENAMETOOLONG;
		}
		path = active;
		version = smbPathKind(path);
	}
	root = smbIsRootPath(path);
	if (version == SMB_PATH_V2 && root && !dashWorkerOnThread() &&
	    smbSharesConfigured(SMB_PATH_V2) == 0 && smbSharesConfigured(SMB_PATH_V1) > 0) {
		if (isSmbDriverLoaded(SMB_PATH_V1) || load_smb(SMB_PATH_V1)) {
			smbSharesConnect(SMB_PATH_V1, 1);
			if (smbSharesConnectedCount(SMB_PATH_V1) > 0)
				return 0;
		}
		smb_dir_open_failed = 1;
		return -ENOTCONN;
	}
	if (version == SMB_PATH_V2 && root && smbSharesKnown(SMB_PATH_V2) == 0 &&
	    smbSharesConnectedCount(SMB_PATH_V1) > 0)
		return 0;
	if (!isSmbDriverLoaded(version)) {
		if (dashWorkerOnThread() || !load_smb(version)) {
			/* The dashboard builds the SMB1 row independently of SMB2. */
			if (version == SMB_PATH_V2 && root && smbSharesConnectedCount(SMB_PATH_V1) > 0)
				return 0;
			smb_dir_open_failed = 1;
			return -ENODEV;
		}
	}
	if (root && !dashWorkerOnThread()) {
		/* opening the device root retries failed shares (rate limited);
		 * never on the dashboard worker: the retry rewrites the share table
		 * the UI thread reads, and blocks on IOP connects */
		smbSharesConnect(version, 1);
	}
	if (version == SMB_PATH_V1 && smbSharesConnectedCount(SMB_PATH_V1) == 0) {
		/* smbman has no root of its own: without a share there is nothing */
		smb_dir_open_failed = 1;
		return -ENOTCONN;
	}
	if (version == SMB_PATH_V2 && root && smbSharesConnectedCount(SMB_PATH_V2) == 0 &&
	    smbSharesConnectedCount(SMB_PATH_V1) > 0)
		return 0;
	n = readNetDir(path, info, max, &smb_dir_open_failed);
	if (root && n == 0 && smbSharesConnectedCount(version) == 0)
		smb_dir_open_failed = 1;
	return n;
}
#endif
#endif
//------------------------------
//endfunc readHOST/readUDPFS
//--------------------------------------------------------------
/* Lists up to max entries of a folder through the reader for its device,
 * recording for getDirComplete() whether the folder could be read. */
static int listDir(const char *path, FILEINFO *info, int max)
{
	int n;

	dir_opened = dir_read_error = 0;
	dir_complete = 1;
	dir_open_error = -ENODEV;  //until a reader opens the folder or says why not
	if (!strncmp(path, "mc", 2))
		n = readMC(path, info, max);
#ifdef XFROM
	else if (!strncmp(path, "xfrom", 5))
		n = readXFROM(path, info, max);
#endif
	else if (!strncmp(path, "hdd", 3))
		n = readHDD(path, info, max);
#ifdef DVRP
	else if (console_is_PSX && !strncmp(path, "dvr_hdd", 7))
		n = readHDDDVRP(path, info, max);
#endif
	else if (!strncmp(path, "mass", 4)) {
		int force_usb_scan = (!strcmp(path, "mass:") || !strcmp(path, "mass:/"));
#ifdef EXFAT
		char usb_path[MAX_PATH];

		if (mapMassPathToFatFsPath(path, usb_path) < 0)
			return 0;
		if (force_usb_scan)
			scanUsbMassDevices(1);
		n = readGENERICWithFirstOpenRetry(usb_path, info, max, 2000);
#else
		if (force_usb_scan)
			scanUsbMassDevices(1);
		else if (!USB_mass_scanned)
			scan_USB_mass();
		n = readGENERICWithFirstOpenRetry(path, info, max, 2000);
#endif
		if (force_usb_scan)
			scanUsbMassDevices(1);
	}
	else if (!strncmp(path, "usb", 3)) {
		char usb_path[MAX_PATH];
		int force_usb_scan = (!strcmp(path, "usb:") || !strcmp(path, "usb:/"));

		if (mapUsbPathToFatFsPath(path, usb_path) < 0)
			return 0;
		if (force_usb_scan)
			scanUsbMassDevices(1);
		else if (!USB_mass_scanned)
			scan_USB_mass();
		n = readGENERICWithFirstOpenRetry(usb_path, info, max, 2000);
		if (force_usb_scan)
			scanUsbMassDevices(1);
	}
	else if (isAtaPath(path)) {
		char ata_path[MAX_PATH];
		const char *read_path;
#ifdef EXFAT
		u64 wait_start;
		u64 backoff_start;
		int dd;
		int is_ata_root;
		int wait_budget_ms;
		int path_ready;

		loadAtaModules();
		read_path = canonicalizeAtaPath(path, ata_path);
		is_ata_root = (!strncmp(read_path, "ata", 3) && read_path[3] >= '0' && read_path[3] <= '9' && read_path[4] == ':' &&
		               (read_path[5] == '\0' || (read_path[5] == '/' && read_path[6] == '\0')));
		wait_budget_ms = is_ata_root ? 2000 : 750;
#else
		read_path = canonicalizeAtaPath(path, ata_path);
#endif
		n = readGENERIC(read_path, info, max);
#ifdef EXFAT
		// First browse after loading ATA_BD can race module/device readiness.
		// Retry briefly so ataN:/ populates on first open instead of requiring re-entry.
		if (n == 0 && wait_budget_ms > 0) {
			wait_start = Timer();
			while (Timer() < wait_start + wait_budget_ms) {
				path_ready = 0;

				dd = fileXioDopen(read_path);
				if (dd >= 0) {
					fileXioDclose(dd);
					path_ready = 1;
				}

				if (path_ready) {
					n = readGENERIC(read_path, info, max);
					if (n > 0)
						break;
					if (!is_ata_root)
						break;
				}

				// Avoid tight spinning while IOP-side BDM mount events settle.
				backoff_start = Timer();
				while (Timer() < backoff_start + 100) {
				}
			}
		}
#endif
	}
	else if (!strncmp(path, "cdfs", 4)) {
		dir_complete = 0;
		loadCdModules();
		n = readCD(path, info, max);
	}
#if defined(ETH) || defined(UDPFS)
#ifdef ETH
	else if (!strncmp(path, "host", 4))
		n = readHOST(path, info, max);
#endif
#ifdef UDPFS
	else if (!strncmp(path, "udpfs", 5))
		n = readUDPFS(path, info, max);
#endif
#ifdef SMB
	else if (smbPathKind(path) != SMB_PATH_NONE)
		n = readSMB(path, info, max);
#endif
#endif
#ifdef MMCE
	else if (!strncmp(path, "mmce", 4)) {
		loadMmceModules();
		n = readGENERIC(path, info, max);
	}
#endif
#ifdef MX4SIO
	else if (!strncmp(path, "mx4sio", 6)) {
		char indexed_path[MAX_PATH];
		char indexed_path_alt[MAX_PATH];
		char path_alt[MAX_PATH];
		const char *suffix;
		u64 wait_start;
		u64 backoff_start;
		int is_root;
		int wait_budget_ms;
		int path_ready;
		int indexed_ready;
		int dd;
		int has_indexed_path = 0;
		int has_indexed_path_alt = 0;
		int has_path_alt = 0;

		if (!mx4sio_driver_running)
			if (!loadMx4sioModules())
				return 0;

		is_root = isMx4sioRootPath(path);
		wait_budget_ms = is_root ? 2000 : 750;

		indexed_path[0] = '\0';
		indexed_path_alt[0] = '\0';
		path_alt[0] = '\0';

		if (is_root) {
			if (!strcmp(path, "mx4sio:"))
				strcpy(path_alt, "mx4sio:/");
			else
				strcpy(path_alt, "mx4sio:");
			has_path_alt = 1;
		}

		if (is_root && discard_next_mx4sio_root_listing) {
			discard_next_mx4sio_root_listing = 0;
			drainGENERIC(path);
		}

		n = readGENERIC(path, info, max);
		if ((n == 0) && has_path_alt)
			n = readGENERIC(path_alt, info, max);

		if (path[6] == ':') {
			suffix = path + 7;
			if (*suffix == '\0') {
				/*
				 * Some stacks accept "mx4sio0:", others need "mx4sio0:/".
				 * Probe both forms for first-open compatibility.
				 */
				strcpy(indexed_path, "mx4sio0:");
				strcpy(indexed_path_alt, "mx4sio0:/");
				has_indexed_path = 1;
				has_indexed_path_alt = 1;
			} else {
				/* Try indexed typed-device form for stacks that require explicit unit number. */
				snprintf(indexed_path, sizeof(indexed_path), "mx4sio0:%s", suffix);
				has_indexed_path = 1;
				if (!strcmp(suffix, "/")) {
					strcpy(indexed_path_alt, "mx4sio0:");
					has_indexed_path_alt = 1;
				}
			}
		}

		if ((n == 0) && has_indexed_path)
			n = readGENERIC(indexed_path, info, max);
		if ((n == 0) && has_indexed_path_alt)
			n = readGENERIC(indexed_path_alt, info, max);

		/* First browse after loading MX4SIO can race mount readiness; retry briefly. */
		if (n == 0 && wait_budget_ms > 0) {
			wait_start = Timer();
			while (Timer() < wait_start + wait_budget_ms) {
				path_ready = 0;
				indexed_ready = 0;

				dd = fileXioDopen(path);
				if (dd >= 0) {
					fileXioDclose(dd);
					path_ready = 1;
				}

				if (indexed_path[0] != '\0') {
					dd = fileXioDopen(indexed_path);
					if (dd >= 0) {
						fileXioDclose(dd);
						indexed_ready = 1;
					}
				}
				if (!indexed_ready && indexed_path_alt[0] != '\0') {
					dd = fileXioDopen(indexed_path_alt);
					if (dd >= 0) {
						fileXioDclose(dd);
						indexed_ready = 1;
					}
				}

				if (path_ready || indexed_ready) {
					n = 0;
					if (path_ready)
						n = readGENERIC(path, info, max);
					if (n == 0 && has_path_alt)
						n = readGENERIC(path_alt, info, max);
					if (n == 0 && indexed_ready) {
						n = readGENERIC(indexed_path, info, max);
						if (n == 0 && indexed_path_alt[0] != '\0')
							n = readGENERIC(indexed_path_alt, info, max);
					}
					if (n > 0 || !is_root)
						break;
				}

				backoff_start = Timer();
				while (Timer() < backoff_start + 100) {
				}
			}
		}
	}
#endif
#ifdef ILINK
	else if (!strncmp(path, "ilink", 5)) {
		/*
		 * The iLink stack mounts a normal BDM/FatFs filesystem, but this
		 * dispatcher previously had no iLink case at all. The DEVICES
		 * screen could successfully probe ilink:/ and then File Browser
		 * immediately fell through to "return 0", making a mounted disk
		 * look empty.
		 *
		 * Keep classic-browser demand loading, while the dashboard path
		 * normally arrives here with the stack already prepared on the UI
		 * thread by filerPrepareDirRead().
		 */
		if (!isPathDeviceStackLoaded(path) && !loadIlinkModules())
			return 0;
		n = readGENERICWithFirstOpenRetry(path, info, max, 3000);
	}
#endif
	else if (isPcCardCfPath(path)) {
		char cf_path[MAX_PATH];
		const char *read_path = canonicalizePcCardCfPath(path, cf_path);
		if (!isPathDeviceStackLoaded(path) && !loadPcCardCfModules())
			return 0;
		if (!isPcCardCfOnline())
			return 0;
		n = readGENERICWithFirstOpenRetry(read_path, info, max, 2000);
		if (!isPcCardCfOnline()) {
			/* the card went offline during the read: FAT ends that read early
			 * with no error, so the listing may be cut short */
			dirReadFailed(-ENODEV);
			return 0;
		}
	}
	else if (!strncmp(path, "vmc", 3))
		n = readVMC(path, info, max);
	else
		return 0;

	return n;
}

/* Lists a folder to show it: a folder that cannot be opened or read shows
 * what was read (often nothing), and a larger one its first MAX_ENTRY - 2
 * entries. Network readers return their error instead. */
int getDir(const char *path, FILEINFO *info)
{
	return listDir(path, info, MAX_ENTRY - 2);
}

/* Lists a folder for a caller that acts on all of it (copy, delete, Get
 * Size). Returns the number of entries, or a negative error when the folder
 * could not be opened, a read failed partway, or it holds more than
 * MAX_ENTRY - 2 entries (-E2BIG). With 'more', a folder that holds more
 * returns its first MAX_ENTRY - 1 entries and sets *more instead, for a
 * caller that removes them and lists again. 'info' holds MAX_ENTRY entries. */
int getDirComplete(const char *path, FILEINFO *info, int *more)
{
	int n = listDir(path, info, MAX_ENTRY - 1);
	if (n < 0 || dir_read_error < 0 || !dir_opened || n > MAX_ENTRY - 2)
		dir_complete = 0;

	if (more != NULL)
		*more = 0;
	if (n < 0)
		return n;
	if (dir_read_error < 0)
		return dir_read_error;
	if (!dir_opened)
		return dir_open_error;
	if (n > MAX_ENTRY - 2) {  //a reader stops at max, so there can be more
		if (more == NULL)
			return -E2BIG;
		*more = 1;
	}
	return n;
}
//--------------------------------------------------------------
int setFileList(const char *path, const char *ext, FILEINFO *files, int cnfmode)
{
	int nfiles, i, j, ret, allow_usb_devices;

	size_valid = 0;
	time_valid = 0;
	nfiles = 0;
	if (path[0] == 0) {
		//-- Start case for browser root pseudo folder with device links --
		if (USB_mass_scanned)  //if mass drives were scanned in earlier browsing
			scan_USB_mass();   //then allow another scan here (timer dependent)
		allow_usb_devices = ((cnfmode != USBD_IRX_CNF) && (cnfmode != USBKBD_IRX_CNF) && (cnfmode != USBMASS_IRX_CNF));

		if (rootMemoryCardExists(0)) {
			strcpy(files[nfiles].name, "mc0:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
		if (rootMemoryCardExists(1)) {
			strcpy(files[nfiles].name, "mc1:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}

		if (allow_usb_devices) {
			nfiles = addRootUsbDeviceEntries(files, nfiles);
		}

#ifdef MMCE
		if (rootMemoryCardExists(0)) {
			strcpy(files[nfiles].name, "mmce0:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
		if (rootMemoryCardExists(1)) {
			strcpy(files[nfiles].name, "mmce1:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
#endif

#ifdef MX4SIO
		if (allow_usb_devices) {
			strcpy(files[nfiles].name, "mx4sio:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
#endif
#ifdef ILINK
		if (allow_usb_devices && consoleHasIlink()) {
			strcpy(files[nfiles].name, "ilink:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
#endif

		if (shouldShowHddDevice(0)) {
			strcpy(files[nfiles].name, "hdd0:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
		if (shouldShowHddDevice(1)) {
			strcpy(files[nfiles].name, "hdd1:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}

#ifdef EXFAT
		if (allow_usb_devices && (isPcCardCfEligible() || boot_show_all_devices)) {
			strcpy(files[nfiles].name, "cf:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
#endif
#ifdef DVRP
		if (console_is_PSX || boot_show_all_devices) {
			strcpy(files[nfiles].name, "dvr_hdd0:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
#endif
#ifdef XFROM
		if (console_is_PSX || boot_show_all_devices) {
			strcpy(files[nfiles].name, "xfrom0:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
#endif

#ifdef EXFAT
		if (allow_usb_devices && shouldShowAtaDevice(0)) {
			strcpy(files[nfiles].name, "ata0:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
		if (allow_usb_devices && shouldShowAtaDevice(1)) {
			strcpy(files[nfiles].name, "ata1:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		}
#endif

			strcpy(files[nfiles].name, "cdfs:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;

			if (!cnfmode) {
				//This condition blocks selecting any CONFIG items on PC
				//or in a virtual memory card
#ifdef ETH
				strcpy(files[nfiles].name, "host:");
				files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
#endif
				if (vmcMounted[0]) {
					strcpy(files[nfiles].name, "vmc0:");
					files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
				}
				if (vmcMounted[1]) {
					strcpy(files[nfiles].name, "vmc1:");
					files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
				}
			}
#ifdef UDPFS
			strcpy(files[nfiles].name, "udpfs:");
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
#endif
#ifdef SMB
			/* smbold: only when SMB2.CNF has a VERSION = 1 share; the read
			 * touches no network but probes the memory cards, so while the
			 * dashboard worker owns IO only the cached flag is safe */
			strcpy(files[nfiles].name, SMB_DEVICE_V2);
			files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
			if (dashWorkerIoBusy() ? smbSharesKnown(SMB_PATH_V1)
			                       : smbSharesConfigured(SMB_PATH_V1)) {
				strcpy(files[nfiles].name, SMB_DEVICE_V1);
				files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
			}
			/* nfs: only when the config has an NFS share, read the same way */
			if (dashWorkerIoBusy() ? smbSharesKnown(SMB_PATH_NFS)
			                       : smbSharesConfigured(SMB_PATH_NFS)) {
				strcpy(files[nfiles].name, SMB_DEVICE_NFS);
				files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
			}
#endif
			if (cnfmode < 2) {
				//This condition blocks use of MISC pseudo-device for driver path picks.
				//And allows this device only for launch keys and for normal browsing.
				memset(&files[nfiles], 0, sizeof(files[nfiles]));
				nfiles++;
				strcpy(files[nfiles].name, LNG(MISC));
			files[nfiles].stats.AttrFile = sceMcFileAttrSubdir;
			nfiles++;
		}
		for (i = 0; i < nfiles; i++)
			files[i].title[0] = 0;
		vfreeSpace = FALSE;
		//-- End case for browser root pseudo folder with device links --
	} else if (!strcmp(path, setting->Misc)) {
		//-- Start case for MISC command pseudo folder with function links --
		nfiles = 0;
		strcpy(files[nfiles].name, "..");
		files[nfiles++].stats.AttrFile = sceMcFileAttrSubdir;
		if (cnfmode) {  //Stop recursive FileBrowser entry, only allow it for launch keys
			strcpy(files[nfiles].name, LNG(FileBrowser));
			files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		}
		strcpy(files[nfiles].name, DashMiscCommandName());
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(PS2Browser));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(PS2Disc));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
#ifdef ETH
		/* Keep the classic MISC pseudo-folder in parity with the dashboard
		 * and MrRexD's FTP fork, so PS2Net/FTP can still be assigned to
		 * launch keys through the legacy path picker. */
		strcpy(files[nfiles].name, LNG(PS2Net));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
#endif
		strcpy(files[nfiles].name, LNG(PS2PowerOff));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(OSDSYS));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(HddManager));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(Exploit_Installer));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(TextEditor));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(Configure));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		//Next 2 lines add an optional font test routine
		strcpy(files[nfiles].name, LNG(ShowFont));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(Debug_Info));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(About_uLE));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(Build_Info));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		strcpy(files[nfiles].name, LNG(Reboot_IOP));
		files[nfiles++].stats.AttrFile = sceMcFileAttrFile;
		for (i = 0; i < nfiles; i++)
			files[i].title[0] = 0;
		//-- End case for MISC command pseudo folder with function links --
	} else {
		//-- Start case for normal folder with file/folder links --
		strcpy(files[0].name, "..");
		files[0].stats.AttrFile = sceMcFileAttrSubdir;
		nfiles = getDir(path, &files[1]);
		if (nfiles < 0) nfiles = 0;
		nfiles++;
		if (strcmp(ext, "*")) {
			for (i = j = 1; i < nfiles; i++) {
				if (files[i].stats.AttrFile & sceMcFileAttrSubdir)
					files[j++] = files[i];
				else {
					if (genCmpFileExt(files[i].name, ext))
						files[j++] = files[i];
				}
			}
			nfiles = j;
		}
		if (fileShowTitles() || (file_sort == 2)) {
			for (i = 1; i < nfiles; i++) {
				ret = filerGetGameTitle(path, &files[i], files[i].title);
				if (ret < 0)
					files[i].title[0] = 0;
			}
		}
		if (isHddRootPath(path) || !strcmp(path, "dvr_hdd0:/"))
			vfreeSpace = FALSE;
		else if (nfiles > 1)
			sort(&files[1], 0, nfiles - 2);
		//-- End case for normal folder with file/folder links --
	}
	return nfiles;
}
//------------------------------
//endfunc setFileList
//--------------------------------------------------------------
//End of file: filer.c
//--------------------------------------------------------------

//--------------------------------------------------------------
// Dashboard accessors (read-only views of state the browser already keeps).
//--------------------------------------------------------------
/* A new tap can contain different cards. Require a fresh reply before
 * exposing any of its extra slots. The caller has drained pending libmc I/O. */
void filerRootMcForgetMultitap(int port)
{
	int unit;

	for (unit = port + 2; unit < MC_UNITS; unit += 2) {
		root_mc_present[unit] = 0;
		root_mc_polled[unit] = 0;
		root_mc_failures[unit] = 0;
		root_mc_known_type[unit] = 0;
		root_mc_known_free[unit] = -1;
	}
}

int filerRootMcPresent(int port, int *type, int *free_kb)
{
	if (!mcUnitAvailable(port)) {
		if (type != NULL)
			*type = 0;
		if (free_kb != NULL)
			*free_kb = -1;
		return 0;
	}
	if (MC_UNIT_PORT(port) == 1 && !isPathDeviceStackLoaded("mc1:/")) {
		if (type != NULL)
			*type = 0;
		if (free_kb != NULL)
			*free_kb = -1;
		return -2; /* unresolved/selectable until browsing releases MX4SIO */
	}
	if (type != NULL)
		*type = root_mc_known_type[port];
	if (free_kb != NULL)
		*free_kb = root_mc_known_free[port];
	if (!root_mc_polled[port]) /* -2: never answered; opening it retries */
		return root_mc_failures[port] >= ROOT_MC_POLL_FAIL_LIMIT ? -2 : -1;
	return root_mc_present[port];
}

int filerUsbDriveMask(void)
{
	int i, mask = 0;

	if (!USB_mass_scanned)
		return 0;
	for (i = 0; i < USB_mass_max_drives && i < 10; i++)
		if (USB_mass_ix[i])
			mask |= 1 << i;
	return mask;
}

int filerUsbRefreshDriveMask(void)
{
	/* One physical-media refresh only. Dashboard startup/probe code supplies
	 * its own pacing so the UI can keep drawing between enumeration checks. */
	scanUsbMassDevices(1);
	return filerUsbDriveMask();
}

int filerUsbDriversLoaded(void)
{
	return USB_mass_loaded != 0;
}

int filerShowHddUnit(int unit)
{
	return shouldShowHddDevice(unit);
}

int filerShowAtaUnit(int unit)
{
	return shouldShowAtaDevice(unit);
}

/* Completes an outstanding asynchronous root MC poll so that other memory
 * card or fileXio traffic never overlaps a pending libmc request. */
void filerRootMcPollIdle(void)
{
	int result = 0, sync;

	if (!root_mc_poll_active)
		return;
	DashStorageProbeStatus("Waiting for memory card status");
	DPRINTF("[MC poll] drain begin port=%d\n", root_mc_poll_port);
	sync = mcSync(0, NULL, &result);
	DPRINTF("[MC poll] drain end port=%d sync=%d result=%d\n", root_mc_poll_port, sync, result);
	root_mc_poll_active = 0;
	root_mc_next_poll_time = Timer() + ROOT_MC_POLL_INTERVAL_MS;
	/* An unsuccessful completion has no trustworthy result. Preserve the
	 * last-known card state and let the periodic poll retry after settling. */
	if (sync <= 0)
		return;
	root_mc_polled[root_mc_poll_port] = 1;
	root_mc_failures[root_mc_poll_port] = 0;
	root_mc_present[root_mc_poll_port] = memoryCardResultIndicatesPresent(result);
	root_mc_known_type[root_mc_poll_port] = root_mc_present[root_mc_poll_port] ? root_mc_poll_type : 0;
	root_mc_known_free[root_mc_poll_port] = root_mc_present[root_mc_poll_port] ? root_mc_poll_free : -1;
	rootMcPollNext();
}
