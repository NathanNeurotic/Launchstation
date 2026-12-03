#include "psu_functions.h"
#include "init.h"
#include "mc_unit.h"
#include <string.h>

#define PSU_HEADER_SIZE ((int)sizeof(psu_header))

void clear_psu_header(psu_header *psu)
{
	memset((void *)psu, 0, sizeof(psu_header));
}

void pad_psu_header(psu_header *psu)
{
	memset((void *)psu, 0xFF, sizeof(psu_header));
}

/* A PSU backup is written to a temporary file beside the .psu it makes: the
 * same name with ".ps~" for ".psu", so it fits wherever the .psu fits. An
 * older .psu of that name is replaced only once the new one is complete and
 * closed. A backup that stops before then removes the temporary file and
 * leaves the older .psu as it was. On a memory card, the temporary and aside
 * names must be free before a backup starts. Elsewhere, a new backup clears
 * a temporary file left by an earlier attempt.
 *
 * Replacing: where genCanRenamePath() allows a rename (memory cards, mass,
 * mx4sio, ata, PC Card CF, SMB, MMCE, HDD and DVR), the older .psu is
 * removed and the new file renamed to its name; genRenameNoReplace() checks
 * that the rename really happened. UDPFS has no rename, host files are
 * renamed only through a handle that genRenameNoReplace() does not use, and
 * any rename can still be refused by its driver: in those cases the older
 * .psu is removed and the finished file copied to its name instead. Once
 * the older .psu is removed, the finished file is the only complete backup
 * of that name, so a failure in that last rename or copy leaves it as it is,
 * under the temporary name (and no partial .psu), and says so. The save that was
 * backed up is never changed. cdfs is read-only, so a backup there fails
 * when it creates the temporary file. */
#define PSU_COPY_BUFFER 0x20000  //128 KB: a multiple of every device's sector size

static void psu_backup_temp_path(const char *path, char *temp)
{
	size_t length = strlen(path);

	memcpy(temp, path, length + 1);
	if (length)
		temp[length - 1] = '~';  //"NAME.psu" -> "NAME.ps~"
}

/* "NAME.psu" -> "NAME.p~~": where the older .psu waits during a copy. */
static void psu_backup_aside_path(const char *path, char *aside)
{
	size_t length = strlen(path);

	memcpy(aside, path, length + 1);
	if (length >= 2)
		aside[length - 1] = aside[length - 2] = '~';
}

void psu_backup_discard_root_image(int out_fd, const char *path)
{
	char temp[MAX_PATH];

	genClose(out_fd);
	psu_backup_temp_path(path, temp);
	genRemove(temp);
}

int psu_backup_holds_other_save(const char *path, const mcT_header *folder_stats)
{
	psu_header psu_head;
	int fd, other;

	fd = genOpen(path, FIO_O_RDONLY);
	if (fd < 0) {
		iox_stat_t stat;

		/* An unreadable card entry must not be treated as an empty name. */
		return mcPathUnit(path) >= 0 && genGetStat(path, &stat) != -ENOENT;
	}
	other = genRead(fd, (void *)&psu_head, sizeof(psu_head)) != PSU_HEADER_SIZE ||
	        !(psu_head.attr & sceMcFileAttrSubdir) ||
	        strncmp((const char *)psu_head.name, (const char *)folder_stats->name, sizeof(psu_head.name));
	genClose(fd);
	return other;
}

