"""Fault-inject the production fragment walker of Launchstation's FAT/exFAT driver without a block device.

Ported from RiptOPL .github/scripts/test_bdmfs_frag_walk.py with the walker itself (iop/bdmfs_fatfs/ORIGIN.md).
Also runs the layout request (BDMFS_IOCTL2_LAYOUT), which reports a walker error as an error, never as a
fragment count. Host only: not the PS2 module, a drive, i.LINK or a console.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
driver = (root / 'iop/bdmfs_fatfs/src/fs_driver.c').read_text()


def driver_function(signature):
    start = driver.index(signature)
    return driver[start:driver.index('\n}\n', start) + 3]


function = driver_function('static int get_frag_list(') + driver_function('static int get_layout(')
# Walker errors reach CHECK_CHAIN callers instead of reading as 'fragmented', and the layout request is served.
assert 'ret = get_frag_list(file, NULL, 0);\n            if (ret >= 0)' in driver, 'CHECK_CHAIN must propagate walker errors'
assert 'case BDMFS_IOCTL2_LAYOUT:\n            ret = get_layout(file, rdata, rdatalen);' in driver
assert 'bdmfs_fatfs_fork:bdmfs_fatfs' in (root / 'ps2.yaml').read_text(), 'the fork must be the embedded bdmfs_fatfs'
assert 'if (rdata != NULL && mounted_bd != NULL)' in driver, 'GETDRIVERNAME must not copy from a missing device'
header = (root / 'include/bdmfs_reserve.h').read_text()
layout_type = header[header.index('typedef struct'):header.index('} BdmfsLayout;') + len('} BdmfsLayout;')]
program = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
typedef uint64_t u64;
typedef uint32_t DWORD;
typedef struct { u64 sector; unsigned int count; } bd_fragment_t;
typedef struct { unsigned int csize, n_fatent, pdrv, fs_type; } FATFS;
typedef struct { FATFS *fs; DWORD sclust; u64 objsize; unsigned char stat; } FFOBJID;
typedef struct { FFOBJID obj; } FIL;
struct block_device { u64 sectorOffset; };
#define BDMFS_LAYOUT_OK 0x4C535202
@LAYOUT_TYPE@
#define FF_MAX_SS 512
#define FF_MIN_SS 512
#define FF_FS_EXFAT 1
#define FS_FAT12 1
#define FS_FAT16 2
#define FS_FAT32 3
#define FS_EXFAT 4
#define M_DEBUG(...) ((void)0)
#define DEBUG_U64_2XU32(x) ((void)0)
static FATFS fs;
static FIL file;
static struct block_device bd;
static DWORD fat[64];
static int calls, device_missing, no_fat_chain;
static struct block_device *fatfs_fs_driver_get_mounted_bd_from_index(unsigned int index) {
    (void)index; return device_missing ? NULL : &bd;
}
static u64 clst2sect(FATFS *f, DWORD cluster) { return 100+(u64)(cluster-2)*f->csize; }
static DWORD get_fat(FFOBJID *obj, DWORD cluster) {
    if (++calls > 128) { fputs("unbounded FAT traversal\n", stderr); exit(77); }
    if (cluster<2 || cluster>=fs.n_fatent) return 1;
    if (no_fat_chain) {
        DWORD last=obj->sclust+(obj->objsize-1)/(512*fs.csize);
        return cluster==last ? 0x7FFFFFFF : cluster+1;
    }
    return fat[cluster];
}
@FUNCTION@
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); return 1; } } while(0)
static void reset(void) {
    memset(fat,0,sizeof(fat)); calls=device_missing=no_fat_chain=0;
    fs=(FATFS){.csize=8,.n_fatent=64,.pdrv=0,.fs_type=FS_FAT32};
    file=(FIL){.obj={.fs=&fs,.sclust=2,.objsize=3*8*512}};
    bd.sectorOffset=1000; fat[2]=3; fat[3]=4; fat[4]=0x0FFFFFFF;
}
int main(void) {
    bd_fragment_t out[2];
    reset(); CHECK(get_frag_list(&file,NULL,0)==1 && calls==2); /* the last cluster's entry is not read */
    CHECK(get_frag_list(&file,out,sizeof(out))==1 && out[0].sector==1100 && out[0].count==24);
    reset(); fat[3]=8; fat[8]=0x0FFFFFFF;
    CHECK(get_frag_list(&file,NULL,0)==2);
    CHECK(get_frag_list(&file,out,sizeof(out[0]))==2 && out[0].count==16);
    /* Disk failure must not be accepted as EOC or a single contiguous extent. */
    reset(); fat[2]=0xFFFFFFFF; CHECK(get_frag_list(&file,NULL,0)==-EIO);
    reset(); fat[3]=0xFFFFFFFF; CHECK(get_frag_list(&file,out,sizeof(out))==-EIO);
    /* Only a failed read is -EIO; a table that does not describe the file has its own answers. */
    reset(); fat[2]=1; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG && calls<=3);
    reset(); fat[2]=0; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG);
    reset(); fat[2]=0x0FFFFFFF; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG);
    /* The map ends with the file's last cluster, as FatFs reads it: whatever that cluster's entry says
     * (more clusters a PC tool left allocated, a loop back, a bad mark) holds none of the file's data. */
    reset(); fat[4]=3; CHECK(get_frag_list(&file,out,sizeof(out))==1 && calls==2 && out[0].count==24);
    /* Reject repeated clusters inside the file, even when only the last cluster is a repeat. */
    reset(); fat[3]=2; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG && calls==2);
    reset(); fat[3]=3; CHECK(get_frag_list(&file,out,sizeof(out[0]))==-EBADMSG && calls==3);
    reset(); fat[2]=8; fat[8]=9; fat[9]=8; file.obj.objsize=4*8*512;
    CHECK(get_frag_list(&file,NULL,0)==-EBADMSG && calls==4);
    /* A backward jump to a new extent is ordinary fragmentation. */
    reset(); file.obj.sclust=8; fat[8]=2;
    CHECK(get_frag_list(&file,out,sizeof(out))==2 && calls==3 && out[0].count==8 && out[1].count==16);
    reset(); fat[4]=0x0FFFFFF7; CHECK(get_frag_list(&file,NULL,0)==1);
    reset(); fat[3]=0x0FFFFFF7; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG); /* a bad mark inside the file */
    reset(); fat[4]=100; CHECK(get_frag_list(&file,NULL,0)==1);
    reset(); fat[3]=100; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG);
    reset(); file.obj.sclust=1; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG && calls==0);
    reset(); device_missing=1; CHECK(get_frag_list(&file,NULL,0)<0);
    reset(); file.obj.fs=NULL; CHECK(get_frag_list(&file,NULL,0)<0);
    reset(); CHECK(get_frag_list(NULL,NULL,0)<0);
    reset(); CHECK(get_frag_list(&file,NULL,sizeof(out))<0);
    reset(); fs.csize=0; CHECK(get_frag_list(&file,NULL,0)<0);
    reset(); file.obj.objsize=0; CHECK(get_frag_list(&file,NULL,0)==0 && calls==0);
    reset(); file.obj.objsize=UINT64_MAX; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG && calls==0);
    reset(); file.obj.objsize=3*8*512-1; CHECK(get_frag_list(&file,NULL,0)==1);
    reset(); file.obj.objsize=8*512; CHECK(get_frag_list(&file,out,sizeof(out))==1 && out[0].count==8 && calls==0); /* chain longer than the file */
    reset(); fs.fs_type=FS_EXFAT; no_fat_chain=1;
    CHECK(get_frag_list(&file,out,sizeof(out))==1 && out[0].count==24);
    /* exFAT contiguous file (stat 2, no FAT chain): one fragment straight from the start cluster, no walk. */
    reset(); fs.fs_type=FS_EXFAT; file.obj.stat=2;
    CHECK(get_frag_list(&file,out,sizeof(out))==1 && calls==0 && out[0].sector==1100 && out[0].count==24);
    CHECK(get_frag_list(&file,NULL,0)==1 && calls==0);
    reset(); fs.fs_type=FS_EXFAT; file.obj.stat=2; file.obj.sclust=62; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG);
    reset(); fs.fs_type=FS_EXFAT; file.obj.stat=2; file.obj.sclust=61; CHECK(get_frag_list(&file,NULL,0)==1);
    reset(); fs.fs_type=FS_EXFAT; file.obj.stat=2; file.obj.sclust=65; CHECK(get_frag_list(&file,NULL,0)<0); /* past the volume: no wrap */
    reset(); fs.fs_type=FS_EXFAT; file.obj.stat=2; file.obj.sclust=1; CHECK(get_frag_list(&file,NULL,0)<0);
    /* A 2 TiB contiguous exFAT file: count-only queries return 1; filling a 32-bit bd_fragment_t returns -EOVERFLOW. */
    reset(); fs.fs_type=FS_EXFAT; file.obj.stat=2; fs.csize=65536; fs.n_fatent=70000;
    file.obj.objsize=((uint64_t)0x100000000ULL)*512ULL; file.obj.sclust=2;
    CHECK(get_frag_list(&file,NULL,0)==1 && get_frag_list(&file,out,sizeof(out))==-EOVERFLOW);
    /* stat 3 (fragmented in the FAT) still walks the chain. */
    reset(); fs.fs_type=FS_EXFAT; file.obj.stat=3; fat[4]=0x7FFFFFFF; CHECK(get_frag_list(&file,NULL,0)==1 && calls==2);
    /* exFAT has one EOC marker; get_fat masks its high bit. */
    reset(); fs.fs_type=FS_EXFAT; fat[4]=0x7FFFFFFF; CHECK(get_frag_list(&file,NULL,0)==1);
    reset(); fs.fs_type=FS_EXFAT; fat[3]=0x7FFFFFF8; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG);
    reset(); fs.fs_type=FS_EXFAT; fat[3]=0x7FFFFFFE; CHECK(get_frag_list(&file,NULL,0)==-EBADMSG);
    reset(); fs.fs_type=FS_FAT12; fat[4]=0xFF8; CHECK(get_frag_list(&file,NULL,0)==1);
    reset(); fs.fs_type=FS_FAT16; fat[4]=0xFFF8; CHECK(get_frag_list(&file,NULL,0)==1);
    reset(); fs.fs_type=FS_FAT32; fat[4]=0x0FFFFFF8; CHECK(get_frag_list(&file,NULL,0)==1);
    /* The layout request: a chain error is an error in 'fragments', with the volume's type and cluster size. */
    BdmfsLayout layout;
    reset(); CHECK(get_layout(&file,&layout,sizeof(layout))==BDMFS_LAYOUT_OK && layout.fragments==1 && layout.fs_type==FS_FAT32
                   && layout.cluster_bytes==4096 && layout.size==3*8*512);
    reset(); fat[3]=8; fat[8]=0x0FFFFFFF; CHECK(get_layout(&file,&layout,sizeof(layout))==BDMFS_LAYOUT_OK && layout.fragments==2);
    reset(); fat[3]=0xFFFFFFFF; CHECK(get_layout(&file,&layout,sizeof(layout))==BDMFS_LAYOUT_OK && layout.fragments==-EIO);
    reset(); file.obj.objsize=0; CHECK(get_layout(&file,&layout,sizeof(layout))==BDMFS_LAYOUT_OK && layout.fragments==0);
    reset(); CHECK(get_layout(&file,NULL,sizeof(layout))==-EINVAL && get_layout(&file,&layout,sizeof(layout)-1)==-EINVAL);
    puts("FAT fragment walker: error/early-EOC/cycle refusals and FAT/exFAT mappings pass");
    return 0;
}
'''.replace('@FUNCTION@', function).replace('@LAYOUT_TYPE@', layout_type)
with tempfile.TemporaryDirectory() as temp:
    path = Path(temp)
    c = path / 'frag.c'
    exe = path / 'frag.exe'
    c.write_text(program)
    subprocess.run(['gcc', '-std=gnu99', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=5)
