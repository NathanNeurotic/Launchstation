/* mcimage.irx: raw page access to a real memory card, for the EE's whole-card
 * dump and restore (src/mc_image_rpc.c, src/mc_image.c).
 *
 * It calls the mcman exports directly. mcserv's page RPCs are not usable here:
 * libmc refuses its page commands once it speaks the XMCSERV protocol, and the
 * XMCSERV build imports export 17 with McEraseBlock's old signature while
 * mcman exports McEraseBlock2 there, which hangs the IOP.
 *
 * Approach after bucanero's Apollo Save Tool for PS2 (apollo-ps2 v1.5.0,
 * iop/mcimage), which in turn follows Memory Card Annihilator by ffgriever
 * (BSD-2-Clause). This file is new code written for Launchstation's
 * mcman_physical (iop/vmcman) and its own RPC (include/mcimage_rpc.h).
 *
 * Page data travels in the RPC buffers, one 16-page erase block per call.
 * Nothing here writes unless the EE sends WRITE_BLOCK. */
#include "irx_imports.h"
#include "../../include/mcimage_rpc.h"

IRX_ID("LaunchstationMcImage", 1, 0);

static McImgRpcPacket packet __attribute__((aligned(64)));
static SifRpcDataQueue_t rpc_queue;
static SifRpcServerData_t rpc_server;

#define UNIT_PORT(u) ((u) & 1)
#define UNIT_SLOT(u) (((u) >> 1) & 3)

static void doSpec(McImgRpcPacket *p)
{
	int port = UNIT_PORT(p->hdr.unit), slot = UNIT_SLOT(p->hdr.unit);
	s16 pagesize = 0;
	u16 blocksize = 0;
	int cardsize = 0;
	u8 flags = 0;

	/* The EE refreshed mcman's card detection just before (mcGetInfo). */
	p->u.spec.type = McGetMcType(port, slot);
	p->u.spec.spec_result = 0;
	p->hdr.result = 0;
	if (p->u.spec.type == MCIMG_TYPE_PS2) {
		/* The type is known even when this query fails: report it apart,
		 * so the EE can fall back to the card's own superblock. */
		p->u.spec.spec_result = McGetCardSpec(port, slot, &pagesize, &blocksize, &cardsize, &flags);
	} else if (p->u.spec.type == MCIMG_TYPE_PS1 || p->u.spec.type == MCIMG_TYPE_PDA) {
		pagesize = MCIMG_PS1_FRAME;
		blocksize = 64;
		cardsize = MCIMG_PS1_FRAMES;
	} else {
		p->hdr.result = -1;
	}
	p->u.spec.pagesize = pagesize;
	p->u.spec.blocksize = blocksize;
	p->u.spec.cardsize = cardsize;
	p->u.spec.flags = flags;
}

static void doRead(McImgRpcPacket *p)
{
	int port = UNIT_PORT(p->hdr.unit), slot = UNIT_SLOT(p->hdr.unit);
	int type = McGetMcType(port, slot);
	unsigned int unit_size = (type == MCIMG_TYPE_PS2) ? MCIMG_PAGE_SIZE : MCIMG_PS1_FRAME;
	unsigned int limit = (type == MCIMG_TYPE_PS2) ? MCIMG_BLOCK_PAGES : MCIMG_PS1_PER_CALL;
	unsigned int i;

	p->hdr.result = 0;
	p->hdr.ecc_errors = 0;
	if ((type != MCIMG_TYPE_PS2 && type != MCIMG_TYPE_PS1 && type != MCIMG_TYPE_PDA) ||
	    p->hdr.count == 0 || p->hdr.count > limit) {
		p->hdr.result = -1;
		return;
	}
	for (i = 0; i < p->hdr.count && p->hdr.result == 0; i++) {
		void *dst = &p->u.data[i * unit_size];

		if (type == MCIMG_TYPE_PS2) {
			p->hdr.result = McReadPage(port, slot, p->hdr.first + i, dst);
			/* The page's ECC does not match and cannot be corrected: mcman
			 * still hands back the page as the card holds it. A dump keeps it
			 * and counts it, so the EE can say so, rather than failing the
			 * whole card. */
			if (p->hdr.result == sceMcResNoFormat) {
				p->hdr.ecc_errors++;
				p->hdr.result = sceMcResSucceed;
			}
		} else {
			p->hdr.result = McReadPS1PDACard(port, slot, p->hdr.first + i, dst);
		}
	}
}

static void doWriteBlock(McImgRpcPacket *p)
{
	int port = UNIT_PORT(p->hdr.unit), slot = UNIT_SLOT(p->hdr.unit);
	u8 ecc[16];
	unsigned int i, j;

	if (McGetMcType(port, slot) != MCIMG_TYPE_PS2 || p->hdr.count != MCIMG_BLOCK_PAGES) {
		p->hdr.result = -1;
		return;
	}
	p->hdr.result = McEraseBlock2(port, slot, p->hdr.first, NULL, NULL);
	for (i = 0; i < MCIMG_BLOCK_PAGES && p->hdr.result == 0; i++) {
		u8 *page = &p->u.data[i * MCIMG_PAGE_SIZE];

		memset(ecc, 0, sizeof(ecc));
		for (j = 0; j < 4; j++) /* one 3-byte code per 128 bytes */
			McDataChecksum(page + j * 128, ecc + j * 3);
		p->hdr.result = McWritePage(port, slot, p->hdr.first * MCIMG_BLOCK_PAGES + i, page, ecc);
	}
}

/* mcman keeps directory and FAT clusters cached while it believes the same
 * card is inserted. After the card was rewritten underneath it that cache is
 * stale, and any later write through it would corrupt the restored card.
 * McInvalidateCache (mcman_physical's own export) drops the cache, dirty
 * entries too, and marks the card not yet read, so the next detection (any
 * mcGetInfo) re-reads the new superblock. It does not touch the card: the
 * erase happens block by block in doWriteBlock, once that block's data is in
 * hand. */
static void doInvalidate(McImgRpcPacket *p)
{
	p->hdr.result = McInvalidateCache(UNIT_PORT(p->hdr.unit), UNIT_SLOT(p->hdr.unit));
}

static void *rpcHandler(int command, void *data, int size)
{
	McImgRpcPacket *p = (McImgRpcPacket *)data;

	(void)size;
	switch (command) {
		case MCIMG_CMD_SPEC:
			doSpec(p);
			break;
		case MCIMG_CMD_READ:
			doRead(p);
			break;
		case MCIMG_CMD_WRITE_BLOCK:
			doWriteBlock(p);
			break;
		case MCIMG_CMD_INVALIDATE:
			doInvalidate(p);
			break;
		default:
			p->hdr.result = -1;
			break;
	}
	return data;
}

static void rpcThread(void *arg)
{
	(void)arg;
	sceSifInitRpc(0);
	sceSifSetRpcQueue(&rpc_queue, GetThreadId());
	sceSifRegisterRpc(&rpc_server, MCIMG_RPC_ID, rpcHandler, &packet, NULL, NULL, &rpc_queue);
	sceSifRpcLoop(&rpc_queue);
}

int _start(int argc, char *argv[])
{
	iop_thread_t thread;
	int id;

	(void)argc;
	(void)argv;
	thread.attr = TH_C;
	thread.thread = rpcThread;
	thread.priority = 40;
	thread.stacksize = 0x1000;
	thread.option = 0;
	id = CreateThread(&thread);
	if (id <= 0)
		return MODULE_NO_RESIDENT_END;
	StartThread(id, NULL);
	return MODULE_RESIDENT_END;
}
