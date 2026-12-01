/* Host stand-in for the dashboard and PS2 file calls src/dash_unzip.c uses. */
#ifndef UNZIP_SHIM_H
#define UNZIP_SHIM_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32;
typedef int64_t s64;
enum { MAX_PATH = 1025, DI_WARNING = 1, DI_ARCHIVE_EXTRACT = 2 };
enum { FIO_O_RDONLY = 1, FIO_O_WRONLY = 2, FIO_O_CREAT = 0x200, FIO_O_TRUNC = 0x400 };
enum { FIO_S_IFMT = 0xF000, FIO_S_IFDIR = 0x1000, FIO_S_IFREG = 0x2000 };
#define FIO_S_ISREG(m) (((m) & FIO_S_IFMT) == FIO_S_IFREG)
typedef struct { unsigned int mode; } iox_stat_t;
extern int fileMode;

int genOpen(const char *path, int mode);
s64 genLseek(int fd, s64 where, int how);
int genRead(int fd, void *buf, int size);
int genWrite(int fd, void *buf, int size);
int genClose(int fd);
int genMkdir(const char *path, int mode);
int genRemove(char *path);
int genDopen(char *path);
int genDclose(int fd);
int genGetStat(const char *path, iox_stat_t *stat);
int genFixPath(const char *inp_path, char *gen_path);

void dashStrCopy(char *dst, const char *src, int dst_size);
int dashModalConfirm(const char *title, const char *body, const char *ok_label, int danger);
void dashModalMessage(int icon, const char *title, const char *body, const char *detail);
void dashFileLoadingBegin(const char *title);
void dashLoadingStatus(const char *status, int done, int total);
void dashLoadingEnd(void);
#endif
