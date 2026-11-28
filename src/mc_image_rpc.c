//--------------------------------------------------------------
//File name:   mc_image_rpc.c
//Real memory card access for src/mc_image.c: loads mcimage.irx (iop/mcimage)
//and turns McImgCardOps calls into its RPCs (include/mcimage_rpc.h).
//Approach after bucanero's Apollo Save Tool for PS2 (apollo-ps2 v1.5.0,
//source/mc_image.c); new code.
//--------------------------------------------------------------
#include "launchelf.h"
#include "init.h"
#include "filer_shared.h"
#include "mc_unit.h"
#include "mc_image_rpc.h"
#include "mcimage_rpc.h"
#include <loadfile.h>
#include <sifrpc.h>

extern u8 mcimage_irx[];
extern int size_mcimage_irx;

static SifRpcClientData_t client __attribute__((aligned(64)));
static McImgRpcPacket packet __attribute__((aligned(64)));
static unsigned generation;
static int loaded;

static int mcimgBind(void)
{
	int ret, tries;
	unsigned gen = getIopResetGeneration();

	if (!loaded || generation != gen) {
		int id;

		memset(&client, 0, sizeof(client));
		id = SifExecModuleBuffer(mcimage_irx, size_mcimage_irx, 0, NULL, &ret);
		DPRINTF(" [MCIMAGE]: id=%d ret=%d\n", id, ret);
		if (id < 0 || ret == 1) /* 1 = MODULE_NO_RESIDENT_END */
			return -1;
		loaded = 1;
		generation = gen;
	}
	for (tries = 0; tries < 200; tries++) {
		ret = SifBindRpc(&client, MCIMG_RPC_ID, 0);
		if (ret < 0)
			return -1;
		if (client.server)
			return 0;
		DelayThread(10000);
	}
	return -1;
}

/* One command; data travels in packet.u (send/recv payload bytes after the header) */
static int mcimgCall(int command, int unit, uint32_t first, uint32_t count, uint32_t send, uint32_t recv)
{
	if (mcimgBind() < 0)
		return -1;
	packet.hdr.result = -1;
	packet.hdr.unit = unit;
	packet.hdr.first = first;
	packet.hdr.count = count;
	packet.hdr.ecc_errors = 0;
	if (SifCallRpc(&client, command, 0, &packet, sizeof(McImgRpcHeader) + send, &packet,
	               sizeof(McImgRpcHeader) + recv, NULL, NULL) < 0)
		return -1;
	return packet.hdr.result;
}

static int last_type; /* card type realSpec() saw last: sets the unit the IOP reads in */

static int realRead(void *ctx, int unit, uint32_t first, uint32_t count, uint8_t *buf, uint32_t *ecc_errors)
{
	/* PS2: count pages of 512 bytes; PS1 and PocketStation: count frames of 128 */
	uint32_t size = count * (last_type == MCI_TYPE_PS2 ? MCIMG_PAGE_SIZE : MCIMG_PS1_FRAME);
	int r;

	(void)ctx;
	if (size == 0 || size > MCIMG_BLOCK_SIZE)
		return -1;
	r = mcimgCall(MCIMG_CMD_READ, unit, first, count, 0, size);
	if (r != 0) {
		DPRINTF("mcimage: read error %d at %u (mc%d)\n", r, (unsigned)first, unit);
		return -1;
	}
	if (packet.hdr.ecc_errors) {
		DPRINTF("mcimage: %u page(s) with ECC errors at %u\n", (unsigned)packet.hdr.ecc_errors, (unsigned)first);
		if (ecc_errors != NULL)
			*ecc_errors += packet.hdr.ecc_errors;
	}
	memcpy(buf, packet.u.data, size);
	return 0;
}

static int realWriteBlock(void *ctx, int unit, uint32_t block, const uint8_t *buf)
{
	(void)ctx;
	memcpy(packet.u.data, buf, MCIMG_BLOCK_SIZE);
	return mcimgCall(MCIMG_CMD_WRITE_BLOCK, unit, block, MCIMG_BLOCK_PAGES, MCIMG_BLOCK_SIZE, 0) == 0 ? 0 : -1;
}

static int realInvalidate(void *ctx, int unit)
{
	(void)ctx;
	return mcimgCall(MCIMG_CMD_INVALIDATE, unit, 0, 0, 0, 0);
}

static int realSpec(void *ctx, int unit, McImgCard *card)
{
	int ret = sceMcResFailDetect, port = MC_UNIT_PORT(unit), slot = MC_UNIT_SLOT(unit), dummy, i;
	uint32_t pages;

	(void)ctx;
	if (unit < 0 || unit >= MC_UNITS)
		return MCI_ERR_NOCARD;
	/* mcman has to have seen the card: refresh detection the normal way (the
	 * first query after a card is detected anew may only report the change). */
	ret = filerPrepareMemoryCardRead(unit);
	if (ret != sceMcResSucceed && ret != sceMcResNoFormat)
		return MCI_ERR_NOCARD;
	for (i = 0; i < 2; i++) {
		if (mcGetInfo(port, slot, &dummy, &dummy, &dummy) == 0)
			mcSync(0, NULL, &ret);
	}

	if (mcimgCall(MCIMG_CMD_SPEC, unit, 0, 0, 0, sizeof(McImgRpcSpec)) < 0)
		return MCI_ERR_NOCARD;
	card->type = last_type = packet.u.spec.type;
	if (card->type == MCI_TYPE_PS1 || card->type == MCI_TYPE_PDA) {
		card->pages = MCI_PS1_FRAMES;
		return MCI_OK;
	}
	if (card->type != MCI_TYPE_PS2)
		return MCI_ERR_NOCARD;

	if (packet.u.spec.spec_result == 0) {
		/* Only 512-byte pages in 16-page blocks (every Sony and common 3rd party card) */
		if (packet.u.spec.pagesize != MCI_PAGE || packet.u.spec.blocksize != MCI_BLOCK_PAGES ||
		    packet.u.spec.cardsize <= 0 || (uint32_t)packet.u.spec.cardsize > MCI_MAX_PAGES ||
		    packet.u.spec.cardsize % MCI_BLOCK_PAGES != 0)
			return MCI_ERR_UNSUPPORTED;
		card->pages = (uint32_t)packet.u.spec.cardsize;
		return MCI_OK;
	}

	/* The card did not answer the spec query: size it from its own superblock */
	DPRINTF("mcimage: McGetCardSpec failed (%d), reading the superblock\n", packet.u.spec.spec_result);
	{
		static uint8_t sb[MCIMG_PAGE_SIZE] __attribute__((aligned(64)));
		uint32_t ecc = 0;

		if (realRead(NULL, unit, 0, 1, sb, &ecc) != 0)
			return MCI_ERR_READ;
		ret = mcImgSuperblockPages(sb, &pages);
		if (ret != MCI_OK)
			return ret == MCI_ERR_BADIMAGE ? MCI_ERR_UNFORMATTED : ret;
		card->pages = pages;
	}
	return MCI_OK;
}

static const McImgCardOps real_ops = {NULL, realSpec, realRead, realWriteBlock, realInvalidate};

const McImgCardOps *mcImgRealCards(void)
{
	return mcimgBind() == 0 ? &real_ops : NULL;
}
