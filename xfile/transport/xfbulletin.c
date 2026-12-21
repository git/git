/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "xfile/core/item.h"
#include "xfile/identity/device-key.h"
#include "xfile/protect/validate.h"
#include "strbuf.h"
#include "xfile/transport/xflan.h"
#include "xfile/transport/xfbulletin.h"

#define XB_ROOT "refs/xfile/v6/"
#define XB_MAX (16 * 1024)
#define XB_TTL 180
#define XB_RENEW 60
#define XB_WAIT_MS 45000
#define XB_SKEW 30

/* Fixed arrays of unsigned bytes, including the network-order timestamp.
 * Everything before the tag is authenticated additional data. The KDF binds
 * both device IDs, project, incarnation and direction. */
struct envelope {
	unsigned char type[4], issued[8], gen[16], challenge[16], nonce[12];
	unsigned char tag[16], body[];
};
#define XB_HEAD offsetof(struct envelope, body)

struct grant_state {
	unsigned char peer[32], challenge[16];
	struct xg_ref grant;
	char request_oid[65];
	uint64_t expires;
};
struct xb_owner {
	struct xg_remote remote;
	struct xp_device_key *secret;
	unsigned char pub[32], token[32], project[16], gen[16];
	unsigned char pins[XP_MAX_PEERS][32];
	size_t npins, ngrants;
	struct grant_state grants[XP_MAX_PEERS];
	struct xg_ref offer;
	struct strbuf catalog;
	uint64_t renewed;
};
enum join_issue {
	JOIN_SELF, JOIN_READ, JOIN_EXPIRED, JOIN_FUTURE, JOIN_INVALID, JOIN_CHANGED,
	JOIN_BUSY, JOIN_WRITE, JOIN_WAIT, JOIN_POLL, JOIN_DENIED, JOIN_ISSUES
};

static const char *const issue_text[JOIN_ISSUES] = {
	[JOIN_SELF] = "publication belongs to this device",
	[JOIN_READ] = "could not read the XFile announcement or request from origin",
	[JOIN_EXPIRED] = "publisher announcement expired; keep 'git xfile link' running on the publisher and check its clock",
	[JOIN_FUTURE] = "publisher announcement is ahead of this clock; check UTC time on both devices",
	[JOIN_INVALID] = "invalid announcement or authenticated catalog; refresh the publication",
	[JOIN_CHANGED] = "publisher announcement changed or was withdrawn during discovery; retry clone",
	[JOIN_BUSY] = "another access request from this device is pending; retry after it finishes",
	[JOIN_WRITE] = "could not publish the access request to origin; check Git credentials, connectivity and refs/xfile/v6/requests write permission",
	[JOIN_WAIT] = "request was published but no authenticated grant arrived; check that the publisher is running and that both checkouts use the same origin URL",
	[JOIN_POLL] = "request was published but its grant could not be read from origin",
	[JOIN_DENIED] = "publisher explicitly denied this device's request; check the current publication scope and device admission policy"
};

struct joining {
	unsigned char pub[32], gen[16], challenge[16], shared[32];
	struct xg_ref offer, request, grant;
	unsigned char *advert;
	size_t advert_len;
	int done, listener;
	enum join_issue issue;
};

static void ref_name(char *dst, size_t cap, const char *kind,
		     const unsigned char a[32], const unsigned char *b)
{
	char owner[65], reader[65];
	xp_hex(a, 32, owner);
	if (b) {
		xp_hex(b, 32, reader);
		xsnprintf(dst, cap, XB_ROOT "%s/%s/%s", kind, owner, reader);
	} else {
		xsnprintf(dst, cap, XB_ROOT "%s/%s", kind, owner);
	}
}

static int current_ref(const struct xg_remote *r, struct xg_ref *ref)
{
	struct xg_ref entry = { { 0 }, { 0 } };
	size_t count = 0;
	int rc = xg_list(r, ref->name, &entry, 1, &count);
	if (rc)
		return rc;
	if (count && strcmp(ref->name, entry.name))
		return 6;
	xsnprintf(ref->oid, sizeof(ref->oid), "%s", count ? entry.oid : "");
	return 0;
}

