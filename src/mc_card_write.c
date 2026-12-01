//--------------------------------------------------------------
//File name:   mc_card_write.c
//Save copy and delete inside PS2 memory card images. See
//include/mc_card_write.h for the write order that keeps this crash-safe.
//--------------------------------------------------------------
#include <stdlib.h>
#include <string.h>
#include "mc_card_write.h"

#define CL 1024u
#define ENT 512u
#define M_EXISTS 0x8000u
#define M_DIR 0x0020u
#define M_NOCOPY 0x0008u
#define M_FILE 0x0010u
#define C_END 0xFFFFFFFFu
#define C_FREE 0x7FFFFFFFu
#define MAX_ENTRIES 4096u
#define MAX_DEPTH 8u

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}
static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* A name field is 32 bytes; a usable name is 1..31 printable ASCII bytes,
 * NUL-terminated, not "." or "..", without / \ * or ?. Real saves stay
 * well inside this; anything else is a damaged entry or a hostile .psu. */
int mcCardNameOk(const uint8_t *name)
{
	uint32_t n;

	for (n = 0; n < 32 && name[n]; n++)
		if (name[n] < 0x20 || name[n] > 0x7E || name[n] == '/' || name[n] == '\\' ||
		    name[n] == '*' || name[n] == '?')
			return 0;
	if (n == 0 || n == 32)
		return 0;
	if (name[0] == '.' && (n == 1 || (n == 2 && name[1] == '.')))
		return 0;
	return 1;
}

static int nameEq(const uint8_t *a, const char *b)
{
	return strncmp((const char *)a, b, 32) == 0;
}

/* Next cluster of a chain, strictly: the entry must be in use. */
static int nextOf(McView *v, uint32_t c, uint32_t *next)
{
	uint32_t val;
	int r = mcViewFatGet(v, c, &val);

	if (r != MCV_OK)
		return r;
	if (!(val & 0x80000000u))
		return MCV_ERR_CORRUPT;
	*next = (val == C_END) ? C_END : (val & 0x7FFFFFFFu);
	if (*next != C_END && *next >= v->alloc_usable)
		return MCV_ERR_CORRUPT;
	return MCV_OK;
}

/* The n-th cluster of a chain (0 = first). */
static int clusterAt(McView *v, uint32_t first, uint32_t n, uint32_t *out)
{
	uint32_t c = first;
	int r;

	if (c >= v->alloc_usable)
		return MCV_ERR_CORRUPT;
	while (n-- > 0) {
		r = nextOf(v, c, &c);
		if (r != MCV_OK)
			return r;
		if (c == C_END)
			return MCV_ERR_CORRUPT;
	}
	*out = c;
	return MCV_OK;
}

/* ---------------------------------------------------------------- reading */

typedef struct RootFind {
	const char *name;
	int64_t found;       /* index of the live folder entry with that name, or -1 */
	uint32_t free_slot;  /* first unused slot at index >= 2, or the root length */
	uint32_t length;
	uint8_t entry[ENT];
} RootFind;

static int rootFindCb(McView *v, uint32_t i, const uint8_t *raw, void *ctx)
{
	RootFind *f = (RootFind *)ctx;
	uint32_t mode = rd16(raw);

	(void)v;
	if (i < 2)
		return MCV_OK;
	if (!(mode & M_EXISTS)) {
		if (f->free_slot == f->length)
			f->free_slot = i;
		return MCV_OK;
	}
	if (f->found < 0 && nameEq(raw + 0x40, f->name)) {
		f->found = i;
		memcpy(f->entry, raw, ENT);
	}
	return MCV_OK;
}

static int rootLength(McView *v, uint32_t *length)
{
	uint8_t buf[CL];
	int r = mcViewReadClusterRel(v, 0, buf);

	if (r != MCV_OK)
		return r;
	*length = rd32(buf + 4);
	if (*length < 2 || *length > MAX_ENTRIES)
		return MCV_ERR_CORRUPT;
	return MCV_OK;
}

static int rootFind(McView *v, const char *name, RootFind *f)
{
	int r;

	memset(f, 0, sizeof(*f));
	f->name = name;
	f->found = -1;
	r = rootLength(v, &f->length);
	if (r != MCV_OK)
		return r;
	f->free_slot = f->length;
	return mcViewWalkDir(v, 0, f->length, rootFindCb, f);
}

typedef struct SaveScan {
	McSaveData *s;
	uint32_t nfiles;
	uint32_t capacity;
	int fill;
	int bad;
} SaveScan;

static int saveScanCb(McView *v, uint32_t i, const uint8_t *raw, void *ctx)
{
	SaveScan *sc = (SaveScan *)ctx;
	uint32_t mode = rd16(raw);

	(void)v;
	if (i == 0 || i == 1) {
		if (sc->fill)
			memcpy(i == 0 ? sc->s->dot : sc->s->dotdot, raw, ENT);
		return MCV_OK;
	}
	if (!(mode & M_EXISTS))
		return MCV_OK; /* a deleted file's slot */
	if (mode & M_DIR) {
		sc->bad = MCW_ERR_UNSUPPORTED;
		return MCW_ERR_UNSUPPORTED;
	}
	if (!(mode & M_FILE) || !mcCardNameOk(raw + 0x40)) {
		sc->bad = MCV_ERR_CORRUPT;
		return MCV_ERR_CORRUPT;
	}
	if (sc->fill && sc->nfiles >= sc->capacity)
		return MCV_ERR_CORRUPT; /* the folder grew between the two passes */
	if (sc->fill)
		memcpy(sc->s->files[sc->nfiles].entry, raw, ENT);
	sc->nfiles++;
	return MCV_OK;
}

void mcCardFreeSave(McSaveData *s)
{
	uint32_t i;

	if (!s)
		return;
	if (s->files) {
		for (i = 0; i < s->nfiles; i++)
			free(s->files[i].data);
		free(s->files);
	}
	memset(s, 0, sizeof(*s));
}

