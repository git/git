#define USE_THE_REPOSITORY_VARIABLE

#include "git-compat-util.h"
#include "config.h"
#include "abspath.h"
#include "dir.h"
#include "gettext.h"
#include "json-writer.h"
#include "path.h"
#include "parse.h"
#include "quote.h"
#include "repository.h"
#include "setup.h"
#include "strbuf.h"

#include "xfile/cli/api.h"
#include "xfile/cli/options.h"
#include "xfile/protect/validate.h"
#include "xfile/transport/xfinvite.h"
#include "xfile/identity/xfpair-store.h"
#include "xfile/transport/xfrelay.h"
#include "xfile/core/xflink-config.h"
#include "xfile/core/discovery.h"
#include "xfile/core/pairing.h"
#include "xfile/core/session.h"
#include "xfile/core/core.h"
#include "xfile/identity/identity.h"
#include "xfile/core/item.h"

struct listing {
	int json;
	struct json_writer jw;
};

static int print_item(const struct xv_item *item, void *data)
{
	struct listing *list = data;
	const char *state = xfile_item_state(item, time(NULL));

	if (list->json) {
		jw_array_inline_begin_object(&list->jw);
		jw_object_string(&list->jw, "path", item->path);
		jw_object_string(&list->jw, "kind", item->kind == 'd' ? "dir" : "file");
		jw_object_string(&list->jw, "state", state);
		jw_object_intmax(&list->jw, "bytes", item->bytes);
		jw_object_intmax(&list->jw, "expires", item->expires);
		jw_end(&list->jw);
	} else
		printf("%s\t%s\t%s\n", state, item->kind == 'd' ? "dir" : "file", item->path);
	return 0;
}

static char *item_path(const char *prefix, const char *s, int stored)
{
	struct strbuf b = STRBUF_INIT;
	while (starts_with(s, "./"))
		s += 2;
	if (!*s || is_absolute_path(s))
		return NULL;
	if (prefix)
		strbuf_addstr(&b, prefix);
	strbuf_addstr(&b, s);
	while (b.len && b.buf[b.len - 1] == '/')
		strbuf_setlen(&b, b.len - 1);
	if (stored ? xfile_stored_path_ok(b.buf) : xfile_path_ok(b.buf))
		return strbuf_detach(&b, NULL);
	strbuf_release(&b);
	return NULL;
}

#define DATA_PORT 47362
#define DEFAULT_LISTEN "tcp:0.0.0.0:47362"

static int can_prompt(void)
{
	return isatty(STDIN_FILENO) && isatty(STDERR_FILENO) &&
		git_env_bool("GIT_TERMINAL_PROMPT", 1);
}

static const char *invite_interface(const struct options *o)
{
	return o->iface ? o->iface : getenv("XFILE_INVITE_INTERFACE");
}

