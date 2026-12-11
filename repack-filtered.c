#include "git-compat-util.h"
#include "commit.h"
#include "dir.h"
#include "gettext.h"
#include "hash.h"
#include "repack.h"
#include "repo-settings.h"
#include "repository.h"
#include "run-command.h"
#include "strbuf.h"
#include "string-list.h"
#include "hex.h"
#include "packfile.h"
#include "path.h"
#include "list-objects-filter-options.h"
#include "list-objects-filter.h"
#include "object.h"
#include "odb.h"
#include "promisor-remote.h"
#include "read-cache-ll.h"
#include "refs.h"
#include "tree.h"
#include "tree-walk.h"
#include "worktree.h"
#include "wt-status.h"

int write_filtered_pack(const struct write_pack_opts *opts,
			struct existing_packs *existing,
			struct string_list *names)
{
	struct child_process cmd = CHILD_PROCESS_INIT;
	struct string_list_item *item;
	FILE *in;
	int ret;
	const char *caret;
	const char *pack_prefix = write_pack_opts_pack_prefix(opts);

	prepare_pack_objects(&cmd, opts->po_args, opts->destination);

	strvec_push(&cmd.args, "--stdin-packs");

	for_each_string_list_item(item, &existing->kept_packs)
		strvec_pushf(&cmd.args, "--keep-pack=%s", item->string);

	cmd.in = -1;

	ret = start_command(&cmd);
	if (ret)
		return ret;

	/*
	 * Here 'names' contains only the pack(s) that were just
	 * written, which is exactly the packs we want to keep. Also
	 * 'existing_kept_packs' already contains the packs in
	 * 'keep_pack_list'.
	 */
	in = xfdopen(cmd.in, "w");
	for_each_string_list_item(item, names)
		fprintf(in, "^%s-%s.pack\n", pack_prefix, item->string);
	for_each_string_list_item(item, &existing->non_kept_packs)
		fprintf(in, "%s.pack\n", item->string);
	for_each_string_list_item(item, &existing->cruft_packs)
		fprintf(in, "%s.pack\n", item->string);
	caret = opts->po_args->pack_kept_objects ? "" : "^";
	for_each_string_list_item(item, &existing->kept_packs)
		fprintf(in, "%s%s.pack\n", caret, item->string);
	fclose(in);

	return finish_pack_objects_cmd(existing->repo->hash_algo, opts, &cmd,
				       names);
}

static int collect_promisor_blob(const struct object_id *oid,
				 struct object_info *oi,
				 void *cb_data)
{
	struct oidset *set = cb_data;

	if (*oi->typep == OBJ_BLOB)
		oidset_insert(set, oid);

	return 0;
}

int enumerate_promisor_blobs(struct repository *repo,
			     const struct list_objects_filter_options *filter,
			     bool local_only,
			     struct oidset *to_drop)
{
	enum object_type type;
	struct object_info req = {
		.typep = &type,
	};
	struct oidset all_promisor_blobs = OIDSET_INIT;
	struct oidset *target;
	enum odb_for_each_object_flags flags =
		ODB_FOR_EACH_OBJECT_PROMISOR_ONLY |
		ODB_FOR_EACH_OBJECT_PACK_ORDER |
		ODB_FOR_EACH_OBJECT_SKIP_IN_CORE_KEPT_PACKS;
	int ret = 0;

	if (local_only)
		flags |= ODB_FOR_EACH_OBJECT_LOCAL_ONLY;
	if (repack_has_local_kept_pack(repo))
		flags |= ODB_FOR_EACH_OBJECT_SKIP_ON_DISK_KEPT_PACKS;

	/*
	 * The caller (cmd_repack) is responsible for validating that a
	 * supported filter (blob:none or blob:limit=<n>) and a promisor
	 * remote are present before calling this function.
	 *
	 * Walk only promisor objects in pack order, requesting object type
	 * directly from each pack entry to avoid per-object type lookups
	 * across all packs. Every object visited here is a promisor object,
	 * so it is recoverable from the promisor remote as long as the remote
	 * still has it, the same assumption the rest of partial clone relies
	 * on.
	 *
	 * We do not use write_filtered_pack() here because git repack
	 * routes promisor objects through repack_promisor_objects()
	 * before the filter machinery runs, so the filtered pack never
	 * contains promisor blobs. Direct enumeration via
	 * ODB_FOR_EACH_OBJECT_PROMISOR_ONLY is the correct approach.
	 */
	target = (filter->choice == LOFC_BLOB_NONE)
		? to_drop : &all_promisor_blobs;

	ret = odb_for_each_object(repo->objects, &req,
				  collect_promisor_blob, target, flags);
	if (ret) {
		if (ret < 0)
			ret = error(_("failed to enumerate promisor objects"));
		goto cleanup;
	}

	/*
	 * For blob:none, every promisor blob is a drop candidate and was
	 * inserted directly into to_drop above. For blob:limit=<n>, apply the
	 * size filter to find which blobs exceed the threshold. The caller
	 * owns to_drop and is responsible for clearing it.
	 */
	if (filter->choice != LOFC_BLOB_NONE)
		ret = list_objects_filter__filter_oidset(repo, filter,
							 &all_promisor_blobs,
							 to_drop);

cleanup:
	oidset_clear(&all_promisor_blobs);
	return ret;
}

static bool worktree_operation_in_progress(const struct worktree *wt)
{
	struct wt_status_state state = { 0 };
	struct ref_store *wt_refs;
	bool in_progress = false;

	if (file_exists(worktree_git_path(wt, "MERGE_HEAD")) ||
	    file_exists(worktree_git_path(wt, "sequencer/todo")) ||
	    wt_status_check_rebase(wt, &state) ||
	    wt_status_check_bisect(wt, &state))
		in_progress = true;

	wt_status_state_free_buffers(&state);
	if (in_progress)
		return true;

	wt_refs = get_worktree_ref_store(wt);
	if (wt_refs &&
	    (refs_ref_exists(wt_refs, "CHERRY_PICK_HEAD") ||
	     refs_ref_exists(wt_refs, "REVERT_HEAD")))
		return true;

	return false;
}

