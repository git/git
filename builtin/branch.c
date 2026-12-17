/*
 * Builtin "git branch"
 *
 * Copyright (c) 2006 Kristian Høgsberg <krh@redhat.com>
 * Based on git-branch.sh by Junio C Hamano.
 */

#define USE_THE_REPOSITORY_VARIABLE

#include "builtin.h"
#include "config.h"
#include "dir.h"
#include "color.h"
#include "editor.h"
#include "environment.h"
#include "refs.h"
#include "commit.h"
#include "gettext.h"
#include "object-name.h"
#include "remote.h"
#include "parse-options.h"
#include "branch.h"
#include "path.h"
#include "string-list.h"
#include "strmap.h"
#include "column.h"
#include "utf8.h"
#include "ref-filter.h"
#include "worktree.h"
#include "help.h"
#include "advice.h"
#include "commit-reach.h"
#include "commit-slab.h"
#include "diff.h"
#include "diffcore.h"
#include "hex.h"
#include "revision.h"
#include "run-command.h"
#include "tree-walk.h"
#include "xdiff-interface.h"

static const char * const builtin_branch_usage[] = {
	N_("git branch [<options>] [-r | -a] [--merged] [--no-merged] [(--forked <branch>)...]"),
	N_("git branch [<options>] [-f] [--recurse-submodules] <branch-name> [<start-point>]"),
	N_("git branch [<options>] [-l] [<pattern>...]"),
	N_("git branch [<options>] [-r] (-d | -D) <branch-name>..."),
	N_("git branch [<options>] (-m | -M) [<old-branch>] <new-branch>"),
	N_("git branch [<options>] (-c | -C) [<old-branch>] <new-branch>"),
	N_("git branch [<options>] [-r | -a] [--points-at]"),
	N_("git branch [<options>] [-r | -a] [--format]"),
	N_("git branch [<options>] (--delete-merged <pattern>)... "
	   "[<branch-pattern>...]"),
	N_("git branch [<options>] (--delete-integrated <pattern>)... "
	   "[<branch-pattern>...]"),
	NULL
};

static const char *head;
static struct object_id head_oid;
static int recurse_submodules = 0;
static int submodule_propagate_branches = 0;

static enum git_colorbool branch_use_color = GIT_COLOR_UNKNOWN;
static char branch_colors[][COLOR_MAXLEN] = {
	GIT_COLOR_RESET,
	GIT_COLOR_NORMAL,       /* PLAIN */
	GIT_COLOR_RED,          /* REMOTE */
	GIT_COLOR_NORMAL,       /* LOCAL */
	GIT_COLOR_GREEN,        /* CURRENT */
	GIT_COLOR_BLUE,         /* UPSTREAM */
	GIT_COLOR_CYAN,         /* WORKTREE */
};
enum color_branch {
	BRANCH_COLOR_RESET = 0,
	BRANCH_COLOR_PLAIN = 1,
	BRANCH_COLOR_REMOTE = 2,
	BRANCH_COLOR_LOCAL = 3,
	BRANCH_COLOR_CURRENT = 4,
	BRANCH_COLOR_UPSTREAM = 5,
	BRANCH_COLOR_WORKTREE = 6
};

static const char *color_branch_slots[] = {
	[BRANCH_COLOR_RESET]	= "reset",
	[BRANCH_COLOR_PLAIN]	= "plain",
	[BRANCH_COLOR_REMOTE]	= "remote",
	[BRANCH_COLOR_LOCAL]	= "local",
	[BRANCH_COLOR_CURRENT]	= "current",
	[BRANCH_COLOR_UPSTREAM] = "upstream",
	[BRANCH_COLOR_WORKTREE] = "worktree",
};

static struct string_list output = STRING_LIST_INIT_DUP;
static unsigned int colopts;

define_list_config_array(color_branch_slots);

static int git_branch_config(const char *var, const char *value,
			     const struct config_context *ctx, void *cb)
{
	const char *slot_name;

	if (!strcmp(var, "branch.sort")) {
		if (!value)
			return config_error_nonbool(var);
		string_list_append(cb, value);
		return 0;
	}

	if (starts_with(var, "column."))
		return git_column_config(var, value, "branch", &colopts);
	if (!strcmp(var, "color.branch")) {
		branch_use_color = git_config_colorbool(var, value);
		return 0;
	}
	if (skip_prefix(var, "color.branch.", &slot_name)) {
		int slot = LOOKUP_CONFIG(color_branch_slots, slot_name);
		if (slot < 0)
			return 0;
		if (!value)
			return config_error_nonbool(var);
		return color_parse(value, branch_colors[slot]);
	}
	if (!strcmp(var, "submodule.recurse")) {
		recurse_submodules = git_config_bool(var, value);
		return 0;
	}
	if (!strcasecmp(var, "submodule.propagateBranches")) {
		submodule_propagate_branches = git_config_bool(var, value);
		return 0;
	}

	if (git_color_config(var, value, cb) < 0)
		return -1;

	return git_default_config(var, value, ctx, cb);
}

static const char *branch_get_color(enum color_branch ix)
{
	if (want_color(branch_use_color))
		return branch_colors[ix];
	return "";
}

static int branch_merged(int kind, const char *name,
			 struct commit *rev, struct commit *head_rev)
{
	/*
	 * This checks whether the merge bases of branch and HEAD (or
	 * the other branch this branch builds upon) contains the
	 * branch, which means that the branch has already been merged
	 * safely to HEAD (or the other branch).
	 */
	struct commit *reference_rev = NULL;
	const char *reference_name = NULL;
	void *reference_name_to_free = NULL;
	int merged;

	if (kind == FILTER_REFS_BRANCHES) {
		struct branch *branch = branch_get(name);
		const char *upstream = branch_get_upstream(branch, NULL);
		struct object_id oid;

		if (upstream &&
		    (reference_name = reference_name_to_free =
		     refs_resolve_refdup(get_main_ref_store(the_repository), upstream, RESOLVE_REF_READING,
					 &oid, NULL)) != NULL)
			reference_rev = lookup_commit_reference(the_repository,
								&oid);
	}
	if (!reference_rev)
		reference_rev = head_rev;

	merged = reference_rev ? repo_in_merge_bases(the_repository, rev,
						     reference_rev) : 0;
	if (merged < 0)
		exit(128);

	/*
	 * After the safety valve is fully redefined to "check with
	 * upstream, if any, otherwise with HEAD", we should just
	 * return the result of the repo_in_merge_bases() above without
	 * any of the following code, but during the transition period,
	 * a gentle reminder is in order.  Callers that opt out of the
	 * HEAD fallback by passing head_rev=NULL are not interested in
	 * the reminder either: they have already established that the
	 * branch has an upstream, so HEAD is irrelevant to the decision.
	 */
	if (head_rev && head_rev != reference_rev) {
		int expect = repo_in_merge_bases(the_repository, rev, head_rev);
		if (expect < 0)
			exit(128);
		if (expect == merged)
			; /* okay */
		else if (merged)
			warning(_("deleting branch '%s' that has been merged to\n"
				"         '%s', but not yet merged to HEAD"),
				name, reference_name);
		else
			warning(_("not deleting branch '%s' that is not yet merged to\n"
				"         '%s', even though it is merged to HEAD"),
				name, reference_name);
	}
	free(reference_name_to_free);
	return merged;
}

enum delete_branch_flags {
	DELETE_BRANCH_FORCE = (1 << 0),
	DELETE_BRANCH_QUIET = (1 << 1),
	DELETE_BRANCH_SKIP_UNMERGED = (1 << 2),
	DELETE_BRANCH_NO_HEAD_FALLBACK = (1 << 3),
	DELETE_BRANCH_DRY_RUN = (1 << 4),
	DELETE_BRANCH_INTEGRATED = (1 << 5),
	DELETE_BRANCH_REMOVE_WORKTREES = (1 << 6),
};

static int check_branch_commit(const char *branchname, const char *refname,
			       const struct object_id *oid, struct commit *head_rev,
			       int kinds, unsigned int flags)
{
	struct commit *rev = lookup_commit_reference(the_repository, oid);
	if (!(flags & DELETE_BRANCH_FORCE) && !rev) {
		error(_("couldn't look up commit object for '%s'"), refname);
		return -1;
	}
	if (!(flags & DELETE_BRANCH_FORCE) &&
	    !branch_merged(kinds, branchname, rev, head_rev)) {
		if (!(flags & DELETE_BRANCH_SKIP_UNMERGED)) {
			error(_("the branch '%s' is not fully merged"),
			      branchname);
			advise_if_enabled(ADVICE_FORCE_DELETE_BRANCH,
					  _("If you are sure you want to delete it, "
					  "run 'git branch -D %s'"), branchname);
		}
		return -1;
	}
	return 0;
}

