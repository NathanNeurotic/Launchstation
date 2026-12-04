"""Update PSBBN DP: version.txt plan, archive choice, version.txt edit and sysconf.xml screen size,
each checked against what DP's PSBBN-Installer.sh -update does."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "hdd_install.h"

static void archives(HddInstall *in, const char *system, const char *language, const char *channels)
{
    snprintf(in->archives[0], sizeof(in->archives[0]), "psbbn-definitive-patch-v%s.tar.gz", system);
    snprintf(in->archives[1], sizeof(in->archives[1]), "language-pak-%s-v%s.tar.gz", in->language.code, language);
    snprintf(in->channels, sizeof(in->channels), "channels-v%s.tar.gz", channels);
}
static void plan(const char *text, int expect, const char *language, char enter, unsigned recreate)
{
    HddInstall in = {.flags = HDD_INSTALL_PSBBN | HDD_INSTALL_UPDATE, .jail = 1};
    char installed[16];
    assert(hddInstallUpdatePlan(text, &in, installed) == expect);
    if (expect) return;
    assert(!strcmp(in.language.code, language) && in.enter == enter && in.recreate == recreate);
}
/* sysconf.xml as DP ships it: only the first item of sysconf_value_2_0 changes. */
static const char xml[] =
    "<menu id=\"sysconf_value_1_0\">\r\n\t\t<item value=\"On\"/>\r\n\t</menu>\r\n"
    "\t<menu id=\"sysconf_value_2_0\">\r\n\t\t<item value=\"4:3\"/>\r\n\t\t<item value=\"Full\"/>\r\n"
    "\t\t<item value=\"16:9\"/>\r\n\t</menu>\r\n\t<menu id=\"sysconf_value_2_1\">\r\n\t\t<item value=\"x\"/>\r\n\t</menu>\r\n";
static void screen(const char *language, const char *size, const char *expected)
{
    char out[1024], want[1024];
    int n = hddInstallScreenXml(xml, sizeof(xml) - 1, language, size, out, sizeof(out));
    const char *at = strstr(xml, "sysconf_value_2_0");
    at = strstr(at, "<item value=");
    /* sed's s|<item value=.*|...| eats the rest of the line, the \r too. */
    snprintf(want, sizeof(want), "%.*s<item value=\"%s\"/>%s", (int)(at - xml), xml, expected, strchr(at, '\n'));
    assert(n == (int)strlen(want) && !memcmp(out, want, n));
}
int main(void)
{
    char out[1024], version[16];
    HddInstall in = {.flags = HDD_INSTALL_PSBBN | HDD_INSTALL_UPDATE, .jail = 1};

    hddInstallArchiveVersion("psbbn-definitive-patch-v4.2.1.tar.gz", version); assert(!strcmp(version, "4.2.1"));
    hddInstallArchiveVersion("psbbn-v2-patch.tar.gz", version); assert(!*version);

    /* Language: DP keeps its own packs, anything else is English. Enter:
     * O or X as written, empty means O for Japanese and X otherwise, any
     * other value is left alone. DP recreates __linux.6 and .9 below 4.1.0. */
    plan("4.1.0\nLANG = jpn\n", 0, "jpn", 'O', 0);
    plan("4.1.0\nLANG = ger\nENTER = O\n", 0, "ger", 'O', 0);
    plan("4.1.0\nLANG = jpn\nENTER = X\n", 0, "jpn", 'X', 0);
    plan("4.1.0\nLANG = dut\n", 0, "eng", 'X', 0);
    plan("4.1.0\nLANG=rus\nENTER=Z\n", 0, "rus", 0, 0);
    plan("4.0.0\nAPA_SIZE = 131072\nLANG = eng\nLANG_VER = \n", 0, "eng", 'X', (1u << 4) | (1u << 6));
    plan("3.9.9\nLANG = eng\n", -EOPNOTSUPP, "", 0, 0);
    plan("OSDMenu = 1.0\nLANG = eng\n", -ENOENT, "", 0, 0);
    plan("", -ENOENT, "", 0, 0);

    /* Only archives newer than version.txt's, as DP compares with sort -V. */
    const char *text = "4.1.0\nAPA_SIZE = 131072\nLANG = jpn\nLANG_VER = 1.10.0\nCHAN_VER = 1.0.0\nENTER = O\nSCREEN = full\nOSDMenu = 1.0\n";
    assert(!hddInstallUpdatePlan(text, &in, version) && !strcmp(version, "4.1.0") && !strcmp(in.screen, "full"));
    archives(&in, "4.2.0", "1.9.0", "1.0.0");
    assert(hddInstallUpdateNeeded(text, &in) == 1 && in.update_assets == 1u << HI_SYSTEM);
    assert(hddInstallSelectedAsset(&in, HI_SYSTEM) && !hddInstallSelectedAsset(&in, HI_LANGUAGE) &&
           !hddInstallSelectedAsset(&in, HI_CHANNELS) && !hddInstallSelectedAsset(&in, HI_KERNEL_JPN));
    archives(&in, "4.1.0", "1.10.0", "1.0.0");
    assert(hddInstallUpdateNeeded(text, &in) == 0);
    archives(&in, "4.10.0", "1.11.0", "1.0.1");
    assert(hddInstallUpdateNeeded(text, &in) == 3);

    /* version.txt: line 1 the release, LANG_VER/CHAN_VER set in place, lines
     * starting "eng" removed, everything else kept, missing keys added. */
    archives(&in, "4.2.0", "1.11.0", "1.0.1");
    int n = hddInstallUpdateVersionText(text, &in, out, sizeof(out));
    assert(n > 0 && !strcmp(out, "4.2.0\nAPA_SIZE = 131072\nLANG = jpn\nLANG_VER = 1.11.0\nCHAN_VER = 1.0.1\n"
                                 "ENTER = O\nSCREEN = full\nOSDMenu = 1.0\n"));
    HddInstall eng = {.flags = HDD_INSTALL_PSBBN | HDD_INSTALL_UPDATE, .jail = 1};
    const char *old = "4.0.0\neng stale line\nOSDMenu = 1.0\nLANG = eng\nLANG_VER = \nCHAN_VER = \n";
    assert(!hddInstallUpdatePlan(old, &eng, version));
    archives(&eng, "4.2.0", "1.2.0", "1.0.0");
    n = hddInstallUpdateVersionText(old, &eng, out, sizeof(out));
    assert(n > 0 && !strcmp(out, "4.2.0\nOSDMenu = 1.0\nLANG = eng\nLANG_VER = 1.2.0\nCHAN_VER = \n"
                                 "APA_SIZE = 131072\nENTER = X\nSCREEN = 4:3\n"));
    assert(hddInstallUpdateVersionText(old, &eng, out, 20) == -ENOSPC);

    /* Screen size: DP's word for "full" in each language, 16:9, else 4:3. */
    screen("eng", "full", "Full");
    screen("jpn", "full", "\xe3\x83\x95\xe3\x83\xab");
    screen("rus", "full", "\xd0\x92\xd0\xb5\xd1\x81\xd1\x8c \xd1\x8d\xd0\xba\xd1\x80\xd0\xb0\xd0\xbd");
    screen("eng", "16:9", "16:9");
    screen("eng", "", "4:3");
    screen("eng", "wide", "4:3");
    assert(hddInstallScreenXml("<menu id=\"other\"/>", 18, "eng", "16:9", out, sizeof(out)) == -ENOENT);
    assert(hddInstallScreenXml(xml, sizeof(xml) - 1, "eng", "16:9", out, 100) == -ENOSPC);
    puts("PASS: Update PSBBN DP reads version.txt as DP does, picks only newer archives, edits version.txt line for line and sets the screen size in sysconf.xml");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="hdd-psbbn-update-") as directory:
    d = Path(directory)
    (d / "test.c").write_text(code)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=undefined", "-I", str(root / "include"), str(d / "test.c"),
                    str(root / "src/hdd_install_plan.c"), "-o", str(d / "test")], check=True)
    subprocess.run([str(d / "test")], check=True, timeout=10)
