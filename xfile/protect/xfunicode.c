/* SPDX-License-Identifier: GPL-2.0-only */
/* Preserve original UTF-8 spellings; compare independent portable keys. */
#include "xfile/protect/xfunicode.h"
#include <stdint.h>
#include <string.h>

struct mapping {
	uint32_t cp;
	uint16_t offset;
	uint8_t count;
};
struct property {
	uint32_t first, last;
	uint8_t value;
};
#include "xfile/protect/xfunicode-data.inc"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
/* A filesystem component is at most 255 original UTF-8 bytes. Unicode 15.1
 * full per-scalar canonical decomposition and case folding expand to at most
 * four code points; still check every insertion at runtime. */
struct key {
	uint32_t scalar[1020];
	uint8_t order[1020];
	size_t count;
};

static const struct mapping *mapping(const struct mapping *m, size_t size, uint32_t cp)
{
	size_t lo = 0;
	while (lo < size) {
		size_t mid = lo + (size - lo) / 2;
		if (m[mid].cp < cp)
			lo = mid + 1;
		else if (m[mid].cp > cp)
			size = mid;
		else
			return m + mid;
	}
	return NULL;
}

static unsigned property(const struct property *p, size_t size, uint32_t cp)
{
	size_t lo = 0;
	while (lo < size) {
		size_t mid = lo + (size - lo) / 2;
		if (p[mid].last < cp)
			lo = mid + 1;
		else if (p[mid].first > cp)
			size = mid;
		else
			return p[mid].value;
	}
	return 0;
}

static int next_scalar(const unsigned char **cursor, const unsigned char *end, uint32_t *value)
{
	const unsigned char *p = *cursor;
	unsigned lead = *p++, n, minimum;
	uint32_t cp;
	if (lead < 0x80) {
		*value = lead;
		*cursor = p;
		return 0;
	}
	if (lead >= 0xc2 && lead <= 0xdf) {
		n = 1;
		cp = lead & 0x1f;
		minimum = 0x80;
	} else if (lead >= 0xe0 && lead <= 0xef) {
		n = 2;
		cp = lead & 0x0f;
		minimum = 0x800;
	} else if (lead >= 0xf0 && lead <= 0xf4) {
		n = 3;
		cp = lead & 7;
		minimum = 0x10000;
	} else
		return -1;
	if ((size_t)(end - p) < n)
		return -1;
	while (n--) {
		unsigned byte = *p++;
		if ((byte & 0xc0) != 0x80)
			return -1;
		cp = (cp << 6) | (byte & 63);
	}
	if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
		return -1;
	*value = cp;
	*cursor = p;
	return 0;
}

static int insert_scalar(struct key *out, uint32_t cp)
{
	unsigned ccc = cp < 128 ? 0 : property(canonical_class, COUNT(canonical_class), cp);
	size_t i = out->count;
	if (i >= COUNT(out->scalar))
		return -1;
	/* Stable canonical ordering never crosses a starter. */
	while (ccc && i && out->order[i - 1] > ccc) {
		out->scalar[i] = out->scalar[i - 1];
		out->order[i] = out->order[i - 1];
		i--;
	}
	out->scalar[i] = cp;
	out->order[i] = (uint8_t)ccc;
	out->count++;
	return 0;
}

static int decompose(struct key *out, uint32_t cp)
{
	const struct mapping *m;
	unsigned i;
	if (cp >= 0xac00 && cp <= 0xd7a3) {
		unsigned syllable = cp - 0xac00, tail = syllable % 28;
		return insert_scalar(out, 0x1100 + syllable / 588) ||
		       insert_scalar(out, 0x1161 + syllable % 588 / 28) ||
		       (tail && insert_scalar(out, 0x11a7 + tail));
	}
	m = cp < 128 ? NULL : mapping(decompose_map, COUNT(decompose_map), cp);
	if (!m)
		return insert_scalar(out, cp);
	for (i = 0; i < m->count; i++)
		if (insert_scalar(out, decompose_values[m->offset + i]))
			return -1;
	return 0;
}

