#ifndef DASH_BIOS_SOUND_H
#define DASH_BIOS_SOUND_H

#include <stddef.h>

typedef struct {
	unsigned char *header, *samples;
	size_t header_size, samples_size;
} DashBiosSounds;

void dashBiosSoundsRead(DashBiosSounds *bank);
unsigned char *dashBiosSoundSample(const DashBiosSounds *bank, int id, int *size);

#endif