static int publish(const struct xg_remote *r, struct xg_ref *ref,
		   const void *data, size_t len)
{
	char oid[65];
	int rc = xg_put(r, ref->name, data, len, ref->oid, oid);
	if (!rc)
		xsnprintf(ref->oid, sizeof(ref->oid), "%s", oid);
	return rc;
}

static int fresh(const struct envelope *e, const char *type, size_t n)
{
	uint64_t issued, now = (uint64_t)time(NULL);
	if (n < XB_HEAD || n > XB_MAX || memcmp(e->type, type, 4))
		return 0;
	issued = get_be64(e->issued);
	return issued >= (now > XB_TTL ? now - XB_TTL : 0) && issued <= now + XB_SKEW;
}

/* secret is a static-static shared secret for requests/grants and a random
 * session secret for offers. New generation and challenge prevent cross-run
 * reuse, independent random AEAD nonces protect multiple writes per session. */
static int record_crypt(int encrypt, struct envelope *e, size_t n,
			const unsigned char secret[32], const unsigned char project[16],
			const unsigned char owner[32], const unsigned char *peer,
			unsigned char *plain)
{
	unsigned char info[4+16+32+32+16+16], key[32];
	int rc;
	memcpy(info, e->type, 4);
	memcpy(info+4, project, 16);
	memcpy(info+20, owner, 32);
	if (peer)
		memcpy(info+52, peer, 32);
	else
		memset(info+52, 0, 32);
	memcpy(info+84, e->gen, 16);
	memcpy(info+100, e->challenge, 16);
	if (xf_hkdf("git-xfile-bulletin-v6", 21, secret, 32, info, sizeof(info), key, 32))
		return 7;
	if (encrypt)
		rc = xf_seal(key, e->nonce, e, offsetof(struct envelope, tag),
			     plain, n-XB_HEAD, e->body, e->tag);
	else
		rc = xf_open(key, e->nonce, e, offsetof(struct envelope, tag),
			     e->body, n-XB_HEAD, e->tag, plain);
	xf_wipe(key, sizeof(key));
	return rc ? 6 : 0;
}

static int write_record(const struct xg_remote *r, struct xg_ref *ref, const char *type,
			const unsigned char project[16], const unsigned char gen[16],
			const unsigned char *challenge, const unsigned char secret[32],
			const unsigned char owner[32], const unsigned char *peer,
			unsigned char *plain, size_t len)
{
	struct envelope *e;
	int rc = 7;
	if (len > XB_MAX-XB_HEAD)
		return 6;
	e = xcalloc(1, XB_HEAD + len);
	memcpy(e->type, type, 4);
	put_be64(e->issued, (uint64_t)time(NULL));
	memcpy(e->gen, gen, 16);
	if (challenge)
		memcpy(e->challenge, challenge, 16);
	if (!xf_random(e->nonce, sizeof(e->nonce))) {
		rc = record_crypt(1, e, XB_HEAD+len, secret, project, owner, peer, plain);
		if (!rc)
			rc = publish(r, ref, e, XB_HEAD+len);
	}
	free(e);
	return rc;
}

static void append_u16(struct strbuf *s, unsigned n)
{
	unsigned char bytes[2];
	bytes[0] = (unsigned char)(n >> 8);
	bytes[1] = (unsigned char)n;
	strbuf_add(s, bytes, 2);
}
static int read_u16(const unsigned char **p, size_t *remaining, unsigned *n)
{
	if (*remaining < 2)
		return -1;
	*n = get_be16(*p);
	*p += 2;
	*remaining -= 2;
	return 0;
}
static int append_string(struct strbuf *s, const char *v, size_t cap)
{
	size_t n = strnlen(v, cap);
	if (n >= cap || n > UINT16_MAX || s->len + 2 + n > XB_MAX-XB_HEAD)
		return -1;
	append_u16(s, n);
	strbuf_add(s, v, n);
	return 0;
}
static int read_string(const unsigned char **p, size_t *remaining, char *out, size_t cap)
{
	unsigned n;
	if (read_u16(p, remaining, &n) || n >= cap || n > *remaining || memchr(*p, 0, n))
		return -1;
	memcpy(out, *p, n);
	out[n] = 0;
	*p += n;
	*remaining -= n;
	return 0;
}

