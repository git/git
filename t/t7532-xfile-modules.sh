#!/bin/sh

test_description='XFile source boundaries and local engine dispatch'

. ./test-lib.sh

test_expect_success PERL 'production dependencies and build manifests agree' '
	(
		cd "$TEST_DIRECTORY/.." &&
		"$PERL_PATH" xfile/tests/check-modules.perl
	)
'

test_expect_success 'Git protection works with an empty exec directory' '
	mkdir empty &&
	echo local-only >.git/xfile-protected &&
	echo private >local-only &&
	test_must_fail env GIT_EXEC_PATH="$PWD/empty" git add -f local-only 2>err &&
	test_grep XFile err &&
	test_path_is_file local-only &&
	test_must_fail git ls-files --error-unmatch local-only
'

if test -z "$NO_XFILE_ENGINE"
then
	test_set_prereq XFILE_ENGINE
fi

test_expect_success XFILE_ENGINE 'reject unknown and incomplete requests before opening a device' '
	mkdir -m 700 device &&
	XFILE_HOME="$PWD/device" &&
	export XFILE_HOME &&
	engine="$GIT_BUILD_DIR/xfile-engine$X" &&
	test_expect_code 128 "$engine" --xfile-api=2 xfile list &&
	test_expect_code 128 "$engine" --xfile-api=1 unexpected list &&
	test_expect_code 128 "$engine" --xfile-api=1 xfile &&
	test_expect_code 128 "$engine" --xfile-api=1 xfile "" &&
	test_dir_is_empty device
'

test_expect_success XFILE_ENGINE 'bound argument count before service dispatch' '
	set -- &&
	for i in $(test_seq 256)
	do
		set -- "$@" --json || return 1
	done &&
	test_expect_code 128 "$engine" --xfile-api=1 xfile list "$@" &&
	test_dir_is_empty device
'

test_expect_success XFILE_ENGINE 'a stream cannot exceed the rights granted by Core' '
	"$GIT_BUILD_DIR/test-xfile-stream$X"
'

test_expect_success XFILE_ENGINE 'invalid paths leave a new account untouched' '
	test_create_repo unused &&
	(
		sane_unset XFILE_HOME XFILE_UNLOCK_FILE XFILE_VAULT_DIR XFILE_UNLOCK_BACKEND &&
		HOME="$TRASH_DIRECTORY/unused-home" &&
		export HOME &&
		mkdir -m 700 "$HOME" &&
		test_expect_code 2 git -C unused xfile add -- absent &&
		test_expect_code 2 git -C unused xfile--service protect release -- ../invalid &&
		test_dir_is_empty "$HOME" &&
		test_path_is_missing unused/.git/xfile-instance
	)
'

test_expect_success XFILE_ENGINE 'Core opens lazily and supports a local lifecycle' '
	test_create_repo core &&
	(
		sane_unset XFILE_HOME XFILE_UNLOCK_FILE XFILE_VAULT_DIR XFILE_UNLOCK_BACKEND &&
		HOME="$TRASH_DIRECTORY/core-home" &&
		export HOME &&
		mkdir -m 700 "$HOME" &&
		cd core &&
		echo private >model.step &&
		"$GIT_BUILD_DIR/test-xfile-core$X" &&
		test_path_is_file model.step &&
		git add model.step
	)
'

test_expect_success XFILE_ENGINE 'network settings are protected, optional and independent of identity' '
	test_config xfile.turn untrusted.example:9000 &&
	test_config xfile.stun invalid &&
	(
		HOME="$TRASH_DIRECTORY/config-home" &&
		export HOME &&
		sane_unset GIT_CONFIG_GLOBAL XFILE_HOME &&
		mkdir -m 700 "$HOME" &&
		printf "stun off\\nturn off\\n" >expect &&
		git xfile config >actual &&
		test_cmp expect actual &&
		test_dir_is_empty "$HOME" &&
		git xfile config stun stun.example:3478 &&
		git xfile config turn "[::1]:3478" &&
		printf "stun stun.example:3478\\nturn [::1]:3478\\n" >expect &&
		git xfile config >actual &&
		test_cmp expect actual &&
		git xfile config turn off &&
		test "$(git xfile config turn)" = off &&
		test "$(git config --global xfile.stun)" = stun.example:3478 &&
		test_path_is_missing "$HOME/.xfile-device-unlock"
	)
