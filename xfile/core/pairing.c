/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "config.h"
#include "gettext.h"
#include "repository.h"
#include "xfile/core/core-internal.h"
#include "xfile/core/pairing.h"
#include "xfile/crypto/xfcrypto.h"
#include "xfile/identity/xfpair-store.h"
#include "xfile/transport/xfhub.h"

int xfile_project_origin(struct repository *r, unsigned char digest[32])
{
	char *url = NULL;

	if (!r || repo_config_get_string(r, "remote.origin.url", &url) || !url || !*url) {
		free(url);
		return XFILE_IDENTITY;
	}
	xf_sha256(url, strlen(url), digest);
	free(url);
	return 0;
}

static int collect_offer(const struct xv_item *item, void *data)
{
	struct xfile_pairing *pair = data;

	if (item->kind != pair->kind || item->received ||
	    xfile_item_expired(item, time(NULL)) ||
	    (pair->wanted && strcmp(pair->wanted, item->path)))
		return 0;
	if (pair->count >= XV_PAIR_MAX) {
		error(_("too many entries for one invitation; use --dir"));
		return XFILE_INVALID;
	}
	ALLOC_GROW(pair->offers, pair->count + 1, pair->alloc);
	pair->offers[pair->count++] = *item;
	return 0;
}

int xfile_select_offers(struct xfile_pairing *pair)
{
	int rc;

	if (pair->offers || pair->count ||
	    (pair->kind != 'd' && (pair->kind != 'f' || !pair->wanted)))
		return XFILE_INVALID;
	rc = xfile_ctx_prepare(pair->ctx);
	if (rc)
		return rc;
	if (!pair->wanted)
		return xv_list_linkable(&pair->ctx->vault, collect_offer, pair);
	return xfile_list(pair->ctx, collect_offer, pair);
}

static int allowed_recipient(const struct xh_config *cfg, const unsigned char key[32])
{
	if (!cfg->nr_allowed)
		return 1;
	for (size_t i = 0; i < cfg->nr_allowed; i++)
		if (!memcmp(cfg->allowed[i], key, 32))
			return 1;
	error(_("recipient is excluded by xfile.allowedDevice"));
	return 0;
}

/* Check the binding before a new profile can become visible. A damaged or
 * removed profile cannot replace a workspace already bound to this checkout. */
int xfile_check_pair(const unsigned char workspace[16],
		     const struct xp_node *remote, void *opaque)
{
	struct xfile_pairing *pair = opaque;
	unsigned char origin[32];
	int rc;

	if (pair->policy && !allowed_recipient(pair->policy, remote->pub))
		return XFILE_IDENTITY;
	repo_config_clear(pair->ctx->repo);
	if (xfile_project_origin(pair->ctx->repo, origin) ||
	    memcmp(origin, pair->origin, sizeof(origin)) ||
	    (*pair->advertised && strcmp(pair->advertised, remote->alias)))
		return XFILE_IDENTITY;
	rc = xfile_link_binding(pair->ctx->repo, "xfile-binding",
				pair->base.pair_existing ? workspace : NULL, 0);
	if (rc)
		return rc;
	if ((pair->count || pair->base.pair_existing) && memcmp(workspace, pair->base.workspace, 16))
		return XFILE_IDENTITY;
	if (!pair->count)
		memcpy(pair->base.workspace, workspace, 16);
	return xp_pair_check(&pair->base, remote->alias, remote->pub, remote->endpoint);
}

int xfile_accept_pair(const unsigned char workspace[16],
		     const struct xp_node *remote, void *opaque)
{
	struct xfile_pairing *pair = opaque;
	int rc = xfile_check_pair(workspace, remote, opaque);

	if (rc)
		return rc;
	rc = xp_pair_merge(&pair->base, remote->alias, remote->pub, remote->endpoint);
	if (!rc)
		rc = xfile_check_binding(pair->ctx->repo, xfile_root(pair->ctx), 1);
	if (!rc && pair->policy)
		memcpy(pair->recipient, remote->pub, sizeof(pair->recipient));
	else if (!rc && pair->count)
		rc = xv_pair_grant(&pair->ctx->vault, pair->offers, pair->count, remote->pub);
	if (!rc)
		xsnprintf(pair->source, sizeof(pair->source), "%s", remote->alias);
	return rc;
}

/* A command-line recipient may narrow an administrator's admission policy.
 * Resolve aliases only through the profile already paired with this checkout. */
int xfile_link_recipient(struct xfile_ctx *ctx, struct xh_config *cfg, const char *to)
{
	unsigned char key[32];

	if (xp_decode_hex(to, key, sizeof(key))) {
		int rc = xfile_resolve_grants(ctx->repo, xfile_root(ctx),
					      &to, 1, &key, NULL, 0, NULL);

		if (rc) {
			error(_("cannot resolve paired recipient for this checkout"));
			return rc;
		}
	}
	if (xp_validate_recipient(key)) {
		error(_("cannot verify recipient: unlock this device and select a different device"));
		return XFILE_IDENTITY;
	}
	if (!allowed_recipient(cfg, key))
		return XFILE_IDENTITY;
	memcpy(cfg->allowed[0], key, sizeof(key));
	cfg->nr_allowed = 1;
	return 0;
}
