"""Exercise the production save selector and IPCONFIG lookup with mocked devices."""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
config = (root / "src/config.c").read_text(encoding="utf-8")
header = (root / "include/config_private.h").read_text(encoding="utf-8")
startup = (root / "src/main_startup.c").read_text(encoding="utf-8")
code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define MAX_PATH 256
#define IPCONF_MAX_LEN (3 * 16)
#define FIO_O_RDONLY 1
#define stricmp strcasecmp

static int card = 0, ip_config_cached, mc1_refused;
static const char *files[2];
static char LaunchElfDir[MAX_PATH], LaunchElfBootDir[MAX_PATH], LoadedIPConfigPath[MAX_PATH];
static char ip[16], netmask[16], gw[16];
static int CheckMC(void) { return card; }
static int mc1AccessRefused(void) { return mc1_refused; }
static int genFixPath(const char *in, char *out) { strcpy(out, in); return 0; }
static int genOpen(const char *path, int flags) {
    assert(flags == FIO_O_RDONLY);
    for (int i = 0; i < 2; i++)
        if (files[i] && !strcmp(path, files[i])) return i;
    return -1;
}
static int genRead(int fd, char *buf, int size) {
    assert(fd >= 0);
    return snprintf(buf, size, "192.168.0.10 255.255.255.0 192.168.0.1");
}
static void genClose(int fd) { assert(fd >= 0); }
static void updateIpConfigRuntimeState(void) { ip_config_cached = 1; }
static void refreshIpConfigRuntimeState(void) {}
static void configResolveMcAliasPath(char *path, size_t size) { (void)path; (void)size; }
static void configBuildSysconfPathForLoaded(char *path, size_t size, const char *name, const char *loaded) {
    (void)loaded;
    snprintf(path, size, "mc0:/SYS-CONF/%s", name);
}
'''
code += header[header.index("enum CONFIG_SAVE_TARGET {"):header.index("void configBuildSaveTargets(")]
code += config[config.index("void configAppendPathFile("):config.index("void configBuildSysconfPath(")]
code += config[config.index("static void configBuildSaveTargetsFrom("):config.index("void configBuildSaveTargets(")]
code += config[config.index("static int configPathIsDisc("):config.index("/* The location the save prompt")]
code += startup[startup.index("void getIpConfig(void)\n{"):startup.index("//scanSystemCnf")]
code += r'''
static void expect_target(const char *boot, const char *override, const char *loaded,
                          enum CONFIG_SAVE_TARGET expected) {
    const enum CONFIG_SAVE_TARGET options[] = {CONFIG_SAVE_TARGET_OVERRIDE, CONFIG_SAVE_TARGET_CWD,
                                              CONFIG_SAVE_TARGET_SYSCONF, CONFIG_SAVE_TARGET_CANCEL};
    const char *sysconf = "mc0:/SYS-CONF/LAUNCHSTATION.CNF";
    int index = configSelectInitialSaveTarget(options, 4, override, boot, sysconf, loaded, *override != 0);
    assert(options[index] == expected);
}

int main(void) {
    char override[MAX_PATH], cwd[MAX_PATH], sysconf[MAX_PATH];
    int has_override;
    const char *boot_cnf = "mc1:/APPS/LAUNCHSTATION.CNF";
    const char *sysconf_cnf = "mc0:/SYS-CONF/LAUNCHSTATION.CNF";
    expect_target(boot_cnf, "", "", CONFIG_SAVE_TARGET_CWD);
    expect_target("mass:/apps/LAUNCHSTATION.CNF", "", NULL, CONFIG_SAVE_TARGET_CWD);
    expect_target(boot_cnf, "", sysconf_cnf, CONFIG_SAVE_TARGET_SYSCONF);
    expect_target(boot_cnf, "", boot_cnf, CONFIG_SAVE_TARGET_CWD);
    expect_target(boot_cnf, "mass:/settings/LAUNCHSTATION.CNF", boot_cnf, CONFIG_SAVE_TARGET_OVERRIDE);
    expect_target(boot_cnf, "mass:/settings/IPCONFIG.DAT", "", CONFIG_SAVE_TARGET_OVERRIDE);
    expect_target("cdfs:/LAUNCHSTATION.CNF", "", "", CONFIG_SAVE_TARGET_SYSCONF);
    expect_target("LAUNCHSTATION.CNF", "", "", CONFIG_SAVE_TARGET_SYSCONF);
    card = -1;
    expect_target("mass:/apps/LAUNCHSTATION.CNF", "", "", CONFIG_SAVE_TARGET_CWD);
    expect_target("cdfs:/LAUNCHSTATION.CNF", "", "", CONFIG_SAVE_TARGET_CANCEL);

    strcpy(LaunchElfDir, "host:/apps/");
    strcpy(LaunchElfBootDir, LaunchElfDir);
    configBuildSaveTargetsFrom(override, sizeof(override), cwd, sizeof(cwd), sysconf, sizeof(sysconf),
                               "IPCONFIG.DAT", "", &has_override, "mass:/settings/");
    assert(!has_override && !*override && !*cwd);
    assert(!strcmp(sysconf, "mc0:/SYS-CONF/IPCONFIG.DAT"));
    configBuildSaveTargetsFrom(override, sizeof(override), cwd, sizeof(cwd), sysconf, sizeof(sysconf),
                               "IPCONFIG.DAT", "host:/apps/IPCONFIG.DAT", &has_override, "mass:/settings/");
    assert(!has_override && !strcmp(cwd, "host:/apps/IPCONFIG.DAT"));
    configBuildSaveTargetsFrom(override, sizeof(override), cwd, sizeof(cwd), sysconf, sizeof(sysconf),
                               "LAUNCHSTATION.CNF", "", &has_override, "mass:/settings/");
    assert(has_override && !strcmp(override, "mass:/settings/LAUNCHSTATION.CNF"));
    files[0] = "mc0:/SYS-CONF/IPCONFIG.DAT";
    getIpConfig();
    assert(!strcmp(LoadedIPConfigPath, files[0]));
    ip_config_cached = 0;

    strcpy(LaunchElfDir, "mc0:/SYS-CONF/");
    strcpy(LaunchElfBootDir, "mass:/apps/");
    files[0] = "mc0:/SYS-CONF/IPCONFIG.DAT";
    files[1] = "mass:/apps/IPCONFIG.DAT";
    getIpConfig();
    assert(!strcmp(LoadedIPConfigPath, files[0]));
    ip_config_cached = 0;
    files[0] = NULL;
    getIpConfig();
    assert(!strcmp(LoadedIPConfigPath, files[1]));

    ip_config_cached = 0;
    strcpy(LaunchElfBootDir, "mc1:/APPS/");
    files[1] = "mc1:/APPS/IPCONFIG.DAT";
    mc1_refused = 1;
    getIpConfig();
    assert(!*LoadedIPConfigPath && !ip_config_cached);
    mc1_refused = 0;
    getIpConfig();
    assert(!strcmp(LoadedIPConfigPath, files[1]));
}
'''
compiler = shutil.which("gcc") or shutil.which("clang")
if not compiler:
    raise SystemExit("Host gcc or clang required")
with tempfile.TemporaryDirectory(prefix="launchstation-config-location-") as tmp:
    src, exe = Path(tmp) / "config.c", Path(tmp) / "config.exe"
    src.write_text(code, encoding="utf-8")
    subprocess.run([compiler, "-std=gnu11", str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("PASS: boot-folder save defaults, existing save locations, and IPCONFIG discovery")
