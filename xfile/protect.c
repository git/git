#include "git-compat-util.h"
#include "abspath.h"
#include "dir.h"
#include "lockfile.h"
#include "path.h"
#include "read-cache-ll.h"
#include "repository.h"
#include "strbuf.h"
#include "string-list.h"
#include "xfile/protect.h"
#include "xfile/xfunicode.h"

static char *loaded_from;
static struct string_list retained = STRING_LIST_INIT_DUP;

/* Compare whole components; an operation on a directory also touches children. */
static int overlap(const char *a, const char *b)
{
	size_t x = strlen(a), y = strlen(b);
	while (x && a[x - 1] == '/')
		x--;
	while (y && b[y - 1] == '/')
		y--;
	if (!git_fspathncmp(a, b, x < y ? x : y) &&
	    (x == y || (x < y ? b[x] : a[y]) == '/'))
		return 1;
	return xfu_overlap(a, b);
}

static int read_file(const char *file, struct strbuf *out)
{
	struct stat st;
	if (lstat(file, &st) < 0)
		return errno == ENOENT ? 0 : -1;
	if (!S_ISREG(st.st_mode) || st.st_size > (off_t)(16 * 1024 * 1024))
		return -1;
	return strbuf_read_file(out, file, 0) < 0 || memchr(out->buf, 0, out->len) ? -1 : 0;
}

static int matches(const char *buf, size_t len, const char *s)
{
	return strlen(s) == len && !memcmp(buf, s, len);
}

static void forget_rules(void)
{
	FREE_AND_NULL(loaded_from);
	string_list_clear(&retained, 0);
}

/* A separate private file belongs to each linked worktree, even though
 * info/exclude is shared. No unlocking key is needed to prevent data loss. */
int xfile_protected(struct repository *r, const char *path)
{
	struct string_list_item *item;
	const char *dir;
	if (!r || !r->gitdir || !path || !*path)
		return 0;
	dir = repo_get_git_dir(r);
	if (!loaded_from || strcmp(loaded_from, dir)) {
		char *file = repo_git_path(r, "xfile-protected");
		struct strbuf data = STRBUF_INIT;
		char *p, *nl;
		forget_rules();
		if (read_file(file, &data))
			die("cannot read XFile protection records");
		loaded_from = xstrdup(dir);
		for (p = data.buf; p < data.buf + data.len; p = nl + 1) {
			nl = strchr(p, '\n');
			if (!nl || nl == p)
				die("invalid XFile protection records");
			*nl = 0;
			string_list_append(&retained, p);
		}
		free(file);
		strbuf_release(&data);
	}
	for_each_string_list_item(item, &retained)
		if (overlap(path, item->string))
			return 1;
	return 0;
}

int xfile_tracked(struct repository *r, const char *path)
{
	unsigned int i;
	if (repo_read_index(r) < 0)
		return 1;
	for (i = 0; i < r->index->cache_nr; i++)
		if (overlap(r->index->cache[i]->name, path))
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
	if (fd < 0 || read_file(file, &data))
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
	char *exclude = repo_git_path(r, "info/exclude");
	const unsigned char *s;
	int rc = 7;
	if (safe_create_leading_directories(r, exclude) < 0 ||
	    !strbuf_realpath(&wt, repo_get_work_tree(r), 0))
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
		if (!rc)
			rc = edit(registry, path, NULL, 0);
	}
done:
	forget_rules();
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
