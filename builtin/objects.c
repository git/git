#include "builtin.h"
#include "commit.h"
#include "config.h"
#include "environment.h"
#include "fsck.h"
#include "gettext.h"
#include "hex.h"
#include "list-objects-filter-options.h"
#include "object-name.h"
#include "odb.h"
#include "odb/transaction.h"
#include "oid-array.h"
#include "parse-options.h"
#include "replace-object.h"
#include "strbuf.h"

#define OBJECTS_PACK_USAGE \
	N_("git objects pack [--progress[=<verbosity>]] [--include-tag] [--shallow]\n" \
	   "                 [--shallow-boundary=<object-id>] [--thin] [--delta-base-offset]\n" \
	   "                 [--filter=<filter-spec>] [--[no-]walk] < <rev-list>")

#define OBJECTS_UNPACK_USAGE \
	N_("git objects unpack [--verify] [-n | --dry-run] [--max-input-size=<size>]")

#define OBJECTS_OPTIMIZE_USAGE \
	N_("git objects optimize [--strategy=<strategy>] [--[no-]progress] [--auto]")

#define OBJECTS_VERIFY_USAGE \
	N_("git objects verify [--strict] [--[no-]progress]")

static void read_pack_boundaries(struct repository *repo,
				 struct odb_generate_pack_options *opts)
{
	struct repo_config_values *cfg = repo_config_values(repo);
	struct strbuf line = STRBUF_INIT;
	int save_warning;

	save_warning = cfg->warn_on_object_refname_ambiguity;
	cfg->warn_on_object_refname_ambiguity = 0;

	while (strbuf_getline(&line, stdin) != EOF) {
		struct oid_array *array;
		struct object_id oid;
		const char *p;

		if (skip_prefix(line.buf, "^", &p)) {
			if (opts->flags & ODB_GENERATE_PACK_NO_WALK)
				die(_("cannot exclude revision '%s' with '%s'"),
				    line.buf, "--no-walk");
			array = &opts->haves;
		} else {
			array = &opts->wants;
			p = line.buf;
		}

		if (repo_get_oid(repo, p, &oid))
			die(_("bad revision '%s'"), line.buf);
		oid_array_append(array, &oid);
	}

	cfg->warn_on_object_refname_ambiguity = save_warning;
	strbuf_release(&line);
}

struct cmd_objects_pack_data {
	struct repository *repo;
	struct odb_generate_pack_options *opts;
};

static int parse_progress_option(const struct option *opt, const char *value, int unset)
{
	struct cmd_objects_pack_data *data = opt->value;

	if (unset)
		data->opts->progress = ODB_GENERATE_PACK_PROGRESS_NONE;
	else if (!value)
		data->opts->progress = ODB_GENERATE_PACK_PROGRESS_STANDARD;
	else if (!strcmp(value, "none"))
		data->opts->progress = ODB_GENERATE_PACK_PROGRESS_NONE;
	else if (!strcmp(value, "standard"))
		data->opts->progress = ODB_GENERATE_PACK_PROGRESS_STANDARD;
	else if (!strcmp(value, "verbose"))
		data->opts->progress = ODB_GENERATE_PACK_PROGRESS_VERBOSE;
	else
		return error(_("invalid value for '%s': '%s'"), "--progress", value);

	return 0;
}

static int parse_shallow_boundary(const struct option *opt, const char *value, int unset)
{
	struct cmd_objects_pack_data *data = opt->value;

	if (unset) {
		oid_array_clear(&data->opts->shallows);
	} else {
		struct object_id oid;
		const char *end;

		if (parse_oid_hex_algop(value, &oid, &end, data->repo->hash_algo) || *end)
			return error(_("not an object name: '%s'"), value);
		oid_array_append(&data->opts->shallows, &oid);
	}

	return 0;
}

