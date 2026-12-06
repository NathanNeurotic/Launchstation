/* CDVD Ripper helpers: volume size, title ID, game name, file name and the
 * progress line. Kept free of PS2 calls so the host tests can run them. */
#include "cdvd_rip.h"
#include "cdvd_hdl.h"
#include <stdio.h>
#include <string.h>

uint32_t cdvdRipVolumeSectors(const unsigned char pvd[2048])
{
	if (pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5))
		return 0;
	/* volume space size, both-endian: the little-endian half comes first */
	return pvd[80] | (uint32_t)pvd[81] << 8 | (uint32_t)pvd[82] << 16 | (uint32_t)pvd[83] << 24;
}

int cdvdRipTitleId(const char *boot, char *out, size_t size)
{
	const char *p, *s;
	size_t n;

	if (!boot || size < 12)
		return 0;
	p = boot;
	for (s = boot; *s; s++)
		if (*s == '\\' || *s == '/' || *s == ':')
			p = s + 1;
	for (n = 0; p[n] && p[n] != ';'; n++)
		;
	/* AAAA_123.45 */
	if (n != 11 || p[4] != '_' || p[8] != '.')
		return 0;
	memcpy(out, p, 11);
	out[11] = '\0';
	return 1;
}

int cdvdRipTitleLookup(const char *list, size_t len, const char *id, char *out, size_t size)
{
	size_t idn = strlen(id), i = 0;

	if (!list || !idn || size == 0)
		return 0;
	while (i < len) {
		size_t end = i;
		while (end < len && list[end] != '\n')
			end++;
		if (end - i > idn && !memcmp(list + i, id, idn) && list[i + idn] == '|') {
			size_t a = i + idn + 1, b = a, n;
			while (b < end && list[b] != '|' && list[b] != '\r')
				b++;
			n = b - a;
			if (n == 0)
				return 0;
			if (n >= size)
				n = size - 1;
			memcpy(out, list + a, n);
			out[n] = '\0';
			return 1;
		}
		i = end + 1;
	}
	return 0;
}

void cdvdRipFileName(const char *id, const char *title, const char *ext, char *out, size_t size)
{
	size_t n;
	const char *s;

	if (size == 0)
		return;
	snprintf(out, size, "%s", id);
	n = strlen(out);
	if (title && *title && n + 2 < size) {
		size_t first;
		out[n++] = '.';
		first = n;
		for (s = title; *s && n + 1 < size; s++) {
			unsigned char c = (unsigned char)*s;
			if (c == ':') {           /* "Getaway: Black Monday" -> "Getaway - Black Monday" */
				if (n + 2 < size) {
					out[n++] = ' ';
					out[n++] = '-';
				}
				continue;
			}
			if (c < 0x20 || c > 0x7e || strchr("\\/*?\"<>|", c))
				continue;
			if ((c == ' ' && out[n - 1] == ' ') || ((c == ' ' || c == '.') && n == first))
				continue;
			out[n++] = (char)c;
		}
		while (out[n - 1] == ' ' || out[n - 1] == '.')
			n--;
		out[n] = '\0';
	}
	if (n + strlen(ext) + 2 > size)
		n = size - strlen(ext) - 2;
	out[n] = '.';
	strcpy(out + n + 1, ext);
}

static int bcd(unsigned char b)
{
	return (b >> 4) > 9 || (b & 15) > 9 ? -1 : (b >> 4) * 10 + (b & 15);
}

/* BCD absolute time to LBA; -1 when it is not BCD or before 00:02:00 */
static int64_t msfLba(const unsigned char *m)
{
	int mi = bcd(m[0]), se = bcd(m[1]), fr = bcd(m[2]);
	if (mi < 0 || se < 0 || fr < 0 || se > 59 || fr > 74)
		return -1;
	return ((int64_t)mi * 60 + se) * 75 + fr - 150;
}

int cdvdRipTocParse(const unsigned char toc[1024], CdvdRipTrack tracks[99], uint32_t *leadout)
{
	int first = -1, last = -1, i, n;
	int64_t end = -1;
	unsigned char seen[100] = {0};

	for (i = 0; i < 102; i++) {
		const unsigned char *e = toc + i * 10;
		int point = e[2];
		if (point == 0xA0)
			first = bcd(e[7]);
		else if (point == 0xA1)
			last = bcd(e[7]);
		else if (point == 0xA2)
			end = msfLba(e + 7);
		else if (bcd(point) > 0) {
			int t = bcd(point);
			int64_t lba = msfLba(e + 7);
			if (seen[t] || lba < 0)
				return 0;
			seen[t] = 1;
			tracks[t - 1].number = t;
			tracks[t - 1].audio = !(e[0] & 0x40);
			tracks[t - 1].lba = (uint32_t)lba;
		}
	}
	if (first != 1 || last < 1 || end <= 0)
		return 0;
	n = last;
	for (i = 0; i < n; i++)
		if (!seen[i + 1] || tracks[i].lba >= end || (i && tracks[i].lba <= tracks[i - 1].lba))
			return 0;
	*leadout = (uint32_t)end;
	return n;
}

