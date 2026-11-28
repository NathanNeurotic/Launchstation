/* Host test for src/mc_image.c: a fake memory card behind McImgCardOps, driven
 * through dump, check, scan and restore with injected failures. Built with
 * ASan/UBSan by tests/test_mc_image.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mc_image.h"
#include "mc_sha256.h"

#define FAIL(...) do { fprintf(stderr, "FAIL line %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
#define EXPECT(cond) do { if (!(cond)) FAIL("%s", #cond); } while (0)

typedef struct {
	int type;
	uint32_t pages;
	int spec_fails;
	uint8_t *mem;            /* pages * 512, or 1024 * 128 for PS1 */
	uint32_t ecc_page;       /* page that reports an ECC error, or ~0 */
	uint32_t read_fail_at;   /* first page/frame whose read fails, or ~0 */
	uint32_t write_fail_at;  /* block whose write fails, or ~0 */
	uint32_t corrupt_block;  /* block whose write silently stores a bad byte, or ~0 */
	int writes, invalidates, reads;
	int written_after_invalidate_ok;
} Fake;

static int fakeSpec(void *ctx, int unit, McImgCard *card)
{
	Fake *f = ctx;

	(void)unit;
	if (f->spec_fails)
		return MCI_ERR_NOCARD;
	card->type = f->type;
	card->pages = f->pages;
	return MCI_OK;
}

static int fakeRead(void *ctx, int unit, uint32_t first, uint32_t count, uint8_t *buf, uint32_t *ecc)
{
	Fake *f = ctx;
	uint32_t i, unit_size = f->type == MCI_TYPE_PS2 ? MCI_PAGE : MCI_PS1_FRAME;

	(void)unit;
	f->reads++;
	for (i = 0; i < count; i++) {
		if (f->read_fail_at != ~0u && first + i >= f->read_fail_at)
			return -1;
		if (f->ecc_page == first + i)
			(*ecc)++;
		memcpy(buf + i * unit_size, f->mem + (size_t)(first + i) * unit_size, unit_size);
	}
	return 0;
}

static int fakeWrite(void *ctx, int unit, uint32_t block, const uint8_t *buf)
{
	Fake *f = ctx;

	(void)unit;
	if (f->invalidates == 0)
		f->written_after_invalidate_ok = 0;
	if (f->write_fail_at == block)
		return -1;
	memcpy(f->mem + (size_t)block * MCI_BLOCK, buf, MCI_BLOCK);
	if (f->corrupt_block == block)
		f->mem[(size_t)block * MCI_BLOCK + 7] ^= 0x40;
	f->writes++;
	return 0;
}

static int fakeInvalidate(void *ctx, int unit)
{
	Fake *f = ctx;

	(void)unit;
	f->invalidates++;
	return 0;
}

static McImgCardOps opsFor(Fake *f)
{
	McImgCardOps o = {f, fakeSpec, fakeRead, fakeWrite, fakeInvalidate};

	return o;
}

static void fakeInit(Fake *f, int type, uint32_t pages)
{
	size_t bytes = type == MCI_TYPE_PS2 ? (size_t)pages * MCI_PAGE : MCI_PS1_SIZE;

	memset(f, 0, sizeof(*f));
	f->type = type;
	f->pages = pages;
	f->mem = calloc(1, bytes);
	f->ecc_page = f->read_fail_at = f->write_fail_at = f->corrupt_block = ~0u;
	f->written_after_invalidate_ok = 1;
	EXPECT(f->mem != NULL);
}