static void delete_branch_config(const char *branchname)
{
	struct strbuf buf = STRBUF_INIT;
	strbuf_addf(&buf, "branch.%s", branchname);
	if (repo_config_rename_section(the_repository, buf.buf, NULL) < 0)
		warning(_("update of config-file failed"));
	strbuf_release(&buf);
}

static struct worktree *removable_worktree(struct worktree **worktrees,
					   const char *refname)
{
	for (; *worktrees; worktrees++) {
		struct worktree *wt = *worktrees;

		if (!is_main_worktree(wt) && !wt->is_current &&
		    wt->head_ref && !strcmp(wt->head_ref, refname))
			return wt;
	}
	return NULL;
}

static bool worktree_blocks_removal(struct worktree *wt, struct strbuf *reason)
{
	if (worktree_lock_reason(wt)) {
		strbuf_addf(reason, _("worktree '%s' is locked"), wt->path);
		return true;
	}
	if (validate_worktree(wt, reason, WT_VALIDATE_WORKTREE_MISSING_OK))
		return true;
	if (!file_exists(wt->path))
		return false;
	if (worktree_has_submodules(wt)) {
		strbuf_addf(reason, _("worktree '%s' contains submodules"),
			    wt->path);
		return true;
	}
	if (worktree_has_changes(wt)) {
		strbuf_addf(reason,
			    _("worktree '%s' contains modified or untracked files"),
			    wt->path);
		return true;
	}
	return false;
}

static int remove_worktree(const struct worktree *wt, unsigned int flags)
{
	struct child_process cp = CHILD_PROCESS_INIT;
	bool dry_run = flags & DELETE_BRANCH_DRY_RUN;

	if (!dry_run) {
		cp.git_cmd = 1;
		strvec_pushl(&cp.args, "worktree", "remove", wt->path, NULL);
		if (run_command(&cp))
			return -1;
	}
	if (!(flags & DELETE_BRANCH_QUIET))
		printf(dry_run ? _("Would remove worktree '%s'.\n") :
				 _("Removed worktree '%s'.\n"),
		       wt->path);
	return 0;
}

static int delete_branches(int argc, const char **argv, int kinds,
			   unsigned int flags, struct strmap *landed_commits)
{
	struct commit *head_rev = NULL;
	struct object_id oid;
	char *name = NULL;
	const char *fmt;
	int i;
	int ret = 0;
	int remote_branch = 0;
	struct strbuf bname = STRBUF_INIT;
	struct strbuf reason = STRBUF_INIT;
	enum interpret_branch_kind allowed_interpret;
	struct string_list refs_to_delete = STRING_LIST_INIT_DUP;
	struct string_list_item *item;
	struct worktree **worktrees = NULL;
	int branch_name_pos;
	const char *fmt_remotes = "refs/remotes/%s";
	static const char *const msg_templates[2][3] = {
		{
			N_("Would delete branch %s (was %s, landed as %s).\n"),
			N_("Would delete remote-tracking branch %s (was %s).\n"),
			N_("Would delete branch %s (was %s).\n"),
		},
		{
			N_("Deleted branch %s (was %s, landed as %s).\n"),
			N_("Deleted remote-tracking branch %s (was %s).\n"),
			N_("Deleted branch %s (was %s).\n"),
		},
	};
	bool dry_run = flags & DELETE_BRANCH_DRY_RUN;
	const char *const *use_msg = msg_templates[!dry_run];

	switch (kinds) {
	case FILTER_REFS_REMOTES:
		fmt = fmt_remotes;
		/* For subsequent UI messages */
		remote_branch = 1;
		allowed_interpret = INTERPRET_BRANCH_REMOTE;

		flags |= DELETE_BRANCH_FORCE;
		break;
	case FILTER_REFS_BRANCHES:
		fmt = "refs/heads/%s";
		allowed_interpret = INTERPRET_BRANCH_LOCAL;
		break;
	default:
		die(_("cannot use -a with -d"));
	}
	branch_name_pos = strcspn(fmt, "%");

	if (!(flags & DELETE_BRANCH_FORCE) &&
	    !(flags & DELETE_BRANCH_NO_HEAD_FALLBACK))
		head_rev = lookup_commit_reference(the_repository, &head_oid);

	if (flags & DELETE_BRANCH_REMOVE_WORKTREES)
		worktrees = get_worktrees(the_repository);

	for (i = 0; i < argc; i++, strbuf_reset(&bname)) {
		char *target = NULL;
		int ref_flags = 0;
		struct worktree *wt = NULL;

		copy_branchname(the_repository, &bname,
				argv[i], allowed_interpret);
		free(name);
		name = mkpathdup(fmt, bname.buf);

		if (kinds == FILTER_REFS_BRANCHES) {
			const char *path;
			if ((path = branch_bisecting(name))) {
				error(_("cannot delete branch '%s' "
					"used by worktree at '%s' for bisect"),
					      bname.buf, path);
				ret = 1;
				continue;
			}
			if ((path = branch_checked_out(name))) {
				if (worktrees)
					wt = removable_worktree(worktrees, name);
				if (!wt) {
					error(_("cannot delete branch '%s' "
						"used by worktree at '%s'"),
					      bname.buf, path);
					ret = 1;
					continue;
				}
			}
		}

		target = refs_resolve_refdup(get_main_ref_store(the_repository),
					     name,
					     RESOLVE_REF_READING
					     | RESOLVE_REF_NO_RECURSE
					     | RESOLVE_REF_ALLOW_BAD_NAME,
					     &oid, &ref_flags);
		if (!target) {
			if (remote_branch) {
				error(_("remote-tracking branch '%s' not found"), bname.buf);
			} else {
				char *virtual_name = mkpathdup(fmt_remotes, bname.buf);
				char *virtual_target = refs_resolve_refdup(get_main_ref_store(the_repository),
									   virtual_name,
									   RESOLVE_REF_READING
									   | RESOLVE_REF_NO_RECURSE
									   | RESOLVE_REF_ALLOW_BAD_NAME,
									   &oid,
									   &ref_flags);
				FREE_AND_NULL(virtual_name);

				if (virtual_target)
					error(_("branch '%s' not found.\n"
						"Did you forget --remote?"),
						bname.buf);
				else
					error(_("branch '%s' not found"), bname.buf);
				FREE_AND_NULL(virtual_target);
			}
			ret = 1;
			continue;
		}

		if (!(ref_flags & (REF_ISSYMREF|REF_ISBROKEN)) &&
		    !(landed_commits &&
		      strmap_contains(landed_commits, bname.buf)) &&
		    check_branch_commit(bname.buf, name, &oid, head_rev, kinds,
					flags)) {
			if (!(flags & DELETE_BRANCH_SKIP_UNMERGED))
				ret = 1;
			goto next;
		}

		if (wt && !(flags & DELETE_BRANCH_SKIP_UNMERGED)) {
			strbuf_reset(&reason);
			if (worktree_blocks_removal(wt, &reason)) {
				error(_("cannot delete branch '%s': %s"),
				      bname.buf, reason.buf);
				ret = 1;
				goto next;
			}
		}
		if (wt && remove_worktree(wt, flags)) {
			ret = 1;
			goto next;
		}

		item = string_list_append(&refs_to_delete, name);
		item->util = xstrdup((ref_flags & REF_ISBROKEN) ? "broken"
				    : (ref_flags & REF_ISSYMREF) ? target
				    : repo_find_unique_abbrev(the_repository, &oid, DEFAULT_ABBREV));

	next:
		free(target);
	}

	if (!dry_run &&
	    refs_delete_refs(get_main_ref_store(the_repository), NULL, &refs_to_delete, REF_NO_DEREF))
		ret = 1;

	for_each_string_list_item(item, &refs_to_delete) {
		char *describe_ref = item->util;
		char *name = item->string;
		char *refname = name + branch_name_pos;
		struct commit *landed = landed_commits ?
			strmap_get(landed_commits, refname) : NULL;

		if (dry_run ||
		    !refs_ref_exists(get_main_ref_store(the_repository), name)) {
			if (flags & DELETE_BRANCH_QUIET)
				;
			else if (landed)
				printf(_(use_msg[0]), refname, describe_ref,
				       repo_find_unique_abbrev(the_repository,
							       &landed->object.oid,
							       DEFAULT_ABBREV));
			else if (remote_branch)
				printf(_(use_msg[1]), refname, describe_ref);
			else
				printf(_(use_msg[2]), refname, describe_ref);
			if (!dry_run)
				delete_branch_config(refname);
		}
		free(describe_ref);
	}
	string_list_clear(&refs_to_delete, 0);
	if (worktrees)
		free_worktrees(worktrees);

	free(name);
	strbuf_release(&bname);
	strbuf_release(&reason);

	return ret;
}

