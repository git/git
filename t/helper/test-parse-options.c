#include "test-tool.h"
#include "parse-options.h"
#include "strbuf.h"
#include "string-list.h"
#include "trace2.h"

static int boolean = 0;
static int integer = 0;
static unsigned long unsigned_integer = 0;
static int jobs;
static timestamp_t timestamp;
static int abbrev = 7;
static int verbose = -1; /* unspecified */
static int dry_run = 0, quiet = 0;
static char *string = NULL;
static char *file = NULL;
static int ambiguous;

static struct {
	int called;
	const char *arg;
	int unset;
} length_cb;

static int mode34_callback(const struct option *opt, const char *arg, int unset)
{
	if (unset)
		*(int *)opt->value = 0;
	else if (!strcmp(arg, "3"))
		*(int *)opt->value = 3;
	else if (!strcmp(arg, "4"))
		*(int *)opt->value = 4;
	else
		return error("invalid value for '%s': '%s'", "--mode34", arg);
	return 0;
}

static int length_callback(const struct option *opt, const char *arg, int unset)
{
	length_cb.called = 1;
	length_cb.arg = arg;
	length_cb.unset = unset;

	if (unset)
		return 1; /* do not support unset */

	*(int *)opt->value = strlen(arg);
	return 0;
}

static int number_callback(const struct option *opt, const char *arg, int unset)
{
	BUG_ON_OPT_NEG(unset);
	*(int *)opt->value = strtol(arg, NULL, 10);
	return 0;
}

static int collect_expect(const struct option *opt, const char *arg, int unset)
{
	struct string_list *expect;
	struct string_list_item *item;
	struct strbuf label = STRBUF_INIT;
	const char *colon;

	if (!arg || unset)
		die("malformed --expect option");

	expect = (struct string_list *)opt->value;
	colon = strchr(arg, ':');
	if (!colon)
		die("malformed --expect option, lacking a colon");
	strbuf_add(&label, arg, colon - arg);
	item = string_list_insert(expect, strbuf_detach(&label, NULL));
	if (item->util)
		die("malformed --expect option, duplicate %s", label.buf);
	item->util = (void *)arg;
	return 0;
}

__attribute__((format (printf,3,4)))
static void show(struct string_list *expect, int *status, const char *fmt, ...)
{
	struct string_list_item *item;
	struct strbuf buf = STRBUF_INIT;
	va_list args;

	va_start(args, fmt);
	strbuf_vaddf(&buf, fmt, args);
	va_end(args);

	if (!expect->nr)
		printf("%s\n", buf.buf);
	else {
		char *colon = strchr(buf.buf, ':');
		if (!colon)
			die("malformed output format, output lacking colon: %s", fmt);
		*colon = '\0';
		item = string_list_lookup(expect, buf.buf);
		*colon = ':';
		if (!item)
			; /* not among entries being checked */
		else {
			if (strcmp((const char *)item->util, buf.buf)) {
				printf("-%s\n", (char *)item->util);
				printf("+%s\n", buf.buf);
				*status = 1;
			}
		}
	}
	strbuf_release(&buf);
}

