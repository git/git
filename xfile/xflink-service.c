/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "lockfile.h"
#include "parse.h"
#include "quote.h"
#include "strbuf.h"
#include "xflink-service.h"
#include "xfrpublish.h"
#include "xflan.h"
#include "wrapper.h"
#include <sys/file.h>
#ifndef NO_PTHREADS
#include <pthread.h>
#endif

struct scope {
	struct xv_item *items;
	size_t nr, alloc;
	const char *dir;
};

static int collect_scope(const struct xv_item *item, void *data)
{
	struct scope *s = data;
	if (item->kind != 'd' || item->received ||
	    (item->expires && item->expires <= (uint64_t)time(NULL)) ||
	    (s->dir && strcmp(item->path, s->dir)))
		return 0;
	if (s->nr >= XV_PAIR_MAX)
		return 2;
	ALLOC_GROW(s->items, s->nr + 1, s->alloc);
	s->items[s->nr++] = *item;
	return 0;
}

/* Persist IDs of immutable snapshots only. Withdrawing/re-adding a path
 * cannot accidentally make new content available under an old selection. */
static void scope_id(const struct xv_item *item, char hex[65])
{
	unsigned char hash[32], epoch[8];
	struct xf_sha256_ctx sha;
	put_be64(epoch, item->epoch);
	xf_sha256_init(&sha);
	xf_sha256_update(&sha, item->share, 16);
	xf_sha256_update(&sha, item->version, 16);
	xf_sha256_update(&sha, epoch, sizeof(epoch));
	xf_sha256_update(&sha, item->digest, sizeof(item->digest));
	xf_sha256_final(&sha, hash);
	xp_hex(hash, sizeof(hash), hex);
}

static int save_scope(const char *path, const char *name, const struct scope *s)
{
	struct lock_file lock = LOCK_INIT;
	struct strbuf text = STRBUF_INIT;
	int rc = 7, fd = hold_lock_file_for_update(&lock, path, LOCK_NO_DEREF);
	size_t i;
	if (fd < 0)
		return rc;
	strbuf_addf(&text, "%s\n", name);
	for (i = 0; i < s->nr; i++) {
		char hex[65];
		scope_id(s->items + i, hex);
		strbuf_addf(&text, "%s\n", hex);
	}
	if (!fchmod(fd, 0600) && write_in_full(fd, text.buf, text.len) == (ssize_t)text.len &&
	    !fsync(fd) && !commit_lock_file(&lock))
		rc = 0;
	rollback_lock_file(&lock);
	strbuf_release(&text);
	return rc;
}

static int load_scope(const char *path, char name[XP_ALIAS], struct scope *s)
{
	char text[XP_ALIAS + 65 * XV_PAIR_MAX + 1], *rest = text, *line;
	struct stat st;
	struct scope picked = { 0 };
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	int rc = 4;
	if (fd < 0)
		return errno == ENOENT ? 5 : 4;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
	    st.st_nlink != 1 || (st.st_mode & 077) || st.st_size <= 0 ||
	    (uintmax_t)st.st_size >= sizeof(text) ||
	    read_in_full(fd, text, st.st_size+1) != st.st_size)
		goto out;
	if (memchr(text, 0, st.st_size))
		goto out;
	text[st.st_size] = 0;
	line = strsep(&rest, "\n");
	if (!xi_alias_ok(line) || !rest)
		goto out;
	xsnprintf(name, XP_ALIAS, "%s", line);
	while (rest && *rest) {
		size_t i;
		line = strsep(&rest, "\n");
		if (strlen(line) != 64 || !rest)
			goto out;
		for (i = 0; i < s->nr; i++) {
			char hex[65];
			scope_id(s->items + i, hex);
			if (!strcmp(hex, line)) {
				if (picked.nr == XV_PAIR_MAX)
					goto out;
				ALLOC_GROW(picked.items, picked.nr + 1, picked.alloc);
				picked.items[picked.nr++] = s->items[i];
				break;
			}
		}
		if (i == s->nr) {
			error("a saved publication changed or was withdrawn; select the current scope with --dir or --all");
			rc = 3;
			goto out;
		}
	}
	free(s->items);
	*s = picked;
	picked.items = NULL;
	rc = 0;
out:
	close(fd);
	free(picked.items);
	return rc;
}

