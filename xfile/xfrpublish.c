/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "xfbulletin.h"
#include "xfrpublish.h"
#ifndef NO_PTHREADS
#include <pthread.h>

struct publisher {
	const struct xv_ctx *ctx;
	struct xh_config cfg;
	const struct xv_item *items;
	const char *name;
	size_t nr, next_key;
	uint64_t issued;
	int listener, life[2], state_fd;
	FILE *granted;
	pid_t direct, reverse[XP_MAX_PEERS];
	unsigned char peers[XP_MAX_PEERS][32];
	unsigned char secret[32];
};
static volatile sig_atomic_t stopping;

static void stop_service(int sig UNUSED)
{
	stopping = 1;
}

/* The supervisor publishes the current lease before the admitted device keys
 * in this anonymous local file. Workers check it even if origin I/O stalls. */
static int update_lease(struct publisher *p, uint64_t issued)
{
	ssize_t n;
	do {
		n = pwrite(fileno(p->granted), &issued, sizeof(issued), 0);
	} while (n < 0 && errno == EINTR);
	if (n != sizeof(issued))
		return 7;
	p->issued = issued;
	return 0;
}

/* A worker can be blocked on a remote TCP peer when its supervisor dies.
 * Only the supervisor holds the write end. EOF releases sockets and locks
 * even on SIGKILL, without trusting a PID saved by a previous process. */
static void *watch_supervisor(void *arg)
{
	char byte;
	uint64_t issued;
	struct publisher *p = arg;
	struct pollfd pipefd = { .fd = p->life[0], .events = POLLIN };
	while (pread(p->state_fd, &byte, 1, 0) == 1 && byte == 'R' &&
	       pread(fileno(p->granted), &issued, sizeof(issued), 0) == sizeof(issued) &&
	       !xb_lease_expired(issued)) {
		int rc = poll(&pipefd, 1, 200);
		if (rc > 0 || (rc < 0 && errno != EINTR))
			break;
	}
	_exit(0);
}