int cmd__parse_options(int argc, const char **argv)
{
	const char *prefix = "prefix/";
	const char *usage[] = {
		"test-tool parse-options <options>",
		"",
		"A helper function for the parse-options API.",
		NULL
	};
	struct string_list expect = STRING_LIST_INIT_NODUP;
	struct string_list list = STRING_LIST_INIT_NODUP;
	uint16_t u16 = 0;
	int16_t i16 = 0;

	struct option options[] = {
		OPT_BOOL(0, "yes", &boolean, "get a boolean"),
		OPT_BOOL('D', "no-doubt", &boolean, "begins with 'no-'"),
		{
			.type = OPTION_SET_INT,
			.short_name = 'B',
			.long_name = "no-fear",
			.value = &boolean,
			.precision = sizeof(boolean),
			.help = "be brave",
			.flags = PARSE_OPT_NOARG | PARSE_OPT_NONEG,
			.defval = 1,
		},
		OPT_COUNTUP('b', "boolean", &boolean, "increment by one"),
		OPT_BIT('4', "or4", &boolean,
			"bitwise-or boolean with ...0100", 4),
		OPT_NEGBIT(0, "neg-or4", &boolean, "same as --no-or4", 4),
		OPT_GROUP(""),
		OPT_INTEGER('i', "integer", &integer, "get a integer"),
		OPT_INTEGER(0, "i16", &i16, "get a 16 bit integer"),
		OPT_INTEGER('j', NULL, &integer, "get a integer, too"),
		OPT_UNSIGNED('u', "unsigned", &unsigned_integer, "get an unsigned integer"),
		OPT_UNSIGNED(0, "u16", &u16, "get a 16 bit unsigned integer"),
		OPT__JOBS('J', &jobs, "get a number of jobs"),
		OPT_SET_INT(0, "set23", &integer, "set integer to 23", 23),
		OPT_CMDMODE(0, "mode1", &integer, "set integer to 1 (cmdmode option)", 1),
		OPT_CMDMODE(0, "mode2", &integer, "set integer to 2 (cmdmode option)", 2),
		{
			.type = OPTION_CALLBACK,
			.long_name = "mode34",
			.value = &integer,
			.precision = sizeof(integer),
			.argh = "(3|4)",
			.help = "set integer to 3 or 4 (cmdmode option)",
			.flags = PARSE_OPT_CMDMODE,
			.callback = mode34_callback,
		},
		OPT_CALLBACK('L', "length", &integer, "str",
			"get length of <str>", length_callback),
		OPT_FILENAME('F', "file", &file, "set file to <file>"),
		OPT_GROUP("String options"),
		OPT_STRING('s', "string", &string, "string", "get a string"),
		OPT_STRING(0, "string2", &string, "str", "get another string"),
		OPT_STRING(0, "st", &string, "st", "get another string (pervert ordering)"),
		OPT_STRING('o', NULL, &string, "str", "get another string"),
		OPT_NOOP_NOARG(0, "obsolete"),
		OPT_SET_INT_F(0, "longhelp", &integer, "help text of this entry\n"
			      "spans multiple lines", 0, PARSE_OPT_NONEG),
		OPT_STRING_LIST(0, "list", &list, "str", "add str to list"),
		OPT_GROUP("Magic arguments"),
		OPT_NUMBER_CALLBACK(&integer, "set integer to NUM",
			number_callback),
		{
			.type = OPTION_COUNTUP,
			.short_name = '+',
			.value = &boolean,
			.precision = sizeof(boolean),
			.help = "same as -b",
			.flags = PARSE_OPT_NOARG | PARSE_OPT_NONEG | PARSE_OPT_NODASH,
		},
		{
			.type = OPTION_COUNTUP,
			.long_name = "ambiguous",
			.value = &ambiguous,
			.precision = sizeof(ambiguous),
			.help = "positive ambiguity",
			.flags = PARSE_OPT_NOARG | PARSE_OPT_NONEG,
		},
		{
			.type = OPTION_COUNTUP,
			.long_name = "no-ambiguous",
			.value = &ambiguous,
			.precision = sizeof(ambiguous),
			.help = "negative ambiguity",
			.flags = PARSE_OPT_NOARG | PARSE_OPT_NONEG,
		},
		OPT_GROUP("Standard options"),
		OPT__ABBREV(&abbrev),
		OPT__VERBOSE(&verbose, "be verbose"),
		OPT__DRY_RUN(&dry_run, "dry run"),
		OPT__QUIET(&quiet, "be quiet"),
		OPT_CALLBACK(0, "expect", &expect, "string",
			     "expected output in the variable dump",
			     collect_expect),
		OPT_GROUP("Alias"),
		OPT_STRING('A', "alias-source", &string, "string", "get a string"),
		OPT_ALIAS('Z', "alias-target", "alias-source"),
		OPT_HIDDEN_GROUP("Hidden options"),
		OPT_HIDDEN_BOOL(0, "hidden-bool", &boolean, "get a boolean"),
		OPT_INTEGER_F('k', "hidden-integer", &integer, "get a integer",
			      PARSE_OPT_HIDDEN),
		OPT_END(),
	};
	int ret = 0;

	trace2_cmd_name("_parse_");

	argc = parse_options(argc, (const char **)argv, prefix, options, usage, 0);

	if (length_cb.called) {
		const char *arg = length_cb.arg;
		int unset = length_cb.unset;
		show(&expect, &ret, "Callback: \"%s\", %d",
		     (arg ? arg : "not set"), unset);
	}
	show(&expect, &ret, "boolean: %d", boolean);
	show(&expect, &ret, "integer: %d", integer);
	show(&expect, &ret, "i16: %"PRIdMAX, (intmax_t) i16);
	show(&expect, &ret, "unsigned: %lu", unsigned_integer);
	show(&expect, &ret, "u16: %"PRIuMAX, (uintmax_t) u16);
	show(&expect, &ret, "jobs: %d", jobs);
	show(&expect, &ret, "timestamp: %"PRItime, timestamp);
	show(&expect, &ret, "string: %s", string ? string : "(not set)");
	show(&expect, &ret, "abbrev: %d", abbrev);
	show(&expect, &ret, "verbose: %d", verbose);
	show(&expect, &ret, "quiet: %d", quiet);
	show(&expect, &ret, "dry run: %s", dry_run ? "yes" : "no");
	show(&expect, &ret, "file: %s", file ? file : "(not set)");

	for (size_t i = 0; i < list.nr; i++)
		show(&expect, &ret, "list: %s", list.items[i].string);

	for (int i = 0; i < argc; i++)
		show(&expect, &ret, "arg %02d: %s", i, argv[i]);

	expect.strdup_strings = 1;
	string_list_clear(&expect, 0);
	string_list_clear(&list, 0);
	free(file);

	return ret;
}