/* A formatted-looking image: the real superblock fields, then a pattern */
static void makeImage(uint8_t *mem, uint32_t pages, uint32_t seed)
{
	size_t n = (size_t)pages * MCI_PAGE, i;
	uint32_t x = seed;
	uint32_t clusters = pages / 2;

	for (i = 0; i < n; i++) {
		x = x * 1664525u + 1013904223u;
		mem[i] = (uint8_t)(x >> 24);
	}
	memset(mem, 0, MCI_PAGE);
	memcpy(mem, "Sony PS2 Memory Card Format ", 28);
	mem[0x28] = MCI_PAGE & 0xff;
	mem[0x29] = MCI_PAGE >> 8;
	mem[0x2A] = 2;
	mem[0x2B] = 0;
	mem[0x2C] = MCI_BLOCK_PAGES;
	mem[0x2D] = 0;
	mem[0x30] = (uint8_t)clusters;
	mem[0x31] = (uint8_t)(clusters >> 8);
	mem[0x32] = (uint8_t)(clusters >> 16);
	mem[0x33] = (uint8_t)(clusters >> 24);
}

typedef struct {
	uint8_t *buf;
	size_t len, cap, fail_after;
} Sink;

static int sinkWrite(void *ctx, const uint8_t *buf, uint32_t len)
{
	Sink *s = ctx;

	if (s->len + len > s->fail_after)
		return -1;
	if (s->len + len > s->cap) {
		s->cap = (s->len + len) * 2;
		s->buf = realloc(s->buf, s->cap);
		EXPECT(s->buf != NULL);
	}
	memcpy(s->buf + s->len, buf, len);
	s->len += len;
	return 0;
}

typedef struct {
	const uint8_t *buf;
	size_t len, pos;
} Source;

static int sourceRead(void *ctx, uint8_t *buf, uint32_t len)
{
	Source *s = ctx;

	if (s->pos + len > s->len)
		return -1;
	memcpy(buf, s->buf + s->pos, len);
	s->pos += len;
	return 0;
}

static void spareStub(const uint8_t page[MCI_PAGE], uint8_t spare[MCI_SPARE])
{
	int i;

	for (i = 0; i < MCI_SPARE; i++)
		spare[i] = (uint8_t)(page[i] ^ (0xA0 + i));
}

static int lastProgress;

static void progressCount(void *ctx, uint32_t done, uint32_t total)
{
	(void)ctx;
	EXPECT(done <= total);
	lastProgress = (int)done;
}

static void sha(const uint8_t *p, size_t n, uint8_t out[32])
{
	McSha256 s;

	mcSha256Init(&s);
	mcSha256Update(&s, p, n);
	mcSha256Final(&s, out);
}

static void testSuperblock(void)
{
	static uint8_t img[MCI_PAGE * 32];
	uint32_t pages = 0;

	makeImage(img, 32, 1);
	EXPECT(mcImgSuperblockPages(img, &pages) == MCI_OK && pages == 32);
	img[0] ^= 1;
	EXPECT(mcImgSuperblockPages(img, &pages) == MCI_ERR_BADIMAGE);
	img[0] ^= 1;
	img[0x28] = 0; /* 256-byte pages */
	img[0x29] = 1;
	EXPECT(mcImgSuperblockPages(img, &pages) == MCI_ERR_UNSUPPORTED);
	makeImage(img, 32, 1);
	img[0x2C] = 8; /* 8-page blocks */
	EXPECT(mcImgSuperblockPages(img, &pages) == MCI_ERR_UNSUPPORTED);
	makeImage(img, 32, 1);
	img[0x30] = 0xff; /* 4 billion clusters: no overflow into a small size */
	img[0x31] = img[0x32] = img[0x33] = 0xff;
	EXPECT(mcImgSuperblockPages(img, &pages) == MCI_ERR_UNSUPPORTED);
	makeImage(img, 32, 1);
	img[0x30] = 0; /* no clusters */
	img[0x31] = img[0x32] = img[0x33] = 0;
	EXPECT(mcImgSuperblockPages(img, &pages) == MCI_ERR_UNSUPPORTED);
	makeImage(img, 32, 1);
	img[0x30] = 3; /* 3 clusters = 6 pages, not a whole block */
	img[0x31] = 0;
	EXPECT(mcImgSuperblockPages(img, &pages) == MCI_ERR_UNSUPPORTED);
}

