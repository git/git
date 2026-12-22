#define USE_THE_REPOSITORY_VARIABLE

#include "git-compat-util.h"
#include "advice.h"
#include "config.h"
#include "branch.h"
#include "commit-reach.h"
#include "commit-slab.h"
#include "diff.h"
#include "diffcore.h"
#include "dir.h"
#include "environment.h"
#include "gettext.h"
#include "hex.h"
#include "object-name.h"
#include "path.h"
#include "ref-filter.h"
#include "refs.h"
#include "refspec.h"
#include "remote.h"
#include "repository.h"
#include "revision.h"
#include "sequencer.h"
#include "commit.h"
#include "worktree.h"
#include "submodule-config.h"
#include "run-command.h"
#include "strmap.h"
#include "tree-walk.h"
#include "xdiff-interface.h"

struct tracking {
	struct refspec_item spec;
	struct string_list *srcs;
	const char *remote;
	int matches;
};

struct find_tracked_branch_cb {
	struct tracking *tracking;
	struct string_list ambiguous_remotes;
};

static int find_tracked_branch(struct remote *remote, void *priv)
{
	struct find_tracked_branch_cb *ftb = priv;
	struct tracking *tracking = ftb->tracking;

	if (!remote_find_tracking(remote, &tracking->spec)) {
		switch (++tracking->matches) {
		case 1:
			string_list_append_nodup(tracking->srcs, tracking->spec.src);
			tracking->remote = remote->name;
			break;
		case 2:
			/* there are at least two remotes; backfill the first one */
			string_list_append(&ftb->ambiguous_remotes, tracking->remote);
			/* fall through */
		default:
			string_list_append(&ftb->ambiguous_remotes, remote->name);
			free(tracking->spec.src);
			string_list_clear(tracking->srcs, 0);
		break;
		}
		/* remote_find_tracking() searches by src if present */
		tracking->spec.src = NULL;
	}
	return 0;
}

static int should_setup_rebase(const char *origin)
{
	switch (repo_config_values(the_repository)->autorebase) {
	case AUTOREBASE_NEVER:
		return 0;
	case AUTOREBASE_LOCAL:
		return origin == NULL;
	case AUTOREBASE_REMOTE:
		return origin != NULL;
	case AUTOREBASE_ALWAYS:
		return 1;
	}
	return 0;
}

/**
 * Install upstream tracking configuration for a branch; specifically, add
 * `branch.<name>.remote` and `branch.<name>.merge` entries.
 *
 * `flag` contains integer flags for options; currently only
 * BRANCH_CONFIG_VERBOSE is checked.
 *
 * `local` is the name of the branch whose configuration we're installing.
 *
 * `origin` is the name of the remote owning the upstream branches. NULL means
 * the upstream branches are local to this repo.
 *
 * `remotes` is a list of refs that are upstream of local
 */