int psu_backup_create_root_image(const char *path, const mcT_header *folder_stats, int *out_fd, int *psu_content)
{
	char temp[MAX_PATH];
	psu_header psu_head;
	int fd, ret;

	psu_backup_temp_path(path, temp);
	if (mcPathUnit(path) >= 0) {
		iox_stat_t stat;

		/* On a card, either name may hold unrelated data or a recovery copy. */
		ret = genGetStat(temp, &stat);
		if (ret == -ENOENT) {
			psu_backup_aside_path(path, temp);
			ret = genGetStat(temp, &stat);
			psu_backup_temp_path(path, temp);
		}
		if (ret != -ENOENT)
			return ret < 0 ? ret : -EEXIST;
	} else {
		genRemove(temp);  //left by a backup that never finished
	}
	fd = genOpen(temp, FIO_O_WRONLY | FIO_O_TRUNC | FIO_O_CREAT);
	if (fd < 0)
		return fd;

	clear_psu_header(&psu_head);
	*psu_content = 2;
	psu_head.attr = folder_stats->attr;
	psu_head.size = *psu_content;
	psu_head.cTime = folder_stats->cTime;
	psu_head.mTime = folder_stats->mTime;
	memcpy(psu_head.name, folder_stats->name, sizeof(psu_head.name));
	psu_head.unknown_1_u16 = folder_stats->unknown_1_u16;
	psu_head.unknown_2_u64 = folder_stats->unknown_2_u64;
	if ((ret = genWrite(fd, (void *)&psu_head, sizeof(psu_head))) != PSU_HEADER_SIZE)
		goto fail;

	clear_psu_header(&psu_head);
	psu_head.attr = 0x8427;  //Standard folder attr, for pseudo "." and ".."
	psu_head.cTime = folder_stats->cTime;
	psu_head.mTime = folder_stats->mTime;
	psu_head.name[0] = '.';
	if ((ret = genWrite(fd, (void *)&psu_head, sizeof(psu_head))) != PSU_HEADER_SIZE)
		goto fail;
	psu_head.name[1] = '.';
	if ((ret = genWrite(fd, (void *)&psu_head, sizeof(psu_head))) != PSU_HEADER_SIZE)
		goto fail;

	*out_fd = fd;
	return 0;

fail:
	psu_backup_discard_root_image(fd, path);
	return ret < 0 ? ret : -EIO;
}

/* Copies the file 'from' to 'to'. A partial 'to' is not left behind. */
static int psu_backup_copy_bytes(const char *from, const char *to)
{
	char *buf;
	int in_fd, out_fd, n, ret = 0;

	buf = (char *)memalign(64, PSU_COPY_BUFFER);
	if (buf == NULL)
		return -ENOMEM;
	in_fd = genOpen(from, FIO_O_RDONLY);
	if (in_fd < 0) {
		free(buf);
		return in_fd;
	}
	out_fd = genOpen(to, FIO_O_WRONLY | FIO_O_TRUNC | FIO_O_CREAT);
	if (out_fd < 0)
		ret = out_fd;
	while (ret == 0) {
		n = genRead(in_fd, buf, PSU_COPY_BUFFER);
		if (n <= 0) {
			ret = n;  //0 at the end of the file
			break;
		}
		ret = genWrite(out_fd, buf, n);
		ret = (ret == n) ? 0 : (ret < 0 ? ret : -EIO);
	}
	if (out_fd >= 0) {
		n = genClose(out_fd);
		if (ret == 0 && n < 0)
			ret = n;
		if (ret < 0)
			genRemove((char *)to);  //a partial file is not left behind
	}
	genClose(in_fd);
	free(buf);
	return ret;
}

/* Copies the finished file 'from' to the .psu 'to'. A .psu already there is
 * first copied aside and put back if the copy fails; psu_backup_settle removes
 * it once the new one is accepted. *kept is set while the older one is gone and
 * not back: then a failure must keep 'from'. */
static int psu_backup_copy_file(const char *from, const char *to, int *kept)
{
	char aside[MAX_PATH];
	int fd, had_older, ret;

	if ((fd = genOpen(from, FIO_O_RDONLY)) < 0)
		return fd;
	genClose(fd);
	psu_backup_aside_path(to, aside);
	genRemove(aside);  //left by a backup that never finished
	if ((fd = genOpen((char *)to, FIO_O_RDONLY)) >= 0) {
		genClose(fd);
		had_older = 1;
		if ((ret = psu_backup_copy_bytes(to, aside)) < 0)
			return ret;  //the older .psu stays where it is
	} else
		had_older = 0;
	*kept = 1;
	genRemove((char *)to);  //the older .psu
	ret = psu_backup_copy_bytes(from, to);
	if (ret < 0 && had_older && psu_backup_copy_bytes(aside, to) == 0) {
		genRemove(aside);
		*kept = 0;  //the older .psu is back
	}
	return ret;
}

void psu_backup_settle(const char *path, int accepted)
{
	char aside[MAX_PATH];
	int fd;

	psu_backup_aside_path(path, aside);
	if ((fd = genOpen(aside, FIO_O_RDONLY)) < 0)
		return;  //no older .psu was set aside
	genClose(fd);
	if (accepted) {
		genRemove(aside);
		return;
	}
	genRemove((char *)path);  //the unaccepted copy
	if (psu_backup_copy_bytes(aside, path) == 0)
		genRemove(aside);  //else it stays, named .p~~
}

/* Replaces the .psu 'path' with the finished file 'temp' (see above), and
 * sets *kept once a failure must keep 'temp'. */
