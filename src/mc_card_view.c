//--------------------------------------------------------------
//File name:   mc_card_view.c
//Read-only PS2 memory card image viewer. See include/mc_card_view.h.
//
//Format facts (Ross Ridge's description, ps2sdk mcman, cross-checked with
//the public-domain mymc format code): little endian; 512-byte pages, two
//per 1024-byte cluster; directory and FAT cluster numbers are relative to
//alloc_offset while ifc_list and the cluster numbers stored in indirect
//clusters are absolute; a FAT entry is free when bit 31 is clear, otherwise
//the low 31 bits are the next cluster and 0xFFFFFFFF ends the chain.
//Every walk is bounded and every read is checked: images may be damaged.
//--------------------------------------------------------------
#include <string.h>
#include "mc_card_view.h"
#include "mc_sha256.h"

#define MCV_CLUSTER 1024u
#define MCV_PAGE 512u
#define MCV_ENT 512u
#define MCV_FAT_PER_CLUSTER 256u
#define MCV_MAX_SAVE_ENTRIES 4096u
#define MCV_MODE_EXISTS 0x8000u
#define MCV_MODE_DIR 0x0020u
#define MCV_MODE_FILE 0x0010u
#define MCV_MODE_PS1 0x1000u
#define MCV_MODE_NOCOPY 0x0008u
#define MCV_ICON_SYS_MIN 260u
#define MCV_END 0xFFFFFFFFu
#define MCV_FP_MAX_DEPTH 8u
#define MCV_FP_MAX_ENTRIES 65536u

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int readPage(McView *v, uint64_t page, uint8_t *buf)
{
	if (v->src.read(v->src.ctx, page * v->page_stride, buf, MCV_PAGE) != 0)
		return MCV_ERR_IO;
	return MCV_OK;
}

static int readCluster(McView *v, uint32_t abs_cluster, uint8_t *buf)
{
	int r;

	if (abs_cluster >= v->clusters_per_card)
		return MCV_ERR_CORRUPT;
	r = readPage(v, (uint64_t)abs_cluster * 2u, buf);
	if (r != MCV_OK)
		return r;
	return readPage(v, (uint64_t)abs_cluster * 2u + 1u, buf + MCV_PAGE);
}

static int loadCluster32(McView *v, uint32_t abs_cluster, uint32_t *cache, uint32_t *cached_at)
{
	uint8_t raw[MCV_CLUSTER];
	unsigned i;
	int r;

	if (*cached_at == abs_cluster)
		return MCV_OK;
	r = readCluster(v, abs_cluster, raw);
	if (r != MCV_OK)
		return r;
	for (i = 0; i < MCV_FAT_PER_CLUSTER; i++)
		cache[i] = rd32(raw + i * 4u);
	*cached_at = abs_cluster;
	return MCV_OK;
}

/* FAT entry for allocatable cluster idx (relative to alloc_offset). */
static int fatGet(McView *v, uint32_t idx, uint32_t *val)
{
	uint32_t ind_index = idx / MCV_FAT_PER_CLUSTER;
	uint32_t dbl = ind_index / MCV_FAT_PER_CLUSTER;
	uint32_t ifc_cluster, fat_cluster;
	int r;

	if (dbl >= 32u)
		return MCV_ERR_CORRUPT;
	ifc_cluster = v->ifc_list[dbl];
	if (ifc_cluster == 0 || ifc_cluster >= v->clusters_per_card)
		return MCV_ERR_CORRUPT;
	r = loadCluster32(v, ifc_cluster, v->ifc_cache, &v->ifc_cache_cluster);
	if (r != MCV_OK)
		return r;
	fat_cluster = v->ifc_cache[ind_index % MCV_FAT_PER_CLUSTER];
	if (fat_cluster == 0 || fat_cluster >= v->clusters_per_card)
		return MCV_ERR_CORRUPT;
	r = loadCluster32(v, fat_cluster, v->fat_cache, &v->fat_cache_cluster);
	if (r != MCV_OK)
		return r;
	*val = v->fat_cache[idx % MCV_FAT_PER_CLUSTER];
	return MCV_OK;
}

