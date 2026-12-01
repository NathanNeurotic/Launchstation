/* Host driver for src/dash_unzip.c: the browser folder "hdd0:/PART/" is, as
 * genFixPath gives it, "pfs0:/", the directory in argv[1]; argv[2] is the .zip
 * name there and argv[3] another browser folder to use. Every file call must
 * get the translated path. Prints the result dialog, and to stderr the number
 * of reads and of screen updates without a new status. A file whose name
 * starts with "locked" cannot be opened for writing, as on a device that
 * refuses it. With UNZIP_MKDIR_OK set, the device acts as MMCE (sd2psXtd):
 * mkdir of any name already there answers 0, and a file opens as a folder
 * (smb: and nfs: answer 0 only for a folder; nfs: opens a file as a folder
 * too); its stat still says it is a file. With UNZIP_STAT_FAIL set, every stat
 * fails, as on host:. With UNZIP_CASEFOLD set, names are matched without case,
 * as on FAT (they are kept in lower case here). */
#include "dash_internal.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

void dashZipExtractHere(const char *dir, const char *name);

int fileMode = 0777;
static const char *root;
static int open_files, max_open, reads, updates;

static const char *host(const char *path, char *out, size_t size)
{
	size_t at = strlen(root) + 1;

	if (strncmp(path, "pfs0:/", 6)) abort();
	snprintf(out, size, "%s/%s", root, path + 6);
	if (getenv("UNZIP_CASEFOLD"))
		for (; out[at]; at++)
			out[at] = (char)tolower((unsigned char)out[at]);
	return out;
}
int genFixPath(const char *inp_path, char *gen_path)
{
	if (strncmp(inp_path, "hdd0:/PART/", 11)) return -19;
	sprintf(gen_path, "pfs0:/%s", inp_path + 11);
	return 0;
}
int genOpen(const char *path, int mode)
{
	char p[2200];
	const char *leaf = strrchr(path, '/');
	int fd;

	if ((mode & FIO_O_WRONLY) && !strncmp(leaf != NULL ? leaf + 1 : path, "locked", 6))
		return -13;
	fd = open(host(path, p, sizeof(p)), mode & FIO_O_WRONLY ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0644);
	if (fd >= 0 && ++open_files > max_open) max_open = open_files;
	return fd < 0 ? -1 : fd;
}
s64 genLseek(int fd, s64 where, int how) { return lseek(fd, where, how); }
int genRead(int fd, void *buf, int size) { reads++; return (int)read(fd, buf, size); }
int genWrite(int fd, void *buf, int size) { return (int)write(fd, buf, size); }
int genClose(int fd) { open_files--; return close(fd); }
int genMkdir(const char *path, int mode)
{
	char p[2200];
	int r = mkdir(host(path, p, sizeof(p)), mode);

	return r < 0 && errno == EEXIST && getenv("UNZIP_MKDIR_OK") ? 0 : r;
}
int genRemove(char *path) { char p[2200]; return unlink(host(path, p, sizeof(p))); }
int genDopen(char *path)
{
	char p[2200];
	int mmce = getenv("UNZIP_MKDIR_OK") != NULL, fd;
	size_t n = strlen(host(path, p, sizeof(p)));

	if (mmce && n > 1 && p[n - 1] == '/')
		p[n - 1] = '\0';
	fd = open(p, mmce ? O_RDONLY : O_RDONLY | O_DIRECTORY);

	if (fd >= 0 && ++open_files > max_open) max_open = open_files;
	return fd < 0 ? -1 : fd;
}
int genDclose(int fd) { open_files--; return close(fd); }
int genGetStat(const char *path, iox_stat_t *stat)
{
	char p[2200];
	size_t n = strlen(host(path, p, sizeof(p)));
	struct stat st;

	if (getenv("UNZIP_STAT_FAIL")) /* as host:, whose getstat always fails */
		return -5;
	if (n > 1 && p[n - 1] == '/') /* as MMCE and nfs: take it, a file too */
		p[n - 1] = '\0';
	if (lstat(p, &st) < 0)
		return -1;
	stat->mode = S_ISDIR(st.st_mode) ? FIO_S_IFDIR : S_ISREG(st.st_mode) ? FIO_S_IFREG : 0;
	return 0;
}
void dashStrCopy(char *dst, const char *src, int n) { snprintf(dst, n, "%s", src); }
int dashModalConfirm(const char *t, const char *b, const char *o, int d) { (void)t; (void)b; (void)o; (void)d; return 1; }
void dashModalMessage(int icon, const char *title, const char *body, const char *detail)
{
	printf("%d|%s|%s|%s\n", icon, title, body, detail ? detail : "");
}
void dashFileLoadingBegin(const char *t) { (void)t; }
void dashLoadingStatus(const char *s, int d, int t) { updates += s == NULL; if (d < 0 || d >= t) abort(); }
void dashLoadingEnd(void) {}

int main(int argc, char **argv)
{
	if (argc != 3 && argc != 4) return 2;
	root = argv[1];
	dashZipExtractHere(argc == 4 ? argv[3] : "hdd0:/PART/", argv[2]);
	fprintf(stderr, "reads=%d updates=%d\n", reads, updates);
	if (open_files != 0 || max_open > 2) { printf("handles: %d open, %d at once\n", open_files, max_open); return 1; }
	return 0;
}