static void worker_init(struct publisher *p)
{
	pthread_t guard;
	signal(SIGTERM, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	close(p->life[1]);
	if (pthread_create(&guard, NULL, watch_supervisor, p))
		_exit(7);
	pthread_detach(guard);
}

static int allowed_key(void *data, const unsigned char peer[32])
{
	struct publisher *p = data;
	unsigned char entry[32];
	int fd = fileno(p->granted);
	for (off_t pos = 0; pos < XP_MAX_PEERS * 32; pos += 32) {
		if (pread(fd, entry, 32, (off_t)sizeof(p->issued) + pos) != 32)
			break;
		if (!memcmp(entry, peer, 32))
			return 1;
	}
	return 0;
}

static void reap_worker(pid_t *pid, int terminate)
{
	pid_t result;
	if (*pid <= 0)
		return;
	do {
		result = waitpid(*pid, NULL, WNOHANG);
	} while (result < 0 && errno == EINTR);
	if (result != 0) {
		*pid = 0;
		return;
	}
	if (!terminate)
		return;
	kill(*pid, SIGTERM);
	/* A newly forked worker can still inherit the supervisor's TERM
	 * handler. Give it a short grace period, then guarantee its removal. */
	for (unsigned int i = 0; i < 50; i++) {
		do {
			result = waitpid(*pid, NULL, WNOHANG);
		} while (result < 0 && errno == EINTR);
		if (result != 0) {
			*pid = 0;
			return;
		}
		sleep_millisec(10);
	}
	kill(*pid, SIGKILL);
	while (waitpid(*pid, NULL, 0) < 0 && errno == EINTR)
		;
	*pid = 0;
}

static void reverse_worker(const struct xg_route *route, const unsigned char peer[32],
			   const unsigned char challenge[16], void *data)
{
	struct publisher *p = data;
	size_t slot = XP_MAX_PEERS;
	pid_t pid;
	if (xb_lease_expired(p->issued))
		return;
	/* The proof of group membership also pins the Noise identity to a
	 * previously admitted requester. A leaked group token alone is insufficient. */
	if (!allowed_key(p, peer)) {
		ssize_t n;
		do {
			n = pwrite(fileno(p->granted), peer, 32,
				   (off_t)sizeof(p->issued) + (off_t)p->next_key * 32);
		} while (n < 0 && errno == EINTR);
		if (n != 32)
			return;
		p->next_key = (p->next_key + 1) % XP_MAX_PEERS;
	}
	for (size_t i = 0; i < XP_MAX_PEERS; i++) {
		reap_worker(&p->reverse[i], 0);
		if (p->reverse[i] && !memcmp(p->peers[i], peer, 32)) {
			reap_worker(&p->reverse[i], 1);
			slot = i;
			break;
		}
		if (!p->reverse[i] && slot == XP_MAX_PEERS)
			slot = i;
	}
	if (slot == XP_MAX_PEERS)
		return;
	pid = fork();
	if (pid == 0) {
		int rc;
		worker_init(p);
		close(p->listener);
		rc = xn_reverse_serve(p->ctx, &p->cfg, p->items, p->nr, route, peer,
				      challenge, (uint64_t)time(NULL) + 180, p->secret);
		xf_wipe(p->secret, sizeof(p->secret));
		_exit(rc);
	}
	if (pid > 0) {
		p->reverse[slot] = pid;
		memcpy(p->peers[slot], peer, 32);
	}
}

static int start_direct(struct publisher *p, int ack)
{
	int ready[2], rc = 7;
	int64_t deadline;
	if (pipe(ready))
		return 7;
	if (fcntl(ready[0], F_SETFD, FD_CLOEXEC) || fcntl(ready[1], F_SETFD, FD_CLOEXEC)) {
		close(ready[0]);
		close(ready[1]);
		return 7;
	}
	p->direct = fork();
	if (p->direct == 0) {
		close(ready[0]);
		if (ack >= 0)
			close(ack);
		worker_init(p);
		rc = xn_serve(p->ctx, &p->cfg, p->items, p->nr, p->listener,
			      p->secret, ready[1], allowed_key, p);
		xf_wipe(p->secret, sizeof(p->secret));
		_exit(rc);
	}
	close(ready[1]);
	deadline = xp_monotonic_ms() + 10000;
	while (p->direct > 0 && !stopping) {
		struct pollfd pollfd = { .fd = ready[0], .events = POLLIN };
		int64_t now = xp_monotonic_ms();
		int available;
		char state;
		if (now < 0 || now >= deadline)
			break;
		available = poll(&pollfd, 1, (int)(deadline - now));
		if (available < 0 && errno == EINTR)
			continue;
		if (available > 0 && (pollfd.revents & POLLIN) &&
		    read_in_full(ready[0], &state, 1) == 1 && state == 'R')
			rc = 0;
		break;
	}
	close(ready[0]);
	if (rc) {
		error("XFile data worker failed to initialize; publication was not activated");
		reap_worker(&p->direct, 1);
	}
	return rc;
}

static void stop_workers(struct publisher *p)
{
	reap_worker(&p->direct, 1);
	for (size_t i = 0; i < XP_MAX_PEERS; i++)
		reap_worker(&p->reverse[i], 1);
}

static int check_catalog(void *data)
{
	struct publisher *p = data;
	return xv_check_publication(p->ctx, p->items, p->nr);
}

static int reconnect(struct publisher *p, struct xb_owner *owner)
{
	struct xg_route route;
	int fd, rc = check_catalog(p);
	if (rc) {
		if (rc == 3)
			error("XFile link stopped: the previously authorized %s selection changed while offline",
			      p->nr == 1 && p->items[0].kind == 'f' ? "file" : "directory");
		return rc;
	}
	fd = xn_open(&route, p->cfg.stun[0] ? p->cfg.stun : NULL);
	if (fd < 0)
		return 5;
	rc = xb_reconnect(owner, &p->cfg, p->name, p->items, p->nr, &route);
	if (rc)
		close(fd);
	else
		p->listener = fd;
	return rc;
}

static int serve(struct publisher *p, struct xb_owner *owner, int state_fd, int ack,
		 int (*on_ready)(void *), void *data)
{
	char state;
	unsigned int interval = 1;
	int rc, paused = 0;
	struct sigaction action = { 0 }, oldterm, oldint;
	stopping = 0;
	action.sa_handler = stop_service;
	sigemptyset(&action.sa_mask);
	sigaction(SIGTERM, &action, &oldterm);
	sigaction(SIGINT, &action, &oldint);
	rc = update_lease(p, xb_renewed(owner));
	if (!rc)
		rc = start_direct(p, ack);
	/* The encrypted offer and worker are ready. Persist the new default
	 * before granting any requester access or reporting successful startup. */
	if (!rc && (stopping || pread(state_fd, &state, 1, 0) != 1 || state != 'R'))
		rc = 7;
	if (!rc && on_ready)
		rc = on_ready(data);
	if (!rc && ack < 0)
		fprintf(stderr, "XFile link active for %s (%zu %s).\n", p->name, p->nr,
			p->nr == 1 && p->items[0].kind == 'f' ? "file" : "directories");
	if (ack >= 0) {
		if (!rc && write_in_full(ack, "R", 1) != 1)
			rc = 7;
		close(ack);
	}
	while (!rc && !stopping && pread(state_fd, &state, 1, 0) == 1 && state == 'R') {
		int status;
		if (!paused && xb_lease_expired(p->issued)) {
			stop_workers(p);
			close(p->listener);
			p->listener = -1;
			if (ftruncate(fileno(p->granted), 0)) {
				rc = 7;
				break;
			}
			p->next_key = 0;
			paused = 1;
			fputs("XFile offer expired; pausing transfers until the origin can renew this publication.\n", stderr);
		}
		if (paused) {
			status = reconnect(p, owner);
			if (!status) {
				if (stopping || pread(state_fd, &state, 1, 0) != 1 || state != 'R')
					break;
				rc = update_lease(p, xb_renewed(owner));
				if (!rc)
					rc = start_direct(p, -1);
				if (rc)
					break;
				paused = 0;
				fputs("XFile publication renewed; accepting fresh device requests.\n", stderr);
			}
		} else {
			reap_worker(&p->direct, 0);
			if (!p->direct) {
				if (xb_lease_expired(p->issued))
					continue;
				error("XFile data worker exited; withdrawing this publication");
				rc = 7;
				break;
			}
			status = xb_tick(owner, check_catalog, reverse_worker, p);
		}
		if (status == 3) {
			rc = status;
			break;
		}
		if (!paused) {
			/* A renewal can itself stall past the old lease. Rotate all
			 * grants on the next iteration before re-enabling transfers. */
			if (xb_lease_expired(p->issued))
				continue;
			if (p->issued != xb_renewed(owner)) {
				rc = update_lease(p, xb_renewed(owner));
				if (rc)
					break;
			}
		}
		interval = status ? (interval < 15 ? interval * 2 : 30) : 2;
		for (unsigned int i = 0; i < interval * 5 && !stopping; i++) {
			if (pread(state_fd, &state, 1, 0) != 1 || state != 'R')
				break;
			sleep_millisec(200);
		}
	}
	close(p->life[1]);
	stop_workers(p);
	xb_stop(owner);
	sigaction(SIGINT, &oldint, NULL);
	sigaction(SIGTERM, &oldterm, NULL);
	return rc;
}
#endif

int xg_publish_service(const struct xv_ctx *ctx, const struct xh_config *cfg,
		       const char *name, const struct xv_item *items, size_t nr,
		       int state_fd, int foreground, int (*on_ready)(void *), void *data)
{
#ifndef NO_PTHREADS
	struct publisher p = { .ctx = ctx, .cfg = *cfg, .items = items, .nr = nr, .name = name };
	struct xg_remote remote = { .root = cfg->git_root, .url = cfg->git_origin };
	struct xb_owner *owner = NULL;
	struct xg_route route;
	int rc;
	p.state_fd = state_fd;
	/* Unlock in the original process. macOS Security/CoreFoundation APIs
	 * must not be called from the forked supervisor or its data workers. */
	if (xp_load_secret(p.secret)) {
		xf_wipe(p.secret, sizeof(p.secret));
		return 4;
	}
	if (pipe(p.life)) {
		xf_wipe(p.secret, sizeof(p.secret));
		return 7;
	}
	p.granted = tmpfile();
	if (!p.granted || fcntl(fileno(p.granted), F_SETFD, FD_CLOEXEC) ||
	    fcntl(p.life[1], F_SETFD, FD_CLOEXEC) || fcntl(p.life[0], F_SETFD, FD_CLOEXEC)) {
		rc = 7;
		goto done;
	}
	p.listener = xn_open(&route, cfg->stun[0] ? cfg->stun : NULL);
	if (p.listener < 0) {
		rc = 5;
		goto done;
	}
	if (route.wan[0])
		fprintf(stderr, "XFile STUN observed %s; TCP reachability will be tested by the peer.\n", route.wan);
	else if (!strcmp(cfg->stun, "off"))
		fputs("XFile public address discovery is disabled.\n", stderr);
	else
		fputs("XFile has no STUN response; local and reverse routes remain available.\n", stderr);
	rc = xb_start(&owner, &remote, &p.cfg, name, items, nr, &route, cfg->allowed,
		      cfg->nr_allowed);
	if (rc) {
		error("unable to publish the encrypted XFile offer; check origin write access and XFile ref policy");
	} else if (foreground) {
		rc = serve(&p, owner, state_fd, -1, on_ready, data);
		p.life[1] = -1;
	} else {
		int ack[2];
		pid_t child;
		fflush(NULL);
		if (pipe(ack)) {
			rc = 7;
			xb_stop(owner);
		} else {
			child = fork();
			if (!child) {
				close(ack[0]);
				if (setsid() < 0 || !freopen("/dev/null", "r", stdin) ||
				    !freopen("/dev/null", "w", stdout) || !freopen("/dev/null", "w", stderr))
					_exit(7);
				rc = serve(&p, owner, state_fd, ack[1], on_ready, data);
				xf_wipe(p.secret, sizeof(p.secret));
				_exit(rc);
			}
			close(ack[1]);
			if (child < 0) {
				xb_stop(owner);
				rc = 7;
			} else {
				char ready;
				rc = read_in_full(ack[0], &ready, 1) == 1 && ready == 'R' ? 0 : 7;
				if (rc) {
					/* A failed child closes its ready pipe before cleaning up
					 * its offer and service lock. A caller may retry immediately. */
					while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
						;
					xb_stop(owner);
					error("XFile publisher did not become ready; retry git xfile link --foreground for diagnostics");
				} else {
					xb_forget(owner);
				}
			}
			close(ack[0]);
		}
	}
	if (!rc && !foreground)
		printf("Linked %s via origin (%zu %s); git xfile link --stop takes it offline.\n", name, nr,
		       nr == 1 && items[0].kind == 'f' ? "file" : "directories");
	if (p.listener >= 0)
		close(p.listener);
done:
	close(p.life[0]);
	if (p.granted)
		fclose(p.granted);
	if (p.life[1] >= 0)
		close(p.life[1]);
	xf_wipe(&p.cfg, sizeof(p.cfg));
	xf_wipe(p.secret, sizeof(p.secret));
	return rc;
#else
	return error("XFile Git rendezvous requires POSIX threads");
#endif
}