/* Next cluster in a chain: *next = MCV_END at the end. */
static int chainNext(McView *v, uint32_t idx, uint32_t *next)
{
	uint32_t val;
	int r = fatGet(v, idx, &val);

	if (r != MCV_OK)
		return r;
	if (!(val & 0x80000000u))
		return MCV_ERR_CORRUPT; /* a chain must not run into a free cluster */
	if (val == MCV_END) {
		*next = MCV_END;
		return MCV_OK;
	}
	val &= 0x7FFFFFFFu;
	if (val >= v->alloc_usable)
		return MCV_ERR_CORRUPT;
	*next = val;
	return MCV_OK;
}

/* Reads len bytes at byte offset 'offset' of the chain starting at 'first'. */
static int chainRead(McView *v, uint32_t first, uint32_t offset, void *dst, uint32_t len)
{
	uint8_t raw[MCV_CLUSTER];
	uint8_t *out = (uint8_t *)dst;
	uint32_t idx = first;
	uint32_t skip = offset / MCV_CLUSTER;
	uint32_t in_cluster = offset % MCV_CLUSTER;
	uint32_t steps = 0, n;
	int r;

	while (len > 0) {
		if (idx == MCV_END || idx >= v->alloc_usable || steps > v->alloc_usable)
			return MCV_ERR_CORRUPT;
		if (skip == 0) {
			r = readCluster(v, v->alloc_offset + idx, raw);
			if (r != MCV_OK)
				return r;
			n = MCV_CLUSTER - in_cluster;
			if (n > len)
				n = len;
			memcpy(out, raw + in_cluster, n);
			out += n;
			len -= n;
			in_cluster = 0;
		} else {
			skip--;
		}
		if (len == 0)
			break;
		r = chainNext(v, idx, &idx);
		if (r != MCV_OK)
			return r;
		steps++;
	}
	return MCV_OK;
}

typedef struct DirEnt {
	uint32_t mode;
	uint32_t length;
	uint32_t cluster;
	char name[33];
} DirEnt;

static int dirEntry(McView *v, uint32_t first, uint32_t i, DirEnt *e)
{
	uint8_t raw[MCV_ENT];
	int r = chainRead(v, first, i * MCV_ENT, raw, MCV_ENT);

	if (r != MCV_OK)
		return r;
	e->mode = rd16(raw);
	e->length = rd32(raw + 4);
	e->cluster = rd32(raw + 0x10);
	memcpy(e->name, raw + 0x40, 32);
	e->name[32] = 0;
	return MCV_OK;
}

static int nameIs(const char *a, const char *b)
{
	for (; *a && *b; a++, b++) {
		char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
		char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
		if (x != y)
			return 0;
	}
	return *a == *b;
}