static int select_first(struct scope *s, const struct xh_config *cfg)
{
	char answer[48], *end;
	unsigned long pick;
	size_t i;
	if (!s->nr || !isatty(0) || !isatty(2) || !git_env_bool("GIT_TERMINAL_PROMPT", 1)) {
		if (cfg->git_routes) {
			error("select a published directory with --dir or --all for the first link");
			return 5;
		}
		s->nr = 0; /* Existing individual grants only. */
		return 0;
	}
	for (i = 0; i < s->nr; i++) {
		fprintf(stderr, "%zu  ", i + 1);
		quote_c_style(s->items[i].path, NULL, stderr, 0);
		fputc('\n', stderr);
	}
	if (cfg->git_routes)
		fprintf(stderr, "Share with %s: directory number, 'all', or Enter to cancel: ",
			cfg->nr_allowed ? "pinned devices able to write XFile refs" :
			"devices able to write this origin's XFile refs");
	else
		fputs("Share with enrolled project devices: directory number, 'all', or Enter for existing grants only: ", stderr);
	fflush(stderr);
	if (!fgets(answer, sizeof(answer), stdin) || !strcmp(answer, "\n")) {
		s->nr = 0;
		return cfg->git_routes ? 5 : 0;
	}
	if (!strcmp(answer, "all\n"))
		return 0;
	pick = strtoul(answer, &end, 10);
	if (!pick || pick > s->nr || strcmp(end, "\n"))
		return 2;
	s->items[0] = s->items[pick-1];
	s->nr = 1;
	return 0;
}

static int private_lock_fd(const char *path)
{
	struct stat st;
	int fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
	if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
			st.st_uid != geteuid() || (st.st_mode & 077))) {
		close(fd);
		return -1;
	}
	return fd;
}

static int service_file(const struct xv_ctx *ctx)
{
	char *path = xstrfmt("%s/link-service", ctx->store);
	int fd = private_lock_fd(path);
	free(path);
	return fd;
}

static int device_project_lock(const struct xh_config *cfg)
{
	char home[XV_PATH], hex[33], *path;
	int fd;
	if (xp_home(home))
		return -1;
	xp_hex(cfg->workspace, 16, hex);
	path = xstrfmt("%s/link-publisher-%s", home, hex);
	fd = private_lock_fd(path);
	free(path);
	if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB)) {
		close(fd);
		fd = -1;
	}
	return fd;
}

static int write_link_state(int fd, char state)
{
	ssize_t written;
	do {
		written = pwrite(fd, &state, 1, 0);
	} while (written < 0 && errno == EINTR);
	if (written == 1)
		return 0;
	if (!written)
		errno = EIO;
	return -1;
}

int xl_stop(const struct xv_ctx *ctx)
{
	int fd = service_file(ctx), rc = 0;
	if (fd < 0)
		return 4;
	if (flock(fd, LOCK_EX | LOCK_NB)) {
		if ((errno != EAGAIN && errno != EWOULDBLOCK) || write_link_state(fd, 'S') < 0)
			rc = 7;
		else {
			int i;
			for (i = 0; i < 50; i++) {
				if (!flock(fd, LOCK_EX | LOCK_NB))
					break;
				sleep_millisec(100);
			}
			if (i == 50)
				rc = 7;
		}
	}
	close(fd);
	return rc;
}

#ifndef NO_PTHREADS
/* The registration poll may already have reaped this child. Only signal
 * our own, still running child if its watcher cannot be told to stop. */
static void abort_failed_start(pid_t pid)
{
	pid_t child;
	do {
		child = waitpid(pid, NULL, WNOHANG);
	} while (child < 0 && errno == EINTR);
	if (child != 0)
		return;
	if (kill(pid, SIGKILL) < 0 && errno != ESRCH) {
		warning_errno("unable to stop the unregistered XFile publisher");
		return;
	}
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		; /* reap the failed startup */
}

/* This process only publishes immutable records. A user-requested stop
 * closes its outbound offers and live sockets; clients can retry. Never
 * signal a PID from a stale pidfile. The kernel owns the lifetime lock. */
static void *watch_stop(void *data)
{
	const int fd = *(int *)data;
	for (;;) {
		char state;
		if (pread(fd, &state, 1, 0) != 1 || state != 'R')
			_exit(0);
		sleep_millisec(150);
	}
	return NULL;
}
#endif

