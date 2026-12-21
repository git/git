/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "xfile/vault/stream.h"
#include "xfile/identity/device-key.h"
#include "xfile/transport/xfbulletin.h"
#include "xfile/transport/xfrpublish.h"
#ifndef NO_PTHREADS
#include <pthread.h>

struct publisher {
	const struct xv_stream *ctx;
	struct xh_config cfg;
	const struct xv_item *items;
	const char *name;
	size_t nr, next_key;
	uint64_t issued;
	int listener, life[2], state_fd, background;
	FILE *granted;
	pid_t direct, reverse[XP_MAX_PEERS];
	unsigned char peers[XP_MAX_PEERS][32];
	struct xp_device_key *secret;
};
static volatile sig_atomic_t stopping;

static void stop_service(int sig UNUSED)
{
	stopping = 1;
}

/* A signal must not look like a user stop or a damaged lease. */
static ssize_t read_state(int fd, void *buf, size_t size, off_t pos)
{
	ssize_t n;
	do {
		n = pread(fd, buf, size, pos);
	} while (n < 0 && errno == EINTR);
	return n;
}

static int quiet_stderr(void)
{
	int saved_errno, fd = open("/dev/null", O_WRONLY);
	if (fd < 0)
		return -1;
	if (dup2(fd, STDERR_FILENO) < 0) {
		saved_errno = errno;
		close(fd);
		errno = saved_errno;
		return -1;
	}
	if (fd != STDERR_FILENO)
		close(fd);
	return 0;
}

/* The supervisor publishes the current lease before the admitted device keys
 * in this anonymous local file. Workers check it even if origin I/O stalls. */
static int update_lease(struct publisher *p, uint64_t issued)
{
	ssize_t n;
	do {
		n = pwrite(fileno(p->granted), &issued, sizeof(issued), 0);
	} while (n < 0 && errno == EINTR);
	if (n != sizeof(issued)) {
		if (n >= 0)
			errno = EIO;
		error_errno("unable to write XFile publisher lease");
		return 7;
	}
	p->issued = issued;
	return 0;
}

/* A worker can be blocked on a remote TCP peer when its supervisor dies.
 * Only the supervisor holds the write end. EOF releases sockets and locks
 * even on SIGKILL, without trusting a PID saved by a previous process. */
/* 1 means live, 0 an intentional stop/expired lease, -1 a local I/O error.
 * Check synchronously before announcing readiness as well as in the guard. */
static int worker_live(const struct publisher *p)
{
	char byte;
	uint64_t issued;
	ssize_t n = read_state(p->state_fd, &byte, 1, 0);
	if (n != 1) {
		if (n >= 0)
			errno = EIO;
		error_errno("XFile data worker cannot read publisher stop state");
		return -1;
	}
	if (byte != 'R') {
		fputs("XFile data worker stopped: publisher stop state is not active.\n", stderr);
		return 0;
	}
	n = read_state(fileno(p->granted), &issued, sizeof(issued), 0);
	if (n != sizeof(issued)) {
		if (n >= 0)
			errno = EIO;
		error_errno("XFile data worker cannot read publisher lease");
		return -1;
	}
	if (xb_lease_expired(issued)) {
		fputs("XFile data worker stopped: publication lease expired or the clock moved backwards.\n", stderr);
		return 0;
	}
	return 1;
}

static void *watch_supervisor(void *arg)
{
	struct publisher *p = arg;
	struct pollfd pipefd = { .fd = p->life[0], .events = POLLIN };
	int live;
	while ((live = worker_live(p)) > 0) {
		int rc = poll(&pipefd, 1, 200);
		if (rc < 0 && errno != EINTR) {
			error_errno("XFile data worker cannot watch publisher lifetime");
			_exit(7);
		}
		if (rc > 0 && (pipefd.revents & (POLLERR | POLLNVAL))) {
			error("XFile data worker lifetime pipe failed (poll events 0x%x)", pipefd.revents);
			_exit(7);
		}
		if (rc > 0) {
			fputs("XFile data worker stopped: publisher lifetime pipe closed.\n", stderr);
			break;
		}
	}
	_exit(live < 0 ? 7 : 0);
}