int mcViewOpen(McView *v, const McViewSource *src)
{
	static const char magic[] = "Sony PS2 Memory Card Format ";
	uint8_t sb[MCV_PAGE];
	uint64_t pages;
	uint32_t n, usable, bb2, ppb, i;
	DirEnt e0, e1;
	int r;

	if (!v || !src || !src->read)
		return MCV_ERR_IO;
	memset(v, 0, sizeof(*v));
	v->src = *src;
	v->ifc_cache_cluster = MCV_END;
	v->fat_cache_cluster = MCV_END;

	/* variant from size: N MiB raw, or N x 1,081,344 with 16 spare bytes per page */
	v->page_stride = 0;
	for (n = 1; n <= 128; n <<= 1) {
		if (src->size == (uint64_t)n * 1048576ull) {
			v->page_stride = MCV_PAGE;
			break;
		}
		if (src->size == (uint64_t)n * 1081344ull) {
			v->page_stride = 528;
			v->has_ecc = 1;
			break;
		}
	}
	if (!v->page_stride)
		return MCV_ERR_SIZE;
	pages = src->size / v->page_stride;

	r = readPage(v, 0, sb);
	if (r != MCV_OK)
		return r;
	if (memcmp(sb, magic, 28) != 0)
		return MCV_ERR_MAGIC;
	memcpy(v->version, sb + 0x1C, 12);
	v->version[12] = 0;
	if (rd16(sb + 0x28) != MCV_PAGE || rd16(sb + 0x2A) != 2u)
		return MCV_ERR_GEOMETRY; /* only 512-byte pages, 1024-byte clusters */
	ppb = rd16(sb + 0x2C);
	if (ppb == 0 || (ppb & 1u))
		return MCV_ERR_GEOMETRY;
	v->clusters_per_card = rd32(sb + 0x30);
	if ((uint64_t)v->clusters_per_card * 2u != pages)
		return MCV_ERR_GEOMETRY;
	v->alloc_offset = rd32(sb + 0x34);
	if (v->alloc_offset == 0 || v->alloc_offset >= v->clusters_per_card)
		return MCV_ERR_GEOMETRY;
	if (rd32(sb + 0x3C) != 0)
		return MCV_ERR_GEOMETRY; /* root directory must start at relative cluster 0 */
	for (i = 0; i < 32; i++)
		v->ifc_list[i] = rd32(sb + 0x50 + i * 4u);
	v->cardtype = sb[0x150];
	v->cardflags = sb[0x151];

	/* allocatable range: never trust a single field */
	usable = v->clusters_per_card - v->alloc_offset;
	if (rd32(sb + 0x38) != 0 && rd32(sb + 0x38) < usable)
		usable = rd32(sb + 0x38);
	bb2 = rd32(sb + 0x44); /* backup erase block: the data area ends before it */
	if (bb2 != 0 && bb2 < 0x40000000u / 16u) {
		uint64_t limit = (uint64_t)bb2 * (ppb / 2u);

		if (limit > v->alloc_offset && limit - v->alloc_offset < usable)
			usable = (uint32_t)(limit - v->alloc_offset);
	}
	if (usable == 0)
		return MCV_ERR_GEOMETRY;
	v->alloc_usable = usable;

	/* the FAT must be reachable; cluster 0 holds the root directory, so its entry is allocated */
	{
		uint32_t fat0;

		r = fatGet(v, 0, &fat0);
		if (r != MCV_OK)
			return r == MCV_ERR_IO ? r : MCV_ERR_CORRUPT;
		if (!(fat0 & 0x80000000u))
			return MCV_ERR_CORRUPT;
	}

	/* a formatted card starts its root directory with "." and ".." */
	r = dirEntry(v, 0, 0, &e0);
	if (r != MCV_OK)
		return r == MCV_ERR_IO ? r : MCV_ERR_CORRUPT;
	r = dirEntry(v, 0, 1, &e1);
	if (r != MCV_OK)
		return r == MCV_ERR_IO ? r : MCV_ERR_CORRUPT;
	if (strcmp(e0.name, ".") != 0 || strcmp(e1.name, "..") != 0 || e0.length < 2u)
		return MCV_ERR_CORRUPT;
	return MCV_OK;
}

/* Fills files/bytes/title for one save directory; leaves zeros if it is damaged. */
static void describeSave(McView *v, uint32_t first, uint32_t count, McViewSave *s)
{
	uint32_t i;
	DirEnt e;

	if (count > MCV_MAX_SAVE_ENTRIES)
		return;
	for (i = 2; i < count; i++) {
		if (dirEntry(v, first, i, &e) != MCV_OK)
			return;
		if (!(e.mode & MCV_MODE_EXISTS) || !(e.mode & MCV_MODE_FILE))
			continue;
		s->files++;
		if (s->bytes > 0xFFFFFFFFu - e.length)
			s->bytes = 0xFFFFFFFFu;
		else
			s->bytes += e.length;
		if (!s->has_icon_sys && nameIs(e.name, "icon.sys") && e.length >= MCV_ICON_SYS_MIN &&
		    e.cluster != MCV_END) {
			uint8_t hdr[MCV_ICON_SYS_MIN];

			if (chainRead(v, e.cluster, 0, hdr, sizeof(hdr)) == MCV_OK && !memcmp(hdr, "PS2D", 4)) {
				s->has_icon_sys = 1;
				s->title_break = (uint16_t)rd16(hdr + 6);
				memcpy(s->title, hdr + 192, 68);
				s->title[68] = 0;
				if (s->title_break > 68u)
					s->title_break = 0;
			}
		}
	}
}