int mcCardFindSave(McView *v, const char *name)
{
	RootFind f;
	int r;

	if (!v || !name)
		return MCW_ERR_INVALID;
	r = rootFind(v, name, &f);
	if (r != MCV_OK)
		return r;
	return f.found < 0 ? MCW_ERR_NOT_FOUND : MCW_ERR_EXISTS;
}

int mcCardReadSave(McView *v, const char *name, McSaveData *out)
{
	RootFind f;
	SaveScan sc;
	uint32_t i, first, count;
	uint64_t total = 0;
	int r;

	if (!v || !name || !out)
		return MCW_ERR_INVALID;
	memset(out, 0, sizeof(*out));
	r = rootFind(v, name, &f);
	if (r != MCV_OK)
		return r;
	if (f.found < 0 || !(rd16(f.entry) & M_DIR))
		return MCW_ERR_NOT_FOUND;
	first = rd32(f.entry + 0x10);
	count = rd32(f.entry + 4);
	if (count < 2 || count > MAX_ENTRIES || first >= v->alloc_usable)
		return MCV_ERR_CORRUPT;
	memcpy(out->entry, f.entry, ENT);

	memset(&sc, 0, sizeof(sc));
	sc.s = out;
	r = mcViewWalkDir(v, first, count, saveScanCb, &sc);
	if (r != MCV_OK)
		return sc.bad ? sc.bad : r;
	if (sc.nfiles > 0) {
		out->files = (McSaveFile *)calloc(sc.nfiles, sizeof(McSaveFile));
		if (!out->files)
			return MCW_ERR_NOMEM;
	}
	sc.capacity = sc.nfiles;
	sc.nfiles = 0;
	sc.fill = 1;
	r = mcViewWalkDir(v, first, count, saveScanCb, &sc);
	out->nfiles = sc.nfiles;
	if (r != MCV_OK) {
		mcCardFreeSave(out);
		return sc.bad ? sc.bad : r;
	}

	for (i = 0; i < out->nfiles; i++) {
		McSaveFile *fl = &out->files[i];
		uint32_t len = rd32(fl->entry + 4);

		total += len;
		if (total > (uint64_t)v->alloc_usable * CL) {
			mcCardFreeSave(out);
			return MCV_ERR_CORRUPT;
		}
		fl->size = len;
		fl->data = (uint8_t *)malloc(len ? len : 1);
		if (!fl->data) {
			mcCardFreeSave(out);
			return MCW_ERR_NOMEM;
		}
		if (len) {
			r = mcViewReadChain(v, rd32(fl->entry + 0x10), 0, fl->data, len);
			if (r != MCV_OK) {
				mcCardFreeSave(out);
				return r;
			}
		}
	}
	return MCW_OK;
}

uint32_t mcCardSaveClusters(const McSaveData *s)
{
	uint32_t i, n = (s->nfiles + 2u + 1u) / 2u; /* the save's own directory */

	for (i = 0; i < s->nfiles; i++)
		n += (s->files[i].size + CL - 1u) / CL;
	return n;
}

/* ---------------------------------------------------------------- writing */

typedef struct FatPatch {
	uint32_t abs;
	uint32_t val[256];
} FatPatch;

typedef struct Writer {
	McView *v;
	McWriteFn write;
	void *ctx;
	FatPatch *fat;
	uint32_t nfat;
	uint32_t scan;
} Writer;

static int writerPatch(Writer *w, uint32_t abs, FatPatch **out)
{
	uint8_t raw[CL];
	FatPatch *grown;
	uint32_t i;
	int r;

	for (i = 0; i < w->nfat; i++) {
		if (w->fat[i].abs == abs) {
			*out = &w->fat[i];
			return MCV_OK;
		}
	}
	r = w->v->src.read(w->v->src.ctx, (uint64_t)abs * CL, raw, CL);
	if (r != 0)
		return MCV_ERR_IO;
	grown = (FatPatch *)realloc(w->fat, (w->nfat + 1u) * sizeof(FatPatch));
	if (!grown)
		return MCW_ERR_NOMEM;
	w->fat = grown;
	w->fat[w->nfat].abs = abs;
	for (i = 0; i < 256; i++)
		w->fat[w->nfat].val[i] = rd32(raw + i * 4u);
	*out = &w->fat[w->nfat++];
	return MCV_OK;
}

static int writerFatGet(Writer *w, uint32_t idx, uint32_t *val)
{
	uint32_t abs, i;
	int r = mcViewFatLocate(w->v, idx, &abs);

	if (r != MCV_OK)
		return r;
	for (i = 0; i < w->nfat; i++) {
		if (w->fat[i].abs == abs) {
			*val = w->fat[i].val[idx % 256u];
			return MCV_OK;
		}
	}
	return mcViewFatGet(w->v, idx, val);
}

static int writerFatSet(Writer *w, uint32_t idx, uint32_t val)
{
	FatPatch *p;
	uint32_t abs;
	int r = mcViewFatLocate(w->v, idx, &abs);

	if (r != MCV_OK)
		return r;
	r = writerPatch(w, abs, &p);
	if (r != MCV_OK)
		return r;
	p->val[idx % 256u] = val;
	return MCV_OK;
}

/* Takes the lowest free cluster and marks it end-of-chain, in memory only. */
static int writerAlloc(Writer *w, uint32_t *out)
{
	uint32_t c, val;
	int r;

	for (c = w->scan; c < w->v->alloc_usable; c++) {
		r = writerFatGet(w, c, &val);
		if (r != MCV_OK)
			return r;
		if (!(val & 0x80000000u)) {
			r = writerFatSet(w, c, C_END);
			if (r != MCV_OK)
				return r;
			w->scan = c + 1u;
			*out = c;
			return MCV_OK;
		}
	}
	return MCW_ERR_FULL;
}

