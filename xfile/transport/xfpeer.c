#include "xfile/core/posix-dir.h"
#include "xfile/identity/device-key.h"
#include "xfile/protect/validate.h"
#include "xfile/vault/stream.h"
#include "xfile/core/item.h"
#include "xfile/transport/xfpeer_int.h"
#include "xfile/transport/xflink-transport.h"
#include "xfile/transport/xfrnet.h"
#include "xfile/protect/xfunicode.h"
#include "xfile/transport/xfrate.h"
#include "xfile/transport/xfrelay.h"
#include "xfile/transport/xfturn.h"
#include "xfile/transport/xfgrant.h"
#include "xfile/transport/xflan.h"
#include "xfile/transport/xfrange.h"
#ifndef NO_PTHREADS
#include <pthread.h>
#endif
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <sys/file.h>
#include <dirent.h>
#include <time.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "parse.h"
#ifndef O_CLOEXEC
# define O_CLOEXEC 0
#endif

enum packet { LIST = 1,
	      ITEM,
	      END,
	      GET,
	      KEY,
	      DATA,
	      DENIED,
	      COMPLETE };
#define LIST_REFUSED 9 /* live authenticated peer, never eligible for offline fallback */
#define OFFER_HEADER   90
#define MAX_LIST_BYTES (16U * 1024U * 1024U)
#define MAX_ITEM_BYTES (100ULL * 1024 * 1024 * 1024)
struct offer {
	struct xp_node *node;
	char *path;
	unsigned char share[16], version[16], owner[32];
	uint64_t epoch, expires, bytes;
	char kind;
	int ranges;
};
struct offers {
	struct offer *v;
	size_t n, cap, pathbytes;
};
static void be64(unsigned char *p, uint64_t n)
{
	for (int i = 7; i >= 0; i--) {
		p[i] = (unsigned char)n;
		n >>= 8;
	}
}
static uint64_t from_be(const unsigned char *p)
{
	uint64_t n = 0;
	for (unsigned i = 0; i < 8; i++)
		n = (n << 8) | p[i];
	return n;
}
static int equal_ip(const char *a, const char *b)
{
	unsigned char x[16], y[16];
	return !strcmp(a, b) || (inet_pton(AF_INET6, a, x) == 1 && inet_pton(AF_INET6, b, y) == 1 &&
				 !memcmp(x, y, sizeof(x)));
}
static int match_host(const struct xp_node *node, const char *wanted)
{
	char host[XP_ENDPOINT], port[6];
	unsigned char raw[16];
	struct addrinfo hints = { 0 }, *res = NULL, *ai;
	int match = 0;
	if (!strcmp(node->endpoint, "receive:only"))
		return 0;
	if (!wanted || !strcmp(wanted, node->alias))
		return 1;
	if (xp_endpoint(node->endpoint, host, sizeof(host), port) != 0)
		return 0;
	if (equal_ip(host, wanted))
		return 1;
	/* Accept an explicit numeric IP for a configured DNS endpoint. The
	 * subsequent connection still pins the full static public key. */
	if (inet_pton(AF_INET, wanted, raw) != 1 && inet_pton(AF_INET6, wanted, raw) != 1)
		return 0;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(host, port, &hints, &res))
		return 0;
	for (ai = res; ai && !match; ai = ai->ai_next) {
		char ip[128];
		if (!getnameinfo(ai->ai_addr, ai->ai_addrlen, ip, sizeof(ip), NULL, 0, NI_NUMERICHOST))
			match = equal_ip(ip, wanted);
	}
	freeaddrinfo(res);
	return match;
}
static int private_socket_parent(const char *path)
{
	char parent[XP_ENDPOINT], real[XV_PATH];
	struct stat s;
	char *end;
	if (strlen(path) >= sizeof(parent))
		return 0;
	memcpy(parent, path, strlen(path) + 1);
	end = strrchr(parent, '/');
	if (!end || end == parent)
		return 0;
	*end = 0;
	return realpath(parent, real) && !strcmp(real, parent) && !stat(parent, &s) &&
	       S_ISDIR(s.st_mode) && s.st_uid == geteuid() && !(s.st_mode & 077);
}
static int uid_ok(int fd)
{
#if defined(__linux__)
	struct ucred cred;
	socklen_t n = sizeof(cred);
	return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &n) && n == sizeof(cred) && cred.uid == geteuid();
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
	uid_t uid;
	gid_t gid;
	return !getpeereid(fd, &uid, &gid) && uid == geteuid();
#else
	(void)fd;
	return 0;
#endif
}
int xn_socket_options(int fd)
{
	struct timeval tv = { 15, 0 };
#if defined(SO_NOSIGPIPE)
	int enabled = 1;
	if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)))
		return -1;
#endif
	return fcntl(fd, F_SETFD, FD_CLOEXEC) ||
	       setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) ||
	       setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}
static int connect_deadline(int fd, struct sockaddr *sa, socklen_t len)
{
	int flags = fcntl(fd, F_GETFL), err = 0;
	socklen_t n = sizeof(err);
	struct pollfd p = { fd, POLLOUT, 0 };
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		return -1;
	if (connect(fd, sa, len) < 0) {
		int ready;
		if (errno != EINPROGRESS)
			return -1;
		ready = poll(&p, 1, 3000);
		if (!ready)
			errno = ETIMEDOUT;
		if (ready <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n))
			return -1;
		if (err) {
			errno = err;
			return -1;
		}
	}
	return fcntl(fd, F_SETFL, flags);
}
int xp_socket_open(const char *endpoint, int server)
{
	char host[XP_ENDPOINT], port[6];
	struct addrinfo hints = { 0 }, *res = NULL, *ai;
	int family = xp_endpoint(endpoint, host, sizeof(host), port), fd = -1, one = 1;
	if (family < 0 || family >= 2)
		return -1;
	if (family == 1) {
		struct sockaddr_un addr = { 0 };
		if (!private_socket_parent(endpoint + 5))
			return -1;
		addr.sun_family = AF_UNIX;
		memcpy(addr.sun_path, endpoint + 5, strlen(endpoint + 5) + 1);
		fd = socket(AF_UNIX, SOCK_STREAM, 0);
		if (fd < 0)
			return -1;
		if (!xn_socket_options(fd) && (server ? !bind(fd, (struct sockaddr *)&addr, sizeof(addr)) :
						     !connect_deadline(fd, (struct sockaddr *)&addr, sizeof(addr)) && uid_ok(fd))) {
			if (!server || (!chmod(addr.sun_path, 0600) && !listen(fd, 16)))
				return fd;
			/* The private socket directory is owned by this account. */
			unlink(addr.sun_path);
		}
		close(fd);
		return -1;
	}
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = AI_NUMERICSERV;
	if (getaddrinfo(host, port, &hints, &res))
		return -1;
	for (ai = res; ai; ai = ai->ai_next) {
		fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (fd < 0)
			continue;
		if (!xn_socket_options(fd)) {
			if (server) {
				setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
				if (!bind(fd, ai->ai_addr, ai->ai_addrlen) && !listen(fd, 16))
					break;
			} else if (!connect_deadline(fd, ai->ai_addr, ai->ai_addrlen))
				break;
		}
		close(fd);
		fd = -1;
	}
	freeaddrinfo(res);
	return fd;
}
struct listed_item {
	struct listed_item *next;
	unsigned char share[16], version[16], owner[32];
	uint64_t epoch, expires, bytes;
	char kind;
	int received;
	char path[];
};
struct listing {
	struct listed_item *first, **tail;
	size_t count, bytes;
};
static int enqueue_item(const struct xv_item *item, void *opaque)
{
	struct listing *l = opaque;
	struct listed_item *n;
	size_t len = strlen(item->path);
	if (!len || len >= XV_PATH || l->count >= 100000 || l->bytes + len >= MAX_LIST_BYTES)
		return 6;
	n = malloc(sizeof(*n) + len + 1);
	if (!n)
		return 7;
	n->next = NULL;
	memcpy(n->share, item->share, 16);
	memcpy(n->version, item->version, 16);
	memcpy(n->owner, item->owner, 32);
	n->epoch = item->epoch;
	n->expires = item->expires;
	n->bytes = item->bytes;
	n->kind = item->kind;
	n->received = item->received;
	memcpy(n->path, item->path, len + 1);
	*l->tail = n;
	l->tail = &n->next;
	l->count++;
	l->bytes += len;
	return 0;
}
static int send_listing(const struct xv_stream *ctx, struct xp_session *s, const struct xp_profile *p,
			const struct xp_device_key *sk, const unsigned char pk[32])
{
	struct listing l = { 0 };
	struct listed_item *node, *next;
	unsigned char msg[OFFER_HEADER + XV_PATH];
	int rc;
	l.tail = &l.first;
	rc = xvs_list(ctx, s->remote, enqueue_item, &l);
	if (!rc && !xvs_scoped(ctx))
		rc = xvs_list(ctx, NULL, enqueue_item, &l);
	/* No local vault lock spans a network call to an owner or recipient. */
	for (node = l.first; node; node = next) {
		int policy = 5;
		next = node->next;
		if (!rc && node->received) {
			struct xv_item item = { 0 };
			memcpy(item.owner, node->owner, 32);
			memcpy(item.share, node->share, 16);
			memcpy(item.version, node->version, 16);
			item.epoch = node->epoch;
			item.expires = node->expires;
			policy = xg_may_send(ctx, p, sk, s->remote, &item, 1);
		} else if (!rc) {
			policy = xvs_allowed(ctx, s->remote, node->share, node->version, node->epoch);
		}
		if (policy && policy != 5)
			rc = policy;
		if (!policy) {
			size_t len = strlen(node->path);
			msg[0] = ITEM;
			msg[1] = (unsigned char)node->kind;
			memcpy(msg + 2, node->share, 16);
			memcpy(msg + 18, node->version, 16);
			be64(msg + 34, node->epoch);
			be64(msg + 42, node->expires);
			be64(msg + 50, node->bytes);
			memcpy(msg + 58, node->received ? node->owner : pk, 32);
			memcpy(msg + OFFER_HEADER, node->path, len);
			rc = xp_send(s, msg, OFFER_HEADER + len);
		}
		free(node);
	}
	return rc;
}
static int send_code(struct xp_session *s, unsigned char code)
{
	return xp_send(s, &code, 1);
}