int mcViewListSaves(McView *v, McViewSave *out, int max, int *total)
{
	DirEnt root, e;
	uint32_t i;
	int stored = 0, found = 0, r;

	if (!v || !total || max < 0 || (max > 0 && !out))
		return MCV_ERR_IO;
	r = dirEntry(v, 0, 0, &root);
	if (r != MCV_OK)
		return r;
	if (root.length > MCV_MAX_SAVE_ENTRIES)
		return MCV_ERR_CORRUPT;
	for (i = 2; i < root.length; i++) {
		McViewSave tmp;

		r = dirEntry(v, 0, i, &e);
		if (r == MCV_ERR_IO)
			return r;
		if (r != MCV_OK)
			break; /* the root chain is shorter than its length claims */
		if (!(e.mode & MCV_MODE_EXISTS) || !(e.mode & MCV_MODE_DIR))
			continue;
		if (e.name[0] == 0)
			continue;
		found++;
		if (stored >= max)
			continue;
		memset(&tmp, 0, sizeof(tmp));
		memcpy(tmp.name, e.name, 32);
		tmp.name[32] = 0;
		tmp.is_ps1 = (e.mode & MCV_MODE_PS1) ? 1 : 0;
		tmp.locked = (e.mode & MCV_MODE_NOCOPY) ? 1 : 0;
		/* the entry's length is the entry count of the save directory, "." and ".." included */
		if (e.cluster < v->alloc_usable)
			describeSave(v, e.cluster, e.length, &tmp);
		out[stored++] = tmp;
	}
	*total = found;
	return stored;
}

int mcViewFreeClusters(McView *v, uint32_t *free_clusters, uint32_t *total_clusters)
{
	uint32_t i, val, freec = 0;
	int r;

	if (!v || !free_clusters || !total_clusters)
		return MCV_ERR_IO;
	for (i = 0; i < v->alloc_usable; i++) {
		r = fatGet(v, i, &val);
		if (r != MCV_OK)
			return r;
		if (!(val & 0x80000000u))
			freec++;
	}
	*free_clusters = freec;
	*total_clusters = v->alloc_usable;
	return MCV_OK;
}

/* Sequential walk over the first count entries of a directory chain: one
 * cluster read per two entries, instead of re-walking the chain per entry. */
static int walkDir(McView *v, uint32_t first, uint32_t count, McWalkFn fn, void *ctx)
{
	uint8_t raw[MCV_CLUSTER];
	uint32_t idx = first, i;
	int r;

	if (count > MCV_MAX_SAVE_ENTRIES)
		return MCV_ERR_CORRUPT;
	for (i = 0; i < count; i++) {
		if ((i & 1u) == 0) {
			if (i > 0) {
				r = chainNext(v, idx, &idx);
				if (r != MCV_OK)
					return r;
			}
			if (idx == MCV_END || idx >= v->alloc_usable)
				return MCV_ERR_CORRUPT;
			r = readCluster(v, v->alloc_offset + idx, raw);
			if (r != MCV_OK)
				return r;
		}
		r = fn(v, i, raw + (i & 1u) * MCV_ENT, ctx);
		if (r != MCV_OK)
			return r;
	}
	return MCV_OK;
}