static int install_branch_config_multiple_remotes(int flag, const char *local,
		const char *origin, struct string_list *remotes)
{
	const char *shortname = NULL;
	struct strbuf key = STRBUF_INIT;
	struct string_list_item *item;
	int rebasing = should_setup_rebase(origin);

	if (!remotes->nr)
		BUG("must provide at least one remote for branch config");
	if (rebasing && remotes->nr > 1)
		die(_("cannot inherit upstream tracking configuration of "
		      "multiple refs when rebasing is requested"));

	/*
	 * If the new branch is trying to track itself, something has gone
	 * wrong. Warn the user and don't proceed any further.
	 */
	if (!origin)
		for_each_string_list_item(item, remotes)
			if (skip_prefix(item->string, "refs/heads/", &shortname)
			    && !strcmp(local, shortname)) {
				warning(_("not setting branch '%s' as its own upstream"),
					local);
				return 0;
			}

	strbuf_addf(&key, "branch.%s.remote", local);
	if (repo_config_set_gently(the_repository, key.buf, origin ? origin : ".") < 0)
		goto out_err;

	strbuf_reset(&key);
	strbuf_addf(&key, "branch.%s.merge", local);
	/*
	 * We want to overwrite any existing config with all the branches in
	 * "remotes". Override any existing config, then write our branches. If
	 * more than one is provided, use CONFIG_REGEX_NONE to preserve what
	 * we've written so far.
	 */
	if (repo_config_set_gently(the_repository, key.buf, NULL) < 0)
		goto out_err;
	for_each_string_list_item(item, remotes)
		if (repo_config_set_multivar_gently(the_repository, key.buf, item->string, CONFIG_REGEX_NONE, 0) < 0)
			goto out_err;

	if (rebasing) {
		strbuf_reset(&key);
		strbuf_addf(&key, "branch.%s.rebase", local);
		if (repo_config_set_gently(the_repository, key.buf, "true") < 0)
			goto out_err;
	}
	strbuf_release(&key);

	if (flag & BRANCH_CONFIG_VERBOSE) {
		struct strbuf tmp_ref_name = STRBUF_INIT;
		struct string_list friendly_ref_names = STRING_LIST_INIT_DUP;

		for_each_string_list_item(item, remotes) {
			shortname = item->string;
			skip_prefix(shortname, "refs/heads/", &shortname);
			if (origin) {
				strbuf_addf(&tmp_ref_name, "%s/%s",
					    origin, shortname);
				string_list_append_nodup(
					&friendly_ref_names,
					strbuf_detach(&tmp_ref_name, NULL));
			} else {
				string_list_append(
					&friendly_ref_names, shortname);
			}
		}

		if (remotes->nr == 1) {
			/*
			 * Rebasing is only allowed in the case of a single
			 * upstream branch.
			 */
			printf_ln(rebasing ?
				_("branch '%s' set up to track '%s' by rebasing.") :
				_("branch '%s' set up to track '%s'."),
				local, friendly_ref_names.items[0].string);
		} else {
			printf_ln(_("branch '%s' set up to track:"), local);
			for_each_string_list_item(item, &friendly_ref_names)
				printf_ln("  %s", item->string);
		}

		string_list_clear(&friendly_ref_names, 0);
	}

	return 0;

out_err:
	strbuf_release(&key);
	error(_("unable to write upstream branch configuration"));

	advise(_("\nAfter fixing the error cause you may try to fix up\n"
		"the remote tracking information by invoking:"));
	if (remotes->nr == 1) {
		shortname = remotes->items[0].string;
		skip_prefix(shortname, "refs/heads/", &shortname);
		advise("  git branch --set-upstream-to=%s%s%s",
			origin ? origin : "",
			origin ? "/" : "",
			shortname);
	} else {
		advise("  git config --add branch.\"%s\".remote %s",
			local, origin ? origin : ".");
		for_each_string_list_item(item, remotes)
			advise("  git config --add branch.\"%s\".merge %s",
				local, item->string);
	}

	return -1;
}

int install_branch_config(int flag, const char *local, const char *origin,
		const char *remote)
{
	int ret;
	struct string_list remotes = STRING_LIST_INIT_DUP;

	string_list_append(&remotes, remote);
	ret = install_branch_config_multiple_remotes(flag, local, origin, &remotes);
	string_list_clear(&remotes, 0);
	return ret;
}

static int inherit_tracking(struct tracking *tracking, const char *orig_ref)
{
	const char *bare_ref;
	struct branch *branch;
	int i;

	bare_ref = orig_ref;
	skip_prefix(orig_ref, "refs/heads/", &bare_ref);

	branch = branch_get(bare_ref);
	if (!branch->remote_name) {
		warning(_("asked to inherit tracking from '%s', but no remote is set"),
			bare_ref);
		return -1;
	}

	if (branch->merge_nr < 1 || !branch->merge || !branch->merge[0] || !branch->merge[0]->src) {
		warning(_("asked to inherit tracking from '%s', but no merge configuration is set"),
			bare_ref);
		return -1;
	}

	tracking->remote = branch->remote_name;
	for (i = 0; i < branch->merge_nr; i++)
		string_list_append(tracking->srcs, branch->merge[i]->src);
	return 0;
}

/*
 * Used internally to set the branch.<new_ref>.{remote,merge} config
 * settings so that branch 'new_ref' tracks 'orig_ref'. Unlike
 * dwim_and_setup_tracking(), this does not do DWIM, i.e. "origin/main"
 * will not be expanded to "refs/remotes/origin/main", so it is not safe
 * for 'orig_ref' to be raw user input.
 */
static int setup_tracking(const char *new_ref, const char *orig_ref,
			  enum branch_track track, int quiet)
{
	struct tracking tracking;
	struct string_list tracking_srcs = STRING_LIST_INIT_DUP;
	int config_flags = quiet ? 0 : BRANCH_CONFIG_VERBOSE;
	int ret = 0;
	struct find_tracked_branch_cb ftb_cb = {
		.tracking = &tracking,
		.ambiguous_remotes = STRING_LIST_INIT_DUP,
	};