/*
 * One optional, authenticated status stream per selected snapshot. It has
 * no authority over a data stream. Only the receiver knows the outcome of
 * verification and installation. Never infer that outcome from bytes sent.
 */
enum report_code {
	REPORT_OPEN = 64, REPORT_ACCEPT,
	/* Subsequent one-byte reports use 0..100 for verified percentages. */
	REPORT_READY = 101, REPORT_SEALED, REPORT_CONFLICT, REPORT_UNAVAILABLE,
	REPORT_INVALID, REPORT_IO, REPORT_FAILED, REPORT_CACHE
};

static void menu_text(const char *text);

#ifndef NO_PTHREADS
static const char *report_result(unsigned char event)
{
	switch (event) {
	case REPORT_READY: return "Confirmed: ready in worktree";
	case REPORT_SEALED: return "Confirmed: saved encrypted snapshot only";
	case REPORT_CONFLICT: return "Failed: path or worktree conflict on receiver";
	case REPORT_UNAVAILABLE: return "Failed: source or authorization unavailable";
	case REPORT_INVALID: return "Failed: verification or protocol error";
	case REPORT_IO: return "Failed: storage or I/O error on receiver";
	case REPORT_FAILED: return "Transfer failed on receiver";
	default: return NULL;
	}
}

static void show_report(const char *peer, const struct xv_item *item,
			int percent, const char *message, int final)
{
	int tty = isatty(STDERR_FILENO);

	/* Keep a whole update together when several workers print at once. */
	flockfile(stderr);
	if (tty)
		fputs("\r\033[K", stderr);
	fprintf(stderr, "[%s] ", peer);
	menu_text(item->path);
	if (percent >= 0)
		fprintf(stderr, "  %3d%%", percent);
	if (message)
		fprintf(stderr, "  %s", message);
	if (percent >= 0 && percent < 100 && !final) {
		if (item->bytes >= 1024 * 1024)
			fprintf(stderr, " (%.1f MiB)", (double)item->bytes / (1024 * 1024));
		else
			fprintf(stderr, " (%" PRIu64 " bytes)", item->bytes);
	}
	if (final || !tty)
		fputc('\n', stderr);
	fflush(stderr);
	funlockfile(stderr);
}

static int serve_report(const struct xv_stream *ctx, struct xp_session *s,
			const struct xp_profile *profile, const unsigned char *req)
{
	const struct xv_item *item;
	const char *peer = NULL;
	int last = 0;

	for (size_t i = 0; i < profile->count; i++)
		if (!memcmp(profile->nodes[i].pub, s->remote, 32))
			peer = profile->nodes[i].alias;
	if (!peer)
		return send_code(s, DENIED);
	item = xvs_report_item(ctx, req + 1, req + 17, from_be(req + 33));
	if (!item || !xfile_path_ok(item->path))
		return send_code(s, DENIED);
	if (send_code(s, REPORT_ACCEPT))
		return 6;
	show_report(peer, item, 0, "Receiving", 0);
	for (;;) {
		unsigned char event;
		size_t n;
		const char *result;
		int64_t now = xp_monotonic_ms();

		if (now < 0)
			break;
		s->deadline_ms = now + 120000;
		if (xp_recv(s, &event, 1, &n) || n != 1)
			break;
		result = report_result(event);
		if (result) {
			if (event == REPORT_READY || event == REPORT_SEALED) {
				if (last != 100 && last != -1)
					break;
				if (last == -1)
					result = event == REPORT_READY ?
						"Confirmed: ready in worktree (cached)" :
						"Confirmed: encrypted snapshot already cached";
			} else {
				/* A verified download can still fail to install. */
				last = -1;
			}
			show_report(peer, item, last, result, 1);
			return send_code(s, REPORT_ACCEPT);
		}
		if (event == REPORT_CACHE && !last) {
			show_report(peer, item, -1, "Checking cached snapshot", 0);
			last = -1;
			continue;
		}
		if (!event || event <= last || event > 100)
			break;
		if (event == 100)
			show_report(peer, item, 100, "Awaiting confirmation", 0);
		else if (isatty(STDERR_FILENO) || event / 10 > last / 10)
			show_report(peer, item, event, "Receiving", 0);
		last = event;
	}
	show_report(peer, item, last > 0 ? last : -1, "Status connection lost. Result unconfirmed.", 1);
	return 6;
}
#endif

/* The authenticated sender compares the prefix before it accepts a resume.
 * The recipient still verifies the complete object under its content key. */
static int prefix_hash(int fd, uint64_t count, unsigned char hash[32])
{
	unsigned char buf[32768];
	struct xf_sha256_ctx h;
	if (lseek(fd, 0, SEEK_SET) < 0)
		return 7;
	xf_sha256_init(&h);
	while (count) {
		size_t need = count > sizeof(buf) ? sizeof(buf) : (size_t)count;
		ssize_t n = read(fd, buf, need);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return 7;
		xf_sha256_update(&h, buf, (size_t)n);
		count -= (size_t)n;
	}
	xf_sha256_final(&h, hash);
	return 0;
}
static int serve_legacy(const struct xv_stream *ctx, struct xp_session *s, const struct xp_profile *profile,
			const struct xp_device_key *secret, const unsigned char *request, int delegated)
{
	unsigned char frame[XP_FRAME + 1], prefix[32];
	struct xv_item cached = { 0 };
	struct stat sb;
	uint64_t epoch, offset;
	int fd = -1, rc;
	epoch = from_be(request + 33);
	if (delegated) {
		memcpy(cached.owner, request + 81, 32);
		memcpy(cached.share, request + 1, 16);
		memcpy(cached.version, request + 17, 16);
		cached.epoch = epoch;
		rc = xg_authorize(profile, secret, s->remote, &cached, 1);
		if (!rc)
			rc = xvs_cached(ctx, cached.owner, cached.share, cached.version, epoch, &fd, NULL);
	} else
		rc = xvs_export(ctx, s->remote, request + 1, request + 17, epoch, &fd, frame + 1);
	if (rc)
		return send_code(s, DENIED);
	offset = from_be(request + 41);
	if (fstat(fd, &sb) || !S_ISREG(sb.st_mode) || sb.st_size < 0) {
		close(fd);
		xf_wipe(frame + 1, 32);
		return 7;
	}
	if (offset > (uint64_t)sb.st_size)
		offset = 0;
	if (offset && (prefix_hash(fd, offset, prefix) || memcmp(prefix, request + 49, 32)))
		offset = 0;
	if (lseek(fd, (off_t)offset, SEEK_SET) < 0 ||
	    (delegated ? xg_may_send(ctx, profile, secret, s->remote, &cached, 0) :
			 xvs_allowed(ctx, s->remote, request + 1, request + 17, epoch))) {
		xf_wipe(frame + 1, 32);
		close(fd);
		return send_code(s, DENIED);
	}
	if (delegated) {
		frame[0] = XG_NO_KEY;
		be64(frame + 1, offset);
		rc = xp_send(s, frame, 9);
	} else {
		frame[0] = KEY;
		be64(frame + 33, offset);
		rc = xvs_digest(ctx, s->remote, request + 1, request + 17, epoch, frame + 41);
		if (!rc)
			rc = xp_send(s, frame, 73);
	}
	xf_wipe(frame + 1, 32);
	while (!rc) {
		ssize_t nr;
		/* The open object remains immutable. Permission is live, including
		 * immediately before issuing the final commit-to-receive message. */
		if ((delegated ? xg_may_send(ctx, profile, secret, s->remote, &cached, 0) :
				 xvs_allowed(ctx, s->remote, request + 1, request + 17, epoch))) {
			rc = send_code(s, DENIED);
			break;
		}
		do {
			nr = read(fd, frame + 1, XP_FRAME);
		} while (nr < 0 && errno == EINTR);
		if (nr < 0) {
			rc = 7;
			break;
		}
		if (!nr) {
			rc = send_code(s, COMPLETE);
			break;
		}
		frame[0] = DATA;
		rc = xp_send(s, frame, (size_t)nr + 1);
	}
	close(fd);
	return rc;
}
static int serve_request(const struct xv_stream *ctx, struct xp_session *s, const struct xp_profile *profile,
			 const struct xp_device_key *secret, const unsigned char public_key[32])
{
	unsigned char request[113];
	int delegated = 0;
	size_t n;
	int slot, rc;
	if (xp_recv(s, request, sizeof(request), &n) || !n)
		return 6;
	if (n == 1 && (request[0] == LIST || request[0] == XR_LIST)) {
		if (!xr_allow_list(s->remote))
			return send_code(s, DENIED);
		rc = send_listing(ctx, s, profile, secret, public_key);
		if (!rc && request[0] == XR_LIST) {
#ifdef NO_PTHREADS
			const unsigned char caps[2] = { XR_CAPS, 1 };
#else
			const unsigned char caps[2] = { XR_CAPS, 4 };
#endif
			return xp_send(s, caps, sizeof(caps));
		}
		return rc ? rc : send_code(s, END);
	}
#ifndef NO_PTHREADS
	if (!profile->link && xvs_scoped(ctx) && n == 41 && request[0] == REPORT_OPEN)
		return serve_report(ctx, s, profile, request);
#endif
	if (xvs_scoped(ctx) && request[0] != GET &&
	    !(request[0] == XR_OPEN && n == 73 && !memcmp(request + 41, public_key, 32)))
		return send_code(s, DENIED);
	if (request[0] == XR_OPEN)
		return xp_range_serve(ctx, s, profile, secret, public_key, request, n);
	if (request[0] == XG_LEASE || request[0] == XG_ISSUE)
		return xg_control(ctx, s, request, n);
	delegated = n == 113 && request[0] == XG_DEPUTY_GET;
	if (!delegated && (n != 81 || request[0] != GET))
		return 6;
	slot = xr_stream_slot(1);
	if (slot < 0)
		return send_code(s, DENIED);
	rc = serve_legacy(ctx, s, profile, secret, request, delegated);
	xr_stream_release(slot);
	return rc;
}
/* Keep a per-address lock for the lifetime of the listener. A process
 * killed by a signal can leave a Unix socket directory entry behind.
 * Only remove it after confirming it is an unserved socket of this uid. */