static void testDumpPs2(void)
{
	const uint32_t pages = 16384; /* 8 MB */
	Fake f;
	McImgCardOps ops;
	McImgDumpResult r;
	Sink s;
	uint8_t want[32];
	uint32_t p;
	int rc;

	fakeInit(&f, MCI_TYPE_PS2, pages);
	makeImage(f.mem, pages, 7);
	ops = opsFor(&f);

	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	rc = mcImgDumpPs2(&ops, 0, NULL, sinkWrite, &s, progressCount, NULL, &r);
	EXPECT(rc == MCI_OK);
	EXPECT(s.len == (size_t)pages * MCI_PAGE && memcmp(s.buf, f.mem, s.len) == 0);
	sha(f.mem, s.len, want);
	EXPECT(memcmp(want, r.sha256, 32) == 0 && r.bytes == s.len && r.ecc_errors == 0);
	EXPECT(lastProgress == (int)(pages / MCI_BLOCK_PAGES));
	free(s.buf);

	/* with spare bytes: page, spare, page, spare... */
	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	rc = mcImgDumpPs2(&ops, 0, spareStub, sinkWrite, &s, NULL, NULL, &r);
	EXPECT(rc == MCI_OK && s.len == (size_t)pages * (MCI_PAGE + MCI_SPARE));
	for (p = 0; p < pages; p += 997) {
		uint8_t sp[MCI_SPARE];
		const uint8_t *at = s.buf + (size_t)p * (MCI_PAGE + MCI_SPARE);

		EXPECT(memcmp(at, f.mem + (size_t)p * MCI_PAGE, MCI_PAGE) == 0);
		spareStub(at, sp);
		EXPECT(memcmp(at + MCI_PAGE, sp, MCI_SPARE) == 0);
	}
	sha(s.buf, s.len, want);
	EXPECT(memcmp(want, r.sha256, 32) == 0);
	free(s.buf);

	/* uncorrectable ECC on one page: kept as the card holds it, counted */
	f.ecc_page = 4321;
	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	rc = mcImgDumpPs2(&ops, 0, NULL, sinkWrite, &s, NULL, NULL, &r);
	EXPECT(rc == MCI_OK && r.ecc_errors == 1 && memcmp(s.buf, f.mem, s.len) == 0);
	free(s.buf);
	f.ecc_page = ~0u;

	/* a read error stops the dump */
	f.read_fail_at = 5000;
	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	EXPECT(mcImgDumpPs2(&ops, 0, NULL, sinkWrite, &s, NULL, NULL, &r) == MCI_ERR_READ);
	free(s.buf);
	f.read_fail_at = ~0u;

	/* a full or failing destination stops it */
	memset(&s, 0, sizeof(s));
	s.fail_after = 100000;
	EXPECT(mcImgDumpPs2(&ops, 0, NULL, sinkWrite, &s, NULL, NULL, &r) == MCI_ERR_FILE);
	free(s.buf);

	/* wrong card type, no card, odd geometry */
	f.type = MCI_TYPE_PS1;
	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	EXPECT(mcImgDumpPs2(&ops, 0, NULL, sinkWrite, &s, NULL, NULL, &r) == MCI_ERR_NOCARD && s.len == 0);
	f.type = MCI_TYPE_PS2;
	f.spec_fails = 1;
	EXPECT(mcImgDumpPs2(&ops, 0, NULL, sinkWrite, &s, NULL, NULL, &r) == MCI_ERR_NOCARD && s.len == 0);
	f.spec_fails = 0;
	f.pages = 100; /* not a multiple of a block */
	EXPECT(mcImgDumpPs2(&ops, 0, NULL, sinkWrite, &s, NULL, NULL, &r) == MCI_ERR_UNSUPPORTED && s.len == 0);
	free(f.mem);
}