	if (!track)
		BUG("asked to set up tracking, but tracking is disallowed");

	memset(&tracking, 0, sizeof(tracking));
	tracking.spec.dst = (char *)orig_ref;
	tracking.srcs = &tracking_srcs;
	if (track != BRANCH_TRACK_INHERIT)
		for_each_remote(find_tracked_branch, &ftb_cb);
	else if (inherit_tracking(&tracking, orig_ref))
		goto cleanup;

	if (!tracking.matches)
		switch (track) {
		/* If ref is not remote, still use local */
		case BRANCH_TRACK_ALWAYS:
		case BRANCH_TRACK_EXPLICIT:
		case BRANCH_TRACK_OVERRIDE:
		/* Remote matches not evaluated */
		case BRANCH_TRACK_INHERIT:
			break;
		/* Otherwise, if no remote don't track */
		default:
			goto cleanup;
		}

	/*
	 * This check does not apply to BRANCH_TRACK_INHERIT;
	 * that supports multiple entries in tracking_srcs but
	 * leaves tracking.matches at 0.
	 */
	if (tracking.matches > 1) {
		int status = die_message(_("not tracking: ambiguous information for ref '%s'"),
					    orig_ref);
		if (advice_enabled(ADVICE_AMBIGUOUS_FETCH_REFSPEC)) {
			struct strbuf remotes_advice = STRBUF_INIT;
			struct string_list_item *item;

			for_each_string_list_item(item, &ftb_cb.ambiguous_remotes)
				/*
				 * TRANSLATORS: This is a line listing a remote with duplicate
				 * refspecs in the advice message below. For RTL languages you'll
				 * probably want to swap the "%s" and leading "  " space around.
				 */
				strbuf_addf(&remotes_advice, _("  %s\n"), item->string);

			/*
			 * TRANSLATORS: The second argument is a \n-delimited list of
			 * duplicate refspecs, composed above.
			 */
			advise(_("There are multiple remotes whose fetch refspecs map to the remote\n"
				 "tracking ref '%s':\n"
				 "%s"
				 "\n"
				 "This is typically a configuration error.\n"
				 "\n"
				 "To support setting up tracking branches, ensure that\n"
				 "different remotes' fetch refspecs map into different\n"
				 "tracking namespaces."), orig_ref,
			       remotes_advice.buf);
			strbuf_release(&remotes_advice);
		}
		exit(status);
	}

	if (track == BRANCH_TRACK_SIMPLE) {
		/*
		 * Only track if remote branch name matches.
		 * Reaching into items[0].string is safe because
		 * we know there is at least one and not more than
		 * one entry (because only BRANCH_TRACK_INHERIT can
		 * produce more than one entry).
		 */
		const char *tracked_branch;
		if (!skip_prefix(tracking.srcs->items[0].string,
				 "refs/heads/", &tracked_branch) ||
		    strcmp(tracked_branch, new_ref))
			goto cleanup;
	}

	if (tracking.srcs->nr < 1)
		string_list_append(tracking.srcs, orig_ref);
	if (install_branch_config_multiple_remotes(config_flags, new_ref,
				tracking.remote, tracking.srcs) < 0)
		ret = -1;

cleanup:
	string_list_clear(&tracking_srcs, 0);
	string_list_clear(&ftb_cb.ambiguous_remotes, 0);
	return ret;
}

int read_branch_desc(struct strbuf *buf, const char *branch_name)
{
	char *v = NULL;
	struct strbuf name = STRBUF_INIT;
	strbuf_addf(&name, "branch.%s.description", branch_name);
	if (repo_config_get_string(the_repository, name.buf, &v)) {
		strbuf_release(&name);
		return -1;
	}
	strbuf_addstr(buf, v);
	free(v);
	strbuf_release(&name);
	return 0;
}

/*
 * Check if 'name' can be a valid name for a branch; die otherwise.
 * Return 1 if the named branch already exists; return 0 otherwise.
 * Fill ref with the full refname for the branch.
 */
int validate_branchname(const char *name, struct strbuf *ref)
{
	if (check_branch_ref(the_repository, ref, name)) {
		int code = die_message(_("'%s' is not a valid branch name"), name);
		advise_if_enabled(ADVICE_REF_SYNTAX,
				  _("See 'git help check-ref-format'"));
		exit(code);
	}

	return refs_ref_exists(get_main_ref_store(the_repository), ref->buf);
}