static int calc_maxwidth(struct ref_array *refs, int remote_bonus)
{
	int i, max = 0;
	for (i = 0; i < refs->nr; i++) {
		struct ref_array_item *it = refs->items[i];
		const char *desc = it->refname;
		int w;

		skip_prefix(it->refname, "refs/heads/", &desc);
		skip_prefix(it->refname, "refs/remotes/", &desc);
		if (it->kind == FILTER_REFS_DETACHED_HEAD) {
			char *head_desc = get_head_description();
			w = utf8_strwidth(head_desc);
			free(head_desc);
		} else
			w = utf8_strwidth(desc);

		if (it->kind == FILTER_REFS_REMOTES)
			w += remote_bonus;
		if (w > max)
			max = w;
	}
	return max;
}

static const char *quote_literal_for_format(const char *s)
{
	static struct strbuf buf = STRBUF_INIT;

	strbuf_reset(&buf);
	while (strbuf_expand_step(&buf, &s))
		strbuf_addstr(&buf, "%%");
	return buf.buf;
}

static char *build_format(struct ref_filter *filter, int maxwidth, const char *remote_prefix)
{
	struct strbuf fmt = STRBUF_INIT;
	struct strbuf local = STRBUF_INIT;
	struct strbuf remote = STRBUF_INIT;

	strbuf_addf(&local, "%%(if)%%(HEAD)%%(then)* %s%%(else)%%(if)%%(worktreepath)%%(then)+ %s%%(else)  %s%%(end)%%(end)",
			branch_get_color(BRANCH_COLOR_CURRENT),
			branch_get_color(BRANCH_COLOR_WORKTREE),
			branch_get_color(BRANCH_COLOR_LOCAL));
	strbuf_addf(&remote, "  %s",
		    branch_get_color(BRANCH_COLOR_REMOTE));

	if (filter->verbose) {
		struct strbuf obname = STRBUF_INIT;

		if (filter->abbrev < 0)
			strbuf_addf(&obname, "%%(objectname:short)");
		else if (!filter->abbrev)
			strbuf_addf(&obname, "%%(objectname)");
		else
			strbuf_addf(&obname, "%%(objectname:short=%d)", filter->abbrev);

		strbuf_addf(&local, "%%(align:%d,left)%%(refname:lstrip=2)%%(end)", maxwidth);
		strbuf_addstr(&local, branch_get_color(BRANCH_COLOR_RESET));
		strbuf_addf(&local, " %s ", obname.buf);

		if (filter->verbose > 1)
		{
			strbuf_addf(&local, "%%(if:notequals=*)%%(HEAD)%%(then)%%(if)%%(worktreepath)%%(then)(%s%%(worktreepath)%s) %%(end)%%(end)",
				    branch_get_color(BRANCH_COLOR_WORKTREE), branch_get_color(BRANCH_COLOR_RESET));
			strbuf_addf(&local, "%%(if)%%(upstream)%%(then)[%s%%(upstream:short)%s%%(if)%%(upstream:track)"
				    "%%(then): %%(upstream:track,nobracket)%%(end)] %%(end)%%(contents:subject)",
				    branch_get_color(BRANCH_COLOR_UPSTREAM), branch_get_color(BRANCH_COLOR_RESET));
		}
		else
			strbuf_addf(&local, "%%(if)%%(upstream:track)%%(then)%%(upstream:track) %%(end)%%(contents:subject)");

		strbuf_addf(&remote, "%%(align:%d,left)%s%%(refname:lstrip=2)%%(end)%s"
			    "%%(if)%%(symref)%%(then) -> %%(symref:short)"
			    "%%(else) %s %%(contents:subject)%%(end)",
			    maxwidth, quote_literal_for_format(remote_prefix),
			    branch_get_color(BRANCH_COLOR_RESET), obname.buf);
		strbuf_release(&obname);
	} else {
		strbuf_addf(&local, "%%(refname:lstrip=2)%s%%(if)%%(symref)%%(then) -> %%(symref:short)%%(end)",
			    branch_get_color(BRANCH_COLOR_RESET));
		strbuf_addf(&remote, "%s%%(refname:lstrip=2)%s%%(if)%%(symref)%%(then) -> %%(symref:short)%%(end)",
			    quote_literal_for_format(remote_prefix),
			    branch_get_color(BRANCH_COLOR_RESET));
	}

	strbuf_addf(&fmt, "%%(if:notequals=refs/remotes)%%(refname:rstrip=-2)%%(then)%s%%(else)%s%%(end)", local.buf, remote.buf);

	strbuf_release(&local);
	strbuf_release(&remote);
	return strbuf_detach(&fmt, NULL);
}

static void print_ref_list(struct ref_filter *filter, struct ref_sorting *sorting,
			   struct ref_format *format, struct string_list *output)
{
	int i;
	struct ref_array array;
	int maxwidth = 0;
	const char *remote_prefix = "";
	char *to_free = NULL;

	/*
	 * If we are listing more than just remote branches,
	 * then remote branches will have a "remotes/" prefix.
	 * We need to account for this in the width.
	 */
	if (filter->kind != FILTER_REFS_REMOTES)
		remote_prefix = "remotes/";

	memset(&array, 0, sizeof(array));

	filter_refs(&array, filter, filter->kind);

	if (filter->verbose)
		maxwidth = calc_maxwidth(&array, strlen(remote_prefix));

	if (!format->format)
		format->format = to_free = build_format(filter, maxwidth, remote_prefix);
	format->use_color = branch_use_color;

	if (verify_ref_format(format))
		die(_("unable to parse format string"));

	filter_ahead_behind(the_repository, &array);
	ref_array_sort(sorting, &array);

	if (column_active(colopts)) {
		struct strbuf out = STRBUF_INIT, err = STRBUF_INIT;

		assert(!filter->verbose && "--column and --verbose are incompatible");

		for (i = 0; i < array.nr; i++) {
			strbuf_reset(&err);
			strbuf_reset(&out);
			if (format_ref_array_item(array.items[i], format, &out, &err))
				die("%s", err.buf);

			/* format to a string_list to let print_columns() do its job */
			string_list_append(output, out.buf);
		}

		strbuf_release(&err);
		strbuf_release(&out);
	} else {
		print_formatted_ref_array(&array, format);
	}

	ref_array_clear(&array);
	free(to_free);
}

static void print_current_branch_name(void)
{
	int flags;
	const char *refname = refs_resolve_ref_unsafe(get_main_ref_store(the_repository),
						      "HEAD", 0, NULL, &flags);
	const char *shortname;
	if (!refname)
		die(_("could not resolve HEAD"));
	else if (!(flags & REF_ISSYMREF))
		return;
	else if (skip_prefix(refname, "refs/heads/", &shortname))
		puts(shortname);
	else
		die(_("HEAD (%s) points outside of refs/heads/"), refname);
}

static void reject_rebase_or_bisect_branch(struct worktree **worktrees,
					   const char *target)
{
	int i;

	for (i = 0; worktrees[i]; i++) {
		struct worktree *wt = worktrees[i];

		if (!wt->is_detached)
			continue;

		if (is_worktree_being_rebased(wt, target))
			die(_("branch %s is being rebased at %s"),
			    target, wt->path);

		if (is_worktree_being_bisected(wt, target))
			die(_("branch %s is being bisected at %s"),
			    target, wt->path);
	}
}

/*
 * Update all per-worktree HEADs pointing at the old ref to point the new ref.
 * This will be used when renaming a branch. Returns 0 if successful, non-zero
 * otherwise.
 */
