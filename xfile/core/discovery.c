/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "config.h"
#include "gettext.h"
#include "repository.h"
#include "xfile/core/core-internal.h"
#include "xfile/core/discovery.h"
#include "xfile/core/pairing.h"
#include "xfile/core/xflink-config.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/identity/identity.h"
#include "xfile/transport/xfrgit.h"

static int link_settings(const char *key, const char *value,
			 const struct config_context *ctx UNUSED, void *data)
{
	struct xh_config *cfg = data;
	if (!strcmp(key, "xfile.linkdirect"))
		cfg->relay_only = !git_config_bool(key, value);
	else if (cfg->git_routes && !strcmp(key, "xfile.alloweddevice")) {
		if (!value || cfg->nr_allowed >= ARRAY_SIZE(cfg->allowed) ||
		    xp_decode_hex(value, cfg->allowed[cfg->nr_allowed], 32))
			die(_("invalid protected xfile.allowedDevice public key"));
		cfg->nr_allowed++;
	}
	return 0;
}

enum link_backend { DIRECT, GIT_ORIGIN, COORDINATOR };

static int link_backend(const char *key, const char *value,
			const struct config_context *context UNUSED, void *data)
{
	enum link_backend *backend = data;

	if (strcmp(key, "xfile.linkbackend"))
		return 0;
	if (value && !strcmp(value, "direct"))
		*backend = DIRECT;
	else if (value && !strcmp(value, "git"))
		*backend = GIT_ORIGIN;
	else if (value && !strcmp(value, "coordinator"))
		*backend = COORDINATOR;
	else
		die(_("xfile.linkBackend must be direct, git or coordinator"));
	return 0;
}

void xfile_discovery_error(void)
{
	error(_("cannot read XFile publisher records from origin; check this checkout's "
		"origin configuration, network and noninteractive Git credentials"));
}

/* An existing checkout may still fetch from paired peers while offline.
 * An explicit Git binding, however, must never silently change routes. */
static int find_offers(struct repository *repo, const struct xfile_discovery_request *q,
		       struct xfile_discovery *d)
{
	struct xg_remote remote = {
		.root = d->git.git_root,
		.url = d->git.git_origin,
		.foreground_client = 1,
	};
	struct xg_ref records[XP_MAX_PEERS];
	unsigned char stored[32];
	size_t nr = 0;
	int paired = !xp_check_root(remote.root);
	int bound, required;

	if (q->file && (paired ||
			xfile_local_record(repo, "xfile-binding", 0, NULL, stored) != XFILE_UNAVAILABLE))
		return 0;
	bound = !xfile_local_record(repo, "xfile-git-binding", 0, NULL, stored);
	if (paired && !q->all && !bound && !q->prompt)
		return 0;
	required = (q->dir && !paired) || q->file || q->all || bound || !q->prompt;
	d->queried = 1;
	d->result = xg_list(&remote, "refs/xfile/v6/offers/", records, ARRAY_SIZE(records), &nr);
	if (!d->result && nr) {
		d->active = &d->git;
		return 0;
	}
	if (!required)
		return 0;
	if (d->result) {
		xfile_discovery_error();
		return d->result;
	}
	error(_("origin has no XFile publisher records; run git xfile link on the source "
		"and keep it online"));
	return XFILE_UNAVAILABLE;
}

static int probe_checkout(struct repository *repo, enum link_backend backend,
			  const struct xfile_discovery_request *q, struct xfile_discovery *d)
{
	unsigned char origin[32], previous[32];
	int rc;

	if (q->stop || !repo || !repo_get_work_tree(repo) || xfile_project_origin(repo, origin))
		return 0;

	/* Check an existing binding even when its coordinator is dormant. */
	if (backend == COORDINATOR ||
	    xfile_local_record(repo, "xfile-link-binding", 0, NULL, previous) != XFILE_UNAVAILABLE) {
		rc = xl_project(origin, repo_get_work_tree(repo), &d->hub);
		if (rc && rc != XFILE_UNAVAILABLE) {
			if (rc == XFILE_IDENTITY)
				error(_("cannot read the trusted XFile coordinator enrollment for this checkout"));
			return rc;
		}
		d->enrolled = !rc;
	}
	memcpy(d->git.workspace, origin, sizeof(d->git.workspace));
	d->git.git_root = repo_get_work_tree(repo);
	if (repo_config_get_string_tmp(repo, "remote.origin.url", &d->git.git_origin))
		return XFILE_IDENTITY;

	if (backend == COORDINATOR && d->enrolled) {
		d->active = &d->hub;
		git_protected_config(link_settings, &d->hub);
	} else if (backend == GIT_ORIGIN) {
		if (q->publish)
			d->active = &d->git;
		else if (q->fetch && !q->invitation) {
			rc = find_offers(repo, q, d);
			if (rc)
				return rc;
		}
		if (d->active) {
			xl_server("xfile.stun", d->git.stun);
			git_protected_config(link_settings, &d->git);
		}
	}
	return 0;
}