static int unix_server_lock(const char *endpoint)
{
	char path[XP_ENDPOINT + 8];
	struct sockaddr_un addr = { 0 };
	struct stat sb, again;
	int fd = -1, probe = -1, error;
	const char *sock = endpoint + 5;
	if (!private_socket_parent(sock) || snprintf(path, sizeof(path), "%s.lock", sock) >= (int)sizeof(path))
		return -1;
	fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (fd < 0 || fstat(fd, &sb) || !S_ISREG(sb.st_mode) || sb.st_uid != geteuid() ||
	    (sb.st_mode & 077) || sb.st_nlink != 1 || flock(fd, LOCK_EX | LOCK_NB))
		goto fail;
	if (lstat(sock, &sb) < 0) {
		if (errno == ENOENT)
			return fd;
		goto fail;
	}
	if (!S_ISSOCK(sb.st_mode) || sb.st_uid != geteuid())
		goto fail;
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, sock, strlen(sock) + 1);
	probe = socket(AF_UNIX, SOCK_STREAM, 0);
	if (probe < 0 || fcntl(probe, F_SETFL, O_NONBLOCK) < 0)
		goto fail;
	if (!connect(probe, (struct sockaddr *)&addr, sizeof(addr)))
		goto fail;
	error = errno;
	if (error != ECONNREFUSED || lstat(sock, &again) || sb.st_ino != again.st_ino ||
	    sb.st_dev != again.st_dev || unlink(sock))
		goto fail;
	close(probe);
	return fd;
fail:
	if (probe >= 0)
		close(probe);
	if (fd >= 0)
		close(fd);
	return -1;
}
struct listener_state {
	const struct xv_stream *ctx;
	const struct xp_profile *profile;
	const struct xp_device_key *sk;
	const unsigned char *pk;
	int (*allowed)(void *, const unsigned char[32]);
	void *allow_arg;
#ifndef NO_PTHREADS
	pthread_mutex_t lock;
	pthread_cond_t idle;
	unsigned clients, authenticated;
	uint64_t last_done;
	int active[16]; /* Git-mode workers can terminate a scoped session at expiry. */
#endif
};
struct accepted {
	struct listener_state *state;
	int fd;
};
static void *serve_client(void *opaque)
{
	struct accepted *job = opaque;
	struct listener_state *server = job->state;
	const struct xp_profile *p = server->profile;
	int fd = job->fd;
	struct xp_profile live;
	struct xp_session s;
	free(job);
	if (p->link) {
		if (!xn_socket_options(fd) && !xp_link_accept(&s, fd, p->link, server->sk) &&
		    (!server->allowed || server->allowed(server->allow_arg, s.remote))) {
			struct xv_stream *scoped = xvs_bind(server->ctx, s.remote);

			if (!scoped)
				goto done;
#ifndef NO_PTHREADS
			pthread_mutex_lock(&server->lock);
			server->authenticated++;
			pthread_mutex_unlock(&server->lock);
#endif
			serve_request(scoped, &s, p, server->sk, server->pk);
			xvs_unbind(scoped);
#ifndef NO_PTHREADS
			pthread_mutex_lock(&server->lock);
			server->authenticated--;
			server->last_done = (uint64_t)time(NULL);
			pthread_mutex_unlock(&server->lock);
#endif
		}
	} else if (!xn_socket_options(fd) && (strncmp(p->listen, "unix:", 5) || uid_ok(fd)) &&
	    !xp_load_profile(&live) && !strcmp(live.root, p->root) &&
	    !strcmp(live.listen, p->listen) && !memcmp(live.workspace, p->workspace, 16) &&
	    !xp_device_handshake(&s, fd, 0, server->sk, NULL, p->workspace, 0)) {
		for (size_t i = 0; i < live.count; i++) {
			if (!memcmp(s.remote, live.nodes[i].pub, 32)) {
				struct xv_stream *scoped = xvs_bind(server->ctx, s.remote);

				if (scoped) {
					serve_request(scoped, &s, &live, server->sk, server->pk);
					xvs_unbind(scoped);
				}
				break;
			}
		}
	}
done:
	xf_wipe(&s, sizeof(s));
#ifndef NO_PTHREADS
	pthread_mutex_lock(&server->lock);
	for (unsigned i = 0; i < server->clients; i++) {
		if (server->active[i] == fd) {
			server->active[i] = server->active[server->clients - 1];
			break;
		}
	}
	close(fd);
	server->clients--;
	pthread_cond_broadcast(&server->idle);
	pthread_mutex_unlock(&server->lock);
#else
	close(fd);
#endif
	return NULL;
}
#ifndef NO_PTHREADS
static int init_listener_threads(struct listener_state *state)
{
	if (pthread_mutex_init(&state->lock, NULL))
		return -1;
	if (pthread_cond_init(&state->idle, NULL)) {
		pthread_mutex_destroy(&state->lock);
		return -1;
	}
	return 0;
}
#endif

static void dispatch(struct listener_state *state, int fd)
{
	struct accepted *job = malloc(sizeof(*job));
#ifndef NO_PTHREADS
	pthread_t worker;
#endif
	if (!job) {
		close(fd);
		return;
	}
	job->state = state;
	job->fd = fd;
#ifndef NO_PTHREADS
	pthread_mutex_lock(&state->lock);
	/* Includes short control and handshake connections. Eight data slots
	 * are shared separately by all processes belonging to this device. */
	if (state->clients >= 16 || pthread_create(&worker, NULL, serve_client, job)) {
		close(fd);
		free(job);
	} else {
		state->active[state->clients++] = fd;
		pthread_detach(worker);
	}
	pthread_mutex_unlock(&state->lock);
#else
	serve_client(job);
#endif
}

int xp_serve(const struct xv_stream *ctx, int prebound)
{
	struct xp_profile p;
	struct xp_device_key *sk;
	unsigned char pk[32];
	struct listener_state state = {
		.ctx = ctx, .profile = &p, .pk = pk,
	};
	int listening = -1, lan_fd = -1, unix_lock = -1, relay, rc = xp_load_profile(&p);
	if (rc || !ctx || !xvs_matches_root(ctx, p.root))
		return 4;
	if (xp_device_open(&sk))
		return 4;
	state.sk = sk;
	xp_device_public(pk, sk);
	relay = !strncmp(p.listen, "relay:", 6);
	if (!strncmp(p.listen, "unix:", 5) && (unix_lock = unix_server_lock(p.listen)) < 0) {
		xp_device_close(sk);
		return 5;
	}
	if (!relay)
		listening = prebound >= 0 ? prebound : xp_socket_open(p.listen, 1);
	if (!relay && listening < 0) {
		if (unix_lock >= 0)
			close(unix_lock);
		xp_device_close(sk);
		return 5;
	}
	if (p.discovery[0] && !relay && (lan_fd = xp_lan_open(&p)) < 0) {
		if (prebound < 0)
			close(listening);
		if (unix_lock >= 0)
			close(unix_lock);
		xp_device_close(sk);
		return 5;
	}
#ifndef NO_PTHREADS
	if (init_listener_threads(&state)) {
		rc = 7;
		goto close_listener;
	}
#endif
	for (;;) {
		int fd = relay ? xp_relay_stream(p.listen, 1) : xp_lan_accept(listening, lan_fd, &p);
		if (fd < 0) {
			if (relay) {
				sleep(1);
				continue;
			}
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
				continue;
			rc = 5;
			break;
		}
		dispatch(&state, fd);
	}
#ifndef NO_PTHREADS
	pthread_mutex_lock(&state.lock);
	while (state.clients)
		pthread_cond_wait(&state.idle, &state.lock);
	pthread_mutex_unlock(&state.lock);
	pthread_cond_destroy(&state.idle);
	pthread_mutex_destroy(&state.lock);
close_listener:
#endif
	if (lan_fd >= 0)
		close(lan_fd);
	if (listening >= 0 && prebound < 0)
		close(listening);
	if (unix_lock >= 0) {
		unlink(p.listen + 5);
		close(unix_lock);
	}
	xp_device_close(sk);
	return rc;
}
#ifndef NO_PTHREADS
struct direct_listener {
	struct listener_state *server;
	int fd;
};

static void *accept_direct(void *data)
{
	struct direct_listener *listener = data;
	for (;;) {
		int fd = accept(listener->fd, NULL, NULL);
		if (fd >= 0)
			dispatch(listener->server, fd);
		else if (errno != EINTR && errno != ECONNABORTED)
			break;
	}
	return NULL;
}
#endif

int xp_link_serve(const struct xv_stream *ctx, const struct xh_config *cfg, const char *name,
		  const struct xv_item *offers, size_t count)
{
	struct xp_profile p = { .link = cfg };
	struct xp_device_key *sk;
	unsigned char pk[32];
	uint16_t port = 0;
	struct listener_state server = {
		.ctx = ctx, .profile = &p, .pk = pk,
	};
#ifndef NO_PTHREADS
	struct direct_listener listener = { .server = &server, .fd = -1 };
	pthread_t direct;
#endif
	if (count > XV_PAIR_MAX || (count && !offers) || xp_device_open(&sk))
		return 4;
	memcpy(p.workspace, cfg->workspace, sizeof(p.workspace));
	server.sk = sk;
	xp_device_public(pk, sk);
#ifndef NO_PTHREADS
	if (init_listener_threads(&server)) {
		xp_device_close(sk);
		return 7;
	}
	if (!cfg->relay_only)
		listener.fd = xp_link_listen(&port);
	if (listener.fd >= 0 && pthread_create(&direct, NULL, accept_direct, &listener)) {
		close(listener.fd);
		port = 0;
	}
#endif
	fprintf(stderr, "XFile link: publishing as %s; keep this process running.\n", name);
	for (;;) {
		int fd = xh_offer(cfg, name, port);
		if (fd >= 0)
			dispatch(&server, fd);
		else
			sleep(1);
	}
}

