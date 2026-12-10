#include "git-compat-util.h"
#include "commit.h"
#include "config.h"
#include "diff.h"
#include "env-file.h"
#include "gettext.h"
#include "parse.h"
#include "quote.h"
#include "read-cache.h"
#include "repository.h"
#include "strbuf.h"
#include "tree.h"
#include "compat/terminal.h"

int is_env_file(const char *path)
{
	const char *base = strrchr(path, '/');
	const char *ext;

	base = base ? base + 1 : path;
	ext = strrchr(base, '.');
	return (ext && !strcasecmp(ext, ".env")) || istarts_with(base, ".env.");
}

void append_env_file(struct strbuf *paths, const char *path)
{
	strbuf_addch(paths, '\t');
	quote_c_style(path, paths, NULL, 0);
	strbuf_addch(paths, '\n');
}

static int confirmation_enabled(struct repository *repo)
{
	int enabled = 1;
	repo_config_get_bool(repo, "core.confirmenvfiles", &enabled);
	return enabled;
}

static void confirm_paths(const struct strbuf *paths, const char *question)
{
	struct strbuf prompt = STRBUF_INIT;
	const char *answer = NULL;
	int can_prompt;

	if (!paths->len)
		return;

	strbuf_addstr(&prompt, _("These environment files may contain secrets.\n"));
	strbuf_addbuf(&prompt, paths);
	strbuf_addstr(&prompt, question);
	can_prompt = git_env_bool("GIT_TERMINAL_PROMPT", 1);
	/* On platforms using getpass(), it may fall back to standard input. */
#if !defined(HAVE_DEV_TTY) && !defined(GIT_WINDOWS_NATIVE)
	can_prompt = can_prompt && isatty(STDIN_FILENO);
#endif
	if (can_prompt)
		answer = git_terminal_prompt(prompt.buf, 1);

	if (!answer) {
		fputs(prompt.buf, stderr);
		fputc('\n', stderr);
		die(_("confirmation required. To approve this invocation, "
		      "rerun with 'git -c core.confirmEnvFiles=false ...'"));
	}
	if (strcasecmp(answer, "y") && strcasecmp(answer, "yes"))
		die(_("environment files were not confirmed"));
	strbuf_release(&prompt);
}

void confirm_env_staging(struct repository *repo, const struct strbuf *paths)
{
	if (paths->len && confirmation_enabled(repo))
		confirm_paths(paths, _("Stage these files for commit? [y/N] "));
}

void confirm_env_index(struct index_state *istate)
{
	struct repository *repo = istate->repo;
	struct index_state old = INDEX_STATE_INIT(repo);
	struct strbuf paths = STRBUF_INIT;

	if (!istate->cache_changed || !confirmation_enabled(repo))
		return;

	for (size_t i = 0; i < istate->cache_nr; i++) {
		const struct cache_entry *ce = istate->cache[i];
		int pos;

		if (ce_stage(ce) || ce_intent_to_add(ce) ||
		    (ce->ce_flags & CE_REMOVE) || S_ISGITLINK(ce->ce_mode) ||
		    !is_env_file(ce->name))
			continue;

		/* Read the old index lazily, including any split-index base. */
		if (!old.initialized &&
		    read_index_from(&old, repo_get_index_file(repo), repo_get_git_dir(repo)) < 0)
			die(_("could not read original index"));
		pos = index_name_pos(&old, ce->name, ce_namelen(ce));
		if (pos >= 0 && !ce_intent_to_add(old.cache[pos]) &&
		    old.cache[pos]->ce_mode == ce->ce_mode &&
		    oideq(&old.cache[pos]->oid, &ce->oid))
			continue;
		append_env_file(&paths, ce->name);
	}

	release_index(&old);
	confirm_paths(&paths, _("Stage these files for commit? [y/N] "));
	strbuf_release(&paths);
}

static int collect_env_change(struct diff_options *opts, struct combine_diff_path *p)
{
	if ((S_ISREG(p->mode) || S_ISLNK(p->mode)) && is_env_file(p->path))
		append_env_file(opts->format_callback_data, p->path);
	return 0;
}

void confirm_env_commit(struct repository *repo, const struct object_id *tree,
			struct commit *first_parent)
{
	struct strbuf base = STRBUF_INIT, paths = STRBUF_INIT;
	struct diff_options opts = {
		.repo = repo,
		.flags.recursive = 1,
		.pathchange = collect_env_change,
		.format_callback_data = &paths,
	};
	const struct object_id *parent_tree = NULL;

	if (!confirmation_enabled(repo))
		return;
	prepare_repo_settings(repo);
	if (first_parent) {
		struct tree *t;

		if (repo_parse_commit(repo, first_parent))
			die(_("could not read parent commit"));
		t = repo_get_commit_tree(repo, first_parent);
		if (!t)
			die(_("could not read parent tree"));
		parent_tree = &t->object.oid;
	}

	/* Compare immutable trees, including for a partial or a root commit. */
	diff_tree_paths(tree, &parent_tree, 1, &base, &opts);
	strbuf_release(&base);
	confirm_paths(&paths, _("Are you sure you want to commit these files? [y/N] "));
	strbuf_release(&paths);
}