static int writerChain(Writer *w, uint32_t n, uint32_t *chain)
{
	uint32_t i;
	int r;

	for (i = 0; i < n; i++) {
		r = writerAlloc(w, &chain[i]);
		if (r != MCV_OK)
			return r;
		if (i > 0) {
			r = writerFatSet(w, chain[i - 1], 0x80000000u | chain[i]);
			if (r != MCV_OK)
				return r;
		}
	}
	return MCV_OK;
}

static int writeAt(Writer *w, uint64_t offset, const void *buf, uint32_t len)
{
	return w->write(w->ctx, offset, buf, len) == 0 ? MCV_OK : MCV_ERR_IO;
}

static int writeCluster(Writer *w, uint32_t rel, const uint8_t *buf)
{
	return writeAt(w, (uint64_t)(w->v->alloc_offset + rel) * CL, buf, CL);
}

/* One directory entry is one 512-byte page. */
static int writeEntry(Writer *w, uint32_t dir_first, uint32_t index, const uint8_t *ent)
{
	uint32_t c;
	int r = clusterAt(w->v, dir_first, index / 2u, &c);

	if (r != MCV_OK)
		return r;
	return writeAt(w, (uint64_t)(w->v->alloc_offset + c) * CL + (index % 2u) * ENT, ent, ENT);
}

static int writerFlush(Writer *w)
{
	uint8_t raw[CL];
	uint32_t i, j;
	int r;

	for (i = 0; i < w->nfat; i++) {
		for (j = 0; j < 256; j++)
			wr32(raw + j * 4u, w->fat[i].val[j]);
		r = writeAt(w, (uint64_t)w->fat[i].abs * CL, raw, CL);
		if (r != MCV_OK)
			return r;
	}
	mcViewDropCaches(w->v);
	return MCV_OK;
}

static void writerEnd(Writer *w)
{
	free(w->fat);
	w->fat = NULL;
	w->nfat = 0;
}

static int reopen(McView *v)
{
	McViewSource src = v->src;

	return mcViewOpen(v, &src);
}

static int validSave(const McSaveData *s)
{
	uint32_t i, j;
	uint64_t total = 0;

	if (!s || !mcCardNameOk(s->entry + 0x40) || s->nfiles > MAX_ENTRIES - 2u ||
	    (s->nfiles > 0 && !s->files))
		return 0;
	for (i = 0; i < s->nfiles; i++) {
		const McSaveFile *f = &s->files[i];

		if (!mcCardNameOk(f->entry + 0x40) || (f->size > 0 && !f->data))
			return 0;
		total += f->size;
		for (j = 0; j < i; j++)
			if (!strncmp((const char *)f->entry + 0x40, (const char *)s->files[j].entry + 0x40, 32))
				return 0;
	}
	return total <= 128ull * 1024ull * 1024ull;
}

static int sameSave(const McSaveData *a, const McSaveData *b)
{
	uint32_t i;

	if (a->nfiles != b->nfiles || strncmp((const char *)a->entry + 0x40, (const char *)b->entry + 0x40, 32))
		return 0;
	for (i = 0; i < a->nfiles; i++) {
		const McSaveFile *x = &a->files[i], *y = &b->files[i];

		if (x->size != y->size || strncmp((const char *)x->entry + 0x40, (const char *)y->entry + 0x40, 32) ||
		    (rd16(x->entry) | M_EXISTS | M_FILE) != rd16(y->entry) ||
		    (x->size && memcmp(x->data, y->data, x->size)))
			return 0;
	}
	return 1;
}

