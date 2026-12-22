/* SPDX-License-Identifier: GPL-2.0-only */
#include "xfile/core/posix-dir.h"
#include "xfile/vault/transaction-internal.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/protect/validate.h"
#include "xfile/protect/xfunicode.h"

/* Object stream. AAD binds role, length, sequence number and both identifiers.
 * Entries and body chunks use separate domain-derived keys. */
struct manifest {
	unsigned char *p;
	size_t n, cap, entries, blocks;
	char path[XV_PATH];
	int executable, pending;
	uint64_t size;
	struct xf_sha256_ctx file_hash;
};
static int append_json(struct manifest *j, const void *buf, size_t n)
{
	if (n > XV_MAX_MANIFEST - j->n)
		return 2;
	if (j->n + n > j->cap) {
		unsigned char *p;
		size_t cap = j->cap ? j->cap * 2 : 512;
		while (cap < j->n + n)
			cap *= 2;
		p = realloc(j->p, cap);
		if (!p)
			return 7;
		j->p = p;
		j->cap = cap;
	}
	memcpy(j->p + j->n, buf, n);
	j->n += n;
	return 0;
}
static int json_text(struct manifest *j, const char *s)
{
	return append_json(j, s, strlen(s));
}
static int json_hex(struct manifest *j, const unsigned char digest[32])
{
	static const char hex[] = "0123456789abcdef";
	unsigned char s[64];
	unsigned i;
	for (i = 0; i < 32; i++) {
		s[2 * i] = hex[digest[i] >> 4];
		s[2 * i + 1] = hex[digest[i] & 15];
	}
	return append_json(j, s, sizeof(s));
}
static int json_num(struct manifest *j, uint64_t num)
{
	char buf[32];
	int n = snprintf(buf, sizeof(buf), "%llu", (unsigned long long)num);
	return n < 0 || (size_t)n >= sizeof(buf) ? 7 : append_json(j, buf, (size_t)n);
}
/* Paths have already passed xfile_path_ok: no quote, backslash or control code.
 * Therefore all path bytes are emitted verbatim as UTF-8 JSON strings. */
static int json_file_end(struct manifest *j)
{
	unsigned char digest[32];
	int rc;
	if (!j->pending)
		return 0;
	j->pending = 0;
	xf_sha256_final(&j->file_hash, digest);
	rc = json_text(j, j->executable ? "],\"executable\":true,\"path\":\"" : "],\"executable\":false,\"path\":\"");
	if (!rc)
		rc = json_text(j, j->path);
	if (!rc)
		rc = json_text(j, "\",\"sha256\":\"");
	if (!rc)
		rc = json_hex(j, digest);
	if (!rc)
		rc = json_text(j, "\",\"size\":");
	if (!rc)
		rc = json_num(j, j->size);
	if (!rc)
		rc = json_text(j, ",\"type\":\"file\"}");
	return rc;
}
static int json_entry(struct manifest *j, const char *path, char kind, int executable, uint64_t size)
{
	int rc = json_file_end(j);
	if (!rc)
		rc = json_text(j, j->entries++ ? "," : "{\"entries\":[");
	if (rc)
		return rc;
	if (kind == 'd') {
		rc = json_text(j, "{\"path\":\"");
		if (!rc)
			rc = json_text(j, path);
		if (!rc)
			rc = json_text(j, "\",\"type\":\"directory\"}");
		return rc;
	}
	memcpy(j->path, path, strlen(path) + 1);
	j->size = size;
	j->executable = executable;
	j->blocks = 0;
	j->pending = 1;
	xf_sha256_init(&j->file_hash);
	return json_text(j, "{\"blocks\":[");
}
static int json_block(struct manifest *j, uint32_t n, const unsigned char digest[32], const unsigned char cipher[32])
{
	int rc = json_text(j, j->blocks++ ? ",{\"cipherSha256\":\"" : "{\"cipherSha256\":\"");
	if (!rc)
		rc = json_hex(j, cipher);
	if (!rc)
		rc = json_text(j, "\",\"sha256\":\"");
	if (!rc)
		rc = json_hex(j, digest);
	if (!rc)
		rc = json_text(j, "\",\"size\":");
	if (!rc)
		rc = json_num(j, n);
	if (!rc)
		rc = json_text(j, "}");
	return rc;
}
static int json_end(struct manifest *j, const char *root, char kind)
{
	int rc = json_file_end(j);
	if (!rc)
		rc = json_text(j, kind == 'd' ? "],\"kind\":\"directory\",\"rootName\":\"" :
						"],\"kind\":\"file\",\"rootName\":\"");
	if (!rc)
		rc = json_text(j, root);
	if (!rc)
		rc = json_text(j, "\",\"v\":1}");
	return rc;
}
static void cipher_digest(const unsigned char *cipher, size_t n, const unsigned char tag[16], unsigned char out[32])
{
	struct xf_sha256_ctx sha;
	xf_sha256_init(&sha);
	xf_sha256_update(&sha, cipher, n);
	xf_sha256_update(&sha, tag, 16);
	xf_sha256_final(&sha, out);
}

