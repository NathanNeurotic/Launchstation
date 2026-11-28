#ifndef MC_IMAGE_RPC_H
#define MC_IMAGE_RPC_H

#include "mc_image.h"

/* The real memory cards (mc0:-mc7:) behind McImgCardOps, reached through
 * mcimage.irx (iop/mcimage), loaded on first use and again after an IOP
 * reset. NULL when the module cannot be loaded or bound. */
const McImgCardOps *mcImgRealCards(void);

#endif
