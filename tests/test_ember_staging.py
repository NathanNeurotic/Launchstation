"""Exercise Ember staging with mocked storage and the FAT driver's create mode."""

from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def function(file, signature):
    source = (ROOT / file).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}\n', start) + 3]


staging = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PATH 1025
#define EMBER_COPY_CHUNK 1024
#define FIO_O_RDONLY 1
#define FIO_O_WRONLY 2
#define FIO_O_CREAT 0x200
#define FIO_O_EXCL 0x800
#define TRANSFER_STACK_READY 1

typedef struct { int unused; } iox_stat_t;
struct fxio_open_packet { char pathname[512]; };
static const char donor[] = "mc0:/BOOT/ember.elf";
static const char *logical, *resolved;
static const unsigned char elf[] = {0x7f, 'E', 'L', 'F', 17, 41};
static unsigned char dest_data[sizeof elf];
static int fileMode, copies, verifies, removed, exists, file_size, source_reads;
static int preflight_error, fix_error, reset_on_fix, stat_error, race, short_write;
static int read_error, close_error, bad_readback, opened, invalidate;
static unsigned int generation;

static int prepareTransferDeviceStacks(const char *source, const char *dest)
{
    assert(!opened && !strcmp(source, donor) && !strcmp(dest, logical));
    return preflight_error ? -ENODEV : TRANSFER_STACK_READY;
}
static int openPathForRead(const char *path, char *out, size_t size)
{
    (void)out;
    (void)size;
    assert(!opened && !strcmp(path, donor));
    opened++;
    return 1;
}
static unsigned int getIopResetGeneration(void) { return generation; }
static int genFixPath(const char *path, char *fixed)
{
    assert(opened == 1 && !strcmp(path, logical));
    if (reset_on_fix) { generation++; opened = 0; }
    snprintf(fixed, MAX_PATH, "%s", resolved);
    return fix_error ? -ENODEV : 0;
}
static int genGetStat(const char *path, iox_stat_t *st)
{
    (void)st;
    assert(!strcmp(path, resolved));
    return stat_error ? -EIO : exists ? 0 : -ENOENT;
}
static int fileXioOpen(const char *path, int mode, int perm)
{
    (void)perm;
    assert(!strcmp(path, resolved));
    if (mode == FIO_O_RDONLY) {
        assert(!opened && exists);
        verifies++;
        opened++;
        return 3;
    }
    assert(mode == (FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL));
    assert(opened == 1);
    copies++;
    if (race) { exists = 1; return -EEXIST; }
    assert(!exists);
    exists = 1;
    opened++;
    return 2;
}
static int genRead(int fd, void *data, int count)
{
    if (fd == 3) {
        assert(exists && opened == 1 && count == 4);
        memcpy(data, dest_data, count);
        if (bad_readback) ((char *)data)[0] = 0;
        return count;
    }
    assert(fd == 1 && count >= (int)sizeof elf);
    if (source_reads++) return read_error ? -EIO : 0;
    memcpy(data, elf, sizeof elf);
    return sizeof elf;
}
static int genWrite(int fd, void *data, int count)
{
    assert(fd == 2 && opened == 2 && count == (int)sizeof elf);
    file_size = short_write ? count - 1 : count;
    memcpy(dest_data, data, file_size);
    return file_size;
}
static int genClose(int fd)
{
    assert(opened > 0);
    opened--;
    return fd == 2 && close_error ? -EIO : 0;
}
static void filerSizeCacheInvalidate(const char *path)
{
    assert(!strcmp(path, resolved));
    invalidate++;
}
static int genRemove(const char *path)
{
    assert(exists && !opened && !strcmp(path, resolved));
    exists = 0;
    removed++;
    return 0;
}
''' + function('src/ember.c', 'static int readElfHeader(') + function('src/ember.c', 'static int copyElf(') + r'''
static void reset(void)
{
    copies = verifies = removed = exists = file_size = source_reads = 0;
    preflight_error = fix_error = reset_on_fix = stat_error = race = short_write = 0;
    read_error = close_error = bad_readback = opened = invalidate = 0;
}
int main(void)
{
    char oversized[513];
    const char *paths[][2] = {
        {"usb0:/Ember/ember.elf", "usb0:Ember/ember.elf"},
        {"hdd0:/+APPS/Ember/ember.elf", "pfs2:/Ember/ember.elf"},
        {"mass1:/Ember/ember.elf", "mass1:Ember/ember.elf"},
    };
    for (unsigned int i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        logical = paths[i][0]; resolved = paths[i][1];
        reset();
        assert(copyElf(donor, logical));
        assert(exists && file_size == sizeof elf && !memcmp(elf, dest_data, sizeof elf));
        assert(!opened && copies == 1 && verifies == 1 && !removed && invalidate == 1);
        for (int fail = 0; fail < 4; fail++) {
            reset();
            short_write = fail == 0; read_error = fail == 1;
            close_error = fail == 2; bad_readback = fail == 3;
            assert(!copyElf(donor, logical) && !opened && !exists && removed == 1);
            assert(verifies == bad_readback && invalidate == 1);
        }
        for (int fail = 0; fail < 5; fail++) {
            reset();
            preflight_error = fail == 0; fix_error = fail == 1;
            reset_on_fix = fail == 2; stat_error = fail == 3; exists = fail == 4;
            assert(!copyElf(donor, logical) && !opened && !copies && !removed);
            assert(exists == (fail == 4));
        }
        reset(); race = 1;
        assert(!copyElf(donor, logical) && !opened && copies == 1 && exists && !removed);
    }
    reset();
    memset(oversized, 'x', sizeof oversized - 1);
    oversized[sizeof oversized - 1] = '\0';
    resolved = oversized;
    assert(!copyElf(donor, logical) && !opened && !copies && !removed);
}
'''

fat_open = r'''
#include <assert.h>
#include <errno.h>
#include <stddef.h>