static int ip_literal(const char *s)
{
	unsigned char ip[16];
	return !*s || inet_pton(AF_INET, s, ip) == 1 || inet_pton(AF_INET6, s, ip) == 1;
}
static int append_route(struct strbuf *s, const struct xg_route *r)
{
	append_u16(s, r->port);
	return append_string(s, r->lan, sizeof(r->lan)) ||
	       append_string(s, r->wan, sizeof(r->wan));
}
static int read_route(const unsigned char **p, size_t *n, struct xg_route *r)
{
	unsigned port;
	if (read_u16(p, n, &port) || (port && port < 1024) ||
	    read_string(p, n, r->lan, sizeof(r->lan)) || read_string(p, n, r->wan, sizeof(r->wan)) ||
	    !ip_literal(r->lan) || !ip_literal(r->wan))
		return -1;
	r->port = (uint16_t)port;
	return 0;
}

static int make_catalog(struct strbuf *s, const char *name, const struct xg_route *route,
			const struct xv_item *items, size_t count, size_t pins)
{
	int single_file = count == 1 && items[0].kind == 'f';
	size_t i;
	if (!xi_alias_ok(name) || count > XV_PAIR_MAX || append_string(s, name, XP_ALIAS) ||
	    append_route(s, route))
		return 2;
	/* dev.6 readers bound the directory count before parsing. Leave their
	 * directory encoding intact; UINT16_MAX is reserved for one pinned file. */
	if (single_file && pins != 1)
		return 2;
	append_u16(s, single_file ? UINT16_MAX : count);
	for (i = 0; i < count; i++)
		if ((!single_file && items[i].kind != 'd') || !xfile_stored_path_ok(items[i].path) ||
		    append_string(s, items[i].path, XV_PATH))
			return 2;
	return 0;
}

void xb_clear_node(struct xh_node *node)
{
	for (size_t i = 0; i < node->nr_paths; i++)
		free(node->paths[i]);
	free(node->paths);
	if (node->reverse_fd >= 0)
		close(node->reverse_fd);
	xf_wipe(node, sizeof(*node));
	node->reverse_fd = -1;
}

static int parse_catalog(const unsigned char *p, size_t n, struct xh_node *out)
{
	char path[XV_PATH];
	struct xg_route route;
	struct xh_node node = { .reverse_fd = -1 };
	unsigned count, i;
	if (read_string(&p, &n, node.name, XP_ALIAS) || !xi_alias_ok(node.name) ||
	    read_route(&p, &n, &route) || read_u16(&p, &n, &count))
		return 6;
	if (count == UINT16_MAX) {
		node.single_file = 1;
		count = 1;
	}
	if (count > XV_PAIR_MAX)
		return 6;
	CALLOC_ARRAY(node.paths, count);
	for (i = 0; i < count; i++) {
		if (read_string(&p, &n, path, sizeof(path)) || !xfile_stored_path_ok(path))
			goto invalid;
		node.paths[node.nr_paths++] = xstrdup(path);
	}
	if (n)
		goto invalid;
	node.port = route.port;
	xsnprintf(node.local, sizeof(node.local), "%s", route.lan);
	xsnprintf(node.address, sizeof(node.address), "%s", route.wan);
	*out = node;
	return 0;
invalid:
	xb_clear_node(&node);
	return 6;
}

static int announce(struct xb_owner *s)
{
	uint64_t issued = (uint64_t)time(NULL);
	int rc = write_record(&s->remote, &s->offer, "X6Of", s->project,
			      s->gen, NULL, s->token, s->pub, NULL,
			      (unsigned char *)s->catalog.buf, s->catalog.len);
	if (!rc)
		s->renewed = issued;
	return rc;
}