static int replace_each_worktree_head_symref(struct worktree **worktrees,
					     const char *oldref, const char *newref,
					     const char *logmsg)
{
	int ret = 0;
	int i;

	for (i = 0; worktrees[i]; i++) {
		struct ref_store *refs;

		if (worktrees[i]->is_detached)
			continue;
		if (!worktrees[i]->head_ref)
			continue;
		if (strcmp(oldref, worktrees[i]->head_ref))
			continue;

		refs = get_worktree_ref_store(worktrees[i]);
		if (refs_update_symref(refs, "HEAD", newref, logmsg))
			ret = error(_("HEAD of working tree %s is not updated"),
				    worktrees[i]->path);
	}

	return ret;
}

#define IS_HEAD 1
#define IS_ORPHAN 2

static void copy_or_rename_branch(const char *oldname, const char *newname, int copy, int force)
{
	struct strbuf oldref = STRBUF_INIT, newref = STRBUF_INIT, logmsg = STRBUF_INIT;
	struct strbuf oldsection = STRBUF_INIT, newsection = STRBUF_INIT;
	const char *interpreted_oldname = NULL;
	const char *interpreted_newname = NULL;
	int recovery = 0, oldref_usage = 0;
	struct worktree **worktrees = get_worktrees(the_repository);

	if (check_branch_ref(the_repository, &oldref, oldname)) {
		/*
		 * Bad name --- this could be an attempt to rename a
		 * ref that we used to allow to be created by accident.
		 */
		if (refs_ref_exists(get_main_ref_store(the_repository), oldref.buf))
			recovery = 1;
		else {
			int code = die_message(_("invalid branch name: '%s'"), oldname);
			advise_if_enabled(ADVICE_REF_SYNTAX,
					  _("See 'git help check-ref-format'"));
			exit(code);
		}
	}

	for (int i = 0; worktrees[i]; i++) {
		struct worktree *wt = worktrees[i];

		if (wt->head_ref && !strcmp(oldref.buf, wt->head_ref)) {
			oldref_usage |= IS_HEAD;
			if (is_null_oid(&wt->head_oid))
				oldref_usage |= IS_ORPHAN;
			break;
		}
	}

	if ((copy || !(oldref_usage & IS_HEAD)) && !refs_ref_exists(get_main_ref_store(the_repository), oldref.buf)) {
		if (oldref_usage & IS_HEAD)
			die(_("no commit on branch '%s' yet"), oldname);
		else
			die(_("no branch named '%s'"), oldname);
	}

	/*
	 * A command like "git branch -M currentbranch currentbranch" cannot
	 * cause the worktree to become inconsistent with HEAD, so allow it.
	 */
	if (!strcmp(oldname, newname))
		validate_branchname(newname, &newref);
	else
		validate_new_branchname(newname, &newref, force);

	reject_rebase_or_bisect_branch(worktrees, oldref.buf);

	if (!skip_prefix(oldref.buf, "refs/heads/", &interpreted_oldname) ||
	    !skip_prefix(newref.buf, "refs/heads/", &interpreted_newname)) {
		BUG("expected prefix missing for refs");
	}

	if (copy)
		strbuf_addf(&logmsg, "Branch: copied %s to %s",
			    oldref.buf, newref.buf);
	else
		strbuf_addf(&logmsg, "Branch: renamed %s to %s",
			    oldref.buf, newref.buf);

	if (!copy && !(oldref_usage & IS_ORPHAN) &&
	    refs_rename_ref(get_main_ref_store(the_repository), oldref.buf, newref.buf, logmsg.buf))
		die(_("branch rename failed"));
	if (copy && refs_copy_existing_ref(get_main_ref_store(the_repository), oldref.buf, newref.buf, logmsg.buf))
		die(_("branch copy failed"));

	if (recovery) {
		if (copy)
			warning(_("created a copy of a misnamed branch '%s'"),
				interpreted_oldname);
		else
			warning(_("renamed a misnamed branch '%s' away"),
				interpreted_oldname);
	}

	if (!copy && (oldref_usage & IS_HEAD) &&
	    replace_each_worktree_head_symref(worktrees, oldref.buf, newref.buf,
					      logmsg.buf))
		die(_("branch renamed to %s, but HEAD is not updated"), newname);

	strbuf_release(&logmsg);

	strbuf_addf(&oldsection, "branch.%s", interpreted_oldname);
	strbuf_addf(&newsection, "branch.%s", interpreted_newname);
	if (!copy && repo_config_rename_section(the_repository, oldsection.buf, newsection.buf) < 0)
		die(_("branch is renamed, but update of config-file failed"));
	if (copy && strcmp(interpreted_oldname, interpreted_newname) &&
	    repo_config_copy_section(the_repository, oldsection.buf, newsection.buf) < 0)
		die(_("branch is copied, but update of config-file failed"));
	strbuf_release(&oldref);
	strbuf_release(&newref);
	strbuf_release(&oldsection);
	strbuf_release(&newsection);
	free_worktrees(worktrees);
}

static int parse_opt_forked(const struct option *opt, const char *arg, int unset)
{
	struct ref_filter *filter = opt->value;

	BUG_ON_OPT_NEG(unset);
	if (ref_filter_forked_add(filter, arg) < 0)
		die(_("'%s' is not a valid branch or pattern"), arg);
	return 0;
}

struct stacked_branch_data {
	struct strset *deletable_branch_names;
	struct strset *protected_branch_names;
};

static int collect_stacked_branch_base(const struct reference *ref,
				       void *cb_data)
{
	struct stacked_branch_data *data = cb_data;
	const char *branch_name;
	struct branch *branch;
	const char *upstream_refname;
	const char *upstream_branch_name;

	if (!skip_prefix(ref->name, "refs/heads/", &branch_name))
		BUG("expected local branch ref, got '%s'", ref->name);
	if (strset_contains(data->deletable_branch_names, branch_name))
		return 0;

	branch = branch_get(branch_name);
	upstream_refname = branch_get_upstream(branch, NULL);
	if (!upstream_refname ||
	    !skip_prefix(upstream_refname, "refs/heads/",
			 &upstream_branch_name) ||
	    !strset_contains(data->deletable_branch_names,
			    upstream_branch_name))
		return 0;

	strset_add(data->protected_branch_names, upstream_branch_name);
	return 0;
}

static void protect_stacked_branch_bases(struct ref_store *refs,
					 struct strset *deletable_branch_names,
					 struct strset *protected_branch_names)
{
	struct stacked_branch_data data = {
		.deletable_branch_names = deletable_branch_names,
		.protected_branch_names = protected_branch_names,
	};
	struct refs_for_each_ref_options opts = {
		.prefix = "refs/heads/",
	};
	struct hashmap_iter iter;
	struct strmap_entry *entry;

	refs_for_each_ref_ext(refs, collect_stacked_branch_base, &data, &opts);

	strset_for_each_entry(protected_branch_names, &iter, entry)
		strset_remove(deletable_branch_names, entry->key);
}

static void clear_deleted_upstreams(struct strset *protected_branch_names,
				    struct strset *deletable_branch_names)
{
	struct strbuf key = STRBUF_INIT;
	struct hashmap_iter iter;
	struct strmap_entry *entry;

	strset_for_each_entry(protected_branch_names, &iter, entry) {
		struct branch *branch = branch_get(entry->key);
		const char *upstream_refname = branch_get_upstream(branch, NULL);
		const char *upstream_branch_name;

		if (!upstream_refname ||
		    !skip_prefix(upstream_refname, "refs/heads/",
				 &upstream_branch_name) ||
		    !strset_contains(deletable_branch_names,
				    upstream_branch_name))
			continue;

		strbuf_addf(&key, "branch.%s.merge", branch->name);
		repo_config_set_gently(the_repository, key.buf, NULL);
		strbuf_reset(&key);
		strbuf_addf(&key, "branch.%s.remote", branch->name);
		repo_config_set_gently(the_repository, key.buf, NULL);
		strbuf_reset(&key);
	}

	strbuf_release(&key);
}

static int branch_pushes_to_upstream(struct branch *branch,
				     const char *upstream)
{
	struct remote *remote = remote_get(remote_for_branch(branch, NULL));
	char *push_refname = NULL;
	char *tracking = NULL;
	int ret = 0;

	if (!remote)
		return 0;
	if (remote->push.nr)
		push_refname = apply_refspecs(&remote->push, branch->refname);
	else
		push_refname = xstrdup(branch->refname);
	if (push_refname)
		tracking = apply_refspecs(&remote->fetch, push_refname);
	if (tracking && !strcmp(tracking, upstream))
		ret = 1;

	free(push_refname);
	free(tracking);
	return ret;
}