#define O_RDONLY 1
#define O_WRONLY 2
#define O_CREAT 0x200
#define O_TRUNC 0x400
#define O_EXCL 0x800
#define O_APPEND 0x100
#define M_DEBUG(...) ((void)0)
#define FATFS_FS_DRIVER_NAME_ALLOC_ON_STACK_DEFINITIONS(name) const char *modified_name;
#define FATFS_FS_DRIVER_NAME_ALLOC_ON_STACK_IMPLEMENTATION(name, vol) modified_name = name;
#define FA_OPEN_EXISTING 0
#define FA_READ 1
#define FA_WRITE 2
#define FA_CREATE_NEW 4
#define FA_CREATE_ALWAYS 8
#define FA_OPEN_ALWAYS 16
#define FA_OPEN_APPEND 48
#define FR_OK 0
#define FR_EXIST 8

typedef unsigned char BYTE;
typedef struct { const char *name; } iop_device_t;
typedef struct { iop_device_t *device; int unit; void *privdata; } iop_file_t;
static int locked, exists, fat_mode;
static void _fs_lock(void) { assert(!locked); locked = 1; }
static void _fs_unlock(void) { assert(locked); locked = 0; }
static void *fs_find_free_fil_structure(void) { return &fat_mode; }
static int fs_driver_resolve_volume(const char *name, int unit) { (void)name; return unit; }
static int f_open(void *slot, const char *path, int mode)
{
    (void)slot;
    (void)path;
    assert(locked);
    fat_mode = mode;
    if (exists && (mode & FA_CREATE_NEW)) return FR_EXIST;
    exists = 1;
    return FR_OK;
}
''' + function('iop/bdmfs_fatfs/src/fs_driver.c', 'static int fs_open(') + r'''
int main(void)
{
    iop_device_t dev = {"usb"};
    iop_file_t file = {&dev, 0, NULL};
    int exclusive = O_CREAT | O_EXCL | O_WRONLY;
    assert(fs_open(&file, "ember.elf", exclusive, 0) == 1);
    assert(fat_mode == (FA_CREATE_NEW | FA_WRITE) && !locked);
    assert(fs_open(&file, "ember.elf", exclusive | O_TRUNC, 0) == -FR_EXIST);
    assert(fat_mode == (FA_CREATE_NEW | FA_WRITE) && !file.privdata && !locked);
    assert(fs_open(&file, "ember.elf", O_CREAT | O_WRONLY, 0) == 1);
    assert(fat_mode == (FA_OPEN_ALWAYS | FA_WRITE) && !locked);
}
'''

smb1_create = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
#include "smb.h"

#define ZERO_PKT_ALIGNED(packet, size) memset(packet, 0, ((size) + 3) & ~3)

static server_specs_t server_specs;
static struct {
    union {
        u8 u8buff[MAX_SMB_BUF + MAX_SMB_BUF_HDR];
        NTCreateAndXRequest_t ntCreateAndXRequest;
        NTCreateAndXResponse_t ntCreateAndXResponse;
        OpenAndXRequest_t openAndXRequest;
        OpenAndXResponse_t openAndXResponse;
        QueryPathInformationRequest_t queryPathInformationRequest;
        QueryPathInformationResponse_t queryPathInformationResponse;
    } smb;
} SMB_buf;
static unsigned int request_disposition, reply_status;

static int setStringField(char *out, const char *name)
{
    strcpy(out, name);
    return strlen(name) + 1;
}
static void nb_SetSessionMessage(u32 size)
{
    assert(size > sizeof(SMBHeader_t));
}
static int GetSMBServerReply(int mode, void *data, int size)
{
    SMBHeader_t *reply = &SMB_buf.smb.queryPathInformationResponse.smbH;

    (void)mode;
    (void)data;
    (void)size;
    if (reply->Cmd == SMB_COM_NT_CREATE_ANDX) {
        request_disposition = SMB_buf.smb.ntCreateAndXRequest.CreateDisposition;
        reply = &SMB_buf.smb.ntCreateAndXResponse.smbH;
        SMB_buf.smb.ntCreateAndXResponse.FID = 7;
        SMB_buf.smb.ntCreateAndXResponse.FileSize = 25;
    } else if (reply->Cmd == SMB_COM_OPEN_ANDX) {
        request_disposition = SMB_buf.smb.openAndXRequest.CreateOptions;
        reply = &SMB_buf.smb.openAndXResponse.smbH;
    } else {
        assert(reply->Cmd == SMB_COM_TRANSACTION2);
    }
    reply->Magic = SMB_MAGIC;
    reply->Eclass = (u16)reply_status;
    reply->Ecode = (u16)(reply_status >> 16);
    return 1;
}
''' + function('iop/smbman/smb.c', 'int smb_NTCreateAndX(') + function('iop/smbman/smb.c', 'int smb_QueryPathInformation(') + \
    function('iop/smbman/smb.c', 'static int smb_LegacyOpenAndX(') + function('iop/smbman/smb.c', 'int smb_OpenAndX(') + r'''
int main(void)
{
    char name[] = "ember.elf";
    s64 size = -1;
    PathInformation_t info;

    assert(smb_NTCreateAndX(1, 2, name, &size, O_WRONLY | O_CREAT | O_EXCL) == 7);
    assert(size == 25 && request_disposition == 0x02);
    reply_status = STATUS_OBJECT_NAME_COLLISION;
    assert(smb_NTCreateAndX(1, 2, name, &size, O_WRONLY | O_CREAT | O_EXCL) == -EEXIST);
    assert(request_disposition == 0x02);
    reply_status = STATUS_SUCCESS;
    assert(smb_NTCreateAndX(1, 2, name, &size, O_WRONLY | O_CREAT) == 7);
    assert(request_disposition == 0x03);
    assert(smb_NTCreateAndX(1, 2, name, &size, O_WRONLY | O_CREAT | O_TRUNC) == 7);
    assert(request_disposition == 0x05);

    reply_status = STATUS_OBJECT_NAME_COLLISION;
    assert(smb_OpenAndX(1, 2, name, &size, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC) == -EEXIST);
    assert(request_disposition == 0x10);
    assert(smb_OpenAndX(1, 2, name, &size, O_WRONLY | O_CREAT) == -EEXIST);
    assert(request_disposition == 0x11);

    reply_status = STATUS_OBJECT_NAME_NOT_FOUND;
    assert(smb_QueryPathInformation(1, 2, &info, name) == -ENOENT);
    reply_status = STATUS_OBJECT_PATH_NOT_FOUND;
    assert(smb_QueryPathInformation(1, 2, &info, name) == -ENOENT);
    reply_status = STATUS_ACCESS_DENIED;
    assert(smb_QueryPathInformation(1, 2, &info, name) == -EACCES);
}
'''

with tempfile.TemporaryDirectory(prefix='ember-staging-') as scratch:
    (Path(scratch) / 'ps2smb.h').write_text(
        'typedef struct ShareEntry ShareEntry_t;\n'
        'typedef struct smbQueryDiskInfo_out smbQueryDiskInfo_out_t;\n'
    )
    for name, program in [('staging', staging), ('fat_open', fat_open), ('smb1_create', smb1_create)]:
        c_file = Path(scratch) / f'{name}.c'
        exe = Path(scratch) / name
        c_file.write_text(program)
        subprocess.run([shutil.which('cc') or shutil.which('gcc'), '-std=c11', '-Wall', '-Wextra',
                        '-Werror', '-I', scratch, '-I', str(ROOT / 'iop/smbman'),
                        str(c_file), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=5)

print('PASS: Ember stages on the resolved device; FAT and SMB1 honor exclusive creation')
