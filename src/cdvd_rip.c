/* CDVD Ripper helpers: volume size, title ID, game name, file name and the
 * progress line. Kept free of PS2 calls so the host tests can run them. */
#include "cdvd_rip.h"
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

void cdvdRipFileName(const char *id, const char *title, char *out, size_t size)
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
	if (n + 5 > size)
		n = size - 5;
	strcpy(out + n, ".iso");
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