int xb_start(struct xb_owner **out, const struct xg_remote *remote, struct xh_config *cfg,
	     const char *name, const struct xv_item *offers, size_t count,
	     const struct xg_route *route, const unsigned char (*allow)[32], size_t nallow)
{
	struct xb_owner *s;
	int rc;
	*out = NULL;
	if (nallow > XP_MAX_PEERS)
		return 2;
	CALLOC_ARRAY(s, 1);
	s->remote = *remote;
	strbuf_init(&s->catalog, 0);
	memcpy(s->project, cfg->workspace, 16);
	if (nallow)
		memcpy(s->pins, allow, nallow * 32);
	s->npins = nallow;
	rc = make_catalog(&s->catalog, name, route, offers, count, nallow);
	if (rc)
		goto fail;
	rc = 4;
	if (xp_device_open(&s->secret) || xf_random(s->gen, 16) || xf_random(s->token, 32))
		goto fail;
	xp_device_public(s->pub, s->secret);
	ref_name(s->offer.name, sizeof(s->offer.name), "offers", s->pub, NULL);
	rc = current_ref(remote, &s->offer);
	if (!rc)
		rc = announce(s);
	if (!rc) {
		memcpy(cfg->token, s->token, 32);
		*out = s;
		return 0;
	}
fail:
	xb_forget(s);
	return rc;
}

static int pinned(const struct xb_owner *s, const unsigned char peer[32])
{
	size_t i;
	for (i = 0; i < s->npins; i++)
		if (!memcmp(s->pins[i], peer, 32))
			return 1;
	return !s->npins;
}

uint64_t xb_renewed(const struct xb_owner *s)
{
	return s->renewed;
}

int xb_lease_expired(uint64_t issued)
{
	uint64_t now = (uint64_t)time(NULL);
	return now < issued || now - issued >= XB_TTL;
}

/* Only renew the offer we last published. A deleted or replaced offer is
 * an explicit loss of ownership. After expiry require a new handshake for
 * every device, including those which knew the previous catalog key. */
int xb_reconnect(struct xb_owner *s, struct xh_config *cfg, const char *name,
		 const struct xv_item *items, size_t nr, const struct xg_route *route)
{
	unsigned char token[32], gen[16];
	uint64_t issued = (uint64_t)time(NULL);
	struct strbuf catalog = STRBUF_INIT;
	int rc = make_catalog(&catalog, name, route, items, nr, s->npins);
	if (!rc && (xf_random(token, sizeof(token)) || xf_random(gen, sizeof(gen))))
		rc = 7;
	if (!rc) {
		rc = write_record(&s->remote, &s->offer, "X6Of", s->project,
				  gen, NULL, token, s->pub, NULL,
				  (unsigned char *)catalog.buf, catalog.len);
		if (!rc) {
			strbuf_swap(&s->catalog, &catalog);
			memcpy(s->token, token, sizeof(token));
			memcpy(cfg->token, token, sizeof(token));
			memcpy(s->gen, gen, sizeof(gen));
			s->renewed = issued;
		}
	}
	xf_wipe(token, sizeof(token));
	xf_wipe(catalog.buf, catalog.len);
	strbuf_release(&catalog);
	return rc;
}