/* A reverse TCP connection changes the caller of connect(2), not the
 * Noise roles: the recipient still initiates IK and pins the publisher. */
static int reverse_recipient(void *arg, const unsigned char peer[32])
{
	return !memcmp(arg, peer, 32);
}

static int git_serve(const struct xv_stream *ctx, const struct xh_config *cfg,
		     const struct xv_item *offers, size_t count, int listener,
		     int (*allowed)(void *, const unsigned char[32]), void *allow_arg,
		     const struct xg_route *route, const unsigned char challenge[16],
		     uint64_t until, const struct xp_device_key *secret, int ready_fd, int background)
{
	unsigned char pk[32];
	struct xp_profile p = { .link = cfg };
	struct listener_state state = {
		.ctx = ctx, .profile = &p, .sk = secret, .pk = pk,
		.allowed = allowed, .allow_arg = allow_arg,
	};
	int prefer_wan = 0, claimed = 0, rc = 0;
	if (!cfg->git_routes || (count && !offers) || count > XV_PAIR_MAX || !secret) {
		fputs("xfile: invalid XFile data worker configuration\n", stderr);
		return 4;
	}
	memcpy(p.workspace, cfg->workspace, sizeof(p.workspace));
	xp_device_public(pk, secret);
#ifndef NO_PTHREADS
	if (init_listener_threads(&state)) {
		fputs("xfile: cannot initialize XFile data worker synchronization\n", stderr);
		if (ready_fd >= 0)
			close(ready_fd);
		return 7;
	}
#endif
	if (ready_fd >= 0) {
		int listening;
		ssize_t written;
		int fd;

		rc = 7;
		if (route) {
			fputs("xfile: reverse XFile data worker cannot acknowledge a direct listener\n", stderr);
			close(ready_fd);
			goto done;
		}
		/* xp_link_listen() already bound and listened on this socket.
		 * Repeating listen preserves its port and confirms that the worker
		 * can accept connections. SO_ACCEPTCONN is not a portable query:
		 * Darwin can define it yet reject getsockopt with ENOPROTOOPT. */
		do {
			listening = listen(listener, XP_LINK_BACKLOG);
		} while (listening < 0 && errno == EINTR);
		if (listening < 0) {
			int saved_errno = errno;
			fprintf(stderr, "xfile: cannot listen on XFile data socket: %s (errno %d)\n",
				strerror(saved_errno), saved_errno);
			close(ready_fd);
			goto done;
		}
		/* Do not keep a caller's capture pipe or terminal open after ready.
		 * Failures above remain visible even for a background publication. */
		fd = background ? open("/dev/null", O_WRONLY) : -1;
		if (background && (fd < 0 || dup2(fd, STDERR_FILENO) < 0)) {
			perror("xfile: cannot detach XFile data worker diagnostics");
			if (fd >= 0)
				close(fd);
			close(ready_fd);
			goto done;
		}
		if (fd >= 0 && fd != STDERR_FILENO)
			close(fd);
		do {
			written = write(ready_fd, "R", 1);
		} while (written < 0 && errno == EINTR);
		close(ready_fd);
		if (written != 1)
			goto done;
		rc = 0;
	}
	for (;;) {
		int fd;
		if (route) {
			const char *candidate[2] = { route->lan, route->wan };
			time_t now = time(NULL);
			uint64_t expire = until;
			int64_t wait_ms;
#ifndef NO_PTHREADS
			/* Freshness gates first contact. Let an authenticated live
			 * transfer finish even on a slow link; keep a bounded
			 * reconnection window for the next directory or lane. */
			pthread_mutex_lock(&state.lock);
			if (state.authenticated)
				expire = (uint64_t)now + 180;
			else if (state.last_done && state.last_done + 180 > expire)
				expire = state.last_done + 180;
			pthread_mutex_unlock(&state.lock);
#endif
			if (now < 0 || (uint64_t)now >= expire)
				break;
			wait_ms = (int64_t)(expire - (uint64_t)now) * 1000;
			if (wait_ms > (claimed ? 12000 : 3600))
				wait_ms = claimed ? 12000 : 3600;
			if (!candidate[prefer_wan][0])
				prefer_wan = !prefer_wan;
			fd = xn_dial(candidate[prefer_wan], route->port);
			if (fd < 0 || xn_reverse_offer(fd, cfg->token, pk, allow_arg, challenge,
						      xp_monotonic_ms() + wait_ms)) {
				if (fd >= 0)
					close(fd);
				if (!claimed && candidate[!prefer_wan][0] &&
				    strcmp(candidate[0], candidate[1]))
					prefer_wan = !prefer_wan;
				sleep(1);
				continue;
			}
			claimed = 1;
		} else {
			struct pollfd pf = { listener, POLLIN, 0 };
			int ready = poll(&pf, 1, -1);
			if (ready < 0 && errno == EINTR)
				continue;
			if (ready <= 0 || !(pf.revents & POLLIN)) {
				rc = 5;
				break;
			}
			fd = accept(listener, NULL, NULL);
			if (fd < 0) {
				if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK ||
				    errno == ECONNABORTED)
					continue;
				rc = 5;
				break;
			}
			if (fcntl(fd, F_SETFL, 0) < 0) {
				close(fd);
				continue;
			}
		}
		dispatch(&state, fd);
	}
#ifndef NO_PTHREADS
	pthread_mutex_lock(&state.lock);
	for (unsigned i = 0; i < state.clients; i++)
		shutdown(state.active[i], SHUT_RDWR);
	while (state.clients)
		pthread_cond_wait(&state.idle, &state.lock);
	pthread_mutex_unlock(&state.lock);
#endif
done:
#ifndef NO_PTHREADS
	pthread_cond_destroy(&state.idle);
	pthread_mutex_destroy(&state.lock);
#endif
	return rc;
}

int xn_serve(const struct xv_stream *ctx, const struct xh_config *cfg,
	     const struct xv_item *offers, size_t count, int listener,
	     const struct xp_device_key *secret, int ready_fd, int background,
	     int (*allowed)(void *, const unsigned char[32]), void *arg)
{
	return git_serve(ctx, cfg, offers, count, listener, allowed, arg, NULL, NULL, 0,
			 secret, ready_fd, background);
}

int xn_reverse_serve(const struct xv_stream *ctx, const struct xh_config *cfg,
		     const struct xv_item *offers, size_t count, const struct xg_route *route,
		     const unsigned char recipient[32], const unsigned char challenge[16],
		     uint64_t until, const struct xp_device_key *secret)
{
	unsigned char peer[32];
	memcpy(peer, recipient, sizeof(peer));
	return git_serve(ctx, cfg, offers, count, -1, reverse_recipient, peer,
			 route, challenge, until, secret, -1, 0);
}