enum change_state {
	CHANGE_MISSING,
	CHANGE_LANDED,
	CHANGE_NEEDS_MERGE,
};

struct branch_change {
	char *path;
	struct object_id base_oid, branch_oid, upstream_oid;
	unsigned short base_mode, branch_mode;
	enum change_state state;
};

struct landing_search {
	const char *branch_name;
	struct commit *rev;
	struct commit *upstream;
	struct branch_change *changes;
	size_t changes_nr, changes_alloc;
};

define_commit_slab(changed_paths, struct string_list *);

static void collect_branch_changes(struct landing_search *search,
				   struct commit *base)
{
	struct diff_options diffopt;

	repo_diff_setup(the_repository, &diffopt);
	diffopt.flags.recursive = 1;
	diffopt.output_format = DIFF_FORMAT_NO_OUTPUT;
	diff_setup_done(&diffopt);
	diff_tree_oid(get_commit_tree_oid(base),
		      get_commit_tree_oid(search->rev), "", &diffopt);
	for (int i = 0; i < diff_queued_diff.nr; i++) {
		struct diff_filepair *p = diff_queued_diff.queue[i];
		struct branch_change *change;

		ALLOC_GROW(search->changes, search->changes_nr + 1,
			   search->changes_alloc);
		change = &search->changes[search->changes_nr++];
		change->path = xstrdup(p->two->path);
		oidcpy(&change->base_oid, DIFF_FILE_VALID(p->one) ?
		       &p->one->oid : null_oid(the_hash_algo));
		oidcpy(&change->branch_oid, DIFF_FILE_VALID(p->two) ?
		       &p->two->oid : null_oid(the_hash_algo));
		change->base_mode = p->one->mode;
		change->branch_mode = p->two->mode;
	}
	diff_flush(&diffopt);
}

static bool mergeable_as_text(const mmfile_t *file)
{
	return file->size <= MAX_XDIFF_SIZE &&
	       !buffer_is_binary(file->ptr, file->size);
}

static int merge_keeps_upstream(const struct branch_change *change)
{
	mmfile_t base, upstream, branch;
	mmfile_t result = { 0 };
	xmparam_t xmp = { .level = XDL_MERGE_ZEALOUS };
	int ret;

	read_mmblob(&base, the_repository->objects, &change->base_oid);
	read_mmblob(&upstream, the_repository->objects, &change->upstream_oid);
	read_mmblob(&branch, the_repository->objects, &change->branch_oid);
	ret = mergeable_as_text(&base) && mergeable_as_text(&upstream) &&
	      mergeable_as_text(&branch) &&
	      !xdl_merge(&base, &upstream, &branch, &xmp, &result) &&
	      result.size == upstream.size &&
	      !memcmp(result.ptr, upstream.ptr, upstream.size);

	free(base.ptr);
	free(upstream.ptr);
	free(branch.ptr);
	free(result.ptr);
	return ret;
}

static enum change_state change_state_at(struct branch_change *change,
					 struct commit *commit)
{
	unsigned short mode;

	if (get_tree_entry(the_repository, get_commit_tree_oid(commit),
			   change->path, &change->upstream_oid, &mode) ||
	    S_ISDIR(mode))
		return is_null_oid(&change->branch_oid) ?
			CHANGE_LANDED : CHANGE_MISSING;
	if (oideq(&change->upstream_oid, &change->branch_oid))
		return mode == change->branch_mode ?
			CHANGE_LANDED : CHANGE_MISSING;
	if (is_null_oid(&change->base_oid) ||
	    is_null_oid(&change->branch_oid) ||
	    oideq(&change->upstream_oid, &change->base_oid) ||
	    mode != change->branch_mode || !S_ISREG(mode) ||
	    !S_ISREG(change->base_mode))
		return CHANGE_MISSING;
	return CHANGE_NEEDS_MERGE;
}

static int changes_landed(struct landing_search *search,
			  struct commit *commit)
{
	for (size_t i = 0; i < search->changes_nr; i++) {
		struct branch_change *change = &search->changes[i];

		change->state = change_state_at(change, commit);
		if (change->state == CHANGE_MISSING)
			return 0;
	}
	for (size_t i = 0; i < search->changes_nr; i++) {
		struct branch_change *change = &search->changes[i];

		if (change->state == CHANGE_NEEDS_MERGE &&
		    !merge_keeps_upstream(change))
			return 0;
	}
	return 1;
}

static struct string_list *changed_paths_of(struct changed_paths *cache,
					    struct diff_options *diffopt,
					    struct commit *commit)
{
	struct string_list **paths = changed_paths_at(cache, commit);
	struct commit *parent;

	if (*paths)
		return *paths;

	CALLOC_ARRAY(*paths, 1);
	string_list_init_dup(*paths);
	parent = commit->parents ? commit->parents->item : NULL;
	if (parent && repo_parse_commit(the_repository, parent))
		die(_("could not parse commit %s"),
		    oid_to_hex(&parent->object.oid));
	diff_tree_oid(parent ? get_commit_tree_oid(parent) : NULL,
		      get_commit_tree_oid(commit), "", diffopt);
	for (int i = 0; i < diff_queued_diff.nr; i++) {
		struct diff_filepair *p = diff_queued_diff.queue[i];

		string_list_append(*paths, p->two->path);
	}
	diff_flush(diffopt);
	string_list_sort(*paths);
	return *paths;
}

static void free_changed_paths(struct string_list **paths)
{
	if (!*paths)
		return;
	string_list_clear(*paths, 0);
	free(*paths);
}

static int touches_changes(struct string_list *paths,
			   const struct landing_search *search)
{
	for (size_t i = 0; i < search->changes_nr; i++)
		if (string_list_has_string(paths, search->changes[i].path))
			return 1;
	return 0;
}

static struct commit *find_landed_commit(struct landing_search *search,
					 struct changed_paths *cache,
					 struct diff_options *diffopt)
{
	struct commit *commit, *landed = NULL;
	struct strvec args = STRVEC_INIT;
	struct rev_info revs;

	strvec_pushl(&args, "rev-list", "--reverse",
		     oid_to_hex(&search->upstream->object.oid), NULL);
	strvec_pushf(&args, "^%s", oid_to_hex(&search->rev->object.oid));

	repo_init_revisions(the_repository, &revs, NULL);
	setup_revisions_from_strvec(&args, &revs, NULL);
	if (prepare_revision_walk(&revs))
		die(_("revision walk setup failed"));
	while (!landed && (commit = get_revision(&revs)))
		if (touches_changes(changed_paths_of(cache, diffopt, commit),
				    search) &&
		    changes_landed(search, commit))
			landed = commit;
	release_revisions(&revs);
	clear_commit_marks(search->upstream, ALL_REV_FLAGS);
	clear_commit_marks(search->rev, ALL_REV_FLAGS);
	strvec_clear(&args);
	return landed;
}

static void find_landed_commits(struct landing_search *searches,
				size_t searches_nr,
				struct strmap *landed_commits)
{
	struct changed_paths cache;
	struct diff_options diffopt;

	for (size_t i = 0; i < searches_nr; i++) {
		struct landing_search *search = &searches[i];
		struct commit_list *merge_bases = NULL;

		if (repo_get_merge_bases(the_repository, search->upstream,
					 search->rev, &merge_bases) < 0)
			exit(128);
		if (merge_bases)
			collect_branch_changes(search, merge_bases->item);
		commit_list_free(merge_bases);
	}

	repo_diff_setup(the_repository, &diffopt);
	diffopt.flags.recursive = 1;
	diffopt.output_format = DIFF_FORMAT_NO_OUTPUT;
	diffopt.no_free = 1;
	diff_setup_done(&diffopt);
	init_changed_paths(&cache);

	for (size_t i = 0; i < searches_nr; i++) {
		struct commit *landed;

		if (!searches[i].changes_nr)
			continue;
		landed = find_landed_commit(&searches[i], &cache, &diffopt);
		if (landed)
			strmap_put(landed_commits, searches[i].branch_name,
				   landed);
	}

	deep_clear_changed_paths(&cache, free_changed_paths);
	diffopt.no_free = 0;
	diff_free(&diffopt);
}