static void testDumpPs1(void)
{
	Fake f;
	McImgCardOps ops;
	McImgDumpResult r;
	Sink s;
	uint32_t i;
	uint8_t want[32];

	fakeInit(&f, MCI_TYPE_PS1, MCI_PS1_FRAMES);
	for (i = 0; i < MCI_PS1_SIZE; i++)
		f.mem[i] = (uint8_t)(i * 31 + 5);
	f.mem[0] = 'M';
	f.mem[1] = 'C';
	ops = opsFor(&f);

	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	EXPECT(mcImgDumpPs1(&ops, 1, sinkWrite, &s, progressCount, NULL, &r) == MCI_OK);
	EXPECT(s.len == MCI_PS1_SIZE && memcmp(s.buf, f.mem, s.len) == 0 && lastProgress == 16);
	sha(f.mem, s.len, want);
	EXPECT(memcmp(want, r.sha256, 32) == 0);
	free(s.buf);

	f.type = MCI_TYPE_PDA; /* PocketStation cards share the format */
	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	EXPECT(mcImgDumpPs1(&ops, 1, sinkWrite, &s, NULL, NULL, &r) == MCI_OK);
	free(s.buf);
	f.type = MCI_TYPE_PS1;

	/* frame 0 not "MC": mcman did not load the bad-sector table; copy nothing */
	f.mem[0] = 'X';
	memset(&s, 0, sizeof(s));
	s.fail_after = (size_t)-1;
	EXPECT(mcImgDumpPs1(&ops, 1, sinkWrite, &s, NULL, NULL, &r) == MCI_ERR_PS1HEADER && s.len == 0);
	free(s.buf);
	f.mem[0] = 'M';

	f.type = MCI_TYPE_PS2;
	EXPECT(mcImgDumpPs1(&ops, 1, sinkWrite, &s, NULL, NULL, &r) == MCI_ERR_NOCARD);
	free(f.mem);
}

/* All the ways a restore must be refused before the first erase */
static void testRestoreRefusals(void)
{
	const uint32_t pages = 16384;
	Fake card;
	McImgCardOps ops;
	McImgPlan plan;
	uint8_t *img = malloc((size_t)pages * (MCI_PAGE + MCI_SPARE));
	size_t raw = (size_t)pages * MCI_PAGE, withspare = (size_t)pages * (MCI_PAGE + MCI_SPARE);

	EXPECT(img != NULL);
	fakeInit(&card, MCI_TYPE_PS2, pages);
	ops = opsFor(&card);
	makeImage(img, pages, 3);

	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw, &plan) == MCI_OK && !plan.has_spare && plan.pages == pages);
	EXPECT(mcImgRestoreCheck(&ops, 0, img, withspare, &plan) == MCI_OK && plan.has_spare);
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw - 512, &plan) == MCI_ERR_SIZE);   /* truncated */
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw + 1, &plan) == MCI_ERR_SIZE);
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw * 2, &plan) == MCI_ERR_SIZE);
	img[3] ^= 0xff;
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw, &plan) == MCI_ERR_BADIMAGE);
	img[3] ^= 0xff;
	card.pages = pages * 2; /* card larger than the image */
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw, &plan) == MCI_ERR_SIZE);
	card.pages = pages / 2;
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw, &plan) == MCI_ERR_SIZE);
	card.pages = pages;
	card.type = MCI_TYPE_PS1;
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw, &plan) == MCI_ERR_NOCARD);
	card.type = MCI_TYPE_PS2;
	card.spec_fails = 1;
	EXPECT(mcImgRestoreCheck(&ops, 0, img, raw, &plan) == MCI_ERR_NOCARD);
	EXPECT(card.writes == 0 && card.invalidates == 0);
	free(img);
	free(card.mem);
}