static int initialized_checked_out_branches;
static struct strmap current_checked_out_branches = STRMAP_INIT;
/* Like current_checked_out_branches, without the "update-ref" branches. */
static struct strmap checked_out_worktrees = STRMAP_INIT;

enum branch_checkout_kind {
	BRANCH_CHECKOUT_KIND_CHECKOUT,
	BRANCH_CHECKOUT_KIND_REBASE,
	BRANCH_CHECKOUT_KIND_BISECT,
	BRANCH_CHECKOUT_KIND_UPDATE_REF,
};

struct checked_out_branch {
	char *refname;
	char *path;
	enum branch_checkout_kind kind;
};

static struct checked_out_branch *checked_out_branches;
static size_t checked_out_branches_alloc, checked_out_branches_nr;

static void register_checked_out_branch(const char *prefix, const char *name,
					const char *path,
					enum branch_checkout_kind kind)
{
	char *refname = xstrfmt("%s%s", prefix, name);
	char *path_copy = xstrdup(path);

	ALLOC_GROW(checked_out_branches, checked_out_branches_nr + 1,
		   checked_out_branches_alloc);
	checked_out_branches[checked_out_branches_nr].refname = refname;
	checked_out_branches[checked_out_branches_nr].path = path_copy;
	checked_out_branches[checked_out_branches_nr].kind = kind;
	checked_out_branches_nr++;

	strmap_put(&current_checked_out_branches, refname, path_copy);
	if (kind != BRANCH_CHECKOUT_KIND_UPDATE_REF)
		strmap_put(&checked_out_worktrees, refname, path_copy);
}

static void prepare_checked_out_branches(void)
{
	int i = 0;
	struct worktree **worktrees;

	if (initialized_checked_out_branches)
		return;
	initialized_checked_out_branches = 1;

	worktrees = get_worktrees(the_repository);

	while (worktrees[i]) {
		char *wt_gitdir;
		struct wt_status_state state = { 0 };
		struct worktree *wt = worktrees[i++];
		struct string_list update_refs = STRING_LIST_INIT_DUP;

		if (wt->is_bare)
			continue;

		if (wt->head_ref) {
			register_checked_out_branch("", wt->head_ref, wt->path,
						    BRANCH_CHECKOUT_KIND_CHECKOUT);
		}

		if (wt_status_check_rebase(wt, &state) &&
		    (state.rebase_in_progress || state.rebase_interactive_in_progress) &&
		    state.branch) {
			register_checked_out_branch("refs/heads/", state.branch,
						    wt->path,
						    BRANCH_CHECKOUT_KIND_REBASE);
		}
		wt_status_state_free_buffers(&state);

		if (wt_status_check_bisect(wt, &state) &&
		    state.bisecting_from) {
			register_checked_out_branch("refs/heads/",
						    state.bisecting_from,
						    wt->path,
						    BRANCH_CHECKOUT_KIND_BISECT);
		}
		wt_status_state_free_buffers(&state);

		wt_gitdir = get_worktree_git_dir(wt);
		if (!sequencer_get_update_refs_state(wt_gitdir,
						     &update_refs)) {
			struct string_list_item *item;
			for_each_string_list_item(item, &update_refs) {
				register_checked_out_branch("", item->string,
							    wt->path,
							    BRANCH_CHECKOUT_KIND_UPDATE_REF);
			}
			string_list_clear(&update_refs, 1);
		}

		free(wt_gitdir);
	}

	free_worktrees(worktrees);
}

const char *branch_checked_out(const char *refname)
{
	prepare_checked_out_branches();
	return strmap_get(&current_checked_out_branches, refname);
}

const char *branch_checked_out_worktree(const char *refname)
{
	prepare_checked_out_branches();
	return strmap_get(&checked_out_worktrees, refname);
}

const char *branch_bisecting(const char *refname)
{
	prepare_checked_out_branches();
	for (size_t i = 0; i < checked_out_branches_nr; i++) {
		if (!strcmp(refname, checked_out_branches[i].refname) &&
		    checked_out_branches[i].kind == BRANCH_CHECKOUT_KIND_BISECT)
			return checked_out_branches[i].path;
	}
	return NULL;
}

/*
 * Check if a branch 'name' can be created as a new branch; die otherwise.
 * 'force' can be used when it is OK for the named branch already exists.
 * Return 1 if the named branch already exists; return 0 otherwise.
 * Fill ref with the full refname for the branch.
 */