static int serve_publication(struct repository *r, struct xfile_ctx *ctx,
			     const struct options *o, const char *path,
			     const struct xh_config *policy)
{
	struct xfile_pairing pair = {
		.ctx = ctx, .wanted = path, .policy = policy,
		.kind = o->file ? 'f' : 'd',
	};
	char listen[XP_ENDPOINT], host[XP_ENDPOINT], port[6];
	int fd = -1, rc;
	unsigned data_port;
	size_t i;

	rc = xfile_select_offers(&pair);
	if (rc)
		goto out;
	if (!pair.count) {
		error(_("no eligible XFile entry; use 'git xfile add' first "
			"and select private entries explicitly"));
		rc = 5;
		goto out;
	}
	if (o->recipients) {
		rc = xfile_serve_selection(ctx, pair.offers, pair.count, policy->allowed[0], -1);
		goto out;
	}
	rc = xfile_project_origin(r, pair.origin);
	if (rc) {
		error(_("pairing requires the same origin URL in both checkouts"));
		goto out;
	}
	xsnprintf(listen, sizeof(listen), "tcp:0.0.0.0:%u", o->data_port ? o->data_port : DATA_PORT);
	rc = xp_pair_prepare(xfile_root(ctx), o->name, listen, NULL, &pair.base);
	if (rc)
		goto out;
	if (xp_endpoint(pair.base.listen, host, sizeof(host), port) != 0) {
		error("interactive invitations require a TCP data listener");
		rc = 2;
		goto out;
	}
	data_port = (unsigned)strtoul(port, NULL, 10);
	if ((o->data_port && o->data_port != data_port) ||
	    (o->name && strcmp(o->name, pair.base.name))) {
		error("requested name or data port conflicts with this project's existing profile");
		rc = 3;
		goto out;
	}
	if (data_port == (o->port ? o->port : XI_DEFAULT_INVITE_PORT)) {
		error("use distinct invitation and data ports");
		rc = 2;
		goto out;
	}
	fd = xp_socket_open(pair.base.listen, 1);
	if (fd < 0) {
		error("cannot bind data listener %s; stop the existing listener or choose an available port", pair.base.listen);
		rc = 5;
		goto out;
	}
	fprintf(stderr, "%s\n", policy ?
		_("Share only these snapshots until you stop this link:") :
		_("Grant the accepted device continuing access to these directories:"));
	for (i = 0; i < pair.count; i++) {
		fputs("  ", stderr);
		quote_c_style(pair.offers[i].path, NULL, stderr, 0);
		fputc('\n', stderr);
	}
	fprintf(stderr, "Invitation TCP port %u, data TCP port %u.\n",
		o->port ? o->port : XI_DEFAULT_INVITE_PORT, data_port);
	rc = xi_offer(invite_interface(o), o->port ? o->port : XI_DEFAULT_INVITE_PORT,
		      data_port, pair.base.name, pair.base.workspace, pair.origin, !o->code, xfile_accept_pair, &pair);
	if (!rc) {
		fprintf(stderr, "Paired with %s. Sharing stays active until Ctrl-C.\n", pair.source);
		rc = policy ? xfile_serve_selection(ctx, pair.offers, pair.count,
						     pair.recipient, fd) :
			xfile_serve(ctx, fd);
	}
out:
	if (fd >= 0)
		close(fd);
	free(pair.offers);
	return rc;
}

static int select_source(const struct options *o, const unsigned char origin[32],
			 int paired, const struct xfile_discovery *discovery,
			 char endpoint[XP_ENDPOINT], char advertised[XP_ALIAS], int *proceed)
{
	struct xi_candidate hosts[XI_MAX];
	size_t i, displayed = 0, index[XI_MAX], found;
	char line[48], *end;
	unsigned long pick;
	*proceed = 0;
	if (o->connect) {
		if (strlen(o->connect) >= XP_ENDPOINT)
			return 2;
		xsnprintf(endpoint, XP_ENDPOINT, "%s", o->connect);
		*proceed = 1;
		return 0;
	}
	found = xi_discover(invite_interface(o), origin, hosts);
	for (i = 0; i < found; i++) {
		if (o->host && strcmp(o->host, hosts[i].name))
			continue;
		index[displayed++] = i;
		fprintf(stderr, "%zu  %s  %s (invitation)\n", displayed, hosts[i].name, hosts[i].endpoint);
	}
	if (!displayed) {
		*proceed = paired;
		if (!paired) {
			if (discovery->queried) {
				if (discovery->result) {
					xfile_discovery_error();
					return discovery->result;
				}
				error("origin has no XFile publisher records and no local invitation was found; run git xfile link on the publishing device for this same origin and keep it online");
				return 5;
			}
			fputs("No matching XFile invitation. Run git xfile link on the publisher or use --connect.\n", stderr);
			return 5;
		}
		return 0;
	}
	if (paired)
		fputs("p  Browse previously paired devices\n", stderr);
	fputs("Select invitation number (Enter to skip): ", stderr);
	fflush(stderr);
	if (!fgets(line, sizeof(line), stdin) || !strcmp(line, "\n"))
		return 0;
	if (paired && !strcmp(line, "p\n")) {
		*proceed = 1;
		return 0;
	}
	errno = 0;
	pick = strtoul(line, &end, 10);
	if (errno || end == line || strcmp(end, "\n") || !pick || pick > displayed)
		return 2;
	xsnprintf(endpoint, XP_ENDPOINT, "%s", hosts[index[pick - 1]].endpoint);
	xsnprintf(advertised, XP_ALIAS, "%s", hosts[index[pick - 1]].name);
	*proceed = 1;
	return 0;
}

