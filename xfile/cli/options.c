/* SPDX-License-Identifier: GPL-2.0-only */
#include "git-compat-util.h"
#include "gettext.h"
#include "parse-options.h"
#include "xfile/cli/options.h"
#include "xfile/core/core.h"

static int single_value(const struct option *opt, const char *arg, int unset UNUSED)
{
	const char **value = opt->value;

	if (*value || !arg || !*arg)
		return -1;
	*value = arg;
	return 0;
}

static int device(const struct option *opt, const char *arg, int unset UNUSED)
{
	struct options *o = opt->value;
	int recipient = !strcmp(opt->long_name, "to");
	size_t *nr = recipient ? &o->recipients : &o->delegates;
	const char **values = recipient ? o->to : o->via;

	if (!arg || !*arg || *nr >= XV_ACL)
		return -1;
	values[(*nr)++] = arg;
	return 0;
}

static int expiry(const struct option *opt, const char *arg, int unset UNUSED)
{
	struct options *o = opt->value;

	if (o->ttl || !arg || xfile_parse_expiry(arg, time(NULL), &o->expires))
		return -1;
	o->ttl = 1;
	return 0;
}

static int positive_u16(const struct option *opt, const char *arg, int unset UNUSED)
{
	unsigned *value = opt->value;
	unsigned long parsed;

	if (*value || !arg || !*arg || strlen(arg) > 5 ||
	    strspn(arg, "0123456789") != strlen(arg))
		return -1;
	parsed = strtoul(arg, NULL, 10);
	if (!parsed || parsed > 65535)
		return -1;
	*value = parsed;
	return 0;
}

/*
 * Require --key=value, so an omitted value never consumes a path.
 * OPTARG leaves a missing value for the callback to reject. Keeping
 * unknown options disables abbreviations, including for grants.
 */
#define VALUE(key, dest, name, help, fn) \
	OPT_CALLBACK_F(0, key, dest, name, help, PARSE_OPT_NONEG | PARSE_OPT_OPTARG, fn)
#define FLAG(key, dest, help) OPT_BOOL_F(0, key, dest, help, PARSE_OPT_NONEG)