static int arcadeTitleEntry(McView *v, uint32_t i, const uint8_t *raw, void *ctx)
{
	static const char marker[] = "#PS2 Arcade Title.txt";
	static const char id_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
	McViewArcade *arcade = ctx;
	char text[256];
	const char *line, *id, *end;
	uint32_t mode = rd16(raw), len = rd32(raw + 4);
	size_t id_len;
	int r, cut;

	if (i < 2 || (mode & (MCV_MODE_EXISTS | MCV_MODE_FILE | MCV_MODE_DIR)) != (MCV_MODE_EXISTS | MCV_MODE_FILE) ||
	    !nameIs((const char *)raw + 0x40, "title.txt") || len < sizeof(marker))
		return MCV_OK;
	cut = len >= sizeof(text);
	if (cut)
		len = sizeof(text) - 1; /* a longer file is checked by its start */
	r = chainRead(v, rd32(raw + 0x10), 0, text, len);
	if (r != MCV_OK)
		return r;
	text[len] = '\0';
	line = text + sizeof(marker) - 1;
	line += strspn(line, " \t");
	if (memcmp(text, marker, sizeof(marker) - 1) != 0 || (*line != '\r' && *line != '\n'))
		return MCV_OK;
	while (*line) {
		line += strspn(line, "\r\n");
		if (strncmp(line, "TITLE:", 6) == 0) {
			id = line + 6;
			id += strspn(id, " \t");
			id_len = strspn(id, id_chars);
			end = id + id_len;
			end += strspn(end, " \t");
			if (id_len == 0 || id_len >= sizeof(arcade->title_id) || (*end && *end != '\r' && *end != '\n') ||
			    (!*end && cut))
				return MCV_OK;
			memcpy(arcade->title_id, id, id_len);
			arcade->title_id[id_len] = '\0';
			return 1;
		}
		line += strcspn(line, "\r\n");
	}
	return MCV_OK;
}