int mcCardWriteSave(McView *v, McWriteFn write, void *wctx, const McSaveData *s)
{
	RootFind f;
	Writer w;
	McSaveData back;
	uint8_t *dirbuf = NULL, rootent[ENT], buf[CL];
	uint32_t *chain = NULL;
	uint32_t i, slot, need, freec, total, dir_n, dir_cl, last = 0, grow_c = C_END;
	uint32_t root_clusters, max_cl = 0;
	int grow = 0, r;
	char name[33];

	if (!v || !write || !s)
		return MCW_ERR_INVALID;
	if (v->page_stride != 512u)
		return MCW_ERR_UNSUPPORTED; /* ECC images would need their spare bytes rewritten */
	if (!validSave(s))
		return MCW_ERR_INVALID;
	memcpy(name, s->entry + 0x40, 32);
	name[32] = 0;

	/* Plan. Nothing below writes until the free-space check has passed. */
	r = rootFind(v, name, &f);
	if (r != MCV_OK)
		return r;
	if (f.found >= 0)
		return MCW_ERR_EXISTS;
	slot = f.free_slot;
	if (slot == f.length) {
		if (f.length + 1u > MAX_ENTRIES)
			return MCW_ERR_FULL;
		root_clusters = (f.length + 1u) / 2u; /* clusters holding the current entries */
		if (slot % 2u == 0) {
			/* The new slot starts a cluster: reuse one the chain already has, or grow it. */
			r = clusterAt(v, 0, root_clusters - 1u, &last);
			if (r != MCV_OK)
				return r;
			r = nextOf(v, last, &grow_c);
			if (r != MCV_OK)
				return r;
			grow = (grow_c == C_END);
		}
	}
	dir_n = s->nfiles + 2u;
	dir_cl = (dir_n + 1u) / 2u;
	need = mcCardSaveClusters(s) + (grow ? 1u : 0u);
	r = mcViewFreeClusters(v, &freec, &total);
	if (r != MCV_OK)
		return r;
	if (freec < need)
		return MCW_ERR_FULL;

	for (i = 0; i < s->nfiles; i++)
		if ((s->files[i].size + CL - 1u) / CL > max_cl)
			max_cl = (s->files[i].size + CL - 1u) / CL;
	if (dir_cl > max_cl)
		max_cl = dir_cl;
	chain = (uint32_t *)malloc(max_cl * sizeof(uint32_t));
	dirbuf = (uint8_t *)calloc(dir_cl, CL);
	if (!chain || !dirbuf) {
		free(chain);
		free(dirbuf);
		return MCW_ERR_NOMEM;
	}
	memset(&w, 0, sizeof(w));
	w.v = v;
	w.write = write;
	w.ctx = wctx;
	w.scan = 1;

	/* 1. File data into free clusters: invisible until the FAT and the entry exist. */
	for (i = 0; i < s->nfiles && r == MCV_OK; i++) {
		const McSaveFile *fl = &s->files[i];
		uint32_t n = (fl->size + CL - 1u) / CL, k;
		uint8_t *ent = dirbuf + (2u + i) * ENT;

		memcpy(ent, fl->entry, ENT);
		wr16(ent, rd16(fl->entry) | M_EXISTS | M_FILE);
		wr32(ent + 4, fl->size);
		wr32(ent + 0x10, C_END);
		wr32(ent + 0x14, 0);
		if (n == 0)
			continue;
		r = writerChain(&w, n, chain);
		for (k = 0; k < n && r == MCV_OK; k++) {
			uint32_t off = k * CL, len = fl->size - off > CL ? CL : fl->size - off;

			memset(buf, 0, CL);
			memcpy(buf, fl->data + off, len);
			r = writeCluster(&w, chain[k], buf);
		}
		wr32(ent + 0x10, chain[0]);
	}

	/* 2. The save's directory: "." points back at its root slot. */
	if (r == MCV_OK)
		r = writerChain(&w, dir_cl, chain);
	if (r == MCV_OK) {
		memcpy(dirbuf, s->dot, ENT);
		wr16(dirbuf, rd16(s->dot) | M_EXISTS | M_DIR);
		wr32(dirbuf + 0x10, 0);
		wr32(dirbuf + 0x14, slot);
		memcpy(dirbuf + 0x40, ".\0", 2);
		memcpy(dirbuf + ENT, s->dotdot, ENT);
		wr16(dirbuf + ENT, rd16(s->dotdot) | M_EXISTS | M_DIR);
		memcpy(dirbuf + ENT + 0x40, "..\0", 3);
		for (i = 0; i < dir_cl && r == MCV_OK; i++)
			r = writeCluster(&w, chain[i], dirbuf + i * CL);
	}

	/* 3. Its root entry. */
	memcpy(rootent, s->entry, ENT);
	wr16(rootent, rd16(s->entry) | M_EXISTS | M_DIR);
	wr32(rootent + 4, dir_n);
	wr32(rootent + 0x10, r == MCV_OK ? chain[0] : C_END);
	wr32(rootent + 0x14, 0);
	if (r == MCV_OK && grow) {
		r = writerAlloc(&w, &grow_c);
		if (r == MCV_OK) {
			memset(buf, 0, CL);
			memcpy(buf, rootent, ENT); /* unreachable until the root length grows */
			r = writeCluster(&w, grow_c, buf);
		}
		if (r == MCV_OK)
			r = writerFatSet(&w, last, 0x80000000u | grow_c);
	}

	/* 4. FAT. A failure from here on leaves lost clusters, not a broken save. */
	if (r == MCV_OK)
		r = writerFlush(&w);
	writerEnd(&w);
	free(chain);
	free(dirbuf);
	if (r != MCV_OK) {
		mcViewDropCaches(v);
		return r;
	}

	/* 5. Publish with one page. */
	if (slot < f.length) {
		r = writeEntry(&w, 0, slot, rootent);
	} else {
		if (!grow)
			r = writeEntry(&w, 0, slot, rootent);
		if (r == MCV_OK)
			r = mcViewReadClusterRel(v, 0, buf);
		if (r == MCV_OK) {
			wr32(buf + 4, f.length + 1u);
			r = writeAt(&w, (uint64_t)v->alloc_offset * CL, buf, ENT);
		}
	}
	mcViewDropCaches(v);
	if (r != MCV_OK)
		return r;

	/* 6. Read it back through a fresh view. */
	r = reopen(v);
	if (r != MCV_OK)
		return MCW_ERR_VERIFY;
	r = mcCardReadSave(v, name, &back);
	if (r != MCW_OK)
		return MCW_ERR_VERIFY;
	r = sameSave(s, &back) ? MCW_OK : MCW_ERR_VERIFY;
	mcCardFreeSave(&back);
	return r;
}

/* ---------------------------------------------------------------- deleting */

typedef struct Marks {
	uint8_t *bits;
	uint32_t n;
	uint32_t depth;
	int dup; /* a cluster was reached twice */
} Marks;

static int markChain(McView *v, Marks *m, uint32_t first)
{
	uint32_t c = first, steps = 0;
	int r;

	while (c != C_END) {
		if (c >= m->n || ++steps > m->n)
			return MCV_ERR_CORRUPT;
		if (m->bits[c / 8u] & (1u << (c % 8u)))
			m->dup = 1;
		m->bits[c / 8u] |= (uint8_t)(1u << (c % 8u));
		r = nextOf(v, c, &c);
		if (r != MCV_OK)
			return r;
	}
	return MCV_OK;
}

static int markDirCb(McView *v, uint32_t i, const uint8_t *raw, void *ctx);

static int markDir(McView *v, Marks *m, uint32_t first, uint32_t count)
{
	int r;

	if (count < 2 || count > MAX_ENTRIES || m->depth >= MAX_DEPTH)
		return MCV_ERR_CORRUPT;
	r = markChain(v, m, first);
	if (r != MCV_OK)
		return r;
	m->depth++;
	r = mcViewWalkDir(v, first, count, markDirCb, m);
	m->depth--;
	return r;
}

static int markDirCb(McView *v, uint32_t i, const uint8_t *raw, void *ctx)
{
	Marks *m = (Marks *)ctx;
	uint32_t mode = rd16(raw), first = rd32(raw + 0x10);

	if (i < 2 || !(mode & M_EXISTS))
		return MCV_OK;
	if (mode & M_DIR)
		return markDir(v, m, first, rd32(raw + 4));
	if (rd32(raw + 4) == 0 || first == C_END)
		return MCV_OK;
	return markChain(v, m, first);
}