static void print_args(int argc, const char **argv)
{
	int i;
	for (i = 0; i < argc; i++)
		printf("arg %02d: %s\n", i, argv[i]);
}

static int parse_options_flags__cmd(int argc, const char **argv,
				    enum parse_opt_flags test_flags)
{
	const char *usage[] = {
		"<...> cmd [options]",
		NULL
	};
	int opt = 0;
	const struct option options[] = {
		OPT_INTEGER('o', "opt", &opt, "an integer option"),
		OPT_END()
	};

	argc = parse_options(argc, argv, NULL, options, usage, test_flags);

	printf("opt: %d\n", opt);
	print_args(argc, argv);

	return 0;
}

static enum parse_opt_flags test_flags = 0;
static const struct option test_flag_options[] = {
	OPT_GROUP("flag-options:"),
	OPT_BIT(0, "keep-dashdash", &test_flags,
		"pass PARSE_OPT_KEEP_DASHDASH to parse_options()",
		PARSE_OPT_KEEP_DASHDASH),
	OPT_BIT(0, "stop-at-non-option", &test_flags,
		"pass PARSE_OPT_STOP_AT_NON_OPTION to parse_options()",
		PARSE_OPT_STOP_AT_NON_OPTION),
	OPT_BIT(0, "keep-argv0", &test_flags,
		"pass PARSE_OPT_KEEP_ARGV0 to parse_options()",
		PARSE_OPT_KEEP_ARGV0),
	OPT_BIT(0, "keep-unknown-opt", &test_flags,
		"pass PARSE_OPT_KEEP_UNKNOWN_OPT to parse_options()",
		PARSE_OPT_KEEP_UNKNOWN_OPT),
	OPT_BIT(0, "no-internal-help", &test_flags,
		"pass PARSE_OPT_NO_INTERNAL_HELP to parse_options()",
		PARSE_OPT_NO_INTERNAL_HELP),
	OPT_BIT(0, "subcommand-optional", &test_flags,
		"pass PARSE_OPT_SUBCOMMAND_OPTIONAL to parse_options()",
		PARSE_OPT_SUBCOMMAND_OPTIONAL),
	OPT_END()
};

int cmd__parse_options_flags(int argc, const char **argv)
{
	const char *usage[] = {
		"test-tool parse-options-flags [flag-options] cmd [options]",
		NULL
	};

	argc = parse_options(argc, argv, NULL, test_flag_options, usage,
			     PARSE_OPT_STOP_AT_NON_OPTION);

	if (!argc || strcmp(argv[0], "cmd")) {
		error("'cmd' is mandatory");
		usage_with_options(usage, test_flag_options);
	}

	return parse_options_flags__cmd(argc, argv, test_flags);
}

static int subcmd_one(int argc, const char **argv, const char *prefix UNUSED,
		      struct repository *repo UNUSED)
{
	printf("fn: subcmd_one\n");
	print_args(argc, argv);
	return 0;
}

static int subcmd_two(int argc, const char **argv, const char *prefix UNUSED,
		      struct repository *repo UNUSED)
{
	printf("fn: subcmd_two\n");
	print_args(argc, argv);
	return 0;
}

static int parse_subcommand__cmd(int argc, const char **argv,
				 enum parse_opt_flags test_flags)
{
	const char *usage[] = {
		"<...> cmd subcmd-one",
		"<...> cmd subcmd-two",
		NULL
	};
	parse_opt_subcommand_fn *fn = NULL;
	int opt = 0;
	struct option options[] = {
		OPT_GROUP("Subcommands"),
		OPT_SUBCOMMAND_F("subcmd-one", &fn, subcmd_one, "the first subcommand", 0),
		OPT_SUBCOMMAND("subcmd-two", &fn, subcmd_two),
		OPT_GROUP("Options"),
		OPT_INTEGER('o', "opt", &opt, "an integer option"),
		OPT_END()
	};

