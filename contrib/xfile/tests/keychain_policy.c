/* SPDX-License-Identifier: GPL-2.0-only */
/* Offline policy tests. The in-memory Keychain double is linked only to
 * this test binary. Run in an empty disposable directory. */
#define _POSIX_C_SOURCE 200809L
#include "xfpair-store.h"
#include "xfkeychain.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "failed at line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static struct {
	char account[33];
	unsigned char key[32];
} entries[3];
static size_t nentries;
static int blocked, read_calls, add_calls;

int xk_supported(void) { return 1; }
enum xk_result xk_read(const char *account, unsigned char key[32])
{
	size_t i;
	read_calls++;
	if (blocked)
		return XK_DENIED;
	for (i = 0; i < nentries; i++)
		if (!strcmp(account, entries[i].account)) {
			memcpy(key, entries[i].key, 32);
			return XK_OK;
		}
	return XK_ABSENT;
}
enum xk_result xk_add(const char *account, const unsigned char key[32])
{
	size_t i;
	add_calls++;
	if (blocked)
		return XK_DENIED;
	for (i = 0; i < nentries; i++)
		if (!strcmp(account, entries[i].account))
			return XK_DUPLICATE;
	CHECK(nentries < 3 && strlen(account) == 32);
	memcpy(entries[nentries].account, account, 33);
	memcpy(entries[nentries++].key, key, 32);
	return XK_OK;
}
static void private_file(const char *path, const unsigned char key[32])
{
	int fd=open(path,O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0 && write(fd,key,32)==32 && !close(fd));
}
static void path_for(char *path, size_t cap, const char *cwd, const char *name)
{
	int n = snprintf(path,cap,"%s/%s",cwd,name);
	CHECK(n>0 && (size_t)n<cap);
}

static void use_test_account(const char *cwd, const char *name, char unlock[XV_PATH])
{
	char user_home[XV_PATH];

	path_for(user_home, sizeof(user_home), cwd, name);
	CHECK(!mkdir(user_home, 0700) && !setenv("HOME", user_home, 1));
	CHECK(!unsetenv("XFILE_HOME") && !unsetenv("XFILE_UNLOCK_BACKEND") &&
	      !unsetenv("XFILE_UNLOCK_FILE"));
	path_for(unlock, XV_PATH, user_home, ".xfile-device-unlock");
}

static void test_default_backends(const char *cwd)
{
	unsigned char raw[32], first[32], current[32];
	char unlock[XV_PATH], local[XV_PATH], state_parent[XV_PATH], alternate[XV_PATH], selected[XV_PATH];
	int creates = add_calls;
	int reads;

	use_test_account(cwd, "auto-keychain", unlock);
	path_for(local, sizeof(local), getenv("HOME"), ".local");
	path_for(state_parent, sizeof(state_parent), local, "state");
	path_for(alternate, sizeof(alternate), getenv("HOME"), ".git-xfile-state");
	CHECK(!mkdir(local, 0700) && !mkdir(state_parent, 0700) && !chmod(state_parent, 0775));
	CHECK(!xp_bootstrap(1) && add_calls == creates + 1);
	CHECK(!xp_home(selected) && !strcmp(selected, alternate));
	CHECK(!chmod(state_parent, 0755));
	CHECK(access(unlock, F_OK) < 0 && !xp_load_secret(first));
	CHECK(!xp_bootstrap(1) && add_calls == creates + 1);

	/* Even a matching recovery file cannot bypass a denied Keychain read. */
	private_file(unlock, entries[nentries - 1].key);
	blocked = 1;
	CHECK(xp_bootstrap(1) == 4 && xp_load_secret(current) == 4);
	blocked = 0;
	CHECK(!xp_bootstrap(1) && !xp_load_secret(current));
	CHECK(!memcmp(first, current, sizeof(first)) && add_calls == creates + 1);

	/* A dev.2 identity with the standard file path needs no exports. */
	use_test_account(cwd, "legacy-file", unlock);
	CHECK(!xf_random(raw, sizeof(raw)));
	private_file(unlock, raw);
	reads = read_calls;
	CHECK(!setenv("XFILE_UNLOCK_BACKEND", "file", 1));
	CHECK(!setenv("XFILE_UNLOCK_FILE", unlock, 1));
	CHECK(!xp_ident(1) && !xp_load_secret(first));
	CHECK(!unsetenv("XFILE_UNLOCK_FILE") && !unsetenv("XFILE_UNLOCK_BACKEND"));
	CHECK(!xp_bootstrap(1) && !xp_load_secret(current));
	CHECK(!memcmp(first, current, sizeof(first)));
	CHECK(add_calls == creates + 1 && read_calls == reads);

	CHECK(!unlink(unlock) && xp_bootstrap(1) == 4);
	CHECK(access(unlock, F_OK) < 0 && add_calls == creates + 1);
}

