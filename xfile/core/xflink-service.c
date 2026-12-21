/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "xfile/vault/xfvault.h"
#include "lockfile.h"
#include "parse.h"
#include "quote.h"
#include "strbuf.h"
#include "xfile/core/xflink-service.h"
#include "xfile/transport/xfrpublish.h"
#include "xfile/transport/xflan.h"
#include "wrapper.h"
#include <sys/file.h>
#ifndef NO_PTHREADS
#include <pthread.h>
#endif

struct scope {
	struct xv_item *items;
	size_t nr, alloc;
	const char *path;
	char kind;
};

static int collect_scope(const struct xv_item *item, void *data)
{
	struct scope *s = data;
	if (item->kind != s->kind || item->received ||
	    (item->expires && item->expires <= (uint64_t)time(NULL)) ||
	    (s->path && strcmp(item->path, s->path)))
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

static int write_private(const char *path, const struct strbuf *text)
{
	struct lock_file lock = LOCK_INIT;
	const char *stage = "create scope lock";
	int saved_errno, fd = hold_lock_file_for_update(&lock, path, LOCK_NO_DEREF);
	ssize_t written;

	if (fd < 0)
		goto failed;
	stage = "set scope permissions";
	if (fchmod(fd, 0600))
		goto failed;
	stage = "write scope record";
	written = write_in_full(fd, text->buf, text->len);
	if (written != (ssize_t)text->len) {
		if (written >= 0)
			errno = EIO;
		goto failed;
	}
	stage = "sync scope record";
	if (fsync(fd))
		goto failed;
	stage = "commit scope record";
	if (commit_lock_file(&lock))
		goto failed;
	rollback_lock_file(&lock);
	return 0;

failed:
	/* Cleanup may replace errno. Keep the failing operation visible without
	 * disclosing the private state path or the contents of this selection. */
	saved_errno = errno ? errno : EIO;
	rollback_lock_file(&lock);
	errno = saved_errno;
	error_errno("unable to save XFile publication scope (%s)", stage);
	errno = saved_errno;
	return 7;
}

static int read_private(const char *path, char *buf, size_t cap)
{
	struct stat st;
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	int rc = 4;
	if (fd < 0)
		return errno == ENOENT ? 5 : 4;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
	    st.st_nlink == 1 && !(st.st_mode & 077) && st.st_size > 0 &&
	    (uintmax_t)st.st_size < cap && read_in_full(fd, buf, st.st_size+1) == st.st_size &&
	    !memchr(buf, 0, st.st_size)) {
		buf[st.st_size] = 0;
		rc = 0;
	}
	close(fd);
	return rc;
}

#define SCOPE_TEXT_MAX (XP_ALIAS + 65 * XV_PAIR_MAX + 1)

static void format_scope(struct strbuf *text, const char *name, const struct scope *s, int automatic)
{
	strbuf_addf(text, "%s\n", name);
	if (automatic) {
		strbuf_addstr(text, "*\n");
		return;
	}
	for (size_t i = 0; i < s->nr; i++) {
		char hex[65];
		scope_id(s->items + i, hex);
		strbuf_addf(text, "%s\n", hex);
	}
}

struct activation {
	const char *marker;
	struct strbuf record;
};

static int persist_activation(void *data)
{
	const struct activation *a = data;
	return write_private(a->marker, &a->record);
}

/* A protected admission policy change requires a new explicit link. On
 * upgrade, older releases only recorded per-audience scope files. */
static int check_legacy_audience(const char *store, const char *policy_id)
{
	DIR *d;
	struct dirent *entry;
	int rc;
	d = opendir(store);
	if (!d)
		return 7;
	rc = 0;
	while (1) {
		const char *other;
		errno = 0;
		entry = readdir(d);
		if (!entry) {
			if (errno)
				rc = 7;
			break;
		}
		if (skip_prefix(entry->d_name, "link-git-scope-", &other) && strcmp(other, policy_id)) {
			rc = 3;
			break;
		}
	}
	closedir(d);
	return rc;
}

static int parse_scope(const struct xv_ctx *ctx, char *rest, char name[XP_ALIAS],
		       struct scope *s, int *automatic)
{
	char *line;
	struct scope picked = { 0 };
	int rc = 4;
	line = strsep(&rest, "\n");
	if (!xi_alias_ok(line) || !rest)
		goto out;
	xsnprintf(name, XP_ALIAS, "%s", line);
	if (!strcmp(rest, "*\n") && automatic) {
		*automatic = 1;
		return 0;
	}
	rc = xv_list(ctx, NULL, collect_scope, s);
	if (rc) {
		if (rc == 5)
			rc = 3; /* Saved scope exists, but its vault disappeared. */
		goto out;
	}
	rc = 4;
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
	free(picked.items);
	return rc;
}

/* New Git publications bind audience and selection in one atomic record.
 * An old scope file is consulted only while upgrading a pre-existing vault. */
static int load_scope(const struct xv_ctx *ctx, const char *policy, const char *marker,
		      const char *policy_id, char name[XP_ALIAS], struct scope *s, int *automatic)
{
	char text[SCOPE_TEXT_MAX + 65];
	int rc;
	if (automatic) {
		rc = read_private(marker, text, sizeof(text));
		if (!rc) {
			char *scope = strchr(text, '\n');
			if (scope)
				*scope++ = 0;
			if (strcmp(text, policy_id)) {
				error("XFile device admission policy changed; confirm the new audience with link --auto, --dir or --all");
				return 3;
			}
			if (scope)
				return parse_scope(ctx, scope, name, s, automatic);
			/* Older audience-only marker: selection stored separately. */
		} else if (rc == 5) {
			rc = check_legacy_audience(xv_store_path(ctx), policy_id);
			if (rc == 3)
				error("saved XFile publication has a different device admission policy; confirm the new audience explicitly");
			if (rc)
				return rc;
		} else {
			return rc;
		}
	}
	rc = read_private(policy, text, SCOPE_TEXT_MAX);
	return rc ? rc : parse_scope(ctx, text, name, s, automatic);
}