static int cmd_objects_pack(int argc,
			    const char **argv,
			    const char *prefix,
			    struct repository *repo)
{
	const char * const objects_pack_usage[] = {
		OBJECTS_PACK_USAGE,
		NULL,
	};
	struct odb_generate_pack_options pack_opts = {
		.wants = OID_ARRAY_INIT,
		.haves = OID_ARRAY_INIT,
		.shallows = OID_ARRAY_INIT,
		.progress = ODB_GENERATE_PACK_PROGRESS_STANDARD,
	};
	struct list_objects_filter_options filter_options = LIST_OBJECTS_FILTER_INIT;
	struct cmd_objects_pack_data data = {
		.repo = repo,
		.opts = &pack_opts,
	};
	struct option opts[] = {
		OPT_CALLBACK_F(0, "progress", &data, N_("verbosity"),
			       N_("whether progress should be reported"),
			       PARSE_OPT_OPTARG, parse_progress_option),
		OPT_BIT(0, "include-tag", &pack_opts.flags,
			N_("include tag objects that refer to objects to be packed"),
			ODB_GENERATE_PACK_INCLUDE_TAG),
		OPT_BIT(0, "shallow", &pack_opts.flags,
			N_("create packs suitable for shallow fetches"), ODB_GENERATE_PACK_SHALLOW),
		OPT_CALLBACK(0, "shallow-boundary", &data, N_("object-id"),
			     N_("cut off history of the pack at the given shallow boundaries"),
			     parse_shallow_boundary),
		OPT_BIT(0, "thin", &pack_opts.flags,
			N_("create thin packs"), ODB_GENERATE_PACK_THIN),
		OPT_BIT(0, "delta-base-offset", &pack_opts.flags,
			N_("use OFS_DELTA objects"), ODB_GENERATE_PACK_OFS_DELTA),
		OPT_PARSE_LIST_OBJECTS_FILTER(&filter_options),
		OPT_BIT(0, "no-walk", &pack_opts.flags,
			N_("do not include objects reachable from specified objects"),
			ODB_GENERATE_PACK_NO_WALK),
		OPT_END(),
	};
	struct odb_pack_generator *generator = NULL;
	int ret;

	argc = parse_options(argc, argv, prefix, opts, objects_pack_usage, 0);
	if (argc)
		usage(_("command does not accept positional parameters"));

	if (pack_opts.flags & ODB_GENERATE_PACK_NO_WALK) {
		die_for_incompatible_opt2(1, "--no-walk",
					  pack_opts.flags & ODB_GENERATE_PACK_THIN,
					  "--thin");
		die_for_incompatible_opt2(1, "--no-walk",
					  pack_opts.flags & ODB_GENERATE_PACK_SHALLOW,
					  "--shallow");
		die_for_incompatible_opt2(1, "--no-walk",
					  pack_opts.shallows.nr,
					  "--shallow-boundary");
		die_for_incompatible_opt2(1, "--no-walk",
					  filter_options.choice,
					  "--filter");
	}

	if (filter_options.choice)
		pack_opts.filter_spec = expand_list_objects_filter_spec(&filter_options);

	disable_replace_refs();

	read_pack_boundaries(repo, &pack_opts);

	ret = odb_generate_pack(repo->objects, &generator, &pack_opts);
	if (ret < 0)
		goto out;

	ret = odb_pack_generator_finish(generator);
	if (ret < 0)
		goto out;

	ret = 0;

out:
	odb_generate_pack_options_release(&pack_opts);
	list_objects_filter_release(&filter_options);
	return ret;
}

static int cmd_objects_unpack(int argc,
			      const char **argv,
			      const char *prefix,
			      struct repository *repo)
{
	const char * const objects_unpack_usage[] = {
		OBJECTS_UNPACK_USAGE,
		NULL,
	};
	struct odb_transaction_write_pack_opts write_pack_opts = {
		.fsck_msg_types = "",
	};
	int dry_run = 0;
	struct option opts[] = {
		OPT_BOOL(0, "verify", &write_pack_opts.fsck_objects,
			 N_("whether to verify unpacked objects")),
		OPT__DRY_RUN(&dry_run,
			     N_("check the packfile without writing any objects")),
		OPT_INTEGER(0, "max-input-size", &write_pack_opts.max_input_size,
			    N_("maximum size of the packfile in bytes")),
		OPT_END(),
	};
	struct strbuf errbuf = STRBUF_INIT;
	struct odb_transaction *tx = NULL;
	int ret;

	argc = parse_options(argc, argv, prefix, opts, objects_unpack_usage, 0);
	if (argc)
		usage(_("command does not accept positional parameters"));

	if (write_pack_opts.max_input_size < 0)
		die(_("value for '%s' cannot be negative"), "--max-input-size");

	ret = odb_transaction_begin(repo->objects, &tx, 0);
	if (ret < 0)
		goto out;

	ret = odb_transaction_write_pack(tx, 0, &errbuf, &write_pack_opts);
	if (ret < 0) {
		error(_("could not unpack objects: %s"), errbuf.buf);
		goto out;
	}

	/*
	 * In dry-run mode we have fully ingested and checked the packfile by
	 * now, but we never commit the transaction. Its objects are thus
	 * discarded when the transaction is finalized.
	 */
	if (!dry_run) {
		odb_transaction_commit_and_finalize_or_die(tx);
		tx = NULL;
	}

	ret = 0;

out:
	odb_transaction_finalize(tx);
	strbuf_release(&errbuf);
	return ret;
}