static int service_request(struct xb_owner *s, const struct xg_ref *ref, size_t prefix,
			   xb_scope_fn check, xb_reverse_fn reverse, void *data)
{
	unsigned char wire[XB_HEAD+160], plain[160], shared[32], peer[32], grant[65];
	struct envelope *e = (struct envelope *)wire;
	struct grant_state *slot = NULL;
	struct xg_ref dest = { { 0 }, { 0 } };
	struct xg_route route;
	const unsigned char *p = plain;
	size_t i, n;
	int rc, approved;
	if (xp_decode_hex(ref->name + prefix, peer, sizeof(peer)) || !memcmp(peer, s->pub, 32))
		return 0;
	for (i = 0; i < s->ngrants; i++)
		if (!memcmp(s->grants[i].peer, peer, 32)) {
			slot = &s->grants[i];
			if (!strcmp(slot->request_oid, ref->oid))
				return 0;
			break;
		}
	if (!slot && s->ngrants == XP_MAX_PEERS)
		return 0;
	rc = xg_read(&s->remote, ref, wire, sizeof(wire), &n);
	if (rc)
		return rc == 3 || rc == 6 ? 0 : rc;
	/* Reclaim expired requests left by a crashed client, even when the
	 * publisher restarted with a new incarnation before it read them. */
	if (n >= XB_HEAD && !memcmp(e->type, "X6Rq", 4) &&
	    get_be64(e->issued) < (uint64_t)time(NULL) - XB_TTL) {
		rc = xg_drop(&s->remote, ref);
		return rc == 3 ? 0 : rc;
	}
	if (!fresh(e, "X6Rq", n) || memcmp(e->gen, s->gen, 16))
		return 0;
	if (xp_device_shared(shared, s->secret, peer))
		return 0;
	rc = record_crypt(0, e, n, shared, s->project, s->pub, peer, plain);
	n -= XB_HEAD;
	if (rc || read_route(&p, &n, &route) || n) {
		rc = 0;
		goto out;
	}
	ref_name(dest.name, sizeof(dest.name), "grants", s->pub, peer);
	rc = current_ref(&s->remote, &dest);
	if (rc)
		goto out;
	approved = pinned(s, peer);
	if (approved) {
		/* The key opens every name in this frozen catalog. Decide only
		 * after authenticating the request, immediately before sealing its
		 * reply. The vault is never held across remote Git operations. */
		rc = check(data);
		if (rc && rc != 3)
			goto out;
		approved = !rc;
	}
	grant[0] = (unsigned char)approved;
	if (approved) {
		memcpy(grant+1, s->token, 32);
		/* Another admitted reader also knows the catalog key. This
		 * per-device authenticated commitment pins the owner's inventory. */
		xf_sha256(s->catalog.buf, s->catalog.len, grant+33);
	}
	rc = write_record(&s->remote, &dest, "X6Gr", s->project,
			  s->gen, e->challenge, shared, s->pub, peer,
			  grant, approved ? sizeof(grant) : 1);
	if (!rc) {
		if (!slot)
			slot = &s->grants[s->ngrants++];
		memcpy(slot->peer, peer, 32);
		memcpy(slot->challenge, e->challenge, 16);
		slot->grant = dest;
		slot->expires = get_be64(e->issued) + XB_TTL;
		xsnprintf(slot->request_oid, sizeof(slot->request_oid), "%s", ref->oid);
		if (approved && reverse)
			reverse(&route, peer, e->challenge, data);
	}
out:
	xf_wipe(shared, sizeof(shared));
	xf_wipe(grant, sizeof(grant));
	/* A competing change to an individual grant does not supersede this
	 * publisher's offer. Retry this request on the next poll. */
	return rc == 3 ? 0 : rc;
}

/* A receiver removes its request after it has opened the grant. Also reap
 * abandoned authenticated requests after their lifetime. All deletes carry
 * the pinned OID, so a concurrent replacement survives collection. */
static int reap_grants(struct xb_owner *s, struct xg_ref *requests, size_t nr,
		       uint64_t now)
{
	size_t i = 0;
	while (i < s->ngrants) {
		struct grant_state *g = &s->grants[i];
		size_t j;
		int rc;
		for (j = 0; j < nr; j++)
			if (!strcmp(requests[j].oid, g->request_oid))
				break;
		if (j < nr && now <= g->expires) {
			i++;
			continue;
		}
		if (j < nr) {
			rc = xg_drop(&s->remote, requests+j);
			if (rc && rc != 3)
				return rc;
			requests[j].oid[0] = 0;
		}
		rc = xg_drop(&s->remote, &g->grant);
		if (rc && rc != 3)
			return rc;
		s->grants[i] = s->grants[--s->ngrants];
	}
	return 0;
}