'

test_expect_success XFILE_ENGINE 'reject unsafe server addresses without writing settings' '
	(
		GIT_CONFIG_GLOBAL="$TRASH_DIRECTORY/no-server-config" &&
		export GIT_CONFIG_GLOBAL &&
		for server in user@site:9 bad:0 host:65536 :123 a..b:1 \
			"[bad]:1" "two words:2" "-bad:3" "udp://host:42" "host:9/path"
		do
			test_expect_code 2 git xfile config turn "$server" || exit 1
		done &&
		test_expect_code 2 git xfile config unknown value &&
		test_expect_code 2 git xfile config stun good:3478 injected &&
		test_path_is_missing "$GIT_CONFIG_GLOBAL"
	)
'

test_expect_success XFILE_ENGINE 'request deadlines are bounded and specific to network clients' '
	test_expect_code 2 git xfile clone --timeout=0 &&
	test_expect_code 2 git xfile clone --timeout=65536 &&
	test_expect_code 2 git xfile clone --timeout=-1 &&
	test_expect_code 2 git xfile list --timeout=1 &&
	test_expect_code 2 git xfile list --available --timeout=2 --timeout=3 &&
	test_expect_code 2 git xfile link --timeout=10 &&
	test_dir_is_empty device
'

test_expect_success XFILE_ENGINE 'recipient, delegate and in-flight grants expire independently' '
	mkdir grants &&
	(
		cd grants &&
		mkdir -m 700 source destination work target &&
		echo secret >work/sample &&
		"$GIT_BUILD_DIR/test-xfile-stream$X" grants &&
		test_dir_is_empty target
	)
'

test_lazy_prereq XFILE_HARDLINK '
	>probe &&
	ln probe probe.link &&
	rm probe probe.link
'

test_expect_success XFILE_ENGINE,XFILE_HARDLINK 'refuse a linked vault lock without changing user files' '
	(
		sane_unset XFILE_HOME XFILE_UNLOCK_FILE XFILE_VAULT_DIR XFILE_UNLOCK_BACKEND &&
		HOME="$TRASH_DIRECTORY/lock-home" &&
		export HOME &&
		mkdir -m 700 "$HOME" &&
		test_create_repo locked &&
		echo original >expect &&
		cp expect locked/file &&
		git -C locked xfile add --local-only -- file &&
		set -- "$HOME"/.local/state/git-xfile/trees/*/lock &&
		test "$#" = 1 &&
		ln "$1" saved-lock &&
		test_expect_code 7 git -C locked xfile clean &&
		test_cmp expect locked/file &&
		rm saved-lock &&
		git -C locked xfile list --json >actual &&
		echo "[{\"path\":\"file\",\"kind\":\"file\",\"state\":\"published\",\"bytes\":9,\"expires\":0}]" >expect &&
		test_cmp expect actual
	)
'

test_expect_success XFILE_ENGINE 'option parsing keeps exact grant names and literal paths' '
	test_create_repo args &&
	(
		sane_unset XFILE_HOME XFILE_UNLOCK_FILE XFILE_VAULT_DIR XFILE_UNLOCK_BACKEND &&
		HOME="$TRASH_DIRECTORY/args-home" &&
		export HOME &&
		mkdir -m 700 "$HOME" &&
		cd args &&
		mkdir sub &&
		cd sub &&
		echo literal >./--to=beta &&
		test_expect_code 2 git xfile add --to beta -- secret &&
		test_expect_code 2 git xfile add --to= -- secret &&
		test_expect_code 2 git xfile add --t=beta -- secret &&
		test_expect_code 2 git xfile add --no-local-only -- secret &&
		test_expect_code 2 git xfile add --ttl=2h --ttl=1h -- secret &&
		test_expect_code 2 git xfile add --dry -- secret &&
		test_expect_code 2 git xfile link --file=a --file=b --to=beta &&
		test_expect_code 2 git xfile clone --host=a --host=b &&
		test_expect_code 2 git xfile del --local-only -- secret &&
		test_expect_code 2 git xfile list --all &&
		test_path_is_missing ../../.git/xfile-instance &&
		git xfile add --local-only -- --to=beta &&
		git xfile list --json >actual &&
		test_grep "sub/--to=beta" actual &&
		git xfile del -- --to=beta &&
		test_path_is_file ./--to=beta
	)
'

test_done