typedef struct OthersCtx {
	Marks *m;
	int64_t skip;
} OthersCtx;

static int othersCb(McView *v, uint32_t i, const uint8_t *raw, void *ctx)
{
	OthersCtx *o = (OthersCtx *)ctx;

	if ((int64_t)i == o->skip)
		return MCV_OK;
	return markDirCb(v, i, raw, o->m);
}

/* The clusters of the save found in f, in mine (caller frees mine->bits when
 * MCV_OK). MCV_ERR_CORRUPT when any of them is used twice inside the save or
 * also belongs to another save or the root directory: changing or freeing
 * them would damage that other data. */
static int saveClusters(McView *v, const RootFind *f, Marks *mine)
{
	Marks others;
	OthersCtx o;
	uint32_t c;
	int r;

	memset(mine, 0, sizeof(*mine));
	memset(&others, 0, sizeof(others));
	mine->n = others.n = v->alloc_usable;
	mine->bits = (uint8_t *)calloc((v->alloc_usable + 7u) / 8u, 1);
	others.bits = (uint8_t *)calloc((v->alloc_usable + 7u) / 8u, 1);
	if (!mine->bits || !others.bits) {
		free(mine->bits);
		free(others.bits);
		mine->bits = NULL;
		return MCW_ERR_NOMEM;
	}
	r = markDir(v, mine, rd32(f->entry + 0x10), rd32(f->entry + 4));
	if (r == MCV_OK && mine->dup)
		r = MCV_ERR_CORRUPT;
	if (r == MCV_OK)
		r = markChain(v, &others, 0); /* the root directory itself */
	if (r == MCV_OK) {
		o.m = &others;
		o.skip = f->found;
		others.depth = 1;
		r = mcViewWalkDir(v, 0, f->length, othersCb, &o);
	}
	for (c = 0; r == MCV_OK && c < v->alloc_usable; c++)
		if ((mine->bits[c / 8u] & others.bits[c / 8u]) & (1u << (c % 8u)))
			r = MCV_ERR_CORRUPT;
	free(others.bits);
	if (r != MCV_OK) {
		free(mine->bits);
		mine->bits = NULL;
	}
	return r;
}

int mcCardDeleteSave(McView *v, McWriteFn write, void *wctx, const char *name)
{
	RootFind f;
	Writer w;
	Marks mine;
	uint8_t ent[ENT];
	uint32_t c;
	int r;

	if (!v || !write || !name)
		return MCW_ERR_INVALID;
	if (v->page_stride != 512u)
		return MCW_ERR_UNSUPPORTED;
	r = rootFind(v, name, &f);
	if (r != MCV_OK)
		return r;
	if (f.found < 0 || !(rd16(f.entry) & M_DIR))
		return MCW_ERR_NOT_FOUND;

	r = saveClusters(v, &f, &mine);
	if (r != MCV_OK)
		return r;

	memset(&w, 0, sizeof(w));
	w.v = v;
	w.write = write;
	w.ctx = wctx;

	/* 1. The save disappears with one page. */
	memcpy(ent, f.entry, ENT);
	wr16(ent, rd16(ent) & ~M_EXISTS);
	r = writeEntry(&w, 0, (uint32_t)f.found, ent);

	/* 2. Then its clusters are freed. A failure here leaves lost clusters only. */
	for (c = 0; r == MCV_OK && c < v->alloc_usable; c++)
		if (mine.bits[c / 8u] & (1u << (c % 8u)))
			r = writerFatSet(&w, c, C_FREE);
	free(mine.bits);
	if (r == MCV_OK)
		r = writerFlush(&w);
	writerEnd(&w);
	mcViewDropCaches(v);
	if (r != MCV_OK)
		return r;

	/* 3. Check. */
	r = reopen(v);
	if (r != MCV_OK)
		return MCW_ERR_VERIFY;
	r = rootFind(v, name, &f);
	if (r != MCV_OK || f.found >= 0)
		return MCW_ERR_VERIFY;
	return MCW_OK;
}

int mcCardSetProtection(McView *v, McWriteFn write, void *wctx, const char *name, int lock)
{
	RootFind f;
	Writer w;
	Marks isolated;
	uint8_t ent[ENT], dot[CL];
	uint32_t first, want;
	int r, dot_ok;

	if (!v || !write || !name)
		return MCW_ERR_INVALID;
	if (v->page_stride != 512u)
		return MCW_ERR_UNSUPPORTED;
	r = rootFind(v, name, &f);
	if (r != MCV_OK)
		return r;
	if (f.found < 0 || !(rd16(f.entry) & M_DIR))
		return MCW_ERR_NOT_FOUND;
	first = rd32(f.entry + 0x10);
	want = lock ? M_NOCOPY : 0;
	r = saveClusters(v, &f, &isolated); /* the "." entry's cluster must be this save's alone */
	if (r != MCV_OK)
		return r;
	free(isolated.bits);

	memset(&w, 0, sizeof(w));
	w.v = v;
	w.write = write;
	w.ctx = wctx;

	/* 1. The save's own "." entry, when it is the usual one, so both agree. A
	 * read error stops here, before anything is written. */
	r = mcViewReadClusterRel(v, first, dot);
	if (r != MCV_OK)
		return r;
	dot_ok = (rd16(dot) & M_DIR) && (rd16(dot) & M_EXISTS);
	if (dot_ok && (rd16(dot) & M_NOCOPY) != want) {
		memcpy(ent, dot, ENT);
		wr16(ent, (rd16(ent) & ~M_NOCOPY) | want);
		r = writeEntry(&w, first, 0, ent);
	}
	/* 2. The entry that lists the save: this is the one that counts. */
	if (r == MCV_OK && (rd16(f.entry) & M_NOCOPY) != want) {
		memcpy(ent, f.entry, ENT);
		wr16(ent, (rd16(ent) & ~M_NOCOPY) | want);
		r = writeEntry(&w, 0, (uint32_t)f.found, ent);
	}
	writerEnd(&w);
	mcViewDropCaches(v);
	if (r != MCV_OK)
		return r;

	/* 3. Check. */
	r = reopen(v);
	if (r != MCV_OK)
		return MCW_ERR_VERIFY;
	r = rootFind(v, name, &f);
	if (r != MCV_OK || f.found < 0 || (rd16(f.entry) & M_NOCOPY) != want)
		return MCW_ERR_VERIFY;
	if (dot_ok && (mcViewReadClusterRel(v, first, dot) != MCV_OK || (rd16(dot) & M_NOCOPY) != want))
		return MCW_ERR_VERIFY;
	return MCW_OK;
}