int xb_tick(struct xb_owner *s, xb_scope_fn check, xb_reverse_fn reverse, void *data)
{
	struct xg_ref refs[XP_MAX_PEERS];
	char prefix[180], hex[65];
	size_t i, count;
	uint64_t now = (uint64_t)time(NULL);
	int rc;
	if (now >= s->renewed+XB_RENEW || now < s->renewed) {
		rc = check(data);
		if (rc == 3)
			error("XFile link stopped: a published snapshot changed, expired or was withdrawn; start link again with the current scope");
		if (!rc)
			rc = announce(s);
		if (rc)
			return rc;
	}
	xp_hex(s->pub, 32, hex);
	xsnprintf(prefix, sizeof(prefix), XB_ROOT "requests/%s/", hex);
	rc = xg_list(&s->remote, prefix, refs, ARRAY_SIZE(refs), &count);
	if (!rc)
		rc = reap_grants(s, refs, count, now);
	if (rc)
		return rc;
	for (i = 0; i < count; i++) {
		if (!refs[i].oid[0] || !starts_with(refs[i].name, prefix))
			continue;
		rc = service_request(s, refs+i, strlen(prefix), check, reverse, data);
		if (rc)
			return rc;
	}
	return 0;
}

void xb_forget(struct xb_owner *s)
{
	if (!s)
		return;
	xp_device_close(s->secret);
	xf_wipe(s->catalog.buf, s->catalog.len);
	strbuf_release(&s->catalog);
	xf_wipe(s, sizeof(*s));
	free(s);
}

void xb_stop(struct xb_owner *s)
{
	size_t i;
	if (!s)
		return;
	xg_drop(&s->remote, &s->offer);
	for (i = 0; i < s->ngrants; i++)
		xg_drop(&s->remote, &s->grants[i].grant);
	xb_forget(s);
}

/* The request ref is shared by checkouts using the same device identity.
 * A second live clone must not displace a request still awaiting its grant. */
static int previous_request(const struct xg_remote *r, const struct joining *j)
{
	unsigned char record[XB_HEAD + 160];
	struct envelope *old = (struct envelope *)record;
	size_t n;
	int rc;
	if (!j->request.oid[0])
		return 0;
	rc = xg_read(r, &j->request, record, sizeof(record), &n);
	if (rc)
		return rc;
	return fresh(old, "X6Rq", n) && !memcmp(old->gen, j->gen, 16) ? 3 : 0;
}

/* An ordinary renewal can move the ref between ls-remote and fetch. Keep
 * the OID check, then re-read only this ref instead of losing a live peer. */
static int read_offer(const struct xg_remote *r, struct xg_ref *ref,
		      unsigned char *buf, size_t *len)
{
	for (int attempt = 0; attempt < 3; attempt++) {
		int rc = xg_read(r, ref, buf, XB_MAX, len);
		if (rc != 3 || attempt == 2)
			return rc;
		rc = current_ref(r, ref);
		if (rc || !ref->oid[0])
			return rc ? rc : 3;
	}
	return 3;
}

