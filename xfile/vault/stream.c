/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "xfile/vault/xfvault.h"
#include "xfile/vault/stream.h"
#include "xfile/vault/parts.h"

struct xv_stream *xvs_bind(const struct xv_stream *listener, const unsigned char peer[32])
{
	struct xv_stream *s;

	if (listener->mode != XV_SERVE || listener->recipient || !peer ||
	    (!!listener->scope.offers != !!listener->scope.count) ||
	    (listener->scope.peer && memcmp(listener->scope.peer, peer, 32)))
		return NULL;

	ALLOC_ARRAY(s, 1);
	*s = *listener;
	s->recipient = peer;
	if (s->scope.offers) {
		s->scope.peer = peer;
		s->view.link = &s->scope;
	}
	return s;
}

void xvs_unbind(struct xv_stream *s)
{
	free(s);
}

int xvs_scoped(const struct xv_stream *s)
{
	return !!s->view.link;
}

const struct xv_item *xvs_report_item(const struct xv_stream *s,
				      const unsigned char share[16],
				      const unsigned char version[16], uint64_t epoch)
{
	if (!xvs_scoped(s) || s->mode != XV_SERVE || !s->recipient ||
	    xvs_allowed(s, s->recipient, share, version, epoch))
		return NULL;
	for (size_t i = 0; i < s->scope.count; i++) {
		const struct xv_item *item = s->scope.offers + i;

		if (item->epoch == epoch && !memcmp(item->share, share, 16) &&
		    !memcmp(item->version, version, 16))
			return item;
	}
	return NULL;
}

int xvs_matches_root(const struct xv_stream *s, const char *root)
{
	return xv_matches_root(&s->view, root);
}

int xvs_check_publication(const struct xv_stream *s, const struct xv_item *items, size_t nr)
{
	if (s->mode != XV_SERVE || items != s->scope.offers || nr != s->scope.count)
		return 5;
	return xv_check_publication(&s->view, items, nr);
}

static int bound_to(const struct xv_stream *s, const unsigned char peer[32])
{
	return peer && s->recipient && !memcmp(peer, s->recipient, 32);
}

struct subscription {
	xv_cb fn;
	void *data;
};

static int subscription_only(const struct xv_item *item, void *data)
{
	struct subscription *sub = data;

	return item->received ? sub->fn(item, sub->data) : 0;
}

int xvs_list(const struct xv_stream *s, const unsigned char *peer, xv_cb fn, void *data)
{
	struct subscription sub = { fn, data };

	if (peer)
		return bound_to(s, peer) ? xv_list(&s->view, peer, fn, data) : 5;
	if (xvs_scoped(s) || (s->mode == XV_SERVE && !s->recipient))
		return 5;
	return xv_list(&s->view, NULL, subscription_only, &sub);
}

int xvs_permit(const struct xv_stream *s, const unsigned char delegate[32],
	       const unsigned char recipient[32], const unsigned char share[16],
	       const unsigned char version[16], uint64_t epoch, uint64_t *expires)
{
	if (xvs_scoped(s) || (!bound_to(s, delegate) && !bound_to(s, recipient)))
		return 5;
	return xv_permit(&s->view, delegate, recipient, share, version, epoch, expires);
}

int xvs_digest(const struct xv_stream *s, const unsigned char peer[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	       unsigned char digest[32])
{
	if (!bound_to(s, peer))
		return 5;
	return xv_digest(&s->view, peer, share, version, epoch, digest);
}

int xvs_allowed(const struct xv_stream *s, const unsigned char peer[32],
		const unsigned char share[16], const unsigned char version[16], uint64_t epoch)
{
	if (!bound_to(s, peer))
		return 5;
	return xv_allowed(&s->view, peer, share, version, epoch);
}

int xvs_export(const struct xv_stream *s, const unsigned char peer[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	       int *fd, unsigned char key[32])
{
	if (!bound_to(s, peer))
		return 5;
	return xv_export(&s->view, peer, share, version, epoch, fd, key);
}

int xvs_cached(const struct xv_stream *s, const unsigned char owner[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch,
	       int *fd, unsigned char key[32])
{
	if (s->mode != XV_FETCH && (!s->recipient || xvs_scoped(s) || key))
		return 5;
	return xv_cached(&s->view, owner, share, version, epoch, fd, key);
}

int xvs_forget(const struct xv_stream *s, const unsigned char owner[32],
	       const unsigned char share[16], const unsigned char version[16], uint64_t epoch)
{
	if (s->mode == XV_SERVE)
		return 5;
	return xv_forget(&s->view, owner, share, version, epoch);
}

int xvs_can_apply(const struct xv_stream *s, const char *path)
{
	if (s->mode != XV_FETCH)
		return 5;
	return xv_can_apply(&s->view, path);
}

int xvs_part_open(struct xv_partial *part, const struct xv_stream *s,
		  const unsigned char marker[XV_PART_MARKER], uint64_t expires)
{
	if (s->mode != XV_FETCH)
		return 5;
	return xv_part_open(part, &s->view, marker, expires);
}

int xvs_apply_cached(const struct xv_stream *s, const struct xv_item *item)
{
	if (s->mode != XV_FETCH || !s->view.transfer || !s->guard)
		return 5;
	return xv_apply_cached(&s->view, item, s->sealed, s->guard, s->guard_data);
}

int xvs_restore_mode(const struct xv_stream *s, const struct xv_item *item)
{
	if (s->mode != XV_FETCH || !s->view.transfer || !s->guard)
		return 5;
	return xv_restore_mode(&s->view, item, s->sealed, s->guard, s->guard_data);
}

int xvs_receive(const struct xv_stream *s, const unsigned char owner[32],
		const struct xv_item *item, const unsigned char key[32], int fd)
{
	if (s->mode != XV_FETCH || !s->view.transfer || !s->guard)
		return 5;
	return xv_receive(&s->view, owner, item, key, fd, s->sealed, s->guard, s->guard_data);
}
