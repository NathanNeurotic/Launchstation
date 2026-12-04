#ifndef CDVD_HDL_H
#define CDVD_HDL_H

#include <stdint.h>

/* Private commands handled by the bundled APA driver for a newly created CFS partition. */
#define HIOC_RIP_EXTENT 0x68e0
#define HIOC_RIP_PUBLISH 0x68e1
#define CDVD_HDL_MAIN_SKIP 0x2000u
#define CDVD_HDL_SUB_SKIP 0x800u
#define CDVD_HDL_HEADER_LBA 0x808u
#define CDVD_HDL_MAX_PARTS 16

typedef struct {
	uint32_t start;
	uint32_t sectors;
} CdvdHdlExtent;

int cdvdHdlValidId(const char *id);
int cdvdHdlHeader(unsigned char header[1024], const char *title, const char *id, int dvd,
                 uint32_t layer, uint32_t iso_sectors, const CdvdHdlExtent *parts, unsigned count);

#endif