static void testRestore(int with_spare)
{
	const uint32_t pages = 16384;
	Fake card;
	McImgCardOps ops;
	McImgPlan plan;
	size_t stride = with_spare ? MCI_PAGE + MCI_SPARE : MCI_PAGE, len = (size_t)pages * stride, p;
	uint8_t *plain = malloc((size_t)pages * MCI_PAGE), *img = malloc(len);
	Source src;

	EXPECT(plain != NULL && img != NULL);
	makeImage(plain, pages, 11);
	for (p = 0; p < pages; p++) {
		memcpy(img + p * stride, plain + p * MCI_PAGE, MCI_PAGE);
		if (with_spare)
			memset(img + p * stride + MCI_PAGE, 0x5A, MCI_SPARE);
	}

	fakeInit(&card, MCI_TYPE_PS2, pages);
	memset(card.mem, 0xFF, (size_t)pages * MCI_PAGE);
	ops = opsFor(&card);
	EXPECT(mcImgRestoreCheck(&ops, 0, img, len, &plan) == MCI_OK && plan.has_spare == with_spare);

	/* the scan reads the whole file and touches no card */
	src = (Source){img, len, 0};
	EXPECT(mcImgRestoreScan(&plan, sourceRead, &src, NULL, NULL) == MCI_OK && src.pos == len);
	EXPECT(card.writes == 0 && card.invalidates == 0);

	src = (Source){img, len, 0};
	EXPECT(mcImgRestorePs2(&ops, 0, &plan, sourceRead, &src, progressCount, NULL) == MCI_OK);
	EXPECT(src.pos == len && lastProgress == (int)(pages / MCI_BLOCK_PAGES));
	EXPECT(card.writes == (int)(pages / MCI_BLOCK_PAGES) && card.invalidates == 1 && card.written_after_invalidate_ok);
	EXPECT(memcmp(card.mem, plain, (size_t)pages * MCI_PAGE) == 0);
	free(card.mem);

	/* a file that ends early is found by the scan, with nothing written */
	fakeInit(&card, MCI_TYPE_PS2, pages);
	ops = opsFor(&card);
	src = (Source){img, len - 100, 0};
	EXPECT(mcImgRestoreScan(&plan, sourceRead, &src, NULL, NULL) == MCI_ERR_FILE);
	EXPECT(card.writes == 0 && card.invalidates == 0);

	/* a write that fails stops there: later blocks stay untouched */
	card.write_fail_at = 5;
	src = (Source){img, len, 0};
	EXPECT(mcImgRestorePs2(&ops, 0, &plan, sourceRead, &src, NULL, NULL) == MCI_ERR_WRITE);
	EXPECT(card.writes == 5 && card.mem[(size_t)6 * MCI_BLOCK] == 0);
	card.write_fail_at = ~0u;

	/* a block that reads back different is caught at that block */
	memset(card.mem, 0, (size_t)pages * MCI_PAGE);
	card.writes = 0;
	card.corrupt_block = 9;
	src = (Source){img, len, 0};
	EXPECT(mcImgRestorePs2(&ops, 0, &plan, sourceRead, &src, NULL, NULL) == MCI_ERR_VERIFY);
	EXPECT(card.writes == 10 && card.mem[(size_t)10 * MCI_BLOCK] == 0);
	card.corrupt_block = ~0u;

	/* an ECC error on the read-back is a failure too */
	card.writes = 0;
	card.ecc_page = 3 * MCI_BLOCK_PAGES + 2;
	src = (Source){img, len, 0};
	EXPECT(mcImgRestorePs2(&ops, 0, &plan, sourceRead, &src, NULL, NULL) == MCI_ERR_VERIFY && card.writes == 4);
	card.ecc_page = ~0u;

	/* the file failing mid-restore */
	src = (Source){img, len - 100, 0};
	EXPECT(mcImgRestorePs2(&ops, 0, &plan, sourceRead, &src, NULL, NULL) == MCI_ERR_FILE);
	free(card.mem);
	free(plain);
	free(img);
}

int main(void)
{
	testSuperblock();
	testDumpPs2();
	testDumpPs1();
	testRestoreRefusals();
	testRestore(0);
	testRestore(1);
	puts("mc_image host test OK");
	return 0;
}
