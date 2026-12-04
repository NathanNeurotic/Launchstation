"""Run the real Update PSBBN DP flow end to end on host images.

hddInstallPsbbnUpdate, its archive extraction and the real ext2 writer update
volumes made by Linux mke2fs, through a disk facade that refuses any write
outside the volumes DP's own -update touches. Afterwards e2fsck must find
nothing to fix and debugfs must read back what DP's installer would leave:
newer files, the user's own files, the Enter button and the screen size.
"""
from pathlib import Path
import gzip
import io
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'src/hdd_install_psbbn.c').read_text()
MKE2FS = ["mke2fs", "-q", "-F", '-t', 'ext2', '-b', '4096', '-I', '128', '-O',
          '^large_file,^dir_index,^extent,^huge_file,^flex_bg,^has_journal,^ext_attr,^resize_inode']

if not all(shutil.which(t) for t in ('mke2fs', 'e2fsck', 'debugfs')):
    print('SKIP: needs mke2fs, e2fsck and debugfs (e2fsprogs)')
    sys.exit(0)


def function(signature):
    a = source.index(signature)
    depth = 0
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|[{}]', source[a:], re.S):
        depth += (token.group() == '{') - (token.group() == '}')
        if not depth and token.group() == '}':
            return source[a:a + token.end()] + '\n'
    raise AssertionError(signature)


code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "hdd_install.h"
#include "hdd_install_recovery.h"
#include "install_ext2.h"
#define MAX_PATH 1025
#define FIO_O_RDONLY O_RDONLY
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_TRUNC O_TRUNC
#define FIO_MT_RDWR 1
#define FIO_S_ISDIR S_ISDIR
typedef struct {unsigned mode,attr,size,private_0,private_5;} iox_stat_t;
typedef int64_t s64;
static const char *work;
static unsigned mounted,unmounted;
static HddInstall settings;
void hddInstallLog(const char *s,...){assert(s);}
void hddInstallLogFlush(HddInstall *in){assert(in);}
void hddInstallStatus(const char *s,int a,int b){assert(s&&a>=0&&b>=a);}
void hddInstallProgress(const char *s,int a,int b){assert(s&&a>=0&&b>=a);}
void hddInstallOverall(uint64_t a,uint64_t b){assert(b&&a<=b);}
static const char *translate(const char *p){
 static char path[2048];
 if(!strncmp(p,"pfs",3)){assert(p[3]>='0'&&p[3]<='1'&&p[4]==':');snprintf(path,sizeof(path),"%s/pfs%c%s",work,p[3],p+5);return path;}
 return p;
}
static int genOpen(const char *p,int flags){int fd=open(translate(p),flags,0600);return fd<0?-errno:fd;}
static int genRead(int fd,void *p,unsigned n){int r=read(fd,p,n);return r<0?-errno:r;}
static int genWrite(int fd,void *p,unsigned n){int r=write(fd,p,n);return r<0?-errno:r;}
static int64_t genLseek(int fd,int offset,int whence){return lseek(fd,offset,whence);}
static int genClose(int fd){return close(fd);}
static int genMkdir(const char *p,int mode){return mkdir(translate(p),mode)<0?-errno:0;}
static int fileXioGetStat(const char *p,iox_stat_t *out);
static int fileXioMount(const char *p,const char *partition,int mode){
 assert(mode==1&&(!strcmp(p,"pfs0:")||!strcmp(p,"pfs1:")));
 assert(!strcmp(partition,p[3]=='0'?"hdd0:__system":"hdd0:__sysconf"));mounted++;return 0;}
static int fileXioUmount(const char *p){assert(p);unmounted++;return 0;}
int hddInstallKernelAsset(const HddInstall *in,const char *name,char path[],size_t capacity,uint32_t *size){
 struct stat st;assert(in);snprintf(path,capacity,"%s/kernel/%s",work,name);if(stat(path,&st)<0)return -ENOENT;*size=st.st_size;return 0;}
