#!/bin/sh

test_description='native XFile registrations, Git isolation and working tree protections'

. ./test-lib.sh

sane_unset XFILE_HOME XFILE_UNLOCK_FILE XFILE_VAULT_DIR XFILE_UNLOCK_BACKEND

test_expect_success 'quick help shows both sides and advanced options are discoverable' '
	git xfile -h >quick &&
	test_grep "git xfile add xfdoc" quick &&
	test_grep "git xfile link " quick &&
	test_grep "git xfile link --file=model.step$" quick &&
	test_grep "Compare both fingerprints" quick &&
	test_grep "git xfile list --available" quick &&
	test_grep "git xfile clone --host=alpha --file=model.step" quick &&
	test_grep "git xfile clone " quick &&
	test_grep "git xfile link --file=model.step --to=beta" quick &&
	test_grep "git xfile --help-all" quick &&
	git xfile --help-all >options &&
	test_grep -- "--serve-via=" options &&
	test_grep -- "--sealed-only" options
'

if test -n "$NO_XFILE_ENGINE"
then
	test_expect_success !MINGW 'missing engine only disables device commands' '
		mkdir no-engine &&
		test_expect_code 5 env GIT_EXEC_PATH="$PWD/no-engine" git xfile list &&
		git status --porcelain
	'
	test_done
fi

test_expect_success !MINGW 'first link never pairs without terminal consent' '
	test_create_repo unopened &&
	(
		HOME="$TRASH_DIRECTORY/new-home" &&
		GIT_TERMINAL_PROMPT=0 &&
		export HOME GIT_TERMINAL_PROMPT &&
		mkdir -m 700 "$HOME" &&
		test_expect_code 2 git -C unopened xfile link 2>err &&
		test_grep "terminal" err &&
		test_expect_code 2 git -C unopened xfile link --file=model.step &&
		test_expect_code 2 git -C unopened -c xfile.linkBackend=git \
			xfile link --file=model.step &&
		test_path_is_missing unopened/.git/xfile-instance &&
		test_dir_is_empty "$HOME"
	)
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

test_expect_success !MINGW 'default unlock persists without a system credential store' '
	(
		HOME="$TRASH_DIRECTORY/xfile-home" &&
		export HOME &&
		key="$HOME/.xfile-device-unlock" &&
		state="$HOME/.local/state/git-xfile" &&
		test "$(test_file_size "$key")" = 32 &&
		test_path_is_missing "$state/keychain-id" &&
		git -C r xfile id >first &&
		mv "$key" saved-key &&
		test_expect_code 4 git -C r xfile id &&
		test_path_is_missing "$key" &&
		mv saved-key "$key" &&
		git -C r xfile id >again &&
		test_cmp first again
	)
'

test_expect_success POSIXPERM 'reject an unsafe or incorrect unlock file without replacing it' '
	(
		HOME="$TRASH_DIRECTORY/permissions" &&
		export HOME &&
		mkdir -m 700 "$HOME" &&
		git -C r xfile id >original &&
		key="$HOME/.xfile-device-unlock" &&
		chmod 0644 "$key" &&
		test_expect_code 4 git -C r xfile id &&
		chmod 0600 "$key" &&
		mv "$key" correct &&
		(umask 077 && test-tool genrandom wrong 32 >"$key") &&
		test_expect_code 4 git -C r xfile id &&
		mv correct "$key" &&
		git -C r xfile id >recovered &&
		test_cmp original recovered
	)
'

test_expect_success !MINGW 'do not replace a legacy enrollment or select another backend' '
	(
		HOME="$TRASH_DIRECTORY/legacy-home" &&
		export HOME &&
		mkdir -m 700 "$HOME" &&
		test_expect_code 4 env XFILE_UNLOCK_BACKEND=keychain git -C r xfile id 2>err &&
		test_grep "only file unlock" err &&
		test_dir_is_empty "$HOME" &&
		XFILE_HOME="$HOME/device" &&
		export XFILE_HOME &&
		mkdir -m 700 "$XFILE_HOME" &&
		(umask 077 && test-tool genrandom old 16 >"$XFILE_HOME/keychain-id") &&
		test_expect_code 4 git -C r xfile id &&
		test_path_is_missing "$HOME/.xfile-device-unlock" &&
		test_path_is_missing "$XFILE_HOME/identity" &&
		test_path_is_file "$XFILE_HOME/keychain-id"
	)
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
	test_must_fail env GIT_INDEX_FILE="$PWD/alternate" \
		git -C r add -f -- "my [part].step" &&
	test_path_is_missing alternate &&
	test_must_fail git -C r stash push --all &&
	test_must_fail git -C r cat-file -e "$(cat private-id)" &&
	test_path_is_file "r/my [part].step"