struct stream {
	int fd;
	unsigned char *buf, dk[32], mk[32], id[32];
	uint64_t seq, bytes;
	uint32_t count, metadata;
	struct xf_sha256_ctx sha;
	struct manifest json;
	unsigned char cipher[32];
};
static int stream_init(struct stream *s, int fd, const struct record *r)
{
	memset(s, 0, sizeof(*s));
	s->fd = fd;
	memcpy(s->id, r->item.share, 16);
	memcpy(s->id + 16, r->item.version, 16);
	s->buf = malloc(XV_CHUNK);
	if (!s->buf)
		return 7;
	xf_sha256_init(&s->sha);
	if (xf_hkdf(s->id, sizeof(s->id), r->key, 32, "XFile:v1:manifest", 17, s->mk, 32) ||
	    xf_hkdf(s->id, sizeof(s->id), r->key, 32, "XFile:v1:contents", 17, s->dk, 32)) {
		free(s->buf);
		return 7;
	}
	return 0;
}
static void stream_clear(struct stream *s)
{
	if (s->json.p) {
		xf_wipe(s->json.p, s->json.n);
		free(s->json.p);
	}
	xf_wipe(s->buf, XV_CHUNK);
	free(s->buf);
	xf_wipe(s, sizeof(*s));
}
static void frame_params(struct stream *s, unsigned char type, uint32_t n, unsigned char ad[50], unsigned char nonce[12])
{
	ad[0] = 1;
	memcpy(ad + 1, s->id, 32);
	ad[33] = type;
	put_be64(ad + 34, s->seq);
	put_be32(ad + 42, n);
	memcpy(ad + 46, "XFO1", 4);
	memset(nonce, 0, 4);
	put_be64(nonce + 4, s->seq++);
}
static int hash_frame(struct stream *s, unsigned char type, uint32_t n)
{
	unsigned char h[5];
	h[0] = type;
	if (type == 'E') {
		unsigned char normalized[XV_PATH * 4];
		size_t bytes;
		if (n < 10 || xfu_nfd_path(s->buf + 10, n - 10, normalized, sizeof(normalized), &bytes))
			return 6;
		put_be32(h + 1, (uint32_t)(10 + bytes));
		xf_sha256_update(&s->sha, h, 5);
		xf_sha256_update(&s->sha, s->buf, 10);
		xf_sha256_update(&s->sha, normalized, bytes);
	} else {
		put_be32(h + 1, n);
		xf_sha256_update(&s->sha, h, 5);
		xf_sha256_update(&s->sha, s->buf, n);
	}
	return 0;
}
static int emit(struct stream *s, unsigned char type, uint32_t n)
{
	unsigned char h[5], ad[50], nonce[12], tag[16];
	if ((type == 'E' || type == 'B') && hash_frame(s, type, n))
		return 6;
	if (s->fd < 0)
		return 0;
	h[0] = type;
	put_be32(h + 1, n);
	frame_params(s, type, n, ad, nonce);
	if (xf_seal(type == 'B' ? s->dk : s->mk, nonce, ad, sizeof(ad), s->buf, n, s->buf, tag))
		return 7;
	if (type == 'B')
		cipher_digest(s->buf, n, tag, s->cipher);
	if (write_in_full(s->fd, h, 5) < 0 || write_in_full(s->fd, s->buf, n) < 0 || write_in_full(s->fd, tag, 16) < 0)
		return 7;
	return 0;
}
static int take_frame(struct stream *s, unsigned char *type, uint32_t *n)
{
	unsigned char h[5], ad[50], nonce[12], tag[16];
	if (read_in_full(s->fd, h, 5) != 5)
		return 6;
	*type = h[0];
	*n = get_be32(h + 1);
	if (*n > XV_CHUNK || (*type == 'E' && (*n < 10 || *n >= 10 + XV_PATH)) ||
	    (*type == 'Z' && *n != 32) || (*type != 'E' && *type != 'M' && *type != 'Z' && *type != 'B'))
		return 6;
	frame_params(s, *type, *n, ad, nonce);
	if (read_in_full(s->fd, s->buf, *n) != (ssize_t)*n || read_in_full(s->fd, tag, 16) != 16)
		return 6;
	if (*type == 'B')
		cipher_digest(s->buf, *n, tag, s->cipher);
	if (xf_open(*type == 'B' ? s->dk : s->mk, nonce, ad, sizeof(ad), s->buf, *n, tag, s->buf))
		return 6;
	if ((*type == 'B' || *type == 'E') && hash_frame(s, *type, *n))
		return 6;
	return 0;
}
struct names {
	char **v;
	size_t n;
};
static int compare_name(const void *a, const void *b)
{
	return xfu_cmp_path(*(const char *const *)a, *(const char *const *)b);
}
static void free_names(struct names *names)
{
	size_t i;
	for (i = 0; i < names->n; i++)
		free(names->v[i]);
	free(names->v);
}
static int child_names(int fd, struct names *names)
{
	struct dirent *e;
	int clone = openat(fd, ".", DIRFLAGS), rc = 0;
	DIR *d;
	size_t cap = 0, bytes = 0, i;
	memset(names, 0, sizeof(*names));
	if (clone < 0)
		return 7;
	d = fdopendir(clone);
	if (!d) {
		close(clone);
		return 7;
	}
	for (;;) {
		size_t n;
		errno = 0;
		e = readdir(d);
		if (!e) {
			if (errno)
				rc = 7;
			break;
		}
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		n = strlen(e->d_name);
		if (!xfu_valid_component(e->d_name, n) ||
		    (bytes += n + 1) > XV_MAX_MANIFEST || names->n >= XV_MAX_ITEMS) {
			rc = 2;
			break;
		}
		if (names->n == cap) {
			char **v;
			cap = cap ? cap * 2 : 16;
			v = realloc(names->v, cap * sizeof(*v));
			if (!v) {
				rc = 7;
				break;
			}
			names->v = v;
		}
		names->v[names->n] = strdup(e->d_name);
		if (!names->v[names->n]) {
			rc = 7;
			break;
		}
		names->n++;
	}
	closedir(d);
	if (!rc && names->n > 1) {
		QSORT(names->v, names->n, compare_name);
		for (i = 1; i < names->n; i++)
			if (!xfu_cmp_path(names->v[i - 1], names->v[i])) {
				rc = 3;
				break;
			}
	}
	if (rc)
		free_names(names);
	return rc;
}
static int same_stat(const struct stat *a, const struct stat *b)
{
#ifdef __APPLE__
# define XF_MTIME st_mtimespec
# define XF_CTIME st_ctimespec
#else
# define XF_MTIME st_mtim
# define XF_CTIME st_ctim
#endif
	return a->st_ino == b->st_ino && a->st_dev == b->st_dev && a->st_mode == b->st_mode &&
	       a->st_size == b->st_size && a->XF_MTIME.tv_sec == b->XF_MTIME.tv_sec &&
	       a->XF_MTIME.tv_nsec == b->XF_MTIME.tv_nsec && a->XF_CTIME.tv_sec == b->XF_CTIME.tv_sec &&
	       a->XF_CTIME.tv_nsec == b->XF_CTIME.tv_nsec;
}
static int scan_node(struct stream *s, int parent, const char *leaf, char *rel, size_t off, unsigned depth, char *kind)
{
	struct stat before, after, named;
	char type;
	size_t n = 10 + off;
	uint64_t size;
	int fd, rc;
	if (depth > 128 || off >= XV_PATH || ++s->count > XV_MAX_ITEMS ||
	    (s->metadata += (uint32_t)n) > XV_MAX_MANIFEST)
		return 2;
	if (fstatat(parent, leaf, &named, AT_SYMLINK_NOFOLLOW))
		return 7;
	if (!S_ISREG(named.st_mode) && !S_ISDIR(named.st_mode))
		return 2;
	fd = openat(parent, leaf, S_ISDIR(named.st_mode) ? DIRFLAGS : FILEFLAGS);
	if (fd < 0)
		return 7;
	if (fstat(fd, &before) || !same_stat(&named, &before)) {
		rc = 3;
		goto out;
	}
	type = S_ISREG(before.st_mode) ? 'f' : 'd';
	size = type == 'd' ? 0 : (uint64_t)before.st_size;
	if (kind)
		*kind = type;
	if (size > XV_MAX_FILE || s->bytes > XV_MAX_TREE - size) {
		rc = 2;
		goto out;
	}
	s->bytes += size;
	s->buf[0] = type;
	s->buf[1] = type == 'f' && (before.st_mode & 0111) ? 1 : 0;
	put_be64(s->buf + 2, size);
	memcpy(s->buf + 10, rel, off);
	if (s->fd >= 0) {
		rc = json_entry(&s->json, rel, type, s->buf[1], size);
		if (rc)
			goto out;
	}
	rc = emit(s, 'E', (uint32_t)n);
	if (rc)
		goto out;
	if (type == 'f') {
		while (size) {
			unsigned char plain[32];
			uint32_t block = size > XV_CHUNK ? XV_CHUNK : (uint32_t)size;
			if (read_in_full(fd, s->buf, block) != (ssize_t)block) {
				rc = 3;
				goto out;
			}
			if (s->fd >= 0) {
				xf_sha256(s->buf, block, plain);
				xf_sha256_update(&s->json.file_hash, s->buf, block);
			}
			rc = emit(s, 'B', block);
			if (!rc && s->fd >= 0)
				rc = json_block(&s->json, block, plain, s->cipher);
			if (rc)
				goto out;
			size -= block;
		}
		if (!xv_at_eof(fd)) {
			rc = 3;
			goto out;
		}
	} else {
		struct names names;
		size_t i;
		rc = child_names(fd, &names);
		if (rc)
			goto out;
		for (i = 0; i < names.n; i++) {
			size_t start = off + (off ? 1 : 0), len = strlen(names.v[i]);
			if (start + len >= XV_PATH) {
				rc = 2;
				break;
			}
			if (off)
				rel[off] = '/';
			memcpy(rel + start, names.v[i], len + 1);
			rc = scan_node(s, fd, names.v[i], rel, start + len, depth + 1, NULL);
			rel[off] = 0;
			if (rc)
				break;
		}
		free_names(&names);
	}
	if (!rc && (fstat(fd, &after) || !same_stat(&before, &after) ||
		    fstatat(parent, leaf, &after, AT_SYMLINK_NOFOLLOW) || !same_stat(&before, &after)))
		rc = 3;
out:
	close(fd);
	return rc;
}
int xv_snapshot(int parent, const char *leaf, struct record *r, int fd, unsigned char digest[32], char *kind, uint64_t *bytes)
{
	struct stream s;
	char path[XV_PATH] = { 0 };
	int rc = stream_init(&s, fd, r);
	if (rc)
		return rc;
	rc = scan_node(&s, parent, leaf, path, 0, 0, kind);
	if (!rc && fd >= 0) {
		size_t off = 0;
		rc = json_end(&s.json, r->item.path, *kind);
		while (!rc && off < s.json.n) {
			uint32_t n = s.json.n - off > XV_CHUNK ? XV_CHUNK : (uint32_t)(s.json.n - off);
			memcpy(s.buf, s.json.p + off, n);
			rc = emit(&s, 'M', n);
			off += n;
		}
	}
	if (!rc) {
		xf_sha256_final(&s.sha, digest);
		memcpy(s.buf, digest, 32);
		rc = emit(&s, 'Z', 32);
		*bytes = s.bytes;
	}
	stream_clear(&s);
	return rc;
}
int xv_preview(const struct xv_ctx *c, const char *path, struct xv_summary *stats)
{
	struct record placeholder = { 0 };
	struct stream stream;
	char rel[XV_PATH] = { 0 }, leaf[256], kind;
	int root, parent, rc;
	if (!xfile_path_ok(path))
		return 2;
	root = open(c->storage->root, DIRFLAGS);
	if (root < 0)
		return 7;
	parent = xv_parent_at(root, path, 0, leaf);
	close(root);
	if (parent < 0)
		return 7;
	rc = stream_init(&stream, -1, &placeholder);
	if (!rc) {
		rc = scan_node(&stream, parent, leaf, rel, 0, 0, &kind);
		if (!rc) {
			stats->entries = stream.count;
			stats->bytes = stream.bytes;
		}
		stream_clear(&stream);
	}
	close(parent);
	return rc;
}
struct member {
	char *path;
	char kind;
};
static int member_cmp(const void *a, const void *b)
{
	return xfu_cmp_path(((const struct member *)a)->path, ((const struct member *)b)->path);
}
static int check_tree(struct member *m, size_t n)
{
	size_t i;
	QSORT(m, n, member_cmp);
	for (i = 0; i < n; i++) {
		char parent[XV_PATH], *slash;
		struct member key, *match;
		if (i && !xfu_cmp_path(m[i - 1].path, m[i].path))
			return 6;
		if (!*m[i].path)
			continue;
		memcpy(parent, m[i].path, strlen(m[i].path) + 1);
		slash = strrchr(parent, '/');
		if (slash)
			*slash = 0;
		else
			parent[0] = 0;
		key.path = parent;
		match = bsearch(&key, m, n, sizeof(*m), member_cmp);
		if (!match || match->kind != 'd' || strcmp(match->path, parent))
			return 6;
	}
	return 0;
}
/* Decrypt and verify all frames even when sealed-only. Plaintext is written
 * only to a private staging inode/directory if the caller requested apply. */