int xfile_parse_options(int argc, const char **argv, struct options *o)
{
	const char *op = argv[1];
	int add = !strcmp(op, "add"), del = !strcmp(op, "del");
	int link = !strcmp(op, "link"), invite = !strcmp(op, "invite");
	int clone = !strcmp(op, "clone"), list = !strcmp(op, "list");
	struct parse_opt_ctx_t ctx;
	const struct option add_opts[] = {
		FLAG("dry-run", &o->dry, N_("preview registration")),
		FLAG("local-only", &o->local, N_("keep the snapshot private")),
		VALUE("serve-via", o, N_("device"), N_("authorize a deputy"), device),
		VALUE("to", o, N_("device"), N_("authorize a recipient"), device),
		VALUE("ttl", o, N_("duration"), N_("expire the grant"), expiry),
		OPT_END()
	};
	const struct option list_opts[] = {
		FLAG("available", &o->available, N_("list remote entries")),
		FLAG("json", &o->json, N_("output JSON")),
		VALUE("timeout", &o->timeout, N_("seconds"), N_("limit request time"), positive_u16),
		OPT_END()
	};
	const struct option link_opts[] = {
		FLAG("foreground", &o->foreground, N_("stay in the foreground")),
		FLAG("auto", &o->auto_scope, N_("restore default scope")),
		FLAG("stop", &o->stop, N_("stop publication")),
		FLAG("all", &o->all, N_("offer eligible directories")),
		VALUE("to", o, N_("device"), N_("choose a recipient"), device),
		VALUE("name", &o->name, N_("alias"), N_("set local name"), single_value),
		VALUE("file", &o->file, N_("path"), N_("publish one file"), single_value),
		VALUE("dir", &o->dir, N_("path"), N_("publish one directory"), single_value),
		OPT_END()
	};
	const struct option invite_opts[] = {
		FLAG("all", &o->all, N_("offer eligible directories")),
		FLAG("code", &o->code, N_("use an invitation code")),
		VALUE("name", &o->name, N_("alias"), N_("set local name"), single_value),
		VALUE("dir", &o->dir, N_("path"), N_("publish one directory"), single_value),
		VALUE("interface", &o->iface, N_("address"), N_("choose network interface"), single_value),
		VALUE("port", &o->port, N_("port"), N_("listen for invitations"), positive_u16),
		VALUE("data-port", &o->data_port, N_("port"), N_("listen for transfers"), positive_u16),
		OPT_END()
	};
	const struct option clone_opts[] = {
		FLAG("interactive", &o->interactive, N_("select a source interactively")),
		FLAG("all", &o->all, N_("fetch available directories")),
		FLAG("sealed-only", &o->sealed, N_("keep received content sealed")),
		FLAG("code", &o->code, N_("use an invitation code")),
		VALUE("name", &o->name, N_("alias"), N_("set local name"), single_value),
		VALUE("host", &o->host, N_("host"), N_("select a publisher"), single_value),
		VALUE("connect", &o->connect, N_("endpoint"), N_("join an invitation"), single_value),
		VALUE("file", &o->file, N_("path"), N_("fetch one file"), single_value),
		VALUE("dir", &o->dir, N_("path"), N_("fetch one directory"), single_value),
		VALUE("interface", &o->iface, N_("address"), N_("choose network interface"), single_value),
		VALUE("timeout", &o->timeout, N_("seconds"), N_("limit request time"), positive_u16),
		OPT_END()
	};
	const struct option empty[] = { OPT_END() };
	const struct option *opts;
	int end = 0, nr;

	if (add)
		opts = add_opts;
	else if (list)
		opts = list_opts;
	else if (clone)
		opts = clone_opts;
	else if (link)
		opts = link_opts;
	else if (invite)
		opts = invite_opts;
	else if (del || !strcmp(op, "clean"))
		opts = empty;
	else
		return XFILE_INVALID;

	/* Keep the subcommand for dispatch and preserve the API's exit codes. */
	parse_options_start(&ctx, argc - 1, argv + 1, NULL, opts,
			    PARSE_OPT_KEEP_ARGV0 | PARSE_OPT_KEEP_DASHDASH |
			    PARSE_OPT_NO_INTERNAL_HELP | PARSE_OPT_KEEP_UNKNOWN_OPT);
	if (parse_options_step(&ctx, opts, NULL) != PARSE_OPT_DONE)
		return XFILE_INVALID;
	nr = parse_options_end(&ctx);
	for (int i = 2; i <= nr; i++) {
		if (!end && !strcmp(argv[i], "--")) {
			end = 1;
			continue;
		}
		if ((!end && *argv[i] == '-') || !(add || del) || o->path)
			return XFILE_INVALID;
		o->path = argv[i];
	}
	if (list && o->timeout && !o->available)
		return XFILE_INVALID;
	if ((o->dir && o->file) || (o->local && (o->recipients || o->delegates)))
		return XFILE_INVALID;
	if ((link || clone) && o->all &&
	    (o->dir || o->file || o->connect || o->code || o->iface || o->interactive))
		return XFILE_INVALID;
	if (link) {
		if (o->auto_scope && (o->dir || o->file || o->all || o->stop || o->recipients))
			return XFILE_INVALID;
		if ((o->stop && argc != 3) || o->recipients > 1 ||
		    (o->recipients && !o->file && !o->dir))
			return XFILE_INVALID;
	}
	if (invite && (!!o->all == !!o->dir))
		return XFILE_INVALID;
	if (clone && (o->dir || o->file) &&
	    (o->interactive || o->connect || o->name || o->iface || o->code))
		return XFILE_INVALID;
	if ((o->connect && o->host) || ((add || del) && !o->path))
		return XFILE_INVALID;
	return 0;
}