int validate_new_branchname(const char *name, struct strbuf *ref, int force)
{
	const char *path;
	if (!validate_branchname(name, ref))
		return 0;

	if (!force)
		die(_("a branch named '%s' already exists"),
		    ref->buf + strlen("refs/heads/"));

	if ((path = branch_checked_out(ref->buf)))
		die(_("cannot force update the branch '%s' "
		      "used by worktree at '%s'"),
		    ref->buf + strlen("refs/heads/"), path);

	return 1;
}

static int check_tracking_branch(struct remote *remote, void *cb_data)
{
	char *tracking_branch = cb_data;
	struct refspec_item query;
	int res;
	memset(&query, 0, sizeof(struct refspec_item));
	query.dst = tracking_branch;
	res = !remote_find_tracking(remote, &query);
	free(query.src);
	return res;
}

static int validate_remote_tracking_branch(char *ref)
{
	return !for_each_remote(check_tracking_branch, ref);
}

static const char upstream_not_branch[] =
N_("cannot set up tracking information; starting point '%s' is not a branch");
static const char upstream_missing[] =
N_("the requested upstream branch '%s' does not exist");
static const char upstream_advice[] =
N_("\n"
"If you are planning on basing your work on an upstream\n"
"branch that already exists at the remote, you may need to\n"
"run \"git fetch\" to retrieve it.\n"
"\n"
"If you are planning to push out a new local branch that\n"
"will track its remote counterpart, you may want to use\n"
"\"git push -u\" to set the upstream config as you push.");

/**
 * DWIMs a user-provided ref to determine the starting point for a
 * branch and validates it, where:
 *
 *   - r is the repository to validate the branch for
 *
 *   - start_name is the ref that we would like to test. This is
 *     expanded with DWIM and assigned to out_real_ref.
 *
 *   - track is the tracking mode of the new branch. If tracking is
 *     explicitly requested, start_name must be a branch (because
 *     otherwise start_name cannot be tracked)
 *
 *   - out_oid is an out parameter containing the object_id of start_name
 *
 *   - out_real_ref is an out parameter containing the full, 'real' form
 *     of start_name e.g. refs/heads/main instead of main
 *
 */
static void dwim_branch_start(struct repository *r, const char *start_name,
			   enum branch_track track, char **out_real_ref,
			   struct object_id *out_oid)
{
	struct commit *commit;
	struct object_id oid;
	char *real_ref;
	int explicit_tracking = 0;

	if (track == BRANCH_TRACK_EXPLICIT || track == BRANCH_TRACK_OVERRIDE)
		explicit_tracking = 1;

	real_ref = NULL;
	if (repo_get_oid_mb(r, start_name, &oid)) {
		if (explicit_tracking) {
			int code = die_message(_(upstream_missing), start_name);
			advise_if_enabled(ADVICE_SET_UPSTREAM_FAILURE,
					  _(upstream_advice));
			exit(code);
		}
		die(_("not a valid object name: '%s'"), start_name);
	}

	switch (repo_dwim_ref(r, start_name, strlen(start_name), &oid,
			      &real_ref, 0)) {
	case 0:
		/* Not branching from any existing branch */
		if (explicit_tracking)
			die(_(upstream_not_branch), start_name);
		break;
	case 1:
		/* Unique completion -- good, only if it is a real branch */
		if (!starts_with(real_ref, "refs/heads/") &&
		    validate_remote_tracking_branch(real_ref)) {
			if (explicit_tracking)
				die(_(upstream_not_branch), start_name);
			else
				FREE_AND_NULL(real_ref);
		}
		break;
	default:
		die(_("ambiguous object name: '%s'"), start_name);
		break;
	}

	if (!(commit = lookup_commit_reference(r, &oid)))
		die(_("not a valid branch point: '%s'"), start_name);
	if (out_real_ref) {
		*out_real_ref = real_ref;
		real_ref = NULL;
	}
	if (out_oid)
		oidcpy(out_oid, &commit->object.oid);

	FREE_AND_NULL(real_ref);
}