bool repack_worktree_operation_in_progress(struct repository *repo)
{
	struct worktree **worktrees = get_worktrees(repo);
	struct worktree **p;
	bool in_progress = false;

	for (p = worktrees; *p; p++) {
		if ((*p)->is_bare)
			continue;
		if (worktree_operation_in_progress(*p)) {
			in_progress = true;
			break;
		}
	}

	free_worktrees(worktrees);
	return in_progress;
}

static int exclude_tree_blobs(struct repository *repo,
			      struct tree *tree,
			      struct index_state *istate,
			      struct strbuf *path,
			      int depth,
			      struct oidset *to_drop)
{
	struct tree_desc desc;
	struct name_entry entry;
	size_t base_len = path->len;
	int was_parsed;
	int ret = 0;

	if (!tree || !oidset_size(to_drop))
		return 0;

	if (depth > repo->settings.max_allowed_tree_depth)
		return error(_("exceeded maximum allowed tree depth"));

	was_parsed = tree->object.parsed;
	if (repo_parse_tree_gently(repo, tree, 1))
		return 0;

	if (init_tree_desc_gently(&desc, &tree->object.oid,
				  tree->buffer, tree->size, 0)) {
		ret = -1;
		goto out;
	}

	while (desc.size && oidset_size(to_drop)) {
		entry = desc.entry;
		if (update_tree_entry_gently(&desc)) {
			ret = -1;
			goto out;
		}

		if (S_ISGITLINK(entry.mode))
			continue;

		strbuf_setlen(path, base_len);
		strbuf_add(path, entry.path, tree_entry_len(&entry));

		if (S_ISDIR(entry.mode)) {
			struct tree *subtree;

			strbuf_addch(path, '/');
			if (istate && istate->sparse_index) {
				int pos = index_name_pos_sparse(istate,
								path->buf,
								path->len);
				if (pos >= 0 &&
				    S_ISSPARSEDIR(istate->cache[pos]->ce_mode))
					continue;
			}

			subtree = lookup_tree(repo, &entry.oid);
			ret = exclude_tree_blobs(repo, subtree, istate,
						 path, depth + 1, to_drop);
			if (ret)
				goto out;
		} else {
			if (!oidset_contains(to_drop, &entry.oid))
				continue;
			if (istate && istate->cache_nr) {
				int pos = index_name_pos_sparse(istate,
								path->buf,
								path->len);
				if (pos >= 0 &&
				    ce_skip_worktree(istate->cache[pos]))
					continue;
			}
			oidset_remove(to_drop, &entry.oid);
		}
	}

out:
	strbuf_setlen(path, base_len);
	if (!was_parsed)
		free_tree_buffer(tree);
	return ret;
}

static int exclude_worktree_blobs_1(struct repository *repo,
				    const struct worktree *wt,
				    struct strbuf *path,
				    struct oidset *to_drop)
{
	struct index_state wt_istate = INDEX_STATE_INIT(repo);
	struct index_state *istate = NULL;
	const char *index_path;
	const char *wt_gitdir;
	char *allocated_index_path = NULL;
	char *allocated_wt_gitdir = NULL;
	int ret = 0;

	if (wt->is_current) {
		index_path = repo_get_index_file(repo);
		wt_gitdir = repo_get_git_dir(repo);
	} else {
		allocated_index_path = xstrdup(worktree_git_path(wt, "index"));
		allocated_wt_gitdir = get_worktree_git_dir(wt);
		index_path = allocated_index_path;
		wt_gitdir = allocated_wt_gitdir;
	}

	if (file_exists(index_path) &&
	    read_index_from_ext(&wt_istate, index_path, wt_gitdir,
				READ_INDEX_READ_ONLY) >= 0)
		istate = &wt_istate;

	free(allocated_index_path);
	free(allocated_wt_gitdir);

	if (istate) {
		unsigned int i;

		for (i = 0; i < istate->cache_nr && oidset_size(to_drop); i++) {
			const struct cache_entry *ce = istate->cache[i];

			if (S_ISSPARSEDIR(ce->ce_mode) ||
			    S_ISGITLINK(ce->ce_mode) ||
			    ce_skip_worktree(ce))
				continue;

			oidset_remove(to_drop, &ce->oid);
		}
	}

	if (oidset_size(to_drop) && !is_null_oid(&wt->head_oid)) {
		struct commit *commit =
			lookup_commit_reference_gently(repo, &wt->head_oid, 1);
		if (commit) {
			struct tree *tree = repo_get_commit_tree(repo, commit);

			strbuf_reset(path);
			ret = exclude_tree_blobs(repo, tree, istate,
						 path, 0, to_drop);
		}
	}

	release_index(&wt_istate);
	return ret;
}

int repack_exclude_worktree_blobs(struct repository *repo,
				  struct oidset *to_drop)
{
	struct worktree **worktrees, **p;
	struct strbuf path = STRBUF_INIT;
	int ret = 0;

	if (!oidset_size(to_drop))
		return 0;

	prepare_repo_settings(repo);

	worktrees = get_worktrees(repo);
	for (p = worktrees; *p && oidset_size(to_drop); p++) {
		if ((*p)->is_bare)
			continue;

		ret = exclude_worktree_blobs_1(repo, *p, &path, to_drop);
		if (ret)
			break;
	}

	strbuf_release(&path);
	free_worktrees(worktrees);
	return ret;
}
