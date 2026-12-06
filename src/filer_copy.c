//--------------------------------------------------------------
//File name:   filer_copy.c
//--------------------------------------------------------------
#include "launchelf.h"
#include "dash.h"
#include "filer_copy.h"
#include "bdmfs_reserve.h"
#include "filer_actions.h"
#include "filer_shared.h"
#include "gui_hdd0_format.h"
#include "init.h"
#include "psu_functions.h"
#include "psu_types.h"

#define MC_SFI 0xFEED  //flag value used for mcSetFileInfo at MC file restoration

#define MC_ATTR_norm_folder 0x8427  //Normal folder on PS2 MC
#define MC_ATTR_norm_file 0x8497    //file (PS2/PS1) on PS2 MC

#define HDD_ATTR_save_folder 0xC4A7      //PS2 save file folder on HDD __common partition
#define HDD_ATTR_save_prot_folder 0xC4AF //PS2 protected save file folder on HDD __common partition

#ifdef ULE_DEBUG_BUILD
#ifndef FILEOP_TRACE
#define FILEOP_TRACE 1
#endif
#else
#undef FILEOP_TRACE
#define FILEOP_TRACE 0
#endif

#define TRANSFER_ETA_UPDATE_MS 1000
#define COPY_BUFFER_FAST_DEFAULT 0x100000

/* One paste context, owned by the UI thread after workers are drained.
 * Keep no history and perform no diagnostic I/O during the transfer. */
static struct {
	const char *stage;
	char name[40], source[12], destination[12];
	u64 done, total;
	unsigned int generation;
	int error;
} copy_diag;

void filerCopyDiagBegin(const char *source, const char *destination)
{
	memset(&copy_diag, 0, sizeof(copy_diag));
	copy_diag.stage = "Preparing devices";
	copy_diag.generation = getIopResetGeneration();
	snprintf(copy_diag.source, sizeof(copy_diag.source), "%.*s", (int)strcspn(source, ":") + 1, source);
	snprintf(copy_diag.destination, sizeof(copy_diag.destination), "%.*s", (int)strcspn(destination, ":") + 1, destination);
}

void filerCopyDiagStage(const char *stage)
{
	copy_diag.stage = stage;
}

/* One chunk of a file copy: a single read, then a single write of exactly
 * what was read. Short transfers are reported to the caller, never retried. */
/* The name a replacement is written under, beside the file it replaces (copy()). */
#define COPY_REPLACE_SUFFIX ".lsnew"

typedef struct
{
	int in_fd, out_fd, size;
	char *buf;
	int read, written;
} CopyChunk;

static void copyChunkIo(CopyChunk *c)
{
	filerCopyDiagStage("Reading source");
	c->read = genRead(c->in_fd, c->buf, c->size);
	c->written = 0;
	if (c->read == c->size) {
		filerCopyDiagStage("Writing destination");
		c->written = genWrite(c->out_fd, c->buf, c->size);
	}
}

/* Runs on the dashboard worker: a 128 KB chunk takes seconds on a memory
 * card, and the progress screen keeps animating meanwhile (#198). */
static void copyChunkRun(void *arg)
{
	copyChunkIo((CopyChunk *)arg);
}

/* Before the first write: one unbroken run of clusters for the whole file, where the destination
 * is a FAT or exFAT volume with room for one. Without one the copy is written as before. Only a
 * volume that failed during the allocation stops the copy. */
typedef struct
{
	int out_fd;
	const char *out;
	u64 size;
	int result;
} CopyReserve;

static void copyReserveRun(void *arg)
{
	CopyReserve *r = (CopyReserve *)arg;

	r->result = genReserveContiguous(r->out_fd, r->out, r->size);
}

/* A game image that a paste wrote in more runs of clusters than Neutrino and the OPL core take, or
 * whose layout could not be read back. Only the last one is named; the count says how many.
 * An ordinary file in pieces is no problem and is not noted. */
static struct {
	int count, fragments;
	char name[MAX_NAME];
} layout_note;

void filerCopyLayoutNoteReset(void)
{
	memset(&layout_note, 0, sizeof(layout_note));
}

int filerCopyLayoutNote(char *out, int size)
{
	if (layout_note.count == 0 || out == NULL || size <= 0)
		return 0;
	if (layout_note.fragments < 0)
		snprintf(out, size, "%s was copied, but where it sits on the drive could not be read back (error %d).\n"
		         "Check the drive and its connection before you start it.",
		         layout_note.name, layout_note.fragments);
	else
		snprintf(out, size, "%s was copied in %d pieces. Neutrino and the OPL core start a game image in at most %d.\n"
		         "The drive has no free space in one piece that large: defragment it on a PC.",
		         layout_note.name, layout_note.fragments, GEN_LOADER_MAX_FRAGMENTS);
	if (layout_note.count > 1)
		snprintf(out + strlen(out), size - strlen(out), "\n(%d files like this in this paste.)", layout_note.count);
	return 1;
}

/* After a game image was written without one reserved run (the volume had no free run that long):
 * read its layout back and note it when a loader cannot take it. */
static void copyCheckLayout(const char *out, const char *name)
{
	BdmfsLayout layout;
	int fd = genOpen(out, FIO_O_RDONLY);

	if (fd < 0) {  //the file just written cannot be opened again: its layout is unknown
		layout_note.count++;
		layout_note.fragments = fd;
		snprintf(layout_note.name, sizeof(layout_note.name), "%s", name);
		return;
	}
	if (genFileLayout(fd, out, &layout) && (layout.fragments < 0 || layout.fragments > GEN_LOADER_MAX_FRAGMENTS)) {
		layout_note.count++;
		layout_note.fragments = layout.fragments;
		snprintf(layout_note.name, sizeof(layout_note.name), "%s", name);
	}
	genClose(fd);
}

/* A FAT or exFAT volume reports the size it holds for a file it closed: the copy must be that size. */
static int copyCheckSize(const char *out, u64 size)
{
	iox_stat_t st;
	int ret = genGetStat(out, &st);

	if (ret < 0)
		return ret;
	return (((u64)st.hisize << 32) | st.size) == size ? 0 : -EIO;
}

/* The copy buffer size for a file of 'size' bytes from 'in' to 'out'.
   Since LaunchELF is single-threaded,
   using a large block size with a slow device will result in an unresponsive UI.
   To prevent a loss in performance, these values must each be in a multiple of the device's sector/page size.
   They must also be in multiples of 64, to prevent FILEIO from doing alignment correction in software. */
static int copyBufferSize(const char *in, const char *out, u64 size)
{
	int buffSize = COPY_BUFFER_FAST_DEFAULT;  //First assume fast-device buffer size

	if (!strncmp(out, "mc", 2) || !strncmp(out, "mass", 4) || !strncmp(out, "vmc", 3) || isPcCardCfPath(out))
		buffSize = 131072;  //Use  128KB if writing to USB/CF (Flash RAM writes) or MC (pretty slow).
	                        //VMC contents should use the same size, as VMCs will often be stored on USB
#ifdef MX4SIO
	else if (!strncmp(out, "mx4sio", 6))
		buffSize = 131072;  //Use 128KB when writing to MX4SIO (FAT over SIO2).
#endif
	else if (!strncmp(in, "mc", 2))
		buffSize = 262144;  //Use 256KB if reading from MC (still pretty slow)
#if defined(ETH) || defined(UDPFS)
	else if (!strncmp(out, "host", 4))
		buffSize = 393216;  //Use 384KB if writing to HOST (acceptable)
#endif
	else if ((!strncmp(in, "mass", 4)) || (!strncmp(in, "host", 4)) || isPcCardCfPath(in)
#ifdef MX4SIO
	         || (!strncmp(in, "mx4sio", 6))
#endif
	        )
		buffSize = 524288;  //Use 512KB reading from USB, CF, or HOST (acceptable)

	if (size < (u64)buffSize)
		buffSize = (int)size;
	return buffSize;
}

/* A PSU restore reserves the copy buffer for its files before it can replace
 * an existing save, and the files use it instead of allocating their own. */
/* A Move records prospective source removals during Copy. They become eligible
 * only after every copy and verification succeeded. No listing authorizes a
 * removal here. Records precede their children, so reverse order is postorder. */
#define MOVE_MANIFEST_LIMIT (256 * 1024)
typedef struct {
	u32 span, previous, size, hisize, mode;
	u8 ctime[8], mtime[8];
	char path[];
} MoveEntry;

static struct {
	char *data;
	unsigned int used, capacity, last;
	int enabled, error;
} move_manifest;

void filerMoveEnd(void)
{
	free(move_manifest.data);
	memset(&move_manifest, 0, sizeof(move_manifest));
}

void filerMoveBegin(int enabled)
{
	filerMoveEnd();
	move_manifest.enabled = enabled;
}

unsigned int filerMoveMark(void)
{
	return move_manifest.used;
}

void filerMoveRewind(unsigned int mark)
{
	while (move_manifest.used > mark) {
		MoveEntry *entry = (MoveEntry *)(move_manifest.data + move_manifest.last);
		move_manifest.used = move_manifest.last;
		move_manifest.last = entry->previous;
	}
}

static int moveSourceStat(const char *path, char *resolved, iox_stat_t *stat)
{
	if (genFixPath(path, resolved) < 0)
		return -ENODEV;
	return genGetStat(resolved, stat);
}

static int moveRecord(const char *parent, const char *name)
{
	char path[MAX_PATH], resolved[MAX_PATH], *data;
	iox_stat_t stat;
	unsigned int span, capacity;
	MoveEntry *entry;
	int ret;

	if (!move_manifest.enabled)
		return 0;
	if (snprintf(path, sizeof(path), "%s%s", parent, name) >= (int)sizeof(path))
		return -ENAMETOOLONG;
	ret = moveSourceStat(path, resolved, &stat);
	if (ret < 0)
		return ret;
	span = (sizeof(MoveEntry) + strlen(path) + 1 + 3) & ~3U;
	if (span > MOVE_MANIFEST_LIMIT - move_manifest.used)
		return -ENOMEM;
	if (move_manifest.used + span > move_manifest.capacity) {
		capacity = move_manifest.capacity ? move_manifest.capacity * 2 : 4096;
		while (capacity < move_manifest.used + span)
			capacity *= 2;
		if (capacity > MOVE_MANIFEST_LIMIT)
			capacity = MOVE_MANIFEST_LIMIT;
		data = realloc(move_manifest.data, capacity);
		if (data == NULL)
			return -ENOMEM;
		move_manifest.data = data;
		move_manifest.capacity = capacity;
	}
	entry = (MoveEntry *)(move_manifest.data + move_manifest.used);
	entry->span = span;
	entry->previous = move_manifest.last;
	entry->size = stat.size;
	entry->hisize = stat.hisize;
	entry->mode = stat.mode;
	memcpy(entry->ctime, stat.ctime, 8);
	memcpy(entry->mtime, stat.mtime, 8);
	strcpy(entry->path, path);
	move_manifest.last = move_manifest.used;
	move_manifest.used += span;
	return 0;
}