int create_branch(struct repository *r,
		  const char *name, const char *start_name,
		  int force, int clobber_head_ok, int reflog,
		  int quiet, enum branch_track track, int dry_run)
{
	struct object_id oid;
	char *real_ref;
	struct strbuf ref = STRBUF_INIT;
	int forcing = 0;
	struct ref_transaction *transaction;
	struct strbuf err = STRBUF_INIT;
	int flags = 0;
	int ret = 0;
	char *msg;

	if (track == BRANCH_TRACK_OVERRIDE)
		BUG("'track' cannot be BRANCH_TRACK_OVERRIDE. Did you mean to call dwim_and_setup_tracking()?");
	if (clobber_head_ok && !force)
		BUG("'clobber_head_ok' can only be used with 'force'");

	if (clobber_head_ok ?
			  validate_branchname(name, &ref) :
			  validate_new_branchname(name, &ref, force)) {
		forcing = 1;
	}

	dwim_branch_start(r, start_name, track, &real_ref, &oid);
	if (dry_run)
		goto cleanup;

	if (reflog)
		flags |= REF_FORCE_CREATE_REFLOG;

	if (forcing)
		msg = xstrfmt("branch: Reset to %s", start_name);
	else
		msg = xstrfmt("branch: Created from %s", start_name);
	transaction = ref_store_transaction_begin(get_main_ref_store(the_repository),
						  0, &err);
	if (!transaction ||
		ref_transaction_update(transaction, ref.buf,
					&oid, forcing ? NULL : null_oid(the_hash_algo),
					NULL, NULL, flags, msg, &err) ||
		ref_transaction_commit(transaction, &err))
		die("%s", err.buf);
	ref_transaction_free(transaction);
	strbuf_release(&err);
	free(msg);

	if (real_ref && track)
		ret = setup_tracking(ref.buf + 11, real_ref, track, quiet);

cleanup:
	strbuf_release(&ref);
	free(real_ref);
	return ret;
}

int dwim_and_setup_tracking(struct repository *r, const char *new_ref,
			    const char *orig_ref, enum branch_track track,
			    int quiet)
{
	char *real_orig_ref = NULL;
	int ret;

	dwim_branch_start(r, orig_ref, track, &real_orig_ref, NULL);
	ret = setup_tracking(new_ref, real_orig_ref, track, quiet);
	free(real_orig_ref);
	return ret;
}

/**
 * Creates a branch in a submodule by calling
 * create_branches_recursively() in a child process. The child process
 * is necessary because install_branch_config_multiple_remotes() (which
 * is called by setup_tracking()) does not support writing configs to
 * submodules.
 */
static int submodule_create_branch(struct repository *r,
				   const struct submodule *submodule,
				   const char *name, const char *start_oid,
				   const char *tracking_name, int force,
				   int reflog, int quiet,
				   enum branch_track track, int dry_run)
{
	int ret = 0;
	struct child_process child = CHILD_PROCESS_INIT;
	struct strbuf child_err = STRBUF_INIT;
	struct strbuf out_buf = STRBUF_INIT;
	char *out_prefix = xstrfmt("submodule '%s': ", submodule->name);
	child.git_cmd = 1;
	child.err = -1;
	child.stdout_to_stderr = 1;

	prepare_other_repo_env(&child.env, r->gitdir);
	/*
	 * submodule_create_branch() is indirectly invoked by "git
	 * branch", but we cannot invoke "git branch" in the child
	 * process. "git branch" accepts a branch name and start point,
	 * where the start point is assumed to provide both the OID
	 * (start_oid) and the branch to use for tracking
	 * (tracking_name). But when recursing through submodules,
	 * start_oid and tracking name need to be specified separately
	 * (see create_branches_recursively()).
	 */
	strvec_pushl(&child.args, "submodule--helper", "create-branch", NULL);
	if (dry_run)
		strvec_push(&child.args, "--dry-run");
	if (force)
		strvec_push(&child.args, "--force");
	if (quiet)
		strvec_push(&child.args, "--quiet");
	if (reflog)
		strvec_push(&child.args, "--create-reflog");

	switch (track) {
	case BRANCH_TRACK_NEVER:
		strvec_push(&child.args, "--no-track");
		break;
	case BRANCH_TRACK_ALWAYS:
	case BRANCH_TRACK_EXPLICIT:
		strvec_push(&child.args, "--track=direct");
		break;
	case BRANCH_TRACK_OVERRIDE:
		BUG("BRANCH_TRACK_OVERRIDE cannot be used when creating a branch.");
		break;
	case BRANCH_TRACK_INHERIT:
		strvec_push(&child.args, "--track=inherit");
		break;
	case BRANCH_TRACK_UNSPECIFIED:
		/* Default for "git checkout". Do not pass --track. */
	case BRANCH_TRACK_REMOTE:
		/* Default for "git branch". Do not pass --track. */
	case BRANCH_TRACK_SIMPLE:
		/* Config-driven only. Do not pass --track. */
		break;
	}

