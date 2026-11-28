#ifndef MCIMAGE_RPC_H
#define MCIMAGE_RPC_H

/* RPC between mcimage.irx (iop/mcimage) and src/mc_image_rpc.c.
 *
 * Raw page access to a real memory card, for whole-card dump and restore.
 * mcserv's page calls cannot be used for this: libmc refuses its page
 * commands once it speaks the XMCSERV protocol, so the IOP module calls the
 * mcman exports (the physical driver in iop/vmcman) directly.
 * The idea, and the one-erase-block-per-call layout, follow bucanero's Apollo
 * Save Tool for PS2 (apollo-ps2 v1.5.0, iop/mcimage), itself based on Memory
 * Card Annihilator by ffgriever; this protocol and code are new. */

#include <stddef.h>

#define MCIMG_RPC_ID 0x4c53494d /* 'LSIM' */

enum {
	MCIMG_CMD_SPEC = 1,        /* unit -> type, geometry                     */
	MCIMG_CMD_READ,            /* unit, first, count -> count pages / frames */
	MCIMG_CMD_WRITE_BLOCK,     /* unit, block, 16 pages: erase, write, ECC   */
	MCIMG_CMD_INVALIDATE       /* unit: drop mcman's cached card state       */
};

#define MCIMG_PAGE_SIZE 512
#define MCIMG_BLOCK_PAGES 16
#define MCIMG_BLOCK_SIZE (MCIMG_PAGE_SIZE * MCIMG_BLOCK_PAGES)
#define MCIMG_PS1_FRAME 128
#define MCIMG_PS1_FRAMES 1024
#define MCIMG_PS1_PER_CALL (MCIMG_BLOCK_SIZE / MCIMG_PS1_FRAME) /* 64 */

/* mcman's card type, as McGetMcType() answers it */
enum { MCIMG_TYPE_NONE = 0, MCIMG_TYPE_PS1 = 1, MCIMG_TYPE_PS2 = 2, MCIMG_TYPE_PDA = 3 };

typedef struct {
	int result;           /* 0 or a negative mcman error                      */
	int unit;             /* mcN: 0-7, port = unit & 1, slot = unit >> 1      */
	unsigned int first;   /* first page (PS2) or frame (PS1); WRITE: block no */
	unsigned int count;   /* pages or frames                                  */
	unsigned int ecc_errors; /* READ out: pages mcman could not ECC-correct   */
	unsigned int reserved[11];
} McImgRpcHeader;

typedef struct {
	int type;             /* MCIMG_TYPE_*                                     */
	int spec_result;      /* McGetCardSpec() result, PS2 only                 */
	int pagesize;
	int blocksize;        /* pages per erase block                            */
	int cardsize;         /* pages                                            */
	int flags;
} McImgRpcSpec;

typedef struct {
	McImgRpcHeader hdr;
	union {
		McImgRpcSpec spec;
		unsigned char data[MCIMG_BLOCK_SIZE];
	} u;
} McImgRpcPacket;

typedef char McImgRpcHeaderSize[(sizeof(McImgRpcHeader) == 64) ? 1 : -1];

#endif
