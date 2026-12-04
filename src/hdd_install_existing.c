#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hdd_install.h"

static uint32_t le32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int hddExistingClassifyLayout(unsigned fs, const unsigned char sector0[512],
                              uint32_t total_sectors, uint32_t apa_sectors,
                              unsigned *layout, uint32_t *write_limit,
                              uint32_t *mbr_start, uint32_t *mbr_sectors)
{
	uint32_t mbr_lba, mbr_len;
	if (!sector0 || !layout || !write_limit || !mbr_start || !mbr_sectors) return -EINVAL;
	if (fs & HDD_FS_APA_JAIL_E) return -ENOTSUP;
	if (!(fs & HDD_FS_APA)) return -EINVAL;
	if (apa_sectors < 262144u || apa_sectors > total_sectors) return -EINVAL;
	mbr_lba = le32(sector0 + 304);
	mbr_len = le32(sector0 + 308);
	if (!(fs & (HDD_FS_EXFAT | HDD_FS_FAT32))) {
		if (sector0[510] == 0x55 && sector0[511] == 0xaa) return -EINVAL;
		*layout = HDD_EXISTING_PLAIN_APA;
		*write_limit = 0;
		*mbr_start = mbr_lba;
		*mbr_sectors = mbr_len;
		return 0;
	}
	if (sector0[510] != 0x55 || sector0[511] != 0xaa) return -EINVAL;
	if (!memcmp(sector0 + 224, "APAJ-D\0\0", 8)) {
		uint32_t exfat, length;
		for (unsigned i = 462; i < 510; i++)
			if (sector0[i]) return -EINVAL;
		exfat = le32(sector0 + 454);
		length = le32(sector0 + 458);
		if (sector0[450] != 0x07 || !length || exfat >= total_sectors || length > total_sectors - exfat ||
		    (exfat & ~(262144u - 1u)) != apa_sectors)
			return -EINVAL;
		*layout = HDD_EXISTING_TYPE_D;
		*write_limit = apa_sectors;
		*mbr_start = mbr_lba;
		*mbr_sectors = mbr_len;
		return 0;
	}
	if (sector0[450] == 0x17 && sector0[466] == 0x17 && sector0[482] == 0x07 &&
	    le32(sector0 + 454) == 2048u && le32(sector0 + 458) == apa_sectors &&
	    apa_sectors <= total_sectors - (2048u + 65536u + 1u)) {
		uint32_t recovery = le32(sector0 + 470);
		uint32_t exfat = le32(sector0 + 486);
		uint32_t length = le32(sector0 + 490);
		if (recovery == apa_sectors + 2048u && le32(sector0 + 474) == 65536u &&
		    exfat == recovery + 65536u && exfat < total_sectors && length &&
		    length <= total_sectors - exfat) {
			*layout = HDD_EXISTING_A2;
			*write_limit = exfat;
			*mbr_start = mbr_lba;
			*mbr_sectors = mbr_len;
			return 0;
		}
	}
	return -EINVAL;
}

static void initBaseConfig(HddInstall *cfg, const HddExistingState *state, const char *commit, int psbbn)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->flags = HDD_INSTALL_HOSD | (psbbn ? HDD_INSTALL_PSBBN : 0u);
	cfg->jail = psbbn ? 1 : (state->layout != HDD_EXISTING_PLAIN_APA);
	cfg->game_launcher = HDD_GAME_RIPTOPL;
	snprintf(cfg->language.code, sizeof(cfg->language.code), "eng");
	if (commit)
		snprintf(cfg->commit, sizeof(cfg->commit), "%s", commit);
}

int hddExistingDefaultMbrConfig(const HddExistingState *state, const char *commit,
                                char *out, size_t capacity)
{
	HddInstall cfg;
	if (!state || !out || !capacity) return -EINVAL;
	initBaseConfig(&cfg, state, commit, !!(state->routes & HDD_ROUTE_PSBBN));
	return hddInstallConfig(&cfg, 1, out, capacity);
}

int hddExistingDefaultMenuConfig(const HddExistingState *state, const char *commit,
                                 char *out, size_t capacity)
{
	HddInstall cfg;
	char base[4096];
	int ret;
	if (!state || !out || !capacity) return -EINVAL;
	initBaseConfig(&cfg, state, commit, 0);
	ret = hddInstallConfig(&cfg, 0, base, sizeof(base));
	if (ret < 0) return ret;
	if (!state->has_riptopl) {
		if ((size_t)ret >= capacity) return -ENOSPC;
		memcpy(out, base, (size_t)ret + 1u);
		return ret;
	}
	ret = hddExistingMergeMenuRiptopl(base, HDD_GAME_RIPTOPL, out, capacity);
	if (ret == 0) {
		size_t len = strlen(base);
		if (len >= capacity) return -ENOSPC;
		memcpy(out, base, len + 1u);
		return (int)len;
	}
	return ret;
}

static int containsNoCase(const char *haystack, const char *needle)
{
	size_t nlen = strlen(needle);
	for (; *haystack; haystack++) {
		size_t i = 0;
		while (i < nlen && tolower((unsigned char)haystack[i]) == tolower((unsigned char)needle[i]))
			i++;
		if (i == nlen) return 1;
	}
	return 0;
}

