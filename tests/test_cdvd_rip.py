"""CDVD Ripper helpers: volume size, title ID, title list, file name, progress.

src/cdvd_rip.c runs on the host. Checks the ISO 9660 volume size read from
the primary volume descriptor, the title ID taken from a SYSTEM.CNF boot
path, the lookup in PSBBN DP's "ID|Title|Publisher|" list, the ISO name with
characters FAT and exFAT refuse removed, and the speed and time-left line.
Also checks that the screen is wired into Tools and the build.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]

code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "cdvd_rip.h"

int main(void)
{
	unsigned char pvd[2048];
	char out[128];
	const char list[] =
		"SLPS_251.43|.hack//Akusei Hen'i Vol. 2|Bandai|x\n"
		"SCES_527.58|The Getaway: Black Monday|Sony Computer Entertainment|\r\n"
		"SLUS_203.27|Aggressive Inline|Z-Axis|\n"
		"SLUS_999.99||Nobody|\n"
		"SLUS_203.2|Short|x|";

	memset(pvd, 0, sizeof(pvd));
	assert(cdvdRipVolumeSectors(pvd) == 0);
	pvd[0] = 1; memcpy(pvd + 1, "CD001", 5);
	pvd[80] = 0x10; pvd[81] = 0x27; pvd[82] = 0x21; pvd[83] = 0x00; /* 2,172,688 sectors */
	assert(cdvdRipVolumeSectors(pvd) == 0x212710);

	assert(cdvdRipTitleId("cdrom0:\\SCES_527.58;1", out, sizeof(out)) && !strcmp(out, "SCES_527.58"));
	assert(cdvdRipTitleId("cdrom0:\\DATA\\SLUS_203.27;1", out, sizeof(out)) && !strcmp(out, "SLUS_203.27"));
	assert(!cdvdRipTitleId("cdrom0:\\MAIN.ELF;1", out, sizeof(out)));
	assert(!cdvdRipTitleId("cdrom0:\\SCES_527.58;1", out, 8));

	assert(cdvdRipTitleLookup(list, strlen(list), "SCES_527.58", out, sizeof(out)) && !strcmp(out, "The Getaway: Black Monday"));
	assert(cdvdRipTitleLookup(list, strlen(list), "SLUS_203.27", out, sizeof(out)) && !strcmp(out, "Aggressive Inline"));
	assert(!cdvdRipTitleLookup(list, strlen(list), "SLUS_999.99", out, sizeof(out))); /* empty title */
	assert(!cdvdRipTitleLookup(list, strlen(list), "SLUS_000.00", out, sizeof(out)));
	assert(cdvdRipTitleLookup(list, strlen(list), "SLUS_203.27", out, 6) && !strcmp(out, "Aggre"));
	/* the list may end without a newline, and a shorter ID must not match a longer one */
	assert(cdvdRipTitleLookup(list, strlen(list), "SLUS_203.2", out, sizeof(out)) && !strcmp(out, "Short"));

	cdvdRipFileName("SCES_527.58", NULL, out, sizeof(out)); assert(!strcmp(out, "SCES_527.58.iso"));
	cdvdRipFileName("SCES_527.58", "The Getaway: Black Monday", out, sizeof(out));
	assert(!strcmp(out, "SCES_527.58.The Getaway - Black Monday.iso"));
	cdvdRipFileName("SLPS_251.43", ".hack//Akusei Hen'i Vol. 2", out, sizeof(out));
	assert(!strcmp(out, "SLPS_251.43.hackAkusei Hen'i Vol. 2.iso"));
	cdvdRipFileName("SLUS_1", "A <b>?*|\"\\ c...", out, sizeof(out)); assert(!strcmp(out, "SLUS_1.A b c.iso"));
	cdvdRipFileName("SLUS_1", "\xc3\xa9", out, sizeof(out)); assert(!strcmp(out, "SLUS_1.iso"));
	cdvdRipFileName("SLUS_203.27", "Aggressive Inline", out, 20); assert(strlen(out) == 19 && !strcmp(out + 15, ".iso"));

	cdvdRipProgressText(0, 4370ull << 20, 0, out, sizeof(out)); assert(!strcmp(out, "0 of 4,370 MB"));
	cdvdRipProgressText(52ull << 20, 4370ull << 20, 10000, out, sizeof(out));
	assert(!strcmp(out, "52 of 4,370 MB  5.2 MB/s  13:50 left"));
	cdvdRipProgressText(10ull << 20, 4370ull << 20, 10000, out, sizeof(out));
	assert(!strcmp(out, "10 of 4,370 MB  1.0 MB/s  1:12:40 left"));

	puts("PASS: CDVD Ripper reads the volume size and title ID, finds the game name, builds a safe ISO name and shows speed and time left");
	return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='cdvd-rip-') as folder:
    p = Path(folder)
    (p / 'test.c').write_text(code)
    cc = shutil.which('gcc') or shutil.which('cc')
    if not cc:
        raise SystemExit('Host C compiler required')
    subprocess.run([cc, '-std=gnu99', '-Wall', '-Werror', '-fsanitize=address,undefined', '-I', str(root / 'include'),
                    str(p / 'test.c'), str(root / 'src/cdvd_rip.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True, timeout=60)

tools = (root / 'src/dash_tools.c').read_text()
assert '"CDVD Ripper"' in tools and 'case TA_CDVD_RIP:' in tools and 'dashToolsCdvdRip();' in tools
yaml = (root / 'ps2.yaml').read_text()
assert 'src/cdvd_rip.c' in yaml and 'src/dash_cdvd_rip.c' in yaml
rip = (root / 'src/dash_cdvd_rip.c').read_text()
# a cancelled or failed rip removes its partial file; the disc is only read
assert 'genRemove(j->path)' in rip and 'sceCdWrite' not in rip