int xv_extract(int fd, struct record *r, int stage, const char *name)
{
	struct stream s;
	struct member *members = NULL;
	size_t cap = 0, nm = 0, i, json_pos = 0;
	int rc, tree = -1, current = -1;
	unsigned char type;
	uint64_t remaining = 0;
	uint32_t n;
	rc = stream_init(&s, fd, r);
	if (rc)
		return rc;
	for (;;) {
		char path[XV_PATH], leaf[256], kind;
		uint64_t size;
		int parent, mode;
		rc = take_frame(&s, &type, &n);
		if (rc)
			break;
		if (json_pos && type != 'M' && type != 'Z') {
			rc = 6;
			break;
		}
		if (type == 'B') {
			unsigned char plain[32];
			uint32_t required = remaining > XV_CHUNK ? XV_CHUNK : (uint32_t)remaining;
			if (!required || n != required) {
				rc = 6;
				break;
			}
			xf_sha256(s.buf, n, plain);
			xf_sha256_update(&s.json.file_hash, s.buf, n);
			rc = json_block(&s.json, n, plain, s.cipher);
			if (rc)
				break;
			if (current >= 0 && write_in_full(current, s.buf, n) < 0) {
				rc = 7;
				break;
			}
			remaining -= n;
			continue;
		}
		if (remaining) {
			rc = 6;
			break;
		}
		if (current >= 0) {
			if (fsync(current)) {
				rc = 7;
				break;
			}
			close(current);
			current = -1;
		}
		if (type == 'M') {
			if (!nm || !n) {
				rc = 6;
				break;
			}
			if (!json_pos) {
				rc = json_end(&s.json, r->item.path, r->item.kind);
				if (rc)
					break;
			}
			if (n > s.json.n - json_pos || memcmp(s.json.p + json_pos, s.buf, n)) {
				rc = 6;
				break;
			}
			json_pos += n;
			continue;
		}
		if (type == 'Z') {
			if (!json_pos || json_pos != s.json.n) {
				rc = 6;
				break;
			}
			xf_sha256_final(&s.sha, r->digest);
			if (memcmp(s.buf, r->digest, 32) || !xv_at_eof(fd) || !nm || s.bytes != r->item.bytes)
				rc = 6;
			else
				rc = check_tree(members, nm);
			if (!rc && tree >= 0 && fsync(tree))
				rc = 7;
			break;
		}
		size = n - 10;
		memcpy(path, s.buf + 10, (size_t)size);
		path[size] = 0;
		kind = (char)s.buf[0];
		mode = s.buf[1];
		remaining = get_be64(s.buf + 2);
		if ((kind != 'd' && kind != 'f') || mode > 1 || (kind == 'd' && (remaining || mode)) ||
		    remaining > XV_MAX_FILE || s.bytes > XV_MAX_TREE - remaining || memchr(path, 0, (size_t)size) ||
		    (nm ? (!xfile_path_ok(path) || r->item.kind != 'd') : (*path || kind != r->item.kind)) ||
		    nm >= XV_MAX_ITEMS || (s.metadata += n) > XV_MAX_MANIFEST) {
			rc = 6;
			break;
		}
		s.bytes += remaining;
		rc = json_entry(&s.json, path, kind, mode, remaining);
		if (rc)
			break;
		if (nm == cap) {
			struct member *v;
			cap = cap ? cap * 2 : 16;
			v = realloc(members, cap * sizeof(*v));
			if (!v) {
				rc = 7;
				break;
			}
			members = v;
		}
		members[nm].path = strdup(path);
		if (!members[nm].path) {
			rc = 7;
			break;
		}
		members[nm++].kind = kind;
		if (stage < 0)
			continue;
		if (*path)
			parent = xv_parent_at(tree, path, 0, leaf);
		else {
			parent = openat(stage, ".", DIRFLAGS);
			memcpy(leaf, name, strlen(name) + 1);
		}
		if (parent < 0) {
			rc = 6;
			break;
		}
		if (kind == 'd') {
			if (mkdirat(parent, leaf, 0700))
				rc = errno == EEXIST ? 6 : 7;
			if (!rc && !*path && (tree = openat(parent, leaf, DIRFLAGS)) < 0)
				rc = 7;
		} else {
			current = openat(parent, leaf, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, mode ? 0700 : 0600);
			if (current < 0)
				rc = errno == EEXIST ? 6 : 7;
		}
		if (!rc && fsync(parent))
			rc = 7;
		close(parent);
		if (rc)
			break;
	}
	if (current >= 0)
		close(current);
	if (tree >= 0)
		close(tree);
	for (i = 0; i < nm; i++)
		free(members[i].path);
	free(members);
	stream_clear(&s);
	return rc;
}