int mcViewGetArcade(McView *v, McViewArcade *arcade)
{
	/* IDs and names from the PCSX2x6 arcade game index:
	 * https://github.com/PS2Homebrew-arcade/pcsx2x6/blob/253df1c6c0729fb681303c3c0716aa8fcbf698ac/bin/resources/GameIndex.yaml
	 * Technic Beat reused Vampire Night dongles. NM10003 is PCSX2x6's alternate ID. */
	static const struct {
		char id[8];
		const char *name;
	} games[] = {
		{"NM00001", "Ridge Racer V - Arcade Battle"},
		{"NM00002", "Bloody Roar 3"},
		{"NM00003", "Vampire Night / Technic Beat"},
		{"NM10003", "Technic Beat"},
		{"NM00004", "Tekken 4"},
		{"NM00005", "Wangan Midnight R"},
		{"NM00006", "Smash Court Pro Tournament"},
		{"NM00007", "Soul Calibur II"},
		{"NM00008", "Wangan Midnight"},
		{"NM00009", "Netchuu! Pro Baseball 2002"},
		{"NM00010", "Battle Gear 3"},
		{"NM00011", "Pride GP 2003"},
		{"NM00012", "Time Crisis 3"},
		{"NM00013", "Mobile Suit Gundam Zeta - A.E.U.G. vs. Titans"},
		{"NM00014", "Dragon Chronicle - Legendary Master Ark"},
		{"NM00015", "Battle Gear 3 Tuned"},
		{"NM00016", "Zoids Infinity"},
		{"NM00017", "Mobile Suit Gundam Zeta - A.E.U.G. vs. Titans DX"},
		{"NM00018", "Capcom Fighting Jam"},
		{"NM00019", "Tekken 5"},
		{"NM00020", "Dragon Chronicle Online - Great Sky Battle"},
		{"NM00021", "Cobra - The Arcade"},
		{"NM00022", "The IDOLM@STER"},
		{"NM00023", "Taiko Drum Master 7"},
		{"NM00024", "Mobile Suit Gundam SEED - Federation vs. Z.A.F.T."},
		{"NM00025", "Zoids Infinity - EX"},
		{"NM00026", "Tekken 5 - Dark Resurrection"},
		{"NM00027", "Super Dragon Ball Z"},
		{"NM00028", "Druaga Online - The Story of Aon"},
		{"NM00029", "Kinnikuman Muscle Grand Prix"},
		{"NM00030", "Mobile Suit Gundam Quiz Warrior"},
		{"NM00031", "Soul Calibur III - Arcade Edition"},
		{"NM00032", "Time Crisis 4"},
		{"NM00033", "Taiko Drum Master 8"},
		{"NM00034", "Mobile Suit Gundam SEED Destiny - Federation vs. Z.A.F.T. II"},
		{"NM00035", "The Battle of YuYu Hakusho - Deathmatch! Dark Martial Arts Association"},
		{"NM00036", "Whole Brain Training With Everybody"},
		{"NM00037", "Quiz & Variety Suku Suku Inufuku 2 - More Suku Suku"},
		{"NM00038", "Taiko Drum Master 9"},
		{"NM00039", "MotoGP"},
		{"NM00040", "Kinnikuman Muscle Grand Prix 2"},
		{"NM00041", "Taiko Drum Master 10"},
		{"NM00042", "Sengoku Basara X"},
		{"NM00043", "Mobile Suit Gundam - Gundam vs. Gundam"},
		{"NM00044", "Taiko Drum Master 11"},
		{"NM00045", "Taiko Drum Master 11 Asian Edition Taiwan"},
		{"NM00046", "Taiko Drum Master 11 - Asian Edition"},
		{"NM00047", "Ace Driver 3 - Final Turn"},
		{"NM00048", "Fate - Unlimited Codes"},
		{"NM00051", "Taiko Drum Master 12"},
		{"NM00052", "Mobile Suit Gundam - Gundam vs. Gundam NEXT"},
		{"NM00053", "Taiko Drum Master 12 - Asian Edition Taiwan"},
		{"NM00054", "Taiko Drum Master 12 - Asian Edition"},
		{"NM00056", "Taiko Drum Master 13"},
		{"NM00057", "Taiko Drum Master 14"},
	};
	DirEnt root;
	size_t i;
	int r;

	if (!v || !arcade)
		return MCV_ERR_IO;
	memset(arcade, 0, sizeof(*arcade));
	r = dirEntry(v, 0, 0, &root);
	if (r != MCV_OK)
		return r;
	r = walkDir(v, 0, root.length, arcadeTitleEntry, arcade);
	if (r != 1)
		return r;
	for (i = 0; i < sizeof(games) / sizeof(games[0]); i++) {
		if (nameIs(arcade->title_id, games[i].id)) {
			arcade->game = games[i].name;
			break;
		}
	}
	return 1;
}

typedef struct FpWalk {
	McSha256 sha;
	uint32_t depth;
	uint32_t budget;
} FpWalk;

/* B?DATA-SYSTEM: the PS2 browser and OPL rewrite its history file when a game
 * starts, which says nothing about the user's saves. */
static int isSystemDir(const uint8_t *name)
{
	return name[0] == 'B' && name[1] >= 'A' && name[1] <= 'Z' &&
	       !memcmp(name + 2, "DATA-SYSTEM", 12); /* includes the NUL */
}

static int fpEntry(McView *v, uint32_t i, const uint8_t *raw, void *ctx)
{
	FpWalk *f = (FpWalk *)ctx;
	uint8_t rec[0x60];
	uint32_t mode = rd16(raw), length, cluster;
	int r;

	/* mode, length, times, first cluster, attributes and name */
	memcpy(rec, raw, sizeof(rec));
	if (i < 2) {
		/* "." and "..": times can move with any write below them; the
		 * entries that changed are hashed themselves. */
		memset(rec + 0x08, 0, 8);
		memset(rec + 0x18, 0, 8);
	} else if (f->depth == 0 && (mode & MCV_MODE_EXISTS) && isSystemDir(raw + 0x40)) {
		memset(rec + 2, 0, 0x40 - 2); /* only that it exists, and its name */
		mcSha256Update(&f->sha, rec, sizeof(rec));
		return MCV_OK;
	}
	mcSha256Update(&f->sha, rec, sizeof(rec));
	if (i < 2 || !(mode & MCV_MODE_EXISTS) || !(mode & MCV_MODE_DIR))
		return MCV_OK;

	if (raw[0x40] == '.' && (raw[0x41] == 0 || (raw[0x41] == '.' && raw[0x42] == 0)))
		return MCV_ERR_CORRUPT; /* "." or ".." past slot 1: a looped chain */
	length = rd32(raw + 4);
	cluster = rd32(raw + 0x10);
	if (f->depth + 1u >= MCV_FP_MAX_DEPTH || length > f->budget)
		return MCV_ERR_CORRUPT;
	f->budget -= length;
	mcSha256Update(&f->sha, "{", 1);
	f->depth++;
	r = walkDir(v, cluster, length, fpEntry, f);
	f->depth--;
	mcSha256Update(&f->sha, "}", 1);
	return r;
}