	strvec_pushl(&child.args, name, start_oid, tracking_name, NULL);

	if ((ret = start_command(&child)))
		return ret;
	ret = finish_command(&child);
	strbuf_read(&child_err, child.err, 0);
	strbuf_add_lines(&out_buf, out_prefix, child_err.buf, child_err.len);

	if (ret)
		fprintf(stderr, "%s", out_buf.buf);
	else
		printf("%s", out_buf.buf);

	strbuf_release(&child_err);
	strbuf_release(&out_buf);
	free(out_prefix);
	return ret;
}

void create_branches_recursively(struct repository *r, const char *name,
				 const char *start_committish,
				 const char *tracking_name, int force,
				 int reflog, int quiet, enum branch_track track,
				 int dry_run)
{
	int i = 0;
	char *branch_point = NULL;
	struct object_id super_oid;
	struct submodule_entry_list submodule_entry_list;

	/* Perform dwim on start_committish to get super_oid and branch_point. */
	dwim_branch_start(r, start_committish, BRANCH_TRACK_NEVER,
			  &branch_point, &super_oid);

	/*
	 * If we were not given an explicit name to track, then assume we are at
	 * the top level and, just like the non-recursive case, the tracking
	 * name is the branch point.
	 */
	if (!tracking_name)
		tracking_name = branch_point;

	submodules_of_tree(r, &super_oid, &submodule_entry_list);
	/*
	 * Before creating any branches, first check that the branch can
	 * be created in every submodule.
	 */
	for (i = 0; i < submodule_entry_list.entry_nr; i++) {
		if (!submodule_entry_list.entries[i].repo) {
			int code = die_message(
				_("submodule '%s': unable to find submodule"),
				submodule_entry_list.entries[i].submodule->name);
			if (advice_enabled(ADVICE_SUBMODULES_NOT_UPDATED))
				advise(_("You may try updating the submodules using 'git checkout --no-recurse-submodules %s && git submodule update --init'"),
				       start_committish);
			exit(code);
		}

		if (submodule_create_branch(
			    submodule_entry_list.entries[i].repo,
			    submodule_entry_list.entries[i].submodule, name,
			    oid_to_hex(&submodule_entry_list.entries[i]
						.name_entry->oid),
			    tracking_name, force, reflog, quiet, track, 1))
			die(_("submodule '%s': cannot create branch '%s'"),
			    submodule_entry_list.entries[i].submodule->name,
			    name);
	}

	create_branch(r, name, start_committish, force, 0, reflog, quiet,
		      BRANCH_TRACK_NEVER, dry_run);
	if (dry_run)
		goto out;
	/*
	 * NEEDSWORK If tracking was set up in the superproject but not the
	 * submodule, users might expect "git branch --recurse-submodules" to
	 * fail or give a warning, but this is not yet implemented because it is
	 * tedious to determine whether or not tracking was set up in the
	 * superproject.
	 */
	if (track && setup_tracking(name, tracking_name, track, quiet))
		exit(1);

	for (i = 0; i < submodule_entry_list.entry_nr; i++) {
		if (submodule_create_branch(
			    submodule_entry_list.entries[i].repo,
			    submodule_entry_list.entries[i].submodule, name,
			    oid_to_hex(&submodule_entry_list.entries[i]
						.name_entry->oid),
			    tracking_name, force, reflog, quiet, track, 0))
			die(_("submodule '%s': cannot create branch '%s'"),
			    submodule_entry_list.entries[i].submodule->name,
			    name);
	}

out:
	submodule_entry_list_release(&submodule_entry_list);
	free(branch_point);
}

static void do_remove_merge_branch_state(struct repository *r, unsigned flags)
{
	unlink(git_path_merge_head(r));
	if (!(flags & REMOVE_BRANCH_STATE_PRESERVE_CONFLICT_LABELS))
		unlink(git_path_merge_labels(r));
	unlink(git_path_merge_rr(r));
	unlink(git_path_merge_msg(r));
	unlink(git_path_merge_mode(r));
	refs_delete_ref(get_main_ref_store(r), "", "AUTO_MERGE",
			NULL, REF_NO_DEREF);
	save_autostash_ref(r, "MERGE_AUTOSTASH");
}

void remove_merge_branch_state(struct repository *r)
{
	do_remove_merge_branch_state(r, 0);
}

void remove_branch_state(struct repository *r, unsigned flags)
{
	sequencer_post_commit_cleanup(r, flags & REMOVE_BRANCH_STATE_VERBOSE);
	unlink(git_path_squash_msg(r));
	do_remove_merge_branch_state(r, flags);
}