int xp_connect_session(struct xp_session *s, const struct xp_profile *p,
		       const struct xp_node *node, const struct xp_device_key *sk)
{
	unsigned long long start = xr_clock_ms();
	unsigned attempt = 0;
	int relay = !strncmp(node->endpoint, "relay:", 6);
	int fd, rc;
	if (p->link)
		return xp_link_connect(s, p, node, sk, NULL);
	if (p->turn && !strncmp(node->endpoint, "tcp:", 4))
		return xt_session(s, p, node, sk);
	/* A failed authenticated relay-admission or Noise handshake is final.
	 * Only retry transient dial failures on the already selected endpoint. */
	do {
		fd = relay ? xp_relay_stream(node->endpoint, 0) : xp_socket_open(node->endpoint, 0);
		if (fd >= 0)
			break;
		if (relay || !xr_retry_dial(errno, attempt++, start))
			return 5;
	} while (1);
	rc = xp_device_handshake(s, fd, 1, sk, node->pub, p->workspace, 0);
	if (rc)
		close(fd);
	return rc;
}
void xp_disconnect(struct xp_session *s)
{
	close(s->fd);
	xt_release(s->lease);
	xf_wipe(s, sizeof(*s));
}
static int collect(struct offers *set, unsigned char *msg, size_t n, struct xp_node *node)
{
	size_t len = n - OFFER_HEADER;
	char path[XV_PATH];
	struct offer *o;
	if (!len || len >= XV_PATH || memchr(msg + OFFER_HEADER, 0, len) ||
	    (msg[1] != 'd' && msg[1] != 'f') || from_be(msg + 50) > MAX_ITEM_BYTES ||
	    set->n >= 100000 || set->pathbytes + len >= MAX_LIST_BYTES)
		return 6;
	memcpy(path, msg + OFFER_HEADER, len);
	path[len] = 0;
	if (!xfile_path_ok(path))
		return 6;
	if (set->n == set->cap) {
		size_t cap = set->cap ? set->cap * 2 : 16;
		struct offer *grow = realloc(set->v, cap * sizeof(*grow));
		if (!grow)
			return 7;
		set->v = grow;
		set->cap = cap;
	}
	o = set->v + set->n;
	o->path = strdup(path);
	if (!o->path)
		return 7;
	set->n++;
	set->pathbytes += len;
	o->node = node;
	o->kind = (char)msg[1];
	memcpy(o->owner, msg + 58, 32);
	memcpy(o->share, msg + 2, 16);
	memcpy(o->version, msg + 18, 16);
	o->epoch = from_be(msg + 34);
	o->expires = from_be(msg + 42);
	o->bytes = from_be(msg + 50);
	return 0;
}
static int query_list_mode(int modern, int *legacy, struct offers *set, const struct xp_profile *p, struct xp_node *node,
		      const struct xp_device_key *sk)
{
	struct xp_session s;
	unsigned char msg[OFFER_HEADER + XV_PATH];
	int relayed = 0;
	int rc = p->link ? xp_link_connect(&s, p, node, sk, &relayed) :
		xp_connect_session(&s, p, node, sk);
	size_t start = set->n, n;
	if (rc)
		return rc;
	if (p->link) {
		node->prefer_relay = relayed;
		fprintf(stderr, "xfile: %s via %s\n", node->alias,
			relayed == 2 ? "reverse direct" : relayed ? "coordinator" : "direct");
	}
	rc = send_code(&s, modern ? XR_LIST : LIST);
	while (!rc) {
		rc = xp_recv(&s, msg, sizeof(msg), &n);
		if (rc) {
			/* The legacy dispatcher closes authenticated streams on unknown
			 * requests. Only an unopened inventory can retry legacy LIST. */
			if (set->n == start && modern)
				*legacy = 1;
			break;
		}
		if (n == 1 && msg[0] == DENIED) {
			rc = LIST_REFUSED;
			break;
		}
		if (modern && n == 2 && msg[0] == XR_CAPS && msg[1] && msg[1] <= 4) {
			for (size_t i = start; i < set->n; i++)
				set->v[i].ranges = msg[1];
			break;
		}
		if (!modern && n == 1 && msg[0] == END)
			break;
		if (n <= OFFER_HEADER || msg[0] != ITEM) {
			rc = 6;
			break;
		}
		rc = collect(set, msg, n, node);
		if (!rc) set->v[set->n - 1].ranges = 0;
	}
	if (rc) {
		while (set->n > start) {
			char *path = set->v[--set->n].path;
			set->pathbytes -= strlen(path);
			free(path);
		}
	}
	xp_disconnect(&s);
	return rc;
}
static int query_list(struct offers *set, const struct xp_profile *p, struct xp_node *node,
		      const struct xp_device_key *sk)
{
	int legacy = 0, rc = query_list_mode(1, &legacy, set, p, node, sk);
	if (rc && legacy)
		rc = query_list_mode(0, &legacy, set, p, node, sk);
	return rc;
}
static int matches(const struct offer *o, const char *dir, const char *file)
{
	const char *leaf;
	if (file)
		return o->kind == 'f' && !strcmp(o->path, file);
	if (!dir)
		return 1;
	if (o->kind != 'd')
		return 0;
	if (!strcmp(o->path, dir))
		return 1;
	leaf = strrchr(o->path, '/');
	return leaf && !strchr(dir, '/') && !strcmp(leaf + 1, dir);
}
static void json_string(const char *s)
{
	putchar('"');
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c < 32)
			printf("\\u%04x", (unsigned)c);
		else {
			if (c == '"' || c == '\\')
				putchar('\\');
			putchar(c);
		}
	}
	putchar('"');
}
static int partial_open(struct xv_partial *part, const struct xv_stream *ctx,
			const struct xp_profile *p, const struct offer *o,
			const unsigned char recipient[32], int sealed)
{
	unsigned char marker[XV_PART_MARKER];

	memcpy(marker, p->workspace, 16);
	memcpy(marker + 16, o->node->pub, 32);
	memcpy(marker + 48, recipient, 32);
	memcpy(marker + 80, o->share, 16);
	memcpy(marker + 96, o->version, 16);
	be64(marker + 112, o->epoch);
	marker[120] = (unsigned char)sealed;
	memcpy(marker + 121, o->owner, 32);
	return xvs_part_open(part, ctx, marker, o->expires);
}

