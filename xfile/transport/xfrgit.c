/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#include "xfile/transport/xfrgit.h"
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <spawn.h>
#if defined(POSIX_SPAWN_SETEXEC) && defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
#define XFILE_SPAWN_EXEC
#endif
#endif
#ifdef __linux__
#include <sys/syscall.h>
#endif

extern char **environ;
#define XG_PREFIX "refs/xfile/v6/"
#define XG_MAX_REFS 512
#define XG_TIMEOUT 30
#define XG_FILE_LIMIT (4U * 1024U * 1024U)

/* A Git helper runs in a separate process group. Defer foreground
 * cancellation until its owner can terminate and reap it, then propagate
 * the original signal through the caller's terminal and lock handlers. */
static volatile sig_atomic_t interrupted;

static void interrupt_client(int sig)
{
	if (!interrupted)
		interrupted = sig;
}

struct scratch {
	struct sigaction old_int, old_term;
	int interruptible;
	char path[4096], git[4096], helpers[4112], protocols[48];
	char *searchpath;
	char **env;
	size_t hashlen;
};

static int hexchars(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
			return 0;
	return 1;
}

static int oid_ok(const char *s)
{
	size_t n = s ? strlen(s) : 0;
	return (n == 40 || n == 64) && hexchars(s, n) && s[strspn(s, "0")];
}

static int ref_ok(const char *ref, int prefix)
{
	const char *p;
	size_t n;
	int offers;

	if (!ref || strncmp(ref, XG_PREFIX, sizeof(XG_PREFIX) - 1))
		return 0;
	p = ref + sizeof(XG_PREFIX) - 1;
	offers = !strncmp(p, "offers/", 7);
	if (offers || !strncmp(p, "grants/", 7))
		p += 7;
	else if (!strncmp(p, "requests/", 9))
		p += 9;
	else
		return 0;
	n = strlen(p);
	if (offers)
		return (prefix && !n) || (n == 64 && hexchars(p, 64));
	return (n == 129 || (prefix && n == 65)) &&
		hexchars(p, 64) && p[64] == '/' &&
		(n == 65 || hexchars(p + 65, 64));
}

static int url_ok(const char *url)
{
	const char *colon;

	if (!url || !*url || strlen(url) > 3500 || *url == '-')
		return 0;
	for (const char *p = url; *p; p++)
		if ((unsigned char)*p < 32 || (unsigned char)*p == 127)
			return 0;
	if (*url == '/' || !strncmp(url, "file:///", 8) ||
	    !strncmp(url, "https://", 8) || !strncmp(url, "ssh://", 6))
		return 1;
	colon = strchr(url, ':'); /* conventional SSH host:path notation */
	return colon && colon > url && colon[1] && colon[1] != ':' &&
		!strstr(url, "://") && strcspn(url, "/ ") >= (size_t)(colon - url);
}

/* Never carry repository paths, template configuration, object stores or
 * runtime -c settings into the isolated transport repository. Identity,
 * credential helpers and SSH agent settings from the host remain usable. */
static int omit_env(const char *s)
{
	static const char *const skip[] = {
		"GIT_DIR=", "GIT_COMMON_DIR=", "GIT_WORK_TREE=", "GIT_INDEX_FILE=",
		"GIT_OBJECT_DIRECTORY=", "GIT_ALTERNATE_OBJECT_DIRECTORIES=", "GIT_NAMESPACE=",
		"GIT_SHALLOW_FILE=", "GIT_GRAFT_FILE=", "GIT_REPLACE_REF_BASE=",
		"GIT_CONFIG=", "GIT_CONFIG_PARAMETERS=", "GIT_CONFIG_COUNT=", "GIT_CONFIG_KEY_",
		"GIT_CONFIG_VALUE_", "GIT_QUARANTINE_PATH=", "GIT_ALLOW_PROTOCOL=",
		"GIT_TERMINAL_PROMPT=", "GIT_NO_REPLACE_OBJECTS=", "GIT_NO_LAZY_FETCH=",
		"GIT_CEILING_DIRECTORIES=", "GIT_TEMPLATE_DIR=", "GIT_DEFAULT_HASH=",
		"GIT_PROTOCOL_FROM_USER=", "LC_ALL=", NULL
	};
	for (size_t i = 0; skip[i]; i++)
		if (!strncmp(s, skip[i], strlen(skip[i])))
			return 1;
	return 0;
}