static void test_pair_profiles(const char *cwd)
{
	char root[XV_PATH], unlock[XV_PATH], state[XV_PATH], name[73], file[XV_PATH];
	unsigned char keys[3][32] = { { 1 }, { 2 }, { 3 } };
	unsigned char hash[32], other[16] = { 57 };
	struct xp_profile base, live, proposed;
	const char *route = "tcp:127.0.0.1:7362";
	pid_t pid;
	int fd, status;
	struct stat st;
	use_test_account(cwd, "pair-user", unlock);
	CHECK(!setenv("XFILE_UNLOCK_BACKEND", "file", 1) && !xp_bootstrap(1));
	path_for(root, sizeof(root), cwd, "pair-project");
	CHECK(!mkdir(root, 0700));
	CHECK(!xp_pair_prepare(root, NULL, route, NULL, &base) && !base.pair_existing);
	CHECK(!xp_pair_prepare(root, NULL, route, base.workspace, &proposed));
	CHECK(!strcmp(base.name, proposed.name));
	CHECK(!xp_pair_check(&base, "Receiver", keys[0], "receive:only"));
	CHECK(!xp_pair_prepare(root, NULL, route, base.workspace, &proposed) && !proposed.pair_existing);
	CHECK(!xp_pair_merge(&base, "Receiver", keys[0], "receive:only"));
	CHECK(!xp_pair_prepare(root, NULL, route, NULL, &live) && live.pair_existing && live.count == 1);
	CHECK(xp_pair_prepare(root, NULL, route, other, &proposed) == 3);
	CHECK(xp_pair_check(&live, "Receiver", keys[1], route) == 3);
	CHECK(xp_pair_merge(&live, "Receiver", keys[1], route) == 3);
	CHECK(xp_pair_merge(&live, "Different", keys[0], route) == 3);
	CHECK(!xp_pair_check(&live, "Receiver", keys[0], route));
	CHECK(!xp_pair_prepare(root, NULL, route, NULL, &proposed) &&
	      !strcmp(proposed.nodes[0].endpoint, "receive:only"));
	CHECK(!xp_pair_merge(&live, "Receiver", keys[0], route));
	CHECK(!xp_pair_merge(&live, "Receiver", keys[0], "receive:only"));
	CHECK(!xp_pair_prepare(root, NULL, route, NULL, &live));
	CHECK(live.count == 1 && !strcmp(live.nodes[0].endpoint, route));
	CHECK(xp_pair_merge(&live, "Receiver", keys[0], "tcp:127.0.0.1:8000") == 3);

	pid = fork();
	CHECK(pid >= 0);
	if (!pid)
		_exit(xp_pair_merge(&live, "Studio", keys[1], route));
	CHECK(!xp_pair_merge(&live, "Laptop", keys[2], route));
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
	CHECK(!xp_pair_prepare(root, NULL, route, NULL, &live) && live.count == 3);
	CHECK(!xp_home(state));
	memcpy(name, "profile-", 8);
	xf_sha256(root, strlen(root), hash);
	xp_hex(hash, 32, name + 8);
	path_for(file, sizeof(file), state, name);
	CHECK(!lstat(file, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
	CHECK(!unlink(file));
	CHECK(xp_pair_merge(&live, "Receiver", keys[0], route) && access(file, F_OK) < 0);
	CHECK(!symlink(unlock, file) && xp_pair_prepare(root, NULL, route, NULL, &proposed));
	CHECK(!lstat(file, &st) && S_ISLNK(st.st_mode));
	CHECK(!unlink(file));
	fd = open(file, O_CREAT | O_WRONLY | O_EXCL, 0600);
	CHECK(fd >= 0 && write(fd, "broken", 6) == 6 && !close(fd));
	CHECK(xp_pair_prepare(root, NULL, route, NULL, &proposed));
	CHECK(xp_pair_merge(&base, "Receiver", keys[0], route));
	CHECK(!lstat(file, &st) && st.st_size == 6);
	puts("PASS pinned profile merge, reverse enrollment, concurrent enrollment and damaged profile refusal");
}

int main(void)
{
	unsigned char raw[32], wrong[32], old_secret[32], current[32];
	char home[XV_PATH], good[XV_PATH], bad[XV_PATH], second[XV_PATH], cwd[XV_PATH];
	int creates;
	CHECK(getcwd(cwd,sizeof(cwd)));
	path_for(home,sizeof(home),cwd,"old-state");
	path_for(second,sizeof(second),cwd,"fresh-state");
	path_for(good,sizeof(good),cwd,"recovery");
	path_for(bad,sizeof(bad),cwd,"wrong");
	CHECK(!xf_random(raw,32) && !xf_random(wrong,32));
	private_file(good,raw);private_file(bad,wrong);
	CHECK(!setenv("XFILE_HOME",home,1) && !setenv("XFILE_UNLOCK_BACKEND","file",1) &&
	      !setenv("XFILE_UNLOCK_FILE",good,1));
	CHECK(!xp_ident(1) && !xp_load_secret(old_secret));
	CHECK(!read_calls && !add_calls);
	CHECK(!setenv("XFILE_UNLOCK_BACKEND","keychain",1));
	/* An unavailable alternative cannot silently use a valid file. */
	CHECK(xp_wrap(current)==4 && xp_ident(0)==4);
	CHECK(!setenv("XFILE_UNLOCK_FILE",bad,1) && xp_keychain_import()==4 && add_calls==0);
	CHECK(!unsetenv("XFILE_UNLOCK_FILE") && xp_ident(1)==4 && add_calls==0);
	CHECK(!setenv("XFILE_UNLOCK_FILE",good,1) && !xp_keychain_import() && add_calls==1);
	CHECK(!xp_keychain_import() && add_calls==1);
	CHECK(!unsetenv("XFILE_UNLOCK_FILE") && !xp_load_secret(current) && !memcmp(old_secret,current,32));
	blocked=1;CHECK(xp_ident(0)==4 && xp_ident(1)==4 && add_calls==1);blocked=0;
	CHECK(!setenv("XFILE_UNLOCK_FILE",bad,1) && xp_keychain_import()==4 && add_calls==1);
	/* Restoring a credential lost from the OS requires the matching backup. */
	nentries=0;
	CHECK(!unsetenv("XFILE_UNLOCK_FILE") && xp_ident(1)==4 && add_calls==1);
	CHECK(!setenv("XFILE_UNLOCK_FILE",good,1) && !xp_keychain_import());
	CHECK(!unsetenv("XFILE_UNLOCK_FILE") && !xp_load_secret(current) && !memcmp(old_secret,current,32));
	/* A blank private state can generate an OS-held key without a recovery file. */
	CHECK(!setenv("XFILE_HOME",second,1));
	creates=add_calls;
	CHECK(!xp_ident(1) && !xp_load_secret(current) && memcmp(old_secret,current,32));
	CHECK(add_calls==creates+1);
	CHECK(!xp_ident(1) && add_calls==creates+1);
	CHECK(!setenv("XFILE_UNLOCK_BACKEND","bad-backend",1) && xp_wrap(current)==4);
	test_default_backends(cwd);
	test_pair_profiles(cwd);
	puts("PASS automatic Keychain, legacy file reuse, migration, stable identity, locked/missing key and recovery");
	return 0;
}