static int write_fd(int fd, const unsigned char *p, size_t n)
{
	while (n) {
		ssize_t k = write(fd, p, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return 7;
		p += k;
		n -= (size_t)k;
	}
	return 0;
}
struct download {
	struct progress_report *report;
	const struct xv_stream *vault;
	const struct xp_profile *profile;
	const struct xp_node *source;
	const struct xp_device_key *secret;
	struct xv_item *item;
	unsigned char *key;
	int fd;
};

struct progress_report {
	struct xp_session session;
	int active, last;
	int64_t updated;
};

static void start_report(struct progress_report *report, const struct xp_profile *p,
			 const struct offer *o, const struct xp_device_key *sk)
{
	struct xp_session *s = &report->session;
	unsigned char req[41] = { REPORT_OPEN }, reply;
	size_t n;

	/* Direct connections only. Old publishers may reject this independent
	 * request. Neither denial nor a lost report changes the fetch result. */
	if (!o->ranges || p->link || p->turn || strncmp(o->node->endpoint, "tcp:", 4) ||
	    memcmp(o->owner, o->node->pub, 32) || xp_connect_session(s, p, o->node, sk))
		return;
	memcpy(req + 1, o->share, 16);
	memcpy(req + 17, o->version, 16);
	be64(req + 33, o->epoch);
	s->deadline_ms = xp_monotonic_ms() + 1500;
	if (xp_send(s, req, sizeof(req)) || xp_recv(s, &reply, 1, &n) ||
	    n != 1 || reply != REPORT_ACCEPT) {
		xp_disconnect(s);
		return;
	}
	report->active = 1;
}

static void report_event(struct progress_report *report, unsigned char event)
{
	if (!report->active)
		return;
	report->session.deadline_ms = xp_monotonic_ms() + 250;
	if (send_code(&report->session, event)) {
		xp_disconnect(&report->session);
		report->active = 0;
	}
}

static void download_progress(void *data, uint64_t done, uint64_t total)
{
	struct download *d = data;
	struct progress_report *report = d->report;
	int percent = (int)(done * 100 / total);
	int64_t now = xp_monotonic_ms();

	if (!report->active || percent <= report->last ||
	    (percent < 100 && now - report->updated < 200))
		return;
	report->last = percent;
	report->updated = now;
	report_event(report, (unsigned char)percent);
}

static void finish_report(struct progress_report *report, int rc, int sealed)
{
	unsigned char result;

	switch (rc) {
	case 0: result = sealed ? REPORT_SEALED : REPORT_READY; break;
	case 3: result = REPORT_CONFLICT; break;
	case 5: result = REPORT_UNAVAILABLE; break;
	case 6: result = REPORT_INVALID; break;
	case 7: result = REPORT_IO; break;
	default: result = REPORT_FAILED; break;
	}
	report_event(report, result);
	if (report->active) {
		unsigned char ack;
		size_t n;

		/* Order adjacent directory summaries without making the local
		 * commit depend on delivery of the receipt. */
		(void)xp_recv(&report->session, &ack, 1, &n);
		xp_disconnect(&report->session);
	}
}

static int connect_download(void *data, struct xp_session *s)
{
	struct download *d = data;

	return xp_connect_session(s, d->profile, d->source, d->secret);
}

static int bind_metadata(void *data, const unsigned char *metadata, int first)
{
	struct download *d = data;

	if (!first)
		return memcmp(d->key, metadata, 32) ||
			memcmp(d->item->digest, metadata + 32, 32);
	memcpy(d->key, metadata, 32);
	memcpy(d->item->digest, metadata + 32, 32);
	return 0;
}

static int download_cached(void *data)
{
	struct download *d = data;
	const struct xv_item *item = d->item;
	int fd;

	if (xvs_cached(d->vault, item->owner, item->share, item->version,
		      item->epoch, &fd, NULL))
		return 0;
	close(fd);
	return 1;
}

static int apply_download(void *data, int from_cache)
{
	struct download *d = data;

	if (from_cache) {
		report_event(d->report, REPORT_CACHE);
		return xvs_apply_cached(d->vault, d->item);
	}
	return xvs_receive(d->vault, d->item->owner, d->item, d->key, d->fd);
}

static int get_offer(const struct xv_stream *ctx, const struct xp_profile *p, const struct offer *o,
		     const struct xp_device_key *sk, int sealed)
{
	struct xp_session s;
	unsigned char request[113] = { GET }, frame[XP_FRAME + 1], key[32], recipient[32];
	size_t n;
	uint64_t total = 0, accepted;
	struct xv_item item = { 0 };
	struct xv_partial tmp = { .fd = -1, .dir = -1 };
	struct stat sb;
	int delegated = memcmp(o->owner, o->node->pub, 32) != 0;
	int rc, discard = 0, slot = -1;
	struct progress_report report = { 0 };

	start_report(&report, p, o, sk);
	if (!sealed && (rc = xvs_can_apply(ctx, o->path)))
		goto close_part;
	memcpy(item.path, o->path, strlen(o->path) + 1);
	item.kind = o->kind;
	memcpy(item.share, o->share, 16);
	memcpy(item.version, o->version, 16);
	memcpy(item.owner, o->owner, 32);
	item.epoch = o->epoch;
	item.expires = o->expires;
	item.bytes = o->bytes;
	if (delegated) {
		rc = xg_recipient_key(ctx, p, sk, o->node->pub, &item, key);
		if (rc)
			return rc;
		request[0] = XG_DEPUTY_GET;
		memcpy(request + 81, o->owner, 32);
	}
	xp_device_public(recipient, sk);
	rc = partial_open(&tmp, ctx, p, o, recipient, sealed);
	if (rc)
		goto close_part;
	if (o->ranges) {
		struct download d = {
			.vault = ctx, .profile = p, .source = o->node,
			.secret = sk, .item = &item, .key = key,
			.fd = tmp.fd, .report = &report,
		};
		struct xr_receive r = {
			.context = &d, .connect = connect_download,
			.metadata = bind_metadata, .cached = download_cached,
			.apply = apply_download, .map_key = tmp.map_key,
			.progress = report.active ? download_progress : NULL,
			.deputy = delegated, .endpoint = o->node->endpoint, .item = &item,
			.partdir = tmp.dir, .datafd = tmp.fd, .partname = tmp.name,
			.max_lanes = (unsigned)o->ranges,
		};
		rc = xp_range_fetch(&r, &discard);
		goto close_part;
	}
	slot = xr_stream_slot(0);
	if (slot < 0) {
		rc = 5;
		goto close_part;
	}
	rc = xp_connect_session(&s, p, o->node, sk);
	if (rc)
		goto close_part;
	if (fstat(tmp.fd, &sb) || sb.st_size < 0) {
		rc = 7;
		goto out;
	}
	total = (uint64_t)sb.st_size;
	if (total > o->bytes + 256ULL * 1024 * 1024) {
		rc = 6;
		discard = 1;
		goto out;
	}
	memcpy(request + 1, o->share, 16);
	memcpy(request + 17, o->version, 16);
	be64(request + 33, o->epoch);
	be64(request + 41, total);
	if (prefix_hash(tmp.fd, total, request + 49)) {
		rc = 7;
		goto out;
	}
	if (xp_send(&s, request, delegated ? 113 : 81) || xp_recv(&s, frame, sizeof(frame), &n)) {
		rc = 6;
		goto out;
	}
	if (n == 1 && frame[0] == DENIED) {
		rc = 5;
		discard = 1;
		goto out;
	}
	if (delegated) {
		if (n != 9 || frame[0] != XG_NO_KEY) {
			rc = 6;
			goto out;
		}
		accepted = from_be(frame + 1);
	} else {
		if (n != 73 || frame[0] != KEY) {
			rc = 6;
			goto out;
		}
		memcpy(item.digest, frame + 41, 32);
		accepted = from_be(frame + 33);
		memcpy(key, frame + 1, 32);
		xf_wipe(frame + 1, 32);
	}
	if (accepted && accepted != total) {
		rc = 6;
		goto out;
	}
	if (!accepted && (ftruncate(tmp.fd, 0) || lseek(tmp.fd, 0, SEEK_SET) < 0)) {
		rc = 7;
		goto out;
	}
	total = accepted;
	for (;;) {
		if (xp_recv(&s, frame, sizeof(frame), &n) || !n) {
			rc = 6;
			goto out;
		}
		if (n == 1 && frame[0] == DENIED) {
			rc = 5;
			discard = 1;
			goto out;
		}
		if (n == 1 && frame[0] == COMPLETE)
			break;
		if (n < 2 || frame[0] != DATA) {
			rc = 6;
			goto out;
		}
		total += n - 1;
		if (total > o->bytes + 256ULL * 1024 * 1024) {
			rc = 6;
			discard = 1;
			goto out;
		}
		if (write_fd(tmp.fd, frame + 1, n - 1)) {
			rc = 7;
			goto out;
		}
	}
	if (fsync(tmp.fd) || lseek(tmp.fd, 0, SEEK_SET) < 0) {
		rc = 7;
		goto out;
	}
	rc = xvs_receive(ctx, o->owner, &item, key, tmp.fd);
	discard = !rc || rc == 5 || rc == 6;
out:
	xp_disconnect(&s);
close_part:
	if (slot >= 0) xr_stream_release(slot);
	xv_part_close(&tmp, discard);
	finish_report(&report, rc, sealed);
	xf_wipe(key, 32);
	xf_wipe(frame, sizeof(frame));
	return rc;
}
static int choose(const struct xp_profile *p, const unsigned *counts)
{
	char line[48], *end, hex[65];
	long n;
	unsigned indices[XP_MAX_PEERS], choices = 0;
	for (size_t i = 0; i < p->count; i++)
		if (counts[i])
			indices[choices++] = (unsigned)i;
	if (choices == 1)
		return (int)indices[0];
	if (!choices || !isatty(STDIN_FILENO) || !isatty(STDERR_FILENO) ||
	    !git_env_bool("GIT_TERMINAL_PROMPT", 1))
		return -1;
	for (unsigned j = 0; j < choices; j++) {
		const struct xp_node *node = &p->nodes[indices[j]];
		xp_hex(node->pub, 32, hex);
		fprintf(stderr, "%u  %s  %s  %s  (%u)\n", j + 1, node->alias, node->endpoint, hex, counts[indices[j]]);
	}
	fputs("Select source number: ", stderr);
	if (!fgets(line, sizeof(line), stdin))
		return -1;
	errno = 0;
	n = strtol(line, &end, 10);
	if (errno || end == line || (*end && *end != '\n') || n < 1 || n > (long)choices)
		return -1;
	return (int)indices[n - 1];
}
/* Read one whole line so a truncated reply cannot authorize this or the
 * next prompt. Empty input and EOF both cancel. */
static int menu_line(char *buf, size_t size)
{
	char *end;
	int ch;
	fflush(stderr);
	if (!fgets(buf, size, stdin))
		return 0;
	end = strchr(buf, '\n');
	if (!end) {
		while ((ch = getchar()) != '\n' && ch != EOF)
			;
		return -1;
	}
	*end = 0;
	return *buf ? 1 : 0;
}

static int menu_number(const char *buf, size_t count, size_t *index)
{
	size_t number = 0;
	for (; *buf; buf++) {
		unsigned digit;
		if (*buf < '0' || *buf > '9')
			return -1;
		digit = (unsigned)(*buf - '0');
		if (digit > count || number > (count - digit) / 10)
			return -1;
		number = number * 10 + digit;
	}
	if (!number)
		return -1;
	*index = number - 1;
	return 0;
}

/* Input is valid UTF-8 (validated at inventory decoding). Preserve readable
 * international filenames, and quote terminal controls, direction marks and
 * Unicode line/paragraph separators even inside an authenticated path. */
static void menu_text(const char *text)
{
	const unsigned char *p = (const unsigned char *)text;
	while (*p) {
		unsigned char c = *p;
		if (c < 32 || c == 127 || c == '\\') {
			fprintf(stderr, "\\x%02x", (unsigned)c);
			p++;
		} else if ((c == 0xd8 && p[1] == 0x9c) ||
			   (c == 0xc2 && p[1] == 0xad)) {
			fprintf(stderr, "\\u%04x", c == 0xd8 ? 0x61c : 0xad);
			p += 2;
		} else if (c == 0xe2 && ((p[1] == 0x80 && p[2] >= 0x8b && p[2] <= 0x8f) ||
					(p[1] == 0x80 && p[2] >= 0xa8 && p[2] <= 0xae) ||
					(p[1] == 0x81 && p[2] >= 0xa0 && p[2] <= 0xaf))) {
			fprintf(stderr, "\\u%04x", 0x2000u + ((p[1] & 63u) << 6) + (p[2] & 63u));
			p += 3;
		} else {
			fputc(c, stderr);
			p++;
		}
	}
}

static int path_order(const void *a, const void *b)
{
	const struct offer *const *left = a, *const *right = b;
	return strcmp((*left)->path, (*right)->path);
}

static int pick_items(const struct xv_stream *ctx, const struct xp_profile *p,
		      struct offers *set, const struct xp_device_key *sk, int sealed)
{
	struct offer **items = NULL;
	size_t hosts[XP_MAX_PEERS], counts[XP_MAX_PEERS] = { 0 };
	size_t n = 0, host_count = 0, first = 0, limit, selected_host = 0;
	char line[32];
	uint64_t total = 0;
	int rc = 0;

	for (size_t i = 0; i < set->n; i++)
		counts[set->v[i].node - p->nodes]++;
	for (size_t i = 0; i < p->count; i++)
		if (counts[i])
			hosts[host_count++] = i;
	if (!host_count) {
		fputs("xfile: no authorized items available\n", stderr);
		return 5;
	}
	if (host_count > 1) {
		fputs("XFile sources with authorized items:\n", stderr);
		for (size_t i = 0; i < host_count; i++) {
			const struct xp_node *node = p->nodes + hosts[i];
			char hex[65];
			xp_hex(node->pub, 32, hex);
			fprintf(stderr, "%zu  %s  %s  (%zu items)\n",
				i + 1, node->alias, hex, counts[hosts[i]]);
		}
		fputs("Select source number (Enter to cancel): ", stderr);
		rc = menu_line(line, sizeof(line));
		if (rc <= 0)
			return rc < 0 ? 8 : 0;
		if (menu_number(line, host_count, &selected_host))
			return 8;
	}
	selected_host = hosts[selected_host];
	items = calloc(counts[selected_host], sizeof(*items));
	if (!items)
		return 7;
	for (size_t i = 0; i < set->n; i++)
		if (set->v[i].node == p->nodes + selected_host)
			items[n++] = set->v + i;
	QSORT(items, n, path_order);
	fprintf(stderr, "Items from %s:\n", p->nodes[selected_host].alias);
	for (size_t i = 0; i < n; i++) {
		fprintf(stderr, "%zu  %s  ", i + 1,
			items[i]->kind == 'f' ? "file" : "directory");
		menu_text(items[i]->path);
		fprintf(stderr, "  (%" PRIu64 " bytes)\n", items[i]->bytes);
	}
	fputs("Select item number or 'all' for directories (Enter to cancel): ", stderr);
	rc = menu_line(line, sizeof(line));
	if (rc <= 0) {
		rc = rc < 0 ? 8 : 0;
		goto out;
	}
	if (!strcmp(line, "all")) {
		/* Keep the historical directory-only scope of "all". */
		limit = 0;
		for (size_t i = 0; i < n; i++)
			if (items[i]->kind == 'd')
				items[limit++] = items[i];
		if (!limit) {
			fputs("xfile: select a file by number\n", stderr);
			rc = 8;
			goto out;
		}
		n = limit;
	} else {
		if (menu_number(line, n, &first)) {
			rc = 8;
			goto out;
		}
		limit = first + 1;
	}
	for (size_t i = first; i < limit; i++) {
		if ((i && !strcmp(items[i - 1]->path, items[i]->path)) ||
		    (i + 1 < n && !strcmp(items[i + 1]->path, items[i]->path))) {
			rc = 8;
			goto out;
		}
		if (items[i]->bytes > UINT64_MAX - total) {
			rc = 8;
			goto out;
		}
		total += items[i]->bytes;
	}
	fprintf(stderr, "Receive %zu item%s (%" PRIu64 " bytes) from %s? [y/N] ",
		limit - first, limit - first == 1 ? "" : "s", total, p->nodes[selected_host].alias);
	rc = menu_line(line, sizeof(line));
	if (rc != 1 || (strcmp(line, "y") && strcmp(line, "yes"))) {
		rc = rc < 0 ? 8 : 0;
		goto out;
	}
	for (size_t i = first; i < limit; i++) {
		rc = get_offer(ctx, p, items[i], sk, sealed);
		if (rc) {
			fprintf(stderr, "xfile: stopped after %zu/%zu items at ", i - first, limit - first);
			menu_text(items[i]->path);
			fputc('\n', stderr);
			break;
		}
	}
out:
	free(items);
	return rc;
}
struct forgotten_id {
	unsigned char owner[32], share[16], version[16];
	uint64_t epoch;
};
struct known_state {
	const struct offers *set;
	const struct xp_profile *profile;
	const unsigned char *status;
	const char *dir, *file;
	struct forgotten_id *forget;
	size_t n, cap, local_count;
	struct xv_item local;
	int missing, exact;
};
static int check_sub(const struct xv_item *item, void *opaque)
{
	struct known_state *k = opaque;
	struct offer o = { 0 };
	size_t j;
	unsigned char state = 0;
	if (!item->received)
		return 0;
	for (j = 0; j < k->profile->count; j++)
		if (!memcmp(k->profile->nodes[j].pub, item->owner, 32))
			state = k->status[j];
	if (!state)
		return 0;
	o.path = (char *)item->path;
	o.kind = item->kind;
	if (!matches(&o, k->dir, k->file))
		return 0;
	if (state == 2) {
		if (k->file || k->dir) {
			int exact = k->dir && !strcmp(k->dir, item->path);
			if (exact && !k->exact) {
				k->local_count = 0;
				k->exact = 1;
			}
			if (exact || !k->exact) {
				k->local = *item;
				k->local_count++;
			}
		}
	} else {
		int current = 0;
		/* Only a complete list from the ACTUAL owner can retire a
		 * previous grant. A response from a deputy has no such power. */
		for (j = 0; j < k->set->n; j++) {
			const struct offer *remote = k->set->v + j;
			if (!memcmp(item->owner, remote->node->pub, 32) &&
			    !memcmp(remote->owner, item->owner, 32) && !memcmp(item->share, remote->share, 16) &&
			    !memcmp(item->version, remote->version, 16) && remote->epoch == item->epoch) {
				current = 1;
				break;
			}
		}
		if (!current) {
			int superseded = 0;
			for (j = 0; j < k->set->n; j++) {
				const struct offer *remote = k->set->v + j;
				if (!memcmp(item->owner, remote->node->pub, 32) &&
				    !memcmp(remote->owner, item->owner, 32) && !memcmp(item->share, remote->share, 16)) {
					superseded = 1;
					break;
				}
			}
			/* Keep the old baseline for three-way conflict detection
			 * while the owner is still publishing a newer version. */
			if (!superseded) {
				struct forgotten_id *id;
				if (k->n == k->cap) {
					size_t cap = k->cap ? k->cap * 2 : 16;
					if (cap > 200000)
						return 7;
					id = realloc(k->forget, cap * sizeof(*id));
					if (!id)
						return 7;
					k->forget = id;
					k->cap = cap;
				}
				id = k->forget + k->n++;
				memcpy(id->owner, item->owner, 32);
				memcpy(id->share, item->share, 16);
				memcpy(id->version, item->version, 16);
				id->epoch = item->epoch;
			}
		}
	}
	for (j = 0; j < k->set->n; j++)
		if (!memcmp(item->share, k->set->v[j].share, 16) &&
		    !memcmp(item->owner, k->set->v[j].owner, 32))
			return 0;
	k->missing = 1;
	return 0;
}
static int fetch(const struct xv_stream *ctx, const char *host, const char *dir, const char *file,
		 int list_only, int json, int sealed, int interactive, const char *turn)
{
	struct xp_profile p;
	struct offers set = { 0 };
	unsigned char status[XP_MAX_PEERS] = { 0 };
	struct known_state known = { .set = &set, .profile = &p, .status = status, .dir = dir, .file = file };
	struct xp_device_key *sk;
	unsigned counts[XP_MAX_PEERS] = { 0 };
	size_t matches_count = 0;
	int rc = xp_load_profile(&p), network_error = 0, attempted = 0, source = -1, exact = 0;
	if (rc || !ctx || !xvs_matches_root(ctx, p.root))
		return 4;
	if ((dir && file) || (dir && !xfile_path_ok(dir)) || (file && !xfile_path_ok(file)))
		return 2;
	if (xp_device_open(&sk))
		return 4;
	if (strcmp(turn, "off"))
		p.turn = turn;
	else
		xp_lan_resolve(&p, sk);
	if (host) {
		unsigned candidates = 0;
		for (size_t i = 0; i < p.count; i++)
			if (match_host(p.nodes + i, host))
				candidates++;
		if (candidates > 1) {
			rc = 8;
			goto out;
		}
	}
	for (size_t i = 0; i < p.count; i++) {
		if (!match_host(p.nodes + i, host))
			continue;
		attempted++;
		rc = query_list(&set, &p, p.nodes + i, sk);
		if (rc == LIST_REFUSED) {
			if (interactive) {
				/* This owner explicitly refused a listing; existing local
				 * grants may no longer be used as an offline fallback. */
				status[i] = 1;
				continue;
			}
			rc = 5;
			goto out;
		}
		status[i] = rc == 5 ? 2 : !rc;
		if (rc) {
			if (!interactive || !network_error || rc != 5)
				network_error = rc;
			if (rc != 5 && !(interactive && rc == 6))
				goto out;
		}
	}
	if (host && !attempted) {
		rc = 5;
		goto out;
	}
	rc = xvs_list(ctx, NULL, check_sub, &known);
	for (size_t i = 0; !rc && i < known.n; i++) {
		struct forgotten_id *id = known.forget + i;
		rc = xvs_forget(ctx, id->owner, id->share, id->version, id->epoch);
	}
	if (rc)
		goto out;
	if (list_only) {
		if (json)
			putchar('[');
		for (size_t j = 0; j < set.n; j++) {
			const struct offer *o = set.v + j;
			if (json) {
				if (j)
					putchar(',');
				fputs("{\"host\":", stdout);
				json_string(o->node->alias);
				fputs(",\"path\":", stdout);
				json_string(o->path);
				printf(",\"kind\":\"%c\",\"bytes\":%" PRIu64 "}", o->kind, o->bytes);
			} else
				printf("%s\t%c\t%s\n", o->node->alias, o->kind, o->path);
		}
		if (json)
			puts("]");
		if (network_error && !set.n)
			rc = network_error;
		goto out;
	}
	if (interactive) {
		rc = !set.n && network_error ? network_error :
			pick_items(ctx, &p, &set, sk, sealed);
		goto out;
	}
	if (!host && !dir && !file && known.missing) {
		rc = 5;
		goto out;
	}
	for (size_t i = 0; i < set.n; i++)
		if (dir && set.v[i].kind == 'd' && !strcmp(set.v[i].path, dir))
			exact = 1;
	for (size_t j = 0; j < set.n; j++) {
		struct offer *o = set.v + j;
		if (matches(o, dir, file) && (!exact || !strcmp(o->path, dir))) {
			counts[o->node - p.nodes]++;
			matches_count++;
		}
	}
	if (!matches_count) {
		if ((dir || file) && known.local_count) {
			if (known.local_count != 1)
				rc = 8;
			else {
				rc = xvs_restore_mode(ctx, &known.local);
				if (!rc)
					fputs("xfile: used the previously authorized local cache (owner offline)\n", stderr);
			}
		} else
			rc = (dir || file || host || network_error) ? 5 : 0;
		goto out;
	}
	source = choose(&p, counts);
	if (source < 0 || ((dir || file) && counts[source] > 1)) {
		rc = 8;
		goto out;
	}
	for (size_t j = 0; j < set.n; j++) {
		struct offer *o = set.v + j;
		if (o->node == p.nodes + source && matches(o, dir, file) && (!exact || !strcmp(o->path, dir))) {
			rc = get_offer(ctx, &p, o, sk, sealed);
			if (rc)
				goto out;
		}
	}
out:
	for (size_t i = 0; i < set.n; i++)
		free(set.v[i].path);
	free(known.forget);
	free(set.v);
	xp_device_close(sk);
	return rc;
}

int xp_fetch(const struct xv_stream *ctx, const char *host, const char *dir, const char *file,
	     int list_only, int json, int sealed, const char *turn)
{
	return fetch(ctx, host, dir, file, list_only, json, sealed, 0, turn);
}

int xp_pick_fetch(const struct xv_stream *ctx, const char *host, int sealed, const char *turn)
{
	if (!isatty(STDIN_FILENO) || !isatty(STDERR_FILENO))
		return 8;
	return fetch(ctx, host, NULL, NULL, 0, 0, sealed, 1, turn);
}

/* Sort on the same component comparison the vault uses for portability.
 * A directory and any of its descendants sort contiguously. */
static int link_path_order(const void *left, const void *right)
{
	const struct offer *const *a = left, *const *b = right;
	return xfu_cmp_path((*a)->path, (*b)->path);
}

struct link_selection {
	struct offer **dirs;
	size_t nr;
};

static int link_select(struct xp_profile *p, const struct offers *offers, const char *dir,
		       const char *file, int all, int metadata, struct link_selection *result)
{
	struct offer **dirs;
	size_t hosts[XP_MAX_PEERS], counts[XP_MAX_PEERS] = { 0 };
	size_t nhost = 0, n = 0, target = XP_MAX_PEERS, idx;
	char line[48];
	int rc = 0, selection, exact = 0;
	for (size_t i = 0; dir && i < offers->n; i++)
		if (offers->v[i].kind == 'd' && !strcmp(dir, offers->v[i].path))
			exact = 1;
	for (size_t i = 0; i < offers->n; i++) {
		struct offer *o = &offers->v[i];
		if ((o->kind != 'd' && o->kind != 'f') || memcmp(o->owner, o->node->pub, 32))
			return 6;
		if (matches(o, dir, file) && (!exact || !strcmp(dir, o->path)))
			counts[o->node - p->nodes]++;
	}
	for (size_t i = 0; i < p->count; i++)
		if (counts[i])
			hosts[nhost++] = i;
	if (!nhost)
		return 5;
	if ((dir || file) && (nhost > 1 || counts[hosts[0]] != 1))
		return 8;
	if (!all && !dir && !file &&
	    (!isatty(STDIN_FILENO) || !isatty(STDERR_FILENO) || !git_env_bool("GIT_TERMINAL_PROMPT", 1)))
		return 8;
	if (nhost == 1)
		target = hosts[0];
	else if (!all) {
		char hex[65];
		fputs("XFile sources:\n", stderr);
		for (size_t i = 0; i < nhost; i++) {
			const struct xp_node *node = &p->nodes[hosts[i]];
			xp_hex(node->pub, 32, hex);
			fprintf(stderr, "%zu  %s  %s  (%zu items)\n",
				i + 1, node->alias, hex, counts[hosts[i]]);
		}
		fputs("Select source number or 'all' (Enter to cancel): ", stderr);
		selection = menu_line(line, sizeof(line));
		if (selection <= 0)
			return selection ? 8 : 0;
		if (!strcmp(line, "all"))
			all = 1;
		else if (menu_number(line, nhost, &idx))
			return 8;
		else
			target = hosts[idx];
	}
	dirs = calloc(offers->n, sizeof(*dirs));
	if (!dirs)
		return 7;
	for (size_t i = 0; i < offers->n; i++) {
		struct offer *o = &offers->v[i];
		if ((target == XP_MAX_PEERS || o->node == &p->nodes[target]) &&
		    matches(o, dir, file) && (!exact || !strcmp(o->path, dir)))
			dirs[n++] = o;
	}
	QSORT(dirs, n, link_path_order);
	if (!dir && !file && !all) {
		int any_file = dirs[0]->kind == 'f';
		fprintf(stderr, "%s from %s:\n", any_file ? "Files" : "Directories",
			p->nodes[target].alias);
		for (size_t i = 0; i < n; i++) {
			fprintf(stderr, "%zu  ", i + 1);
			menu_text(dirs[i]->path);
			if (metadata)
				fputc('\n', stderr);
			else
				fprintf(stderr, "  (%" PRIu64 " bytes)\n", dirs[i]->bytes);
		}
		fprintf(stderr, "Select %s number or 'all' (Enter to cancel): ",
			any_file ? "file" : "directory");
		selection = menu_line(line, sizeof(line));
		if (selection <= 0) {
			rc = selection ? 8 : 0;
			goto done;
		}
		if (strcmp(line, "all")) {
			if (menu_number(line, n, &idx)) {
				rc = 8;
				goto done;
			}
			dirs[0] = dirs[idx];
			n = 1;
		}
	}
	for (size_t i = 1; i < n; i++)
		if (xfu_overlap(dirs[i - 1]->path, dirs[i]->path)) {
			fputs("xfile: overlapping destination paths: ", stderr);
			menu_text(dirs[i - 1]->path);
			fputs(" / ", stderr);
			menu_text(dirs[i]->path);
			fputc('\n', stderr);
			rc = 8;
			goto done;
		}
	result->dirs = dirs;
	result->nr = n;
	return 0;
done:
	free(dirs);
	return rc;
}

static int fetch_link_selection(const struct xv_stream *ctx, struct xp_profile *profile,
				const struct link_selection *picked, const struct xp_device_key *sk,
				int sealed)
{
	for (size_t i = 0; i < picked->nr; i++) {
		const struct offer *o = picked->dirs[i];
		int rc = get_offer(ctx, profile, o, sk, sealed);
		if (rc) {
			fprintf(stderr, "xfile: stopped after %zu/%zu items at ", i, picked->nr);
			menu_text(o->path);
			fputc('\n', stderr);
			return rc;
		}
	}
	return 0;
}

static int link_host_matches(const struct xh_node *node, const char *host, int git_routes)
{
	if (!host || !strcmp(host, node->name))
		return 1;
	/* An address is only a selector over the authenticated catalog. */
	return git_routes && ((node->local[0] && equal_ip(node->local, host)) ||
			      (node->address[0] && equal_ip(node->address, host)));
}

/* Only an authenticated grant opens a catalog. Borrow its validated paths
 * for the picker; the live, pinned Noise session supplies content identity,
 * integrity metadata and current authorization after selection. */
static int catalog_pick(struct xp_profile *p, const char *host, const char *dir,
			const char *file, int all, struct offers *catalog, struct link_selection *selection)
{
	size_t nr = 0;
	for (size_t i = 0; i < p->count; i++) {
		const struct xh_node *n = &p->linked_nodes[i];
		if (n->nr_paths > XV_PAIR_MAX || (n->nr_paths && !n->paths))
			return 6;
		nr += n->nr_paths;
	}
	catalog->v = calloc(nr ? nr : 1, sizeof(*catalog->v));
	if (!catalog->v)
		return 7;
	for (size_t i = 0; i < p->count; i++) {
		const struct xh_node *n = &p->linked_nodes[i];
		if (!link_host_matches(n, host, 1))
			continue;
		for (size_t j = 0; j < n->nr_paths; j++) {
			struct offer *o = &catalog->v[catalog->n++];
			o->kind = n->single_file ? 'f' : 'd';
			o->path = n->paths[j];
			o->node = &p->nodes[i];
			memcpy(o->owner, n->pub, 32);
		}
	}
	return link_select(p, catalog, dir, file, all, 1, selection);
}

static int source_path_cmp(const void *left, const void *right)
{
	const struct offer *a = left, *b = right;
	if (a->node != b->node)
		return a->node < b->node ? -1 : 1;
	return strcmp(a->path, b->path);
}

/* Resolve every advertised selection against live inventory before the
 * first destination is written. Missing/duplicated selections fail closed. */
static int resolve_selection(struct link_selection *picked, struct offers *live)
{
	for (size_t i = 0; i < live->n; i++)
		if ((live->v[i].kind != 'd' && live->v[i].kind != 'f') ||
		    memcmp(live->v[i].owner, live->v[i].node->pub, 32))
			return 6;
	if (!live->n)
		return 5;
	QSORT(live->v, live->n, source_path_cmp);
	for (size_t i = 1; i < live->n; i++)
		if (!source_path_cmp(&live->v[i - 1], &live->v[i]))
			return 6;
	for (size_t i = 0; i < picked->nr; i++) {
		struct offer *found = bsearch(picked->dirs[i], live->v, live->n,
					      sizeof(*live->v), source_path_cmp);
		if (!found || picked->dirs[i]->kind != found->kind)
			return 5;
		picked->dirs[i] = found;
	}
	return 0;
}

int xp_link_clone(const struct xv_stream *ctx, const struct xh_config *cfg, const struct xh_node *nodes,
		  size_t count, const char *host, const char *dir, const char *file, int all, int sealed)
{
	struct xp_profile p = { .link = cfg, .linked_nodes = nodes };
	struct offers offers = { 0 }, catalog = { 0 };
	struct link_selection selected = { 0 };
	unsigned char needed[XP_MAX_PEERS] = { 0 };
	struct xp_device_key *secret;
	size_t matched = 0;
	int rc = 0;
	if (count > XP_MAX_PEERS || (dir && (!xfile_path_ok(dir) || all)) ||
	    (file && (!cfg->git_routes || !xfile_path_ok(file) || dir || all)))
		return 2;
	if (!count)
		return 5;
	if (xp_device_open(&secret))
		return 4;
	memcpy(p.workspace, cfg->workspace, sizeof(p.workspace));
	p.count = count;
	for (size_t i = 0; i < count; i++) {
		const struct xh_node *src = &nodes[i];
		struct xp_node *peer = &p.nodes[i];
		memcpy(peer->alias, src->name, sizeof(peer->alias));
		memcpy(peer->pub, src->pub, sizeof(peer->pub));
		if (link_host_matches(src, host, cfg->git_routes))
			matched++;
	}
	if (!matched || (host && matched > 1)) {
		rc = matched ? 8 : 5;
		goto done;
	}
	if (cfg->git_routes) {
		rc = catalog_pick(&p, host, dir, file, all, &catalog, &selected);
		if (rc || !selected.nr)
			goto done;
		for (size_t i = 0; i < selected.nr; i++)
			needed[selected.dirs[i]->node - p.nodes] = 1;
	}
	for (size_t i = 0; i < count; i++) {
		int legacy = 0;
		if (cfg->git_routes && !needed[i])
			continue;
		if (!link_host_matches(&nodes[i], host, cfg->git_routes))
			continue;
		rc = query_list_mode(1, &legacy, &offers, &p, &p.nodes[i], secret);
		if (rc == LIST_REFUSED)
			rc = 5;
		if (rc) {
			fprintf(stderr, "xfile: %s inventory unavailable (%d)\n", nodes[i].name, rc);
			/* A selection of all sources must never silently omit a host
			 * that was present in the discovery snapshot. */
			goto done;
		}
	}
	if (cfg->git_routes)
		rc = resolve_selection(&selected, &offers);
	else
		rc = link_select(&p, &offers, dir, file, all, 0, &selected);
	if (!rc)
		rc = fetch_link_selection(ctx, &p, &selected, secret, sealed);
done:
	free(selected.dirs);
	free(catalog.v);
	for (size_t i = 0; i < offers.n; i++)
		free(offers.v[i].path);
	free(offers.v);
	xp_device_close(secret);
	return rc;
}