typedef struct FileFind {
	const char *name;
	int64_t found;
	uint8_t entry[ENT];
} FileFind;

static int fileFindCb(McView *v, uint32_t i, const uint8_t *raw, void *ctx)
{
	FileFind *f = (FileFind *)ctx;
	uint32_t mode = rd16(raw);

	(void)v;
	if (i < 2 || !(mode & M_EXISTS) || !(mode & M_FILE) || f->found >= 0)
		return MCV_OK;
	if (nameEq(raw + 0x40, f->name)) {
		f->found = i;
		memcpy(f->entry, raw, ENT);
	}
	return MCV_OK;
}

int mcCardPatchFile(McView *v, McWriteFn write, void *wctx, const char *save, const char *file,
                    const uint8_t *data, uint32_t len)
{
	RootFind f;
	FileFind ff;
	Writer w;
	Marks isolated;
	uint8_t cl[CL], *back;
	uint32_t first, count, start, off, k, c, n;
	int r;

	if (!v || !write || !save || !file || !data)
		return MCW_ERR_INVALID;
	if (v->page_stride != 512u)
		return MCW_ERR_UNSUPPORTED;
	r = rootFind(v, save, &f);
	if (r != MCV_OK)
		return r;
	if (f.found < 0 || !(rd16(f.entry) & M_DIR))
		return MCW_ERR_NOT_FOUND;
	first = rd32(f.entry + 0x10);
	count = rd32(f.entry + 4);
	if (count < 2 || count > MAX_ENTRIES || first >= v->alloc_usable)
		return MCV_ERR_CORRUPT;
	memset(&ff, 0, sizeof(ff));
	ff.name = file;
	ff.found = -1;
	r = mcViewWalkDir(v, first, count, fileFindCb, &ff);
	if (r != MCV_OK)
		return r;
	if (ff.found < 0)
		return MCW_ERR_NOT_FOUND;
	start = rd32(ff.entry + 0x10);
	if (len == 0 || rd32(ff.entry + 4) != len || start >= v->alloc_usable)
		return MCW_ERR_INVALID;
	r = saveClusters(v, &f, &isolated); /* no cluster shared with another file or save */
	if (r != MCV_OK)
		return r;
	free(isolated.bits);

	memset(&w, 0, sizeof(w));
	w.v = v;
	w.write = write;
	w.ctx = wctx;
	for (k = 0, off = 0; off < len; k++, off += CL) {
		r = clusterAt(v, start, k, &c);
		if (r == MCV_OK)
			r = mcViewReadClusterRel(v, c, cl);
		if (r != MCV_OK)
			return r;
		n = len - off < CL ? len - off : CL;
		if (memcmp(cl, data + off, n) == 0)
			continue; /* this cluster already holds these bytes */
		memcpy(cl, data + off, n); /* a last cluster keeps its bytes past the end of the file */
		r = writeCluster(&w, c, cl);
		if (r != MCV_OK) {
			mcViewDropCaches(v);
			return r;
		}
	}
	mcViewDropCaches(v);

	back = (uint8_t *)malloc(len);
	if (!back)
		return MCW_ERR_NOMEM;
	r = mcViewReadChain(v, start, 0, back, len);
	if (r != MCV_OK || memcmp(back, data, len) != 0)
		r = MCW_ERR_VERIFY;
	else
		r = MCW_OK;
	free(back);
	return r;
}

int mcCardSameSave(const McSaveData *a, const McSaveData *b)
{
	return a && b && sameSave(a, b);
}

/* ---------------------------------------------------------------- .psu */

/* A .psu is the save's directory written out in order: its root entry (length
 * = entries that follow), "." and "..", then each file's entry followed by its
 * data padded with 0xFF to a whole cluster. Entries use the card layout. */

static void psuEntry(uint8_t *out, const uint8_t *ent, uint32_t length)
{
	memcpy(out, ent, ENT);
	wr32(out + 4, length);
	memset(out + 0x10, 0, 8); /* cluster and dir_entry mean nothing outside a card */
	memset(out + 0x28, 0, 0x18);
	out[0x40 + 31] = 0;
	memset(out + 0x60, 0, ENT - 0x60);
}

uint32_t mcCardPsuSize(const McSaveData *s)
{
	uint32_t i, n = 3u * ENT;

	for (i = 0; i < s->nfiles; i++)
		n += ENT + (s->files[i].size + CL - 1u) / CL * CL;
	return n;
}

/* The .psu in order through emit, one piece at a time: entries, each file's
 * data straight from s, then its 0xFF padding. Nothing the size of the save
 * is allocated. */