static void scanMenuState(const char *text, unsigned *max_index, int *has_riptopl)
{
	const char *p = text;
	*max_index = 0;
	*has_riptopl = 0;
	if (!text) return;
	while (*p) {
		const char *eol = strchr(p, '\n');
		size_t len = eol ? (size_t)(eol - p) : strlen(p);
		const char *eq;
		while (len && (*p == ' ' || *p == '\t')) { p++; len--; }
		if (len && *p != '#') {
			const char *it = strstr(p, "_OSDSYS_ITEM_");
			eq = memchr(p, '=', len);
			if (it && eq && it < eq) {
				const char *num = it + sizeof("_OSDSYS_ITEM_") - 1;
				char *end = NULL;
				unsigned long val = strtoul(num, &end, 10);
				if (end && end > num && val > *max_index && val < 10000ul)
					*max_index = (unsigned)val;
			}
			if (len < 512) {
				char line[512];
				memcpy(line, p, len);
				line[len] = 0;
				if (containsNoCase(line, "riptopl-ra-unpakt.elf"))
					*has_riptopl = 1;
			}
		}
		p = eol ? eol + 1 : p + len;
	}
}

int hddExistingMergeMenuRiptopl(const char *existing, unsigned game_launcher,
                                char *out, size_t capacity)
{
	unsigned max_index = 0, next;
	int has_riptopl = 0, n;
	size_t existing_len = existing ? strlen(existing) : 0;
	int need_nl = existing_len > 0 && existing[existing_len - 1] != '\n';
	if (!out || !capacity) return -EINVAL;
	if (game_launcher != HDD_GAME_RIPTOPL && game_launcher != HDD_GAME_RIPTOPL_NEUTRINO)
		game_launcher = HDD_GAME_RIPTOPL;
	scanMenuState(existing, &max_index, &has_riptopl);
	if (has_riptopl) {
		out[0] = 0;
		return 0;
	}
	next = max_index + 1u;
	if (existing_len + (size_t)need_nl >= capacity) return -ENOSPC;
	if (existing_len) memcpy(out, existing, existing_len);
	if (need_nl) out[existing_len++] = '\n';
	n = snprintf(out + existing_len, capacity - existing_len,
	             "name_OSDSYS_ITEM_%u = %s\n"
	             "path1_OSDSYS_ITEM_%u = hdd0:__system:pfs:/launcher/RIPTOPL-RA-UNPAKT.ELF\n"
	             "arg_OSDSYS_ITEM_%u = -titleid=APP_RIPTOPL\n",
	             next, hddInstallGameName(game_launcher), next, next);
	if (n < 0 || (size_t)n >= capacity - existing_len) return -ENOSPC;
	return (int)(existing_len + (size_t)n);
}

static void appendRoute(char *buf, size_t cap, int *used, const char *label)
{
	int n;
	if (*used < 0 || (size_t)*used >= cap) return;
	n = snprintf(buf + *used, cap - (size_t)*used, "%s%s", *used ? ", " : "", label);
	if (n > 0) *used += n;
}

int hddExistingSummary(const HddExistingState *state, int riptopl_action,
                       char *body, size_t capacity)
{
	const char *layout = "Plain APA";
	char routes[128];
	int rused = 0, n;
	unsigned apa_mb;
	if (!state || !body || !capacity) return -EINVAL;
	if (state->layout == HDD_EXISTING_A2) layout = "APA Jail A2";
	else if (state->layout == HDD_EXISTING_TYPE_D) layout = "APA Jail type D";
	else if (state->layout != HDD_EXISTING_PLAIN_APA) return -EINVAL;
	routes[0] = 0;
	if (state->routes & HDD_ROUTE_HOSDMENU) appendRoute(routes, sizeof(routes), &rused, "HOSDMenu");
	if (state->routes & HDD_ROUTE_PSBBN) appendRoute(routes, sizeof(routes), &rused, "PSBBN");
	if (state->routes & HDD_ROUTE_FHDB) appendRoute(routes, sizeof(routes), &rused, "FHDB");
	if (state->routes & HDD_ROUTE_PS2BBL) appendRoute(routes, sizeof(routes), &rused, "PS2BBL");
	if (state->routes & HDD_ROUTE_OTHER_MBR) appendRoute(routes, sizeof(routes), &rused, "existing MBR bootstrap");
	if (!routes[0]) snprintf(routes, sizeof(routes), "None");
	apa_mb = state->apa_sectors / 2048u;
	if (riptopl_action) {
		n = snprintf(body, capacity,
		             "Layout: %s (APA %u MiB). Detected: %s.\n\n"
		             "%s RiptOPL and Ember assets. User partitions, games, saves, existing OSDMENU.CNF entries, "
		             "and existing settings_riptopl.cfg are preserved.",
		             layout, apa_mb, routes,
		             state->has_riptopl ? "Updates" : "Installs");
	} else {
		int warns = !!(state->routes & (HDD_ROUTE_FHDB | HDD_ROUTE_PS2BBL | HDD_ROUTE_OTHER_MBR));
		n = snprintf(body, capacity,
		             "Layout: %s (APA %u MiB). Detected: %s.\n\n"
		             "%s HOSDMenu binaries, OSDMBR.XLF (backs up previous MBR to __sysconf:/osdmenu/OSDMBR.XLF.bak), "
		             "and OSD resources. User partitions, games, saves, and existing OSDMBR.CNF/OSDMENU.CNF are preserved. "
		             "Console HDD boot flag is not changed here.%s",
		             layout, apa_mb, routes,
		             state->has_hosdmenu ? "Repairs/updates" : "Installs",
		             warns ? "\n\nWarning: Replaces an existing FHDB/PS2BBL/MBR bootstrap." : "");
	}
	return n < 0 || (size_t)n >= capacity ? -ENOSPC : n;
}
