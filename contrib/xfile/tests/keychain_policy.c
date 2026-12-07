/* SPDX-License-Identifier: GPL-2.0-only */
/* Offline policy tests. The in-memory Keychain double is linked only to
 * this test binary. Run in an empty disposable directory. */
#define _POSIX_C_SOURCE 200809L
#include "xfpeer_int.h"
#include "xfkeychain.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
	char unlock[XV_PATH];
	int creates = add_calls;
	int reads;

	use_test_account(cwd, "auto-keychain", unlock);
	CHECK(!xp_bootstrap(1) && add_calls == creates + 1);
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
	puts("PASS automatic Keychain, legacy file reuse, migration, stable identity, locked/missing key and recovery");
	return 0;
}