static int moveEntryMatches(const MoveEntry *entry, const iox_stat_t *stat, int deleting)
{
	if (stat->mode != entry->mode)
		return 0;
	/* Removing children changes their directory's size/timestamps. Preflight
	 * checked them before any deletion; rmdir, not recursion, checks emptiness. */
	if (deleting && FIO_S_ISDIR(entry->mode))
		return 1;
	return (FIO_S_ISDIR(entry->mode) || (stat->size == entry->size && stat->hisize == entry->hisize)) &&
	       !memcmp(stat->ctime, entry->ctime, 8) && !memcmp(stat->mtime, entry->mtime, 8);
}

int filerMoveFinish(void)
{
	unsigned int offset;
	char resolved[MAX_PATH];
	iox_stat_t stat;
	MoveEntry *entry;
	int ret;

	if (move_manifest.error) {
		filerCopyDiagStage("Source kept: directory completeness unknown");
		return move_manifest.error;
	}
	filerCopyDiagStage("Checking move source unchanged");
	for (offset = 0; offset < move_manifest.used; offset += entry->span) {
		entry = (MoveEntry *)(move_manifest.data + offset);
		ret = moveSourceStat(entry->path, resolved, &stat);
		if (ret < 0 || !moveEntryMatches(entry, &stat, 0))
			return ret < 0 ? ret : -EIO;
	}
	filerCopyDiagStage("Deleting confirmed move entries");
	for (offset = move_manifest.used; offset;) {
		entry = (MoveEntry *)(move_manifest.data + move_manifest.last);
		ret = moveSourceStat(entry->path, resolved, &stat);
		if (ret < 0 || !moveEntryMatches(entry, &stat, 1))
			return ret < 0 ? ret : -EIO;
		if (!strncmp(resolved, "mc", 2)) {
			ensureMemoryCardPortAccessible(resolved[2] - '0');
			ret = mcDelete(MC_UNIT_PORT(resolved[2] - '0'), MC_UNIT_SLOT(resolved[2] - '0'), resolved + 4);
			if (ret >= 0)
				mcSync(0, NULL, &ret);
		} else if (FIO_S_ISDIR(entry->mode))
			ret = genRmdir(resolved);
		else
			ret = genRemove(resolved);
		if (ret < 0)
			return ret;
		/* A driver can claim success without removing the entry. */
		ret = genGetStat(resolved, &stat);
		if (ret != -ENOENT)
			return ret < 0 ? ret : -EIO;
		offset = move_manifest.last;
		move_manifest.last = entry->previous;
	}
	return 0;
}

static char *psu_restore_buff;
static int psu_restore_buff_size;

static int copyDiagFail(int result)
{
	/* Preserve a child's actual error when a recursive caller returns -1. */
	if (!copy_diag.error && result < 0)
		copy_diag.error = result;
	return result;
}

/* A PSU restore maps its paths twice: for the .psu, then for the folder that
 * the .psu holds, with the .psu open (PM_file[level + 1]). A mapping that
 * fails on that second pass closes it, once, before returning. */
static int copyMapFailed(int level)
{
	if (PM_flag[level + 1] == PM_PSU_RESTORE && PM_file[level + 1] >= 0) {
		genClose(PM_file[level + 1]);
		PM_file[level + 1] = -1;
	}
	return copyDiagFail(-1);
}

void filerCopyDiagFormat(char *out, int size, int result)
{
	int error = copy_diag.error ? copy_diag.error : result;
	const char *reason;

	switch (error) {
		case -ENOSPC:
			reason = "Not enough free space.";
			break;
		case -EACCES: reason = "Access denied by the device. Check file or card protection."; break;
		case -EROFS: reason = "The destination filesystem is read-only."; break;
		case -ENOENT: reason = "A source or destination file or folder was not found."; break;
		case -ENODEV: reason = "The device is unavailable."; break;
		case -EIO: reason = "The device reported an I/O failure."; break;
		case -ETIMEDOUT: reason = "The device did not respond in time."; break;
		case -ENOMEM: reason = "Not enough memory to complete the transfer."; break;
		case -EEXIST: reason = "A destination file or folder already exists."; break;
		case -EISDIR: reason = "The destination name refers to a directory."; break;
		case -E2BIG: reason = "A source folder holds more than 2046 items, more than a copy can list."; break;
		case -ENOTSUP: reason = "Copy completed, but this directory reader cannot prove completeness. The source was kept."; break;
		default: reason = "The operation failed. Keep the error code and device details below for diagnosis."; break;
	}
	snprintf(out, size, "%s (%d)\n%s\n%.39s\n%s -> %s\n%llu/%llu B\nIOP %u>%u; %.12s",
	         copy_diag.stage ? copy_diag.stage : "Copy failed", error, reason,
	         copy_diag.name, copy_diag.source, copy_diag.destination,
	         (unsigned long long)copy_diag.done, (unsigned long long)copy_diag.total,
	         copy_diag.generation, getIopResetGeneration(), GIT_HASH);
}

/* A sum over the names in a listing that does not depend on their order, to
 * tell whether a folder listed again holds the same entries. */
static u32 listingSum(const FILEINFO *files, int nfiles)
{
	const unsigned char *c;
	u32 sum = 0, hash;
	int i;

	for (i = 0; i < nfiles; i++) {
		for (hash = 2166136261u, c = (const unsigned char *)files[i].name; *c; c++)
			hash = (hash ^ *c) * 16777619u;  //FNV-1a
		sum += hash;
	}
	return sum;
}

static int isMemoryCardLikePath(const char *path)
{
	return (!strncmp(path, "mc", 2) || !strncmp(path, "vmc", 3)
#ifdef XFROM
	        || !strncmp(path, "xfrom", 5)
#endif
	        );
}

static int isHddRootPath(const char *path)
{
	return (!strncmp(path, "hdd", 3) && path[3] >= '0' && path[3] <= '9' && path[4] == ':' && path[5] == '/' && path[6] == '\0');
}

static int isHddCommonParty(const char *party)
{
	return (!strncmp(party, "hdd", 3) && party[3] >= '0' && party[3] <= '9' && !strcmp(party + 4, ":__common"));
}

/* The HDD-OSD Browser lists a __common folder as a save only when it has one of
 * these attributes. wLaunchELF_ISR PR 100 sets them on the second-level folder
 * (out is pfs0:/APPS/NAME/); Berion found HDD OSD 1.10U also needs them on the
 * first-level folder (APPS), so it gets the regular one too. */
static void setHddOsdSaveAttributes(const char *out, int protect)
{
	char parent[MAX_PATH], *slash;
	iox_stat_t st;
	const char *c;
	int level = 0;

	for (c = out; *c; c++)
		level += *c == '/';
	if (level != 3 || snprintf(parent, sizeof(parent), "%s", out) >= (int)sizeof(parent))
		return;
	memset(&st, 0, sizeof(st));
	st.attr = protect ? HDD_ATTR_save_prot_folder : HDD_ATTR_save_folder;
	fileXioChStat(out, &st, FIO_CST_ATTR);
	slash = strchr(strchr(parent, '/') + 1, '/');
	slash[1] = '\0';
	st.attr = HDD_ATTR_save_folder;
	fileXioChStat(parent, &st, FIO_CST_ATTR);
}

static int calcTransferSpeed(u64 bytes, int millis)
{
	u64 bytes_per_second;

	if (millis <= 0)
		return -1;
	if (bytes == 0)
		return 0;

	bytes_per_second = (bytes * 1000ULL) / (u64)millis;
	if (bytes_per_second > 0x7fffffffULL)
		return 0x7fffffff;
	return (int)bytes_per_second;
}

static int calcRemainingTime(u64 remaining_size, int bytes_per_second)
{
	u64 time_left;

	if (bytes_per_second <= 0)
		return -1;

	time_left = remaining_size / (u64)bytes_per_second;
	return (time_left > 0x7fffffffULL) ? 0x7fffffff : (int)time_left;
}

static int smoothTransferSpeed(int previous_speed, int sample_speed)
{
	u64 smoothed_speed;

	if (sample_speed <= 0)
		return sample_speed;
	if (previous_speed <= 0)
		return sample_speed;

	smoothed_speed = ((u64)previous_speed * 3ULL + (u64)sample_speed) / 4ULL;
	if (smoothed_speed > 0x7fffffffULL)
		return 0x7fffffff;
	return (int)smoothed_speed;
}

static int applyMcInfoToMcPath(const char *path, const sceMcTblGetDir *info)
{
	int dummy, mctype, ret = 0;

	if (strncmp(path, "mc", 2))
		return -1;

	ensureMemoryCardPortAccessible(path[2] - '0');
	mcGetInfo(MC_UNIT_PORT(path[2] - '0'), MC_UNIT_SLOT(path[2] - '0'), &mctype, &dummy, &dummy);
	mcSync(0, NULL, &dummy);
	mcSetFileInfo(MC_UNIT_PORT(path[2] - '0'), MC_UNIT_SLOT(path[2] - '0'), &path[4], info, MC_SFI);
	mcSync(0, NULL, &ret);
#if FILEOP_TRACE
	printf("[MC_STAT] setinfo path='%s' attr=0x%x reserve1=0x%x reserve2=0x%x size=%u "
	       "ctime=%04d-%02d-%02d %02d:%02d:%02d mtime=%04d-%02d-%02d %02d:%02d:%02d ret=%d mctype=%d\n",
	       path, info->AttrFile, info->Reserve1, info->Reserve2, info->FileSizeByte,
	       info->_Create.Year, info->_Create.Month, info->_Create.Day,
	       info->_Create.Hour, info->_Create.Min, info->_Create.Sec,
	       info->_Modify.Year, info->_Modify.Month, info->_Modify.Day,
	       info->_Modify.Hour, info->_Modify.Min, info->_Modify.Sec, ret, mctype);
#endif
	return ret;
}

/* Gives a file or folder on mc0:/mc1: the mode, times and attribute of a
 * 512-byte card directory entry, as a PSU restore does. */
int filerMcSetEntry(const char *path, const unsigned char *e)
{
	sceMcTblGetDir info;

	memset(&info, 0, sizeof(info));
	memcpy((void *)&info._Create, e + 8, 8);
	memcpy((void *)&info._Modify, e + 0x18, 8);
	info.FileSizeByte = e[4] | (e[5] << 8) | (e[6] << 16) | ((u32)e[7] << 24);
	info.AttrFile = e[0] | (e[1] << 8);
	info.Reserve2 = e[0x20] | (e[0x21] << 8) | (e[0x22] << 16) | ((u32)e[0x23] << 24);
	memcpy(info.EntryName, e + 0x40, 32);
	return applyMcInfoToMcPath(path, &info);
}