static bool opted_out_of_delete_merged(struct strbuf *key,
				       const char *branch_name,
				       unsigned int flags)
{
	int opt_out;

	strbuf_reset(key);
	strbuf_addf(key, "branch.%s.deletemerged", branch_name);
	if (repo_config_get_bool(the_repository, key->buf, &opt_out) ||
	    opt_out)
		return false;
	if (!(flags & DELETE_BRANCH_QUIET))
		fprintf(stderr,
			_("Skipping '%s' (branch.%s.deleteMerged is false)\n"),
			branch_name, branch_name);
	return true;
}

static bool kept_by_worktree(struct worktree **worktrees,
			     const char *branch_name, unsigned int flags)
{
	char *refname = xstrfmt("refs/heads/%s", branch_name);
	const char *path = branch_checked_out(refname);
	struct worktree *wt = NULL;
	struct strbuf reason = STRBUF_INIT;
	bool kept = false;

	if (path && worktrees)
		wt = removable_worktree(worktrees, refname);
	if (wt) {
		kept = worktree_blocks_removal(wt, &reason);
	} else if (path) {
		strbuf_addf(&reason, _("checked out in '%s'"), path);
		kept = true;
	}
	if (kept && !(flags & DELETE_BRANCH_QUIET))
		fprintf(stderr, _("Skipping '%s' (%s)\n"),
			branch_name, reason.buf);

	strbuf_release(&reason);
	free(refname);
	return kept;
}

static int delete_merged_branches(const struct strvec *upstreams,
				 const char **argv, unsigned int flags)
{
	struct ref_store *refs = get_main_ref_store(the_repository);
	struct ref_filter filter = REF_FILTER_INIT;
	struct ref_array candidates = { 0 };
	struct strset deletable_branch_names = STRSET_INIT;
	struct strset protected_branch_names = STRSET_INIT;
	struct strmap landed_commits = STRMAP_INIT;
	struct landing_search *searches = NULL;
	size_t searches_nr = 0, searches_alloc = 0;
	struct strvec branches_to_delete = STRVEC_INIT;
	struct strbuf key = STRBUF_INIT;
	struct worktree **worktrees = NULL;
	int ret = 0;

	if (flags & DELETE_BRANCH_REMOVE_WORKTREES)
		worktrees = get_worktrees(the_repository);

	for (size_t i = 0; i < upstreams->nr; i++)
		if (ref_filter_forked_add(&filter, upstreams->v[i]) < 0)
			die(_("'%s' is not a valid branch or pattern"),
			    upstreams->v[i]);

	filter.kind = FILTER_REFS_BRANCHES;
	filter.name_patterns = argv;
	filter_refs(&candidates, &filter, filter.kind);

	for (int i = 0; i < candidates.nr; i++) {
		const char *branch_refname = candidates.items[i]->refname;
		const char *branch_name;
		struct branch *branch;
		const char *upstream_refname;

		if (!skip_prefix(branch_refname, "refs/heads/", &branch_name))
			BUG("filter returned non-branch ref '%s'", branch_refname);

		branch = branch_get(branch_name);
		upstream_refname = branch_get_upstream(branch, NULL);
		if (!upstream_refname || !refs_ref_exists(refs, upstream_refname))
			continue;
		if (branch_pushes_to_upstream(branch, upstream_refname))
			continue;
		if (check_branch_commit(branch_name, branch_name,
					&candidates.items[i]->objectname, NULL,
					FILTER_REFS_BRANCHES,
					DELETE_BRANCH_SKIP_UNMERGED)) {
			struct commit *rev, *upstream;

			if (!(flags & DELETE_BRANCH_INTEGRATED))
				continue;
			rev = lookup_commit_reference(
				the_repository, &candidates.items[i]->objectname);
			upstream = lookup_commit_reference_by_name(upstream_refname);
			if (!rev || !upstream)
				continue;
			ALLOC_GROW(searches, searches_nr + 1, searches_alloc);
			searches[searches_nr++] = (struct landing_search) {
				.branch_name = branch_name,
				.rev = rev,
				.upstream = upstream,
			};
			continue;
		}

		if (!opted_out_of_delete_merged(&key, branch_name, flags) &&
		    !kept_by_worktree(worktrees, branch_name, flags))
			strset_add(&deletable_branch_names, branch_name);
	}

	find_landed_commits(searches, searches_nr, &landed_commits);
	for (size_t i = 0; i < searches_nr; i++) {
		const char *branch_name = searches[i].branch_name;

		if (strmap_contains(&landed_commits, branch_name) &&
		    !opted_out_of_delete_merged(&key, branch_name, flags) &&
		    !kept_by_worktree(worktrees, branch_name, flags))
			strset_add(&deletable_branch_names, branch_name);
	}

	protect_stacked_branch_bases(refs, &deletable_branch_names,
				     &protected_branch_names);

	for (int i = 0; i < candidates.nr; i++) {
		const char *branch_name;

		if (skip_prefix(candidates.items[i]->refname, "refs/heads/",
				&branch_name) &&
		    strset_contains(&deletable_branch_names, branch_name))
			strvec_push(&branches_to_delete, branch_name);
	}

	if (branches_to_delete.nr)
		ret = delete_branches(branches_to_delete.nr, branches_to_delete.v,
				      FILTER_REFS_BRANCHES,
				      DELETE_BRANCH_SKIP_UNMERGED |
				      DELETE_BRANCH_NO_HEAD_FALLBACK |
				      flags, &landed_commits);

	if (!ret && !(flags & DELETE_BRANCH_DRY_RUN))
		clear_deleted_upstreams(&protected_branch_names,
					&deletable_branch_names);

	strbuf_release(&key);
	strvec_clear(&branches_to_delete);
	for (size_t i = 0; i < searches_nr; i++) {
		for (size_t j = 0; j < searches[i].changes_nr; j++)
			free(searches[i].changes[j].path);
		free(searches[i].changes);
	}
	free(searches);
	strmap_clear(&landed_commits, 0);
	strset_clear(&protected_branch_names);
	strset_clear(&deletable_branch_names);
	if (worktrees)
		free_worktrees(worktrees);
	ref_array_clear(&candidates);
	ref_filter_clear(&filter);
	return ret;
}

static GIT_PATH_FUNC(edit_description, "EDIT_DESCRIPTION")

static int edit_branch_description(const char *branch_name)
{
	int exists;
	struct strbuf buf = STRBUF_INIT;
	struct strbuf name = STRBUF_INIT;

	exists = !read_branch_desc(&buf, branch_name);
	if (!buf.len || buf.buf[buf.len-1] != '\n')
		strbuf_addch(&buf, '\n');
	strbuf_commented_addf(&buf, comment_line_str,
		    _("Please edit the description for the branch\n"
		      "  %s\n"
		      "Lines starting with '%s' will be stripped.\n"),
		    branch_name, comment_line_str);
	write_file_buf(edit_description(), buf.buf, buf.len);
	strbuf_reset(&buf);
	if (launch_editor(edit_description(), &buf, NULL)) {
		strbuf_release(&buf);
		return -1;
	}
	strbuf_stripspace(&buf, comment_line_str);

	strbuf_addf(&name, "branch.%s.description", branch_name);
	if (buf.len || exists)
		repo_config_set(the_repository, name.buf, buf.len ? buf.buf : NULL);
	strbuf_release(&name);
	strbuf_release(&buf);

	return 0;
}

static void die_if_upstream_looks_like_remote(const char *new_upstream, const char *branch_name)
{
	struct strbuf remote_ref = STRBUF_INIT;
	int code;

	if (strchr(new_upstream, '/') ||
	    !remote_is_configured(remote_get(new_upstream), 0))
		return;

	strbuf_addf(&remote_ref, "refs/remotes/%s/%s", new_upstream, branch_name);
	if (!refs_ref_exists(get_main_ref_store(the_repository), remote_ref.buf)) {
		strbuf_release(&remote_ref);
		return;
	}

	code = die_message(_("--set-upstream-to takes a single <remote>/<branch> argument"));
	advise_if_enabled(ADVICE_SET_UPSTREAM_FAILURE,
			  _("Did you mean to use: git branch --set-upstream-to=%s/%s?"),
			  new_upstream, branch_name);
	strbuf_release(&remote_ref);
	exit(code);
}