int xl_publish(const struct xv_ctx *ctx, const struct xh_config *cfg,
	       const char *alias, const char *dir, int all, int foreground)
{
	struct scope s = { .dir = dir };
	struct xh_node online[XP_MAX_PEERS];
	size_t count;
	char name[XP_ALIAS], *policy;
	unsigned char digest[32];
	char policy_id[65];
	int fd = service_file(ctx), project_lock = -1, rc = 4;
#ifndef NO_PTHREADS
	pthread_t watcher;
#endif
	/* A change from pinned to unpinned admission requires a fresh selection. */
	xf_sha256(cfg->allowed, cfg->nr_allowed * 32, digest);
	xp_hex(digest, 32, policy_id);
	policy = cfg->git_routes ? xstrfmt("%s/link-git-scope-%s", ctx->store, policy_id) :
		xstrfmt("%s/link-scope", ctx->store);
	if (fd < 0)
		goto out;
	if (flock(fd, LOCK_EX | LOCK_NB)) {
		rc = errno == EWOULDBLOCK || errno == EAGAIN ? 0 : 7;
		if (!rc && (dir || all || alias)) {
			error("link is already running; stop it with 'git xfile link --stop' before changing its scope");
			rc = 3;
		}
		goto out;
	}
	project_lock = device_project_lock(cfg);
	if (project_lock < 0) {
		error("another checkout of this project may already be publishing on this device");
		rc = 3;
		goto out;
	}
	if (write_link_state(fd, 'R') < 0) {
		rc = 7;
		goto out;
	}
	rc = xv_list(ctx, NULL, collect_scope, &s);
	if (rc)
		goto out;
	if (xp_device_name(name)) {
		rc = 4;
		goto out;
	}
	if (!dir && !all) {
		rc = load_scope(policy, name, &s);
		if (rc == 5)
			rc = select_first(&s, cfg);
	} else if (!s.nr)
		rc = 5;
	if (rc)
		goto out;
	if (alias) {
		if (!xi_alias_ok(alias)) {
			rc = 2;
			goto out;
		}
		xsnprintf(name, sizeof(name), "%s", alias);
	}
	if (cfg->git_routes) {
		if (!s.nr) {
			rc = 5;
			goto out;
		}
		rc = save_scope(policy, name, &s);
		if (!rc)
			rc = xg_publish_service(ctx, cfg, name, s.items, s.nr, fd, foreground);
		goto out;
	}
	rc = xh_list(cfg, online, &count);
	if (rc) {
		error("project coordinator unavailable or enrollment rejected");
		goto out;
	}
	rc = save_scope(policy, name, &s);
	if (rc)
		goto out;
#ifndef NO_PTHREADS
	if (!foreground) {
		int ack[2];
		pid_t pid;
		char ready;
		if (pipe(ack)) {
			rc = 7;
			goto out;
		}
		fflush(NULL);
		pid = fork();
		if (pid < 0) {
			close(ack[0]);
			close(ack[1]);
			rc = 7;
			goto out;
		}
		if (pid) {
			close(ack[1]);
			rc = read_in_full(ack[0], &ready, 1) == 1 && ready == 'R' ? 0 : 7;
			close(ack[0]);
			if (!rc) {
				int64_t deadline = xp_monotonic_ms() + 10000;
				do {
					rc = xh_online(cfg, name);
					if (rc != 5 || waitpid(pid, NULL, WNOHANG) == pid)
						break;
					sleep_millisec(100);
				} while (xp_monotonic_ms() < deadline);
				if (rc && write_link_state(fd, 'S') < 0) {
					error_errno("unable to write the XFile publisher stop marker");
					abort_failed_start(pid);
					rc = 7;
				}
			}
			if (!rc)
				printf("Link started for %s; git xfile link --stop takes this checkout offline.\n", name);
			goto out;
		}
		close(ack[0]);
		if (setsid() < 0 || !freopen("/dev/null", "r", stdin) ||
		    !freopen("/dev/null", "w", stdout) || !freopen("/dev/null", "w", stderr))
			_exit(7);
		if (pthread_create(&watcher, NULL, watch_stop, &fd))
			_exit(7);
		if (write_in_full(ack[1], "R", 1) != 1)
			_exit(7);
		close(ack[1]);
		_exit(xp_link_serve(ctx, cfg, name, s.items, s.nr));
	}
	if (pthread_create(&watcher, NULL, watch_stop, &fd)) {
		rc = 7;
		goto out;
	}
	rc = xp_link_serve(ctx, cfg, name, s.items, s.nr);
	pthread_cancel(watcher);
	pthread_join(watcher, NULL);
#else
	(void)foreground;
	rc = 2;
#endif
out:
	if (fd >= 0)
		close(fd);
	if (project_lock >= 0)
		close(project_lock);
	free(policy);
	free(s.items);
	return rc;
}