static void fillVmcStatFromMcInfo(iox_stat_t *stat, const sceMcTblGetDir *info)
{
	memset(stat, 0, sizeof(*stat));
	if (info->AttrFile & sceMcFileAttrSubdir)
		stat->mode = FIO_S_IFDIR;
	else
		stat->mode = FIO_S_IFREG;
	if (info->AttrFile & sceMcFileAttrReadable)
		stat->mode |= FIO_S_IRUSR | FIO_S_IRGRP | FIO_S_IROTH;
	if (info->AttrFile & sceMcFileAttrWriteable)
		stat->mode |= FIO_S_IWUSR | FIO_S_IWGRP | FIO_S_IWOTH;
	if (info->AttrFile & sceMcFileAttrExecutable)
		stat->mode |= FIO_S_IXUSR | FIO_S_IXGRP | FIO_S_IXOTH;

	stat->size = info->FileSizeByte;
	stat->attr = info->Reserve2;
	stat->private_0 = info->AttrFile;
	stat->private_1 = info->Reserve1;
	stat->private_2 = info->Reserve2;
	memcpy(stat->ctime, (void *)&info->_Create, 8);
	memcpy(stat->mtime, (void *)&info->_Modify, 8);
	memcpy(stat->atime, stat->mtime, 8);
}

static int applyMcInfoToVmcPath(const char *path, const sceMcTblGetDir *info)
{
	iox_stat_t stat;
	char fixed_path[MAX_PATH];
	int len, ret;

	snprintf(fixed_path, sizeof(fixed_path), "%s", path);
	len = strlen(fixed_path);
	if (len > 6 && fixed_path[len - 1] == '/')
		fixed_path[len - 1] = '\0';

	fillVmcStatFromMcInfo(&stat, info);
	ret = fileXioChStat(fixed_path, &stat, MC_SFI);
#if FILEOP_TRACE
	printf("[VMC_STAT] chstat path='%s' attr=0x%x reserve1=0x%x reserve2=0x%x size=%u "
	       "ctime=%04d-%02d-%02d %02d:%02d:%02d mtime=%04d-%02d-%02d %02d:%02d:%02d ret=%d\n",
	       fixed_path, info->AttrFile, info->Reserve1, info->Reserve2, info->FileSizeByte,
	       info->_Create.Year, info->_Create.Month, info->_Create.Day,
	       info->_Create.Hour, info->_Create.Min, info->_Create.Sec,
	       info->_Modify.Year, info->_Modify.Month, info->_Modify.Day,
	       info->_Modify.Hour, info->_Modify.Min, info->_Modify.Sec, ret);
#endif
	return ret;
}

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

static int applyMcInfoToXfromPath(const char *path, const sceMcTblGetDir *info)
{
	int dummy, ret = 0;

	if (strncmp(path, "xfrom", 5))
		return -1;

	xfromGetInfo(0, 0, &dummy, &dummy, &dummy);
	xfromSync(0, NULL, &dummy);
	xfromSetFileInfo(0, 0, getXfromRelativePath(path), info, MC_SFI);
	xfromSync(0, NULL, &ret);
#if FILEOP_TRACE
	printf("[XFROM_STAT] setinfo path='%s' attr=0x%x reserve1=0x%x reserve2=0x%x size=%u "
	       "ctime=%04d-%02d-%02d %02d:%02d:%02d mtime=%04d-%02d-%02d %02d:%02d:%02d ret=%d\n",
	       path, info->AttrFile, info->Reserve1, info->Reserve2, info->FileSizeByte,
	       info->_Create.Year, info->_Create.Month, info->_Create.Day,
	       info->_Create.Hour, info->_Create.Min, info->_Create.Sec,
	       info->_Modify.Year, info->_Modify.Month, info->_Modify.Day,
	       info->_Modify.Hour, info->_Modify.Min, info->_Modify.Sec, ret);
#endif
	return ret;
}
#endif

// getGameTitle below is used to extract the real save title of
// an MC gamesave folder. Normally this is held in the icon.sys
// file of a PS2 game save, but that is not the case for saves
// on a PS1 MC, or similar saves backed up to a PS2 MC. Two new
// methods need to be used to extract such titles correctly, and
// these were added in v3.62, by me (dlanor).
// From v3.91 This routine also extracts titles from PSU files.
//--------------------------------------------------------------
static void joinIconSysTitleLines(unsigned char *title, int line_break)
{
	int i;
	size_t length = strlen((const char *)title);

	if (line_break <= 0 || line_break >= (int)length)
		return;

	/* Ignore offsets inside a Shift-JIS character. */
	for (i = 0; i < line_break; i++) {
		if ((title[i] >= 0x81 && title[i] <= 0x9F) || (title[i] >= 0xE0 && title[i] <= 0xFC))
			i++;
	}
	if (i != line_break)
		return;

	/* Keep existing ASCII or full-width spaces at the line boundary. */
	if (title[line_break - 1] == ' ' || title[line_break] == ' ' ||
	    (line_break >= 2 && title[line_break - 2] == 0x81 && title[line_break - 1] == 0x40) ||
	    (title[line_break] == 0x81 && title[line_break + 1] == 0x40))
		return;

	memmove(title + line_break + 1, title + line_break, length - line_break + 1);
	title[line_break] = ' ';
}

int filerGetGameTitle(const char *path, const FILEINFO *file, unsigned char *out)
{
	char party[MAX_NAME], dir[MAX_PATH], tmpdir[MAX_PATH];
	int fd = -1, size, ret;
	psu_header PSU_head;
	int i, tst, PSU_content, psu_pad_pos;
	unsigned char icon_header[8];
	int title_line_break = 0;

	out[0] = '\0';  //Start by making an empty result string, for failures

	//Avoid title usage in browser root or partition list
	if (path[0] == 0 || isHddRootPath(path) || !strcmp(path, "dvr_hdd0:/"))
		return -1;

	if (!strncmp(path, "hdd", 3)) {
		ret = getHddParty(path, file, party, dir);
		if (ret < 0)
			return -1;
		ret = mountParty(party);
		if (ret < 0)
			return -1;
		dir[3] = ret + '0';
#ifdef DVRP
	} else if (!strncmp(path, "dvr_hdd", 7)) {
		ret = getHddDVRPParty(path, file, party, dir);
		if (ret < 0)
			return -1;
		ret = mountDVRPParty(party);
		if (ret < 0)
			return -1;
		dir[7] = ret + '0';
#endif
	} else {
		strcpy(dir, path);
		strcat(dir, file->name);
		if (file->stats.AttrFile & sceMcFileAttrSubdir)
			strcat(dir, "/");
	}

	ret = -1;  //Assume that result will be failure, to simplify aborts

	if ((file->stats.AttrFile & sceMcFileAttrSubdir) == 0) {
		//Here we know that the object needing a title is a file
		strcpy(tmpdir, dir);                //Copy the pathname for file access
		if (!genCmpFileExt(tmpdir, "psu"))  //Find the extension, if any. If it's anything other than a PSU file
			goto get_PS1_GameTitle;         //then it may be a PS1 save
		//Here we know that the object needing a title is a PSU file
		if ((fd = genOpen(tmpdir, FIO_O_RDONLY)) < 0)
			goto finish;  //Abort if open fails
		tst = genRead(fd, (void *)&PSU_head, sizeof(PSU_head));
		if (tst != sizeof(PSU_head))
			goto finish;  //Abort if read fails
		PSU_content = PSU_head.size;
		for (i = 0; i < PSU_content; i++) {
			tst = genRead(fd, (void *)&PSU_head, sizeof(PSU_head));
			if (tst != sizeof(PSU_head))
				goto finish;  //Abort if read fails
			PSU_head.name[sizeof(PSU_head.name) - 1] = '\0';
			if (!strcmp((char *)PSU_head.name, "icon.sys"))
				goto read_icon_title;
			if (PSU_head.size) {
				psu_pad_pos = (PSU_head.size + 0x3FF) & -0x400;
				genLseek(fd, psu_pad_pos, SEEK_CUR);
			}
			//Here the PSU file pointer is positioned for reading next header
		}  //ends for
		//Coming here means that the search for icon.sys failed
		goto finish;  //So go finish off this function
	}                 //ends if clause for files needing a title

	//Here we know that the object needing a title is a folder
	//First try to find a valid PS2 icon.sys file inside the folder
	strcpy(tmpdir, dir);
	strcat(tmpdir, "icon.sys");
	if ((fd = genOpen(tmpdir, FIO_O_RDONLY)) >= 0) {
		if ((size = genLseek(fd, 0, SEEK_END)) <= 0x100)
			goto finish;
		genLseek(fd, 0, SEEK_SET);
		goto read_icon_title;
	}
	//Next try to find a valid PS1 savefile inside the folder instead
	strcpy(tmpdir, dir);
	strcat(tmpdir, file->name);  //PS1 save file should have same name as folder

get_PS1_GameTitle:
	if ((fd = genOpen(tmpdir, FIO_O_RDONLY)) < 0)
		goto finish;  //PS1 gamesave file needed
	if ((size = genLseek(fd, 0, SEEK_END)) < 0x2000)
		goto finish;  //Min size is 8K
	if (size & 0x1FFF)
		goto finish;  //Size must be a multiple of 8K
	genLseek(fd, 0, SEEK_SET);
	genRead(fd, out, 2);
	if (strncmp((const char *)out, "SC", 2))
		goto finish;  //PS1 gamesaves always start with "SC"
	genLseek(fd, 4, SEEK_SET);
	goto read_title;

read_icon_title:
	if (genRead(fd, icon_header, sizeof(icon_header)) != sizeof(icon_header) ||
	    memcmp(icon_header, "PS2D", 4))
		goto finish;
	/* nlOffset is a little-endian byte offset into the SJIS title. */
	title_line_break = icon_header[6] | (icon_header[7] << 8);
	if (genLseek(fd, 0xC0 - sizeof(icon_header), SEEK_CUR) < 0)
		goto finish;

read_title:
	size = genRead(fd, out, 32 * 2);
	if (size <= 0)
		goto finish;
	out[size] = 0;
	joinIconSysTitleLines(out, title_line_break);
	genClose(fd);
	fd = -1;
	ret = 0;

finish:
	if (fd >= 0)
		genClose(fd);
	return ret;
}

/* PS2-Servers' udpfs_server.py decompresses a .cso, .ciso, .zso, .ziso or
 * .chd that is opened by its own name and that it can read, so reading one
 * back gives the image's size and first bytes. A server that returns the file
 * as stored (udpfsd) returns the container's magic first. */