'''
a = source.index('static const char *const linux_names')
code += source[a:source.index('static uint32_t le32(', a)] + function('static uint32_t le32(')
a = source.index('typedef struct {\n    HddInstall *in;')
code += source[a:source.index('\n', source.index('enum { ROUTE_SKIP', a)) + 1]
for sig in ('static int routePath(', 'static int ensureDirectory(', 'static int mkdirParents(', 'static int begin(',
            'static int data(', 'static int end(', 'static int readArchive(', 'static int archives(', 'static int verifyRequired(',
            'static int checkHeader(', 'static int stagedFile(', 'static int updateSettings(', 'int hddInstallPsbbnUpdate('):
    code += function(sig)
code += r'''
static int fileXioGetStat(const char *p,iox_stat_t *out){
 memset(out,0,sizeof(*out));
 for(unsigned i=0;i<HDD_INSTALL_LINUX_PARTITIONS;i++){char name[32];snprintf(name,sizeof(name),"hdd0:%s",linux_names[i]);
  if(!strcmp(p,name)){out->mode=0x83;out->size=hddInstallPartitionMb(&settings,i)*2048;out->private_5=2048+i*5000000u;return 0;}}
 struct stat st;if(stat(translate(p),&st)<0)return -errno;out->mode=st.st_mode;return 0;
}
/* The disk: APA headers in memory, each volume's ext2 in its own image file. */
static int images[HDD_INSTALL_LINUX_PARTITIONS],writes_left=-1;
static unsigned allowed;
static void put32(unsigned char *p,uint32_t n){for(unsigned i=0;i<4;i++)p[i]=n>>(8*i);}
static int locate(uint32_t lba,unsigned *i,uint32_t *offset){
 for(*i=0;*i<HDD_INSTALL_LINUX_PARTITIONS;(*i)++){uint32_t start=2048+*i*5000000u,n=hddInstallPartitionMb(&settings,*i)*2048;
  if(lba>=start&&lba<start+n){*offset=lba-start;return 0;}}
 return -1;
}
static int diskRead(void *ctx,uint32_t lba,unsigned n,void *p){
 unsigned i;uint32_t offset;unsigned char *bytes=p;assert(ctx==&settings&&!locate(lba,&i,&offset));
 if(offset<8192){
  assert(offset==0&&n==2);memset(p,0,1024);put32(bytes+4,0x00415041);strcpy((char*)bytes+16,linux_names[i]);
  put32(bytes+64,lba);put32(bytes+68,hddInstallPartitionMb(&settings,i)*2048);put32(bytes+72,i==1?0x82:0x83);
  uint32_t sum=0;for(unsigned w=1;w<256;w++)sum+=le32(bytes+w*4);put32(bytes,sum);return 0;
 }
 assert(images[i]>=0);
 return pread(images[i],p,n*512,(off_t)(offset-8192)*512)==(ssize_t)(n*512)?0:-EIO;
}
static int diskWrite(void *ctx,uint32_t lba,unsigned n,const void *p){
 unsigned i;uint32_t offset;assert(ctx==&settings&&!locate(lba,&i,&offset));
 /* Only DP's update volumes, never their APA headers or the 4 MiB before ext2. */
 assert(offset>=8192&&(allowed>>i&1)&&images[i]>=0&&offset+n<=hddInstallPartitionMb(&settings,i)*2048);
 if(!writes_left)return -EIO;
 if(writes_left>0)writes_left--;
 return pwrite(images[i],p,n*512,(off_t)(offset-8192)*512)==(ssize_t)(n*512)?0:-EIO;
}
static int diskZero(void *ctx,uint32_t lba,uint32_t n){
 static unsigned char zero[64*512];
 while(n){unsigned k=n>64?64:n;int r=diskWrite(ctx,lba,k,zero);if(r<0)return r;lba+=k;n-=k;}
 return 0;
}
static int diskFlush(void *ctx){assert(ctx==&settings);return 0;}
int main(int argc,char **argv){
 /* work language enter screen recreate assets writes */
 assert(argc==8);work=argv[1];
 settings.flags=HDD_INSTALL_PSBBN|HDD_INSTALL_UPDATE|HDD_INSTALL_HOSD|HDD_INSTALL_APPS;settings.jail=1;strcpy(settings.stage,work);
 strcpy(settings.language.code,argv[2]);settings.enter=*argv[3]=='-'?0:*argv[3];strcpy(settings.screen,*argv[4]=='-'?"":argv[4]);
 settings.recreate=strtoul(argv[5],NULL,0);settings.update_assets=strtoul(argv[6],NULL,0);writes_left=atoi(argv[7]);
 allowed=(1u<<0)|(1u<<2)|(1u<<3)|(1u<<4)|(!strcmp(argv[2],"jpn")||(settings.recreate>>6&1)?1u<<6:0);
 for(unsigned i=0;i<HDD_INSTALL_LINUX_PARTITIONS;i++){char path[2048];snprintf(path,sizeof(path),"%s/linux%u.img",work,i);images[i]=open(path,O_RDWR);}
 for(unsigned a=HI_SYSTEM;a<=HI_CHANNELS;a++){
  char path[2048];struct stat st;snprintf(path,sizeof(path),"%s/%s",work,hddInstallAssetName(a));
  if(!stat(path,&st))settings.sizes[a]=st.st_size;
 }
 HddFormatIo io={.context=&settings,.read=diskRead,.write=diskWrite,.zero=diskZero,.flush=diskFlush};
 int ret=hddInstallPsbbnUpdate(&settings,&io);
 assert(unmounted==mounted);
 printf("%d\n%s\n",ret,settings.error);
 return 0;
}
'''


def archive(path, entries):
    payload = io.BytesIO()
    with tarfile.open(fileobj=payload, mode='w', format=tarfile.USTAR_FORMAT) as t:
        for name, content in entries:
            e = tarfile.TarInfo(name)
            if content is None:
                e.type = tarfile.DIRTYPE
                e.mode = 0o755
            else:
                e.mode = 0o644
                e.size = len(content)
            t.addfile(e, None if content is None else io.BytesIO(content))
    path.write_bytes(gzip.compress(payload.getvalue(), mtime=0))


def debugfs(image, command):
    return subprocess.run(['debugfs', '-R', command, str(image)], check=True, capture_output=True).stdout


SIZES = {0: 512, 2: 512, 3: 512, 4: 128, 6: 2048}
XML_OLD = b'\t<menu id="sysconf_value_2_0">\n\t\t<item value="16:9"/>\n\t\t<item value="4:3"/>\n\t</menu>\n'
XML_NEW = b'<x>\n\t<menu id="sysconf_value_2_0">\n\t\t<item value="4:3"/>\n\t\t<item value="Full"/>\n\t\t<item value="16:9"/>\n\t</menu>\n</x>\n'
OSD = ('OSDSYS_A.XLF', 'FNTOSD', 'ICOIMAGE', 'JISUCS', 'SKBIMAGE', 'SNDIMAGE', 'TEXIMAGE')
KERNEL = {'vmlinux': b'kernel for X' * 900, 'vmlinux_jpn': b'kernel for O' * 950, 'o.tm2': b'O texture' * 30, 'x.tm2': b'X texture' * 31}


def prepare(d, binary, name, language, unclean=None):
    work = d / name
    work.mkdir()
    for i in range(2):
        (work / f'pfs{i}').mkdir()
    (work / 'pfs0/p2lboot').mkdir()
    (work / 'pfs0/p2lboot/vmlinux').write_bytes(b'old kernel' * 100)
    (work / 'kernel').mkdir()
    for k, v in KERNEL.items():
        (work / 'kernel' / k).write_bytes(v)
    old = {0: {'sbin/init': b'old init', 'bin/sh': b'old sh', 'etc/fstab': b'old fstab', 'home/keep.txt': b'user file'},
           2: {'bn/script/utility/sysconf.xml': XML_OLD, 'bn/data/tex/btn_r.tm2': b'old r', 'bn/data/tex/btn_d.tm2': b'old d',
               'bn/keep': b'user data'},
           3: {'old5': b'five'}, 4: {'old6': b'six'}, 6: {'old9': b'nine'}}
    for i, mb in SIZES.items():
        tree = work / f'tree{i}'
        for path, data in old[i].items():
            (tree / path).parent.mkdir(parents=True, exist_ok=True)
            (tree / path).write_bytes(data)
        image = work / f'linux{i}.img'
        with open(image, 'wb') as f:
            f.truncate((mb * 2048 - 8192) * 512)
        subprocess.run(MKE2FS + ['-d', str(tree), str(image)], check=True)
        if unclean == i:
            subprocess.run(['debugfs', '-w', '-R', 'ssv state 0', str(image)], check=True, capture_output=True)
    system = [('./', None), ('./__linux.1/', None), ('./__linux.1/sbin/init', b'new init ' * 3000), ('./__linux.1/bin/sh', b'new sh'),
              ('./__linux.1/etc/fstab', b'new fstab'), ('./__linux.1/usr/new/file.txt', b'brand new'),
              ('./__linux.4/bn/data/tex/btn_r1.tm2', b'r1'), ('./__linux.5/new5', b'new five'),
              ('./__linux.7/', None), ('./__linux.7/bn/sysconf/shortcut_0', b'never written'),
              ('./__linux.9/', None), ('./__linux.9/channel.dat', b'channels'),
              ('./__contents/', None), ('./__contents/never', b'never written'),
              ('./__system/', None), ('./__system/p2lboot/osdboot.elf', b'osdboot'), ('./__system/p2lboot/vmlinux', b'archive kernel'),
              ('./__system/osdmenu/', None), ('./__sysconf/osdmenu/', None), ('./__sysconf/x/conf', b'conf')]
    system += [(f'./__system/osd100/{n}', b'osd ' + n.encode()) for n in OSD]
    archive(work / 'system.tar.gz', system)
    archive(work / 'language.tar.gz', [('./__linux.4/bn/script/utility/sysconf.xml', XML_NEW),
                                       ('./__linux.4/bn/data/tex/btn_r.tm2', b'lang r'), ('./__linux.4/bn/data/tex/btn_d.tm2', b'lang d'),
                                       ('./__linux.5/lang5', b'lang five')])
    return work


def run(binary, work, language, enter, screen, recreate, assets, writes=-1):
    out = subprocess.run([str(binary), str(work), language, enter, screen, str(recreate), str(assets), str(writes)],
                         check=True, capture_output=True, text=True, timeout=120).stdout.split('\n', 1)
    return int(out[0]), out[1].strip()


def check_clean(work, leaks=False):
    for i in SIZES:
        image = work / f'linux{i}.img'
        fsck = subprocess.run(['e2fsck', '-fn', str(image)], capture_output=True, text=True)
        if leaks and fsck.returncode:
            # After a power cut the only damage allowed: blocks and inodes the
            # stopped run marked in use but never linked ("-" differences).
            problems = [l for l in fsck.stdout.splitlines() if 'differences' in l or 'wrong' in l or 'Fix?' in l]
            assert problems and all(l == 'Fix? no' or re.fullmatch(r'(Block|Inode) bitmap differences: ( +-\d+(--\d+)?)+', l)
                                    for l in problems), f'{image.name}: {fsck.stdout}'
        else:
            assert fsck.returncode == 0, f'{image.name}: {fsck.stdout}{fsck.stderr}'
        stats = debugfs(image, 'stats').decode()
        assert 'Filesystem state:         clean' in stats and 'Last mounted on:          <not available>' in stats, stats


with tempfile.TemporaryDirectory(prefix='hdd-psbbn-update-') as directory:
    d = Path(directory)
    (d / 'test.c').write_text(code)
    binary = d / 'test'
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                    '-I', str(root / 'include'), str(d / 'test.c'), str(root / 'src/hdd_install_plan.c'), str(root / 'src/hdd_install_recovery.c'),
                    str(root / 'src/install_tar.c'), str(root / 'src/install_ext2.c'), '-lz', '-o', str(binary)], check=True)
    both = (1 << 6) | (1 << 7)

    # English, Enter X, 16:9; power is cut mid-update, then the update runs again.
    work = prepare(d, binary, 'eng', 'eng')
    for writes in (2, 10, 25, 40, 60):
        ret, error = run(binary, work, 'eng', 'X', '16:9', 0, both, writes=writes)
        assert ret < 0, (writes, ret, error)
    ret, error = run(binary, work, 'eng', 'X', '16:9', 0, both)
    assert ret == 0, error
    check_clean(work, leaks=True)
    one, four, five, nine = (work / f'linux{i}.img' for i in (0, 2, 3, 6))
    assert debugfs(one, 'cat /sbin/init') == b'new init ' * 3000 and debugfs(one, 'cat /home/keep.txt') == b'user file'
    assert debugfs(one, 'cat /usr/new/file.txt') == b'brand new'
    assert debugfs(four, 'cat /bn/data/tex/btn_r.tm2') == KERNEL['x.tm2'] and debugfs(four, 'cat /bn/data/tex/btn_d.tm2') == KERNEL['o.tm2']
    got = debugfs(four, 'cat /bn/script/utility/sysconf.xml')
    assert got == XML_NEW.replace(b'<item value="4:3"/>', b'<item value="16:9"/>', 1), got
    assert debugfs(four, 'cat /bn/keep') == b'user data' and debugfs(four, 'cat /bn/data/tex/btn_r1.tm2') == b'r1'
    assert debugfs(five, 'cat /old5') == b'five' and debugfs(five, 'cat /lang5') == b'lang five'
    assert debugfs(nine, 'cat /old9') == b'nine' and b'channel.dat' not in debugfs(nine, 'ls')
    assert (work / 'pfs0/p2lboot/vmlinux').read_bytes() == KERNEL['vmlinux']
    assert (work / 'pfs0/osd100/TEXIMAGE').read_bytes() == b'osd TEXIMAGE' and (work / 'pfs1/x/conf').read_bytes() == b'conf'
    print('PASS: English update over mke2fs volumes, run again after five power cuts: newer files, user files kept, Enter X, 16:9, no writes outside DP\'s volumes, at most unlinked blocks/inodes left marked')

    work = prepare(d, binary, 'eng-plain', 'eng')
    ret, error = run(binary, work, 'eng', 'X', '16:9', 0, both)
    assert ret == 0, error
    check_clean(work)
    print('PASS: an uninterrupted update leaves every volume exactly consistent (e2fsck -fn finds nothing)')

    # Japanese from 4.0.0: __linux.6 and .9 recreated, Enter O, full screen.
    work = prepare(d, binary, 'jpn', 'jpn')
    ret, error = run(binary, work, 'jpn', 'O', 'full', (1 << 4) | (1 << 6), both)
    assert ret == 0, error
    check_clean(work)
    four, six, nine = (work / f'linux{i}.img' for i in (2, 4, 6))
    assert b'old6' not in debugfs(six, 'ls') and b'old9' not in debugfs(nine, 'ls') and debugfs(nine, 'cat /channel.dat') == b'channels'
    assert debugfs(four, 'cat /bn/data/tex/btn_r.tm2') == KERNEL['o.tm2'] and debugfs(four, 'cat /bn/data/tex/btn_d.tm2') == KERNEL['x.tm2']
    assert debugfs(four, 'cat /bn/script/utility/sysconf.xml') == XML_NEW.replace(b'<item value="4:3"/>', '<item value="フル"/>'.encode(), 1)
    assert (work / 'pfs0/p2lboot/vmlinux').read_bytes() == KERNEL['vmlinux_jpn']
    print('PASS: Japanese update from 4.0.0 recreates __linux.6 and __linux.9, Enter O and full screen in Japanese')

    # Only the system archive is newer: the language pack is neither needed nor opened.
    work = prepare(d, binary, 'system', 'eng')
    (work / 'language.tar.gz').unlink()
    ret, error = run(binary, work, 'eng', 'X', '4:3', 0, 1 << 6)
    assert ret == 0, error
    check_clean(work)
    four = work / 'linux2.img'
    assert debugfs(four, 'cat /bn/script/utility/sysconf.xml') == XML_OLD and debugfs(four, 'cat /bn/data/tex/btn_r.tm2') == KERNEL['x.tm2']
    print('PASS: a system-only update leaves the language pack files and sysconf.xml as they were')

    # A volume Linux did not shut down cleanly: refused, and nothing is left marked.
    work = prepare(d, binary, 'unclean', 'eng', unclean=3)
    before = (work / 'pfs0/p2lboot/vmlinux').read_bytes()
    ret, error = run(binary, work, 'eng', 'X', '4:3', 0, both)
    assert ret < 0 and 'not shut down cleanly' in error and '__linux.5' in error, error
    for i in (0, 2):
        subprocess.run(['e2fsck', '-fn', str(work / f'linux{i}.img')], check=True, capture_output=True)
        assert 'Filesystem state:         clean' in debugfs(work / f'linux{i}.img', 'stats').decode()
    assert (work / 'pfs0/p2lboot/vmlinux').read_bytes() == before
    print('PASS: an uncleanly shut down volume is refused before any change, and the volumes opened before it are put back clean')
