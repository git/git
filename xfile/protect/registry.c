/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "abspath.h"
#include "dir.h"
#include "lockfile.h"
#include "path.h"
#include "read-cache-ll.h"
#include "repository.h"
#include "strbuf.h"
#include "xfile/protect/protect.h"
#include "xfile/protect/registry.h"
#include "xfile/protect/rules-internal.h"

static int matches(const char *buf, size_t len, const char *s)
{
	return strlen(s) == len && !memcmp(buf, s, len);
}

int xfile_tracked(struct repository *r, const char *path)
{
	unsigned int i;
	if (repo_read_index(r) < 0)
		return 1;
	for (i = 0; i < r->index->cache_nr; i++)
		if (xfile_paths_overlap(r->index->cache[i]->name, path))
			return 1;
	return 0;
}

/* Atomically add/remove exactly a line or marker/rule pair we own.
 * All unrelated bytes survive; retries can finish either half of an update. */
static int edit(const char *file, const char *key, const char *rule, int add)
{
	struct lock_file lock = LOCK_INIT;
	struct strbuf data = STRBUF_INIT, out = STRBUF_INIT;
	const char *p, *end;
	int found = 0, rc = 7;
	int fd = hold_lock_file_for_update_timeout(&lock, file, LOCK_NO_DEREF, 1500);
	if (fd < 0 || xfile_read_rules_file(file, &data) || (!rule && xfile_parse_registry(&data, NULL)))
		goto done;
	end = data.buf + data.len;
	for (p = data.buf; p < end;) {
		const char *q = memchr(p, '\n', end - p), *next = q ? q + 1 : end;
		int hit = matches(p, (q ? q : end) - p, key);
		if (hit && rule) {
			const char *e = memchr(next, '\n', end - next);
			if (matches(next, (e ? e : end) - next, rule))
				next = e ? e + 1 : end;
			else
				hit = 0;
		}
		if (hit)
			found = 1;
		if (!hit || add)
			strbuf_add(&out, p, next - p);
		p = next;
	}
	if (add && !found) {
		strbuf_complete_line(&out);
		strbuf_addf(&out, "%s\n", key);
		if (rule)
			strbuf_addf(&out, "%s\n", rule);
	}
	if (out.len > 16 * 1024 * 1024)
		goto done;
	if (!strbuf_cmp(&data, &out)) {
		rc = 0;
		goto done;
	}
	if (write_in_full(fd, out.buf, out.len) < 0 || fsync(fd) || commit_lock_file(&lock))
		goto done;
	rc = 0;
done:
	rollback_lock_file(&lock);
	strbuf_release(&data);
	strbuf_release(&out);
	return rc;
}

static int change_rule(struct repository *r, const char *path, char kind, int add)
{
	struct strbuf mark = STRBUF_INIT, pattern = STRBUF_INIT, wt = STRBUF_INIT;
	char *registry = repo_git_path(r, "xfile-protected");
	char *exclude = repo_git_path(r, "xfile-exclude");
	char *legacy = repo_git_path(r, "info/exclude");
	const unsigned char *s;
	int rc = 7;
	if (!strbuf_realpath(&wt, repo_get_work_tree(r), 0))
		goto done;
	strbuf_addstr(&mark, "# git-xfile-v1 ");
	for (s = (unsigned char *)wt.buf; *s; s++)
		strbuf_addf(&mark, "%02x", (unsigned)*s);
	strbuf_addstr(&mark, " ");
	strbuf_addstr(&mark, path);
	strbuf_addch(&pattern, '/');
	for (s = (const unsigned char *)path; *s; s++) {
		if (strchr("\\[]*?!# ", *s))
			strbuf_addch(&pattern, '\\');
		strbuf_addch(&pattern, *s);
	}
	if (kind == 'd')
		strbuf_addch(&pattern, '/');
	if (add) {
		struct dir_struct dir = DIR_INIT;
		int dtype = kind == 'd' ? DT_DIR : DT_REG;
		rc = edit(registry, path, NULL, 1);
		if (!rc)
			rc = edit(exclude, mark.buf, pattern.buf, 1);
		if (!rc) {
			setup_standard_excludes(&dir);
			if (!is_excluded(&dir, r->index, path, &dtype))
				rc = 3;
			dir_clear(&dir);
		}
	} else {
		rc = edit(exclude, mark.buf, pattern.buf, 0);
		if (!rc && kind == 'f') {
			strbuf_addch(&pattern, '/');
			rc = edit(exclude, mark.buf, pattern.buf, 0);
		}
	}
	/* Retire only matching pairs from pre-split checkouts. Install the
	 * new rule first, and keep protection until both removals succeed. */
	if (!rc && file_exists(legacy)) {
		struct strbuf data = STRBUF_INIT;

		if (xfile_read_rules_file(legacy, &data))
			rc = 7;
		else if (strstr(data.buf, mark.buf)) {
			strbuf_strip_suffix(&pattern, "/");
			rc = edit(legacy, mark.buf, pattern.buf, 0);
			if (!rc) {
				strbuf_addch(&pattern, '/');
				rc = edit(legacy, mark.buf, pattern.buf, 0);
			}
		}
		strbuf_release(&data);
	}
	if (!rc && !add)
		rc = edit(registry, path, NULL, 0);
done:
	xfile_clear_rules(r);
	free(legacy);
	free(registry);
	free(exclude);
	strbuf_release(&mark);
	strbuf_release(&pattern);
	strbuf_release(&wt);
	return rc;
}

int xfile_install_rule(struct repository *r, const char *path, char kind)
{
	return xfile_tracked(r, path) ? 3 : change_rule(r, path, kind, 1);
}

int xfile_release_rule(struct repository *r, const char *path)
{
	return change_rule(r, path, 'f', 0);
}