int mcCardEmitPsu(const McSaveData *s, McEmitFn emit, void *ctx)
{
	uint8_t q[ENT];
	uint32_t i, pad;

	if (!s || !emit || !validSave(s))
		return MCW_ERR_INVALID;
	psuEntry(q, s->entry, s->nfiles + 2u);
	wr16(q, rd16(s->entry) | M_EXISTS | M_DIR);
	if (emit(ctx, q, ENT))
		return MCV_ERR_IO;
	psuEntry(q, s->dot, 0);
	wr16(q, rd16(s->dot) | M_EXISTS | M_DIR);
	memset(q + 0x40, 0, 32);
	q[0x40] = '.';
	if (emit(ctx, q, ENT))
		return MCV_ERR_IO;
	psuEntry(q, s->dotdot, 0);
	wr16(q, rd16(s->dotdot) | M_EXISTS | M_DIR);
	memset(q + 0x40, 0, 32);
	q[0x40] = q[0x41] = '.';
	if (emit(ctx, q, ENT))
		return MCV_ERR_IO;
	for (i = 0; i < s->nfiles; i++) {
		const McSaveFile *f = &s->files[i];
		psuEntry(q, f->entry, f->size);
		wr16(q, rd16(f->entry) | M_EXISTS | M_FILE);
		if (emit(ctx, q, ENT) || (f->size && emit(ctx, f->data, f->size)))
			return MCV_ERR_IO;
		memset(q, 0xFF, ENT); /* the padding to a whole cluster, at most two pieces */
		for (pad = (CL - f->size % CL) % CL; pad; pad -= pad > ENT ? ENT : pad)
			if (emit(ctx, q, pad > ENT ? ENT : pad))
				return MCV_ERR_IO;
	}
	return MCW_OK;
}

int mcEmitToBuffer(void *ctx, const uint8_t *buf, uint32_t len)
{
	McEmitBuffer *b = (McEmitBuffer *)ctx;

	if (len > b->size - b->used)
		return -1;
	memcpy(b->data + b->used, buf, len);
	b->used += len;
	return 0;
}

int mcCardSaveToPsu(const McSaveData *s, uint8_t **out, uint32_t *len)
{
	McEmitBuffer b;
	int r;

	if (!s || !out || !len || !validSave(s))
		return MCW_ERR_INVALID;
	b.size = mcCardPsuSize(s);
	b.used = 0;
	b.data = (uint8_t *)malloc(b.size);
	if (!b.data)
		return MCW_ERR_NOMEM;
	r = mcCardEmitPsu(s, mcEmitToBuffer, &b);
	if (r != MCW_OK || b.used != b.size) {
		free(b.data);
		return r != MCW_OK ? r : MCW_ERR_INVALID;
	}
	*out = b.data;
	*len = b.size;
	return MCW_OK;
}

int mcCardSaveFromPsu(const uint8_t *buf, uint32_t len, McSaveData *out)
{
	uint32_t count, i, pos;
	const uint8_t *h;

	if (!buf || !out)
		return MCW_ERR_INVALID;
	memset(out, 0, sizeof(*out));
	if (len < 3u * ENT)
		return MCW_ERR_INVALID;
	count = rd32(buf + 4);
	if ((rd16(buf) & (M_EXISTS | M_DIR)) != (M_EXISTS | M_DIR) || (rd16(buf) & M_FILE) ||
	    !mcCardNameOk(buf + 0x40) || count < 2u || count > MAX_ENTRIES)
		return MCW_ERR_INVALID;
	for (i = 1; i <= 2; i++) {
		h = buf + i * ENT;
		if ((rd16(h) & (M_EXISTS | M_DIR)) != (M_EXISTS | M_DIR) || (rd16(h) & M_FILE))
			return MCW_ERR_INVALID;
	}
	memcpy(out->entry, buf, ENT);
	memcpy(out->dot, buf + ENT, ENT);
	memcpy(out->dotdot, buf + 2u * ENT, ENT);
	out->nfiles = count - 2u;
	if (out->nfiles) {
		out->files = (McSaveFile *)calloc(out->nfiles, sizeof(McSaveFile));
		if (!out->files) {
			out->nfiles = 0;
			return MCW_ERR_NOMEM;
		}
	}
	pos = 3u * ENT;
	for (i = 0; i < out->nfiles; i++) {
		McSaveFile *f = &out->files[i];
		uint32_t size, padded;

		if (len - pos < ENT)
			goto bad;
		h = buf + pos;
		if (rd16(h) & M_DIR) {
			mcCardFreeSave(out);
			return MCW_ERR_UNSUPPORTED;
		}
		size = rd32(h + 4);
		if ((rd16(h) & (M_EXISTS | M_FILE)) != (M_EXISTS | M_FILE) || !mcCardNameOk(h + 0x40) ||
		    size > len - pos - ENT)
			goto bad;
		padded = (size + CL - 1u) / CL * CL;
		memcpy(f->entry, h, ENT);
		f->size = size;
		f->data = (uint8_t *)malloc(size ? size : 1);
		if (!f->data) {
			mcCardFreeSave(out);
			return MCW_ERR_NOMEM;
		}
		memcpy(f->data, h + ENT, size);
		/* the last file's padding may be cut short, nothing may follow it */
		if (padded > len - pos - ENT)
			padded = len - pos - ENT;
		pos += ENT + padded;
	}
	if (pos != len || !validSave(out))
		goto bad;
	return MCW_OK;
bad:
	mcCardFreeSave(out);
	return MCW_ERR_INVALID;
}

/* ---------------------------------------------------------------- formatting */

int mcCardReadIdentity(McView *v, uint8_t sb[512], uint8_t root[1024])
{
	if (!v || !sb || !root || v->src.read(v->src.ctx, 0, sb, ENT) != 0)
		return MCV_ERR_IO;
	return mcViewReadClusterRel(v, 0, root);
}