'

test_expect_success !MINGW 'clean preview refuses the same mixed batch as execution' '
	touch r/also-untracked &&
	test_must_fail git -C r clean -ndx >preview 2>err &&
	test_must_be_empty preview &&
	test_grep "XFile-protected" err &&
	test_must_fail git -C r clean -ndX &&
	test_path_is_file r/also-untracked &&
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
		echo archive >aaa &&
		git add aaa cad/one &&
		git commit -m legacy &&
		git checkout - &&
		mkdir -p cad &&
		echo local-secret >cad/one &&
		git xfile add -- cad &&
		git rev-parse HEAD >../before-head &&
		git ls-files --stage >../before-index &&
		test_must_fail git checkout legacy &&
		test_must_fail git switch --discard-changes legacy &&
		test_must_fail git restore --source=legacy -- aaa cad &&
		test_must_fail git checkout legacy -- aaa cad &&
		test_must_fail git merge --ff-only legacy &&
		test_must_fail git reset --hard legacy &&
		git rev-parse HEAD >../after-head &&
		test_cmp ../before-head ../after-head &&
		git ls-files --stage >../after-index &&
		test_cmp ../before-index ../after-index &&
		test_path_is_missing aaa &&
		echo local-secret >../expected-content &&
		test_cmp ../expected-content cad/one
	)
'

test_expect_success !MINGW 'linked worktree registrations retain separate ownership of common exclusions' '
	git -C r worktree add --detach ../linked HEAD &&
	mkdir -p linked/cad &&
	echo linked >linked/cad/one &&
	test_expect_code 1 git -C linked check-ignore cad/one &&
	git -C linked xfile add -- cad &&
	git -C linked xfile del -- cad &&
	git -C linked xfile--service protect release -- cad &&
	test_expect_code 1 git -C linked check-ignore cad/one &&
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

test_expect_success !MINGW 'preview, index contention and release preserve local state' '
	test_create_repo lifecycle &&
	echo one >lifecycle/part &&
	git -C lifecycle xfile add --dry-run -- part >preview &&
	test_grep "1 entries, 4 bytes" preview &&
	test_expect_code 1 git -C lifecycle check-ignore part &&
	>lifecycle/.git/index.lock &&
	test_expect_code 3 git -C lifecycle xfile add -- part &&
	test_path_is_file lifecycle/.git/index.lock &&
	rm lifecycle/.git/index.lock &&
	git -C lifecycle xfile add --local-only -- part &&
	echo two >lifecycle/part &&
	git -C lifecycle xfile add -- part &&
	test_expect_code 3 git -C lifecycle xfile--service protect release -- part &&
	git -C lifecycle xfile del -- part &&
	git -C lifecycle xfile--service protect release -- part &&
	echo two >expect &&
	test_cmp expect lifecycle/part &&
	git -C lifecycle clean -ndx >preview &&
	test_grep "Would remove part" preview
'

test_expect_success !MINGW 'local-only excludes recipients and delegates' '
	test_expect_code 2 git -C lifecycle xfile add --local-only --serve-via=peer -- part &&
	test_expect_code 2 git -C lifecycle xfile add --local-only --to=peer -- part
'

test_expect_success !MINGW 'directory links require protected device authorization' '
	git init --bare upstream &&
	git clone upstream scoped &&
	mkdir scoped/private &&
	echo internal >scoped/private/one &&
	git -C scoped xfile add --local-only -- private &&
	key=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef &&
	git -C scoped config xfile.allowedDevice "$key" &&
	test_expect_code 4 git -C scoped -c xfile.linkBackend=git xfile link --all 2>err &&
	test_grep "xfile.allowedDevice" err &&
	git -C upstream for-each-ref >refs &&
	test_must_be_empty refs
'

