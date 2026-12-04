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
#include "cdvd_hdl.h"

static uint32_t le32(const unsigned char *b)
{
	return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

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

	cdvdRipFileName("SCES_527.58", NULL, "iso", out, sizeof(out)); assert(!strcmp(out, "SCES_527.58.iso"));
	cdvdRipFileName("SCES_527.58", "The Getaway: Black Monday", "iso", out, sizeof(out));
	assert(!strcmp(out, "SCES_527.58.The Getaway - Black Monday.iso"));
	cdvdRipFileName("SLPS_251.43", ".hack//Akusei Hen'i Vol. 2", "iso", out, sizeof(out));
	assert(!strcmp(out, "SLPS_251.43.hackAkusei Hen'i Vol. 2.iso"));
	cdvdRipFileName("SLUS_1", "A <b>?*|\"\\ c...", "VCD", out, sizeof(out)); assert(!strcmp(out, "SLUS_1.A b c.VCD"));
	cdvdRipFileName("SLUS_1", "\xc3\xa9", "iso", out, sizeof(out)); assert(!strcmp(out, "SLUS_1.iso"));
	cdvdRipFileName("SLUS_203.27", "Aggressive Inline", "iso", out, 20); assert(strlen(out) == 19 && !strcmp(out + 15, ".iso"));

	/* PS1: a data track and two audio tracks */
	{
		unsigned char toc[1024], hdr[0x410], raw[2352], in[2340];
		CdvdRipTrack t[99];
		uint32_t lead = 0;
		char cue[512];
		int n;
		memset(toc, 0, sizeof(toc));
		/* A0 first track 1, A1 last track 3, A2 lead-out 30:00:00 */
		toc[0] = 0x41; toc[2] = 0xA0; toc[7] = 0x01; toc[8] = 0x20;
		toc[10] = 0x01; toc[12] = 0xA1; toc[17] = 0x03;
		toc[20] = 0x01; toc[22] = 0xA2; toc[27] = 0x30;
		/* tracks out of order on purpose: found by point, not by slot */
		toc[30] = 0x01; toc[32] = 0x03; toc[37] = 0x25; toc[38] = 0x00; toc[39] = 0x10; /* 25:00:10 */
		toc[40] = 0x41; toc[42] = 0x01; toc[37 + 10] = 0x00; toc[48] = 0x02; toc[49] = 0x00; /* 00:02:00 = LBA 0 */
		toc[50] = 0x01; toc[52] = 0x02; toc[57] = 0x20; toc[58] = 0x14; toc[59] = 0x74; /* 20:14:74 */
		n = cdvdRipTocParse(toc, t, &lead);
		assert(n == 3 && lead == 30 * 4500 - 150);
		assert(!t[0].audio && t[0].lba == 0 && t[1].audio && t[1].lba == (20 * 60 + 14) * 75 + 74 - 150 &&
		       t[2].audio && t[2].lba == 25 * 4500 + 10 - 150);
		assert(cdvdRipCueSheet("SLUS_007.52.Thrill Kill.bin", t, n, cue, sizeof(cue)) > 0);
		assert(!strcmp(cue, "FILE \"SLUS_007.52.Thrill Kill.bin\" BINARY\r\n"
		                    "  TRACK 01 MODE2/2352\r\n    INDEX 01 00:00:00\r\n"
		                    "  TRACK 02 AUDIO\r\n    INDEX 01 20:12:74\r\n"
		                    "  TRACK 03 AUDIO\r\n    INDEX 01 24:58:10\r\n"));
		assert(cdvdRipCueSheet("x.bin", t, n, cue, 40) == -1);
		cdvdRipVcdHeader(toc, lead, hdr);
		assert(!memcmp(hdr, toc, 1024) && hdr[0x408] == (lead & 0xff) && hdr[0x409] == (lead >> 8 & 0xff) &&
		       !memcmp(hdr + 0x408, hdr + 0x40C, 4) && hdr[0x400] == 0);
		/* a missing track, a bad lead-out or non-BCD time is refused */
		toc[42] = 0x00; assert(cdvdRipTocParse(toc, t, &lead) == 0); toc[42] = 0x01;
		toc[27] = 0x00; assert(cdvdRipTocParse(toc, t, &lead) == 0); toc[27] = 0x30;
		toc[58] = 0x1A; assert(cdvdRipTocParse(toc, t, &lead) == 0); toc[58] = 0x14;
		assert(cdvdRipTocParse(toc, t, &lead) == 3);
		memset(in, 0x5a, sizeof(in));
		cdvdRipRawSector(in, raw);
		assert(raw[0] == 0 && raw[1] == 0xff && raw[10] == 0xff && raw[11] == 0 && raw[12] == 0x5a && raw[2351] == 0x5a);
	}

	cdvdRipProgressText(0, 4370ull << 20, 0, out, sizeof(out)); assert(!strcmp(out, "0 of 4,370 MB"));
	cdvdRipProgressText(52ull << 20, 4370ull << 20, 10000, out, sizeof(out));
	assert(!strcmp(out, "52 of 4,370 MB  5.2 MB/s  13:50 left"));
	cdvdRipProgressText(10ull << 20, 4370ull << 20, 10000, out, sizeof(out));
	assert(!strcmp(out, "10 of 4,370 MB  1.0 MB/s  1:12:40 left"));
	{
		/* Exercise a DVD9 across physically noncontiguous APA extents. */
		CdvdHdlExtent parts[] = {{0x800000, 0x400000}, {0x400000, 0x400000}, {0x1000000, 0x400000}};
		uint32_t first = (parts[0].sectors - CDVD_HDL_MAIN_SKIP) / 4;
		uint32_t second = (parts[1].sectors - CDVD_HDL_SUB_SKIP) / 4;
		uint32_t total = first + second + 5;
		assert(cdvdHdlValidId("SLUS_203.27") && !cdvdHdlValidId("SLUS_2,3.27"));
		assert(cdvdHdlHeader(pvd, "Game title", "SLUS_203.27", 1, first + 16, total, parts, 3) == 0);
		assert(le32(pvd) == 0xdeadfeed && !strcmp((char *)pvd + 8, "Game title"));
		assert(!strcmp((char *)pvd + 0xac, "SLUS_203.27"));
		assert(le32(pvd + 0xe8) == first + 16 && le32(pvd + 0xec) == 0x14 && le32(pvd + 0xf0) == 3);
		assert(le32(pvd + 0xf4) == 0 && le32(pvd + 0xf8) == 0x802000 && le32(pvd + 0xfc) == first * 2048);
		assert(le32(pvd + 0x100) == first && le32(pvd + 0x104) == 0x400800 && le32(pvd + 0x108) == second * 2048);
		assert(le32(pvd + 0x10c) == first + second && le32(pvd + 0x110) == 0x1000800 && le32(pvd + 0x114) == 5 * 2048);
		assert(cdvdHdlHeader(pvd, "Game title", "SLUS_203.27", 1, first + 16, total, parts, 2) < 0);
		assert(cdvdHdlHeader(pvd, "Game title", "SLUS_203.27", 0, 0, 100, parts, 1) == 0);
		assert(le32(pvd + 0xec) == 0x12 && le32(pvd + 0xfc) == 100 * 2048);
	}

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
