#include "dash_internal.h"
#include "dash_bios_sound.h"
#include "dash_sound.h"

#define SNDIMAGE_LIMIT (2u * 1024 * 1024)
#define SOUND_BANK_LIMIT (4u * 1024 * 1024)
#define BIOS_SAMPLE_LIMIT (64u * 1024)
#define ADPCM_BLOCK 16u

static u32 readLe32(const u8 *p)
{
	return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

static const u8 *romEntry(const u8 *image, size_t length, const char *name, size_t *size)
{
	size_t offset = 0, pos = 0;
	while (pos + 16 <= length && memcmp(image + pos, "RESET\0\0\0\0", 10))
		pos += 16;
	for (; pos + 16 <= length && image[pos]; pos += 16) {
		size_t entry_size = readLe32(image + pos + 12);
		if (entry_size > length - offset)
			break;
		if (!strncmp((const char *)image + pos, name, 10)) {
			*size = entry_size;
			return image + offset;
		}
		offset += (entry_size + 15) & ~(size_t)15;
		if (offset > length)
			break;
	}
	return NULL;
}

/* BIOS resources use 30 literals/back-references per big-endian control
 * word. The low two bits select how many bits hold the backward distance. */
static u8 *unpackBank(const u8 *input, size_t size, size_t *out_size)
{
	if (input == NULL || size < 8)
		return NULL;
	const size_t length = readLe32(input);
	if (length == 0 || length > SOUND_BANK_LIMIT)
		return NULL;
	u8 *output = malloc(length);
	if (output == NULL)
		return NULL;
	size_t in = 4, out = 0;
	while (out < length) {
		if (size - in < 4)
			goto invalid;
		u32 control = (u32)input[in] << 24 | (u32)input[in + 1] << 16 | (u32)input[in + 2] << 8 | input[in + 3];
		unsigned int distance_bits = 14 - (control & 3);
		in += 4;
		for (unsigned int bit = 31; bit >= 2 && out < length; bit--) {
			if (!(control & (1u << bit))) {
				if (in == size)
					goto invalid;
				output[out++] = input[in++];
				continue;
			}
			if (size - in < 2)
				goto invalid;
			unsigned int ref = ((unsigned int)input[in] << 8) | input[in + 1];
			unsigned int distance = (ref & ((1u << distance_bits) - 1)) + 1;
			unsigned int count = (ref >> distance_bits) + 3;
			in += 2;
			if (distance > out)
				goto invalid;
			while (count-- && out < length) {
				output[out] = output[out - distance];
				out++;
			}
		}
	}
	*out_size = length;
	return output;

invalid:
	free(output);
	return NULL;
}

void dashBiosSoundsRead(DashBiosSounds *bank)
{
	int length;
	u8 *image = (u8 *)dashLoadWholeTextFile("rom0:SNDIMAGE", SNDIMAGE_LIMIT, &length);
	if (image == NULL)
		return;
	size_t size = 0;
	const u8 *entry = romEntry(image, length, "SNDOSDDH", &size);
	bank->header = unpackBank(entry, size, &bank->header_size);
	if (bank->header != NULL) {
		entry = romEntry(image, length, "SNDOSDDB", &size);
		bank->samples = unpackBank(entry, size, &bank->samples_size);
	}
	free(image);
}

u8 *dashBiosSoundSample(const DashBiosSounds *bank, int id, int *size)
{
	/* Browser bank entries, mapped to Launchstation events. Boot uses a
	 * sequence in a different bank, so it keeps the built-in effect. */
	static const int browser_sound[DASH_SND_COUNT] = {
	    [DASH_SND_CURSOR] = 6, [DASH_SND_CONFIRM] = 4, [DASH_SND_CANCEL] = 12,
	    [DASH_SND_TRANSITION] = 9, [DASH_SND_MESSAGE] = 10, [DASH_SND_BOOT] = -1,
	    [DASH_SND_CONNECT] = 7, [DASH_SND_DISCONNECT] = 8};
	if (id < 0 || id >= DASH_SND_COUNT || browser_sound[id] < 0 ||
	    bank->header_size < 0x30 || bank->samples == NULL)
		return NULL;
	const size_t index = browser_sound[id];
	const size_t base = readLe32(bank->header + 0x2c);
	if (base > bank->header_size || bank->header_size - base < 0x20 + (index + 1) * 0x40 ||
	    index >= readLe32(bank->header + base + 4))
		return NULL;
	const u8 *entry = bank->header + base + 0x20 + index * 0x40;
	const unsigned int pitch = entry[4] | (unsigned int)entry[5] << 8;
	const size_t offset = readLe32(entry + 16);
	if (pitch == 0 || pitch > 0x3fff || offset >= bank->samples_size || offset % ADPCM_BLOCK)
		return NULL;
	size_t bytes = 0;
	const u8 *sample = bank->samples + offset;
	while (bytes + ADPCM_BLOCK <= bank->samples_size - offset && bytes < BIOS_SAMPLE_LIMIT) {
		if (sample[bytes] >> 4 > 4 || (sample[bytes] & 15) > 12)
			return NULL;
		bytes += ADPCM_BLOCK;
		if (sample[bytes - ADPCM_BLOCK + 1] & 1) {
			u8 *adp = memalign(64, bytes + 32 + 64);
			if (adp == NULL)
				return NULL;
			memset(adp, 0, bytes + 32 + 64);
			memcpy(adp, "APCM\1\1\0\0", 8);
			adp[8] = pitch;
			adp[9] = pitch >> 8;
			const u32 samples = bytes / ADPCM_BLOCK * 28;
			for (unsigned int i = 0; i < 4; i++)
				adp[12 + i] = samples >> (8 * i);
			memcpy(adp + 16, sample, bytes);
			for (size_t block = 16; block < 16 + bytes; block += ADPCM_BLOCK)
				adp[block + 1] = block == bytes ? 1 : 0;
			adp[16 + bytes + 1] = 7;
			*size = bytes + 32;
			return adp;
		}
	}
	return NULL;
}