static int fetch(struct xfile_ctx *ctx, const struct xh_config *cfg,
		 const struct options *o)
{
	struct xfile_fetch_options opts = {
		.host = o->host,
		.dir = o->dir,
		.file = o->file,
		.all = o->all,
		.sealed = o->sealed,
		.interactive = o->interactive,
	};

	return xfile_fetch(ctx, cfg, &opts);
}

static int execute(struct repository *r, struct xfile_ctx *state, const char *op,
		   const struct options *o, const char *path)
{
	int rc;

	if (!strcmp(op, "invite"))
		return serve_publication(r, state, o, path, NULL);
	if (o->available)
		return xfile_available(state, o->json);
	if (!strcmp(op, "list")) {
		struct listing l = { .json = o->json, .jw = JSON_WRITER_INIT };
		if (l.json)
			jw_array_begin(&l.jw, 0);
		rc = xfile_list(state, print_item, &l);
		if (l.json && !rc) {
			jw_end(&l.jw);
			puts(l.jw.json.buf);
		}
		jw_release(&l.jw);
		return rc;
	}
	if (!strcmp(op, "clean") || !strcmp(op, "del")) {
		struct xv_summary summary = { 0 };
		rc = xfile_withdraw(state, path, &summary);
		if (!rc)
			printf("withdrew %" PRIu64 " publication(s), removed %" PRIu64
			       " subscription(s); %" PRIu64 " logical bytes; retained working files and ignore rules\n",
			       summary.publications, summary.subscriptions, summary.bytes);
		return rc;
	}
	if (!strcmp(op, "clone"))
		return fetch(state, NULL, o);
	if (!strcmp(op, "add")) {
		struct xv_summary summary = { 0 };
		struct xfile_add_options opts = {
			.path = path,
			.to = o->to,
			.via = o->via,
			.recipients = o->recipients,
			.delegates = o->delegates,
			.expires = o->expires,
			.set_expiry = o->ttl,
			.local_only = o->local,
			.dry_run = o->dry,
		};

		rc = xfile_add(state, &opts, &summary);
		if (!rc && o->dry)
			printf("preview: %" PRIu64 " entries, %" PRIu64 " bytes\n",
			       summary.entries, summary.bytes);
		return rc;
	}
	return 2;
}

static void audit_keys(struct json_writer *jw, const char *name,
		       const unsigned char keys[][32], unsigned count)
{
	unsigned i;
	jw_object_inline_begin_array(jw, name);
	for (i = 0; i < count; i++) {
		char hex[65];
		xp_hex(keys[i], 32, hex);
		jw_array_string(jw, hex);
	}
	jw_end(jw);
}

static int print_event(const struct xv_event *event, void *data)
{
	struct listing *list = data;
	char hex[33];
	if (!list->json) {
		printf("%" PRIu64 "\t%" PRIu64 "\t%s\t%s\n", event->sequence,
		       event->timestamp, event->operation, event->path);
		return 0;
	}
	jw_array_inline_begin_object(&list->jw);
	jw_object_intmax(&list->jw, "sequence", event->sequence);
	jw_object_intmax(&list->jw, "timestamp", event->timestamp);
	jw_object_string(&list->jw, "operation", event->operation);
	jw_object_string(&list->jw, "path", event->path);
	xp_hex(event->share, sizeof(event->share), hex);
	jw_object_string(&list->jw, "share", hex);
	xp_hex(event->version, sizeof(event->version), hex);
	jw_object_string(&list->jw, "version", hex);
	jw_object_intmax(&list->jw, "epoch", event->epoch);
	jw_object_intmax(&list->jw, "changes", event->changes);
	audit_keys(&list->jw, "recipients", event->acl, event->recipients);
	audit_keys(&list->jw, "delegates", event->via, event->delegates);
	jw_end(&list->jw);
	return 0;
}

