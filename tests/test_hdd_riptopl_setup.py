"""Exercise explicit idempotent RiptOPL setup/update on existing A2 and Type D drives."""
from pathlib import Path
import hashlib
import io
import tempfile
import subprocess
import zipfile

root = Path(__file__).resolve().parents[1]
native = (root / "src/hdd_install_ps2.c").read_text().replace('#include "launchelf.h"', '').replace('#include "dash_internal.h"', '')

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
static unsigned mounts, partitions, injects;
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
static int fail_write_calls;
static int genWrite(int fd, const void *p, unsigned n) { if (fail_write_calls > 0 && --fail_write_calls == 0) return -EIO; if (n > 31) n = 31; return (int)write(fd, p, n); }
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
        *s = (iox_stat_t){.mode = 0x100, .size = 8u * 2048u, .private_5 = 262144u};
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
static int hddCreatePfsExtent(unsigned mb, const char *name) {
    char path[4096];
    assert(mb == HDD_INSTALL_APP_MB && !strncmp(name, "+LSIN", 5));
    snprintf(path, sizeof(path), "%s/%s", work, name);
    if (mkdir(path, 0700) < 0) return -errno;
    partitions++;
    return 0;
}
static int hddFormatPfs(const char *p) { iox_stat_t st; assert(!fileXioGetStat(p, &st)); return 0; }
static int fileXioRename(const char *from, const char *to) {
    char a[4096], b[4096];
    if (!strncmp(from, "hdd0:", 5)) {
        snprintf(a, sizeof(a), "%s/%s", work, from + 5);
        snprintf(b, sizeof(b), "%s/%s", work, to + 5);
    } else {
        int r = map(from, a, sizeof(a));
        if (r < 0) return r;
        r = map(to, b, sizeof(b));
        if (r < 0) return r;
    }
    if (!access(b, F_OK)) return -EEXIST;
    return rename(a, b) < 0 ? -errno : 0;
}
static int InjectHddAppLauncher(const char *p, const char *e, const char *t, const void *i, unsigned s) { (void)p; (void)e; (void)t; (void)i; (void)s; return -EINVAL; }
static int InjectHddAppLauncherWithArg(const char *p, const char *elf, const char *title, const void *icon, unsigned size, const char *arg) {
    assert(!strcmp(p, "PP.LAUNCHER") && title && icon && size && !arg && strstr(elf, "RIPTOPL-RA-UNPAKT.ELF"));
    injects++;
    return 0;
}
int hddInstallPsbbnPartitions(HddInstall *in) { (void)in; return 0; }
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
static void testMergePure(void) {
    char out[2048];
    int r = hddExistingMergeMenuRiptopl("OSDSYS_video_mode = AUTO\n", HDD_GAME_RIPTOPL, out, sizeof(out));
    assert(r > 0 && strstr(out, "name_OSDSYS_ITEM_1 = Open PS2 Loader: RiptOPL"));
    assert(strstr(out, "path1_OSDSYS_ITEM_1 = hdd0:__system:pfs:/launcher/RIPTOPL-RA-UNPAKT.ELF"));
    assert(strstr(out, "arg_OSDSYS_ITEM_1 = -titleid=APP_RIPTOPL"));

    const char *two = "OSDSYS_video_mode = AUTO\nname_OSDSYS_ITEM_1 = One\npath1_OSDSYS_ITEM_2 = ata0:/x.elf\n";
    r = hddExistingMergeMenuRiptopl(two, HDD_GAME_RIPTOPL_NEUTRINO, out, sizeof(out));
    assert(r > 0 && strstr(out, "name_OSDSYS_ITEM_3 = RiptOPL (Neutrino)") && strstr(out, "name_OSDSYS_ITEM_1 = One"));

    const char *dup = "name_OSDSYS_ITEM_1 = My RiptOPL\npath1_OSDSYS_ITEM_1 = hdd0:__system:pfs:/launcher/riptopl-ra-unpakt.elf\n";
    assert(hddExistingMergeMenuRiptopl(dup, HDD_GAME_RIPTOPL, out, sizeof(out)) == 0);
}
int main(int argc, char **argv) {
    assert(argc == 6);
    snprintf(work, sizeof(work), "%s", argv[1]);
    testMergePure();
    HddInstall in = {.jail = 1, .game_launcher = (unsigned)atoi(argv[2]), .ready = 1, .apa_sectors = 131072u * 2048u};
    strcpy(in.stage, "ata0:/PSBBN_DP_TEMP");
    memset(in.commit, 'a', 40);
    unsigned idx, sz; char hash[41], path[512];
    FILE *f = fopen(argv[3], "r"); assert(f);
    assert(fscanf(f, "%u %40s", &sz, hash) == 2);
    in.sizes[HI_EXTRAS] = sz; strcpy(in.hashes[HI_EXTRAS], hash);
    fclose(f);
    in.launcher_files = calloc(HDD_INSTALL_LAUNCHER_FILES, sizeof(*in.launcher_files));
    f = fopen(argv[4], "r"); assert(f);
    while (fscanf(f, "%u %511s %u %40s", &idx, path, &sz, hash) == 4) {
        strcpy(in.launcher_files[idx].path, path);
        strcpy(in.launcher_files[idx].hash, hash);
        in.launcher_files[idx].size = sz;
        in.launcher_count++;
    }
    fclose(f);
    HddExistingState state = {.layout = HDD_EXISTING_TYPE_D, .total_sectors = 83886080u, .apa_sectors = 131072u * 2048u};
    int update_pp = atoi(argv[5]);
    if (!strcmp(argv[1] + strlen(argv[1]) - 8, "bad-hash")) {
        in.hashes[HI_EXTRAS][0] ^= 1;
        assert(hddInstallRiptoplApply(&in, &state, update_pp) == -EIO && !mounts && !partitions && !injects);
        return 0;
    }
    if (!strcmp(argv[1] + strlen(argv[1]) - 9, "fail-menu")) {
        fail_write_calls = 1;
        assert(hddInstallRiptoplApply(&in, &state, update_pp) == -EIO && !mounts);
        return 0;
    }
    assert(hddInstallRiptoplApply(&in, &state, update_pp) == 0 && !mounts);
    return 0;
}
'''

elf = bytearray(120)
elf[:6] = b"\x7fELF\x01\x01"
elf[18] = 8
launchers = [
    ("scripts/assets/OPL/RIPTOPL-RA-UNPAKT.ELF", bytes(elf)),
    ("scripts/assets/Ember/ember.elf", bytes(elf)),
    ("scripts/assets/neutrino/neutrino.elf", bytes(elf)),
    ("scripts/assets/neutrino/modules/ata_bd.irx", b"ATA module"),
    ("scripts/assets/neutrino/config/system.toml", b"Neutrino config"),
    ("scripts/assets/neutrino/version.txt", b"v1.8.0"),
    ("scripts/assets/Ember/version.txt", b"0.8"),
    ("scripts/assets/OPL/version.txt", b"RiptOPL v1"),
    ("scripts/assets/OPL/LNG/lang_English.lng", b"English"),
    ("icons/ico/APP_RIPTOPL_LST.ico", b"launcher icon"),
    ("icons/art/APP_RIPTOPL.png", b"launcher art"),
]

dep = io.BytesIO()
with zipfile.ZipFile(dep, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("dep/bios.bin", b"B" * 524288)
dep_bytes = dep.getvalue()

with tempfile.TemporaryDirectory(prefix="hdd-riptopl-setup-") as temp:
    d = Path(temp)
    (d / "test.c").write_text(code)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                    str(d / "test.c"),
                    *[str(root / "src" / (n + ".c")) for n in ("hdd_install_plan", "hdd_install_existing", "install_archive", "save_archive", "save_lzari", "save_sign")],
                    "-lz", "-o", str(d / "test")], check=True)

    def seed(w):
        for p in ("ata", "__system", "__sysconf"):
            (w / p).mkdir(parents=True)
        st = w / "ata/PSBBN_DP_TEMP"
        st.mkdir()
        (st / "extras.zip").write_bytes(dep_bytes)
        (w / "dep.txt").write_text(f"{len(dep_bytes)} {hashlib.sha1(dep_bytes).hexdigest()}\n")
        lm = []
        for idx, (rpath, payload) in enumerate(launchers):
            (st / f"launcher-{idx:03}.bin").write_bytes(payload)
            digest = hashlib.sha1(b"blob " + str(len(payload)).encode() + b"\0" + payload).hexdigest()
            lm.append(f"{idx} {rpath} {len(payload)} {digest}\n")
        (w / "lman.txt").write_text("".join(lm))

    # 1) Type D without PP.LAUNCHER, preserving existing OSDMENU.CNF items and backing up once
    w1 = d / "type-d"
    seed(w1)
    (w1 / "__sysconf/osdmenu").mkdir()
    (w1 / "__sysconf/osdmenu/OSDMENU.CNF").write_bytes(b"name_OSDSYS_ITEM_1 = wLE\npath1_OSDSYS_ITEM_1 = mc0:/BOOT/BOOT.ELF\n")
    subprocess.run([str(d / "test"), str(w1), "3", str(w1 / "dep.txt"), str(w1 / "lman.txt"), "0"], check=True, timeout=10)
    assert not (w1 / "PP.LAUNCHER").exists()
    assert (w1 / "__system/launcher/RIPTOPL-RA-UNPAKT.ELF").read_bytes() == bytes(elf)
    assert (w1 / "ata/Ember/bios.bin").read_bytes() == b"B" * 524288
    assert b"default_core=1" in (w1 / "ata/settings_riptopl.cfg").read_bytes()
    assert (w1 / "__sysconf/osdmenu/OSDMENU.CNF.bak").read_bytes().startswith(b"name_OSDSYS_ITEM_1 = wLE")
    menu = (w1 / "__sysconf/osdmenu/OSDMENU.CNF").read_text()
    assert "name_OSDSYS_ITEM_2 = RiptOPL (Neutrino)" in menu
    assert "path1_OSDSYS_ITEM_2 = hdd0:__system:pfs:/launcher/RIPTOPL-RA-UNPAKT.ELF" in menu

    # Re-run with custom settings_riptopl.cfg: must preserve settings_riptopl.cfg and not duplicate OSDMENU entry
    (w1 / "ata/settings_riptopl.cfg").write_bytes(b"custom_user_setting=42\n")
    subprocess.run([str(d / "test"), str(w1), "2", str(w1 / "dep.txt"), str(w1 / "lman.txt"), "0"], check=True, timeout=10)
    assert (w1 / "ata/settings_riptopl.cfg").read_bytes() == b"custom_user_setting=42\n"
    assert (w1 / "__sysconf/osdmenu/OSDMENU.CNF").read_text().count("RIPTOPL-RA-UNPAKT.ELF") == 1

    # 2) PSBBN with PP.LAUNCHER creation and idempotent in-place update
    w2 = d / "psbbn-pp"
    seed(w2)
    subprocess.run([str(d / "test"), str(w2), "2", str(w2 / "dep.txt"), str(w2 / "lman.txt"), "1"], check=True, timeout=10)
    assert (w2 / "PP.LAUNCHER/res/jkt_001.png").read_bytes() == b"launcher art"
    assert b"Open PS2 Loader: RiptOPL" in (w2 / "PP.LAUNCHER/res/info.sys").read_bytes()
    # Second run updates PP.LAUNCHER in place without failing -EEXIST
    subprocess.run([str(d / "test"), str(w2), "3", str(w2 / "dep.txt"), str(w2 / "lman.txt"), "1"], check=True, timeout=10)
    assert b"RiptOPL (Neutrino)" in (w2 / "PP.LAUNCHER/res/info.sys").read_bytes()

    # 3) Bad dep.zip hash rejected cleanly before any writes
    w3 = d / "case-bad-hash"
    seed(w3)
    subprocess.run([str(d / "test"), str(w3), "2", str(w3 / "dep.txt"), str(w3 / "lman.txt"), "1"], check=True, timeout=10)
    assert not (w3 / "ata/Ember").exists() and not (w3 / "PP.LAUNCHER").exists()

    # 4) Failed OSDMENU.CNF.tmp write preserves live OSDMENU.CNF and removes .tmp
    w4 = d / "fail-menu"
    seed(w4)
    (w4 / "__sysconf/osdmenu").mkdir()
    orig_menu = b"name_OSDSYS_ITEM_1 = wLE\npath1_OSDSYS_ITEM_1 = mc0:/BOOT/BOOT.ELF\n"
    (w4 / "__sysconf/osdmenu/OSDMENU.CNF").write_bytes(orig_menu)
    (w4 / "__sysconf/osdmenu/OSDMENU.CNF.bak").write_bytes(orig_menu)
    subprocess.run([str(d / "test"), str(w4), "2", str(w4 / "dep.txt"), str(w4 / "lman.txt"), "0"], check=True, timeout=10)
    assert (w4 / "__sysconf/osdmenu/OSDMENU.CNF").read_bytes() == orig_menu
    assert not (w4 / "__sysconf/osdmenu/OSDMENU.CNF.tmp").exists()

print("PASS: idempotent RiptOPL setup/update, settings/menu preservation, PP.LAUNCHER in-place update, and hash rejection")