	if (test_flags & PARSE_OPT_SUBCOMMAND_OPTIONAL)
		fn = subcmd_one;
	argc = parse_options(argc, argv, NULL, options, usage, test_flags);

	printf("opt: %d\n", opt);

	return fn(argc, argv, NULL, NULL);
}

int cmd__parse_subcommand(int argc, const char **argv)
{
	const char *usage[] = {
		"test-tool parse-subcommand [flag-options] cmd <subcommand>",
		NULL
	};

	argc = parse_options(argc, argv, NULL, test_flag_options, usage,
			     PARSE_OPT_STOP_AT_NON_OPTION);

	if (!argc || strcmp(argv[0], "cmd")) {
		error("'cmd' is mandatory");
		usage_with_options(usage, test_flag_options);
	}

	return parse_subcommand__cmd(argc, argv, test_flags);
}

static enum parse_opt_result early_ll_callback(struct parse_opt_ctx_t *ctx UNUSED,
					       const struct option *opt UNUSED,
					       const char *arg UNUSED,
					       int unset UNUSED)
{
	return 0;
}

static int show_early_option(const struct option *opt, const char *value,
			     bool unset, int pos, void *data)
{
	int *stop_at_found = data;

	printf("found: %s at %d", opt->long_name, pos);
	if (unset)
		printf(" unset");
	if (value)
		printf(" value: %s", value);
	putchar('\n');
	return *stop_at_found;
}

int cmd__early_scan_options(int argc, const char **argv)
{
	char *a_string = NULL;
	int an_int = 0, a_bool = 0, a_short = 0;

	const struct option option[] = {
		OPT_GROUP("early scan test options"),
		OPT_BOOL_F(0, "wanted", &a_bool,
			   "wanted option taking no value",
			   PARSE_OPT_EARLY),
		OPT_STRING_F(0, "wanted-value", &a_string, "str",
			     "wanted option taking a value",
			     PARSE_OPT_EARLY),
		OPT_STRING(0, "skipped-value", &a_string, "str",
			   "option whose value has to be skipped"),
		OPT_ALIAS(0, "alias-of-skipped", "skipped-value"),
		OPT_INTEGER(0, "number", &an_int,
			    "option taking an integer value"),
		OPT_STRING_F(0, "optarg", &a_string, "str",
			     "option with an optional value",
			     PARSE_OPT_OPTARG),
		OPT_STRING_F(0, "lastarg", &a_string, "str",
			     "option with a last argument default",
			     PARSE_OPT_LASTARG_DEFAULT),
		OPT_STRING_F(0, "early-optarg", &a_string, "str",
			     "early option with an optional value",
			     PARSE_OPT_EARLY | PARSE_OPT_OPTARG),
		OPT_STRING_F(0, "early-lastarg", &a_string, "str",
			     "early option with a last argument default",
			     PARSE_OPT_EARLY | PARSE_OPT_LASTARG_DEFAULT),
		OPT_BOOL_F(0, "no-early", &a_bool,
			   "early option whose name starts with 'no-'",
			   PARSE_OPT_EARLY),
		OPT_BOOL('s', NULL, &a_short, "short only option"),
		{
			.type = OPTION_LOWLEVEL_CALLBACK,
			.long_name = "low-level",
			.help = "option with a low-level callback",
			.flags = PARSE_OPT_NOARG | PARSE_OPT_NONEG,
			.ll_callback = early_ll_callback,
		},
		{
			.type = OPTION_CALLBACK,
			.long_name = "ll-value",
			.argh = "str",
			.help = "option with a value and a low-level callback",
			.flags = PARSE_OPT_NONEG,
			.ll_callback = early_ll_callback,
		},
		OPT_END()
	};

	enum early_scan_flags flags = 0;
	int stop_at_found = 0;
	int stopped;

	while (argc > 1 && *argv[1] == '-') {
		if (!strcmp(argv[1], "--stop-at-non-option"))
			flags |= EARLY_SCAN_STOP_AT_NON_OPTION;
		else if (!strcmp(argv[1], "--stop-at-found"))
			stop_at_found = 1;
		else
			break;
		argc--;
		argv++;
	}

	stopped = early_scan_options(argc - 1, argv + 1, option, flags,
				     show_early_option, &stop_at_found);
	printf("stopped at: %d of %d\n", stopped, argc - 1);

	return 0;
}
