#include "builtin.h"
#include "parse-options.h"

int cmd_objects(int argc,
		const char **argv,
		const char *prefix,
		struct repository *repo UNUSED)
{
	const char * const objects_usage[] = {
		N_("git objects"),
		NULL,
	};
	struct option opts[] = {
		OPT_END(),
	};

	argc = parse_options(argc, argv, prefix, opts, objects_usage, 0);
	if (argc)
		usage(_("too many arguments"));

	return 0;
}