static int worker_init(struct publisher *p)
{
	pthread_t guard;
	int rc;
	signal(SIGTERM, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	close(p->life[1]);
	if (worker_live(p) <= 0) {
		error("XFile data worker has no active publisher state or lease at startup");
		return 7;
	}
	rc = pthread_create(&guard, NULL, watch_supervisor, p);
	if (rc) {
		error("unable to start XFile data worker watchdog: %s (error %d)", strerror(rc), rc);
		return 7;
	}
	rc = pthread_detach(guard);
	if (rc) {
		error("unable to detach XFile data worker watchdog: %s (error %d)", strerror(rc), rc);
		return 7;
	}
	return 0;
}

static int allowed_key(void *data, const unsigned char peer[32])
{
	struct publisher *p = data;
	unsigned char entry[32];
	int fd = fileno(p->granted);
	for (off_t pos = 0; pos < XP_MAX_PEERS * 32; pos += 32) {
		if (read_state(fd, entry, 32, (off_t)sizeof(p->issued) + pos) != 32)
			break;
		if (!memcmp(entry, peer, 32))
			return 1;
	}
	return 0;
}

static pid_t wait_child(pid_t pid, int *status, int options)
{
	pid_t result;
	int child_status;
	do {
		result = waitpid(pid, &child_status, options);
	} while (result < 0 && errno == EINTR);
	if (status)
		*status = result > 0 ? child_status : -1;
	return result;
}

static void reap_worker(pid_t *pid, int terminate, int *status)
{
	pid_t result;
	if (status)
		*status = -1;
	if (*pid <= 0)
		return;
	result = wait_child(*pid, status, WNOHANG);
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
		result = wait_child(*pid, status, WNOHANG);
		if (result != 0) {
			*pid = 0;
			return;
		}
		sleep_millisec(10);
	}
	kill(*pid, SIGKILL);
	wait_child(*pid, status, 0);
	*pid = 0;
}