int cmd_branch(int argc,
	       const char **argv,
	       const char *prefix,
	       struct repository *repo UNUSED)
{
	/* possible actions */
	int delete = 0, rename = 0, copy = 0, list = 0,
	    unset_upstream = 0, show_current = 0, edit_description = 0;
	struct strvec delete_merged = STRVEC_INIT;
	struct strvec delete_integrated = STRVEC_INIT;
	int dry_run = 0;
	int remove_worktrees = 0;
	const char *new_upstream = NULL;
	int noncreate_actions = 0;
	/* possible options */
	int reflog = 0, quiet = 0, icase = 0, force = 0,
	    recurse_submodules_explicit = 0;
	enum branch_track track;
	struct ref_filter filter = REF_FILTER_INIT;
	static struct ref_sorting *sorting;
	struct string_list sorting_options = STRING_LIST_INIT_DUP;
	struct ref_format format = REF_FORMAT_INIT;
	struct repo_config_values *cfg = repo_config_values(the_repository);
	int ret;

	struct option options[] = {
		OPT_GROUP(N_("Generic options")),
		OPT__VERBOSE(&filter.verbose,
			N_("show hash and subject, give twice for upstream branch")),
		OPT__QUIET(&quiet, N_("suppress informational messages")),
		OPT_CALLBACK_F('t', "track",  &track, "(direct|inherit)",
			N_("set branch tracking configuration"),
			PARSE_OPT_OPTARG,
			parse_opt_tracking_mode),
		OPT_SET_INT_F(0, "set-upstream", &track, N_("do not use"),
			BRANCH_TRACK_OVERRIDE, PARSE_OPT_HIDDEN),
		OPT_STRING('u', "set-upstream-to", &new_upstream, N_("upstream"), N_("change the upstream info")),
		OPT_BOOL(0, "unset-upstream", &unset_upstream, N_("unset the upstream info")),
		OPT__COLOR(&branch_use_color, N_("use colored output")),
		OPT_SET_INT_F('r', "remotes",     &filter.kind, N_("act on remote-tracking branches"),
			      FILTER_REFS_REMOTES,
			      PARSE_OPT_NONEG),
		OPT_CONTAINS(&filter.with_commit, N_("print only branches that contain the commit")),
		OPT_NO_CONTAINS(&filter.no_commit, N_("print only branches that don't contain the commit")),
		OPT_WITH(&filter.with_commit, N_("print only branches that contain the commit")),
		OPT_WITHOUT(&filter.no_commit, N_("print only branches that don't contain the commit")),
		OPT__ABBREV(&filter.abbrev),

		OPT_GROUP(N_("Specific git-branch actions:")),
		OPT_SET_INT_F('a', "all", &filter.kind, N_("list both remote-tracking and local branches"),
			      FILTER_REFS_REMOTES | FILTER_REFS_BRANCHES,
			      PARSE_OPT_NONEG),
		OPT_BIT('d', "delete", &delete, N_("delete fully merged branch"), 1),
		OPT_BIT('D', NULL, &delete, N_("delete branch (even if not merged)"), 2),
		OPT_BIT('m', "move", &rename, N_("move/rename a branch and its reflog"), 1),
		OPT_BIT('M', NULL, &rename, N_("move/rename a branch, even if target exists"), 2),
		OPT_BOOL(0, "omit-empty",  &format.array_opts.omit_empty,
			N_("do not output a newline after empty formatted refs")),
		OPT_BIT('c', "copy", &copy, N_("copy a branch and its reflog"), 1),
		OPT_BIT('C', NULL, &copy, N_("copy a branch, even if target exists"), 2),
		OPT_BOOL('l', "list", &list, N_("list branch names")),
		OPT_BOOL(0, "show-current", &show_current, N_("show current branch name")),
		OPT_BOOL(0, "create-reflog", &reflog, N_("create the branch's reflog")),
		OPT_BOOL(0, "edit-description", &edit_description,
			 N_("edit the description for the branch")),
		OPT_CALLBACK_F(0, "delete-merged", &delete_merged, N_("pattern"),
			N_("delete merged branches whose upstream matches <pattern> (repeatable)"),
			PARSE_OPT_NONEG, parse_opt_strvec),
		OPT_CALLBACK_F(0, "delete-integrated", &delete_integrated, N_("pattern"),
			N_("like --delete-merged, but also delete branches whose changes landed upstream (repeatable)"),
			PARSE_OPT_NONEG, parse_opt_strvec),
		OPT_BOOL(0, "dry-run", &dry_run,
			N_("only print which branches would be deleted")),
		OPT_BOOL(0, "remove-worktrees", &remove_worktrees,
			N_("remove the worktrees that have the deleted branches checked out")),
		OPT__FORCE(&force, N_("force creation, move/rename, deletion"), PARSE_OPT_NOCOMPLETE),
		OPT_MERGED(&filter, N_("print only branches that are merged")),
		OPT_NO_MERGED(&filter, N_("print only branches that are not merged")),
		OPT_CALLBACK_F(0, "forked", &filter, N_("branch"),
			N_("print only branches whose upstream matches <branch> (repeatable)"),
			PARSE_OPT_NONEG, parse_opt_forked),
		OPT_COLUMN(0, "column", &colopts, N_("list branches in columns")),
		OPT_REF_SORT(&sorting_options),
		OPT_CALLBACK(0, "points-at", &filter.points_at, N_("object"),
			N_("print only branches of the object"), parse_opt_object_name),
		OPT_BOOL('i', "ignore-case", &icase, N_("sorting and filtering are case insensitive")),
		OPT_BOOL(0, "recurse-submodules", &recurse_submodules_explicit, N_("recurse through submodules")),
		OPT_STRING(  0 , "format", &format.format, N_("format"), N_("format to use for the output")),
		OPT_END(),
	};

	setup_ref_filter_porcelain_msg();

	filter.kind = FILTER_REFS_BRANCHES;
	filter.abbrev = -1;

	show_usage_with_options_if_asked(argc, argv,
					 builtin_branch_usage, options);

	/*
	 * Try to set sort keys from config. If config does not set any,
	 * fall back on default (refname) sorting.
	 */
	repo_config(the_repository, git_branch_config, &sorting_options);
	if (!sorting_options.nr)
		string_list_append(&sorting_options, "refname");

	track = cfg->branch_track;

	head = refs_resolve_refdup(get_main_ref_store(the_repository), "HEAD",
				   0, &head_oid, NULL);
	if (!head)
		die(_("failed to resolve HEAD as a valid ref"));
	if (!strcmp(head, "HEAD"))
		filter.detached = 1;
	else if (!skip_prefix(head, "refs/heads/", &head))
		die(_("HEAD not found below refs/heads!"));

	argc = parse_options(argc, argv, prefix, options, builtin_branch_usage,
			     0);

	if (!delete && !rename && !copy && !edit_description && !new_upstream &&
	    !show_current && !unset_upstream && !delete_merged.nr &&
	    !delete_integrated.nr && argc == 0)
		list = 1;

	if (filter.with_commit || filter.no_commit ||
	    filter.reachable_from || filter.unreachable_from ||
	    filter.points_at.nr || filter.forked.nr)
		list = 1;

	die_for_incompatible_opt2(!!delete_merged.nr, "--delete-merged",
				  !!delete_integrated.nr, "--delete-integrated");

	noncreate_actions = !!delete + !!rename + !!copy + !!new_upstream +
			    !!show_current + !!list + !!edit_description +
			    !!unset_upstream + !!delete_merged.nr +
			    !!delete_integrated.nr;
	if (noncreate_actions > 1)
		usage_with_options(builtin_branch_usage, options);

	if (dry_run && !delete && !delete_merged.nr && !delete_integrated.nr) {
		if (rename)
			die(_("--dry-run is not supported for branch renaming"));
		if (copy)
			die(_("--dry-run is not supported for branch copying"));
		if (!noncreate_actions)
			die(_("--dry-run is not supported for branch creation"));
		die(_("--dry-run is not supported for this operation"));
	}

	if (remove_worktrees && !delete && !delete_merged.nr &&
	    !delete_integrated.nr)
		die(_("--remove-worktrees can only be used when deleting branches"));

	if (recurse_submodules_explicit) {
		if (!submodule_propagate_branches)
			die(_("branch with --recurse-submodules can only be used if submodule.propagateBranches is enabled"));
		if (noncreate_actions)
			die(_("--recurse-submodules can only be used to create branches"));
	}

	recurse_submodules =
		(recurse_submodules || recurse_submodules_explicit) &&
		submodule_propagate_branches;

	if (filter.abbrev == -1)
		filter.abbrev = DEFAULT_ABBREV;
	filter.ignore_case = icase;

	finalize_colopts(&colopts, -1);
	if (filter.verbose) {
		if (explicitly_enable_column(colopts))
			die(_("options '%s' and '%s' cannot be used together"), "--column", "--verbose");
		colopts = 0;
	}

