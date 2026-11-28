//--------------------------------------------------------------
//File name:   mc_image.c
//Whole-card dump and restore of a real memory card, as pure logic over
//McImgCardOps (include/mc_image.h). The PS2 side is src/mc_image_rpc.c, the
//menus src/dash_card_image.c.
//
//Restore order, so a bad file or a wrong card never costs data:
//  1. mcImgRestoreCheck: the card is a PS2 card of exactly the image's size;
//  2. mcImgRestoreScan: the image reads to its end, nothing on the card touched;
//  3. mcImgRestorePs2: drop the driver cache, then erase, write and read back
//     each 16-page block, stopping at the first block that does not match.
//Flow after bucanero's Apollo Save Tool for PS2 (apollo-ps2 v1.5.0); new code.
//--------------------------------------------------------------
#include <string.h>

#include "mc_image.h"
#include "mc_sha256.h"

#define SB_MAGIC "Sony PS2 Memory Card Format "

const char *mcImgError(int err)
{
	switch (err) {
		case MCI_OK:
			return "OK";
		case MCI_ERR_NOCARD:
			return "No memory card of the right kind in that slot";
		case MCI_ERR_UNFORMATTED:
			return "The memory card is not formatted, or cannot be read";
		case MCI_ERR_UNSUPPORTED:
			return "This memory card's layout is not supported (needs 512-byte pages, 16-page blocks)";
		case MCI_ERR_FILE:
			return "The image file could not be read or written";
		case MCI_ERR_BADIMAGE:
			return "The file is not a formatted PS2 memory card image";
		case MCI_ERR_SIZE:
			return "The image is not the size of this memory card";
		case MCI_ERR_READ:
			return "Memory card read error";
		case MCI_ERR_ERASE:
			return "Memory card erase error";
		case MCI_ERR_WRITE:
			return "Memory card write error";
		case MCI_ERR_VERIFY:
			return "The card did not read back what was written (bad block?)";
		case MCI_ERR_PS1HEADER:
			return "The PS1 card's first frame is not a card header; it was not copied";
		default:
			return "Unknown error";
	}
}

static uint32_t le16(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return le16(p) | (le16(p + 2) << 16);
}

int mcImgSuperblockPages(const uint8_t sb[MCI_PAGE], uint32_t *pages)
{
	uint32_t page_len, per_cluster, per_block, clusters;
	uint64_t total;

	if (memcmp(sb, SB_MAGIC, strlen(SB_MAGIC)) != 0)
		return MCI_ERR_BADIMAGE;
	page_len = le16(sb + 0x28);
	per_cluster = le16(sb + 0x2A);
	per_block = le16(sb + 0x2C);
	clusters = le32(sb + 0x30);
	if (page_len != MCI_PAGE || per_block != MCI_BLOCK_PAGES || per_cluster == 0)
		return MCI_ERR_UNSUPPORTED;
	total = (uint64_t)clusters * per_cluster;
	if (total == 0 || total > MCI_MAX_PAGES || total % MCI_BLOCK_PAGES != 0)
		return MCI_ERR_UNSUPPORTED;
	*pages = (uint32_t)total;
	return MCI_OK;
}

int mcImgPlanFor(const uint8_t first_page[MCI_PAGE], uint64_t size, McImgPlan *plan)
{
	uint32_t pages;
	int r = mcImgSuperblockPages(first_page, &pages);

	if (r != MCI_OK)
		return r;
	if (size == (uint64_t)pages * MCI_PAGE)
		plan->has_spare = 0;
	else if (size == (uint64_t)pages * (MCI_PAGE + MCI_SPARE))
		plan->has_spare = 1;
	else
		return MCI_ERR_SIZE;
	plan->pages = pages;
	plan->size = size;
	return MCI_OK;
}

static void progress(McImgProgress fn, void *ctx, uint32_t done, uint32_t total)
{
	if (fn != NULL)
		fn(ctx, done, total);
}

int mcImgDumpPs2(const McImgCardOps *ops, int unit, McImgSpareFn spare, McImgSink sink, void *sink_ctx,
                 McImgProgress prog, void *prog_ctx, McImgDumpResult *result)
{
	static uint8_t in[MCI_BLOCK], out[MCI_BLOCK_PAGES * (MCI_PAGE + MCI_SPARE)];
	McImgCard card;
	McSha256 sha;
	uint32_t blocks, b, i, used;
	int r;

	memset(result, 0, sizeof(*result));
	r = ops->spec(ops->ctx, unit, &card);
	if (r != MCI_OK)
		return r;
	if (card.type != MCI_TYPE_PS2)
		return MCI_ERR_NOCARD;
	if (card.pages == 0 || card.pages > MCI_MAX_PAGES || card.pages % MCI_BLOCK_PAGES != 0)
		return MCI_ERR_UNSUPPORTED;

	mcSha256Init(&sha);
	blocks = card.pages / MCI_BLOCK_PAGES;
	for (b = 0; b < blocks; b++) {
		if (ops->read(ops->ctx, unit, b * MCI_BLOCK_PAGES, MCI_BLOCK_PAGES, in, &result->ecc_errors) != 0)
			return MCI_ERR_READ;
		used = 0;
		for (i = 0; i < MCI_BLOCK_PAGES; i++) {
			memcpy(out + used, in + i * MCI_PAGE, MCI_PAGE);
			used += MCI_PAGE;
			if (spare != NULL) {
				spare(in + i * MCI_PAGE, out + used);
				used += MCI_SPARE;
			}
		}
		if (sink(sink_ctx, out, used) != 0)
			return MCI_ERR_FILE;
		mcSha256Update(&sha, out, used);
		result->bytes += used;
		progress(prog, prog_ctx, b + 1, blocks);
	}
	mcSha256Final(&sha, result->sha256);
	return MCI_OK;
}