static void worker_exit_error(const char *role, int status)
{
	if (status >= 0 && WIFSIGNALED(status))
		error("XFile %s terminated by signal %d", role, WTERMSIG(status));
	else if (status >= 0 && WIFEXITED(status))
		error("XFile %s exited with status %d", role, WEXITSTATUS(status));
	else
		error("XFile %s exited without a readable wait status", role);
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
		reap_worker(&p->reverse[i], 0, NULL);
		if (p->reverse[i] && !memcmp(p->peers[i], peer, 32)) {
			reap_worker(&p->reverse[i], 1, NULL);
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
		if (worker_init(p))
			_exit(7);
		close(p->listener);
		rc = xn_reverse_serve(p->ctx, &p->cfg, p->items, p->nr, route, peer,
				      challenge, (uint64_t)time(NULL) + 180, p->secret);
		xp_device_close(p->secret);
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
	if (pipe(ready)) {
		error_errno("unable to create XFile data worker readiness pipe");
		return 7;
	}
	if (fcntl(ready[0], F_SETFD, FD_CLOEXEC) || fcntl(ready[1], F_SETFD, FD_CLOEXEC)) {
		error_errno("unable to protect XFile data worker readiness pipe");
		close(ready[0]);
		close(ready[1]);
		return 7;
	}
	p->direct = fork();
	if (p->direct == 0) {
		close(ready[0]);
		if (ack >= 0)
			close(ack);
		if (worker_init(p))
			_exit(7);
		rc = xn_serve(p->ctx, &p->cfg, p->items, p->nr, p->listener,
			      p->secret, ready[1], p->background, allowed_key, p);
		xp_device_close(p->secret);
		_exit(rc);
	}
	if (p->direct < 0)
		error_errno("unable to fork XFile data worker");
	close(ready[1]);
	deadline = xp_monotonic_ms();
	if (deadline < 0) {
		error_errno("unable to read XFile startup clock");
		goto done;
	}
	deadline += 10000;
	while (p->direct > 0 && !stopping) {
		struct pollfd pollfd = { .fd = ready[0], .events = POLLIN };
		int64_t now = xp_monotonic_ms();
		int available;
		char state;
		if (now < 0) {
			error_errno("unable to read XFile startup clock");
			break;
		}
		if (now >= deadline) {
			error("XFile data worker did not become ready within 10 seconds");
			break;
		}
		available = poll(&pollfd, 1, (int)(deadline - now));
		if (available < 0 && errno == EINTR)
			continue;
		if (available < 0)
			error_errno("unable to wait for XFile data worker readiness");
		else if (!available)
			error("XFile data worker did not become ready within 10 seconds");
		else if (pollfd.revents & (POLLERR | POLLNVAL))
			error("XFile data worker readiness pipe failed (poll events 0x%x)", pollfd.revents);
		/* A pipe may report hangup together with its final buffered byte. */
		if (available > 0 && (pollfd.revents & (POLLIN | POLLHUP)) &&
		    read_in_full(ready[0], &state, 1) == 1 && state == 'R')
			rc = 0;
		break;
	}
done:
	close(ready[0]);
	if (rc) {
		int status = -1;
		/* EOF can precede waitpid observing the exit by a scheduling tick.
		 * Preserve a natural exit/signal before terminating a stuck worker. */
		for (unsigned int i = 0; i < 20 && p->direct > 0; i++) {
			reap_worker(&p->direct, 0, &status);
			if (p->direct > 0)
				sleep_millisec(10);
		}
		if (status >= 0)
			worker_exit_error("data worker", status);
		error("XFile data worker failed to initialize; publication was not activated");
		reap_worker(&p->direct, 1, NULL);
	}
	return rc;
}

static void stop_workers(struct publisher *p)
{
	reap_worker(&p->direct, 1, NULL);
	for (size_t i = 0; i < XP_MAX_PEERS; i++)
		reap_worker(&p->reverse[i], 1, NULL);
}

static int check_catalog(void *data)
{
	struct publisher *p = data;
	return xvs_check_publication(p->ctx, p->items, p->nr);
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
	if (!rc && (stopping || read_state(state_fd, &state, 1, 0) != 1 || state != 'R')) {
		error("XFile publisher was stopped or its state became unavailable before activation");
		rc = 7;
	}
	if (!rc && on_ready)
		rc = on_ready(data);
	if (!rc && ack < 0)
		fprintf(stderr, "XFile link active for %s (%zu %s).\n", p->name, p->nr,
			p->nr == 1 && p->items[0].kind == 'f' ? "file" : "directories");
	if (ack >= 0) {
		/* Keep startup errors attached to the calling terminal. Detach only
		 * after initialization and scope persistence have succeeded. */
		if (!rc && quiet_stderr()) {
			error_errno("unable to detach XFile publisher diagnostics");
			rc = 7;
		}
		if (!rc && write_in_full(ack, "R", 1) != 1)
			rc = 7;
		close(ack);
	}
	while (!rc && !stopping && read_state(state_fd, &state, 1, 0) == 1 && state == 'R') {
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
				if (stopping || read_state(state_fd, &state, 1, 0) != 1 || state != 'R')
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
			int worker_status;
			reap_worker(&p->direct, 0, &worker_status);
			if (!p->direct) {
				if (xb_lease_expired(p->issued))
					continue;
				worker_exit_error("data worker", worker_status);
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
			if (read_state(state_fd, &state, 1, 0) != 1 || state != 'R')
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

int xg_publish_service(const struct xv_stream *ctx, const struct xh_config *cfg,
		       const char *name, const struct xv_item *items, size_t nr,
		       int state_fd, int foreground, int (*on_ready)(void *), void *data)
{
	struct publisher p = { .ctx = ctx, .cfg = *cfg, .items = items, .nr = nr, .name = name };
	struct xg_remote remote = { .root = cfg->git_root, .url = cfg->git_origin };
	struct xb_owner *owner = NULL;
	struct xg_route route;
	int rc;
	p.state_fd = state_fd;
	p.background = !foreground;
	/* Pin one device identity for the publication. Workers inherit the
	 * same handle even if the on-disk state changes after the fork. */
	if (xp_device_open(&p.secret))
		return 4;
	if (pipe(p.life)) {
		xp_device_close(p.secret);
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
				    !freopen("/dev/null", "w", stdout)) {
					error_errno("unable to detach XFile publisher session");
					_exit(7);
				}
				rc = serve(&p, owner, state_fd, ack[1], on_ready, data);
				xp_device_close(p.secret);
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
					int status;
					/* A failed child closes its ready pipe before cleaning up
					 * its offer and service lock. A caller may retry immediately. */
					wait_child(child, &status, 0);
					xb_stop(owner);
					if (status >= 0 && WIFSIGNALED(status))
						worker_exit_error("publisher", status);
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
	xp_device_close(p.secret);
	return rc;
}
#else
int xg_publish_service(const struct xv_stream *ctx UNUSED,
		       const struct xh_config *cfg UNUSED, const char *name UNUSED,
		       const struct xv_item *items UNUSED, size_t nr UNUSED,
		       int state_fd UNUSED, int foreground UNUSED,
		       int (*on_ready)(void *) UNUSED, void *data UNUSED)
{
	error("XFile Git rendezvous requires POSIX threads");
	return 7;
}
#endif