static int request_offer(const struct xg_remote *r, const struct xh_config *cfg,
			 const char *stun, struct xg_route *observed, const struct xg_ref *offer,
			 const struct xp_device_key *secret, const unsigned char self[32],
			 struct joining *j)
{
	struct envelope *e;
	struct strbuf message = STRBUF_INIT;
	struct xg_route route = { { 0 }, { 0 }, 0 };
	const char *id;
	int rc;
	j->listener = -1;
	j->issue = JOIN_INVALID;
	if (!skip_prefix(offer->name, XB_ROOT "offers/", &id) ||
	    xp_decode_hex(id, j->pub, 32))
		return 5;
	if (!memcmp(j->pub, self, 32)) {
		j->issue = JOIN_SELF;
		return 5;
	}
	j->advert = xmalloc(XB_MAX);
	j->offer = *offer;
	rc = read_offer(r, &j->offer, j->advert, &j->advert_len);
	if (rc) {
		j->issue = rc == 3 ? JOIN_CHANGED : rc == 6 ? JOIN_INVALID : JOIN_READ;
		return rc;
	}
	e = (struct envelope *)j->advert;
	if (j->advert_len < XB_HEAD || memcmp(e->type, "X6Of", 4))
		return 5;
	if (!fresh(e, "X6Of", j->advert_len)) {
		j->issue = get_be64(e->issued) > (uint64_t)time(NULL) ? JOIN_FUTURE : JOIN_EXPIRED;
		return 5;
	}
	if (xp_device_shared(j->shared, secret, j->pub))
		return 5;
	memcpy(j->gen, e->gen, 16);
	if (xf_random(j->challenge, 16))
		return 7;
	if (observed->port)
		j->listener = xn_listen_like(&route, observed);
	else {
		j->listener = xn_open(&route, stun);
		if (j->listener >= 0)
			*observed = route;
	}
	if (append_route(&message, &route)) {
		rc = 6;
		goto out;
	}
	ref_name(j->request.name, sizeof(j->request.name), "requests", j->pub, self);
	ref_name(j->grant.name, sizeof(j->grant.name), "grants", j->pub, self);
	rc = current_ref(r, &j->request);
	j->issue = JOIN_READ;
	if (!rc) {
		rc = previous_request(r, j);
		if (rc == 3)
			j->issue = JOIN_BUSY;
	}
	if (!rc) {
		rc = write_record(r, &j->request, "X6Rq", cfg->workspace, j->gen,
				  j->challenge, j->shared, j->pub, self,
				  (unsigned char *)message.buf, message.len);
		j->issue = !rc ? JOIN_WAIT : rc == 3 ? JOIN_BUSY : JOIN_WRITE;
	}
	if (rc)
		j->request.oid[0] = 0; /* Never withdraw an earlier request on failure. */
out:
	strbuf_release(&message);
	return rc;
}

/* Ignore stale/replaced grants, including the previous grant to this same
 * device. A matching negative answer is final for this request. */
static int check_grant(const struct xg_remote *remote, const struct xh_config *cfg,
		       const unsigned char self[32], struct joining *j, struct xh_node *node)
{
	unsigned char record[XB_HEAD+65], payload[65], digest[32], *catalog = NULL;
	struct envelope *e = (struct envelope *)record, *advert = (struct envelope *)j->advert;
	struct xg_ref ref = j->grant, latest = j->offer;
	size_t n;
	int rc = current_ref(remote, &ref);
	j->issue = rc ? JOIN_POLL : JOIN_WAIT;
	if (rc || !*ref.oid || !strcmp(j->grant.oid, ref.oid))
		return rc;
	rc = xg_read(remote, &ref, record, sizeof(record), &n);
	if (rc) {
		if (rc != 3 && rc != 6)
			j->issue = JOIN_POLL;
		return rc == 3 || rc == 6 ? 0 : rc;
	}
	if (!fresh(e, "X6Gr", n) || memcmp(e->gen, j->gen, 16) ||
	    memcmp(e->challenge, j->challenge, 16) ||
	    record_crypt(0, e, n, j->shared, cfg->workspace, j->pub, self, payload)) {
		j->grant = ref;
		return 0;
	}
	if (n != XB_HEAD+65 || payload[0] != 1) {
		j->issue = n == XB_HEAD+1 && !payload[0] ? JOIN_DENIED : JOIN_INVALID;
		j->done = 1;
		goto out;
	}
	/* Re-read the offer when the server has renewed it, and reject removal
	 * or an incarnation change between listing and grant consumption. */
	rc = current_ref(remote, &latest);
	j->issue = rc ? JOIN_POLL : JOIN_CHANGED;
	if (rc)
		goto out;
	if (!latest.oid[0]) {
		j->done = 1;
		goto out;
	}
	if (strcmp(latest.oid, j->offer.oid)) {
		rc = read_offer(remote, &latest, j->advert, &j->advert_len);
		if (rc) {
			if (rc == 5)
				j->issue = JOIN_POLL;
			else if (rc == 6) {
				j->issue = JOIN_INVALID;
				j->done = 1;
				rc = 0;
			}
			goto out;
		}
		j->offer = latest;
	}
	j->done = 1;
	if (!fresh(advert, "X6Of", j->advert_len) || memcmp(advert->gen, j->gen, 16))
		goto out;
	catalog = xmalloc(j->advert_len);
	rc = record_crypt(0, advert, j->advert_len, payload+1,
			  cfg->workspace, j->pub, NULL, catalog);
	if (!rc)
		xf_sha256(catalog, j->advert_len-XB_HEAD, digest);
	if (rc || memcmp(digest, payload+33, 32) ||
	    parse_catalog(catalog, j->advert_len-XB_HEAD, node)) {
		j->issue = JOIN_INVALID;
		rc = 0;
		goto out;
	}
	memcpy(node->pub, j->pub, 32);
	memcpy(node->token, payload+1, 32);
	memcpy(node->challenge, j->challenge, 16);
	node->reverse_fd = j->listener;
	j->listener = -1;
	j->done = 2;
out:
	xf_wipe(payload, sizeof(payload));
	if (catalog) {
		xf_wipe(catalog, j->advert_len);
		free(catalog);
	}
	return rc;
}

