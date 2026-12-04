"""Partition dates: list, plan and header rewrite for PP.* partitions.

src/hdd_part_dates.c runs on the host against an in-memory APA chain. Checks
that only main PP.* partitions are listed (newest first), that planned times
keep the chosen order with the fewest rows changed, that only the creation
time and checksum change in a rewritten header, and that a header which no
longer matches is refused. Also the gather/move helpers behind the screen.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]

code = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "hdd_format.h"

#define SECTORS 0x200000u
static unsigned char *disk;
static int reads;
static int rd(void *ctx, uint32_t lba, void *s){ (void)ctx; assert(lba < SECTORS); reads++; memcpy(s, disk + (size_t)lba * 512, 512); return 0; }
static uint32_t g32(const unsigned char *b){ return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }
static void p32(unsigned char *b, uint32_t v){ b[0]=v; b[1]=v>>8; b[2]=v>>16; b[3]=v>>24; }
static void sum(unsigned char *b){ uint32_t s = 0; for (int i = 4; i < 1024; i += 4) s += g32(b + i); p32(b, s); }
static unsigned char *hdr(uint32_t lba){ return disk + (size_t)lba * 512; }
static void mk(uint32_t lba, uint32_t next, uint32_t prev, const char *id, int type, int sub, int64_t when)
{
	unsigned char *b = hdr(lba);
	memset(b, 0, 1024);
	p32(b + 4, 0x00415041); p32(b + 8, next); p32(b + 12, prev);
	strncpy((char *)b + 16, id, 32);
	p32(b + 64, lba); p32(b + 68, 0x40000);
	b[72] = type & 0xff; b[73] = type >> 8; b[74] = sub;
	if (when >= 0) hddPartTimeSet(b + 80, when); else memset(b + 80, 0xff, 8);
	b[600] = 0x5a; /* something in sector 1 that the checksum covers */
	sum(b);
}

int main(void)
{
	unsigned char t[8], sector[512], before[1024];
	HddPartDate list[16], tmp[16];
	int64_t want[16], s;
	int n, k, i;

	/* calendar round trip, leap days and the year field */
	for (s = 0; s < 4102444800LL; s += 86399 * 7 + 13) { hddPartTimeSet(t, s); assert(hddPartTimeSeconds(t) == s); }
	hddPartTimeSet(t, 951782400LL); assert(t[4] == 29 && t[5] == 2 && (t[6] | t[7] << 8) == 2000);
	memset(t, 0, 8); assert(hddPartTimeSeconds(t) == -1);

	disk = calloc(SECTORS, 512); assert(disk);
	const int64_t T = 1764700000LL;
	mk(0x000000, 0x040000, 0x1c0000, "__mbr", 1, 0, T - 900);
	mk(0x040000, 0x080000, 0x000000, "PP.APP_A", 0x100, 0, T - 300);
	mk(0x080000, 0x0c0000, 0x040000, "__common", 0x100, 0, T - 50);
	mk(0x0c0000, 0x100000, 0x080000, "PP.APP_B", 0x100, 0, T - 100);
	mk(0x100000, 0x140000, 0x0c0000, "", 0x100, 1, T);           /* sub-partition of B */
	mk(0x140000, 0x180000, 0x100000, "PP.APP_C", 0x100, 0, T - 200);
	mk(0x180000, 0x1c0000, 0x140000, "", 0, 0, T);               /* free space */
	mk(0x1c0000, 0x000000, 0x180000, "PP.APP_D", 0x100, 0, -1);  /* unreadable time */

	n = hddPartDatesList(rd, NULL, SECTORS, list, 16);
	assert(n == 4);
	assert(!strcmp(list[0].name, "PP.APP_B") && !strcmp(list[1].name, "PP.APP_C") &&
	       !strcmp(list[2].name, "PP.APP_A") && !strcmp(list[3].name, "PP.APP_D") && list[3].seconds == -1);
	assert(hddPartDatesList(rd, NULL, SECTORS, list, 3) == -E2BIG);
	n = hddPartDatesList(rd, NULL, SECTORS, list, 16);

	/* already ordered except the unreadable bottom row: every row above it changes */
	k = hddPartDatesPlan(list, n, T, want);
	assert(k == 4 && want[0] > want[1] && want[1] > want[2] && want[2] > want[3]);
	/* a fully ordered list changes nothing */
	list[3].seconds = T - 400;
	assert(hddPartDatesPlan(list, n, T, want) == 0);
	/* move A to the top: only A gets a new time, newer than B */
	HddPartDate order[4] = {list[2], list[0], list[1], list[3]};
	k = hddPartDatesPlan(order, 4, T, want);
	assert(k == 1 && want[0] == T && want[1] == order[1].seconds && want[3] == order[3].seconds);
	/* move B to the bottom: B, C and A above... B must become oldest; rows above get new times */
	HddPartDate order2[4] = {list[1], list[2], list[3], list[0]};
	k = hddPartDatesPlan(order2, 4, T, want);
	assert(k == 3 && want[0] == T + 2 && want[1] == T + 1 && want[2] == T && want[3] == order2[3].seconds);
	/* a clock behind the drive still produces newer times than the kept rows */
	k = hddPartDatesPlan(order, 4, T - 1000, want);
	assert(k == 1 && want[0] == order[1].seconds + 1);

	/* header rewrite: only bytes 0-3 (checksum) and 80-87 (time) change */
	memcpy(before, hdr(0x040000), 1024);
	assert(hddPartDateSector(before, &order[0], T + 5, sector) == 1);
	for (i = 0; i < 512; i++) if (i > 3 && (i < 80 || i > 87)) assert(sector[i] == before[i]);
	{ unsigned char after[1024]; memcpy(after, sector, 512); memcpy(after + 512, before + 512, 512);
	  uint32_t s2 = 0; for (i = 4; i < 1024; i += 4) s2 += g32(after + i); assert(s2 == g32(after));
	  assert(hddPartTimeSeconds(after + 80) == T + 5);
	  assert(hddPartDateSector(after, &order[0], T + 5, sector) == 0);
	  assert(hddPartDateSector(after, &order[0], T + 6, sector) == -ESTALE); }
	assert(hddPartDateSector(before, &order[0], order[0].seconds, sector) == 0);
	assert(hddPartDateSector(before, &order[0], INT64_C(253402300800), sector) == -EINVAL);
	/* refused: renamed since listing, not PP., sub-partition, damaged checksum, moved */
	{ HddPartDate other = order[0]; strcpy(other.name, "PP.APP_X"); assert(hddPartDateSector(before, &other, T, sector) == -ESTALE); }
	{ HddPartDate sys = {"__common", 0x080000, 0}; assert(hddPartDateSector(hdr(0x080000), &sys, T, sector) == -EPERM); }
	{ HddPartDate sub = {"", 0x100000, 0}; assert(hddPartDateSector(hdr(0x100000), &sub, T, sector) == -EPERM); }
	{ unsigned char bad[1024]; memcpy(bad, before, 1024); bad[700] ^= 1; assert(hddPartDateSector(bad, &order[0], T, sector) == -EIO); }
	{ HddPartDate moved = order[0]; moved.lba = 0x0c0000; assert(hddPartDateSector(before, &moved, T, sector) < 0); }

	/* a broken chain stops the listing */
	p32(hdr(0x0c0000) + 8, 0x040000); sum(hdr(0x0c0000));
	assert(hddPartDatesList(rd, NULL, SECTORS, list, 16) == -EIO);

	/* gather marked rows (1 and 3) at the cursor (row 0), then move the block */
	HddPartDate rows[5]; unsigned char held[5] = {0, 1, 0, 1, 0};
	for (i = 0; i < 5; i++) { memset(&rows[i], 0, sizeof(rows[i])); rows[i].name[0] = 'a' + i; }
	k = hddPartDatesGather(rows, held, 5, 0, tmp);
	assert(k == 0 && rows[0].name[0] == 'b' && rows[1].name[0] == 'd' && rows[2].name[0] == 'a' && rows[3].name[0] == 'c' && rows[4].name[0] == 'e');
	k = hddPartDatesMove(rows, 5, k, 2, 1);
	assert(k == 1 && rows[0].name[0] == 'a' && rows[1].name[0] == 'b' && rows[2].name[0] == 'd');
	k = hddPartDatesMove(rows, 5, 3, 2, 1); assert(k == 3); /* already at the bottom */
	k = hddPartDatesMove(rows, 5, 0, 1, -1); assert(k == 0); /* already at the top */
	/* cursor below the marks: the block lands where the cursor's row was */
	for (i = 0; i < 5; i++) rows[i].name[0] = 'a' + i;
	unsigned char held2[5] = {1, 0, 0, 0, 0};
	k = hddPartDatesGather(rows, held2, 5, 4, tmp);
	assert(k == 3 && rows[3].name[0] == 'a' && rows[4].name[0] == 'e' && rows[0].name[0] == 'b');

	puts("PASS: partition dates list main PP.* only, plan the fewest new times for the chosen order, rewrite only the time and checksum, refuse stale or other headers");
	free(disk);
	return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='hdd-part-dates-') as folder:
    p = Path(folder)
    (p / 'test.c').write_text(code)
    cc = shutil.which('gcc') or shutil.which('cc')
    if not cc:
        raise SystemExit('Host C compiler required')
    subprocess.run([cc, '-std=gnu99', '-Wall', '-Werror', '-fsanitize=address,undefined', '-I', str(root / 'include'),
                    str(p / 'test.c'), str(root / 'src/hdd_part_dates.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True, timeout=60)