int mcViewFingerprint(McView *v, uint8_t out[MCV_FINGERPRINT_SIZE])
{
	uint8_t page[MCV_PAGE];
	DirEnt root;
	FpWalk f;
	int r;

	if (!v || !out)
		return MCV_ERR_IO;
	r = readPage(v, 0, page);
	if (r != MCV_OK)
		return r;
	r = dirEntry(v, 0, 0, &root);
	if (r != MCV_OK)
		return r;
	if (root.length > MCV_MAX_SAVE_ENTRIES)
		return MCV_ERR_CORRUPT;

	memset(&f, 0, sizeof(f));
	f.budget = MCV_FP_MAX_ENTRIES;
	mcSha256Init(&f.sha);
	mcSha256Update(&f.sha, "LSFP1", 5);
	mcSha256Update(&f.sha, page, 0x154); /* superblock: geometry, FAT list, card type */
	r = walkDir(v, 0, root.length, fpEntry, &f);
	if (r != MCV_OK)
		return r;
	mcSha256Final(&f.sha, out);
	return MCV_OK;
}

/* Low-level access for mc_card_write.c; see the header. */
int mcViewReadClusterRel(McView *v, uint32_t rel, uint8_t buf[1024])
{
	if (rel >= v->alloc_usable)
		return MCV_ERR_CORRUPT;
	return readCluster(v, v->alloc_offset + rel, buf);
}

int mcViewFatLocate(McView *v, uint32_t idx, uint32_t *fat_abs)
{
	uint32_t ind_index = idx / MCV_FAT_PER_CLUSTER;
	uint32_t dbl = ind_index / MCV_FAT_PER_CLUSTER;
	uint32_t ifc_cluster;
	int r;

	if (idx >= v->alloc_usable || dbl >= 32u)
		return MCV_ERR_CORRUPT;
	ifc_cluster = v->ifc_list[dbl];
	if (ifc_cluster == 0 || ifc_cluster >= v->clusters_per_card)
		return MCV_ERR_CORRUPT;
	r = loadCluster32(v, ifc_cluster, v->ifc_cache, &v->ifc_cache_cluster);
	if (r != MCV_OK)
		return r;
	*fat_abs = v->ifc_cache[ind_index % MCV_FAT_PER_CLUSTER];
	if (*fat_abs == 0 || *fat_abs >= v->clusters_per_card || *fat_abs >= v->alloc_offset)
		return MCV_ERR_CORRUPT; /* FAT clusters live below the data area */
	return MCV_OK;
}

int mcViewFatGet(McView *v, uint32_t idx, uint32_t *val)
{
	if (idx >= v->alloc_usable)
		return MCV_ERR_CORRUPT;
	return fatGet(v, idx, val);
}

int mcViewReadChain(McView *v, uint32_t first, uint32_t offset, void *dst, uint32_t len)
{
	return chainRead(v, first, offset, dst, len);
}

int mcViewWalkDir(McView *v, uint32_t first, uint32_t count, McWalkFn fn, void *ctx)
{
	return walkDir(v, first, count, fn, ctx);
}

void mcViewDropCaches(McView *v)
{
	v->ifc_cache_cluster = MCV_END;
	v->fat_cache_cluster = MCV_END;
}