int cdvdRipCueSheet(const char *bin, const CdvdRipTrack *tracks, int n, char *out, size_t size)
{
	size_t len;
	int i, w;

	w = snprintf(out, size, "FILE \"%s\" BINARY\r\n", bin);
	if (w < 0 || (size_t)w >= size)
		return -1;
	len = (size_t)w;
	for (i = 0; i < n; i++) {
		uint32_t f = tracks[i].lba;
		w = snprintf(out + len, size - len, "  TRACK %02d %s\r\n    INDEX 01 %02u:%02u:%02u\r\n", tracks[i].number,
		             tracks[i].audio ? "AUDIO" : "MODE2/2352", (unsigned)(f / 4500), (unsigned)(f / 75 % 60),
		             (unsigned)(f % 75));
		if (w < 0 || (size_t)w >= size - len)
			return -1;
		len += (size_t)w;
	}
	return (int)len;
}

static void le32(unsigned char *b, uint32_t v)
{
	b[0] = (unsigned char)v; b[1] = (unsigned char)(v >> 8);
	b[2] = (unsigned char)(v >> 16); b[3] = (unsigned char)(v >> 24);
}

int cdvdHdlValidId(const char *id)
{
	return strlen(id) == 11 && strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZ") == 4 && id[4] == '_' &&
	       strspn(id + 5, "0123456789") == 3 && id[8] == '.' && strspn(id + 9, "0123456789") == 2;
}

int cdvdHdlHeader(unsigned char header[1024], const char *title, const char *id, int dvd,
                 uint32_t layer, uint32_t iso_sectors, const CdvdHdlExtent *parts, unsigned count)
{
	unsigned i;
	uint32_t lsn = 0;

	if (!count || count > CDVD_HDL_MAX_PARTS || !iso_sectors || layer >= iso_sectors ||
	    (layer && !dvd) || !cdvdHdlValidId(id) || !*title || strlen(title) > 64)
		return -1;
	memset(header, 0, 1024);
	le32(header, 0xdeadfeed);
	header[6] = 1;
	memcpy(header + 8, title, strlen(title));
	header[0xaa] = 0x40; /* UDMA 4, the default HDLoader transfer mode. */
	header[0xab] = 4;
	memcpy(header + 0xac, id, 11);
	le32(header + 0xe8, layer);
	le32(header + 0xec, dvd ? 0x14 : 0x12);
	le32(header + 0xf0, count);
	for (i = 0; i < count; i++) {
		uint32_t start = parts[i].start, length = parts[i].sectors;
		uint32_t skip = i ? CDVD_HDL_SUB_SKIP : CDVD_HDL_MAIN_SKIP;
		uint32_t n = iso_sectors - lsn;
		unsigned char *entry = header + 0xf4 + 12 * i;

		if (!n || !start || (start & 255) || (length & 3) || length <= skip || length > UINT32_MAX - start)
			return -1;
		if (n > (length - skip) / 4)
			n = (length - skip) / 4;
		if (n > UINT32_MAX / 2048)
			return -1;
		le32(entry, lsn);
		le32(entry + 4, start + skip);
		le32(entry + 8, n * 2048);
		lsn += n;
	}
	return lsn == iso_sectors ? 0 : -1;
}

void cdvdRipVcdHeader(const unsigned char toc[1024], uint32_t sectors, unsigned char out[0x410])
{
	memset(out, 0, 0x410);
	memcpy(out, toc, 1024);
	le32(out + 0x408, sectors);
	le32(out + 0x40C, sectors);
}

void cdvdRipRawSector(const unsigned char in[2340], unsigned char out[2352])
{
	static const unsigned char sync[12] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
	memcpy(out, sync, 12);
	memcpy(out + 12, in, 2340);
}

static void megabytes(uint64_t bytes, char *out, size_t size)
{
	unsigned mb = (unsigned)(bytes >> 20);
	if (mb >= 1000)
		snprintf(out, size, "%u,%03u", mb / 1000, mb % 1000);
	else
		snprintf(out, size, "%u", mb);
}

void cdvdRipProgressText(uint64_t done, uint64_t total, uint32_t elapsed_ms, char *out, size_t size)
{
	char a[16], b[16];
	uint64_t rate = elapsed_ms ? done * 1000 / elapsed_ms : 0; /* bytes per second */

	megabytes(done, a, sizeof(a));
	megabytes(total, b, sizeof(b));
	if (elapsed_ms < 2000 || rate == 0) {
		snprintf(out, size, "%s of %s MB", a, b);
		return;
	}
	{
		unsigned tenths = (unsigned)((rate * 10 + (1 << 19)) >> 20);
		unsigned left = (unsigned)((total > done ? total - done : 0) / rate);
		if (left >= 3600)
			snprintf(out, size, "%s of %s MB  %u.%u MB/s  %u:%02u:%02u left", a, b, tenths / 10, tenths % 10,
			         left / 3600, left / 60 % 60, left % 60);
		else
			snprintf(out, size, "%s of %s MB  %u.%u MB/s  %u:%02u left", a, b, tenths / 10, tenths % 10,
			         left / 60, left % 60);
	}
}
