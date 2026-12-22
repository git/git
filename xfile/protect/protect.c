#include "git-compat-util.h"
#include "dir.h"
#include "gettext.h"
#include "path.h"
#include "repository.h"
#include "strbuf.h"
#include "string-list.h"
#include "xfile/core/item.h"
#include "xfile/protect/validate.h"
#include "xfile/protect/protect.h"
#include "xfile/protect/rules-internal.h"
#include "xfile/protect/xfunicode.h"

struct xfile_rules {
	char *gitdir;
	struct string_list paths;
};

/* Compare whole components; an operation on a directory also touches children. */
int xfile_paths_overlap(const char *a, const char *b)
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

int xfile_read_rules_file(const char *file, struct strbuf *out)
{
	struct stat st;
	if (lstat(file, &st) < 0)
		return errno == ENOENT ? 0 : -1;
	if (!S_ISREG(st.st_mode) || st.st_size > (off_t)(16 * 1024 * 1024))
		return -1;
	return strbuf_read_file(out, file, 0) < 0 || memchr(out->buf, 0, out->len) ? -1 : 0;
}

void xfile_clear_rules(struct repository *r)
{
	if (!r->xfile_rules)
		return;
	free(r->xfile_rules->gitdir);
	string_list_clear(&r->xfile_rules->paths, 0);
	FREE_AND_NULL(r->xfile_rules);
}

/* Validate the whole registry before using or editing any of it. Restore
 * line endings so that an edit preserves the exact bytes of other rules. */
int xfile_parse_registry(struct strbuf *data, struct string_list *paths)
{
	char *p, *nl;

	for (p = data->buf; p < data->buf + data->len; p = nl + 1) {
		nl = strchr(p, '\n');
		if (!nl)
			return -1;
		*nl = 0;
		if (!xfile_stored_path_ok(p)) {
			*nl = '\n';
			return -1;
		}
		if (paths)
			string_list_append(paths, p);
		*nl = '\n';
	}
	return 0;
}

static struct xfile_rules *load_rules(struct repository *r)
{
	struct xfile_rules *rules;
	char *file = repo_git_path(r, "xfile-protected");
	struct strbuf data = STRBUF_INIT;

	if (xfile_read_rules_file(file, &data))
		die(_("cannot read XFile protection records"));
	free(file);
	CALLOC_ARRAY(rules, 1);
	rules->gitdir = xstrdup(repo_get_git_dir(r));
	string_list_init_dup(&rules->paths);
	if (xfile_parse_registry(&data, &rules->paths))
		die(_("invalid XFile protection records"));
	strbuf_release(&data);
	return rules;
}

int xfile_protected(struct repository *r, const char *path)
{
	struct string_list_item *item;

	if (!r || !r->gitdir || !path || !*path)
		return 0;
	if (r->xfile_rules && strcmp(r->xfile_rules->gitdir, repo_get_git_dir(r)))
		xfile_clear_rules(r);
	if (!r->xfile_rules)
		r->xfile_rules = load_rules(r);
	for_each_string_list_item(item, &r->xfile_rules->paths)
		if (xfile_paths_overlap(path, item->string))
			return 1;
	return 0;
}