static int audit_log(struct xfile_ctx *ctx, int json)
{
	struct listing list = { .json = json, .jw = JSON_WRITER_INIT };
	int rc;
	if (json)
		jw_array_begin(&list.jw, 0);
	rc = xfile_audit(ctx, print_event, &list);
	if (json && !rc) {
		jw_end(&list.jw);
		puts(list.jw.json.buf);
	}
	jw_release(&list.jw);
	return rc;
}

static int report_result(int rc)
{
	if (rc)
		fprintf(stderr, "xfile: %s (exit %d)\n",
			xfile_status_message(rc), rc);
	return rc < 0 ? XFILE_IO : rc;
}

/* One foreground request per process. Use the same termination path as
 * cancellation so Git restores the terminal and rolls back held locks. */
static void request_timeout(int signo UNUSED)
{
	static const char message[] = "xfile: request timed out\n";
	ssize_t ignored = write(2, message, sizeof(message) - 1);

	(void)ignored;
	raise(SIGTERM);
}

/* Preserve Git's installed cleanup handlers. */
static int enable_request_signal(int sig)
{
	struct sigaction action;

	if (sigaction(sig, NULL, &action))
		return -1;
	if (action.sa_handler == SIG_IGN && signal(sig, SIG_DFL) == SIG_ERR)
		return -1;
	return 0;
}

static int run_xfile(int argc, const char **argv, const char *prefix,
		     struct repository *repo)
{
	struct options o = { 0 };
	struct xfile_ctx *state = NULL;
	struct strbuf err = STRBUF_INIT;
	char *path = NULL;
	char endpoint[XP_ENDPOINT] = { 0 };
	unsigned char origin[32];
	struct xfile_pairing pair = { 0 };
	struct xfile_discovery discovery = { 0 };
	struct xfile_discovery_request request = { 0 };
	int rc, clone, inviting, linking;