static void end_request(const struct xg_remote *remote, struct joining *j)
{
	if (j->request.oid[0])
		xg_drop(remote, &j->request);
	if (j->listener >= 0)
		close(j->listener);
	free(j->advert);
	xf_wipe(j, sizeof(*j));
}

int xb_lookup(const struct xg_remote *remote, const struct xh_config *cfg,
	      const char *stun, struct xh_node *out, size_t cap, size_t *count)
{
	struct xg_ref refs[XP_MAX_PEERS];
	struct joining *joins;
	struct xg_route observed = { { 0 }, { 0 }, 0 };
	struct xp_device_key *secret;
	unsigned char self[32];
	size_t nrefs = 0, nr = 0, i, pending;
	size_t issues[JOIN_ISSUES] = { 0 };
	int64_t deadline;
	int rc;
	*count = 0;
	if (!cap || cap > XP_MAX_PEERS)
		return 2;
	rc = xg_list(remote, XB_ROOT "offers/", refs, ARRAY_SIZE(refs), &nrefs);
	if (rc || !nrefs) {
		if (!rc || rc == 5)
			error("%s", rc ? "could not list XFile announcements on origin" :
				"no publisher announcement on origin; run git xfile link on the publisher");
		return rc ? rc : 5;
	}
	if (xp_device_open(&secret))
		return 4;
	xp_device_public(self, secret);
	CALLOC_ARRAY(joins, nrefs);
	for (i = 0; i < nrefs && nr < cap; i++) {
		rc = request_offer(remote, cfg, stun, &observed, refs+i, secret, self, joins+nr);
		if (rc) {
			issues[joins[nr].issue]++;
			end_request(remote, joins+nr);
			if (rc == 3 || rc == 5 || rc == 6)
				continue;
			goto out;
		}
		nr++;
	}
	deadline = xp_monotonic_ms() + XB_WAIT_MS;
	do {
		pending = 0;
		for (i = 0; i < nr; i++) {
			if (joins[i].done)
				continue;
			rc = check_grant(remote, cfg, self, joins+i, out+*count);
			if (rc == 3 || rc == 5) {
				pending++;
				continue;
			}
			if (rc)
				goto out;
			if (joins[i].done == 2)
				(*count)++;
			else if (!joins[i].done)
				pending++;
		}
		if (pending)
			sleep_millisec(350);
	} while (pending && xp_monotonic_ms() < deadline);
	rc = *count ? 0 : 5;
	if (rc == 5) {
		for (i = 0; i < nr; i++)
			issues[joins[i].issue]++;
		for (i = 0; i < ARRAY_SIZE(issues); i++)
			if (issues[i])
				error("XFile: %s (%"PRIuMAX")", issue_text[i], (uintmax_t)issues[i]);
	}
out:
	xp_device_close(secret);
	for (i = 0; i < nr; i++)
		end_request(remote, joins+i);
	if (rc) {
		for (i = 0; i < *count; i++)
			xb_clear_node(out+i);
		*count = 0;
	}
	free(joins);
	return rc;
}
