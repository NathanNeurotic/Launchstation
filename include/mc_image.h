#ifndef MC_IMAGE_H
#define MC_IMAGE_H

/* Whole-card dump and restore of a real memory card (mc0:-mc7:).
 *
 * The logic here has no PS2 dependencies: the card is reached through
 * McImgCardOps (src/mc_image_rpc.c supplies the real ones, the host test a
 * fake card) and the image file through a sink or source callback, so the
 * format checks and the write/verify order run on a PC under ASan/UBSan.
 *
 * Idea and flow after bucanero's Apollo Save Tool for PS2 (apollo-ps2 v1.5.0,
 * source/mc_image.c); this code is new. */

#include <stddef.h>
#include <stdint.h>

#define MCI_PAGE 512
#define MCI_SPARE 16
#define MCI_BLOCK_PAGES 16
#define MCI_BLOCK (MCI_PAGE * MCI_BLOCK_PAGES)
#define MCI_MAX_PAGES (128u * 1024u * 1024u / MCI_PAGE)
#define MCI_PS1_FRAME 128
#define MCI_PS1_FRAMES 1024
#define MCI_PS1_SIZE (MCI_PS1_FRAME * MCI_PS1_FRAMES)
#define MCI_PS1_PER_CALL 64

enum {
	MCI_OK = 0,
	MCI_ERR_NOCARD = -1,      /* nothing, or the wrong kind of card, in the slot */
	MCI_ERR_UNFORMATTED = -2, /* PS2 card with no readable superblock */
	MCI_ERR_UNSUPPORTED = -3, /* geometry other than 512-byte pages, 16-page blocks */
	MCI_ERR_FILE = -4,        /* image file could not be read or written */
	MCI_ERR_BADIMAGE = -5,    /* not a formatted PS2 card image */
	MCI_ERR_SIZE = -6,        /* image does not match this card */
	MCI_ERR_READ = -7,
	MCI_ERR_ERASE = -8,
	MCI_ERR_WRITE = -9,
	MCI_ERR_VERIFY = -10,
	MCI_ERR_PS1HEADER = -11   /* PS1 frame 0 is not "MC": mcman's frame table was not loaded */
};

/* Card types as mcman reports them */
enum { MCI_TYPE_NONE = 0, MCI_TYPE_PS1 = 1, MCI_TYPE_PS2 = 2, MCI_TYPE_PDA = 3 };

typedef struct {
	int type;           /* MCI_TYPE_* */
	uint32_t pages;     /* PS2: 512-byte pages on the card; PS1/PDA: 1024 frames */
} McImgCard;

typedef struct {
	void *ctx;
	/* Refresh detection and describe the card in unit; 0 or MCI_ERR_* */
	int (*spec)(void *ctx, int unit, McImgCard *card);
	/* PS2: count pages (at most MCI_BLOCK_PAGES) from page first; PS1: count
	 * frames (at most MCI_PS1_PER_CALL). *ecc_errors gets the pages whose ECC
	 * could not be corrected (still returned as the card holds them). */
	int (*read)(void *ctx, int unit, uint32_t first, uint32_t count, uint8_t *buf, uint32_t *ecc_errors);
	/* Erase block number block and write its 16 pages (ECC is made by the IOP) */
	int (*write_block)(void *ctx, int unit, uint32_t block, const uint8_t *buf);
	/* Drop the driver's cached card state after a restore */
	int (*invalidate)(void *ctx, int unit);
} McImgCardOps;

typedef int (*McImgSink)(void *ctx, const uint8_t *buf, uint32_t len);   /* 0 = written */
typedef int (*McImgSource)(void *ctx, uint8_t *buf, uint32_t len);       /* 0 = exactly len bytes read */
typedef void (*McImgProgress)(void *ctx, uint32_t done, uint32_t total);
/* The 16 spare bytes the PCSX2 .ps2 format stores after a page's 512 */
typedef void (*McImgSpareFn)(const uint8_t page[MCI_PAGE], uint8_t spare[MCI_SPARE]);

typedef struct {
	uint32_t ecc_errors;   /* pages dumped as the card holds them despite a bad ECC */
	uint64_t bytes;        /* bytes handed to the sink */
	uint8_t sha256[32];    /* of those bytes */
} McImgDumpResult;

typedef struct {
	uint32_t pages;        /* card pages the image covers */
	int has_spare;         /* image stores 16 spare bytes after every page */
	uint64_t size;         /* image bytes */
} McImgPlan;

const char *mcImgError(int err);

/* Pages of a PS2 card from its superblock (page 0). MCI_ERR_BADIMAGE when the
 * magic is not there, MCI_ERR_UNSUPPORTED for any other geometry. */
int mcImgSuperblockPages(const uint8_t sb[MCI_PAGE], uint32_t *pages);

/* Describe an image from its first page and its size: MCI_ERR_BADIMAGE,
 * MCI_ERR_UNSUPPORTED, or MCI_ERR_SIZE when the size is neither pages*512 nor
 * pages*528. */
int mcImgPlanFor(const uint8_t first_page[MCI_PAGE], uint64_t size, McImgPlan *plan);

/* Whole PS2 card to the sink: every page, then (spare != NULL) its 16 spare
 * bytes. Bad-ECC pages are kept and counted, not fatal. */
int mcImgDumpPs2(const McImgCardOps *ops, int unit, McImgSpareFn spare, McImgSink sink, void *sink_ctx,
                 McImgProgress progress, void *progress_ctx, McImgDumpResult *result);

/* Whole PS1 or PocketStation card (128 KB) to the sink; refuses a card whose
 * first frame is not "MC" rather than write a wrong header. */
int mcImgDumpPs1(const McImgCardOps *ops, int unit, McImgSink sink, void *sink_ctx, McImgProgress progress,
                 void *progress_ctx, McImgDumpResult *result);

/* Everything that must hold before the first erase: the card in unit is a
 * PS2 card of exactly the image's size, the image starts like a PS2 card, and
 * its size is exact. Writes nothing. */
int mcImgRestoreCheck(const McImgCardOps *ops, int unit, const uint8_t first_page[MCI_PAGE], uint64_t image_size,
                      McImgPlan *plan);

/* Reads the image through once (no card access) so a file that cannot be read
 * to its end is found before anything is erased. */
int mcImgRestoreScan(const McImgPlan *plan, McImgSource source, void *source_ctx, McImgProgress progress,
                     void *progress_ctx);

/* Writes the image to the card in unit: drop the driver's cache, then for
 * every block erase, write and read back (each block must read back equal and
 * with no ECC error). The source starts at the image's first byte. Stops at
 * the first failure; the card is then partly written. */
int mcImgRestorePs2(const McImgCardOps *ops, int unit, const McImgPlan *plan, McImgSource source,
                    void *source_ctx, McImgProgress progress, void *progress_ctx);

#endif