static int udpfsReadsDecompressed(int fd, const char *path, const char *src)
{
	static const char *const ext[] = {"cso", "ciso", "zso", "ziso", "chd"};
	char head[8];
	int i, sfd, n;

	for (i = 0; i < 5 && !genCmpFileExt(path, ext[i]); i++)
		;
	if (i == 5 || src == NULL)
		return FALSE;
	/* Only a real container is decompressed by the server: a file that merely
	 * carries the name is stored as is, and a longer stale tail at the destination
	 * would then pass for a decompressed image. */
	if ((sfd = genOpen((char *)src, FIO_O_RDONLY)) < 0)
		return FALSE;
	n = genRead(sfd, head, sizeof(head));
	genClose(sfd);
	if (n != sizeof(head) || (memcmp(head, "CISO", 4) && memcmp(head, "ZISO", 4) && memcmp(head, "MComprHD", 8)))
		return FALSE;
	if (genLseek(fd, 0, SEEK_SET) != 0 || genRead(fd, head, sizeof(head)) != sizeof(head))
		return FALSE;
	return memcmp(head, "CISO", 4) && memcmp(head, "ZISO", 4) && memcmp(head, "MComprHD", 8);
}

/* A UDPFS server can keep a handle across an IOP reboot and hand it to the
 * next open of the same name, and udpfs_ioman's close returns 0 whatever the
 * server answers. Every write is then acknowledged into a file removed before
 * the open, or into an old longer one O_TRUNC never cut. Only reading the size
 * back shows the copy is there before a Move deletes its source. (host: and
 * smb: open a new server file each time and report a failed close.) */