int mcImgDumpPs1(const McImgCardOps *ops, int unit, McImgSink sink, void *sink_ctx, McImgProgress prog,
                 void *prog_ctx, McImgDumpResult *result)
{
	static uint8_t buf[MCI_PS1_PER_CALL * MCI_PS1_FRAME];
	McImgCard card;
	McSha256 sha;
	uint32_t frame;
	int r;

	memset(result, 0, sizeof(*result));
	r = ops->spec(ops->ctx, unit, &card);
	if (r != MCI_OK)
		return r;
	if (card.type != MCI_TYPE_PS1 && card.type != MCI_TYPE_PDA)
		return MCI_ERR_NOCARD;

	mcSha256Init(&sha);
	for (frame = 0; frame < MCI_PS1_FRAMES; frame += MCI_PS1_PER_CALL) {
		if (ops->read(ops->ctx, unit, frame, MCI_PS1_PER_CALL, buf, &result->ecc_errors) != 0)
			return MCI_ERR_READ;
		/* mcman maps frames through the card's broken-sector table, which it
		 * only loads when it detects a formatted PS1 card; without it frame 0
		 * comes back as a replacement frame. A formatted card starts "MC". */
		if (frame == 0 && (buf[0] != 'M' || buf[1] != 'C'))
			return MCI_ERR_PS1HEADER;
		if (sink(sink_ctx, buf, sizeof(buf)) != 0)
			return MCI_ERR_FILE;
		mcSha256Update(&sha, buf, sizeof(buf));
		result->bytes += sizeof(buf);
		progress(prog, prog_ctx, frame / MCI_PS1_PER_CALL + 1, MCI_PS1_FRAMES / MCI_PS1_PER_CALL);
	}
	mcSha256Final(&sha, result->sha256);
	return MCI_OK;
}

int mcImgRestoreCheck(const McImgCardOps *ops, int unit, const uint8_t first_page[MCI_PAGE], uint64_t image_size,
                      McImgPlan *plan)
{
	McImgCard card;
	int r = ops->spec(ops->ctx, unit, &card);

	if (r != MCI_OK)
		return r;
	if (card.type != MCI_TYPE_PS2)
		return MCI_ERR_NOCARD;
	r = mcImgPlanFor(first_page, image_size, plan);
	if (r != MCI_OK)
		return r;
	if (plan->pages != card.pages)
		return MCI_ERR_SIZE;
	return MCI_OK;
}

static uint32_t planStride(const McImgPlan *plan)
{
	return plan->has_spare ? MCI_PAGE + MCI_SPARE : MCI_PAGE;
}

int mcImgRestoreScan(const McImgPlan *plan, McImgSource source, void *source_ctx, McImgProgress prog,
                     void *prog_ctx)
{
	static uint8_t buf[MCI_BLOCK_PAGES * (MCI_PAGE + MCI_SPARE)];
	uint32_t blocks = plan->pages / MCI_BLOCK_PAGES, b, len = planStride(plan) * MCI_BLOCK_PAGES;

	for (b = 0; b < blocks; b++) {
		if (source(source_ctx, buf, len) != 0)
			return MCI_ERR_FILE;
		progress(prog, prog_ctx, b + 1, blocks);
	}
	return MCI_OK;
}

int mcImgRestorePs2(const McImgCardOps *ops, int unit, const McImgPlan *plan, McImgSource source,
                    void *source_ctx, McImgProgress prog, void *prog_ctx)
{
	static uint8_t raw[MCI_BLOCK_PAGES * (MCI_PAGE + MCI_SPARE)], data[MCI_BLOCK], back[MCI_BLOCK];
	uint32_t blocks = plan->pages / MCI_BLOCK_PAGES, b, i, stride = planStride(plan), ecc;

	/* Once, before anything is written: afterwards it would erase the result. */
	if (ops->invalidate(ops->ctx, unit) < 0)
		return MCI_ERR_ERASE;

	for (b = 0; b < blocks; b++) {
		if (source(source_ctx, raw, stride * MCI_BLOCK_PAGES) != 0)
			return MCI_ERR_FILE;
		for (i = 0; i < MCI_BLOCK_PAGES; i++)
			memcpy(data + i * MCI_PAGE, raw + i * stride, MCI_PAGE);
		if (ops->write_block(ops->ctx, unit, b, data) != 0)
			return MCI_ERR_WRITE;
		ecc = 0;
		if (ops->read(ops->ctx, unit, b * MCI_BLOCK_PAGES, MCI_BLOCK_PAGES, back, &ecc) != 0 || ecc != 0 ||
		    memcmp(back, data, MCI_BLOCK) != 0)
			return MCI_ERR_VERIFY;
		progress(prog, prog_ctx, b + 1, blocks);
	}
	return MCI_OK;
}