int xfile_discover(struct repository *repo, const struct xfile_discovery_request *q,
		   struct xfile_discovery *d)
{
	enum link_backend backend = DIRECT;
	int rc;

	d->git.git_routes = 1;
	if (q->publish || q->fetch)
		git_protected_config(link_backend, &backend);
	d->direct = backend == DIRECT;
	if (q->publish && !q->stop && d->direct &&
	    (q->auto_scope || q->all || (q->recipient && q->named) ||
	     (!q->recipient && !q->prompt))) {
		error(_("direct link requires an interactive terminal for pairing, "
			"or one path and --to for a paired device"));
		return XFILE_INVALID;
	}
	if (q->publish && !d->direct &&
	    ((q->dir && q->recipient) || (q->file && !q->recipient)))
		return XFILE_INVALID;

	rc = probe_checkout(repo, backend, q, d);
	if (rc)
		return rc;
	if (q->publish && d->active == &d->git && !q->file && !d->git.nr_allowed) {
		error(_("set xfile.allowedDevice in protected configuration before linking directories"));
		return XFILE_IDENTITY;
	}
	if (q->publish && q->file && !d->direct && d->active != &d->git) {
		error(_("directed file links require Git-origin discovery"));
		return XFILE_IDENTITY;
	}
	if (q->fetch && q->all && d->direct) {
		error(_("select a paired file or directory explicitly"));
		return XFILE_INVALID;
	}
	if (!d->active && ((q->publish && !d->direct && !q->stop) || (q->fetch && q->all))) {
		error("%s", backend == COORDINATOR ?
		      _("no trusted XFile coordinator enrollment for this project") :
		      _("this checkout needs an origin for XFile rendezvous"));
		return XFILE_IDENTITY;
	}
	d->use_backend = d->active && (q->publish ||
		(q->fetch && !q->invitation && (!q->file || d->active == &d->git)));
	return 0;
}

int xfile_bind_discovery(struct xfile_ctx *ctx, const struct xfile_discovery_request *q,
			struct xfile_discovery *d)
{
	struct repository *repo = ctx->repo;
	int rc;

	rc = xfile_link_binding(repo, "xfile-link-binding", d->enrolled ? d->hub.workspace : NULL, 0);
	if (rc == XFILE_IDENTITY)
		error(_("cannot verify this checkout's saved XFile coordinator binding against its enrollment and origin"));
	if (rc)
		return rc;
	rc = xfile_link_binding(repo, "xfile-git-binding", d->git.git_origin ? d->git.workspace : NULL, 0);
	if (rc == XFILE_IDENTITY)
		error(_("cannot verify this checkout's saved XFile Git binding against its current origin"));
	if (rc)
		return rc;

	if (q->publish && d->direct) {
		git_protected_config(link_settings, &d->git);
		rc = xfile_check_binding(repo, xfile_root(ctx), !!q->recipient);
		if (!rc && q->recipient)
			rc = xfile_link_recipient(ctx, &d->git, q->recipient);
		return rc;
	}
	if (!d->use_backend)
		return 0;
	if (q->publish && q->file) {
		rc = xfile_link_recipient(ctx, &d->git, q->recipient);
		if (rc)
			return rc;
	}
	rc = xfile_check_binding(repo, xfile_root(ctx), 0);
	if (rc == XFILE_IDENTITY)
		error(_("cannot verify this checkout's legacy pairing profile and origin against its saved binding"));
	if (rc)
		return rc;
	return xfile_link_binding(repo, d->active == &d->git ? "xfile-git-binding" : "xfile-link-binding",
				  d->active->workspace, 1);
}

void xfile_clear_discovery(struct xfile_discovery *d)
{
	xf_wipe(d, sizeof(*d));
}