void die_if_checked_out(const char *branch, int ignore_current_worktree)
{
	struct worktree **worktrees = get_worktrees(the_repository);

	for (int i = 0; worktrees[i]; i++) {
		if (worktrees[i]->is_current && ignore_current_worktree)
			continue;

		if (is_shared_symref(worktrees[i], "HEAD", branch)) {
			skip_prefix(branch, "refs/heads/", &branch);
			die(_("'%s' is already used by worktree at '%s'"),
				branch, worktrees[i]->path);
		}
	}

	free_worktrees(worktrees);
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
			if (!(flags & DELETE_BRANCH_REMOVE_WORKTREES))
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
	struct worktree *found = NULL;

	for (; *worktrees; worktrees++) {
		struct worktree *wt = *worktrees;

		if (!is_shared_symref(wt, "HEAD", refname))
			continue;
		if (found || is_main_worktree(wt) || wt->is_current ||
		    is_worktree_being_rebased(wt, refname) ||
		    is_worktree_being_bisected(wt, refname))
			return NULL;
		found = wt;
	}
	return found;
}

static int remove_worktree(const struct worktree *wt, unsigned int flags)
{
	struct child_process cp = CHILD_PROCESS_INIT;
	bool dry_run = flags & DELETE_BRANCH_DRY_RUN;

	if (!dry_run) {
		cp.git_cmd = 1;
		strvec_pushl(&cp.args, "worktree", "remove", NULL);
		if (flags & DELETE_BRANCH_FORCE_WORKTREES)
			strvec_pushl(&cp.args, "--force", "--force", NULL);
		strvec_pushl(&cp.args, "--", wt->path, NULL);
		if (run_command(&cp))
			return -1;
	}
	if (!(flags & DELETE_BRANCH_QUIET))
		printf(dry_run ? _("Would remove worktree '%s'.\n") :
				 _("Removed worktree '%s'.\n"),
		       wt->path);
	return 0;
}

int delete_branches(int argc, const char **argv, int kinds,
		    unsigned int flags, struct strmap *landed_commits)
{
	struct commit *head_rev = NULL;
	struct object_id head_oid, oid;
	char *name = NULL;
	const char *fmt;
	int i;
	int ret = 0;
	int remote_branch = 0;
	struct strbuf bname = STRBUF_INIT;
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
	    !(flags & DELETE_BRANCH_NO_HEAD_FALLBACK) &&
	    !refs_read_ref(get_main_ref_store(the_repository), "HEAD", &head_oid))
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

	return ret;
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

static bool worktree_blocks_removal(struct worktree *wt, unsigned int flags,
				    struct strbuf *reason)
{
	static const char *const operation_reasons[] = {
		[WORKTREE_OPERATION_REBASE] =
			N_("worktree '%s' is in the middle of a rebase"),
		[WORKTREE_OPERATION_AM] =
			N_("worktree '%s' is in the middle of an am session"),
		[WORKTREE_OPERATION_BISECT] =
			N_("worktree '%s' is in the middle of a bisect"),
		[WORKTREE_OPERATION_CHERRY_PICK] =
			N_("worktree '%s' is in the middle of a cherry-pick"),
		[WORKTREE_OPERATION_REVERT] =
			N_("worktree '%s' is in the middle of a revert"),
		[WORKTREE_OPERATION_CHERRY_PICK_OR_REVERT] =
			N_("worktree '%s' is in the middle of a cherry-pick or revert"),
	};
	enum worktree_operation operation;

	if (!(flags & DELETE_BRANCH_FORCE_LOCKED_WORKTREES) &&
	    worktree_lock_reason(wt)) {
		strbuf_addf(reason, _("worktree '%s' is locked"), wt->path);
		return true;
	}
	if (validate_worktree(wt, reason, WT_VALIDATE_WORKTREE_MISSING_OK))
		return true;
	if ((flags & DELETE_BRANCH_FORCE_WORKTREES) || !file_exists(wt->path))
		return false;
	operation = worktree_operation_in_progress(wt);
	if (operation) {
		strbuf_addf(reason, _(operation_reasons[operation]), wt->path);
		return true;
	}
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
		kept = worktree_blocks_removal(wt, flags, &reason);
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

int delete_merged_branches(const struct strvec *upstreams,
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
		if (worktrees && !branch_checked_out(branch_refname))
			continue;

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