void mcCardBlankIdentity(uint8_t sb[512], uint8_t root[1024], const uint8_t stamp[8])
{
	static const char magic[] = "Sony PS2 Memory Card Format 1.2.0.0";
	uint32_t i;

	memset(sb, 0, ENT);
	memcpy(sb, magic, sizeof(magic) - 1u);
	wr16(sb + 0x28, ENT);   /* page length */
	wr16(sb + 0x2A, 2u);    /* pages per cluster */
	wr16(sb + 0x2C, 16u);   /* pages per erase block */
	wr16(sb + 0x2E, 0xFF00u);
	sb[0x150] = 2u;         /* PS2 card */
	sb[0x151] = 0x52u;      /* as mymc's format() and the PS2: erased flash reads as zero */

	/* "." is rwx, ".." is write/execute and hidden, both 0x0400 directories
	 * that exist. mcCardFormat fills in the length and clusters. */
	memset(root, 0, CL);
	for (i = 0; i < 2u; i++) {
		uint8_t *e = root + i * ENT;

		wr16(e, i == 0 ? (M_EXISTS | 0x0400u | M_DIR | 0x0007u) : (M_EXISTS | 0x2000u | 0x0400u | M_DIR | 0x0006u));
		if (stamp) {
			memcpy(e + 0x08, stamp, 8);
			memcpy(e + 0x18, stamp, 8);
		}
		e[0x40] = '.';
		e[0x41] = i == 0 ? 0 : '.';
	}
}

int mcGameIdValid(const char *id)
{
	int i;

	if (id == NULL)
		return 0;
	for (i = 0; i < 4; i++)
		if (id[i] < 'A' || id[i] > 'Z')
			return 0;
	if (id[4] != '-')
		return 0;
	for (i = 5; i < 10; i++)
		if (id[i] < '0' || id[i] > '9')
			return 0;
	return id[10] == 0;
}

int mcSaveGameId(const char *save_name, char id[11])
{
	char t[11];

	if (save_name == NULL || save_name[0] != 'B' || save_name[1] < 'A' || save_name[1] > 'Z' ||
	    strlen(save_name) < 12)
		return 0;
	memcpy(t, save_name + 2, 10);
	t[10] = 0;
	if (!mcGameIdValid(t))
		return 0;
	memcpy(id, t, 11);
	return 1;
}

int mcCardFormat(const uint8_t like_sb[512], const uint8_t like_root[1024], uint32_t size_mb, McWriteFn write,
                 void *wctx)
{
	enum { BATCH = 32 };
	uint8_t sb[ENT], root[CL], *buf;
	uint32_t n, ppb, cpb, first_ifc = 8u, alloc, fat_cl, ind, alloc_offset, blocks, good1, good2, alloc_end;
	uint32_t c, i, k, fill;
	int r = MCV_OK;

	if (!like_sb || !like_root || !write || (size_mb != 1u && size_mb != 2u && size_mb != 4u && size_mb != 8u && size_mb != 16u && size_mb != 32u &&
	     size_mb != 64u))
		return MCW_ERR_INVALID;
	memcpy(sb, like_sb, ENT);
	memcpy(root, like_root, CL);
	ppb = rd16(sb + 0x2C);
	if (ppb != 16u)
		return MCW_ERR_UNSUPPORTED; /* every PS2 and sd2psx card we know of */

	/* Geometry, as the PS2's own format lays it out: indirect FAT at 8,
	 * then the FAT, then data up to the two spare blocks at the end. */
	n = size_mb * 1024u;
	cpb = ppb / 2u;
	alloc = n - (first_ifc + 2u);
	fat_cl = (alloc + 255u) / 256u;
	ind = (fat_cl + 255u) / 256u;
	if (ind != 1u)
		return MCW_ERR_UNSUPPORTED;
	alloc_offset = first_ifc + ind + fat_cl;
	blocks = n / cpb;
	good1 = blocks - 1u;
	good2 = blocks - 2u;
	alloc_end = good2 * cpb - alloc_offset;

	/* Keep the source's identity bytes (version, card type and flags);
	 * replace every geometry field. */
	wr32(sb + 0x30, n);
	wr32(sb + 0x34, alloc_offset);
	wr32(sb + 0x38, alloc_end);
	wr32(sb + 0x3C, 0);
	wr32(sb + 0x40, good1);
	wr32(sb + 0x44, good2);
	memset(sb + 0x48, 0, 8);
	for (i = 0; i < 32u; i++) {
		wr32(sb + 0x50 + i * 4u, i == 0 ? first_ifc : 0u);
		wr32(sb + 0xD0 + i * 4u, 0xFFFFFFFFu);
	}
	memset(sb + 0x154, 0, ENT - 0x154);

	/* Root: the source's "." and ".." with an empty directory. */
	wr32(root + 4, 2);
	wr32(root + 0x10, 0);
	wr32(root + 0x14, 0);

	fill = (sb[0x151] & 0x10u) ? 0x00u : 0xFFu; /* how erased flash reads on this card */
	buf = (uint8_t *)malloc(BATCH * CL);
	if (!buf)
		return MCW_ERR_NOMEM;
	for (c = 0; c < n && r == MCV_OK; c += BATCH) {
		for (k = 0; k < BATCH; k++) {
			uint8_t *p = buf + k * CL;
			uint32_t cl = c + k;

			memset(p, (int)fill, CL);
			if (cl == 0) {
				memset(p, 0, CL);
				memcpy(p, sb, ENT);
			} else if (cl == first_ifc) {
				for (i = 0; i < 256u; i++)
					wr32(p + i * 4u, i < fat_cl ? first_ifc + ind + i : C_END);
			} else if (cl >= first_ifc + ind && cl < alloc_offset) {
				uint32_t base = (cl - first_ifc - ind) * 256u;

#if defined(__clang__)
				/* LLVM 2026.11 R5900 bug: the lq/sq alignment check on this loop jumps to the wrong block. */
#pragma clang loop vectorize(disable)
#endif
				for (i = 0; i < 256u; i++) {
					uint32_t e = base + i;
					wr32(p + i * 4u, e == 0 || e >= alloc_end ? C_END : C_FREE);
				}
			} else if (cl == alloc_offset) {
				memcpy(p, root, CL);
			}
		}
		if (write(wctx, (uint64_t)c * CL, buf, BATCH * CL) != 0)
			r = MCV_ERR_IO;
	}
	free(buf);
	return r;
}