static int portable_key(const char *name, size_t n, struct key *out)
{
	struct key nfd;
	const unsigned char *p = (const unsigned char *)name, *end = p + n;
	size_t i;
	if (n > 255)
		return -1;
	nfd.count = out->count = 0;
	while (p < end) {
		uint32_t cp;
		if (next_scalar(&p, end, &cp))
			return -1;
		if (cp >= 128 && property(ignorable, COUNT(ignorable), cp))
			continue;
		if (decompose(&nfd, cp))
			return -1;
	}
	/* D145 canonical caseless matching: NFD → full default folding → NFD.
	 * Ordering before folding matters for U+0345. The additional ignorable
	 * filter above conservatively accounts for filesystem name aliases. */
	for (i = 0; i < nfd.count; i++) {
		uint32_t cp = nfd.scalar[i];
		const struct mapping *m = mapping(fold_map, COUNT(fold_map), cp);
		unsigned j;
		if (!m) {
			if (decompose(out, cp))
				return -1;
		} else {
			for (j = 0; j < m->count; j++)
				if (decompose(out, fold_values[m->offset + j]))
					return -1;
		}
	}
	return 0;
}

static int word(const struct key *k, size_t n, const char *ascii)
{
	size_t i;
	if (strlen(ascii) != n)
		return 0;
	for (i = 0; i < n; i++)
		if (k->scalar[i] != (unsigned char)ascii[i])
			return 0;
	return 1;
}

int xfu_valid_component(const char *name, size_t n)
{
	struct key k;
	const unsigned char *p = (const unsigned char *)name, *end = p + n;
	size_t stem;
	if (!n || n > 255 || portable_key(name, n, &k) || !k.count)
		return 0;
	while (p < end) {
		uint32_t cp;
		if (next_scalar(&p, end, &cp) || cp < 32 || (cp >= 0x7f && cp <= 0x9f) ||
		    (cp < 128 && strchr("/\\:*?\"<>|", (int)cp)) || (cp & 0xffff) >= 0xfffe ||
		    (cp >= 0xfdd0 && cp <= 0xfdef) || (cp >= 0x202a && cp <= 0x202e) ||
		    (cp >= 0x2066 && cp <= 0x2069))
			return 0;
	}
	if (k.scalar[k.count - 1] == '.' || k.scalar[k.count - 1] == ' ' ||
	    (k.count >= 4 && word(&k, 4, ".git") && (k.count == 4 || k.scalar[4] == '~')) ||
	    (k.count >= 5 && word(&k, 4, "git~")))
		return 0;
	for (stem = 0; stem < k.count && k.scalar[stem] != '.'; stem++)
		;
	while (stem && k.scalar[stem - 1] == ' ')
		stem--;
	if (word(&k, stem, "con") || word(&k, stem, "prn") || word(&k, stem, "aux") ||
	    word(&k, stem, "nul") || word(&k, stem, "conin$") || word(&k, stem, "conout$"))
		return 0;
	if (stem == 4 && (word(&k, 3, "com") || word(&k, 3, "lpt"))) {
		uint32_t d = k.scalar[3];
		if ((d >= '0' && d <= '9') || d == 0xb9 || d == 0xb2 || d == 0xb3)
			return 0;
	}
	return 1;
}

int xfu_cmp_component(const char *a, size_t an, const char *b, size_t bn)
{
	struct key ak, bk;
	size_t i, n = an < bn ? an : bn;
	/* Common ASCII names and legacy CJK spellings keep the old order. */
	if (an == bn && !memcmp(a, b, an))
		return 0;
	for (i = 0; i < n; i++) {
		unsigned x = (unsigned char)a[i], y = (unsigned char)b[i];
		if ((x | y) >= 128)
			break;
		if (x >= 'A' && x <= 'Z')
			x += 'a' - 'A';
		if (y >= 'A' && y <= 'Z')
			y += 'a' - 'A';
		if (x != y)
			return x < y ? -1 : 1;
	}
	if (i == n && an == bn)
		return 0;
	if (portable_key(a, an, &ak) || portable_key(b, bn, &bk)) {
		int raw = memcmp(a, b, n);
		return raw ? raw : (an > bn) - (an < bn);
	}
	n = ak.count < bk.count ? ak.count : bk.count;
	for (i = 0; i < n; i++)
		if (ak.scalar[i] != bk.scalar[i])
			return ak.scalar[i] < bk.scalar[i] ? -1 : 1;
	return (ak.count > bk.count) - (ak.count < bk.count);
}

