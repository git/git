#include "builtin.h"
#include "config.h"
#include "environment.h"
#include "gettext.h"
#include "hex.h"
#include "list-objects-filter-options.h"
#include "object-name.h"
#include "odb.h"
#include "oid-array.h"
#include "parse-options.h"
#include "replace-object.h"
#include "strbuf.h"

#define OBJECTS_PACK_USAGE \
	N_("git objects pack [--progress[=<verbosity>]] [--include-tag] [--shallow]\n" \
	   "                 [--shallow-boundary=<object-id>] [--thin] [--delta-base-offset]\n" \
	   "                 [--filter=<filter-spec>] [--[no-]walk] < <rev-list>")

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

int cmd_objects(int argc,
		const char **argv,
		const char *prefix,
		struct repository *repo)
{
	const char * const objects_usage[] = {
		OBJECTS_PACK_USAGE,
		NULL,
	};
	parse_opt_subcommand_fn *fn = NULL;
	struct option opts[] = {
		OPT_SUBCOMMAND("pack", &fn, cmd_objects_pack),
		OPT_END(),
	};

	repo_config(repo, git_default_config, NULL);

	argc = parse_options(argc, argv, prefix, opts, objects_usage, 0);
	return fn(argc, argv, prefix, repo);
}