/* In-tree ./git works before installation, even with an older Git first in
 * PATH. A standalone library test can use the host Git for plumbing. */
static int self_git(char *buf, size_t cap)
{
#if defined(__linux__)
	ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
	if (n < 0 || (size_t)n >= cap - 1)
		return 0;
	buf[n] = 0;
#elif defined(__APPLE__)
	uint32_t n = (uint32_t)cap;
	if (_NSGetExecutablePath(buf, &n))
		return 0;
#else
	(void)buf;
	(void)cap;
	return 0;
#endif
	if (*buf != '/' || strcmp(strrchr(buf, '/') + 1, "xfile-engine"))
		return 0;
	memcpy(strrchr(buf, '/') + 1, "git", 4);
	return !access(buf, X_OK);
}

static int allowed_protocol(const char *list, const char *name)
{
	size_t len = strlen(name);
	if (!list)
		return 1;
	while (*list) {
		size_t n = strcspn(list, ":");
		if (n == len && !memcmp(list, name, n))
			return 1;
		if (!list[n])
			break;
		list += n + 1;
	}
	return 0;
}

static int init_exec(struct scratch *s)
{
	const char *path = getenv("PATH");
	size_t n = 0, used = 0;

	if (!self_git(s->git, sizeof(s->git)))
		return 7;
	{
		char helper[4130];
		size_t dirlen = (size_t)(strrchr(s->git, '/') - s->git);
		size_t needed = dirlen + (path ? strlen(path) : 0) + 7;

		s->searchpath = malloc(needed);
		if (!s->searchpath)
			return 7;
		snprintf(s->searchpath, needed, "PATH=%.*s%s%s", (int)dirlen, s->git,
			 path ? ":" : "", path ? path : "");
		/* In the build tree the builtins and helpers live beside ./git.
		 * Installed Git uses its own libexec path when they live elsewhere. */
		snprintf(helper, sizeof(helper), "%.*s/git-rev-list", (int)dirlen, s->git);
		if (!access(helper, X_OK)) {
			snprintf(helper, sizeof(helper), "%.*s/git-upload-pack", (int)dirlen, s->git);
			if (!access(helper, X_OK))
				snprintf(s->helpers, sizeof(s->helpers), "GIT_EXEC_PATH=%.*s",
					 (int)dirlen, s->git);
		}
	}
	while (environ[n])
		n++;
	s->env = calloc(n + 9, sizeof(*s->env));
	if (!s->env)
		return 7;
	for (size_t i = 0; i < n; i++)
		if (!omit_env(environ[i]) && !(s->searchpath && !strncmp(environ[i], "PATH=", 5)) &&
		    !(*s->helpers && !strncmp(environ[i], "GIT_EXEC_PATH=", 14)))
			s->env[used++] = environ[i];
	{
		static const char *const names[] = { "file", "https", "ssh" };
		const char *restriction = getenv("GIT_ALLOW_PROTOCOL");
		static const char prefix[] = "GIT_ALLOW_PROTOCOL=";
		size_t len = sizeof(prefix) - 1;

		memcpy(s->protocols, prefix, sizeof(prefix));
		for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			size_t name_len = strlen(names[i]);
			if (!allowed_protocol(restriction, names[i]))
				continue;
			if (len + name_len + 1 >= sizeof(s->protocols))
				return 7;
			if (len != sizeof(prefix) - 1)
				s->protocols[len++] = ':';
			memcpy(s->protocols + len, names[i], name_len + 1);
			len += name_len;
		}
		s->env[used++] = s->protocols;
	}
	s->env[used++] = (char *)"GIT_TERMINAL_PROMPT=0";
	s->env[used++] = (char *)"GIT_NO_REPLACE_OBJECTS=1";
	s->env[used++] = (char *)"GIT_NO_LAZY_FETCH=1";
	s->env[used++] = (char *)"LC_ALL=C";
	if (s->searchpath)
		s->env[used++] = s->searchpath;
	if (*s->helpers)
		s->env[used++] = s->helpers;
	return 0;
}