test_expect_success !MINGW 'broad selection skips a refreshed private directory' '
	git -C scoped xfile add -- private &&
	test_expect_code 5 git -C scoped -c xfile.linkBackend=git -c xfile.allowedDevice="$key" xfile link --all &&
	test_expect_code 5 git -C scoped -c xfile.linkBackend=git -c xfile.allowedDevice="$key" xfile link --auto &&
	git -C upstream for-each-ref >refs &&
	test_must_be_empty refs
'

test_expect_success !MINGW 'a damaged binding fails closed and can be retried' '
	echo broken >scoped/.git/xfile-git-binding &&
	test_expect_code 4 git -C scoped xfile list --json >out &&
	test_must_be_empty out &&
	rm scoped/.git/xfile-git-binding &&
	git -C scoped xfile list --json >out &&
	test_grep private out
'

test_expect_success !MINGW 'refresh migrates a legacy exclusion and preserves user patterns' '
	test_create_repo migrate &&
	echo user-rule >>migrate/.git/info/exclude &&
	cp migrate/.git/info/exclude saved &&
	echo secret >migrate/record &&
	git -C migrate xfile add -- record &&
	cat migrate/.git/xfile-exclude >>migrate/.git/info/exclude &&
	rm migrate/.git/xfile-exclude &&
	git -C migrate xfile add -- record &&
	test_cmp saved migrate/.git/info/exclude &&
	git -C migrate check-ignore record &&
	git -C migrate xfile del -- record &&
	>migrate/.git/index.lock &&
	test_expect_code 3 git -C migrate xfile--service protect release -- record &&
	rm migrate/.git/index.lock &&
	test_must_fail git -C migrate add -f record &&
	git -C migrate xfile--service protect release -- record &&
	git -C migrate xfile--service protect release -- record &&
	test_cmp saved migrate/.git/info/exclude
'

test_expect_success !MINGW 'malformed complete records cannot authorize writes or be silently repaired' '
	test_create_repo malformed &&
	echo secret >malformed/secret &&
	for bad in ../secret /secret a//b .git/config a/./b a/ ""
	do
		printf "valid\\n%s\\n" "$bad" >before &&
		cp before malformed/.git/xfile-protected &&
		test_must_fail git -C malformed add -f secret &&
		test_must_fail git -C malformed clean -fdx &&
		test_must_fail git -C malformed xfile add -- secret &&
		test_cmp before malformed/.git/xfile-protected &&
		test_path_is_file malformed/secret || return 1
	done
'

test_expect_success !MINGW 'reject invalid service requests before opening a vault' '
	test_create_repo unused &&
	test_expect_code 2 git -C unused xfile--service gc --bad &&
	test_expect_code 2 git -C unused xfile--service protect release &&
	test_expect_code 2 git -C unused xfile--service run --role=unknown &&
	test_path_is_missing unused/.git/xfile-instance &&
	test_path_is_missing unused/.git/xfile-binding
'

test_expect_success !MINGW 'a truncated registry cannot authorize staging or cleaning' '
	printf broken >migrate/.git/xfile-protected &&
	test_must_fail git -C migrate add -f record &&
	test_must_fail git -C migrate clean -fdx &&
	test_path_is_file migrate/record
'

test_expect_success !MINGW 'repository configuration cannot enable origin discovery' '
	git -C scoped config xfile.linkBackend git &&
	test_expect_code 2 git -C scoped xfile link --all 2>err &&
	test_grep "direct link" err &&
	test_must_fail git -C scoped xfile clone --dir=private 2>err &&
	test_grep ! "publisher records" err &&
	git -C upstream for-each-ref >refs &&
	test_must_be_empty refs
'

test_expect_success !MINGW 'ordinary clone never starts a device operation' '
	test_create_repo source &&
	test_commit -C source tracked &&
	GIT_TRACE2_EVENT="$PWD/clone.trace" git clone source target &&
	test_grep ! "xfile-engine" clone.trace &&
	test_grep ! "\"xfile\",\"clone\"" clone.trace &&
	test_path_is_missing target/.git/xfile-instance &&
	test_must_fail git -C target -c xfile.linkBackend=git xfile clone --dir=CAD 2>err &&
	test_grep "origin has no XFile publisher records" err
'

test_done
