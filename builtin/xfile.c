#include "builtin.h"
#include "abspath.h"
#include "exec-cmd.h"
#include "gettext.h"
#include "strbuf.h"
#include "strvec.h"
#include "xfile/cli/api.h"
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

static const char xfile_quick_help[] =
	"Share working files directly between devices in the same Git project.\n"
	"\n"
	"  In two checkouts with the same origin, on the publisher:\n"
	"    git xfile add xfdoc\n"
	"    git xfile link                       Offer eligible directories.\n"
	"  For just one file, use these two commands instead:\n"
	"    git xfile add -- model.step\n"
	"    git xfile link --file=model.step\n"
	"  On the receiver:\n"
	"    git xfile clone                      Select the invitation and item.\n"
	"  Compare both fingerprints before confirming on each device.\n"
	"  Keep the publisher running until done. Stop sharing with Ctrl-C.\n"
	"\n"
	"  Already paired? Use your paired names for alpha and beta:\n"
	"    git xfile link --file=model.step --to=beta\n"
	"    git xfile list --available\n"
	"    git xfile clone --host=alpha --file=model.step\n"
	"Use git xfile list to see local entries, or git xfile --help-all for all options.";

static const char xfile_usage[] =
	"usage: git xfile add [--dry-run] [--to=<device>...] [--serve-via=<device>...] [--local-only] [--ttl=<duration>] -- <path>\n"
	"   or: git xfile config [(stun | turn) [<host>:<port> | off]]\n"
	"   or: git xfile id\n"
	"   or: git xfile del -- <path>\n"
	"   or: git xfile clean\n"
	"   or: git xfile link (--dir=<path> | --file=<path>) [--to=<paired-device>]\n"
	"   or: git xfile link [--dir=<path> | --all | --auto] [--name=<alias>] [--foreground] | --stop\n"
	"   or: git xfile link --file=<path> --to=<device-id-or-paired-alias> [--name=<alias>] [--foreground]\n"
	"   or: git xfile clone [--timeout=<seconds>] [--host=<name-or-address>] [--dir=<path> | --all] [--sealed-only]\n"
	"   or: git xfile list [--available [--timeout=<seconds>]] [--json]\n"
	"   or: git xfile invite (--dir=<path> | --all) [--name=<alias>] [--interface=<IPv4-or-none>] [--port=<port>] [--data-port=<port>] [--code]\n"
	"   or: git xfile clone [--timeout=<seconds>] [--interactive] [--connect=tcp:<IPv4>:<port>] [--name=<alias>] [--interface=<IPv4-or-none>] [--code]\n"
	"   or: git xfile clone [--timeout=<seconds>] [--host=<name-or-address>] [--dir=<name> | --file=<path>] [--sealed-only]";

static const char xfile_link_help[] =
	"A direct link without --to pairs one device in a terminal.\n"
	"With a discovery backend, --auto restores the default directory selection.\n"
	"link --all and invite --all skip private directories. Use --dir for an explicit grant.";

static const char service_usage[] =
	"usage: git xfile--service identity init\n"
	"   or: git xfile--service hub init --origin=<url> --endpoint=tcp:<host>:<port> --bundle=<file>\n"
	"   or: git xfile--service hub enroll --bundle=<file>\n"
	"   or: git xfile--service hub run --listen=tcp:<address>:<port>\n"
	"   or: git xfile--service identity show\n"
	"   or: git xfile--service audit [--json]\n"
	"   or: git xfile--service config check --file <profile>\n"
	"   or: git xfile--service config import --file <profile>\n"
	"   or: git xfile--service run --role=peer\n"
	"   or: git xfile--service run --role=relay --listen=<endpoint>\n"
	"   or: git xfile--service gc\n"
	"   or: git xfile--service protect release -- <path>";

#ifndef _WIN32
/*
 * The engine owns repository setup, including the caller's subdirectory.
 * Only use an absolute Git exec directory. Never search the worktree or
 * PATH for a program that can request device credentials.
 */
static int sibling_engine(struct strbuf *path)
{
#ifdef __APPLE__
	char executable[PATH_MAX];
	uint32_t len = sizeof(executable);

	if (_NSGetExecutablePath(executable, &len) ||
	    !strbuf_realpath(path, executable, 0))
		return 0;
#elif defined(__linux__)
	if (!strbuf_realpath(path, "/proc/self/exe", 0))
		return 0;
#else
	return 0;
#endif
	strbuf_setlen(path, strrchr(path->buf, '/') - path->buf);
	strbuf_addstr(path, "/xfile-engine");
	return !access(path->buf, X_OK);
}

static int run_engine(const char *command, const char **argv)
{
	const char *dir = git_exec_path();
	struct strvec args = STRVEC_INIT;
	struct strbuf sibling = STRBUF_INIT;

	if (!is_absolute_path(dir))
		return error(_("XFile requires an absolute Git exec path"));
	if (access(dir, F_OK) && errno == ENOENT && sibling_engine(&sibling))
		strvec_push(&args, sibling.buf);
	else
		strvec_pushf(&args, "%s/xfile-engine", dir);
	strbuf_release(&sibling);
	strvec_pushl(&args, XFILE_ENGINE_API, command, NULL);
	strvec_pushv(&args, argv + 1);
	execv(args.v[0], (char *const *)args.v);
	error_errno(_("cannot start XFile engine '%s'"), args.v[0]);
	strvec_clear(&args);
	return 5;
}
#endif

int cmd_xfile(int argc, const char **argv, const char *prefix, struct repository *repo)
{
	if (argc == 2 && !strcmp(argv[1], "--version")) {
		puts("git xfile 1.4-dev.7");
		return 0;
	}
	if (argc <= 1 || (argc == 2 && !strcmp(argv[1], "-h"))) {
		if (argc == 2)
			printf("%s\n\n", xfile_usage);
		puts(xfile_quick_help);
		return argc <= 1 ? 2 : 0;
	}
	if (argc == 2 && !strcmp(argv[1], "id")) {
		const char *identity[] = { "xfile--service", "identity", "show", NULL };
		return cmd_xfile_service(3, identity, prefix, repo);
	}
	if (argc == 2 && !strcmp(argv[1], "--help-all")) {
		printf("%s\n\n%s\n", xfile_usage, xfile_link_help);
		return 0;
	}
#ifdef _WIN32
	return error("native Windows XFile transfers are unavailable; run the XFile-enabled Linux Git in a WSL 2 distribution and its Linux working tree");
#else
	return run_engine("xfile", argv);
#endif
}

int cmd_xfile_service(int argc, const char **argv, const char *prefix UNUSED,
		      struct repository *repo UNUSED)
{
	if (argc < 2 || (argc == 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help-all")))) {
		puts(service_usage);
		return argc < 2 ? 2 : 0;
	}
#ifdef _WIN32
	return error("native Windows XFile device services are unavailable; use the XFile-enabled Linux Git in the same WSL 2 distribution as the working tree");
#else
	return run_engine("xfile--service", argv);
#endif
}