static int64_t now_ms(void)
{
	struct timespec t;
	if (clock_gettime(CLOCK_MONOTONIC, &t))
		return -1;
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

#if !defined(XFILE_SPAWN_EXEC)
static void close_extra(long limit)
{
#if defined(__linux__) && defined(SYS_close_range)
	if (!syscall(SYS_close_range, 3U, ~0U, 0U))
		return;
#endif
	for (int fd = 3; fd < limit; fd++)
		close(fd);
}

#endif

/* Never forward helper stderr. It can contain credential-bearing URLs,
 * proxy settings or arbitrary text supplied by a remote. */
struct transport_error {
	char text[8192];
	size_t used;
};

static void drain_errors(int fd, struct transport_error *err)
{
	char buf[4096];

	/* Bound the work per poll even when a helper emits stderr continuously. */
	for (unsigned i = 0; i < 16; i++) {
		ssize_t n = read(fd, buf, sizeof(buf));
		size_t copy = sizeof(err->text) - 1 - err->used;
		if (n <= 0)
			break;
		if (copy > (size_t)n)
			copy = (size_t)n;
		memcpy(err->text + err->used, buf, copy);
		err->used += copy;
	}
}

static int starts_with(const char *text, const char *prefix)
{
	return !strncmp(text, prefix, strlen(prefix));
}

static int dns_failure(struct transport_error *err)
{
	char *line, *next;

	err->text[err->used] = 0;
	for (line = err->text; line; line = next) {
		const char *detail;

		next = strchr(line, '\n');
		if (next)
			*next++ = 0;
		if (starts_with(line, "ssh: Could not resolve hostname "))
			return 1;
		if (!starts_with(line, "fatal: unable to access '"))
			continue;
		detail = strrchr(line, '\'');
		if (detail && (starts_with(detail, "': Could not resolve host:") ||
			       starts_with(detail, "': Could not resolve proxy:")))
			return 1;
	}
	return 0;
}

#define XG_DNS_FAILURE 128 /* internal result from a plumbing subprocess */
/* Run stock Git plumbing. Stdio is private and bounded, the deadline covers
 * credential/transport subprocesses too. A short read must never look like
 * a valid empty ref list. No shell command is assembled from remote data. */
static int command_until(const struct scratch *s, const char *cwd, const char *const args[],
		   const void *input, size_t inlen, void *out, size_t cap, size_t *n, int64_t remote_deadline)
{
	const char *argv[38] = { s->git, "-C", cwd };
	FILE *in = NULL, *capture = NULL;
	int errfd = -1, err_read = -1, infd, outfd, status, rc = 7;
	struct transport_error err;
	size_t argc = 3;
	pid_t pid, done;
	struct stat st;
	struct rlimit filesize;
	long maxfd = sysconf(_SC_OPEN_MAX);
#if defined(XFILE_SPAWN_EXEC)
	posix_spawnattr_t attr;
	posix_spawn_file_actions_t actions;
	int have_attr = 0, have_actions = 0;
#endif
	int64_t start = now_ms();
	int64_t deadline = remote_deadline ? remote_deadline : start + XG_TIMEOUT * 1000;
	/* A local receive-pack updates the real server's packed-refs. A size
	 * ceiling there could interrupt a valid multi-megabyte ref rewrite. */
	int limit_files = strcmp(args[0], "push") != 0;

	err.used = 0;
	*n = 0;
	if ((s->interruptible && interrupted) || start < 0 || maxfd < 3 || getrlimit(RLIMIT_FSIZE, &filesize))
		return 7;
	if (filesize.rlim_cur > XG_FILE_LIMIT)
		filesize.rlim_cur = XG_FILE_LIMIT;
	for (size_t i = 0; args[i]; i++) {
		if (argc + 1 >= sizeof(argv) / sizeof(argv[0]))
			return 2;
		argv[argc++] = args[i];
	}
	in = tmpfile();
	capture = tmpfile();
	if (remote_deadline) {
		int fds[2];
		if (pipe(fds))
			goto finish;
		err_read = fds[0];
		errfd = fds[1];
		if (fcntl(err_read, F_SETFL, O_NONBLOCK) < 0)
			goto finish;
	} else {
		errfd = open("/dev/null", O_WRONLY);
	}
	if (!in || !capture || errfd < 0 || (inlen && fwrite(input, 1, inlen, in) != inlen) ||
	    fseek(in, 0, SEEK_SET))
		goto finish;
	infd = fileno(in);
	outfd = fileno(capture);
#if defined(XFILE_SPAWN_EXEC)
	/*
	 * On Darwin _SC_OPEN_MAX may exceed a million even with only
	 * three open files. Avoid spending the request deadline closing
	 * unused descriptors. Retain only the redirected standard streams.
	 */
	if (posix_spawnattr_init(&attr))
		goto finish;
	have_attr = 1;
	if (posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC |
				    POSIX_SPAWN_CLOEXEC_DEFAULT) ||
	    posix_spawn_file_actions_init(&actions))
		goto finish;
	have_actions = 1;
	for (int i = 0; i < 3; i++)
		if (posix_spawn_file_actions_addinherit_np(&actions, i))
			goto finish;
#endif
	pid = fork();
	if (pid < 0)
		goto finish;
	if (!pid) {
		if (s->interruptible) {
			signal(SIGINT, SIG_DFL);
			signal(SIGTERM, SIG_DFL);
		}
		if (setpgid(0, 0) || (limit_files && setrlimit(RLIMIT_FSIZE, &filesize)) ||
		    dup2(infd, 0) < 0 || dup2(outfd, 1) < 0 ||
		    dup2(errfd, 2) < 0)
			_exit(127);
#if defined(XFILE_SPAWN_EXEC)
		/* SETEXEC replaces this child, preserving its resource limits. */
		posix_spawn(NULL, s->git, &actions, &attr, (char *const *)argv, s->env);
#else
		close_extra(maxfd);
		execve(s->git, (char *const *)argv, s->env);
#endif
		_exit(127);
	}
	close(errfd);
	errfd = -1;
	setpgid(pid, pid);
	for (;;) {
		int64_t now;
		const struct timespec pause = { 0, 3000000 };
		/* Keep the group leader waitable until cancellation is checked.
		 * Never signal a process ID after it has been reaped. */
		now = now_ms();
		if ((s->interruptible && interrupted) || now < 0 || now >= deadline ||
		    fstat(fileno(capture), &st) || (uintmax_t)st.st_size > cap) {
			kill(-pid, SIGKILL);
			kill(pid, SIGKILL);
			while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
				;
			rc = (now >= 0 && now < deadline) ? 6 : 5;
			goto finish;
		}
		if (err_read >= 0)
			drain_errors(err_read, &err);
		done = waitpid(pid, &status, WNOHANG);
		if (done == pid)
			break;
		if (done < 0 && errno != EINTR)
			goto finish;
		nanosleep(&pause, NULL);
	}
	if (fstat(fileno(capture), &st) || st.st_size < 0)
		goto finish;
	if ((uintmax_t)st.st_size > cap) {
		rc = 6;
		goto finish;
	}
	*n = (size_t)st.st_size;
	if (fseek(capture, 0, SEEK_SET) || (*n && fread(out, 1, *n, capture) != *n))
		goto finish;
	rc = WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : 5;
finish:
#if defined(XFILE_SPAWN_EXEC)
	if (have_actions)
		posix_spawn_file_actions_destroy(&actions);
	if (have_attr)
		posix_spawnattr_destroy(&attr);
#endif
	if (in)
		fclose(in);
	if (capture)
		fclose(capture);
	if (errfd >= 0)
		close(errfd);
	if (err_read >= 0) {
		if (rc == 5) {
			drain_errors(err_read, &err);
			if (dns_failure(&err))
				rc = XG_DNS_FAILURE;
		}
		close(err_read);
	}
	return rc;
}

