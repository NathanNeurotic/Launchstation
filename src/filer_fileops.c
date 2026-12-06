#include "launchelf.h"
#include "filer_size_cache.h"
#include "filer_shared.h"
#include "init.h"
#include "bdmfs_reserve.h"

#ifdef ULE_DEBUG_BUILD
#ifndef FILEOP_TRACE
#define FILEOP_TRACE 1
#endif
#else
#undef FILEOP_TRACE
#define FILEOP_TRACE 0
#endif

static void ensurePathMemoryCardAccessible(const char *path)
{
	if (mcPathUnit(path) >= 0 && MC_UNIT_PORT(mcPathUnit(path)) == 1)
		ensureMemoryCardPortAccessible(1);
}

static int ensurePathPcCardCfOnline(const char *path)
{
	if (path != NULL && isPcCardCfPath(path) && !isPcCardCfOnline())
		return 0;
	return 1;
}

static void normalizePcCardCfPath(char *path, size_t path_size)
{
	char tmp[MAX_PATH];

	if (path == NULL || path_size == 0 || !isPcCardCfPath(path))
		return;
	if (!strncmp(path, "cf:", 3)) {
		snprintf(tmp, sizeof(tmp), "cf0:%s", path[3] ? path + 3 : "/");
		snprintf(path, path_size, "%s", tmp);
	} else if (!strncmp(path, "cf", 2) && path[2] >= '0' && path[2] <= '9' && path[3] == ':' && path[4] == '\0') {
		snprintf(tmp, sizeof(tmp), "cf%c:/", path[2]);
		snprintf(path, path_size, "%s", tmp);
	}
}

#if FILEOP_TRACE
#define FILEOP_TRACE_FD_SLOTS 128
typedef struct
{
	int fd;
	int is_dir;
	int mode;
	char path[MAX_PATH];
} FILEOP_FD_TRACE;

static FILEOP_FD_TRACE fileop_fd_trace[FILEOP_TRACE_FD_SLOTS];
static int fileop_fd_trace_inited = 0;

static const char *fileopTraceDisplayPath(const char *path, char *display_path, size_t display_path_size)
{
	int pfs_index;

	if (path == NULL)
		return "<null>";
	if (display_path == NULL || display_path_size == 0)
		return path;

	if (!strncmp(path, "pfs", 3) && path[3] >= '0' && path[3] <= '9' && path[4] == ':') {
		pfs_index = path[3] - '0';
		if (pfs_index >= 0 && pfs_index < MOUNT_LIMIT && mountedParty[pfs_index][0] != '\0') {
			snprintf(display_path, display_path_size, "%s:pfs%d:%s", mountedParty[pfs_index], pfs_index, path + 5);
			display_path[display_path_size - 1] = '\0';
			return display_path;
		}
	}

	snprintf(display_path, display_path_size, "%s", path);
	return display_path;
}

static void fileopTraceInit(void)
{
	int i;

	if (fileop_fd_trace_inited)
		return;
	for (i = 0; i < FILEOP_TRACE_FD_SLOTS; i++) {
		fileop_fd_trace[i].fd = -1;
		fileop_fd_trace[i].is_dir = 0;
		fileop_fd_trace[i].mode = 0;
		fileop_fd_trace[i].path[0] = '\0';
	}
	fileop_fd_trace_inited = 1;
}

static int fileopTraceFindSlotByFd(int fd)
{
	int i;

	for (i = 0; i < FILEOP_TRACE_FD_SLOTS; i++) {
		if (fileop_fd_trace[i].fd == fd)
			return i;
	}
	return -1;
}

static int fileopTraceAllocSlot(void)
{
	int i;

	for (i = 0; i < FILEOP_TRACE_FD_SLOTS; i++) {
		if (fileop_fd_trace[i].fd < 0)
			return i;
	}
	/* Fall back to a deterministic replacement slot when table is full. */
	return (fileop_fd_trace_inited ? 0 : -1);
}

static void fileopTraceSet(int fd, const char *path, int mode, int is_dir)
{
	int slot;
	char display_path[MAX_PATH];

	if (fd < 0)
		return;

	fileopTraceInit();
	slot = fileopTraceFindSlotByFd(fd);
	if (slot < 0)
		slot = fileopTraceAllocSlot();
	if (slot < 0)
		return;

	fileop_fd_trace[slot].fd = fd;
	fileop_fd_trace[slot].is_dir = is_dir;
	fileop_fd_trace[slot].mode = mode;
	if (path != NULL) {
		fileopTraceDisplayPath(path, display_path, sizeof(display_path));
		snprintf(fileop_fd_trace[slot].path, sizeof(fileop_fd_trace[slot].path), "%s", display_path);
	} else {
		fileop_fd_trace[slot].path[0] = '\0';
	}
}