static int compare_path(const char *a, const char *b, int prefix)
{
	for (;;) {
		const char *ae = strchr(a, '/'), *be = strchr(b, '/');
		size_t alen = ae ? (size_t)(ae - a) : strlen(a);
		size_t blen = be ? (size_t)(be - b) : strlen(b);
		int d = xfu_cmp_component(a, alen, b, blen);
		if (d)
			return d;
		if (!ae || !be)
			return prefix ? 0 : (ae != NULL) - (be != NULL);
		a = ae + 1;
		b = be + 1;
	}
}
int xfu_cmp_path(const char *a, const char *b)
{
	return compare_path(a, b, 0);
}
int xfu_overlap(const char *a, const char *b)
{
	return !compare_path(a, b, 1);
}

static size_t encode_utf8(uint32_t cp, unsigned char out[4])
{
	if (cp < 128) {
		out[0] = (uint8_t)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = 0xc0 | (cp >> 6);
		out[1] = 0x80 | (cp & 63);
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = 0xe0 | (cp >> 12);
		out[1] = 0x80 | ((cp >> 6) & 63);
		out[2] = 0x80 | (cp & 63);
		return 3;
	}
	out[0] = 0xf0 | (cp >> 18);
	out[1] = 0x80 | ((cp >> 12) & 63);
	out[2] = 0x80 | ((cp >> 6) & 63);
	out[3] = 0x80 | (cp & 63);
	return 4;
}

/* Canonical, case-preserving semantic path for snapshot digests on filesystems
 * that store canonically equivalent byte spellings. The manifest still records
 * each exact original spelling. */
int xfu_nfd_path(const unsigned char *p, size_t n, unsigned char *out, size_t cap, size_t *length)
{
	const unsigned char *end = p + n;
	size_t used = 0;
	while (p < end) {
		struct key seg;
		size_t i;
		seg.count = 0;
		while (p < end && *p != '/') {
			uint32_t cp;
			if (next_scalar(&p, end, &cp) || decompose(&seg, cp))
				return -1;
		}
		for (i = 0; i < seg.count; i++) {
			unsigned char utf[4];
			size_t bytes = encode_utf8(seg.scalar[i], utf);
			if (cap - used < bytes)
				return -1;
			memcpy(out + used, utf, bytes);
			used += bytes;
		}
		if (p < end) {
			if (used == cap)
				return -1;
			out[used++] = '/';
			p++;
		}
	}
	*length = used;
	return 0;
}

int xfu_disk_alias(const char *existing, const char *component)
{
	struct key a, b;
	size_t alen = strlen(existing), blen = strlen(component), i;
	/* Most siblings already have a directly representable spelling. */
	while (alen && (existing[alen - 1] == '.' || existing[alen - 1] == ' '))
		alen--;
	if (!xfu_cmp_component(existing, alen, component, blen))
		return 1;
	{ /* ordinary ASCII fast path */
		for (i = 0; i < alen && (unsigned char)existing[i] < 128; i++)
			;
		if (i == alen)
			return 0;
	}
	if (portable_key(existing, alen, &a) || portable_key(component, blen, &b))
		return 0;
	while (a.count && (a.scalar[a.count - 1] == '.' || a.scalar[a.count - 1] == ' '))
		a.count--;
	return a.count == b.count && !memcmp(a.scalar, b.scalar, a.count * sizeof(a.scalar[0]));
}