static int verifyUdpfsCopy(char *path, u64 size, const char *src)
{
	s64 end;
	int fd;

	filerCopyDiagStage("Verifying destination");
	fd = genOpen(path, FIO_O_RDONLY);
	if (fd < 0)
		return fd;  //no file there, so nothing to remove
	end = genLseek(fd, 0, SEEK_END);
	if (end >= 0 && end != (s64)size && udpfsReadsDecompressed(fd, path, src))
		end = (s64)size;  //the copy is there, but its size can only be read decompressed
	genClose(fd);
	if (end == (s64)size)
		return 0;
	genRemove(path);  //as after a failed chunk, a wrong copy is not kept
	return end < 0 ? (int)end : -EIO;
}
//--------------------------------------------------------------
//The function 'copy' below is called to copy a single object,
//indicated by 'src' from 'inPath' to 'outPath', but this may
//be either a single file or a folder. In the latter case the
//folder contents should also be copied, recursively.
//
//'src' is passed by pointer and copied into the local 'file', which
//copy() may then modify without touching the caller's entry.
//Each folder level keeps its listing on the heap: MAX_ENTRY entries are
//about 900 KB, far more than the 128 KB main stack. A frame that big,
//with FILEINFO's 64-byte alignment, also made the ps2build Clang
//prologue save a by-value argument register before realigning $sp
//and reload it after, which lost bytes 8-15 of the source name
//("RIPTOPL.ELF" became "RIPTOPL."). scripts/check_stack_realign.py
//fails the build if that prologue pattern appears again.
//--------------------------------------------------------------
int copy(char *outPath, const char *inPath, const FILEINFO *src, int recurses)
{
	/* Up to MAX_RECURSE levels of this frame nest on the caller's 128 KB stack
	 * (CI checks its size). These are only used between the recursive calls,
	 * never across one, so all levels share one copy of each. The paths below
	 * stay in each level's frame, and so does 'file': a folder's own stats are
	 * set on its copy after its contents are copied. */
	static FILEINFO newfile;
	static char progress[MAX_PATH * 4], inParty[MAX_NAME], outParty[MAX_NAME];
	static char replace_target[MAX_PATH];  //a file level never recurses while it holds this
	FILEINFO file = *src;
	FILEINFO *files = NULL;
	iox_stat_t iox_stat;
	char out[MAX_PATH], in[MAX_PATH], tmp[MAX_PATH], *buff = NULL, *buff2 = NULL, *copyBuff;
	int nfiles, i;
	u32 listed;
	u64 size = 0;
	u64 original_size = 0;
	int ret = -1, pfsout = -1, pfsin = -1, in_fd = -1, out_fd = -1, buffSize, bytesRead, bytesWritten;
	int dash_progress = 0;
	int exploit_ok = 0; /* the protected-folder question was already asked */
	CopyChunk chunk;
	int buffCount = 1, buffIndex = 0;
	int dummy;
	int replacing = 0, reserved = 0;
	int speed = 0;
	int remain_time = -1, TimeDiff = 0;
	int eta_sample_speed = -1, smooth_speed = -1, EtaTimeDiff = 0;
	u64 old_size = 0, SizeDiff = 0;
	u64 eta_old_size = 0, EtaSizeDiff = 0;
	u64 OldTime = 0LL;
	u64 EtaOldTime = 0LL;
	mcT_header *mcT_head_p = (mcT_header *)&file.stats;
	int psu_pad_size = 0, PSU_restart_f = 0, psu_huge = 0, psu_kept = 0;
	char *cp, *np;
#if FILEOP_TRACE
	int trace_net_copy = 0;
	int trace_vmc_copy = 0;
	unsigned int trace_chunk_index = 0;
	u64 chunk_remaining_before = 0;
#endif
	u64 CurrentTime = 0LL;

	snprintf(copy_diag.name, sizeof(copy_diag.name), "%.39s", file.name);
	copy_diag.done = copy_diag.total = 0;
	filerCopyDiagStage("Preparing devices");
	inParty[0] = outParty[0] = '\0';
	if (recurses + 1 >= MAX_RECURSE)
		return copyDiagFail(-1);

#if FILEOP_TRACE
	trace_vmc_copy = (!strncmp(inPath, "vmc", 3) || !strncmp(outPath, "vmc", 3));
#endif

	if (prepareTransferDeviceStacks(inPath, outPath) != TRANSFER_STACK_READY) {
#if FILEOP_TRACE
		if (trace_vmc_copy)
			printf("[VMC_COPY] stack-ready failed inPath='%s' outPath='%s' name='%s' recurse=%d\n",
			       inPath, outPath, file.name, recurses);
#endif
		return copyDiagFail(-1);
	}

	PM_flag[recurses + 1] = PM_NORMAL;  //assume normal mode for next level
	PM_file[recurses + 1] = -1;         //assume that no special file is needed

restart_copy:  //restart point for PM_PSU_RESTORE to reprocess modified arguments

	newfile = file;  //assume that no renaming is to be done

	if (PasteMode == PM_RENAME && recurses == 0) {  //if renaming requested and valid
		if (keyboard(newfile.name, 36) <= 0)        //if name entered by user made the result invalid
			strcpy(newfile.name, file.name);        //  recopy newname from file.name
	}                                               //ends if clause for renaming name entry
	//Here the struct 'newfile' is FILEINFO for destination, regardless of renaming
	//for non-renaming cases this is always identical to the struct 'file'

	if (!strncmp(inPath, "hdd", 3)) {
		if (getHddParty(inPath, &file, inParty, in) < 0)
			return copyMapFailed(recurses);
		/* Re-resolve/mount source partition each copy so stale browser mounts do not break paste/move. */
		pfsin = mountParty(inParty);
		if (pfsin < 0)
			return copyMapFailed(recurses);
		in[3] = pfsin + '0';
#if FILEOP_TRACE
		printf("[FILEOP] hdd-map src %s:pfs%d:%s recurse=%d\n",
		       inParty, pfsin, in + 5, recurses);
#endif
#ifdef DVRP
	} else if (!strncmp(inPath, "dvr_hdd", 7)) {
		if (getHddDVRPParty(inPath, &file, inParty, in) < 0)
			return copyMapFailed(recurses);
		pfsin = mountDVRPParty(inParty);
		if (pfsin < 0)
			return copyMapFailed(recurses);
		in[7] = pfsin + '0';
#endif
	} else
		sprintf(in, "%s%s", inPath, file.name);

	if (!strncmp(outPath, "hdd", 3)) {
		if (getHddParty(outPath, &newfile, outParty, out) < 0)
			return copyMapFailed(recurses);
		/* Re-resolve/mount destination partition each copy so stale browser mounts do not break paste/move. */
		pfsout = mountParty(outParty);
		if (pfsout < 0)
			return copyMapFailed(recurses);
		out[3] = pfsout + '0';
#if FILEOP_TRACE
		printf("[FILEOP] hdd-map dst %s:pfs%d:%s recurse=%d\n",
		       outParty, pfsout, out + 5, recurses);
#endif
#ifdef DVRP
	} else if (!strncmp(outPath, "dvr_hdd", 7)) {
		if (getHddDVRPParty(outPath, &newfile, outParty, out) < 0)
			return copyMapFailed(recurses);
		pfsout = mountDVRPParty(outParty);
		if (pfsout < 0)
			return copyMapFailed(recurses);
		out[7] = pfsout + '0';
#endif
	} else
		sprintf(out, "%s%s", outPath, newfile.name);

	strcpy(tmp, out);
	genLimObjName(tmp, 0);  //the name it gets there: a new name can name the source once cut to fit
	if (PasteMode != PM_PSU_BACKUP && (!strcmp(in, out) || !strcmp(in, tmp))) {
		if (PSU_restart_f)  //the first pass found them different: a mapping changed under the open .psu
			return copyMapFailed(recurses);
		return COPY_KEPT_DESTINATION;  //in and out are the same: nothing to copy, nor for a Move to delete
	}

#if FILEOP_TRACE
	trace_net_copy = (!strncmp(in, "host", 4) || !strncmp(in, "udpfs", 5)
	                  || !strncmp(out, "host", 4) || !strncmp(out, "udpfs", 5));
	trace_vmc_copy = (trace_vmc_copy || !strncmp(in, "vmc", 3) || !strncmp(out, "vmc", 3));
	if (trace_vmc_copy) {
		printf("[VMC_COPY] start recurse=%d mode=%d inPath='%s' outPath='%s' in='%s' out='%s' name='%s' attr=0x%x size=%u:%u\n",
		       recurses, PM_flag[recurses], inPath, outPath, in, out, file.name,
		       file.stats.AttrFile, file.stats.Reserve2, file.stats.FileSizeByte);
	}
#endif

	//Here 'in' and 'out' are complete pathnames for the object to copy
	if (PasteMode != PM_PSU_RESTORE || (recurses == 0 && !PSU_restart_f)) {
		filerCopyDiagStage("Recording move source");
		if ((ret = moveRecord(inPath, src->name)) < 0)
			return copyDiagFail(ret);
	}
	//patched to contain appropriate 'pfs' refs where args used 'hdd'
	//The physical device specifiers remain in 'inPath' and 'outPath'

	//Here we have an object to copy, which may be either a file or a folder
	if (file.stats.AttrFile & sceMcFileAttrSubdir) {
		//Here we have a folder to copy, starting with an attempt to create it
		//This is where we must act differently for PSU backup, creating a PSU file instead
		if (PasteMode == PM_PSU_BACKUP && recurses) {
			filerCopyDiagStage("Adding subfolder to PSU");
			return copyDiagFail(-1);  //abort, as subfolders are not copied to PSU backups
		}
		//This level's listing is allocated before this level removes or creates
		//anything at the destination, so failing to allocate it leaves an older PSU
		//backup or save as it was. (Each file's copy buffer is allocated later.)
		//A PSU is read one entry at a time, so restoring one needs one entry.
		files = (FILEINFO *)memalign(64, ((PasteMode == PM_PSU_RESTORE && PSU_restart_f) ? 1 : MAX_ENTRY) * sizeof(FILEINFO));
		if (files == NULL) {
			filerCopyDiagStage("Listing source");
			ret = copyDiagFail(-ENOMEM);
			goto folder_exit;
		}
		//The source folder is listed next, also before anything at the destination
		//changes: a folder that cannot be opened or read to its end, or that holds
		//more than a listing can, leaves the destination as it was (and a Move its
		//source). A PSU being restored is read one entry at a time instead.
		if (!(PasteMode == PM_PSU_RESTORE && PSU_restart_f)) {
			filerCopyDiagStage("Listing source");
			sprintf(tmp, "%s%s/", inPath, file.name);
			nfiles = getDirComplete(tmp, files, NULL);
			if (nfiles < 0) {
				ret = copyDiagFail(nfiles);
				goto folder_exit;
			}
			if (move_manifest.enabled && !filerDirReadComplete())
				move_manifest.error = -ENOTSUP;
		}
		if (PasteMode == PM_PSU_BACKUP) {
			int card_backup = mcPathUnit(outPath) >= 0;
			size_t in_length = strlen(in);

			if (card_backup && !strncmp(outPath, in, in_length) && outPath[in_length] == '/') {
				filerCopyDiagStage("Destination is inside the source save");
				ret = copyDiagFail(-EINVAL);
				goto folder_exit;
			}
			i = strlen(out) - 1;
			if (out[i] == '/')
				out[i] = 0;
			psu_huge = setting->PSU_HugeNames;
		psu_backup_name:  //named again, after the folder too, when its title is another save's
			strcpy(tmp, out);
			np = tmp + strlen(tmp) - strlen(file.name);  //np = start of the pure filename
			cp = tmp + strlen(tmp);                      //cp = end of the pure filename
			if (!psu_huge)
				cp = np;  //cp = start of the pure filename

			if (fileShowTitles() || psu_huge) {  //at request, use game title
				ret = filerGetGameTitle(inPath, &file, file.title);
				if ((ret == 0) && file.title[0] && psu_huge) {
					*cp++ = '_';
					*cp = '\0';
				}
				transcpy_sjis(cp, file.title);
			}
			//Here game title has been used for the name if requested, either alone
			//or combined with the original folder name (for PSU_HugeNames)

			if (np[0] == 0)             //If name is now empty (bad gamesave title)
				strcpy(np, file.name);  //revert to normal folder name

			for (i = 0; np[i];) {
				i = strcspn(np, "\"\\/:*?<>|");  //Filter out illegal name characters
				if (np[i])
					np[i] = '_';
			}
			//Here illegal characters, from either title or original folder name
			//have been filtered out (replaced by underscore) to ensure compatibility

			cp = tmp + strlen(tmp);        //set cp pointing to the end of the filename
			if (setting->PSU_DateNames) {  //at request, append modification timestamp string
				sprintf(cp, "_%04d-%02d-%02d_%02d-%02d-%02d",
				        mcT_head_p->mTime.year, mcT_head_p->mTime.month, mcT_head_p->mTime.day,
				        mcT_head_p->mTime.hour, mcT_head_p->mTime.min, mcT_head_p->mTime.sec);
			}
			//Here a timestamp has been added to the name if requested by PSU_DateNames

			genLimObjName(tmp, card_backup ? 5 : 4);  //The card rename needs room for the terminator too.
			strcat(tmp, ".psu");    //add the PSU file extension
#if defined(ETH) || defined(UDPFS)
			if (!strncmp(tmp, "host:/", 6))
				makeHostPath(tmp, tmp);
#endif
			//Saves of one game share a name taken from their title alone. A backup of
			//another save (or a file that is no PSU) of that name stays, and this one
			//is named after its folder too, as PSU_HugeNames names it: replacing that
			//backup would lose the other save after a Move
			if ((card_backup || (!psu_huge && fileShowTitles() && file.title[0])) &&
			    psu_backup_holds_other_save(tmp, mcT_head_p)) {
				if (!psu_huge && fileShowTitles() && file.title[0]) {
					psu_huge = 1;
					goto psu_backup_name;
				}
				filerCopyDiagStage("A different backup or file uses this PSU name");
				ret = copyDiagFail(-EEXIST);
				goto folder_exit;
			}
			if (setting->PSU_DateNames && setting->PSU_NoOverwrite) {
				if (0 <= (out_fd = genOpen(tmp, FIO_O_RDONLY))) {  //Name conflict ?
					genClose(out_fd);
					out_fd = -1;
					ret = COPY_KEPT_DESTINATION;  //that backup stays, so a Move keeps the save too
					goto folder_exit;
				}
			}
			//here tmp is the name of the .psu, which this level keeps there until it
			//finalizes it: an older one stays until the new one is complete
			filerCopyDiagStage("Creating PSU");
			ret = psu_backup_create_root_image(tmp, mcT_head_p, &out_fd, &PSU_content);
			if (ret < 0) {
				if (card_backup && ret == -EEXIST)
					filerCopyDiagStage("PSU staging or recovery file already exists");
				ret = copyDiagFail(ret);
				goto folder_exit;
			}
			PM_file[recurses + 1] = out_fd;
			PM_flag[recurses + 1] = PM_PSU_BACKUP;  //Set PSU backup mode for next level
		} else {  //any other PasteMode than PM_PSU_BACKUP
			if (PasteMode == PM_PSU_RESTORE && PSU_restart_f) {
				//The files' copy buffer is reserved before an existing save can be
				//replaced, so that a restore without that memory leaves it whole.
				//No file in the .psu is bigger than the .psu, measured here.
				filerCopyDiagStage("Measuring source");
				size = genLseek(PM_file[recurses + 1], 0, SEEK_END);
				if ((s64)size < 0) {
					ret = copyDiagFail(-EIO);
					goto folder_exit;
				}
				//Each entry is checked before then too, so that a .psu cut short
				//leaves it whole; the .psu is then back at its first entry.
				filerCopyDiagStage("Checking PSU");
				ret = psu_restore_check_entries(PM_file[recurses + 1], PSU_content, size);
				if (ret < 0) {
					ret = copyDiagFail(ret);
					goto folder_exit;
				}
				filerCopyDiagStage("Allocating buffer");
				psu_restore_buff_size = copyBufferSize(in, out, size);
				psu_restore_buff = (char *)memalign(64, psu_restore_buff_size);
				if (psu_restore_buff == NULL) {
					ret = copyDiagFail(-ENOMEM);
					goto folder_exit;
				}
			}
			filerCopyDiagStage("Creating directory");
			/* a PSU names its own folder: a restore that would create or replace a
			 * protected (exploit or system-update) folder asks first, once */
			exploit_ok = 0;
			if (PasteMode == PM_PSU_RESTORE && filerIsExploitProtectedPath(outPath, &newfile)) {
				if (filerConfirmExploitModify(outPath, &newfile) < 0) {
					ret = copyDiagFail(-1);
					goto folder_exit;
				}
				exploit_ok = 1;
			}
			ret = newdir(outPath, newfile.name);
			if (ret == -17) {  //NB: 'newdir' must return -17 for ALL pre-existing folder cases
				ret = filerGetGameTitle(outPath, &newfile, newfile.title);
				transcpy_sjis(tmp, newfile.title);
				sprintf(progress,
				        "%s:\n"
				        "%s%s/\n"
				        "\n"
				        "%s:\n",
				        LNG(Name_conflict_for_this_folder), outPath,
				        file.name, LNG(With_gamesave_title));
				if (tmp[0])
					strcat(progress, tmp);
				else
					strcat(progress, LNG(Undefined_Not_a_gamesave));
				sprintf(tmp, "\n\n%s ?", LNG(Do_you_wish_to_overwrite_it));
				strcat(progress, tmp);
				if (ynDialog(progress) < 0) {
					/* one of several .psu: skip it and keep its save (as wLaunchELF_R3Z) */
					if (PasteMode == PM_PSU_RESTORE && nclipFiles > 1 &&
					    ynDialog("Skip this save and extract the rest?") >= 0) {
						ret = COPY_KEPT_DESTINATION;
						goto folder_exit;
					}
					ret = copyDiagFail(-1);
					goto folder_exit;
				}
				if (PasteMode == PM_PSU_RESTORE) {
					if (!exploit_ok && filerConfirmExploitDelete(outPath, &newfile) < 0) {
						ret = copyDiagFail(-1);
						goto folder_exit;
					}
					ret = delete (outPath, &newfile);  //Attempt recursive delete
					if (ret < 0 || newdir(outPath, newfile.name) < 0) {
						ret = copyDiagFail(-1);
						goto folder_exit;
					}
				} else if (!filerIsExploitProtectedPath(outPath, NULL) &&
				           filerConfirmExploitModify(outPath, &newfile) < 0) {
					ret = copyDiagFail(-1);
					goto folder_exit;
				}
				drawMsg(LNG(Pasting));
			} else if (ret < 0) {
#if FILEOP_TRACE
				if (trace_vmc_copy)
					printf("[VMC_COPY] mkdir failed outPath='%s' name='%s' out='%s' ret=%d recurse=%d\n",
					       outPath, newfile.name, out, ret, recurses);
#endif
				ret = copyDiagFail(ret);  //preserve the destination filesystem error
				goto folder_exit;
			}

			//Set save folder attributes for __common partition when copying to HDD to make it show up in the HDD-OSD Browser
			if (isHddCommonParty(outParty) && !(file.stats.AttrFile & sceMcFileAttrPDAExec))
				setHddOsdSaveAttributes(out, file.stats.AttrFile & sceMcFileAttrDupProhibit);
		}
		//Here a destination folder, or a PSU file exists, ready to receive files
		sprintf(in, "%s%s/", inPath, file.name);      //restore phys dev spec to 'in'
		sprintf(out, "%s%s", outPath, newfile.name);  //restore phys dev spec to 'out'
		genLimObjName(out, 0);                        //Limit dest folder name
		strcat(out, "/");                             //Separate dest folder name

		if (PasteMode == PM_PSU_RESTORE && PSU_restart_f) {
			nfiles = PSU_content;
			for (i = 0; i < nfiles; i++) {
				ret = psu_restore_read_file_entry(PM_file[recurses + 1], &files[0], &psu_pad_size);
				if (ret > 0)  //Dummy/Pseudo folder entry
					continue;
				if (ret < 0) {
					ret = -1;
					break;
				}
				//Finally we can make the recursive call
				if ((ret = copy(out, in, &files[0], recurses + 1)) < 0) {
#if FILEOP_TRACE
					if (trace_vmc_copy)
						printf("[VMC_COPY] psu child failed parent_in='%s' parent_out='%s' child='%s' ret=%d recurse=%d\n",
						       in, out, files[0].name, ret, recurses);
#endif
					break;
				}
				//We must also step past any file padding, for next header
				if (psu_pad_size)
					genLseek(PM_file[recurses + 1], psu_pad_size, SEEK_CUR);
				//finally, we must adjust attributes of the new file copy, to ensure
				//correct timestamps and attributes (requires MC-specific functions)
				if (!strncmp(out, "mc", 2))
					psu_restore_apply_entry_stats_to_mc(out, &files[0].stats, MC_SFI);
#ifdef XFROM
				else if (!strncmp(out, "xfrom", 5)) {
					strcpy(tmp, out);
					strncat(tmp, (const char *)files[0].stats.EntryName, 32);
					applyMcInfoToXfromPath(tmp, &files[0].stats);
				}
#endif
			}                                 //ends main for loop of valid PM_PSU_RESTORE mode
			genClose(PM_file[recurses + 1]);  //Close the PSU file
			                                  //Finally fix the stats of the containing folder
			                                  //It has to be done last, as timestamps would change when fixing files
			                                  //--- This has been moved to a later clause.
		} else {                              //Any other mode than a valid PM_PSU_RESTORE
			ret = 0;  //An empty listing succeeds regardless of optional title lookup.
			//'files' holds the listing made above, before the destination was touched
			for (i = 0; i < nfiles; i++) {
				if ((ret = copy(out, in, &files[i], recurses + 1)) < 0) {
#if FILEOP_TRACE
					if (trace_vmc_copy)
						printf("[VMC_COPY] child failed parent_in='%s' parent_out='%s' child='%s' ret=%d recurse=%d\n",
						       in, out, files[i].name, ret, recurses);
#endif
					break;
				}
			}  //ends main for loop for all modes other than valid PM_PSU_RESTORE
			//The source is listed again and must hold just what was copied. A USB
			//(FAT, exFAT), MMCE or cdfs read that fails ends a listing as if the
			//folder ended there, and a Move must not delete what that listing missed.
			if (ret >= 0) {
				filerCopyDiagStage("Listing source again");
				listed = listingSum(files, nfiles);
				i = getDirComplete(in, files, NULL);  //the number of entries now
				if (i < 0)
					ret = copyDiagFail(i);
				else if (i != nfiles || listingSum(files, i) != listed)
					ret = copyDiagFail(-EIO);
				if (move_manifest.enabled && !filerDirReadComplete())
					move_manifest.error = -ENOTSUP;
			}
		}
		//folder contents are copied by the recursive call above, with error handling below
		free(files);
		files = NULL;
		free(psu_restore_buff);  //reserved only by a PSU restore's folder level
		psu_restore_buff = NULL;
		if (ret < 0) {
			if ((PM_flag[recurses + 1] == PM_PSU_BACKUP) && (PM_file[recurses + 1] >= 0))
				psu_backup_discard_root_image(PM_file[recurses + 1], tmp);  //an older .psu stays
			return copyDiagFail(-1);
		}

		//Here folder contents have been copied error-free, but we also need to copy
		//attributes and timestamps, and close the attribute/PSU file if such was used
		//Lots of stuff need to be done here to make PSU operations work properly
		if (PM_flag[recurses + 1] == PM_PSU_BACKUP) {  //PSU Backup mode folder paste closure
			//as for a file, a udpfs: .psu is read back before a Move deletes the save:
			//the bytes written are measured before it is finished and published (copied
			//to its name, as udpfs: cannot rename), and the published .psu is read back
			s64 psu_size = strncmp(tmp, "udpfs", 5) ? 0 : genLseek(PM_file[recurses + 1], 0, SEEK_CUR);

			if (psu_size < 0) {  //no size to read the published .psu back against: the older one stays
				filerCopyDiagStage("Measuring PSU");
				psu_backup_discard_root_image(PM_file[recurses + 1], tmp);
				return copyDiagFail((int)psu_size);
			}
			filerCopyDiagStage("Finishing PSU");
			ret = psu_backup_finalize_root_image(PM_file[recurses + 1], tmp, mcT_head_p, PSU_content, &psu_kept);
			if (ret < 0) {
				if (psu_kept)  //the older .psu is gone, and the new one could not take its name
					filerCopyDiagStage("Replacing PSU, new one kept as .ps~");
				return copyDiagFail(ret);
			}
			if (!strncmp(tmp, "udpfs", 5)) {
				ret = verifyUdpfsCopy(tmp, psu_size, NULL);
				psu_backup_settle(tmp, ret >= 0);
				if (ret < 0)
					return copyDiagFail(ret);
			}
		} else if (PM_flag[recurses + 1] == PM_NORMAL) {             //Normal mode folder paste closure
			if (!strncmp(out, "mc", 2)) {                            //Handle folder copied to MC
				ensureMemoryCardPortAccessible(out[2] - '0');
				ret = MC_SFI;                                   //default request for changing entire mcTable
				if (!isMemoryCardLikePath(in)) {                //Handle folder copied from non-MC/non-VMC to MC
					file.stats.AttrFile = MC_ATTR_norm_folder;  //normalize MC folder attribute
#if defined(ETH) || defined(UDPFS)
					if (!strncmp(in, "host", 4) || !strncmp(in, "udpfs", 5)) {  //Handle folder copied from host/udpfs to MC
						ret = 4;                                //request change only of main attribute for host:
					}                                           //ends host: source clause
#endif
				}                                               //ends non-MC/non-VMC source clause
				if (ret == MC_SFI)
					applyMcInfoToMcPath(out, &file.stats);
				else {
					mcGetInfo(MC_UNIT_PORT(out[2] - '0'), MC_UNIT_SLOT(out[2] - '0'), &dummy, &dummy, &dummy);  //Wakeup call
					mcSync(0, NULL, &dummy);
					mcSetFileInfo(MC_UNIT_PORT(out[2] - '0'), MC_UNIT_SLOT(out[2] - '0'), &out[4], &file.stats, ret);
					mcSync(0, NULL, &dummy);
				}
			} else if (!strncmp(out, "vmc", 3)) {               //Handle folder copied to VMC
				applyMcInfoToVmcPath(out, &file.stats);
#ifdef XFROM
			} else if (!strncmp(out, "xfrom", 5)) {             //Handle folder copied to XFROM
				if (!isMemoryCardLikePath(in))                  //Handle folder copied from non-MC/non-VMC/non-XFROM
					file.stats.AttrFile = MC_ATTR_norm_folder;  //normalize MC folder attribute
				applyMcInfoToXfromPath(out, &file.stats);
#endif
			} else {                                            //Handle folder copied to non-MC
				if (!strncmp(out, "host", 4) || !strncmp(out, "udpfs", 5)) {  //for files copied to host/udpfs: we skip Chstat
#ifdef SMB
				} else if (smbPathKind(out) != SMB_PATH_NONE) {  //for files copied to smb: we skip Chstat
#endif
				} else if (!strncmp(out, "mass", 4)) {  //for files copied to mass: we skip Chstat
#ifdef MX4SIO
				} else if (!strncmp(out, "mx4sio", 6)) {  //for files copied to mx4sio: we skip Chstat
#endif
				} else if (!strncmp(out, "ata", 3) || isPcCardCfPath(out)) {  //for files copied to ata/cf: we skip Chstat
				} else {                                //for other devices we use fileXio_ stuff
					memcpy(iox_stat.ctime, (void *)&file.stats._Create, 8);
					memcpy(iox_stat.mtime, (void *)&file.stats._Modify, 8);
					memcpy(iox_stat.atime, iox_stat.mtime, 8);
					ret = FIO_CST_CT | FIO_CST_AT | FIO_CST_MT;  //Request timestamp stat change
#if defined(ETH) || defined(UDPFS)
					if (!strncmp(in, "host", 4) || !strncmp(in, "udpfs", 5)) {  //Handle folder copied from host/udpfs:
						ret = 0;                                 //Request NO stat change
					}
#endif
					dummy = fileXioChStat(out, &iox_stat, ret);
				}
			}
		}
		if ((PM_flag[recurses + 1] == PM_PSU_RESTORE) && !strncmp(out, "mc", 2)) {
			//Finally fix the stats of the containing folder
			//It has to be done last, as timestamps would change when fixing files
			applyMcInfoToMcPath(out, &file.stats);
		} else if ((PM_flag[recurses + 1] == PM_PSU_RESTORE) && !strncmp(out, "vmc", 3)) {
			applyMcInfoToVmcPath(out, &file.stats);
#ifdef XFROM
		} else if ((PM_flag[recurses + 1] == PM_PSU_RESTORE) && !strncmp(out, "xfrom", 5)) {
			applyMcInfoToXfromPath(out, &file.stats);
#endif
		}
		//the return code below is used if there were no errors copying a folder
		return 0;

	folder_exit:  //A folder level that stops before its listing is used, returning 'ret'
		free(files);
		free(psu_restore_buff);
		psu_restore_buff = NULL;
		if (PM_flag[recurses + 1] == PM_PSU_RESTORE && PM_file[recurses + 1] >= 0) {
			genClose(PM_file[recurses + 1]);  //The PSU that the file branch opened to restore it
			PM_file[recurses + 1] = -1;
		}
		return ret;
	}

	//Here we know that the object to copy is a file, not a folder
	//But in PSU Restore mode we must treat PSU files as special folders, at level 0.
	//and recursively call copy with higher recurse level to process the contents
	if (PasteMode == PM_PSU_RESTORE && recurses == 0) {
		if (!genCmpFileExt(in, "psu"))
			goto non_PSU_RESTORE_init;  //if not a PSU file, go do normal pasting

		filerCopyDiagStage("Opening source");
		if (psu_restore_open_root_image(in, &file, &in_fd, &PSU_content) < 0)
			return copyDiagFail(-1);  //unreadable, or not a PSU (its first entry must be a folder)
		PM_file[recurses + 1] = in_fd;           //File descriptor for PSU
		PM_flag[recurses + 1] = PM_PSU_RESTORE;  //Mode flag for recursive entry
		//The helper above transformed the PSU header into a folder-like FILEINFO entry
		PSU_restart_f = 1;
		filerCopyDiagStage("Preparing devices");  //the second pass maps its paths again
		goto restart_copy;
	}
non_PSU_RESTORE_init:
	//It is now time to open the input file, indicated by 'in_fd'
	//But in PSU Restore mode we must use the already open PSU file instead
	if (PM_flag[recurses] == PM_PSU_RESTORE) {
		in_fd = PM_file[recurses];
		size = mcT_head_p->size;
		} else {  //Any other mode than PM_PSU_RESTORE
#if defined(ETH) || defined(UDPFS)
			if (!strncmp(in, "host:/", 6))
				makeHostPath(in, in);
#endif
			filerCopyDiagStage("Opening source");
			in_fd = genOpen(in, FIO_O_RDONLY);
			if (in_fd < 0) {
				ret = in_fd;
#if FILEOP_TRACE
				if (trace_vmc_copy)
					printf("[VMC_COPY] input open failed in='%s' ret=%d recurse=%d\n", in, ret, recurses);
#endif
				goto copy_file_exit;
			}
			{
				filerCopyDiagStage("Measuring source");
				s64 in_size = genLseek(in_fd, 0, SEEK_END);
				if (in_size < 0) {
					ret = (int)in_size;
#if FILEOP_TRACE
					if (trace_vmc_copy)
						printf("[VMC_COPY] input size failed in='%s' fd=%d ret=%d recurse=%d\n",
						       in, in_fd, ret, recurses);
#endif
					goto copy_file_exit;
				}
				size = (u64)in_size;
			}
			filerCopyDiagStage("Rewinding source");
			if (genLseek(in_fd, 0, SEEK_SET) != 0) {
				ret = -EIO;
				goto copy_file_exit;
			}
		}

	copy_diag.total = size;
	//Here the input file has been opened, indicated by 'in_fd'
	//It is now time to open the output file, indicated by 'out_fd'
	//except in the case of a PSU backup, when we must add a header to PSU instead
	if (PM_flag[recurses] == PM_PSU_BACKUP) {
		//The .psu is the folder level's, which closes it once whatever happens here:
		//every exit below leaves it open (out_fd = -1) instead of closing it
		filerCopyDiagStage("Writing PSU entry");
		if (psu_backup_begin_file_entry(PM_file[recurses], mcT_head_p, &psu_pad_size, &PSU_content) < 0) {
			ret = -EIO;
			goto copy_file_exit;
		}
		out_fd = PM_file[recurses];
	} else {            //Any other PasteMode than PM_PSU_BACKUP needs a new output file
#if defined(ETH) || defined(UDPFS)
		if (!strncmp(out, "host:/", 6))
			makeHostPath(out, out);
#endif
		genLimObjName(out, 0);                                //Limit dest file name
		if (!strcmp(in, out)) { ret = COPY_KEPT_DESTINATION; goto copy_file_exit; }
		filerCopyDiagStage("Opening destination");
		/* On a FAT or exFAT volume a file being replaced stays until its replacement is complete:
		 * the copy is written beside it and takes its name only after it was closed and checked.
		 * Elsewhere (memory cards, network shares) the old file is removed first, as upstream. */
		replacing = 0;
		if (genIsBdmFatPath(out) && genGetStat(out, &iox_stat) >= 0 && !FIO_S_ISDIR(iox_stat.mode) &&
		    strlen(out) + sizeof(COPY_REPLACE_SUFFIX) <= MAX_PATH &&
		    strlen(strrchr(out, '/') != NULL ? strrchr(out, '/') : out) + sizeof(COPY_REPLACE_SUFFIX) <= 256) {
			strcpy(replace_target, out);
			strcat(out, COPY_REPLACE_SUFFIX);
			replacing = 1;
			if (genGetStat(out, &iox_stat) >= 0) {  //a file of that name is not ours to remove: replace as upstream
				strcpy(out, replace_target);
				replacing = 0;
			}
		}
		dummy = genRemove(out);  // Upstream: remove the old file before creating its replacement (here a leftover sibling copy).
		out_fd = genOpen(out, FIO_O_WRONLY | FIO_O_TRUNC | FIO_O_CREAT);
		if (out_fd < 0) {
			ret = out_fd;
#if FILEOP_TRACE
			if (trace_vmc_copy)
				printf("[VMC_COPY] output open failed out='%s' ret=%d recurse=%d\n", out, ret, recurses);
#endif
			goto copy_file_exit;
		}
	}

	original_size = size;
	copy_diag.total = size;
	//Here the output file has been opened, indicated by 'out_fd'
	//Game and card images need one run at any size; a replacement is classified by its final name
	if (PM_flag[recurses] != PM_PSU_BACKUP && (size >= GEN_RESERVE_MIN_BYTES || genIsLayoutSensitive(replacing ? replace_target : out))) {  //a .psu holds many entries
		CopyReserve reserve = {out_fd, replacing ? replace_target : out, size, 0};

		//Finding the run reads the allocation table, which can take seconds on a slow, full card
		filerCopyDiagStage("Reserving space");
		if (!DashFileProgress("Pasting file", file.name, size, size) || !DashFileTransferChunk(copyReserveRun, &reserve))
			copyReserveRun(&reserve);
		if (reserve.result < 0) {  //the volume failed, or cannot hold the file: do not write it
			genClose(out_fd);
			genRemove(out);
			out_fd = -1;
			ret = reserve.result;
			goto copy_file_exit;
		}
		reserved = reserve.result;
	}

	buffSize = copyBufferSize(in, out, size);  //Determine the block size

	if (buffSize == 0) {
#if FILEOP_TRACE
		if (trace_net_copy || trace_vmc_copy) {
			printf("[FILEOP] copy-empty in=%s out=%s mode=%d recurse=%d\n",
			       in, out, PM_flag[recurses], recurses);
		}
#endif
		ret = 0;
		goto copy_file_data_done;
	}

	filerCopyDiagStage("Allocating buffer");
	if (PM_flag[recurses] == PM_PSU_RESTORE) {  //the buffer that the folder level reserved
		buff = psu_restore_buff;
		if (buffSize > psu_restore_buff_size)  //only for an entry claiming more than its .psu holds
			buffSize = psu_restore_buff_size;
	} else
		buff = (char *)memalign(64, buffSize);  //Attempt buffer allocation
	if (buff == NULL) {                     //if allocation fails
		ret = -ENOMEM;
		if (PM_flag[recurses] != PM_PSU_BACKUP) {  //a PSU backup's .psu is left to its folder level
			genClose(out_fd);
			genRemove(out);
		}
		out_fd = -1;
		goto copy_file_exit_mem_err;
	}
	if (buffSize == COPY_BUFFER_FAST_DEFAULT) {
		buff2 = (char *)memalign(64, buffSize);
		if (buff2 != NULL)
			buffCount = 2;
#if FILEOP_TRACE
		else if (trace_net_copy || trace_vmc_copy)
			printf("[FILEOP] copy-double-buffer fallback in=%s out=%s buff=%d\n",
			       in, out, buffSize);
#endif
	}

	old_size = written_size;  //Note initial progress data pos
	OldTime = Timer();        //Note initial progress time
	eta_old_size = old_size;
	EtaOldTime = OldTime;
#if FILEOP_TRACE
	if (trace_net_copy || trace_vmc_copy) {
		printf("[FILEOP] copy-start in=%s out=%s size=%llu buff=%d buffers=%d mode=%d recurse=%d\n",
		       in, out, (unsigned long long)size, buffSize, buffCount, PM_flag[recurses], recurses);
	}
#endif

	while (size > 0) {  // ----- The main copying loop starts here -----

		if (size < (u64)buffSize)
			buffSize = (int)size;  //Adjust effective buffer size to remaining data

		CurrentTime = Timer();
		TimeDiff = CurrentTime - OldTime;
		OldTime = CurrentTime;
		SizeDiff = written_size - old_size;
		old_size = written_size;
		if (SizeDiff) {  //if anything was written this time
			speed = calcTransferSpeed(SizeDiff, TimeDiff);
		} else if (TimeDiff) {                     //if nothing written though time passed
			speed = 0;                             //set speed as zero
		} else {                                   //if nothing written and no time passed
			speed = -1;                            //set speed as unknown
		}

		if (CurrentTime - EtaOldTime >= TRANSFER_ETA_UPDATE_MS) {
			EtaTimeDiff = CurrentTime - EtaOldTime;
			EtaSizeDiff = written_size - eta_old_size;
			EtaOldTime = CurrentTime;
			eta_old_size = written_size;
			eta_sample_speed = calcTransferSpeed(EtaSizeDiff, EtaTimeDiff);
			if (eta_sample_speed > 0) {
				smooth_speed = smoothTransferSpeed(smooth_speed, eta_sample_speed);
				remain_time = calcRemainingTime(size, smooth_speed);
			} else if (eta_sample_speed == 0) {
				smooth_speed = 0;
				remain_time = -1;
			}
		}

		sprintf(progress, "%s : %s", LNG(Pasting_file), file.name);

		sprintf(tmp, "\n%s : ", LNG(Remain_Size));
		strcat(progress, tmp);
		if (size <= 1024)
			sprintf(tmp, "%llu %s", (unsigned long long)size, LNG(bytes));  // bytes
		else
			sprintf(tmp, "%llu %s", (unsigned long long)(size / 1024), LNG(Kbytes));  // Kbytes
		strcat(progress, tmp);

		sprintf(tmp, "\n%s: ", LNG(Current_Speed));
		strcat(progress, tmp);
		if (speed == -1)
			strcpy(tmp, LNG(Unknown));
		else if (speed <= 1024)
			sprintf(tmp, "%d %s/sec", speed, LNG(bytes));  // bytes/sec
		else
			sprintf(tmp, "%d %s/sec", speed / 1024, LNG(Kbytes));  //Kbytes/sec
		strcat(progress, tmp);

		sprintf(tmp, "\n%s : ", LNG(Remain_Time));
		strcat(progress, tmp);
		if (remain_time == -1)
			strcpy(tmp, LNG(Unknown));
		else if (remain_time < 60)
			sprintf(tmp, "%d sec", remain_time);  // sec
		else if (remain_time < 3600)
			sprintf(tmp, "%d m %d sec", remain_time / 60, remain_time % 60);  // min,sec
		else
			sprintf(tmp, "%d h %d m %d sec", remain_time / 3600, (remain_time % 3600) / 60, remain_time % 60);  // hour,min,sec
		strcat(progress, tmp);

		sprintf(tmp, "\n\n%s: ", LNG(Written_Total));
		strcat(progress, tmp);
		sprintf(tmp, "%llu %s", (unsigned long long)(written_size / 1024), LNG(Kbytes));  //Kbytes
		strcat(progress, tmp);

		sprintf(tmp, "\n%s: ", LNG(Average_Speed));
		strcat(progress, tmp);
		TimeDiff = Timer() - PasteTime;
		speed = calcTransferSpeed(written_size, TimeDiff);
		if (speed == -1)
			strcpy(tmp, LNG(Unknown));
		else {
			if (speed <= 1024)
				sprintf(tmp, "%d %s/sec", speed, LNG(bytes));  // bytes/sec
			else
				sprintf(tmp, "%d %s/sec", speed / 1024, LNG(Kbytes));  //Kbytes/sec
		}
		strcat(progress, tmp);

		dash_progress = DashFileProgress("Pasting file", file.name, size, original_size);
		if (!dash_progress) {
			if (PasteProgress_f)
				nonDialog(NULL);
			nonDialog(progress);
			PasteProgress_f = 1;
			drawMsg(file.name);
		}
#ifdef DS34
		if (readpad() && new_pad) {
#else
		if (readpad()) {
#endif
			if (-1 == ynDialog(LNG(Continue_transfer))) {
				if (PM_flag[recurses] != PM_PSU_BACKUP) {  //a PSU backup's .psu is left to its folder level
					genClose(out_fd);
					genRemove(out);
				}
				out_fd = -1;
				filerCopyDiagStage("Copy cancelled");
				ret = -1;             // flag generic error
				goto copy_file_exit;  // go deal with it
			}
			}
			copyBuff = (buffIndex == 0) ? buff : buff2;
			chunk.in_fd = in_fd;
			chunk.out_fd = out_fd;
			chunk.buf = copyBuff;
			chunk.size = buffSize;
			if (!dash_progress || !DashFileTransferChunk(copyChunkRun, &chunk))
				copyChunkIo(&chunk);
			bytesRead = chunk.read;
			bytesWritten = chunk.written;
#if FILEOP_TRACE
			chunk_remaining_before = size;
			if (trace_net_copy || trace_vmc_copy) {
				printf("[FILEOP] copy-chunk in=%s out=%s idx=%u buf=%d req=%d read=%d write=%d remain_before=%llu\n",
				       in, out, trace_chunk_index, buffIndex, buffSize, bytesRead, bytesWritten,
				       (unsigned long long)chunk_remaining_before);
			}
#endif
			if ((bytesRead != buffSize) || (bytesWritten != buffSize)) {
#if FILEOP_TRACE
				printf("[FILEOP] copy-chunk-error in=%s out=%s idx=%u req=%d read=%d write=%d remain=%llu\n",
				       in, out, trace_chunk_index, buffSize, bytesRead, bytesWritten,
				       (unsigned long long)size);
#endif
				if (PM_flag[recurses] != PM_PSU_BACKUP) {  //a PSU backup's .psu is left to its folder level
					genClose(out_fd);
					genRemove(out);
				}
				out_fd = -1;
				ret = bytesRead < 0 ? bytesRead : (bytesWritten < 0 ? bytesWritten : -EIO);
				goto copy_file_exit;
			}
			size -= buffSize;
			written_size += buffSize;
			copy_diag.done = original_size - size;
			if (buffCount > 1)
				buffIndex ^= 1;
#if FILEOP_TRACE
			trace_chunk_index++;
			if (trace_net_copy || trace_vmc_copy) {
				printf("[FILEOP] copy-chunk-ok in=%s out=%s idx=%u wrote=%d remain_after=%llu\n",
				       in, out, trace_chunk_index, bytesWritten,
				       (unsigned long long)size);
			}
#endif
		}  // ends while(size>0), ----- The main copying loop ends here -----
	ret = 0;
#if FILEOP_TRACE
	if (trace_net_copy || trace_vmc_copy) {
		printf("[FILEOP] copy-complete in=%s out=%s chunks=%u total_written=%llu\n",
		       in, out, trace_chunk_index, (unsigned long long)written_size);
	}
#endif
copy_file_data_done:
	DashFileProgress("Pasting file", file.name, 0, original_size);
	//Here the file has been copied. without error, as indicated by 'ret' above
	//but we also need to copy attributes and timestamps (as yet only for MC)
	//For PSU backup output padding may be needed, but not output file closure
	if (PM_flag[recurses] == PM_PSU_BACKUP) {
		if (psu_backup_write_padding(out_fd, psu_pad_size) < 0)
			ret = -EIO;
		out_fd = -1;  //prevent output file closure below: the folder level closes the .psu
		goto copy_file_exit;
	}

	if (out_fd >= 0) {
		filerCopyDiagStage("Closing destination");
		dummy = genClose(out_fd);
#if FILEOP_TRACE
		if (trace_vmc_copy)
			printf("[VMC_COPY] output close ret=%d out='%s' recurse=%d\n", dummy, out, recurses);
#endif
		if (dummy < 0) {
			ret = dummy;
			if (genIsBdmFatPath(out))
				genRemove(out);  //its size and allocation table may not be written: a copy of unknown integrity is not kept
		} else if ((isPcCardCfPath(out) && !isPcCardCfOnline()) || (isPcCardCfPath(in) && !isPcCardCfOnline()))
			ret = -EIO;
		out_fd = -1;  //prevent dual closure attempt
		if (ret >= 0 && !strncmp(out, "udpfs", 5))
			ret = verifyUdpfsCopy(out, original_size, in);
		if (ret >= 0 && genIsBdmFatPath(out) && (ret = copyCheckSize(out, original_size)) < 0)
			genRemove(out);  //as after a failed chunk, a wrong copy is not kept
		if (ret >= 0 && replacing) {
			/* The copy is complete. Only now the old file goes, and the copy takes its name. If removal
			 * or rename fails, the old file may already be unlinked (FatFs removes the directory entry
			 * before freeing clusters), so never delete the completed sibling during cleanup. */
			filerCopyDiagStage("Replacing destination");
			replacing = 2;  //from here the copy is finished: never removed below
			ret = genRemove(replace_target);
			if (ret >= 0)
				ret = genRenameNoReplace(out, replace_target);
			if (ret >= 0) {
				strcpy(out, replace_target);
				replacing = 0;
			}
		}
		if (ret < 0)
			goto copy_file_exit;
		if (genIsBdmFatPath(out) && reserved != 1 && genIsGameImage(out) && original_size > 0)
			copyCheckLayout(out, file.name);
	}

	if (!strncmp(out, "mc", 2)) {                                 //Handle file copied to MC
		ensureMemoryCardPortAccessible(out[2] - '0');
		ret = MC_SFI;                                 //default request for changing entire mcTable
		if (!isMemoryCardLikePath(in)) {              //Handle file copied from non-MC/non-VMC to MC
			file.stats.AttrFile = MC_ATTR_norm_file;  //normalize MC file attribute
#if defined(ETH) || defined(UDPFS)
			if (!strncmp(in, "host", 4) || !strncmp(in, "udpfs", 5)) {  //Handle folder copied from host/udpfs to MC
				ret = 4;                              //request change only of main attribute for host:
			}                                         //ends host: source clause
#endif
		}                                             //ends non-MC/non-VMC source clause
		if (ret == MC_SFI)
			applyMcInfoToMcPath(out, &file.stats);
		else {
			mcGetInfo(MC_UNIT_PORT(out[2] - '0'), MC_UNIT_SLOT(out[2] - '0'), &mctype_PSx, &dummy, &dummy);  //Wakeup call & MC type check
			mcSync(0, NULL, &dummy);
			if (mctype_PSx == 2) {                        //if copying to a PS2 MC
				mcSetFileInfo(MC_UNIT_PORT(out[2] - '0'), MC_UNIT_SLOT(out[2] - '0'), &out[4], &file.stats, ret);
				mcSync(0, NULL, &dummy);
			}
		}
	} else if (!strncmp(out, "vmc", 3)) {             //Handle file copied to VMC
		applyMcInfoToVmcPath(out, &file.stats);
#ifdef XFROM
	} else if (!strncmp(out, "xfrom", 5)) {           //Handle file copied to XFROM
		if (!isMemoryCardLikePath(in))                //Handle file copied from non-MC/non-VMC/non-XFROM
			file.stats.AttrFile = MC_ATTR_norm_file;  //normalize MC file attribute
		applyMcInfoToXfromPath(out, &file.stats);
#endif
	} else {                                          //Handle file copied to non-MC
		if (!strncmp(out, "host", 4) || !strncmp(out, "udpfs", 5)) {  //for files copied to host/udpfs: we skip Chstat
#ifdef SMB
		} else if (smbPathKind(out) != SMB_PATH_NONE) {  //for files copied to smb: we skip Chstat
#endif
		} else if (!strncmp(out, "mmce", 4)) {  //MMCE has no Chstat operation
			} else if (!strncmp(out, "mass", 4)) {  //for files copied to mass: we skip Chstat
#ifdef MX4SIO
			} else if (!strncmp(out, "mx4sio", 6)) {  //for files copied to mx4sio: we skip Chstat
#endif
			} else if (!strncmp(out, "ata", 3) || isPcCardCfPath(out)) {  //for files copied to ata/cf: we skip Chstat
			} else {                                //for other devices we use fileXio_ stuff
			memcpy(iox_stat.ctime, (void *)&file.stats._Create, 8);
			memcpy(iox_stat.mtime, (void *)&file.stats._Modify, 8);
			memcpy(iox_stat.atime, iox_stat.mtime, 8);
			ret = FIO_CST_CT | FIO_CST_AT | FIO_CST_MT;  //Request timestamp stat change
#if defined(ETH) || defined(UDPFS)
			if (!strncmp(in, "host", 4) || !strncmp(in, "udpfs", 5)) {  //Handle file copied from host/udpfs:
				ret = 0;                                 //Request NO stat change
			}
#endif
			dummy = fileXioChStat(out, &iox_stat, ret);
		}
	}
	ret = 0;  //the file was copied: 'ret' only held the attribute requests above

//The code below is also used for all errors in copying a file,
//but those cases are distinguished by a negative value in 'ret'
copy_file_exit:
	copyDiagFail(ret);
	free(buff2);
	if (buff != psu_restore_buff)  //that one is freed by the folder level that reserved it
		free(buff);
copy_file_exit_mem_err:
	copyDiagFail(ret);
#if FILEOP_TRACE
	if (trace_vmc_copy && ret < 0) {
		printf("[VMC_COPY] exit-error ret=%d recurse=%d in='%s' out='%s' in_fd=%d out_fd=%d remaining=%llu chunks=%u\n",
		       ret, recurses, in, out, in_fd, out_fd, (unsigned long long)size, trace_chunk_index);
	}
#endif
	if (PM_flag[recurses] != PM_PSU_RESTORE) {  //Avoid closing PSU file here for PSU Restore
		if (in_fd >= 0) {
			genClose(in_fd);
		}
	}
	if (out_fd >= 0) {
		genClose(out_fd);
	}
	if (replacing == 1 && ret < 0)
		genRemove(out);  //the file being replaced is still whole: its unfinished replacement goes
	return ret;
}
//------------------------------
//endfunc copy
//--------------------------------------------------------------