static void fileopTraceClear(int fd)
{
	int slot;

	if (fd < 0)
		return;

	fileopTraceInit();
	slot = fileopTraceFindSlotByFd(fd);
	if (slot < 0)
		return;

	fileop_fd_trace[slot].fd = -1;
	fileop_fd_trace[slot].is_dir = 0;
	fileop_fd_trace[slot].mode = 0;
	fileop_fd_trace[slot].path[0] = '\0';
}

static const FILEOP_FD_TRACE *fileopTraceGet(int fd)
{
	int slot;

	fileopTraceInit();
	slot = fileopTraceFindSlotByFd(fd);
	if (slot < 0)
		return NULL;

	return &fileop_fd_trace[slot];
}

static void fileopTraceLogRw(const char *op, int fd, int size, int ret, u64 start, u64 end)
{
	const FILEOP_FD_TRACE *fd_info;
	const char *path = "<unknown>";
	u64 elapsed = (end >= start) ? (end - start) : 0;

	fd_info = fileopTraceGet(fd);
	if ((fd_info != NULL) && fd_info->path[0] != '\0')
		path = fd_info->path;

	printf("[FILEOP] %s fd=%d path=%s size=%d ret=%d dt=%llu ms\n",
	       op, fd, path, size, ret, (unsigned long long)elapsed);
}
#endif

void genLimObjName(char *uLE_path, int reserve)
{
	char *p, *q, *r;
	int limit = 256;                                            //enforce a generic limit of 256 characters
	int folder_flag = (uLE_path[strlen(uLE_path) - 1] == '/');  //flag folder object
	int overflow;

	if (!strncmp(uLE_path, "mc", 2) || !strncmp(uLE_path, "vmc", 3))
		limit = 32;  //enforce MC limit of 32 characters

	if (folder_flag)                         //if path ends with path separator
		uLE_path[strlen(uLE_path) - 1] = 0;  //  remove final path separator (temporarily)

	p = uLE_path;                         //initially assume a pure object name (quite insanely :))
	if ((q = strchr(p, ':')) != NULL)     //if a drive separator is present
		p = q + 1;                        //  object name may start after drive separator
	if ((q = strrchr(p, '/')) != NULL)    //If there's any path separator in the string
		p = q + 1;                        //  object name starts after last path separator
	limit -= reserve;                     //lower limit by reserved character space
	overflow = strlen(p) - limit;         //Calculate length of string to remove (if positive)
	if ((limit <= 0) || (overflow <= 0))  //if limit invalid, or not exceeded
		goto limited;                     //  no further limitation is needed
	if ((q = strrchr(p, '.')) == NULL)    //if there's no extension separator
		goto limit_end;                   //limitation must be done at end of full name
	r = q - overflow;                     //r is the place to recopy file extension
	if (r > p) {                          //if this place is above string start
		strcpy(r, q);                     //remove overflow from end of prefix part
		goto limited;                     //which concludes the limitation
	}                                     //if we fall through here, the prefix part was too short for the limitation needed
limit_end:
	p[limit] = 0;  //  remove overflow from end of full name
limited:

	if (folder_flag)            //if original path ended with path separator
		strcat(uLE_path, "/");  //  reappend final path separator after name
}