static int command(const struct scratch *s, const char *cwd, const char *const args[],
		   const void *input, size_t inlen, void *out, size_t cap, size_t *n)
{
	return command_until(s, cwd, args, input, inlen, out, cap, n, 0);
}

/* Only repeat the initial read. A failed push may already have taken
 * effect; its caller owns the existing lease and recovery semantics. */
static int remote_command(const struct scratch *s, const char *const args[],
			  void *out, size_t cap, size_t *n)
{
	static int64_t last_report = -1;
	const struct timespec backoff = { 0, 500000000 };
	int64_t start = now_ms(), deadline, now;
	int rc;

	*n = 0;
	if (start < 0)
		return 7;
	deadline = start + XG_TIMEOUT * 1000;
	rc = command_until(s, s->path, args, NULL, 0, out, cap, n, deadline);
	now = now_ms();
	if (rc == XG_DNS_FAILURE && !strcmp(args[0], "ls-remote") &&
	    now >= 0 && now + 500 < deadline) {
		nanosleep(&backoff, NULL);
		now = now_ms();
		if (now >= 0 && now < deadline)
			rc = command_until(s, s->path, args, NULL, 0, out, cap, n, deadline);
	}
	if (rc != XG_DNS_FAILURE)
		return rc;
	now = now_ms();
	if (now >= 0 && (last_report < 0 || now - last_report >= 60000)) {
		last_report = now;
		fputs("xfile: Git transport reported a DNS lookup failure for the origin host or proxy; "
		      "check name resolution on this device and retry git ls-remote origin.\n", stderr);
	}
	return 5;
}

