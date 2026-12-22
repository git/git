/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "lockfile.h"
#include "read-cache-ll.h"
#include "repository.h"
#include "xfile/core/core-internal.h"
#include "xfile/protect/validate.h"
#include "xfile/protect/registry.h"
#include "xfile/core/session.h"
#include "xfile/identity/identity.h"
#include "xfile/core/xflink-config.h"
#include "xfile/transport/xfbulletin.h"
#include "xfile/core/xflink-service.h"

struct apply_index {
	struct repository *repo;
	struct lock_file lock;
};

static void release_apply_index(void *data)
{
	struct apply_index *apply = data;
	rollback_lock_file(&apply->lock);
}

static int lock_apply_index(const char *path, char kind, void *data)
{
	struct apply_index *apply = data;
	int rc;

	if (repo_hold_locked_index(apply->repo, &apply->lock, 0) < 0)
		return 3;
	if (apply->repo->index)
		discard_index(apply->repo->index);
	rc = xfile_path_ok(path) ? xfile_install_rule(apply->repo, path, kind) : 2;
	if (rc)
		release_apply_index(apply);
	return rc;
}

static int fetch_link(struct xv_stream *stream, const struct xh_config *cfg,
		      const struct xfile_fetch_options *o,
		      struct xv_transfer *transfer)
{
	struct xh_node nodes[XP_MAX_PEERS];
	struct xg_remote remote = { .root = cfg->git_root, .url = cfg->git_origin,
				    .foreground_client = 1 };
	size_t nr = 0;
	int rc;

	if (cfg->git_routes)
		rc = xb_lookup(&remote, cfg, cfg->stun[0] ? cfg->stun : NULL,
			       nodes, ARRAY_SIZE(nodes), &nr);
	else
		rc = xh_list(cfg, nodes, &nr);
	if (rc)
		goto out;
	if (!nr) {
		fputs("xfile: no enrolled publisher online for this project\n", stderr);
		rc = XFILE_UNAVAILABLE;
		goto out;
	}
	rc = xv_begin_transfer(&stream->view, transfer);
	if (!rc)
		rc = xp_link_clone(stream, cfg, nodes, nr, o->host, o->dir, o->file,
				   o->all, o->sealed);
	if (rc == 5 && cfg->git_routes)
		fputs("XFile transfer unavailable: check the selected scope and "
		      "whether either peer can receive TCP. Git origin carries "
		      "discovery records only.\n", stderr);
	if (cfg->git_routes)
		for (size_t i = 0; i < nr; i++)
			xb_clear_node(nodes + i);
out:
	xf_wipe(nodes, sizeof(nodes));
	return rc;
}

int xfile_fetch(struct xfile_ctx *ctx, const struct xh_config *cfg,
		const struct xfile_fetch_options *o)
{
	char turn[XP_ENDPOINT];
	struct xv_transfer transfer = { .release_guard = release_apply_index };
	struct apply_index apply = { .repo = ctx->repo, .lock = LOCK_INIT };
	struct xv_stream stream = {
		.mode = XV_FETCH, .sealed = o->sealed,
		.guard = lock_apply_index, .guard_data = &apply,
	};
	int rc = xfile_ctx_prepare(ctx);

	if (rc)
		return rc;
	stream.view = ctx->vault;
	if (cfg) {
		rc = fetch_link(&stream, cfg, o, &transfer);
		goto out;
	}
	rc = xfile_check_binding(ctx->repo, xfile_root(ctx), 1);
	if (rc)
		return rc;
	if (!o->sealed && (o->file || (o->dir && strchr(o->dir, '/')))) {
		const char *target = o->file ? o->file : o->dir;

		if (!xfile_path_ok(target))
			return 2;
		rc = xv_can_apply(&stream.view, target);
		if (rc)
			goto out;
	}
	rc = xv_begin_transfer(&stream.view, &transfer);
	if (rc)
		goto out;
	xl_server("xfile.turn", turn);
	if (o->interactive)
		rc = xp_pick_fetch(&stream, o->host, o->sealed, turn);
	else
		rc = xp_fetch(&stream, o->host, o->dir, o->file, 0, 0, o->sealed, turn);
out:
	release_apply_index(&apply);
	xf_wipe(&transfer, sizeof(transfer));
	return rc;
}

int xfile_available(struct xfile_ctx *ctx, int json)
{
	char turn[XP_ENDPOINT];
	struct xv_stream stream = { .mode = XV_INVENTORY };
	int rc = xfile_ctx_prepare(ctx);

	if (rc)
		return rc;
	stream.view = ctx->vault;

	rc = xfile_check_binding(ctx->repo, xfile_root(ctx), 1);
	if (rc)
		return rc;
	xl_server("xfile.turn", turn);
	return xp_fetch(&stream, NULL, NULL, NULL, 1, json, 0, turn);
}

int xfile_serve(struct xfile_ctx *ctx, int fd)
{
	struct xv_stream stream = { .mode = XV_SERVE };
	int rc = xfile_ctx_prepare(ctx);

	if (rc)
		return rc;
	rc = xfile_check_binding(ctx->repo, xfile_root(ctx), 1);
	if (rc)
		return rc;
	stream.view = ctx->vault;
	return xp_serve(&stream, fd);
}

/* The caller freezes the displayed selection before pairing. Check it
 * again after confirmation, then enforce it on every request. */
int xfile_serve_selection(struct xfile_ctx *ctx, const struct xv_item *items,
			  size_t count, const unsigned char peer[32], int fd)
{
	struct xp_profile profile;
	struct xv_stream stream = {
		.mode = XV_SERVE,
		.scope = {
			.peer = peer, .file_recipient = peer,
			.offers = items, .count = count,
		},
	};
	size_t i;
	int rc = xfile_ctx_prepare(ctx);

	if (rc)
		return rc;
	stream.view = ctx->vault;
	if (xp_load_profile(&profile) || !xv_matches_root(&ctx->vault, profile.root))
		return 4;
	for (i = 0; i < profile.count; i++)
		if (!memcmp(profile.nodes[i].pub, peer, 32))
			break;
	if (i == profile.count)
		return XFILE_IDENTITY;
	rc = xfile_link_binding(ctx->repo, "xfile-binding", profile.workspace, 1);
	if (rc)
		return rc;
	rc = xv_check_publication(&ctx->vault, items, count);
	return rc ? rc : xp_serve(&stream, fd);
}

int xfile_publish(struct xfile_ctx *ctx, const struct xh_config *cfg,
		  const char *alias, const char *path, int file, int all,
		  int auto_scope, int foreground)
{
	int rc = xfile_ctx_prepare(ctx);

	return rc ? rc : xl_publish(&ctx->vault, cfg, alias, path, file, all, auto_scope, foreground);
}

int xfile_stop(struct xfile_ctx *ctx)
{
	int rc = xfile_ctx_prepare(ctx);

	return rc ? rc : xl_stop(&ctx->vault);
}