static int psu_backup_publish(char *temp, const char *path, int *kept)
{
	int ret;

	if (genCanRenamePath(path) && strncmp(path, "host", 4)) {
		*kept = 1;
		genRemove((char *)path);  //the older .psu
		if (genRenameNoReplace(temp, path) >= 0)
			return 0;
	}
	ret = psu_backup_copy_file(temp, path, kept);
	if (ret == 0) {
		genRemove(temp);
		if (strncmp(path, "udpfs", 5))
			psu_backup_settle(path, 1);
	}
	return ret;
}

int psu_backup_finalize_root_image(int out_fd, const char *path, const mcT_header *folder_stats, int psu_content, int *kept)
{
	char temp[MAX_PATH];
	psu_header psu_head;
	int result, closed;

	clear_psu_header(&psu_head);
	psu_head.attr = folder_stats->attr;
	psu_head.size = psu_content;
	psu_head.cTime = folder_stats->cTime;
	psu_head.mTime = folder_stats->mTime;
	memcpy(psu_head.name, folder_stats->name, sizeof(psu_head.name));
	psu_head.unknown_1_u16 = folder_stats->unknown_1_u16;
	psu_head.unknown_2_u64 = folder_stats->unknown_2_u64;
	result = genLseek(out_fd, 0, SEEK_SET) == 0 ? genWrite(out_fd, (void *)&psu_head, sizeof(psu_head)) : -EIO;
	result = (result == PSU_HEADER_SIZE) ? 0 : (result < 0 ? result : -EIO);
	genLseek(out_fd, 0, SEEK_END);
	closed = genClose(out_fd);
	if (result == 0 && closed < 0)
		result = closed;
	psu_backup_temp_path(path, temp);
	*kept = 0;
	if (result == 0)
		result = psu_backup_publish(temp, path, kept);
	if (result == 0)
		*kept = 0;
	else if (!*kept)
		genRemove(temp);
	return result;
}

int psu_backup_begin_file_entry(int psu_fd, const mcT_header *file_stats, int *psu_pad_size, int *psu_content)
{
	psu_header psu_head;

	clear_psu_header(&psu_head);
	psu_head.attr = file_stats->attr;
	psu_head.size = file_stats->size;
	psu_head.cTime = file_stats->cTime;
	psu_head.mTime = file_stats->mTime;
	memcpy(psu_head.name, file_stats->name, sizeof(psu_head.name));
	if (genWrite(psu_fd, (void *)&psu_head, sizeof(psu_head)) != PSU_HEADER_SIZE)
		return -1;

	if (psu_head.size & 0x3FF)
		*psu_pad_size = 0x400 - (psu_head.size & 0x3FF);
	else
		*psu_pad_size = 0;
	(*psu_content)++;
	return 0;
}

int psu_backup_write_padding(int psu_fd, int psu_pad_size)
{
	psu_header psu_head;
	int bytes;

	pad_psu_header(&psu_head);
	while (psu_pad_size > 0) {
		bytes = (psu_pad_size >= PSU_HEADER_SIZE) ? PSU_HEADER_SIZE : psu_pad_size;
		if (genWrite(psu_fd, (void *)&psu_head, bytes) != bytes)
			return -1;
		psu_pad_size -= bytes;
	}
	return 0;
}

/* A name in a .psu is that of its save folder in the destination, or of a
 * file in that folder. One that is empty, "." or "..", or that holds a path
 * separator (on FAT a backslash is one) would name something outside it. */
static int psu_restore_name_ok(const u8 *name)
{
	char leaf[sizeof(((psu_header *)0)->name) + 1];

	memcpy(leaf, name, sizeof(leaf) - 1);
	leaf[sizeof(leaf) - 1] = 0;
	return leaf[0] && strcmp(leaf, ".") && strcmp(leaf, "..") && !strpbrk(leaf, "/\\");
}