int genRmdir(char *path)
{
	int ret;
	char rmdir_path[MAX_PATH];
#if FILEOP_TRACE
	u64 t0, t1;
	char log_path[MAX_PATH];
#endif
#if defined(ETH) || defined(UDPFS)
	char mapped_path[MAX_PATH];

	makeHostPath(mapped_path, path);
	path = mapped_path;
#endif

	if (!ensurePathPcCardCfOnline(path))
		return -ENODEV;
	ensurePathMemoryCardAccessible(path);
	snprintf(rmdir_path, sizeof(rmdir_path), "%s", path);
	normalizePcCardCfPath(rmdir_path, sizeof(rmdir_path));
	genLimObjName(rmdir_path, 0);
#if FILEOP_TRACE
	t0 = Timer();
#endif
	ret = fileXioRmdir(rmdir_path);
	if (ret >= 0)
		filerSizeCacheInvalidate(rmdir_path);
#if FILEOP_TRACE
	t1 = Timer();
	printf("[FILEOP] rmdir path=%s ret=%d dt=%llu ms\n",
	       fileopTraceDisplayPath(rmdir_path, log_path, sizeof(log_path)),
	       ret, (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
#endif
	return ret;
}
//------------------------------
//endfunc genRmdir
//--------------------------------------------------------------
int genRemove(char *path)
{
	int ret;
	char rm_path[MAX_PATH];
#if FILEOP_TRACE
	u64 t0, t1;
	char log_path[MAX_PATH];
#endif
#if defined(ETH) || defined(UDPFS)
	char mapped_path[MAX_PATH];
#endif

	DPRINTF("%s: '%s'\n", __FUNCTION__, path);
#if defined(ETH) || defined(UDPFS)
	makeHostPath(mapped_path, path);
	path = mapped_path;
#endif

	if (!ensurePathPcCardCfOnline(path))
		return -ENODEV;
	ensurePathMemoryCardAccessible(path);
	snprintf(rm_path, sizeof(rm_path), "%s", path);
	normalizePcCardCfPath(rm_path, sizeof(rm_path));
	genLimObjName(rm_path, 0);
#if FILEOP_TRACE
	t0 = Timer();
#endif
	ret = fileXioRemove(rm_path);
	if (ret >= 0)
		filerSizeCacheInvalidate(rm_path);
#if FILEOP_TRACE
	t1 = Timer();
	printf("[FILEOP] remove path=%s ret=%d dt=%llu ms\n",
	       fileopTraceDisplayPath(rm_path, log_path, sizeof(log_path)),
	       ret, (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
#endif
	return ret;
}
//------------------------------
//endfunc genRemove
//--------------------------------------------------------------
#ifdef EXFAT
static int fatfsStatResult(const char *path, int result)
{
	static const int errors[] = {
		0,
		EIO,        /* FR_DISK_ERR */
		EIO,        /* FR_INT_ERR */
		ENODEV,     /* FR_NOT_READY */
		ENOENT,     /* FR_NO_FILE */
		ENOENT,     /* FR_NO_PATH */
		ENXIO,      /* FR_INVALID_NAME, or native unresolved-volume ENXIO */
		EACCES,     /* FR_DENIED */
		EEXIST,     /* FR_EXIST */
		EBADF,      /* FR_INVALID_OBJECT */
		EROFS,      /* FR_WRITE_PROTECTED */
		ENXIO,      /* FR_INVALID_DRIVE */
		ENODEV,     /* FR_NOT_ENABLED */
		ENODEV,     /* FR_NO_FILESYSTEM */
		EIO,        /* FR_MKFS_ABORTED */
		ETIMEDOUT,  /* FR_TIMEOUT */
		EBUSY,      /* FR_LOCKED */
		ENOMEM,     /* FR_NOT_ENOUGH_CORE */
		EMFILE,     /* FR_TOO_MANY_OPEN_FILES */
		EINVAL      /* FR_INVALID_PARAMETER */
	};
	const char *unit;

	if (result >= 0 || result <= -(int)(sizeof(errors) / sizeof(errors[0])))
		return result;
	if (!strncmp(path, "mass", 4)) unit = path + 4;
	else if (!strncmp(path, "usb", 3)) unit = path + 3;
	else if (!strncmp(path, "ata", 3)) unit = path + 3;
	else if (!strncmp(path, "mx4sio", 6)) unit = path + 6;
	else if (!strncmp(path, "cf", 2)) unit = path + 2;
	else if (!strncmp(path, "ilink", 5)) unit = path + 5;
	else return result;
	while (*unit >= '0' && *unit <= '9') unit++;
	if (*unit != ':') return result;
	return -errors[-result];
}
#endif

/**
 * Normalize positive PS2SDK MCMAN getstat return codes on mc0:/ and mc1:/.
 * mcman_getstat2 calls mcman_cachedirentry(..., 0) with flags=0, which returns
 * positive 1 (missing final entry) or 2 (missing parent directory component)
 * before populating iox_stat_t, and mc_getstat passes those positive codes
 * through unchanged.
 */
static int mcStatResult(const char *path, int result)
{
	if (mcPathUnit(path) >= 0 && result > 0) {
		if (result == 1 || result == 2) return -ENOENT;
		if (result == 3) return -EACCES; /* hidden/denied directory entry */
		return -EIO; /* unknown positive reply must not imply absence */
	}
	return result;
}

/**
 * Query path metadata via fileXioGetStat with device-specific path and error normalization.
 */
int genGetStat(const char *path, iox_stat_t *stat)
{
	char stat_path[MAX_PATH];
	int ret;

	if (path == NULL || path[0] == '\0' || stat == NULL)
		return -1;
	if (!ensurePathPcCardCfOnline(path))
		return -ENODEV;
	snprintf(stat_path, sizeof(stat_path), "%s", path);
#if defined(ETH) || defined(UDPFS)
	makeHostPath(stat_path, stat_path);
#endif
	ensurePathMemoryCardAccessible(stat_path);
	normalizePcCardCfPath(stat_path, sizeof(stat_path));
	genLimObjName(stat_path, 0);
	ret = mcStatResult(stat_path, fileXioGetStat(stat_path, stat));
#ifdef EXFAT
	return fatfsStatResult(stat_path, ret);
#else
	return ret;
#endif
}
//------------------------------
//endfunc genGetStat
//--------------------------------------------------------------
int genCanRenamePath(const char *path)
{
	return path != NULL && path[0] != '\0' &&
	       strncmp(path, "cdfs", 4) && strncmp(path, "udpfs", 5);
}

static int renameCardResult(int result)
{
	/* libmc/XFROM completion codes differ from fileXio's negative errno. */
	switch (result) {
		case 0: return 0;
		case -3: return -ENOSPC;
		case -4: return -ENOENT;
		case -5: return -EACCES;
		case -6: return -EEXIST;
		case -7: return -EMFILE;
		default: return -EIO;
	}
}

int genRenameNoReplace(const char *from, const char *to)
{
	char old_path[MAX_PATH], new_path[MAX_PATH];
	const char *old_leaf, *new_leaf;
	iox_stat_t source, target;
	int ret, parent;

	if (from == NULL || to == NULL || !from[0] || !to[0]) return -EINVAL;
	if (!strncmp(from, "cdfs", 4)) return -EROFS;
	/* HOST uses a handle ioctl; UDPFS has no rename operation. */
	if (!strncmp(from, "host", 4) || !genCanRenamePath(from)) return -ENOSYS;
	if (strlen(from) >= sizeof(old_path) || strlen(to) >= sizeof(new_path)) return -ENAMETOOLONG;
	if ((!strncmp(from, "cf:", 3) && strlen(from) + 1 >= sizeof(old_path)) ||
	    (!strncmp(to, "cf:", 3) && strlen(to) + 1 >= sizeof(new_path))) return -ENAMETOOLONG;
	if (!ensurePathPcCardCfOnline(from) || !ensurePathPcCardCfOnline(to)) return -ENODEV;
	strcpy(old_path, from);
	strcpy(new_path, to);
	normalizePcCardCfPath(old_path, sizeof(old_path));
	normalizePcCardCfPath(new_path, sizeof(new_path));
	old_leaf = strrchr(old_path, '/');
	if (old_leaf == NULL) old_leaf = strchr(old_path, ':');
	new_leaf = strrchr(new_path, '/');
	if (new_leaf == NULL) new_leaf = strchr(new_path, ':');
	if (old_leaf == NULL || new_leaf == NULL || !old_leaf[1] || !new_leaf[1]) return -EINVAL;
	if (!strcmp(old_leaf + 1, ".") || !strcmp(old_leaf + 1, "..")) return -EINVAL;
	parent = (int)(old_leaf - old_path + 1);
	if (new_leaf - new_path + 1 != parent || strncmp(old_path, new_path, parent)) return -EXDEV;
	new_leaf++;
	if (!strcmp(new_leaf, ".") || !strcmp(new_leaf, "..") || strpbrk(new_leaf, "\\:")) return -EINVAL;
	if (strlen(new_leaf) >= MAX_NAME) return -ENAMETOOLONG;
	if ((!strncmp(old_path, "mc", 2) || !strncmp(old_path, "vmc", 3) || !strncmp(old_path, "xfrom", 5)) &&
	    strlen(new_leaf) >= sizeof(((sceMcTblGetDir *)0)->EntryName)) return -ENAMETOOLONG;
	ret = genGetStat(old_path, &source);
	if (ret < 0) return ret;
	if (!strcmp(old_path, new_path)) return 0;
	ret = genGetStat(new_path, &target);
	if (ret >= 0) return -EEXIST;
	if (ret != -ENOENT) return ret;
	if (!strncmp(old_path, "mc", 2)
#ifdef XFROM
	    || !strncmp(old_path, "xfrom", 5)
#endif
	   ) {
		sceMcTblGetDir info;
		int type = 0, port = mcPathUnit(old_path);
		const char *relative = strchr(old_path, ':');
		if (relative == NULL) return -EINVAL;
		relative++;
		if (strncmp(old_path, "mc", 2) && *relative == '/') relative++;
		if (!strncmp(old_path, "mc", 2)) {
			if (port < 0) return -EINVAL;
			ensureMemoryCardPortAccessible(port);
			ret = mcGetInfo(MC_UNIT_PORT(port), MC_UNIT_SLOT(port), &type, NULL, NULL);
			if (ret < 0 || mcSync(0, NULL, &ret) <= 0) return -EIO;
		}
#ifdef XFROM
		else {
			ret = xfromGetInfo(0, 0, &type, NULL, NULL);
			if (ret < 0 || xfromSync(0, NULL, &ret) <= 0) return -EIO;
		}
#endif
		/* A wake-up can report a changed card (-1) with a valid type. */
		if (ret < -1 || (type != 1 && type != 2)) return -ENODEV;
		if (type == 1 && strlen(new_leaf) > 20) return -ENAMETOOLONG;
		memset(&info, 0, sizeof(info));
		memcpy(info.EntryName, new_leaf, strlen(new_leaf));
		if (!strncmp(old_path, "mc", 2)) {
			ret = mcSetFileInfo(MC_UNIT_PORT(port), MC_UNIT_SLOT(port), relative, &info, 0x0010);
			if (ret < 0 || mcSync(0, NULL, &ret) <= 0) return -EIO;
		}
#ifdef XFROM
		else {
			ret = xfromSetFileInfo(0, 0, relative, &info, 0x0010);
			if (ret < 0 || xfromSync(0, NULL, &ret) <= 0) return -EIO;
		}
#endif
		ret = renameCardResult(ret);
	} else {
		/* VMCMAN accepts a sibling leaf; other filesystems accept paths. */
		ret = fileXioRename(old_path, !strncmp(old_path, "vmc", 3) ? new_leaf : new_path);
	}
	if (ret >= 0) {
		filerSizeCacheInvalidate(old_path);
		filerSizeCacheInvalidate(new_path);
	}
	if (ret < 0) return ret;
	/* A false/ambiguous success must never discard a recovery copy. */
	if (genGetStat(old_path, &target) != -ENOENT) return -EIO;
	ret = genGetStat(new_path, &target);
	if (ret < 0) return ret;
	return FIO_S_ISDIR(source.mode) == FIO_S_ISDIR(target.mode) ? 0 : -EIO;
}

int genMkdir(const char *path, int mode)
{
	char mkdir_path[MAX_PATH];
	int ret;
#if FILEOP_TRACE
	u64 t0, t1;
	char log_path[MAX_PATH];
#endif

	if (path == NULL || path[0] == '\0')
		return -1;
	if (!ensurePathPcCardCfOnline(path))
		return -ENODEV;
	snprintf(mkdir_path, sizeof(mkdir_path), "%s", path);
#if defined(ETH) || defined(UDPFS)
	makeHostPath(mkdir_path, mkdir_path);
#endif
	ensurePathMemoryCardAccessible(mkdir_path);
	normalizePcCardCfPath(mkdir_path, sizeof(mkdir_path));
	genLimObjName(mkdir_path, 0);

#if FILEOP_TRACE
	t0 = Timer();
#endif
	ret = fileXioMkdir(mkdir_path, mode);
	if (ret >= 0)
		filerSizeCacheInvalidate(mkdir_path);
#if FILEOP_TRACE
	t1 = Timer();
	printf("[FILEOP] mkdir path=%s mode=0x%x ret=%d dt=%llu ms\n",
	       fileopTraceDisplayPath(mkdir_path, log_path, sizeof(log_path)),
	       mode, ret, (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
#endif
	return ret;
}
//------------------------------
//endfunc genMkdir
//--------------------------------------------------------------
int genOpen(const char *path, int mode)
{
	char open_path[MAX_PATH], alt_path[MAX_PATH], *sep;
	int fd;
#if FILEOP_TRACE
	u64 t0, t1;
	char req_log_path[MAX_PATH];
	char mapped_log_path[MAX_PATH];
#endif

	if (path == NULL || path[0] == '\0')
		return -1;
	if (!ensurePathPcCardCfOnline(path))
		return -ENODEV;
	DPRINTF("%s: '%s' @ %d\n", __FUNCTION__, path, mode);
	snprintf(open_path, sizeof(open_path), "%s", path);
#if defined(ETH) || defined(UDPFS)
	makeHostPath(open_path, open_path);
#endif
	ensurePathMemoryCardAccessible(open_path);
	normalizePcCardCfPath(open_path, sizeof(open_path));
	genLimObjName(open_path, 0);
#if FILEOP_TRACE
	t0 = Timer();
#endif
	fd = fileXioOpen(open_path, mode, fileMode);
	filerSizeCacheOpened(fd, open_path, mode);
#if FILEOP_TRACE
	t1 = Timer();
	printf("[FILEOP] open req=%s mapped=%s mode=0x%x fd=%d dt=%llu ms\n",
	       fileopTraceDisplayPath(path, req_log_path, sizeof(req_log_path)),
	       fileopTraceDisplayPath(open_path, mapped_log_path, sizeof(mapped_log_path)),
	       mode, fd,
	       (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
#endif
	if (fd >= 0)
#if FILEOP_TRACE
	{
		fileopTraceSet(fd, open_path, mode, 0);
		return fd;
	}
#else
		return fd;
#endif

	/*
	 * Path-style compatibility fallback:
	 * try both "dev:/path" and "dev:path" when one style fails.
	 */
	snprintf(alt_path, sizeof(alt_path), "%s", open_path);
	sep = strchr(alt_path, ':');
	if (sep == NULL || sep[1] == '\0')
		return fd;

	if (sep[1] == '/' || sep[1] == '\\') {
		memmove(sep + 1, sep + 2, strlen(sep + 2) + 1);
	} else {
		size_t len = strlen(alt_path);
		if (len + 1 >= MAX_PATH)
			return fd;
		memmove(sep + 2, sep + 1, strlen(sep + 1) + 1);
		sep[1] = '/';
	}

	genLimObjName(alt_path, 0);
	ensurePathMemoryCardAccessible(alt_path);
#if FILEOP_TRACE
	t0 = Timer();
#endif
	fd = fileXioOpen(alt_path, mode, fileMode);
	filerSizeCacheOpened(fd, alt_path, mode);
#if FILEOP_TRACE
	t1 = Timer();
	printf("[FILEOP] open-fallback req=%s mapped=%s mode=0x%x fd=%d dt=%llu ms\n",
	       fileopTraceDisplayPath(path, req_log_path, sizeof(req_log_path)),
	       fileopTraceDisplayPath(alt_path, mapped_log_path, sizeof(mapped_log_path)),
	       mode, fd,
	       (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
	if (fd >= 0)
		fileopTraceSet(fd, alt_path, mode, 0);
#endif
	return fd;
}
//------------------------------
//endfunc genOpen
//--------------------------------------------------------------
int genDopen(char *path)
{
	int fd;
	char dopen_path[MAX_PATH];
#if FILEOP_TRACE
	u64 t0, t1;
	char req_log_path[MAX_PATH];
	char mapped_log_path[MAX_PATH];
#endif
#if defined(ETH) || defined(UDPFS)
	char mapped_path[MAX_PATH];

	makeHostPath(mapped_path, path);
	path = mapped_path;
#endif

	DPRINTF("%s: '%s'\n", __FUNCTION__, path);

	if (!ensurePathPcCardCfOnline(path))
		return -ENODEV;
	ensurePathMemoryCardAccessible(path);
	snprintf(dopen_path, sizeof(dopen_path), "%s", path);
	normalizePcCardCfPath(dopen_path, sizeof(dopen_path));
	if (!strncmp(dopen_path, "pfs", 3) || !strncmp(dopen_path, "vmc", 3)) {
		char tmp[MAX_PATH];

		strcpy(tmp, dopen_path);
		if (tmp[strlen(tmp) - 1] == '/')
			tmp[strlen(tmp) - 1] = '\0';
#if FILEOP_TRACE
		t0 = Timer();
#endif
		fd = fileXioDopen(tmp);
#if FILEOP_TRACE
		t1 = Timer();
		printf("[FILEOP] dopen req=%s mapped=%s fd=%d dt=%llu ms\n",
		       fileopTraceDisplayPath(path, req_log_path, sizeof(req_log_path)),
		       fileopTraceDisplayPath(tmp, mapped_log_path, sizeof(mapped_log_path)),
		       fd,
		       (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
		if (fd >= 0)
			fileopTraceSet(fd, tmp, 0, 1);
#endif
	} else {
#if FILEOP_TRACE
		t0 = Timer();
#endif
		fd = fileXioDopen(dopen_path);
#if FILEOP_TRACE
		t1 = Timer();
		printf("[FILEOP] dopen req=%s mapped=%s fd=%d dt=%llu ms\n",
		       fileopTraceDisplayPath(path, req_log_path, sizeof(req_log_path)),
		       fileopTraceDisplayPath(dopen_path, mapped_log_path, sizeof(mapped_log_path)),
		       fd,
		       (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
		if (fd >= 0)
			fileopTraceSet(fd, dopen_path, 0, 1);
#endif
	}

	return fd;
}
//------------------------------
//endfunc genDopen
//--------------------------------------------------------------
s64 genLseek(int fd, s64 where, int how)
{
	s64 ret64;
#if FILEOP_TRACE
	int ret32 = -1;
	int fallback_used = 0;
	u64 t0, t1, t2 = 0, t3 = 0;

	t0 = Timer();
#endif
	ret64 = fileXioLseek64(fd, where, how);
#if FILEOP_TRACE
	t1 = Timer();
#endif

	if (ret64 < 0 && where <= 0x7FFFFFFFLL && where >= (-0x7FFFFFFFLL - 1)) {
#if FILEOP_TRACE
		fallback_used = 1;
		t2 = Timer();
		ret32 = fileXioLseek(fd, (int)where, how);
		t3 = Timer();
		ret64 = ret32;
#else
		ret64 = fileXioLseek(fd, (int)where, how);
#endif
	}

#if FILEOP_TRACE
	printf("[FILEOP] lseek fd=%d where=0x%08x%08x how=%d ret=0x%08x%08x lseek64_dt=%llu ms fallback=%d fallback_ret=%d fallback_dt=%llu ms\n",
	       fd,
	       (unsigned int)(where >> 32), (unsigned int)where, how,
	       (unsigned int)(ret64 >> 32), (unsigned int)ret64,
	       (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0),
	       fallback_used, ret32,
	       (unsigned long long)((t3 >= t2) ? (t3 - t2) : 0));
#endif
	return ret64;
}
//------------------------------
//endfunc genLseek
//--------------------------------------------------------------
int genRead(int fd, void *buf, int size)
{
	int ret;
#if FILEOP_TRACE
	u64 t0, t1;

	t0 = Timer();
#endif
	ret = fileXioRead(fd, buf, size);
#if FILEOP_TRACE
	t1 = Timer();
	fileopTraceLogRw("read", fd, size, ret, t0, t1);
#endif
	return ret;
}
//------------------------------
//endfunc genRead
//--------------------------------------------------------------
int genWrite(int fd, void *buf, int size)
{
	int ret;
#if FILEOP_TRACE
	u64 t0, t1;

	t0 = Timer();
#endif
	ret = fileXioWrite(fd, buf, size);
#if FILEOP_TRACE
	t1 = Timer();
	fileopTraceLogRw("write", fd, size, ret, t0, t1);
#endif
	return ret;
}
//------------------------------
//endfunc genWrite
//--------------------------------------------------------------
/* A path on a FAT or exFAT volume served by Launchstation's driver (iop/bdmfs_fatfs): USB, internal
 * exFAT HDD, MX4SIO, PC card CF and i.LINK. */
int genIsBdmFatPath(const char *path)
{
#ifdef EXFAT
	static const char *const devices[] = {"mass", "usb", "ata", "mx4sio", "cf", "ilink"};
	unsigned int i;

	if (path == NULL)
		return 0;
	for (i = 0; i < sizeof(devices) / sizeof(devices[0]); i++) {
		const char *unit = path + strlen(devices[i]);

		if (strncmp(path, devices[i], strlen(devices[i])))
			continue;
		while (*unit >= '0' && *unit <= '9')
			unit++;
		if (*unit == ':')
			return 1;
	}
#else
	(void)path;
#endif
	return 0;
}

/* Files that loaders read by sector, through a table of runs: game images and memory card images.
 * They are given one unbroken run at any size, other files only from GEN_RESERVE_MIN_BYTES. */
int genIsLayoutSensitive(const char *path)
{
	static const char *const ext[] = {"iso", "zso", "vcd", "mcd", "mcr", "vmc", "ps2", "vm2"};
	unsigned int i;

	for (i = 0; path != NULL && i < sizeof(ext) / sizeof(ext[0]); i++)
		if (genCmpFileExt(path, ext[i]))
			return 1;
	return 0;
}

/* Game images that Neutrino and the OPL core read through a table of at most GEN_LOADER_MAX_FRAGMENTS runs. */
int genIsGameImage(const char *path)
{
	return path != NULL && (genCmpFileExt(path, "iso") || genCmpFileExt(path, "zso"));
}

/* Asks the FAT/exFAT driver to give a file that was just created, and is still empty, one unbroken
 * run of clusters of its final size (include/bdmfs_reserve.h). Without this the driver takes the
 * next free cluster for every write, so a large file is spread over the holes that deleted files
 * left, and Neutrino refuses game images in more than 64 pieces.
 * Returns 1 when the run was reserved. GEN_RESERVE_NO_RUN when the volume has no free run that long:
 * the file is still empty and may be written in pieces. 0 when nothing was asked or the driver does
 * not know the request (another kind of device, a small ordinary file, the stock driver): the file is
 * still empty and is written as before. A negative errno means do not write the file: -EIO, the
 * volume failed while the run was being allocated and the allocation may be half written; -EFBIG,
 * the file cannot be stored on this volume at all. */
int genReserveContiguous(int fd, const char *path, u64 size)
{
#ifdef EXFAT
	int result;

	if (fd < 0 || size == 0 || !genIsBdmFatPath(path) || (size < GEN_RESERVE_MIN_BYTES && !genIsLayoutSensitive(path)))
		return 0;
	result = fileXioIoctl2(fd, BDMFS_IOCTL2_RESERVE, &size, sizeof(size), NULL, 0);
	if (result == BDMFS_RESERVE_OK)
		return 1;
	if (result == -ENOSPC)
		return GEN_RESERVE_NO_RUN;
	if (result == -EIO || result == -EFBIG)
		return result;
	return 0; /* the request did nothing: unknown to this driver, or not a file open for writing */
#else
	(void)fd;
	(void)path;
	(void)size;
	return 0;
#endif
}
//------------------------------
//endfunc genReserveContiguous
//--------------------------------------------------------------
int genFileLayout(int fd, const char *path, void *layout)
{
#ifdef EXFAT
	/* The answer comes back by DMA: a whole cache-line buffer of its own, not the caller's. */
	static union {
		BdmfsLayout layout;
		u8 line[64];
	} answer __attribute__((aligned(64)));

	if (fd < 0 || layout == NULL || !genIsBdmFatPath(path))
		return 0;
	memset(&answer, 0, sizeof(answer));
	if (fileXioIoctl2(fd, BDMFS_IOCTL2_LAYOUT, NULL, 0, &answer.layout, sizeof(answer.layout)) != BDMFS_LAYOUT_OK)
		return 0;
	memcpy(layout, &answer.layout, sizeof(answer.layout));
	return 1;
#else
	(void)fd;
	(void)path;
	(void)layout;
	return 0;
#endif
}

//------------------------------
//endfunc genFileLayout
//--------------------------------------------------------------
int genClose(int fd)
{
	int ret;
#if FILEOP_TRACE
	u64 t0, t1;

	t0 = Timer();
#endif
	ret = fileXioClose(fd);
	if (ret >= 0)
		filerSizeCacheClosed(fd);
#if FILEOP_TRACE
	t1 = Timer();
	printf("[FILEOP] close fd=%d ret=%d dt=%llu ms\n",
	       fd, ret, (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
	fileopTraceClear(fd);
#endif
	return ret;
}
//------------------------------
//endfunc genClose
//--------------------------------------------------------------
int genDclose(int fd)
{
	int ret;
#if FILEOP_TRACE
	u64 t0, t1;

	t0 = Timer();
#endif
	ret = fileXioDclose(fd);
#if FILEOP_TRACE
	t1 = Timer();
	printf("[FILEOP] dclose fd=%d ret=%d dt=%llu ms\n",
	       fd, ret, (unsigned long long)((t1 >= t0) ? (t1 - t0) : 0));
	fileopTraceClear(fd);
#endif
	return ret;
}
//------------------------------
//endfunc genDclose
//--------------------------------------------------------------
int genCmpFileExt(const char *filename, const char *extension)
{
	const char *p;

	p = strrchr(filename, '.');
	return (p != NULL && !stricmp(p + 1, extension));
}
//------------------------------
//endfunc genCmpFileExt
//--------------------------------------------------------------
//End of file: filer_fileops.c
//--------------------------------------------------------------