static int parse_optimization_strategy(const struct option *opt,
				       const char *value, int unset)
{
	struct odb_optimize_options *opts = opt->value;

	BUG_ON_OPT_NEG(unset);

	if (!strcmp(value, "gc")) {
		opts->strategy = ODB_OPTIMIZE_GC;
	} else if (!strcmp(value, "geometric")) {
		opts->strategy = ODB_OPTIMIZE_GEOMETRIC;
	} else {
		return error(_("unknown optimization strategy '%s'"), value);
	}

	return 0;
}

static int cmd_objects_optimize(int argc,
				const char **argv,
				const char *prefix,
				struct repository *repo)
{
	const char * const objects_optimize_usage[] = {
		OBJECTS_OPTIMIZE_USAGE,
		NULL,
	};
	struct odb_optimize_options optimize_opts;
	struct option opts[] = {
		OPT_BIT(0, "auto", &optimize_opts.flags,
			N_("only optimize objects as needed"), ODB_OPTIMIZE_AUTO),
		OPT_BIT(0, "progress", &optimize_opts.flags,
			N_("whether progress should be reported"), ODB_OPTIMIZE_VERBOSE),
		OPT_CALLBACK_F(0, "strategy", &optimize_opts, N_("strategy"),
			       N_("strategy to use for optimizing objects"),
			       PARSE_OPT_NONEG, parse_optimization_strategy),
		OPT_END(),
	};
	int ret;

	odb_optimize_options_init(&optimize_opts, repo);
	optimize_opts.flags = ODB_OPTIMIZE_VERBOSE;
	optimize_opts.strategy = ODB_OPTIMIZE_GEOMETRIC;

	argc = parse_options(argc, argv, prefix, opts, objects_optimize_usage, 0);
	if (argc)
		usage(_("command does not accept positional parameters"));

	if ((optimize_opts.flags & ODB_OPTIMIZE_AUTO) &&
	    !odb_optimize_required(repo->objects, &optimize_opts)) {
		ret = 0;
		goto out;
	}

	ret = odb_optimize(repo->objects, &optimize_opts);

out:
	odb_optimize_options_release(&optimize_opts);
	return ret;
}

static int verify_object_cb(const struct object_id *oid, enum object_type type,
			    unsigned long size, void *buf, int *eaten UNUSED,
			    void *payload)
{
	struct fsck_options *opts = payload;
	if (fsck_buffer(oid, type, buf, size, opts))
		return -1;
	return 0;
}

static int cmd_objects_verify(int argc,
			      const char **argv,
			      const char *prefix,
			      struct repository *repo)
{
	const char * const objects_verify_usage[] = {
		OBJECTS_VERIFY_USAGE,
		NULL,
	};
	struct fsck_options object_opts;
	struct odb_fsck_options fsck_opts = {
		.flags = ODB_FSCK_FULL | ODB_FSCK_PROGRESS,
		.object_cb = verify_object_cb,
		.object_payload = &object_opts,
	};
	struct option opts[] = {
		OPT_BOOL(0, "strict", &object_opts.strict, N_("enable stricter checking")),
		OPT_BIT(0, "progress", &fsck_opts.flags,
			N_("show a progress meter"), ODB_FSCK_PROGRESS),
		OPT_END(),
	};
	int ret;

	fsck_options_init(&object_opts, repo, FSCK_OPTIONS_DEFAULT);

	argc = parse_options(argc, argv, prefix, opts, objects_verify_usage, 0);
	if (argc)
		usage(_("command does not accept positional parameters"));

	disable_replace_refs();
	repo->fetch_if_missing = 0;
	save_commit_buffer = 0;

	repo_config(repo, git_fsck_config, &object_opts);

	ret = odb_fsck(repo->objects, &fsck_opts);
	if (fsck_finish(&object_opts))
		ret = -1;

	fsck_options_clear(&object_opts);
	return ret;
}

int cmd_objects(int argc,
		const char **argv,
		const char *prefix,
		struct repository *repo)
{
	const char * const objects_usage[] = {
		OBJECTS_OPTIMIZE_USAGE,
		OBJECTS_PACK_USAGE,
		OBJECTS_UNPACK_USAGE,
		OBJECTS_VERIFY_USAGE,
		NULL,
	};
	parse_opt_subcommand_fn *fn = NULL;
	struct option opts[] = {
		OPT_SUBCOMMAND("optimize", &fn, cmd_objects_optimize),
		OPT_SUBCOMMAND("pack", &fn, cmd_objects_pack),
		OPT_SUBCOMMAND("unpack", &fn, cmd_objects_unpack),
		OPT_SUBCOMMAND("verify", &fn, cmd_objects_verify),
		OPT_END(),
	};

	repo_config(repo, git_default_config, NULL);

	argc = parse_options(argc, argv, prefix, opts, objects_usage, 0);
	return fn(argc, argv, prefix, repo);
}