	rc = xfile_parse_options(argc, argv, &o);
	if (rc)
		return report_result(rc);
	clone = !strcmp(argv[1], "clone");
	if (clone || o.available) {
		sigset_t unblock;

		/*
		 * exec preserves the caller's signal mask. A launcher may
		 * have blocked cancellation or the alarm, even when the
		 * corresponding dispositions are already correct.
		 */
		if (enable_request_signal(SIGINT) || enable_request_signal(SIGTERM))
			return report_result(XFILE_IO);
		sigemptyset(&unblock);
		sigaddset(&unblock, SIGINT);
		sigaddset(&unblock, SIGTERM);
		if (o.timeout) {
			if (signal(SIGALRM, request_timeout) == SIG_ERR)
				return report_result(XFILE_IO);
			sigaddset(&unblock, SIGALRM);
		}
		if (sigprocmask(SIG_UNBLOCK, &unblock, NULL))
			return report_result(XFILE_IO);
		if (o.timeout)
			alarm(o.timeout);
	}
	inviting = !strcmp(argv[1], "invite");
	linking = !strcmp(argv[1], "link");
	request.publish = linking;
	request.fetch = clone;
	request.stop = o.stop;
	request.prompt = (linking || inviting || clone) && can_prompt();
	request.file = !!o.file;
	request.dir = !!o.dir;
	request.all = o.all;
	request.auto_scope = o.auto_scope;
	request.named = !!o.name;
	request.invitation = o.connect || o.code || o.iface || o.name;
	request.recipient = o.recipients ? o.to[0] : NULL;
	rc = xfile_discover(repo, &request, &discovery);
	if (rc)
		goto out;
	if (inviting && !request.prompt)
		goto invalid;
	if (clone && (!discovery.active || request.invitation) && !o.dir && !o.file &&
	    (o.interactive || request.invitation || request.prompt)) {
		int proceed = 0;
		int paired = repo && repo_get_work_tree(repo) && !xp_check_root(repo_get_work_tree(repo));
		if (!request.prompt)
			goto invalid;
		o.interactive = 1;
		rc = xfile_project_origin(repo, origin);
		if (rc == 4 && !paired)
			error("pairing requires the same origin URL in both checkouts");
		if (rc && !o.connect && paired) {
			/* Legacy profiles can pair worktrees without a Git remote. */
			proceed = 1;
			rc = 0;
		} else if (!rc)
			rc = select_source(&o, origin, paired, &discovery, endpoint, pair.advertised, &proceed);
		if (rc || !proceed)
			goto out;
	}
	if ((inviting || linking) && (o.dir || o.file) &&
	    !(path = item_path(prefix, o.dir ? o.dir : o.file, 1)))
		goto invalid;
	if (o.path && !(path = item_path(prefix, o.path, !strcmp(argv[1], "del"))))
		goto invalid;
	rc = xfile_ctx_open(repo, strcmp(argv[1], "list") || o.available,
			    !o.available && !o.recipients && !o.delegates &&
			    strcmp(argv[1], "clone"), &state, &err);
	if (!rc && (linking || inviting || clone || o.available ||
		    o.recipients || o.delegates))
		rc = xfile_ctx_prepare(state);
	if (!rc)
		pair.ctx = state;
	if (!rc && linking && o.stop) {
		rc = xfile_stop(state);
		goto out;
	}
	if (!rc)
		rc = xfile_bind_discovery(state, &request, &discovery);
	if (!rc && linking && discovery.direct) {
		rc = serve_publication(repo, state, &o, path, &discovery.git);
		goto out;
	}
	if (!rc && discovery.use_backend) {
		if (linking)
			rc = xfile_publish(state, discovery.active, o.name, path, !!o.file,
					   o.all, o.auto_scope, o.foreground);
		else
			rc = fetch(state, discovery.active, &o);
		goto out;
	}
	if (!rc && endpoint[0]) {
		rc = xp_pair_prepare(xfile_root(state), o.name, DEFAULT_LISTEN, NULL, &pair.base);
		if (!rc && o.name && strcmp(o.name, pair.base.name))
			rc = 3;
		if (!rc) {
			memcpy(pair.origin, origin, sizeof(origin));
			rc = xi_join(endpoint, pair.base.name, origin, !o.code,
					     xfile_check_pair, xfile_accept_pair, &pair);
		}
		if (!rc)
			o.host = pair.source;
	}
	if (!rc)
		rc = execute(repo, state, argv[1], &o, path);
	goto out;
invalid:
	rc = XFILE_INVALID;
out:
	if (err.len)
		error("%s", err.buf);
	xfile_clear_discovery(&discovery);
	free(path);
	xfile_ctx_free(state);
	strbuf_release(&err);
	return report_result(rc);
}

static int run_service(int argc, const char **argv, const char *prefix,
		       struct repository *repo)
{
	struct xfile_ctx *state = NULL;
	struct strbuf err = STRBUF_INIT;
	struct strbuf store = STRBUF_INIT;
	char *release_path = NULL;
	int rc;