	if (force) {
		delete *= 2;
		rename *= 2;
		copy *= 2;
	}

	if (list)
		setup_auto_pager("branch", 1);

	if (delete) {
		if (!argc)
			die(_("branch name required"));
		ret = delete_branches(argc, argv, filter.kind,
				      (delete > 1 ? DELETE_BRANCH_FORCE : 0) |
				      (quiet ? DELETE_BRANCH_QUIET : 0) |
				      (dry_run ? DELETE_BRANCH_DRY_RUN : 0) |
				      (remove_worktrees ? DELETE_BRANCH_REMOVE_WORKTREES : 0),
				      NULL);
		goto out;
	} else if (delete_merged.nr) {
		ret = delete_merged_branches(&delete_merged, argv,
					     (quiet ? DELETE_BRANCH_QUIET : 0) |
					     (dry_run ? DELETE_BRANCH_DRY_RUN : 0) |
					     (remove_worktrees ? DELETE_BRANCH_REMOVE_WORKTREES : 0));
		goto out;
	} else if (delete_integrated.nr) {
		ret = delete_merged_branches(&delete_integrated, argv,
					     (quiet ? DELETE_BRANCH_QUIET : 0) |
					     (dry_run ? DELETE_BRANCH_DRY_RUN : 0) |
					     (remove_worktrees ? DELETE_BRANCH_REMOVE_WORKTREES : 0) |
					     DELETE_BRANCH_INTEGRATED);
		goto out;
	} else if (show_current) {
		print_current_branch_name();
		ret = 0;
		goto out;
	} else if (list) {
		/*  git branch --list also shows HEAD when it is detached */
		if ((filter.kind & FILTER_REFS_BRANCHES) && filter.detached)
			filter.kind |= FILTER_REFS_DETACHED_HEAD;
		filter.name_patterns = argv;
		/*
		 * If no sorting parameter is given then we default to sorting
		 * by 'refname'. This would give us an alphabetically sorted
		 * array with the 'HEAD' ref at the beginning followed by
		 * local branches 'refs/heads/...' and finally remote-tracking
		 * branches 'refs/remotes/...'.
		 */
		sorting = ref_sorting_options(&sorting_options);
		ref_sorting_set_sort_flags_all(sorting, REF_SORTING_ICASE, icase);
		ref_sorting_set_sort_flags_all(
			sorting, REF_SORTING_DETACHED_HEAD_FIRST, 1);
		print_ref_list(&filter, sorting, &format, &output);
		print_columns(&output, colopts, NULL);
		string_list_clear(&output, 0);
		ref_sorting_release(sorting);
		ref_filter_clear(&filter);

		ret = 0;
		goto out;
	} else if (edit_description) {
		const char *branch_name;
		struct strbuf branch_ref = STRBUF_INIT;
		struct strbuf buf = STRBUF_INIT;

		if (!argc) {
			if (filter.detached)
				die(_("cannot give description to detached HEAD"));
			branch_name = head;
		} else if (argc == 1) {
			copy_branchname(the_repository, &buf, argv[0],
					INTERPRET_BRANCH_LOCAL);
			branch_name = buf.buf;
		} else {
			die(_("cannot edit description of more than one branch"));
		}

		strbuf_addf(&branch_ref, "refs/heads/%s", branch_name);
		if (!refs_ref_exists(get_main_ref_store(the_repository), branch_ref.buf)) {
			error((!argc || branch_checked_out(branch_ref.buf))
			      ? _("no commit on branch '%s' yet")
			      : _("no branch named '%s'"),
			      branch_name);
			ret = 1;
		} else if (!edit_branch_description(branch_name)) {
			ret = 0; /* happy */
		} else {
			ret = 1;
		}

		strbuf_release(&branch_ref);
		strbuf_release(&buf);

		goto out;
	} else if (copy || rename) {
		if (!argc)
			die(_("branch name required"));
		else if ((argc == 1) && filter.detached)
			die(copy? _("cannot copy the current branch while not on any")
				: _("cannot rename the current branch while not on any"));
		else if (argc == 1)
			copy_or_rename_branch(head, argv[0], copy, copy + rename > 1);
		else if (argc == 2)
			copy_or_rename_branch(argv[0], argv[1], copy, copy + rename > 1);
		else
			die(copy? _("too many branches for a copy operation")
				: _("too many arguments for a rename operation"));
	} else if (new_upstream) {
		struct branch *branch;
		struct strbuf buf = STRBUF_INIT;

		if (!argc)
			branch = branch_get(NULL);
		else if (argc == 1) {
			copy_branchname(the_repository, &buf, argv[0],
					INTERPRET_BRANCH_LOCAL);
			branch = branch_get(buf.buf);
		} else
			die(_("too many arguments to set new upstream"));

		if (!branch) {
			if (!argc || !strcmp(argv[0], "HEAD"))
				die(_("could not set upstream of HEAD to %s when "
				      "it does not point to any branch"),
				    new_upstream);
			die(_("no such branch '%s'"), argv[0]);
		}

		if (!refs_ref_exists(get_main_ref_store(the_repository), branch->refname)) {
			if (!argc || branch_checked_out(branch->refname))
				die(_("no commit on branch '%s' yet"), branch->name);
			/*
			 * Check the advice up front to avoid the ref
			 * lookups when the hint is off. The helper still
			 * calls advise_if_enabled() so the hint carries the
			 * standard "disable this message" instructions.
			 */
			if (argc == 1 &&
			    advice_enabled(ADVICE_SET_UPSTREAM_FAILURE))
				die_if_upstream_looks_like_remote(new_upstream, argv[0]);
			die(_("branch '%s' does not exist"), branch->name);
		}

		if (dwim_and_setup_tracking(the_repository, branch->name,
					    new_upstream, BRANCH_TRACK_OVERRIDE,
					    quiet)) {
			strbuf_release(&buf);
			ret = 1;
			goto out;
		}
		strbuf_release(&buf);
	} else if (unset_upstream) {
		struct branch *branch;
		struct strbuf buf = STRBUF_INIT;

		if (!argc)
			branch = branch_get(NULL);
		else if (argc == 1) {
			copy_branchname(the_repository, &buf, argv[0],
					INTERPRET_BRANCH_LOCAL);
			branch = branch_get(buf.buf);
		} else
			die(_("too many arguments to unset upstream"));

		if (!branch) {
			if (!argc || !strcmp(argv[0], "HEAD"))
				die(_("could not unset upstream of HEAD when "
				      "it does not point to any branch"));
			die(_("no such branch '%s'"), argv[0]);
		}

		if (!branch_has_merge_config(branch))
			die(_("branch '%s' has no upstream information"), branch->name);

		strbuf_reset(&buf);
		strbuf_addf(&buf, "branch.%s.remote", branch->name);
		repo_config_set_multivar(the_repository, buf.buf, NULL, NULL, CONFIG_FLAGS_MULTI_REPLACE);
		strbuf_reset(&buf);
		strbuf_addf(&buf, "branch.%s.merge", branch->name);
		repo_config_set_multivar(the_repository, buf.buf, NULL, NULL, CONFIG_FLAGS_MULTI_REPLACE);
		strbuf_release(&buf);
	} else if (!noncreate_actions && argc > 0 && argc <= 2) {
		const char *branch_name = argv[0];
		const char *start_name = argc == 2 ? argv[1] : head;

		if (filter.kind != FILTER_REFS_BRANCHES)
			die(_("the -a, and -r, options to 'git branch' do not take a branch name.\n"
				  "Did you mean to use: -a|-r --list <pattern>?"));

		if (track == BRANCH_TRACK_OVERRIDE)
			die(_("the '--set-upstream' option is no longer supported. Please use '--track' or '--set-upstream-to' instead"));

		if (recurse_submodules) {
			create_branches_recursively(the_repository, branch_name,
						    start_name, NULL, force,
						    reflog, quiet, track, 0);
			ret = 0;
			goto out;
		}
		if (create_branch(the_repository, branch_name, start_name,
				  force, 0, reflog, quiet, track, 0)) {
			ret = 1;
			goto out;
		}
	} else
		usage_with_options(builtin_branch_usage, options);

	ret = 0;

out:
	strvec_clear(&delete_merged);
	strvec_clear(&delete_integrated);
	string_list_clear(&sorting_options, 0);
	return ret;
}