static int remove_entry(const char *p, const struct stat *st, int type, struct FTW *info)
{
	(void)st;
	(void)type;
	(void)info;
	return remove(p);
}

static void cleanup(struct scratch *s)
{
	if (*s->path)
		nftw(s->path, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
	free(s->env);
	free(s->searchpath);
	if (s->interruptible) {
		sigaction(SIGTERM, &s->old_term, NULL);
		sigaction(SIGINT, &s->old_int, NULL);
		if (interrupted)
			raise(interrupted);
	}
}

static int origin_error(const char *reason)
{
	fprintf(stderr, "xfile: Git origin preflight: %s\n", reason);
	return 4;
}

static int prepare(struct scratch *s, const struct xg_remote *r)
{
	const char *cfg[] = { "config", "--local", "--includes", "--null", "--get-regexp",
		"^(remote\\.origin\\.(push)?url|extensions\\.objectformat)$", NULL };
	char buf[16385];
	size_t n;
	int got = 0, rc;
	const char *tmp = getenv("TMPDIR");
	const char *init[] = { "init", "--quiet", "--bare", "--template=", NULL, ".", NULL };

	if (!r || !r->root || *r->root != '/')
		return origin_error("an absolute working tree path is required");
	if (!url_ok(r->url))
		return origin_error("remote.origin.url must be a valid HTTPS, SSH or absolute local URL/path");
	if (r->foreground_client) {
		struct sigaction sa = { 0 };

		sa.sa_handler = interrupt_client;
		sigemptyset(&sa.sa_mask);
		sigaddset(&sa.sa_mask, SIGINT);
		sigaddset(&sa.sa_mask, SIGTERM);
		interrupted = 0;
		if (sigaction(SIGINT, &sa, &s->old_int))
			return 7;
		if (sigaction(SIGTERM, &sa, &s->old_term)) {
			sigaction(SIGINT, &s->old_int, NULL);
			return 7;
		}
		s->interruptible = 1;
	}
	rc = init_exec(s);
	if (rc)
		return rc;
	rc = command(s, r->root, cfg, NULL, 0, buf, sizeof(buf) - 1, &n);
	if (rc || !n || buf[n - 1])
		return origin_error("cannot read the checkout's local origin configuration");
	s->hashlen = 40;
	for (size_t i = 0; i < n;) {
		char *key = buf + i, *val = strchr(key, '\n');
		i += strlen(key) + 1;
		if (!val)
			return origin_error("invalid local origin configuration");
		*val++ = 0;
		if (!strcmp(key, "extensions.objectformat")) {
			if (!strcmp(val, "sha256"))
				s->hashlen = 64;
			else if (strcmp(val, "sha1"))
				return origin_error("unsupported repository object format");
		} else {
			if (strcmp(val, r->url))
				return origin_error(!strcmp(key, "remote.origin.pushurl") ?
					"remote.origin.pushurl differs from remote.origin.url" :
					"remote.origin.url does not match the URL selected for this checkout");
			if (!strcmp(key, "remote.origin.url"))
				got = 1;
		}
	}
	if (!got)
		return origin_error("remote.origin.url is missing from the checkout's local configuration");
	if (!tmp || *tmp != '/')
		tmp = "/tmp";
	if (snprintf(buf, sizeof(buf), "%s/git-xfile-mail-XXXXXX", tmp) >= (int)sizeof(s->path) ||
	    !mkdtemp(buf))
		return 7;
	memcpy(s->path, buf, strlen(buf) + 1);
	init[4] = s->hashlen == 64 ? "--object-format=sha256" : "--object-format=sha1";
	rc = command(s, s->path, init, NULL, 0, buf, sizeof(buf), &n);
	if (!rc) {
		FILE *cfgfile;
		int good;
		snprintf(buf, sizeof(buf), "%s/config", s->path);
		cfgfile = fopen(buf, "a");
		if (!cfgfile)
			return 7;
		good = fputs("\n[core]\n\thooksPath = /dev/null\n[gc]\n\tauto = 0\n"
			     "[maintenance]\n\tauto = false\n", cfgfile) >= 0;
		if (fclose(cfgfile) || !good)
			return 7;
	}
	return rc;
}

int xg_list(const struct xg_remote *r, const char *prefix, struct xg_ref *refs,
	    size_t cap, size_t *nr)
{
	struct scratch s = { 0 };
	char pattern[184], *buf = NULL;
	const char *args[] = { "ls-remote", "--refs", "--", NULL, pattern, NULL };
	size_t n, used = 0, len, max;
	int rc;

	if (!nr || !refs || !cap || !ref_ok(prefix, 1))
		return 2;
	*nr = 0;
	if (cap > XG_MAX_REFS)
		cap = XG_MAX_REFS;
	max = cap * (sizeof(struct xg_ref) + 2);
	buf = malloc(max + 1);
	if (!buf)
		return 7;
	len = strlen(prefix);
	snprintf(pattern, sizeof(pattern), "%s%s", prefix, prefix[len - 1] == '/' ? "*" : "");
	rc = prepare(&s, r);
	if (rc)
		goto finish;
	args[3] = r->url;
	rc = remote_command(&s, args, buf, max, &n);
	if (rc)
		goto finish;
	buf[n] = 0;
	rc = 6;
	for (size_t i = 0; i < n;) {
		char *oid = buf + i, *name = strchr(oid, '\t'), *eol;
		if (!name || (size_t)(name - oid) != s.hashlen)
			goto finish;
		*name++ = 0;
		eol = strchr(name, '\n');
		if (!eol || used == cap)
			goto finish;
		*eol = 0;
		if (!oid_ok(oid) || !ref_ok(name, 0) || strncmp(name, prefix, len) ||
		    (prefix[len - 1] != '/' && strcmp(name, prefix)))
			goto finish;
		memcpy(refs[used].oid, oid, s.hashlen + 1);
		memcpy(refs[used++].name, name, (size_t)(eol - name) + 1);
		i = (size_t)(eol + 1 - buf);
	}
	*nr = used;
	rc = 0;
finish:
	cleanup(&s);
	free(buf);
	return rc;
}

int xg_read(const struct xg_remote *r, const struct xg_ref *ref, void *out,
	    size_t cap, size_t *len)
{
	struct scratch s = { 0 };
	char buf[300], spec[232], query[67], header[128], *data = NULL, *nl;
	const char *fetch[] = { "-c", "fetch.unpackLimit=1", "fetch", "--quiet",
		"--depth=1", "--no-tags", "--no-write-fetch-head", "--recurse-submodules=no",
		"--no-auto-maintenance", "--refmap=", "--", NULL, spec, NULL };
	const char *resolved[] = { "rev-parse", "--verify", "refs/xfile-mail/read", NULL };
	const char *check[] = { "cat-file", "--batch-check", NULL };
	const char *cat[] = { "cat-file", "--batch", NULL };
	size_t n, body;
	int rc;

	if (!ref || !ref_ok(ref->name, 0) || !oid_ok(ref->oid) || !out || !len)
		return 2;
	*len = 0;
	rc = prepare(&s, r);
	if (rc)
		goto finish;
	if (strlen(ref->oid) != s.hashlen) {
		rc = 6;
		goto finish;
	}
	fetch[11] = r->url;
	snprintf(spec, sizeof(spec), "%s:refs/xfile-mail/read", ref->name);
	rc = remote_command(&s, fetch, buf, sizeof(buf), &n);
	if (!rc)
		rc = command(&s, s.path, resolved, NULL, 0, buf, sizeof(buf), &n);
	if (rc)
		goto finish;
	if (n != s.hashlen + 1 || buf[s.hashlen] != '\n' || memcmp(buf, ref->oid, s.hashlen)) {
		rc = 3; /* The ref moved between the advertisement and fetch. */
		goto finish;
	}
	if (cap > XG_RECORD_MAX)
		cap = XG_RECORD_MAX;
	snprintf(query, sizeof(query), "%s\n", ref->oid);
	rc = command(&s, s.path, check, query, strlen(query), buf, sizeof(buf) - 1, &n);
	if (rc)
		goto finish;
	buf[n] = 0;
	/* Refuse trees, tags and oversized blobs before decompressing content. */
	if (n <= s.hashlen + 7 || memcmp(buf, ref->oid, s.hashlen) ||
	    memcmp(buf + s.hashlen, " blob ", 6) || buf[n - 1] != '\n') {
		rc = 6;
		goto finish;
	}
	body = 0;
	for (size_t i = s.hashlen + 6; i < n - 1; i++) {
		if (buf[i] < '0' || buf[i] > '9' ||
		    (body = body * 10 + (size_t)(buf[i] - '0')) > cap) {
			rc = 6;
			goto finish;
		}
	}
	data = malloc(body + sizeof(header) + 1);
	if (!data) {
		rc = 7;
		goto finish;
	}
	rc = command(&s, s.path, cat, query, strlen(query), data, body + sizeof(header), &n);
	if (rc)
		goto finish;
	rc = 6;
	nl = memchr(data, '\n', n);
	if (!nl || nl - data >= (int)sizeof(header) || n < (size_t)(nl + 1 - data) + 1 ||
	    data[n - 1] != '\n')
		goto finish;
	body = n - (size_t)(nl + 1 - data) - 1;
	snprintf(header, sizeof(header), "%s blob %zu", ref->oid, body);
	if (body > cap || strlen(header) != (size_t)(nl - data) ||
	    memcmp(data, header, strlen(header)))
		goto finish;
	memcpy(out, nl + 1, body);
	*len = body;
	rc = 0;
finish:
	free(data);
	cleanup(&s);
	return rc;
}

static int push(const struct scratch *s, const struct xg_remote *r, const char *name,
		const char *new_oid, const char *expected)
{
	char lease[270], spec[250], status[4097];
	const char *args[] = { "push", "--porcelain", "--no-verify", "--no-follow-tags",
		"--signed=no", "--recurse-submodules=no", lease, "--", r->url, spec, NULL };
	size_t n;
	int rc;

	snprintf(lease, sizeof(lease), "--force-with-lease=%s:%s", name, expected);
	snprintf(spec, sizeof(spec), "%s:%s", new_oid, name);
	rc = remote_command(s, args, status, sizeof(status) - 1, &n);
	status[n] = 0;
	if (rc == 5 && strstr(status, "[rejected]") && strstr(status, "(stale info)"))
		return 3;
	/* Two publishers may both pass Git's client-side lease check before
	 * receive-pack serializes the updates. Distinguish this race from a
	 * server policy refusal, preserving the original failure otherwise. */
	if (rc == 5 && strstr(status, "[remote rejected]")) {
		struct xg_ref observed;
		size_t nr;
		if (!xg_list(r, name, &observed, 1, &nr) &&
		    strcmp(nr ? observed.oid : "", expected))
			return 3;
	}
	return rc;
}

int xg_put(const struct xg_remote *r, const char *name, const void *content, size_t len,
	   const char *old, char result_oid[65])
{
	struct scratch s = { 0 };
	const char *hash[] = { "hash-object", "-w", "--stdin", NULL };
	char oid[66], expected[65];
	size_t n;
	int rc;

	if (!old)
		old = "";
	if (!result_oid || !ref_ok(name, 0) || (*old && !oid_ok(old)) ||
	    (!content && len) || len > XG_RECORD_MAX)
		return 2;
	memcpy(expected, old, strlen(old) + 1);
	*result_oid = 0;
	rc = prepare(&s, r);
	if (rc)
		goto finish;
	if (*expected && strlen(expected) != s.hashlen) {
		rc = 2;
		goto finish;
	}
	rc = command(&s, s.path, hash, content, len, oid, sizeof(oid) - 1, &n);
	if (rc)
		goto finish;
	if (n != s.hashlen + 1 || oid[s.hashlen] != '\n' || !hexchars(oid, s.hashlen)) {
		rc = 7;
		goto finish;
	}
	oid[s.hashlen] = 0;
	rc = push(&s, r, name, oid, expected);
	if (!rc)
		memcpy(result_oid, oid, s.hashlen + 1);
finish:
	cleanup(&s);
	return rc;
}

int xg_drop(const struct xg_remote *r, const struct xg_ref *ref)
{
	struct scratch s = { 0 };
	int rc;

	if (!ref || !ref_ok(ref->name, 0) || !oid_ok(ref->oid))
		return 2;
	rc = prepare(&s, r);
	if (!rc)
		rc = strlen(ref->oid) == s.hashlen ? push(&s, r, ref->name, "", ref->oid) : 2;
	cleanup(&s);
	return rc;
}