static int select_first_enrolled(struct scope *s)
{
	char answer[48], *end;
	unsigned long pick;
	size_t i;
	if (!s->nr || !isatty(0) || !isatty(2) || !git_env_bool("GIT_TERMINAL_PROMPT", 1)) {
		s->nr = 0; /* Existing individual grants only. */
		return 0;
	}
	for (i = 0; i < s->nr; i++) {
		fprintf(stderr, "%zu  ", i + 1);
		quote_c_style(s->items[i].path, NULL, stderr, 0);
		fputc('\n', stderr);
	}
	fputs("Share with enrolled project devices: directory number, 'all', or Enter for existing grants only: ", stderr);
	fflush(stderr);
	if (!fgets(answer, sizeof(answer), stdin) || !strcmp(answer, "\n")) {
		s->nr = 0;
		return 0;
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
	char *path = xstrfmt("%s/link-service", xv_store_path(ctx));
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
	       const char *alias, const char *path, int file, int all, int auto_scope, int foreground)
{
	struct xv_stream stream = { .view = *ctx, .mode = XV_SERVE };
	struct scope s = { .path = path, .kind = file ? 'f' : 'd' };
	struct xh_node online[XP_MAX_PEERS];
	size_t count;
	char name[XP_ALIAS], *policy, *marker;
	int automatic = auto_scope;
	unsigned char digest[32];
	char policy_id[65];
	int fd = service_file(ctx), project_lock = -1, rc = 4;
#ifndef NO_PTHREADS
	pthread_t watcher;
#endif
	/* A change from pinned to unpinned admission requires a fresh selection. */
	xf_sha256(cfg->allowed, cfg->nr_allowed * 32, digest);
	xp_hex(digest, 32, policy_id);
	policy = cfg->git_routes ? xstrfmt("%s/link-git-scope-%s", xv_store_path(ctx), policy_id) :
		xstrfmt("%s/link-scope", xv_store_path(ctx));
	marker = xstrfmt("%s/link-git-audience", xv_store_path(ctx));
	if ((cfg->git_routes && !cfg->nr_allowed) ||
	    (file && (!path || !cfg->git_routes || cfg->nr_allowed != 1)) ||
	    (auto_scope && !cfg->git_routes)) {
		rc = 2;
		goto out;
	}
	if (fd < 0)
		goto out;
	if (flock(fd, LOCK_EX | LOCK_NB)) {
		rc = errno == EWOULDBLOCK || errno == EAGAIN ? 0 : 7;
		if (!rc && (path || all || alias || auto_scope)) {
			error("link is already running; stop it with 'git xfile link --stop' before changing its scope");
			rc = 3;
		} else if (!rc) {
			puts("XFile link is already running with its current snapshots; stop and start link to refresh.");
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
	if (xp_device_name(name)) {
		rc = 4;
		goto out;
	}
	if (!path && !all && !auto_scope) {
		rc = load_scope(ctx, policy, marker, policy_id, name, &s, cfg->git_routes ? &automatic : NULL);
		if (rc == 5) {
			if (cfg->git_routes) {
				automatic = 1;
				rc = 0;
			} else {
				rc = xv_list_linkable(ctx, collect_scope, &s);
				if (!rc)
					rc = select_first_enrolled(&s);
			}
		}
	} else if (!automatic) {
		/* Broad selection cannot override an item's private scope. */
		if (path)
			rc = xv_list(ctx, NULL, collect_scope, &s);
		else
			rc = xv_list_linkable(ctx, collect_scope, &s);
		if (!rc && !s.nr)
			rc = 5;
	}
	if (automatic) {
		rc = xv_list_linkable(ctx, collect_scope, &s);
		if ((!rc && !s.nr) || rc == 5) {
			error("no directories eligible for automatic link; add a new directory or explicitly link an existing one with --dir=<path>");
			rc = 5;
		}
	}
	if (!rc && !s.nr)
		rc = 5;
	if (rc)
		goto out;
	stream.scope.offers = s.items;
	stream.scope.count = s.nr;
	if (cfg->git_routes && cfg->nr_allowed == 1)
		stream.scope.file_recipient = cfg->allowed[0];
	if (alias) {
		if (!xi_alias_ok(alias)) {
			rc = 2;
			goto out;
		}
		xsnprintf(name, sizeof(name), "%s", alias);
	}
	if (cfg->git_routes) {
		struct activation a = { .marker = marker, .record = STRBUF_INIT };

		if (!file) {
			strbuf_addf(&a.record, "%s\n", policy_id);
			format_scope(&a.record, name, &s, automatic);
		}
		rc = xg_publish_service(&stream, cfg, name, s.items, s.nr, fd, foreground,
					file ? NULL : persist_activation, &a);
		strbuf_release(&a.record);
		goto out;
	}
	rc = xh_list(cfg, online, &count);
	if (rc) {
		error("project coordinator unavailable or enrollment rejected");
		goto out;
	}
	{
		struct strbuf record = STRBUF_INIT;
		format_scope(&record, name, &s, 0);
		rc = write_private(policy, &record);
		strbuf_release(&record);
	}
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
		_exit(xp_link_serve(&stream, cfg, name, s.items, s.nr));
	}
	if (pthread_create(&watcher, NULL, watch_stop, &fd)) {
		rc = 7;
		goto out;
	}
	rc = xp_link_serve(&stream, cfg, name, s.items, s.nr);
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
	free(marker);
	free(policy);
	free(s.items);
	return rc;
}