int psu_restore_open_root_image(const char *path, FILEINFO *folder_file, int *in_fd, int *psu_content)
{
	psu_header psu_head;
	mcT_header *mc_head = (mcT_header *)&folder_file->stats;
	int fd;

	fd = genOpen(path, FIO_O_RDONLY);
	if (fd < 0)
		return -1;
	if (genRead(fd, (void *)&psu_head, sizeof(psu_head)) != PSU_HEADER_SIZE) {
		genClose(fd);
		return -1;
	}
	/* A PSU starts with its save folder. Anything else (another format renamed
	 * to .psu, a blank file) would make copy() treat the header as a file to
	 * open, with this PSU still open. A folder named outside the destination
	 * would have the restore replace, so delete, what that name reaches. */
	if (!(psu_head.attr & sceMcFileAttrSubdir) || !psu_restore_name_ok(psu_head.name)) {
		genClose(fd);
		return -1;
	}

	mc_head->attr = psu_head.attr;
	*psu_content = psu_head.size;
	mc_head->size = 0;
	mc_head->cTime = psu_head.cTime;
	mc_head->mTime = psu_head.mTime;
	memcpy(mc_head->name, psu_head.name, sizeof(psu_head.name));
	mc_head->unknown_1_u16 = psu_head.unknown_1_u16;
	mc_head->unknown_2_u64 = psu_head.unknown_2_u64;

	memcpy(folder_file->name, psu_head.name, sizeof(psu_head.name));
	folder_file->name[sizeof(psu_head.name)] = 0;

	*in_fd = fd;
	return 0;
}

int psu_restore_read_file_entry(int psu_fd, FILEINFO *file, int *psu_pad_size)
{
	psu_header psu_head;
	mcT_header *mc_head = (mcT_header *)&file->stats;

	if (genRead(psu_fd, (void *)&psu_head, sizeof(psu_head)) != PSU_HEADER_SIZE)
		return -1;
	if ((psu_head.size == 0) && (psu_head.attr & sceMcFileAttrSubdir))
		return 1;  //Dummy/Pseudo folder entry
	if (psu_head.attr & sceMcFileAttrSubdir)
		return -1;  //Unexpected subfolder in PSU payload

	if (psu_head.size & 0x3FF)
		*psu_pad_size = 0x400 - (psu_head.size & 0x3FF);
	else
		*psu_pad_size = 0;

	mc_head->attr = psu_head.attr;
	mc_head->size = psu_head.size;
	mc_head->cTime = psu_head.cTime;
	mc_head->mTime = psu_head.mTime;
	memcpy(mc_head->name, psu_head.name, sizeof(psu_head.name));
	mc_head->unknown_1_u16 = psu_head.unknown_1_u16;
	mc_head->unknown_2_u64 = psu_head.unknown_2_u64;

	memcpy(file->name, psu_head.name, sizeof(psu_head.name));
	file->name[sizeof(psu_head.name)] = 0;

	return 0;
}

int psu_restore_check_entries(int psu_fd, int psu_content, s64 size)
{
	psu_header psu_head;
	s64 pos = sizeof(psu_head);  //the first entry, after the root header
	int i, n;

	for (i = 0; i < psu_content; i++) {
		if (genLseek(psu_fd, pos, SEEK_SET) != pos)
			return -1;
		n = genRead(psu_fd, (void *)&psu_head, sizeof(psu_head));
		if (n != PSU_HEADER_SIZE)
			return n < 0 ? n : -1;  //cut short inside a header
		pos += sizeof(psu_head);
		if (psu_head.attr & sceMcFileAttrSubdir) {
			if (psu_head.size)
				return -1;  //a subfolder, which a PSU cannot hold
			continue;       //"." or ".."
		}
		if (!psu_restore_name_ok(psu_head.name))
			return -1;  //a file that would be written outside the save folder
		if (psu_head.size > size - pos)
			return -1;  //cut short inside the file's data
		pos += ((s64)psu_head.size + 0x3FF) & ~(s64)0x3FF;  //its data and padding
	}
	return genLseek(psu_fd, sizeof(psu_head), SEEK_SET) == (s64)sizeof(psu_head) ? 0 : -1;
}

int psu_restore_apply_entry_stats_to_mc(const char *out_dir, const sceMcTblGetDir *stats, int set_mode)
{
	char path[MAX_PATH];
	int dummy;

	if (strncmp(out_dir, "mc", 2))
		return -1;
	if (snprintf(path, sizeof(path), "%s%.32s", out_dir, (const char *)stats->EntryName) >= (int)sizeof(path))
		return -1;

	ensureMemoryCardPortAccessible(path[2] - '0');
	mcGetInfo(MC_UNIT_PORT(path[2] - '0'), MC_UNIT_SLOT(path[2] - '0'), &dummy, &dummy, &dummy);
	mcSync(0, NULL, &dummy);
	mcSetFileInfo(MC_UNIT_PORT(path[2] - '0'), MC_UNIT_SLOT(path[2] - '0'), &path[4], (sceMcTblGetDir *)stats, set_mode);
	mcSync(0, NULL, &dummy);
	return 0;
}