	if (!strcmp(argv[1], "hub")) {
		rc = xfile_device_paths(repo, &store);
		if (!rc)
			rc = xfile_prepare_device(repo, 0);
		if (!rc)
			rc = xl_admin(argc - 2, argv + 2, repo ? repo_get_work_tree(repo) : NULL);
		goto done;
	}
	if (argc == 4 && !strcmp(argv[1], "run") && !strcmp(argv[2], "--role=relay") &&
	    starts_with(argv[3], "--listen="))
		return report_result(xp_relay_run(argv[3] + 9));
	if (strcmp(argv[1], "run") && strcmp(argv[1], "gc") &&
	    strcmp(argv[1], "protect") && strcmp(argv[1], "audit")) {
		enum xfile_device_action action;
		const char *path = NULL;

		if (argc == 3 && !strcmp(argv[1], "identity") &&
		    (!strcmp(argv[2], "init") || !strcmp(argv[2], "show"))) {
			action = XFILE_SHOW_IDENTITY;
		} else if (argc == 5 && !strcmp(argv[1], "config") &&
			   (!strcmp(argv[2], "check") || !strcmp(argv[2], "import")) &&
			   !strcmp(argv[3], "--file")) {
			action = !strcmp(argv[2], "import") ?
				XFILE_IMPORT_PROFILE : XFILE_CHECK_PROFILE;
			path = argv[4];
		} else {
			return report_result(2);
		}
		rc = xfile_device_action(repo, action, path);
		goto done;
	}
	if ((!strcmp(argv[1], "gc") && argc != 2) ||
	    (!strcmp(argv[1], "run") && (argc != 3 || strcmp(argv[2], "--role=peer"))) ||
	    (!strcmp(argv[1], "protect") && (argc != 5 || strcmp(argv[2], "release") ||
					     strcmp(argv[3], "--"))))
		return report_result(2);
	if (!strcmp(argv[1], "protect") &&
	    !(release_path = item_path(prefix, argv[4], 1)))
		return report_result(2);
	if (!strcmp(argv[1], "audit")) {
		if (!(argc == 2 || (argc == 3 && !strcmp(argv[2], "--json"))) ||
		    !repo || !repo_get_work_tree(repo))
			return report_result(2);
		rc = xfile_ctx_open(repo, 0, 1, &state, &err);
		if (!rc)
			rc = audit_log(state, argc == 3);
		goto done;
	}
	rc = xfile_ctx_open(repo, 1, strcmp(argv[1], "run"), &state, &err);
	if (!rc)
		rc = xfile_ctx_prepare(state);
	if (!rc && !strcmp(argv[1], "gc"))
		rc = xfile_gc(state);
	else if (!rc && release_path)
		rc = xfile_release(state, release_path);
	else if (!rc)
		rc = xfile_serve(state, -1);
done:
	if (err.len)
		error("%s", err.buf);
	free(release_path);
	strbuf_release(&store);
	xfile_ctx_free(state);
	strbuf_release(&err);
	return report_result(rc);
}

/* Check the whole local envelope before repository setup or device access. */
static int valid_request(int argc, const char **argv)
{
	size_t left = XFILE_MAX_REQUEST;

	if (argc < 4 || argc > XFILE_MAX_ARGS || strcmp(argv[1], XFILE_ENGINE_API) ||
	    (strcmp(argv[2], "xfile") && strcmp(argv[2], "xfile--service")) ||
	    !*argv[3] || getuid() != geteuid() || getgid() != getegid())
		return 0;
	for (int i = 1; i < argc; i++) {
		size_t len = strlen(argv[i]);

		if (len >= left)
			return 0;
		left -= len + 1;
	}
	return 1;
}

static int server_config(int argc, const char **argv)
{
	const char *key = NULL;
	char value[XP_ENDPOINT];

	if (argc >= 3) {
		if (!strcmp(argv[2], "turn"))
			key = "xfile.turn";
		else if (!strcmp(argv[2], "stun"))
			key = "xfile.stun";
		else
			return 2;
	}
	if (argc > 4)
		return 2;
	if (argc == 4)
		return xl_set_server(the_repository, key, argv[3]);
	if (key) {
		xl_server(key, value);
		puts(value);
	} else {
		xl_server("xfile.stun", value);
		printf("stun %s\n", value);
		xl_server("xfile.turn", value);
		printf("turn %s\n", value);
	}
	return 0;
}

int cmd_main(int argc, const char **argv)
{
	const char *prefix;
	int nongit;
	struct repository *repo;

	if (!valid_request(argc, argv))
		die(_("incompatible XFile engine invocation"));
	argc -= 2;
	argv += 2;
	if (!strcmp(argv[0], "xfile") && !strcmp(argv[1], "config"))
		return report_result(server_config(argc, argv));
	prefix = setup_git_directory_gently(the_repository, &nongit);
	repo = nongit ? NULL : the_repository;

	if (!strcmp(argv[0], "xfile")) {
		int rc = run_xfile(argc, argv, prefix, repo);

		alarm(0);
		return rc;
	}
	return run_service(argc, argv, prefix, repo);
}
