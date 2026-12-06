"""Exercise existing-drive HOSDMenu layout classification, config preservation, backups, and install/repair."""
from pathlib import Path
import hashlib
import io
import struct
import tempfile
import subprocess
import zipfile

root = Path(__file__).resolve().parents[1]
native = (root / "src/hdd_install_ps2.c").read_text().replace('#include "launchelf.h"', '').replace('#include "dash_internal.h"', '')
launcher = (root / "src/hdd_header_injector.c").read_text()
launcher = launcher[launcher.index("int InjectHddAppLauncher("):]

code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "hdd_install.h"
int hddInstallRecoveryFault(void) { return 0; }
void hddInstallRecoveryObserve(int rc) { (void)rc; }
int hddInstallResumeSave(HddInstall *in) { (void)in; return 0; }
int hddInstallResumeRemove(HddInstall *in) { (void)in; return 0; }
#define MAX_PATH 1025
#define FIO_O_RDONLY O_RDONLY
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_EXCL O_EXCL
#define FIO_O_TRUNC O_TRUNC
#define FIO_MT_RDWR 1
#define FIO_CST_ATTR 1
#define FIO_S_ISDIR S_ISDIR
#define stricmp strcasecmp
typedef uint64_t u64;
typedef int64_t s64;
typedef struct { unsigned mode, attr, size, private_5, private_0; } iox_stat_t;
static char work[1024];
static const char *mounted[4];
static unsigned mounts;
static u64 Timer(void) { return 1; }
static int map(const char *p, char *out, size_t cap) {
    const char *colon = strchr(p, ':'), *base;
    char prefix[2048];
    if (!colon) return -EINVAL;
    if (!strncmp(p, "ata0:", 5)) base = "ata";
    else if (!strncmp(p, "pfs", 3) && p[3] >= '0' && p[3] <= '3' && p[4] == ':') {
        unsigned i = (unsigned)(p[3] - '0');
        if (!mounted[i]) return -ENODEV;
        base = mounted[i];
    } else return -ENOENT;
    if (snprintf(prefix, sizeof(prefix), "%s/%s", work, base) >= (int)sizeof(prefix)) return -ENAMETOOLONG;
    return snprintf(out, cap, "%s%s", prefix, colon + 1) < (int)cap ? 0 : -ENAMETOOLONG;
}
static int genOpen(const char *p, int mode) { char path[4096]; int r = map(p, path, sizeof(path)); return r < 0 ? r : open(path, mode, 0600); }
static int genRead(int fd, void *p, unsigned n) { if (n > 97) n = 97; return (int)read(fd, p, n); }
static int genWrite(int fd, const void *p, unsigned n) { if (n > 31) n = 31; return (int)write(fd, p, n); }
#define genLseek lseek
#define genClose close
static int genMkdir(const char *p, int mode) { char path[4096]; int r = map(p, path, sizeof(path)); return r < 0 ? r : mkdir(path, (mode_t)mode) < 0 ? -errno : 0; }
static int genRemove(char *p) { char path[4096]; int r = map(p, path, sizeof(path)); return r < 0 ? r : unlink(path); }
static int genRmdir(char *p) { char path[4096]; int r = map(p, path, sizeof(path)); return r < 0 ? r : rmdir(path); }
static int fileXioGetStat(const char *p, iox_stat_t *s) {
    char path[4096]; struct stat st;
    if (!strncmp(p, "hdd0:", 5)) {
        snprintf(path, sizeof(path), "%s/%s", work, p + 5);
        if (stat(path, &st) < 0) return -errno;
        *s = (iox_stat_t){.mode = 0x100, .size = 128u * 2048u, .private_5 = 262144u};
        return 0;
    }
    int r = map(p, path, sizeof(path));
    if (r < 0) return r;
    if (stat(path, &st) < 0) return -errno;
    memset(s, 0, sizeof(*s));
    s->mode = st.st_mode;
    return 0;
}
static int fileXioChStat(const char *p, const iox_stat_t *s, int flags) { (void)p; (void)s; (void)flags; return 0; }
static int fileXioMount(const char *m, const char *p, int flags) {
    unsigned i = (unsigned)(m[3] - '0');
    assert(i < 4 && !mounted[i] && flags == FIO_MT_RDWR);
    mounted[i] = p + 5; mounts++; return 0;
}
static int fileXioUmount(const char *m) {
    unsigned i = (unsigned)(m[3] - '0');
    assert(i < 4 && mounted[i]);
    mounted[i] = NULL; mounts--; return 0;
}
static int hddCreatePfsExtent(unsigned mb, const char *name) { (void)mb; (void)name; return -EINVAL; }
static int hddFormatPfs(const char *p) { (void)p; return -EINVAL; }
static int fileXioRename(const char *a, const char *b) { (void)a; (void)b; return -EINVAL; }
static int InjectHddAppLauncher(const char *p, const char *e, const char *t, const void *i, unsigned s) { (void)p; (void)e; (void)t; (void)i; (void)s; return -EINVAL; }
static int InjectHddAppLauncherWithArg(const char *p, const char *e, const char *t, const void *i, unsigned s, const char *a) { (void)p; (void)e; (void)t; (void)i; (void)s; (void)a; return -EINVAL; }
int hddInstallPsbbnPartitions(HddInstall *in) { (void)in; return -EINVAL; }
int hddInstallPsbbnPreflight(HddInstall *in) { (void)in; return 0; }
void hddInstallLog(const char *format, ...) { (void)format; }
int hddInstallLogEnabled(void) { return 0; }
void hddInstallLogFlush(HddInstall *in) { (void)in; }
void hddInstallStatus(const char *s, int done, int total) { (void)s; (void)done; (void)total; }
void hddInstallProgress(const char *s, int done, int total) { (void)s; (void)done; (void)total; }
void hddInstallOverall(uint64_t done, uint64_t total) { (void)done; (void)total; }
void hddInstallPhase(unsigned phase) { (void)phase; }
'''
code += native
code += r'''
static void put32le(unsigned char *p, uint32_t v) {
    p[0] = v & 0xffu; p[1] = (v >> 8) & 0xffu; p[2] = (v >> 16) & 0xffu; p[3] = (v >> 24) & 0xffu;
}
static void testClassifyAndConfig(void) {
    unsigned char s0[512];
    unsigned layout = 0;
    uint32_t limit = 99, mstart = 0, mlen = 0;
    const uint32_t total = 83886080u, apa = 33554432u;

    memset(s0, 0, sizeof(s0));
    put32le(s0 + 304, 8192u); put32le(s0 + 308, 129u);
    assert(hddExistingClassifyLayout(HDD_FS_APA, s0, total, total, &layout, &limit, &mstart, &mlen) == 0);
    assert(layout == HDD_EXISTING_PLAIN_APA && limit == 0 && mstart == 8192u && mlen == 129u);
    s0[510] = 0x55; s0[511] = 0xaa;
    assert(hddExistingClassifyLayout(HDD_FS_APA, s0, total, total, &layout, &limit, &mstart, &mlen) == -EINVAL);

    /* Type D */
    memset(s0, 0, sizeof(s0));
    s0[510] = 0x55; s0[511] = 0xaa;
    memcpy(s0 + 224, "APAJ-D\0\0", 8);
    s0[450] = 0x07; put32le(s0 + 454, apa + 131072u); put32le(s0 + 458, total - (apa + 131072u));
    assert(hddExistingClassifyLayout(HDD_FS_APA | HDD_FS_EXFAT, s0, total, apa, &layout, &limit, &mstart, &mlen) == 0);
    assert(layout == HDD_EXISTING_TYPE_D && limit == apa);

    /* A2 */
    memset(s0, 0, sizeof(s0));
    s0[510] = 0x55; s0[511] = 0xaa;
    s0[450] = 0x17; put32le(s0 + 454, 2048u); put32le(s0 + 458, apa);
    s0[466] = 0x17; put32le(s0 + 470, apa + 2048u); put32le(s0 + 474, 65536u);
    s0[482] = 0x07; put32le(s0 + 486, apa + 2048u + 65536u); put32le(s0 + 490, total - (apa + 2048u + 65536u));
    assert(hddExistingClassifyLayout(HDD_FS_APA | HDD_FS_EXFAT, s0, total, apa, &layout, &limit, &mstart, &mlen) == 0);
    assert(layout == HDD_EXISTING_A2 && limit == apa + 2048u + 65536u);

    /* Type E & raw exFAT rejected */
    assert(hddExistingClassifyLayout(HDD_FS_APA | HDD_FS_EXFAT | HDD_FS_APA_JAIL_E, s0, total, apa, &layout, &limit, &mstart, &mlen) == -ENOTSUP);
    assert(hddExistingClassifyLayout(HDD_FS_EXFAT, s0, total, apa, &layout, &limit, &mstart, &mlen) == -EINVAL);

    /* PSBBN route preservation in default OSDMBR.CNF and FHDB warning summary */
    HddExistingState st = {.layout = HDD_EXISTING_A2, .apa_sectors = apa, .routes = HDD_ROUTE_PSBBN | HDD_ROUTE_FHDB};
    char buf[1024];
    assert(hddExistingDefaultMbrConfig(&st, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", buf, sizeof(buf)) > 0);
    assert(strstr(buf, "boot_auto = $PSBBN") && strstr(buf, "boot_cross = $HOSDSYS"));
    assert(hddExistingSummary(&st, 0, buf, sizeof(buf)) > 0);
    assert(strstr(buf, "APA Jail A2") && strstr(buf, "PSBBN") && strstr(buf, "FHDB") && strstr(buf, "Warning:"));
    st.routes = HDD_ROUTE_NONE;
    assert(hddExistingDefaultMbrConfig(&st, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", buf, sizeof(buf)) > 0);
    assert(strstr(buf, "boot_auto = $HOSDSYS") && !strstr(buf, "$PSBBN"));
}
int main(int argc, char **argv) {
    assert(argc == 5);
    snprintf(work, sizeof(work), "%s", argv[1]);
    testClassifyAndConfig();
    HddInstall in = {.flags = HDD_INSTALL_HOSD, .jail = atoi(argv[2]), .ready = 1};
    strcpy(in.stage, in.jail ? "ata0:/PSBBN_DP_TEMP" : "pfs2:/PSBBN_DP_TEMP");
    memset(in.commit, 'a', 40);
    FILE *f = fopen(argv[3], "r");
    assert(f);
    unsigned idx, sz; char hash[41];
    while (fscanf(f, "%u %u %40s", &idx, &sz, hash) == 3) {
        assert(idx < HDD_INSTALL_ASSETS);
        in.sizes[idx] = sz;
        strcpy(in.hashes[idx], hash);
    }
    fclose(f);
    HddExistingState state = {
        .layout = in.jail ? HDD_EXISTING_TYPE_D : HDD_EXISTING_PLAIN_APA,
        .total_sectors = 83886080u, .apa_sectors = 33554432u,
        .routes = !strcmp(argv[4], "psbbn") ? HDD_ROUTE_PSBBN : HDD_ROUTE_NONE
    };
    if (!strcmp(argv[4], "bad-hash")) {
        in.hashes[HI_HOSD][0] ^= 1;
        assert(hddInstallExistingHosdCopy(&in, &state) == -EIO && !mounts);
        return 0;
    }
    assert(hddInstallExistingHosdCopy(&in, &state) == 0 && !mounts);
    return 0;
}
'''

extra = io.BytesIO()
with zipfile.ZipFile(extra, "w", zipfile.ZIP_DEFLATED) as z:
    for name in ("OSDSYS_A.XLF", "FNTOSD", "ICOIMAGE", "JISUCS", "SKBIMAGE", "SNDIMAGE", "TEXIMAGE"):
        z.writestr("extras/" + name, b"OSD fixture " * 50)
assets = {
    0: ("OSDMBR.XLF", b"\x01\x00\x00\x04" + bytes(508), True),
    1: ("hosdmenu.elf", b"NEW_HOSD_ELF", True),
    4: ("extras.zip", extra.getvalue(), False),
    5: ("version.txt", b"1.3.0\n", True),
}

with tempfile.TemporaryDirectory(prefix="hdd-existing-hosd-") as temp:
    d = Path(temp)
    (d / "test.c").write_text(code)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                    str(d / "test.c"),
                    *[str(root / "src" / (n + ".c")) for n in ("hdd_install_plan", "hdd_install_existing", "install_archive", "save_archive", "save_lzari", "save_sign")],
                    "-lz", "-o", str(d / "test")], check=True)

    for case in ("fresh-plain", "psbbn", "preserve-repair", "bad-hash"):
        w = d / case
        jail = 0 if case == "fresh-plain" else 1
        for part in ("ata", "__system", "__sysconf", "__common"):
            (w / part).mkdir(parents=True)
        stage = w / ("ata" if jail else "__common") / "PSBBN_DP_TEMP"
        stage.mkdir()
        manifest = []
        for idx, (fname, data, git_blob) in assets.items():
            (stage / fname).write_bytes(data)
            prefix = (b"blob " + str(len(data)).encode() + b"\0") if git_blob else b""
            manifest.append(f"{idx} {len(data)} {hashlib.sha1(prefix + data).hexdigest()}\n")
        (w / "manifest").write_text("".join(manifest))
        if case == "preserve-repair":
            (w / "__system/osdmenu").mkdir(parents=True)
            (w / "__system/osd100").mkdir(parents=True)
            (w / "__sysconf/osdmenu").mkdir(parents=True)
            (w / "__system/osdmenu/hosdmenu.elf").write_bytes(b"ORIGINAL_HOSD_ELF")
            (w / "__system/osd100/FNTOSD").write_bytes(b"CORRUPTED_OLD_FNTOSD")
            (w / "__sysconf/osdmenu/OSDMBR.CNF").write_bytes(b"boot_auto = $PSBBN\n# user custom\n")
            (w / "__sysconf/osdmenu/OSDMENU.CNF").write_bytes(b"name_OSDSYS_ITEM_1 = MyApp\n")
        if case == "bad-hash":
            (w / "__sysconf/osdmenu").mkdir(parents=True)
            (w / "__sysconf/osdmenu/OSDMBR.CNF").write_bytes(b"UNTOUCHED\n")

        subprocess.run([str(d / "test"), str(w), str(jail), str(w / "manifest"), case], check=True, timeout=10)
        if case == "bad-hash":
            assert (w / "__sysconf/osdmenu/OSDMBR.CNF").read_bytes() == b"UNTOUCHED\n"
        elif case == "preserve-repair":
            assert (w / "__system/osdmenu/hosdmenu.elf.bak").read_bytes() == b"ORIGINAL_HOSD_ELF"
            assert (w / "__system/osdmenu/hosdmenu.elf").read_bytes() == b"NEW_HOSD_ELF"
            assert (w / "__system/osd100/FNTOSD").read_bytes() == b"OSD fixture " * 50
            assert (w / "__sysconf/osdmenu/OSDMBR.CNF").read_bytes() == b"boot_auto = $PSBBN\n# user custom\n"
            assert (w / "__sysconf/osdmenu/OSDMENU.CNF").read_bytes() == b"name_OSDSYS_ITEM_1 = MyApp\n"
            # Second repair updates ELF without clobbering original .bak
            (w / "__system/osdmenu/hosdmenu.elf").write_bytes(b"SECOND_ELF")
            subprocess.run([str(d / "test"), str(w), str(jail), str(w / "manifest"), case], check=True, timeout=10)
            assert (w / "__system/osdmenu/hosdmenu.elf.bak").read_bytes() == b"ORIGINAL_HOSD_ELF"
            assert (w / "__system/osdmenu/hosdmenu.elf").read_bytes() == b"NEW_HOSD_ELF"
        elif case == "psbbn":
            assert b"boot_auto = $PSBBN" in (w / "__sysconf/osdmenu/OSDMBR.CNF").read_bytes()
            assert (w / "__system/osdmenu/hosdmenu.elf").read_bytes() == b"NEW_HOSD_ELF"
            assert not (w / "__system/osdmenu/hosdmenu.elf.bak").exists()
        else:
            assert b"boot_auto = $HOSDSYS" in (w / "__sysconf/osdmenu/OSDMBR.CNF").read_bytes()
            assert (w / "__system/osd100/TEXIMAGE").read_bytes() == b"OSD fixture " * 50

# Test existing-drive MBR backup validation and non-overlapping MBR upgrade in hdd_format_ps2.c.
fmt_src = (root / "src/hdd_format_ps2.c").read_text()
mbr_fns = fmt_src[fmt_src.index("static int sessionPointerMatches("):fmt_src.index("static int zeroDisk(")]
mbr_payload = b"\x01\x00\x00\x04" + b"\x3c" * (66048 - 4)
mbr_sha1 = hashlib.sha1(f"blob {len(mbr_payload)}\0".encode() + mbr_payload).hexdigest()
mbr_code = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "hdd_format.h"
#include "hdd_install.h"
#include "save_sign.h"
typedef int64_t s64;
typedef struct { uint32_t start, size; } hddSetOsdMBR_t;
#define MAX_PATH 1025
#define FIO_O_RDONLY O_RDONLY
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_EXCL O_EXCL
#define HDIOC_STATUS 1
#define HDIOC_TOTALSECTOR 2
#define HDIOC_SETOSDMBR 3
#define HF_INSTALL_BEGIN 6
#define HF_FLUSH 4
#define HF_FINISH 5
static struct { uint32_t sectors, write_limit; } packet;
static unsigned char disk[262144u * 512u];
static unsigned writes, activated;
static char mbr_file[512], bak_file[512];
static int genOpen(const char *p, int m) { return open(p, m, 0600); }
static s64 genLseek(int fd, s64 o, int w) { return (s64)lseek(fd, (off_t)o, w); }
static int genRead(int fd, void *b, unsigned n) { return (int)read(fd, b, n); }
static int genWrite(int fd, const void *b, unsigned n) { return (int)write(fd, b, n); }
static int genClose(int fd) { return close(fd); }
static int genRemove(char *p) { return unlink(p) < 0 ? -errno : 0; }
static int call(int cmd, uint32_t lba, unsigned count, unsigned send, unsigned recv) { (void)cmd; (void)lba; (void)count; (void)send; (void)recv; return 0; }
static int readDisk(void *ctx, uint32_t lba, unsigned count, void *data) {
    (void)ctx;
    if (lba + count > 262144u) return -EINVAL;
    memcpy(data, disk + (size_t)lba * 512u, (size_t)count * 512u);
    return 0;
}
static int writeDisk(void *ctx, uint32_t lba, unsigned count, const void *data) {
    (void)ctx;
    assert(lba >= 8192u && lba + count <= 262144u);
    writes++;
    memcpy(disk + (size_t)lba * 512u, data, (size_t)count * 512u);
    return 0;
}
static int readApa(void *ctx, uint32_t lba, void *data) { return readDisk(ctx, lba, 1, data); }
static int readSessionSector(void *ctx, uint32_t lba, void *data) { return readDisk(ctx, lba, 1, data); }
int hddApaLimit(HddFsReadSector read, void *ctx, uint32_t total, uint32_t *limit) { (void)read; (void)ctx; (void)total; *limit = 262144u; return 0; }
int hddProbeFilesystem(HddFsReadSector read, void *ctx, uint32_t sectors, unsigned *fs) { (void)read; (void)ctx; (void)sectors; *fs = HDD_FS_APA; return 0; }
static int fileXioDevctl(const char *p, int cmd, const void *data, unsigned size, void *out, unsigned outsize) {
    (void)p; (void)out; (void)outsize;
    if (cmd == HDIOC_STATUS) return 0;
    if (cmd == HDIOC_TOTALSECTOR) return (int)(sizeof(disk) / 512u);
    if (cmd == HDIOC_SETOSDMBR) {
        const hddSetOsdMBR_t *info = data;
        assert(size == sizeof(*info));
        memcpy(disk + 304, &info->start, 4);
        memcpy(disk + 308, &info->size, 4);
        activated++;
        return 0;
    }
    return -EINVAL;
}
void hddInstallLog(const char *fmt, ...) { (void)fmt; }
void hddInstallStatus(const char *s, int done, int total) { (void)s; (void)done; (void)total; }
void hddInstallProgress(const char *s, int done, int total) { (void)s; (void)done; (void)total; }
@@MBR_FNS@@
int main(int argc, char **argv) {
    (void)argc;
    snprintf(mbr_file, sizeof(mbr_file), "%s", argv[1]);
    snprintf(bak_file, sizeof(bak_file), "%s", argv[2]);
    uint32_t old_start = 8192u, old_sectors = 128u;
    int started = 0;
    memset(disk, 0, sizeof(disk));
    memcpy(disk + 304, &old_start, 4);
    memcpy(disk + 308, &old_sectors, 4);
    for (uint32_t i = 0; i < old_sectors; i++) memset(disk + (size_t)(old_start + i) * 512u, 0xa5, 512u);
    int bfd = open(bak_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(bfd >= 0 && write(bfd, "short", 5) == 5 && close(bfd) == 0);
    assert(hddBackupExistingMbr(old_start, old_sectors, bak_file) == 1);
    bfd = open(bak_file, O_RDONLY);
    assert(bfd >= 0 && lseek(bfd, 0, SEEK_END) == (off_t)(old_sectors * 512u) && close(bfd) == 0);
    assert(hddInstallExistingMbr(mbr_file, "0000000000000000000000000000000000000000", &started) == -EIO);
    assert(!activated);
    for (uint32_t i = 0; i < old_sectors; i++)
        for (int b = 0; b < 512; b++) assert(disk[(size_t)(old_start + i) * 512u + b] == 0xa5);
    assert(hddInstallExistingMbr(mbr_file, "@@MBR_SHA1@@", &started) == 0 && activated == 1);
    uint32_t new_start = 0, new_sectors = 0;
    memcpy(&new_start, disk + 304, 4);
    memcpy(&new_sectors, disk + 308, 4);
    assert(new_start == old_start + old_sectors && new_sectors == 66048u / 512u);
    for (uint32_t i = 0; i < old_sectors; i++)
        for (int b = 0; b < 512; b++) assert(disk[(size_t)(old_start + i) * 512u + b] == 0xa5);
    unsigned w_before = writes;
    assert(hddInstallExistingMbr(mbr_file, "@@MBR_SHA1@@", &started) == 0 && writes == w_before && activated == 1);
    return 0;
}
'''.replace("@@MBR_FNS@@", mbr_fns).replace("@@MBR_SHA1@@", mbr_sha1)

with tempfile.TemporaryDirectory(prefix="hdd-mbr-safety-") as td:
    tp = Path(td)
    (tp / "test.c").write_text(mbr_code)
    (tp / "mbr.bin").write_bytes(mbr_payload)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                    str(tp / "test.c"), str(root / "src/hdd_install_existing.c"),
                    str(root / "src/hdd_install_plan.c"), str(root / "src/save_sign.c"),
                    "-o", str(tp / "test")], check=True)
    subprocess.run([str(tp / "test"), str(tp / "mbr.bin"), str(tp / "mbr.bak")], check=True, timeout=10)

print("PASS: existing-drive layout classification, config preservation, backup retention, and HOSDMenu copy/repair")
