#!/bin/sh

test_description='native XFile registrations, Git isolation and working tree protections'

. ./test-lib.sh

# HOME points at the trash directory, but on macOS it does not isolate the
# login Keychain. This ordinary regression must only create local fixtures.
sane_unset XFILE_HOME XFILE_UNLOCK_FILE XFILE_VAULT_DIR
XFILE_UNLOCK_BACKEND=file
export XFILE_UNLOCK_BACKEND

test_expect_success 'quick help shows both sides and advanced options are discoverable' '
	git xfile -h >quick &&
	test_grep "git xfile add xfdoc" quick &&
	test_grep "git xfile link " quick &&
	test_grep "git xfile clone " quick &&
	test_grep "git xfile link --file=" quick &&
	test_grep "git xfile --help-all" quick &&
	git xfile --help-all >options &&
	test_grep -- "--serve-via=" options &&
	test_grep -- "--sealed-only" options
'

test_expect_success !MINGW 'builtin dispatch and first local listing' '
	git --list-cmds=builtins >builtins &&
	test_grep "^xfile$" builtins &&
	git init r &&
	mkdir -m 700 xfile-home &&
	echo "[]" >expect &&
	HOME="$TRASH_DIRECTORY/xfile-home" git -C r xfile list --json >actual &&
	test_cmp expect actual &&
	test_path_is_file xfile-home/.local/state/git-xfile/identity &&
	test_path_is_file xfile-home/.xfile-device-unlock
'

test_expect_success !MINGW 'private local entry does not affect any Git ref or object' '
	XFILE_HOME="$TRASH_DIRECTORY/device" &&
	XFILE_UNLOCK_FILE="$TRASH_DIRECTORY/key" &&
	export XFILE_HOME XFILE_UNLOCK_FILE &&
	mkdir -m 700 "$XFILE_HOME" &&
	(umask 077 && test-tool genrandom key 32 >"$XFILE_UNLOCK_FILE") &&
	git -C r commit --allow-empty -m initial &&
	git -C r cat-file --batch-all-objects --batch-check >before &&
	echo model >"r/my [part].step" &&
	git -C r xfile add -- "my [part].step" &&
	git -C r check-ignore -- "my [part].step" &&
	git -C r add -A &&
	git -C r diff --cached --exit-code &&
	git -C r cat-file --batch-all-objects --batch-check >after &&
	test_cmp before after &&
	test_must_fail git -C r add -f -- "my [part].step" &&
	git -C r cat-file --batch-all-objects --batch-check >again &&
	test_cmp before again
'

test_expect_success !MINGW 'ignored stash and alternate index cannot store a private blob' '
	echo "my [part].step" >candidate &&
	git -C r hash-object --stdin <"r/my [part].step" >private-id &&
	test_must_fail git -C r update-index --add -- "my [part].step" &&
	test_must_fail git -C r stash push --all &&
	test_must_fail git -C r cat-file -e "$(cat private-id)" &&
	test_path_is_file "r/my [part].step"
'

test_expect_success !MINGW 'protected paths survive clean even after withdrawal' '
	touch r/also-untracked &&
	test_must_fail git -C r clean -fdx &&
	test_path_is_file r/also-untracked &&
	test_path_is_file "r/my [part].step" &&
	git -C r xfile del -- "my [part].step" &&
	test_must_fail git -C r clean -fdx &&
	git -C r check-ignore -- "my [part].step" &&
	git -C r xfile--service protect release -- "my [part].step" &&
	test_expect_code 1 git -C r check-ignore -- "my [part].step"
'

test_expect_success !MINGW 'checkout and hard reset preflight the entire tree' '
	(
		cd r &&
		git checkout -b legacy &&
		mkdir -p cad &&
		echo archive >cad/one &&
		git add cad/one &&
		git commit -m legacy &&
		git checkout - &&
		mkdir -p cad &&
		echo local-secret >cad/one &&
		git xfile add -- cad &&
		git rev-parse HEAD >../before-head &&
		test_must_fail git checkout legacy &&
		test_must_fail git reset --hard legacy &&
		git rev-parse HEAD >../after-head &&
		test_cmp ../before-head ../after-head &&
		echo local-secret >../expected-content &&
		test_cmp ../expected-content cad/one
	)
'

test_expect_success !MINGW 'linked worktree registrations retain separate ownership of common exclusions' '
	git -C r worktree add --detach ../linked HEAD &&
	mkdir -p linked/cad &&
	echo linked >linked/cad/one &&
	git -C linked xfile add -- cad &&
	git -C linked xfile del -- cad &&
	git -C linked xfile--service protect release -- cad &&
	git -C r check-ignore -- cad/one &&
	test_must_fail git -C r add -f -- cad/one &&
	git -C r xfile clean &&
	git -C r xfile--service protect release -- cad &&
	test_expect_code 1 git -C r check-ignore -- cad/one
'

test_expect_success !MINGW 'subdirectory argument resolves from caller and tracked preflight stops a publication' '
	mkdir -p r/sub &&
	echo test >r/sub/local &&
	git -C r/sub xfile add -- ./local &&
	git -C r check-ignore sub/local &&
	echo tracked >r/sub/other &&
	git -C r add sub/other &&
	test_expect_code 3 git -C r xfile add -- sub &&
	test_must_fail git -C r xfile--service protect release -- sub/local &&
	git -C r xfile list --json >actual &&
	test_grep sub/local actual
'

test_expect_success !MINGW 'auditing an unused checkout is read-only' '
	git init audit-empty &&
	echo "[]" >want &&
	XFILE_HOME="$TRASH_DIRECTORY/audit-unused-state" \
		git -C audit-empty xfile--service audit --json >actual &&
	test_cmp want actual &&
	test_path_is_missing "$TRASH_DIRECTORY/audit-unused-state" &&
	test_path_is_missing audit-empty/.git/xfile-instance
'

test_expect_success !MINGW 'private audit describes a publication and withdrawal' '
	echo event >r/audited-model &&
	git -C r xfile add -- audited-model &&
	git -C r xfile del -- audited-model &&
	git -C r xfile--service audit --json >events &&
	test_grep "audited-model" events &&
	test_grep "recipients" events &&
	test_grep "sequence" events &&
	test_must_fail git -C r xfile--service audit --invalid
'

test_done
