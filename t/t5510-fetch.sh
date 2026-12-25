#!/bin/sh
# Copyright (c) 2006, Junio C Hamano.

test_description='Per branch config variables affects "git fetch".

'

. ./test-lib.sh
. "$TEST_DIRECTORY"/lib-bundle.sh

if ! test_have_prereq PERL_TEST_HELPERS
then
	skip_all='skipping fetch tests; Perl not available'
	test_done
fi

test_expect_success setup '
	echo >file original &&
	git add file &&
	git commit -a -m original &&
	git branch -M main
'

test_expect_success "clone and setup child repos" '
	git clone . one &&
	(
		cd one &&
		echo >file updated by one &&
		git commit -a -m "updated by one"
	) &&
	git clone . two &&
	(
		cd two &&
		git config branch.main.remote one &&
		git config remote.one.url ../one/.git/ &&
		git config remote.one.fetch refs/heads/main:refs/heads/one
	) &&
	git clone . three &&
	(
		cd three &&
		git config set remote.two.url ../two/.git/ &&
		git config set remote.two.fetch refs/heads/main:refs/heads/two &&
		git config set --append remote.two.fetch refs/heads/one:refs/heads/one &&
		git config set branch.main.remote two &&
		git config set branch.main.merge refs/heads/one
	) &&
	git clone . bundle &&
	git clone . seven &&
	git clone --ref-storage-format=reftable . case_sensitive &&
	(
		cd case_sensitive &&
		git branch branch1 &&
		git branch bRanch1
	) &&
	git clone --ref-storage-format=reftable . case_sensitive_fd &&
	(
		cd case_sensitive_fd &&
		git branch foo/bar &&
		git branch Foo
	) &&
	git clone --ref-storage-format=reftable . case_sensitive_df &&
	(
		cd case_sensitive_df &&
		git branch Foo/bar &&
		git branch foo
	)
'

test_expect_success "fetch test" '
	echo >file updated by origin &&
	git commit -a -m "updated by origin" &&
	(
		cd two &&
		git fetch &&
		git rev-parse --verify refs/heads/one &&
		mine=$(git rev-parse refs/heads/one) &&
		his=$(cd ../one && git rev-parse refs/heads/main) &&
		test "z$mine" = "z$his"
	)
'

test_expect_success "fetch test for-merge" '
	(
		cd three &&
		git fetch &&
		git rev-parse --verify refs/heads/two &&
		git rev-parse --verify refs/heads/one &&
		main_in_two=$(cd ../two && git rev-parse main) &&
		one_in_two=$(cd ../two && git rev-parse one) &&
		{
			echo "$one_in_two	" &&
			echo "$main_in_two	not-for-merge"
		} >expected &&
		cut -f -2 .git/FETCH_HEAD >actual &&
		test_cmp expected actual
	)
'

test_expect_success "fetch test remote HEAD" '
	(
		cd two &&
		git fetch &&
		git rev-parse --verify refs/remotes/origin/HEAD &&
		git rev-parse --verify refs/remotes/origin/main &&
		head=$(git rev-parse refs/remotes/origin/HEAD) &&
		branch=$(git rev-parse refs/remotes/origin/main) &&
		test "z$head" = "z$branch"
	)
'

test_expect_success "fetch test remote HEAD in bare repository" '
	test_when_finished rm -rf barerepo &&
	(
		git init --bare barerepo &&
		cd barerepo &&
		git remote add upstream ../two &&
		git fetch upstream &&
		git rev-parse --verify refs/remotes/upstream/HEAD &&
		git rev-parse --verify refs/remotes/upstream/main &&
		head=$(git rev-parse refs/remotes/upstream/HEAD) &&
		branch=$(git rev-parse refs/remotes/upstream/main) &&
		test "z$head" = "z$branch"
	)
'


test_expect_success "fetch test remote HEAD change" '
	(
		cd two &&
		git switch -c other &&
		git push -u origin other &&
		git rev-parse --verify refs/remotes/origin/HEAD &&
		git rev-parse --verify refs/remotes/origin/main &&
		git rev-parse --verify refs/remotes/origin/other &&
		git remote set-head origin other &&
		git fetch &&
		head=$(git rev-parse refs/remotes/origin/HEAD) &&
		branch=$(git rev-parse refs/remotes/origin/other) &&
		test "z$head" = "z$branch"
	)
'

test_expect_success "fetch test default followRemoteHEAD never" '
	git -C two update-ref --no-deref -d refs/remotes/origin/HEAD &&
	test_config -C two fetch.followRemoteHEAD "never" &&
	GIT_TRACE_PACKET=$PWD/trace.out git -C two fetch &&
	# Confirm that we do not even ask for HEAD when we are
	# not going to act on it.
	test_grep ! "ref-prefix HEAD" trace.out &&
	test_must_fail git -C two rev-parse --verify refs/remotes/origin/HEAD
'

test_expect_success "fetch test followRemoteHEAD never" '
	git -C two update-ref --no-deref -d refs/remotes/origin/HEAD &&
	test_config -C two remote.origin.followRemoteHEAD "never" &&
	GIT_TRACE_PACKET=$PWD/trace.out git -C two fetch &&
	# Confirm that we do not even ask for HEAD when we are
	# not going to act on it.
	test_grep ! "ref-prefix HEAD" trace.out &&
	test_must_fail git -C two rev-parse --verify refs/remotes/origin/HEAD
'

test_expect_success "fetch test default followRemoteHEAD warn no change" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two fetch.followRemoteHEAD "warn" &&
	git -C two fetch >output &&
	echo "${SQ}HEAD${SQ} at ${SQ}origin${SQ} is ${SQ}main${SQ}," \
		"but we have ${SQ}other${SQ} locally." >expect &&
	test_cmp expect output &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/other) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test followRemoteHEAD warn no change" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two remote.origin.followRemoteHEAD "warn" &&
	git -C two fetch >output &&
	echo "${SQ}HEAD${SQ} at ${SQ}origin${SQ} is ${SQ}main${SQ}," \
		"but we have ${SQ}other${SQ} locally." >expect &&
	test_cmp expect output &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/other) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test default followRemoteHEAD warn create" '
	git -C two update-ref --no-deref -d refs/remotes/origin/HEAD &&
	test_config -C two fetch.followRemoteHEAD "warn" &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	output=$(git -C two fetch) &&
	test "z" = "z$output" &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/main) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test followRemoteHEAD warn create" '
	git -C two update-ref --no-deref -d refs/remotes/origin/HEAD &&
	test_config -C two remote.origin.followRemoteHEAD "warn" &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	output=$(git -C two fetch) &&
	test "z" = "z$output" &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/main) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test default followRemoteHEAD warn detached" '
	git -C two update-ref --no-deref -d refs/remotes/origin/HEAD &&
	git -C two update-ref refs/remotes/origin/HEAD HEAD &&
	HEAD=$(git -C two log --pretty="%H") &&
	test_config -C two fetch.followRemoteHEAD "warn" &&
	git -C two fetch >output &&
	echo "${SQ}HEAD${SQ} at ${SQ}origin${SQ} is ${SQ}main${SQ}," \
		"but we have a detached HEAD pointing to" \
		"${SQ}${HEAD}${SQ} locally." >expect &&
	test_cmp expect output
'

test_expect_success "fetch test followRemoteHEAD warn detached" '
	git -C two update-ref --no-deref -d refs/remotes/origin/HEAD &&
	git -C two update-ref refs/remotes/origin/HEAD HEAD &&
	HEAD=$(git -C two log --pretty="%H") &&
	test_config -C two remote.origin.followRemoteHEAD "warn" &&
	git -C two fetch >output &&
	echo "${SQ}HEAD${SQ} at ${SQ}origin${SQ} is ${SQ}main${SQ}," \
		"but we have a detached HEAD pointing to" \
		"${SQ}${HEAD}${SQ} locally." >expect &&
	test_cmp expect output
'

test_expect_success "fetch test default followRemoteHEAD warn quiet" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two fetch.followRemoteHEAD "warn" &&
	output=$(git -C two fetch --quiet) &&
	test "z" = "z$output" &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/other) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test followRemoteHEAD warn quiet" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two remote.origin.followRemoteHEAD "warn" &&
	output=$(git -C two fetch --quiet) &&
	test "z" = "z$output" &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/other) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test followRemoteHEAD warn-if-not-branch branch is same" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two remote.origin.followRemoteHEAD "warn-if-not-main" &&
	actual=$(git -C two fetch) &&
	test "z" = "z$actual" &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/other) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test followRemoteHEAD warn-if-not-branch branch is different" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two remote.origin.followRemoteHEAD "warn-if-not-some/different-branch" &&
	git -C two fetch >actual &&
	echo "${SQ}HEAD${SQ} at ${SQ}origin${SQ} is ${SQ}main${SQ}," \
		"but we have ${SQ}other${SQ} locally." >expect &&
	test_cmp expect actual &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/other) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test default followRemoteHEAD always" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two fetch.followRemoteHEAD "always" &&
	git -C two fetch &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/main) &&
	test "z$head" = "z$branch"
'

test_expect_success "fetch test followRemoteHEAD always" '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two remote.origin.followRemoteHEAD "always" &&
	git -C two fetch &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/main) &&
	test "z$head" = "z$branch"
'

test_expect_success 'per-remote followRemoteHEAD takes priority over fetch default' '
	git -C two rev-parse --verify refs/remotes/origin/other &&
	git -C two remote set-head origin other &&
	git -C two rev-parse --verify refs/remotes/origin/HEAD &&
	git -C two rev-parse --verify refs/remotes/origin/main &&
	test_config -C two fetch.followRemoteHEAD "never" &&
	test_config -C two remote.origin.followRemoteHEAD "always" &&
	git -C two fetch &&
	head=$(git -C two rev-parse refs/remotes/origin/HEAD) &&
	branch=$(git -C two rev-parse refs/remotes/origin/main) &&
	test "z$head" = "z$branch"
'

test_expect_success 'default followRemoteHEAD does not kick in with refspecs' '
	git -C two remote set-head origin other &&
	test_config -C two fetch.followRemoteHEAD always &&
	git -C two fetch origin refs/heads/main:refs/remotes/origin/main &&
	echo refs/remotes/origin/other >expect &&
	git -C two symbolic-ref refs/remotes/origin/HEAD >actual &&
	test_cmp expect actual
'

test_expect_success 'followRemoteHEAD does not kick in with refspecs' '
	git -C two remote set-head origin other &&
	test_config -C two remote.origin.followRemoteHEAD always &&
	git -C two fetch origin refs/heads/main:refs/remotes/origin/main &&
	echo refs/remotes/origin/other >expect &&
	git -C two symbolic-ref refs/remotes/origin/HEAD >actual &&
	test_cmp expect actual
'

test_expect_success 'default followRemoteHEAD create does not overwrite dangling symref' '
	test_when_finished "git -C two remote remove custom-head" &&
	git -C two remote add -m does-not-exist custom-head ../one &&
	test_config -C two fetch.followRemoteHEAD create &&
	git -C two fetch custom-head &&
	echo refs/remotes/custom-head/does-not-exist >expect &&
	git -C two symbolic-ref refs/remotes/custom-head/HEAD >actual &&
	test_cmp expect actual
'

test_expect_success 'followRemoteHEAD create does not overwrite dangling symref' '
	test_when_finished "git -C two remote remove custom-head" &&
	git -C two remote add -m does-not-exist custom-head ../one &&
	test_config -C two remote.custom-head.followRemoteHEAD create &&
	git -C two fetch custom-head &&
	echo refs/remotes/custom-head/does-not-exist >expect &&
	git -C two symbolic-ref refs/remotes/custom-head/HEAD >actual &&
	test_cmp expect actual
'

test_expect_success 'fetch --prune on its own works as expected' '
	git clone . prune &&
	(
		cd prune &&
		git update-ref refs/remotes/origin/extrabranch main &&

		git fetch --prune origin &&
		test_must_fail git rev-parse origin/extrabranch
	)
'

test_expect_success 'fetch --prune with a branch name keeps branches' '
	git clone . prune-branch &&
	(
		cd prune-branch &&
		git update-ref refs/remotes/origin/extrabranch main &&

		git fetch --prune origin main &&
		git rev-parse origin/extrabranch
	)
'

test_expect_success 'fetch --prune with a namespace keeps other namespaces' '
	git clone . prune-namespace &&
	(
		cd prune-namespace &&

		git fetch --prune origin refs/heads/a/*:refs/remotes/origin/a/* &&
		git rev-parse origin/main
	)
'

test_expect_success 'fetch --prune handles overlapping refspecs' '
	git update-ref refs/pull/42/head main &&
	git clone . prune-overlapping &&
	(
		cd prune-overlapping &&
		git config --add remote.origin.fetch refs/pull/*/head:refs/remotes/origin/pr/* &&

		git fetch --prune origin &&
		git rev-parse origin/main &&
		git rev-parse origin/pr/42 &&

		git config --unset-all remote.origin.fetch &&
		git config remote.origin.fetch refs/pull/*/head:refs/remotes/origin/pr/* &&
		git config --add remote.origin.fetch refs/heads/*:refs/remotes/origin/* &&

		git fetch --prune origin &&
		git rev-parse origin/main &&
		git rev-parse origin/pr/42
	)
'

test_expect_success 'fetch --prune --tags prunes branches but not tags' '
	git clone . prune-tags &&
	(
		cd prune-tags &&
		git tag sometag main &&
		# Create what looks like a remote-tracking branch from an earlier
		# fetch that has since been deleted from the remote:
		git update-ref refs/remotes/origin/fake-remote main &&

		git fetch --prune --tags origin &&
		git rev-parse origin/main &&
		test_must_fail git rev-parse origin/fake-remote &&
		git rev-parse sometag
	)
'

test_expect_success 'fetch --prune --tags with branch does not prune other things' '
	git clone . prune-tags-branch &&
	(
		cd prune-tags-branch &&
		git tag sometag main &&
		git update-ref refs/remotes/origin/extrabranch main &&

		git fetch --prune --tags origin main &&
		git rev-parse origin/extrabranch &&
		git rev-parse sometag
	)
'

test_expect_success 'fetch --prune --tags with refspec prunes based on refspec' '
	git clone . prune-tags-refspec &&
	(
		cd prune-tags-refspec &&
		git tag sometag main &&
		git update-ref refs/remotes/origin/foo/otherbranch main &&
		git update-ref refs/remotes/origin/extrabranch main &&

		git fetch --prune --tags origin refs/heads/foo/*:refs/remotes/origin/foo/* &&
		test_must_fail git rev-parse refs/remotes/origin/foo/otherbranch &&
		git rev-parse origin/extrabranch &&
		git rev-parse sometag
	)
'

test_expect_success 'fetch --tags gets tags even without a configured remote' '
	REMOTE="$(pwd)/test_tag_1" &&
	git init test_tag_1 &&
	(
		cd test_tag_1 &&
		test_commit foo
	) &&
	git init test_tag_2 &&
	(
		cd test_tag_2 &&
		git fetch --tags "file://$REMOTE" &&
		echo "foo" >expect &&
		git tag >actual &&
		test_cmp expect actual
	)
'

test_expect_success REFFILES 'fetch --prune fails to delete branches' '
	git clone . prune-fail &&
	(
		cd prune-fail &&
		git update-ref refs/remotes/origin/extrabranch main &&
		git pack-refs --all &&
		: this will prevent --prune from locking packed-refs for deleting refs, but adding loose refs still succeeds  &&
		>.git/packed-refs.new &&

		test_must_fail git fetch --prune origin
	)
'

test_expect_success 'fetch --atomic works with a single branch' '
	test_when_finished "rm -rf atomic" &&

	git clone . atomic &&
	git branch atomic-branch &&
	oid=$(git rev-parse atomic-branch) &&
	echo "$oid" >expected &&

	git -C atomic fetch --atomic origin &&
	git -C atomic rev-parse origin/atomic-branch >actual &&
	test_cmp expected actual &&
	test $oid = "$(git -C atomic rev-parse --verify FETCH_HEAD)"
'

test_expect_success 'fetch --atomic works with multiple branches' '
	test_when_finished "rm -rf atomic" &&

	git clone . atomic &&
	git branch atomic-branch-1 &&
	git branch atomic-branch-2 &&
	git branch atomic-branch-3 &&
	git rev-parse refs/heads/atomic-branch-1 refs/heads/atomic-branch-2 refs/heads/atomic-branch-3 >actual &&

	git -C atomic fetch --atomic origin &&
	git -C atomic rev-parse refs/remotes/origin/atomic-branch-1 refs/remotes/origin/atomic-branch-2 refs/remotes/origin/atomic-branch-3 >expected &&
	test_cmp expected actual
'

test_expect_success 'fetch --atomic works with mixed branches and tags' '
	test_when_finished "rm -rf atomic" &&

	git clone . atomic &&
	git branch atomic-mixed-branch &&
	git tag atomic-mixed-tag &&
	git rev-parse refs/heads/atomic-mixed-branch refs/tags/atomic-mixed-tag >actual &&

	git -C atomic fetch --tags --atomic origin &&
	git -C atomic rev-parse refs/remotes/origin/atomic-mixed-branch refs/tags/atomic-mixed-tag >expected &&
	test_cmp expected actual
'

test_expect_success 'fetch --atomic prunes references' '
	test_when_finished "rm -rf atomic" &&

	git branch atomic-prune-delete &&
	git clone . atomic &&
	git branch --delete atomic-prune-delete &&
	git branch atomic-prune-create &&
	git rev-parse refs/heads/atomic-prune-create >actual &&

	git -C atomic fetch --prune --atomic origin &&
	test_must_fail git -C atomic rev-parse refs/remotes/origin/atomic-prune-delete &&
	git -C atomic rev-parse refs/remotes/origin/atomic-prune-create >expected &&
	test_cmp expected actual
'

test_expect_success 'fetch --atomic aborts with non-fast-forward update' '
	test_when_finished "rm -rf atomic" &&

	git branch atomic-non-ff &&
	git clone . atomic &&
	git rev-parse HEAD >actual &&

	git branch atomic-new-branch &&
	parent_commit=$(git rev-parse atomic-non-ff~) &&
	git update-ref refs/heads/atomic-non-ff $parent_commit &&

	test_must_fail git -C atomic fetch --atomic origin refs/heads/*:refs/remotes/origin/* &&
	test_must_fail git -C atomic rev-parse refs/remotes/origin/atomic-new-branch &&
	git -C atomic rev-parse refs/remotes/origin/atomic-non-ff >expected &&
	test_cmp expected actual &&
	test_must_be_empty atomic/.git/FETCH_HEAD
'

test_expect_success 'fetch --atomic executes a single reference transaction only' '
	test_when_finished "rm -rf atomic" &&

	git clone . atomic &&
	git branch atomic-hooks-1 &&
	git branch atomic-hooks-2 &&
	head_oid=$(git rev-parse HEAD) &&

	cat >expected <<-EOF &&
		preparing
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-1
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-2
		prepared
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-1
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-2
		committed
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-1
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-2
		preparing
		$ZERO_OID ref:refs/remotes/origin/main refs/remotes/origin/HEAD
	EOF

	rm -f atomic/actual &&
	test_hook -C atomic reference-transaction <<-\EOF &&
		( echo "$*" && cat ) >>actual
	EOF

	git -C atomic fetch --atomic origin &&
	test_cmp expected atomic/actual
'

test_expect_success 'fetch --atomic aborts all reference updates if hook aborts' '
	test_when_finished "rm -rf atomic" &&

	git clone . atomic &&
	git branch atomic-hooks-abort-1 &&
	git branch atomic-hooks-abort-2 &&
	git branch atomic-hooks-abort-3 &&
	git tag atomic-hooks-abort &&
	head_oid=$(git rev-parse HEAD) &&

	cat >expected <<-EOF &&
		preparing
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-abort-1
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-abort-2
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-abort-3
		$ZERO_OID $head_oid refs/tags/atomic-hooks-abort
		aborted
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-abort-1
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-abort-2
		$ZERO_OID $head_oid refs/remotes/origin/atomic-hooks-abort-3
		$ZERO_OID $head_oid refs/tags/atomic-hooks-abort
	EOF

	rm -f atomic/actual &&
	test_hook -C atomic/.git reference-transaction <<-\EOF &&
		( echo "$*" && cat ) >>actual
		exit 1
	EOF

	git -C atomic for-each-ref >expected-refs &&
	test_must_fail git -C atomic fetch --tags --atomic origin &&
	git -C atomic for-each-ref >actual-refs &&
	test_cmp expected-refs actual-refs &&
	test_must_be_empty atomic/.git/FETCH_HEAD
'

test_expect_success 'fetch --atomic --append appends to FETCH_HEAD' '
	test_when_finished "rm -rf atomic" &&

	git clone . atomic &&
	oid=$(git rev-parse HEAD) &&

	git branch atomic-fetch-head-1 &&
	git -C atomic fetch --atomic origin atomic-fetch-head-1 &&
	test_line_count = 1 atomic/.git/FETCH_HEAD &&

	git branch atomic-fetch-head-2 &&
	git -C atomic fetch --atomic --append origin atomic-fetch-head-2 &&
	test_line_count = 2 atomic/.git/FETCH_HEAD &&
	cp atomic/.git/FETCH_HEAD expected &&

	test_hook -C atomic reference-transaction <<-\EOF &&
		exit 1
	EOF

	git branch atomic-fetch-head-3 &&
	test_must_fail git -C atomic fetch --atomic --append origin atomic-fetch-head-3 &&
	test_cmp expected atomic/.git/FETCH_HEAD
'

test_expect_success REFFILES 'fetch --atomic fails transaction if reference locked' '
	test_when_finished "rm -rf upstream repo" &&

	git init upstream &&
	git -C upstream commit --allow-empty -m 1 &&
	git -C upstream switch -c foobar &&
	git clone --mirror upstream repo &&
	git -C upstream commit --allow-empty -m 2 &&
	touch repo/refs/heads/foobar.lock &&

	test_must_fail git -C repo fetch --atomic origin
'

test_expect_success '--refmap="" ignores configured refspec' '
	git clone . remote-refs &&
	git -C remote-refs rev-parse remotes/origin/main >old &&
	git -C remote-refs update-ref refs/remotes/origin/main main~1 &&
	git -C remote-refs rev-parse remotes/origin/main >new &&
	git -C remote-refs fetch --refmap= origin "+refs/heads/*:refs/hidden/origin/*" &&
	git -C remote-refs rev-parse remotes/origin/main >actual &&
	test_cmp new actual &&
	git -C remote-refs fetch origin &&
	git -C remote-refs rev-parse remotes/origin/main >actual &&
	test_cmp old actual
'

test_expect_success '--refmap="" and --prune' '
	git -C remote-refs update-ref refs/remotes/origin/foo/otherbranch main &&
	git -C remote-refs update-ref refs/hidden/foo/otherbranch main &&
	git -C remote-refs fetch --prune --refmap="" origin +refs/heads/*:refs/hidden/* &&
	git -C remote-refs rev-parse remotes/origin/foo/otherbranch &&
	test_must_fail git -C remote-refs rev-parse refs/hidden/foo/otherbranch &&
	git -C remote-refs fetch --prune origin &&
	test_must_fail git -C remote-refs rev-parse remotes/origin/foo/otherbranch
'

test_expect_success 'fetch tags when there is no tags' '

	git init notags &&
	git -C notags fetch -t ..

'

test_expect_success 'fetch following tags' '

	git tag -a -m "annotated" anno HEAD &&
	git tag light HEAD &&

	git init four &&
	(
		cd four &&
		git fetch .. :track &&
		git show-ref --verify refs/tags/anno &&
		git show-ref --verify refs/tags/light
	)
'

test_expect_success 'fetch uses remote ref names to describe new refs' '
	git init descriptive &&
	(
		cd descriptive &&
		git config remote.o.url .. &&
		git config remote.o.fetch "refs/heads/*:refs/crazyheads/*" &&
		git config --add remote.o.fetch "refs/others/*:refs/heads/*" &&
		git fetch o
	) &&
	git tag -a -m "Descriptive tag" descriptive-tag &&
	git branch descriptive-branch &&
	git checkout descriptive-branch &&
	echo "Nuts" >crazy &&
	git add crazy &&
	git commit -a -m "descriptive commit" &&
	git update-ref refs/others/crazy HEAD &&
	(
		cd descriptive &&
		git fetch o 2>actual &&
		test_grep "new branch.* -> refs/crazyheads/descriptive-branch$" actual &&
		test_grep "new tag.* -> descriptive-tag$" actual &&
		test_grep "new ref.* -> crazy$" actual
	) &&
	git checkout main
'

test_expect_success 'fetch must not resolve short tag name' '

	git init five &&
	test_must_fail git -C five fetch .. anno:five

'

test_expect_success 'fetch can now resolve short remote name' '

	git update-ref refs/remotes/six/HEAD HEAD &&

	git init six &&
	git -C six fetch .. six:six
'

test_expect_success 'create bundle 1' '
	echo >file updated again by origin &&
	git commit -a -m "tip" &&
	git bundle create --version=3 bundle1 main^..main
'

test_expect_success 'header of bundle looks right' '
	cat >expect <<-EOF &&
	# v3 git bundle
	@object-format=$(test_oid algo)
	-OID updated by origin
	OID refs/heads/main

	EOF
	sed -e "s/$OID_REGEX/OID/g" -e "5q" bundle1 >actual &&
	test_cmp expect actual
'

test_expect_success 'create bundle 2' '
	git bundle create bundle2 main~2..main
'

test_expect_success 'unbundle 1' '
	(
		cd bundle &&
		git checkout -b some-branch &&
		test_must_fail git fetch bundle1 main:main
	)
'


test_expect_success 'bundle 1 has only 3 files ' '
	test_bundle_object_count bundle1 3
'

test_expect_success 'unbundle 2' '
	(
		cd bundle &&
		git fetch ../bundle2 main:main &&
		test "tip" = "$(git log -1 --pretty=oneline main | cut -d" " -f2)"
	)
'

test_expect_success 'bundle does not prerequisite objects' '
	touch file2 &&
	git add file2 &&
	git commit -m add.file2 file2 &&
	git bundle create bundle3 -1 HEAD &&
	test_bundle_object_count bundle3 3
'

test_expect_success 'bundle should be able to create a full history' '

	git tag -a -m "1.0" v1.0 main &&
	git bundle create bundle4 v1.0

'

test_expect_success 'fetch with a non-applying branch.<name>.merge' '
	git config branch.main.remote yeti &&
	git config branch.main.merge refs/heads/bigfoot &&
	git config remote.blub.url one &&
	git config remote.blub.fetch "refs/heads/*:refs/remotes/one/*" &&
	git fetch blub
'

# URL supplied to fetch does not match the url of the configured branch's remote
test_expect_success 'fetch from GIT URL with a non-applying branch.<name>.merge [1]' '
	one_head=$(cd one && git rev-parse HEAD) &&
	this_head=$(git rev-parse HEAD) &&
	rm .git/FETCH_HEAD &&
	git fetch one &&
	test $one_head = "$(git rev-parse --verify FETCH_HEAD)" &&
	test $this_head = "$(git rev-parse --verify HEAD)"
'

# URL supplied to fetch matches the url of the configured branch's remote and
# the merge spec matches the branch the remote HEAD points to
test_expect_success 'fetch from GIT URL with a non-applying branch.<name>.merge [2]' '
	one_ref=$(cd one && git symbolic-ref HEAD) &&
	git config branch.main.remote blub &&
	git config branch.main.merge "$one_ref" &&
	rm .git/FETCH_HEAD &&
	git fetch one &&
	test $one_head = "$(git rev-parse --verify FETCH_HEAD)" &&
	test $this_head = "$(git rev-parse --verify HEAD)"
'

# URL supplied to fetch matches the url of the configured branch's remote, but
# the merge spec does not match the branch the remote HEAD points to
test_expect_success 'fetch from GIT URL with a non-applying branch.<name>.merge [3]' '
	git config branch.main.merge "${one_ref}_not" &&
	rm .git/FETCH_HEAD &&
	git fetch one &&
	test $one_head = "$(git rev-parse --verify FETCH_HEAD)" &&
	test $this_head = "$(git rev-parse --verify HEAD)"
'

# the strange name is: a\!'b
test_expect_success 'quoting of a strangely named repo' '
	test_must_fail git fetch "a\\!'\''b" > result 2>&1 &&
	test_grep "fatal: '\''a\\\\!'\''b'\''" result
'

test_expect_success 'bundle should record HEAD correctly' '

	git bundle create bundle5 HEAD main &&
	git bundle list-heads bundle5 >actual &&
	for h in HEAD refs/heads/main
	do
		echo "$(git rev-parse --verify $h) $h" || return 1
	done >expect &&
	test_cmp expect actual

'

test_expect_success 'mark initial state of origin/main' '
	(
		cd three &&
		git tag base-origin-main refs/remotes/origin/main
	)
'

test_expect_success 'explicit fetch should update tracking' '

	git branch -f side &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git fetch origin main &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" != "$n" &&
		test_must_fail git rev-parse --verify refs/remotes/origin/side
	)
'

test_expect_success 'explicit pull should update tracking' '

	git branch -f side &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git pull origin main &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" != "$n" &&
		test_must_fail git rev-parse --verify refs/remotes/origin/side
	)
'

test_expect_success '--refmap without command-line refspec replaces where remote.*.fetch stores' '
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git fetch --refmap="refs/heads/*:refs/remotes/none/*" origin &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" = "$n" &&
		git rev-parse --verify refs/remotes/none/main
	)
'

test_expect_success '--refmap stores remote.*.fetch entries without a destination and follows tags' '
	test_when_finished "git tag -d refmap-followed" &&
	test_when_finished "git -C three tag -d refmap-followed" &&
	test_when_finished "git -C three remote remove names" &&
	git tag refmap-followed &&
	(
		cd three &&
		git remote add names .. &&
		git config --unset-all remote.names.fetch &&
		git config remote.names.fetch main &&
		git fetch --refmap="refs/heads/*:refs/remotes/names/*" names &&
		git rev-parse --verify refs/remotes/names/main &&
		git rev-parse --verify refs/tags/refmap-followed
	)
'

test_expect_success '--refmap without a destination stores nothing and follows no tags' '
	test_when_finished "git tag -d refmap-unfollowed" &&
	git tag refmap-unfollowed &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		for refmap in "" refs/heads/main refs/heads/main:
		do
			git fetch --refmap="$refmap" origin || exit 1
		done &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" = "$n" &&
		test_must_fail git rev-parse --verify refs/tags/refmap-unfollowed
	)
'

test_expect_success '--prune with --refmap leaves the configured destinations alone' '
	test_when_finished "git -C three update-ref -d refs/remotes/origin/stale" &&
	(
		cd three &&
		git update-ref refs/remotes/origin/stale base-origin-main &&
		git fetch --prune --refmap="refs/heads/*:refs/remotes/none/*" origin &&
		git rev-parse --verify refs/remotes/origin/stale
	)
'

test_expect_success '--refmap is rejected when there are no refspecs to fetch' '
	(
		cd three &&
		test_must_fail git fetch --refmap="refs/heads/*:refs/remotes/none/*" .. 2>err &&
		test_grep "only meaningful with refspec" err
	)
'

test_expect_success 'explicit --refmap option overrides remote.*.fetch' '
	git branch -f side &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git fetch --refmap="refs/heads/*:refs/remotes/other/*" origin main &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" = "$n" &&
		test_must_fail git rev-parse --verify refs/remotes/origin/side &&
		git rev-parse --verify refs/remotes/other/main
	)
'

test_expect_success '--refmap is not applied to a refspec with a destination' '
	git branch -f side &&
	(
		cd three &&
		git fetch --refmap="refs/heads/*:refs/remotes/mapped/*" origin \
			main:refs/remotes/custom/main side: &&
		git rev-parse --verify refs/remotes/custom/main &&
		test_must_fail git rev-parse --verify refs/remotes/mapped/main &&
		git rev-parse --verify refs/remotes/mapped/side
	)
'

test_expect_success 'remote.*.fetchRefmap acts like --refmap on the command line' '
	test_when_finished "git -C three config --unset remote.origin.fetchRefmap" &&
	git branch -f side &&
	git -C three config remote.origin.fetchRefmap \
		"refs/heads/*:refs/remotes/other/*" &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git fetch origin main &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" = "$n" &&
		test_must_fail git rev-parse --verify refs/remotes/origin/side &&
		git rev-parse --verify refs/remotes/other/main
	)
'

check_fetched_refs () {
	git for-each-ref --format="%(refname)" refs/prefetch/ refs/remotes/ >actual &&
	cat >expect &&
	test_cmp expect actual
}

setup_refmap_repos () {
	test_when_finished "rm -fr fetch-refmap-upstream downstream" &&
	git init -b "$1" fetch-refmap-upstream &&
	test_commit -C fetch-refmap-upstream base &&
	shift &&
	for branch
	do
		git -C fetch-refmap-upstream branch "$branch" || return 1
	done &&
	git init downstream &&
	(
		cd downstream &&
		git remote add cabal ../fetch-refmap-upstream &&
		git config --unset-all remote.cabal.fetch &&
		git config remote.cabal.fetchRefmap \
			"+refs/heads/*:refs/remotes/cabal/*"
	)
}

test_expect_success 'remote.<name>.fetchRefmap without tracking (baseline)' '
	setup_refmap_repos main other &&
	(
		cd downstream &&

		# Nothing tracked, nothing fetched, no error.
		git fetch cabal &&
		check_fetched_refs <<-\EOF &&
		EOF

		# An ordinary remote.<name>.fetch still decides what is
		# fetched and where it is stored.
		git config remote.cabal.fetch "+refs/heads/*:refs/remotes/cabal/*" &&
		git fetch cabal &&
		check_fetched_refs <<-\EOF
		refs/remotes/cabal/HEAD
		refs/remotes/cabal/main
		refs/remotes/cabal/other
		EOF
	)
'

test_expect_success 'remote.<name>.fetchRefmap stores branches named in remote.<name>.fetch' '
	setup_refmap_repos master next seen other &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch master &&
		git config --add remote.cabal.fetch next &&
		git config --add remote.cabal.fetch seen &&
		git fetch cabal &&
		check_fetched_refs <<-\EOF &&
		refs/remotes/cabal/HEAD
		refs/remotes/cabal/master
		refs/remotes/cabal/next
		refs/remotes/cabal/seen
		EOF
		git rev-parse --verify refs/tags/base &&
		git branch --track topic cabal/next &&
		echo refs/remotes/cabal/next >expect &&
		git rev-parse --symbolic-full-name topic@{upstream} >actual &&
		test_cmp expect actual
	)
'

test_expect_success '--refmap on the command line overrides remote.<name>.fetchRefmap' '
	setup_refmap_repos master next &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch master &&
		git fetch --refmap="refs/heads/*:refs/remotes/other/*" cabal &&
		check_fetched_refs <<-\EOF
		refs/remotes/other/master
		EOF
	)
'

test_expect_success '--prefetch keeps an empty --refmap empty' '
	setup_refmap_repos master &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch \
			"+refs/heads/*:refs/remotes/cabal/*" &&
		git fetch --prefetch --refmap= cabal &&
		git for-each-ref refs/prefetch refs/remotes >actual &&
		test_must_be_empty actual
	)
'

test_expect_success '--prefetch keeps an empty remote.<name>.fetchRefmap empty' '
	setup_refmap_repos master &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch \
			"+refs/heads/*:refs/remotes/cabal/*" &&
		git config remote.cabal.fetchRefmap "" &&
		git fetch --prefetch cabal master:refs/remotes/custom/master &&
		git for-each-ref --format="%(refname)" refs/prefetch refs/remotes >actual &&
		echo refs/prefetch/remotes/custom/master >expect &&
		test_cmp expect actual
	)
'

test_expect_success '--prefetch stores a refspec without a destination through remote.<name>.fetchRefmap' '
	setup_refmap_repos master next &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch master &&
		git fetch --prefetch cabal &&
		check_fetched_refs <<-\EOF &&
		refs/prefetch/remotes/cabal/master
		EOF
		git fetch --prefetch cabal next &&
		check_fetched_refs <<-\EOF
		refs/prefetch/remotes/cabal/master
		refs/prefetch/remotes/cabal/next
		EOF
	)
'

test_expect_success '--prefetch does not store tags through remote.<name>.fetchRefmap' '
	setup_refmap_repos master &&
	(
		cd downstream &&
		git config --add remote.cabal.fetchRefmap "+refs/tags/*:refs/tags/*" &&
		git fetch --prefetch cabal base &&
		check_fetched_refs </dev/null
	)
'

test_expect_success 'remote.<name>.fetchRefmap is not applied to a remote.<name>.fetch entry with a destination' '
	setup_refmap_repos master next &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch \
			"+refs/heads/master:refs/remotes/custom/master" &&
		git config --add remote.cabal.fetch next &&
		git fetch cabal &&
		check_fetched_refs <<-\EOF
		refs/remotes/cabal/next
		refs/remotes/custom/master
		EOF
	)
'

test_expect_success 'remote.<name>.fetchRefmap is not applied to a command-line refspec with a destination' '
	setup_refmap_repos master next &&
	(
		cd downstream &&
		git fetch cabal master:refs/remotes/custom/master next &&
		check_fetched_refs <<-\EOF
		refs/remotes/cabal/next
		refs/remotes/custom/master
		EOF
	)
'

test_expect_success 'remote.<name>.fetchRefmap tracks a branch outside remote.<name>.fetch' '
	setup_refmap_repos main other &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch \
			"+refs/heads/main:refs/remotes/cabal/main" &&
		git fetch cabal other &&
		git branch --track topic cabal/other &&
		test_cmp_config cabal branch.topic.remote &&
		test_cmp_config refs/heads/other branch.topic.merge &&
		echo refs/remotes/cabal/other >expect &&
		git rev-parse --symbolic-full-name topic@{upstream} >actual &&
		test_cmp expect actual
	)
'

test_expect_success 'remote.<name>.fetchRefmap does not track a branch excluded by remote.<name>.fetch' '
	setup_refmap_repos main secret &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch \
			"+refs/heads/*:refs/remotes/cabal/*" &&
		git config --add remote.cabal.fetch "^refs/heads/secret" &&
		git fetch cabal secret &&
		git rev-parse --verify refs/remotes/cabal/secret &&
		test_must_fail git branch --track topic cabal/secret 2>err &&
		test_grep "not a branch" err
	)
'

test_expect_success 'git remote rename moves the refs stored through remote.<name>.fetchRefmap' '
	setup_refmap_repos main other &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch main &&
		git fetch cabal other &&
		git branch --track topic cabal/other &&
		git remote rename cabal clique 2>err &&
		test_grep ! "Not updating" err &&
		test_cmp_config main remote.clique.fetch &&
		test_cmp_config "+refs/heads/*:refs/remotes/clique/*" \
			remote.clique.fetchRefmap &&
		check_fetched_refs <<-\EOF &&
		refs/remotes/clique/other
		EOF
		echo refs/remotes/clique/other >expect &&
		git rev-parse --symbolic-full-name topic@{upstream} >actual &&
		test_cmp expect actual
	)
'

test_expect_success 'git remote rename warns about a remote.<name>.fetchRefmap entry it does not update' '
	setup_refmap_repos main &&
	(
		cd downstream &&
		git config --add remote.cabal.fetchRefmap \
			"+refs/heads/*:refs/custom/*" &&
		git remote rename cabal clique 2>err &&
		test_grep "Not updating non-default fetch refmap" err
	)
'

test_expect_success 'git remote show lists the branches stored through remote.<name>.fetchRefmap' '
	setup_refmap_repos main other unfetched &&
	(
		cd downstream &&
		git config --add remote.cabal.fetch main &&
		git fetch cabal other &&
		git remote show cabal >output &&
		test_grep "main  *new (next fetch will store in remotes/cabal)" output &&
		test_grep "other  *tracked" output &&
		test_grep ! unfetched output &&
		git fetch cabal &&
		git remote show cabal >output &&
		test_grep "main  *tracked" output
	)
'

test_expect_success 'explicitly empty --refmap option disables remote.*.fetch' '
	git branch -f side &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git fetch --refmap="" origin main &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" = "$n" &&
		test_must_fail git rev-parse --verify refs/remotes/origin/side
	)
'

test_expect_success 'configured fetch updates tracking' '

	git branch -f side &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git fetch origin &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" != "$n" &&
		git rev-parse --verify refs/remotes/origin/side
	)
'

test_expect_success 'non-matching refspecs do not confuse tracking update' '
	git update-ref refs/odd/location HEAD &&
	(
		cd three &&
		git update-ref refs/remotes/origin/main base-origin-main &&
		git config --add remote.origin.fetch \
			refs/odd/location:refs/remotes/origin/odd &&
		o=$(git rev-parse --verify refs/remotes/origin/main) &&
		git fetch origin main &&
		n=$(git rev-parse --verify refs/remotes/origin/main) &&
		test "$o" != "$n" &&
		test_must_fail git rev-parse --verify refs/remotes/origin/odd
	)
'

test_expect_success 'pushing nonexistent branch by mistake should not segv' '

	test_must_fail git push seven no:no

'

test_expect_success 'auto tag following fetches minimum' '

	git clone .git follow &&
	git checkout HEAD^0 &&
	(
		for i in 1 2 3 4 5 6 7
		do
			echo $i >>file &&
			git commit -m $i -a &&
			git tag -a -m $i excess-$i || exit 1
		done
	) &&
	git checkout main &&
	(
		cd follow &&
		git fetch
	)
'

test_expect_success 'refuse to fetch into the current branch' '

	test_must_fail git fetch . side:main

'

test_expect_success 'fetch into the current branch with --update-head-ok' '

	git fetch --update-head-ok . side:main

'

test_expect_success 'fetch --dry-run does not touch FETCH_HEAD, but still prints what would be written' '
	rm -f .git/FETCH_HEAD err &&
	git fetch --dry-run . 2>err &&
	! test -f .git/FETCH_HEAD &&
	test_grep FETCH_HEAD err
'

test_expect_success '--no-write-fetch-head does not touch FETCH_HEAD, and does not print what would be written' '
	rm -f .git/FETCH_HEAD err &&
	git fetch --no-write-fetch-head . 2>err &&
	! test -f .git/FETCH_HEAD &&
	test_grep ! FETCH_HEAD err
'

test_expect_success '--write-fetch-head gets defeated by --dry-run' '
	rm -f .git/FETCH_HEAD &&
	git fetch --dry-run --write-fetch-head . &&
	! test -f .git/FETCH_HEAD
'

test_expect_success "should be able to fetch with duplicate refspecs" '
	mkdir dups &&
	(
		cd dups &&
		git init &&
		git config branch.main.remote three &&
		git config remote.three.url ../three/.git &&
		git config remote.three.fetch +refs/heads/*:refs/remotes/origin/* &&
		git config --add remote.three.fetch +refs/heads/*:refs/remotes/origin/* &&
		git fetch three
	)
'

test_expect_success 'LHS of refspec follows ref disambiguation rules' '
	mkdir lhs-ambiguous &&
	(
		cd lhs-ambiguous &&
		git init server &&
		test_commit -C server unwanted &&
		test_commit -C server wanted &&

		git init client &&

		# Check a name coming after "refs" alphabetically ...
		git -C server update-ref refs/heads/s wanted &&
		git -C server update-ref refs/heads/refs/heads/s unwanted &&
		git -C client fetch ../server +refs/heads/s:refs/heads/checkthis &&
		git -C server rev-parse wanted >expect &&
		git -C client rev-parse checkthis >actual &&
		test_cmp expect actual &&

		# ... and one before.
		git -C server update-ref refs/heads/q wanted &&
		git -C server update-ref refs/heads/refs/heads/q unwanted &&
		git -C client fetch ../server +refs/heads/q:refs/heads/checkthis &&
		git -C server rev-parse wanted >expect &&
		git -C client rev-parse checkthis >actual &&
		test_cmp expect actual &&

		# Tags are preferred over branches like refs/{heads,tags}/*
		git -C server update-ref refs/tags/t wanted &&
		git -C server update-ref refs/heads/t unwanted &&
		git -C client fetch ../server +t:refs/heads/checkthis &&
		git -C server rev-parse wanted >expect &&
		git -C client rev-parse checkthis >actual
	)
'

test_expect_success 'fetch with "./"-prefixed branch.<name>.merge does not mark any ref for merge' '
	mkdir dotslash-merge-default-refspec &&
	(
		cd dotslash-merge-default-refspec &&
		git init -b main server &&
		test_commit -C server one &&
		git -C server branch other &&
		test_commit -C server two &&

		# The bogus ./refs/heads/main should not match the remote refs/heads/main.
		git clone server client &&
		git -C client config branch.main.merge ./refs/heads/main &&
		git -C client fetch &&
		{
			echo "$(git -C server rev-parse main)	not-for-merge" &&
			echo "$(git -C server rev-parse other)	not-for-merge"
		} >expect &&
		cut -f -2 client/.git/FETCH_HEAD >actual &&
		test_cmp expect actual
	)
'

test_expect_success 'fetch protocol v0 with "./"-prefixed branch.<name>.merge does not match any remote ref' '
	mkdir dotslash-merge-fetch-protocol-v0 &&
	(
		cd dotslash-merge-fetch-protocol-v0 &&
		git init -b main server &&
		test_commit -C server one &&
		git -C server branch other &&
		test_commit -C server two &&

		# Omit refs/heads/main from the fetch refspec so that the merge
		# source is instead looked up among the refs the remote advertised.
		git clone server client-v0 &&
		git -C client-v0 config remote.origin.fetch \
			+refs/heads/other:refs/remotes/origin/other &&
		git -C client-v0 config branch.main.merge ./refs/heads/main &&
		git -C client-v0 -c protocol.version=0 fetch &&
		echo "$(git -C server rev-parse other)	not-for-merge" >expect &&
		cut -f -2 client-v0/.git/FETCH_HEAD >actual &&
		test_cmp expect actual
	)
'

test_expect_success 'fetch.writeCommitGraph' '
	git clone three write &&
	(
		cd three &&
		test_commit new
	) &&
	(
		cd write &&
		git -c fetch.writeCommitGraph fetch origin &&
		test_path_is_file .git/objects/info/commit-graphs/commit-graph-chain
	)
'

test_expect_success 'fetch.writeCommitGraph adds fetched commits incrementally' '
	git init incremental-source &&
	test_commit -C incremental-source one &&
	git clone incremental-source incremental-dest &&
	test_commit -C incremental-dest local &&
	git -C incremental-dest commit-graph write --reachable --split &&
	test_commit -C incremental-source two &&
	test_commit -C incremental-source three &&
	(
		cd incremental-dest &&
		git -c fetch.writeCommitGraph=true fetch origin &&
		test-tool read-graph commit-info three two local
	)
'

test_expect_success 'fetch.writeCommitGraph does not add unrelated commits' '
	git init unrelated-source &&
	test_commit -C unrelated-source initial &&
	git clone unrelated-source unrelated-dest &&
	git -C unrelated-dest commit-graph write --reachable --split &&
	test_commit -C unrelated-source fetched &&
	(
		cd unrelated-dest &&
		test_env GIT_TEST_COMMIT_GRAPH=0 test_commit local-only &&
		git -c fetch.writeCommitGraph=true fetch origin &&
		test-tool read-graph commit-info fetched &&
		test_expect_code 1 \
			test-tool read-graph commit-info local-only 2>/dev/null
	)
'

test_expect_success 'fetch.writeCommitGraph skips write on no-op fetch' '
	git init noop-source &&
	test_commit -C noop-source one &&
	git clone noop-source noop-dest &&
	git -C noop-dest commit-graph write --reachable --split &&
	(
		cd noop-dest &&
		GIT_TRACE2_EVENT="$(pwd)/trace2.txt" \
			git -c fetch.writeCommitGraph=true fetch origin &&
		test_region ! fetch write-commit-graph trace2.txt
	)
'

test_expect_success 'fetch.writeCommitGraph falls back to reachable scan without existing graph' '
	git init first-graph-source &&
	test_commit -C first-graph-source base &&
	git clone first-graph-source first-graph-dest &&
	test_commit -C first-graph-source fetched &&
	(
		cd first-graph-dest &&
		test_commit local &&
		rm -rf .git/objects/info/commit-graphs &&
		rm -f .git/objects/info/commit-graph &&
		git -c fetch.writeCommitGraph=true fetch origin &&
		test-tool read-graph commit-info fetched local base
	)
'

test_expect_success 'fetch.writeCommitGraph with submodules' '
	test_config_global protocol.file.allow always &&
	git clone dups super &&
	(
		cd super &&
		git submodule add "file://$TRASH_DIRECTORY/three" &&
		git commit -m "add submodule"
	) &&
	git clone "super" super-clone &&
	(
		cd super-clone &&
		rm -rf .git/objects/info &&
		git -c fetch.writeCommitGraph=true fetch origin &&
		test_path_is_file .git/objects/info/commit-graphs/commit-graph-chain &&
		git -c fetch.writeCommitGraph=true fetch --recurse-submodules origin
	)
'

# fetches from first configured url
test_expect_success 'fetch from multiple configured URLs in single remote' '
	git init url1 &&
	git remote add multipleurls url1 &&
	git remote set-url --add multipleurls url2 &&
	git fetch multipleurls
'

# configured prune tests

set_config_tristate () {
	# var=$1 val=$2
	case "$2" in
	unset)
		test_unconfig "$1"
		;;
	*)
		git config "$1" "$2"
		key=$(echo $1 | sed -e 's/^remote\.origin/fetch/')
		git_fetch_c="$git_fetch_c -c $key=$2"
		;;
	esac
}

test_configured_prune () {
	test_configured_prune_type "$@" "name"
	test_configured_prune_type "$@" "link"
}

test_configured_prune_type () {
	fetch_prune=$1
	remote_origin_prune=$2
	fetch_prune_tags=$3
	remote_origin_prune_tags=$4
	expected_branch=$5
	expected_tag=$6
	cmdline=$7
	mode=$8

	if test -z "$cmdline_setup"
	then
		test_expect_success 'setup cmdline_setup variable for subsequent test' '
			remote_url="file://$(git -C one config remote.origin.url)" &&
			remote_fetch="$(git -C one config remote.origin.fetch)" &&
			cmdline_setup="\"$remote_url\" \"$remote_fetch\""
		'
	fi

	if test "$mode" = 'link'
	then
		new_cmdline=""

		if test "$cmdline" = ""
		then
			new_cmdline=$cmdline_setup
		else
			new_cmdline=$(perl -e '
				my ($cmdline, $url) = @ARGV;
				$cmdline =~ s[origin(?!/)][quotemeta($url)]ge;
				print $cmdline;
			' -- "$cmdline" "$remote_url")
		fi

		if test "$fetch_prune_tags" = 'true' ||
		   test "$remote_origin_prune_tags" = 'true'
		then
			if ! printf '%s' "$cmdline\n" | grep -q refs/remotes/origin/
			then
				new_cmdline="$new_cmdline refs/tags/*:refs/tags/*"
			fi
		fi

		cmdline="$new_cmdline"
	fi

	test_expect_success "$mode prune fetch.prune=$1 remote.origin.prune=$2 fetch.pruneTags=$3 remote.origin.pruneTags=$4${7:+ $7}; branch:$5 tag:$6" '
		# make sure a newbranch is there in . and also in one
		git branch -f newbranch &&
		git tag -f newtag &&
		(
			cd one &&
			test_unconfig fetch.prune &&
			test_unconfig fetch.pruneTags &&
			test_unconfig remote.origin.prune &&
			test_unconfig remote.origin.pruneTags &&
			git fetch '"$cmdline_setup"' &&
			git rev-parse --verify refs/remotes/origin/newbranch &&
			git rev-parse --verify refs/tags/newtag
		) &&

		# now remove them
		git branch -d newbranch &&
		git tag -d newtag &&

		# then test
		(
			cd one &&
			git_fetch_c="" &&
			set_config_tristate fetch.prune $fetch_prune &&
			set_config_tristate fetch.pruneTags $fetch_prune_tags &&
			set_config_tristate remote.origin.prune $remote_origin_prune &&
			set_config_tristate remote.origin.pruneTags $remote_origin_prune_tags &&

			if test "$mode" != "link"
			then
				git_fetch_c=""
			fi &&
			git$git_fetch_c fetch '"$cmdline"' &&
			case "$expected_branch" in
			pruned)
				test_must_fail git rev-parse --verify refs/remotes/origin/newbranch
				;;
			kept)
				git rev-parse --verify refs/remotes/origin/newbranch
				;;
			esac &&
			case "$expected_tag" in
			pruned)
				test_must_fail git rev-parse --verify refs/tags/newtag
				;;
			kept)
				git rev-parse --verify refs/tags/newtag
				;;
			esac
		)
	'
}

# $1 config: fetch.prune
# $2 config: remote.<name>.prune
# $3 config: fetch.pruneTags
# $4 config: remote.<name>.pruneTags
# $5 expect: branch to be pruned?
# $6 expect: tag to be pruned?
# $7 git-fetch $cmdline:
#
#                     $1    $2    $3    $4    $5     $6     $7
test_configured_prune unset unset unset unset kept   kept   ""
test_configured_prune unset unset unset unset kept   kept   "--no-prune"
test_configured_prune unset unset unset unset pruned kept   "--prune"
test_configured_prune unset unset unset unset kept   pruned \
	"--prune origin refs/tags/*:refs/tags/*"
test_configured_prune unset unset unset unset pruned pruned \
	"--prune origin refs/tags/*:refs/tags/* +refs/heads/*:refs/remotes/origin/*"

test_configured_prune false unset unset unset kept   kept   ""
test_configured_prune false unset unset unset kept   kept   "--no-prune"
test_configured_prune false unset unset unset pruned kept   "--prune"

test_configured_prune true  unset unset unset pruned kept   ""
test_configured_prune true  unset unset unset pruned kept   "--prune"
test_configured_prune true  unset unset unset kept   kept   "--no-prune"

test_configured_prune unset false unset unset kept   kept   ""
test_configured_prune unset false unset unset kept   kept   "--no-prune"
test_configured_prune unset false unset unset pruned kept   "--prune"

test_configured_prune false false unset unset kept   kept   ""
test_configured_prune false false unset unset kept   kept   "--no-prune"
test_configured_prune false false unset unset pruned kept   "--prune"
test_configured_prune false false unset unset kept   pruned \
	"--prune origin refs/tags/*:refs/tags/*"
test_configured_prune false false unset unset pruned pruned \
	"--prune origin refs/tags/*:refs/tags/* +refs/heads/*:refs/remotes/origin/*"

test_configured_prune true  false unset unset kept   kept   ""
test_configured_prune true  false unset unset pruned kept   "--prune"
test_configured_prune true  false unset unset kept   kept   "--no-prune"

test_configured_prune unset true  unset unset pruned kept   ""
test_configured_prune unset true  unset unset kept   kept   "--no-prune"
test_configured_prune unset true  unset unset pruned kept   "--prune"

test_configured_prune false true  unset unset pruned kept   ""
test_configured_prune false true  unset unset kept   kept   "--no-prune"
test_configured_prune false true  unset unset pruned kept   "--prune"

test_configured_prune true  true  unset unset pruned kept   ""
test_configured_prune true  true  unset unset pruned kept   "--prune"
test_configured_prune true  true  unset unset kept   kept   "--no-prune"
test_configured_prune true  true  unset unset kept   pruned \
	"--prune origin refs/tags/*:refs/tags/*"
test_configured_prune true  true  unset unset pruned pruned \
	"--prune origin refs/tags/*:refs/tags/* +refs/heads/*:refs/remotes/origin/*"

# --prune-tags on its own does nothing, needs --prune as well, same
# for fetch.pruneTags without fetch.prune
test_configured_prune unset unset unset unset kept kept     "--prune-tags"
test_configured_prune unset unset true unset  kept kept     ""
test_configured_prune unset unset unset true  kept kept     ""

# These will prune the tags
test_configured_prune unset unset unset unset pruned pruned "--prune --prune-tags"
test_configured_prune true  unset true  unset pruned pruned ""
test_configured_prune unset true  unset true  pruned pruned ""

# remote.<name>.pruneTags overrides fetch.pruneTags, just like
# remote.<name>.prune overrides fetch.prune if set.
test_configured_prune true  unset true unset pruned pruned  ""
test_configured_prune false true  false true  pruned pruned ""
test_configured_prune true  false true  false kept   kept   ""

# When --prune-tags is supplied it's ignored if an explicit refspec is
# given, same for the configuration options.
test_configured_prune unset unset unset unset pruned kept \
	"--prune --prune-tags origin +refs/heads/*:refs/remotes/origin/*"
test_configured_prune unset unset true  unset pruned kept \
	"--prune origin +refs/heads/*:refs/remotes/origin/*"
test_configured_prune unset unset unset true pruned  kept \
	"--prune origin +refs/heads/*:refs/remotes/origin/*"

# Pruning that also takes place if a file:// url replaces a named
# remote. However, because there's no implicit
# +refs/heads/*:refs/remotes/origin/* refspec and supplying it on the
# command-line negates --prune-tags, the branches will not be pruned.
test_configured_prune_type unset unset unset unset kept   kept   "origin --prune-tags" "name"
test_configured_prune_type unset unset unset unset kept   kept   "origin --prune-tags" "link"
test_configured_prune_type unset unset unset unset pruned pruned "origin --prune --prune-tags" "name"
test_configured_prune_type unset unset unset unset kept   pruned "origin --prune --prune-tags" "link"
test_configured_prune_type unset unset unset unset pruned pruned "--prune --prune-tags origin" "name"
test_configured_prune_type unset unset unset unset kept   pruned "--prune --prune-tags origin" "link"
test_configured_prune_type unset unset true  unset pruned pruned "--prune origin" "name"
test_configured_prune_type unset unset true  unset kept   pruned "--prune origin" "link"
test_configured_prune_type unset unset unset true  pruned pruned "--prune origin" "name"
test_configured_prune_type unset unset unset true  kept   pruned "--prune origin" "link"
test_configured_prune_type true  unset true  unset pruned pruned "origin" "name"
test_configured_prune_type true  unset true  unset kept   pruned "origin" "link"
test_configured_prune_type unset  true true  unset pruned pruned "origin" "name"
test_configured_prune_type unset  true true  unset kept   pruned "origin" "link"
test_configured_prune_type unset  true unset true  pruned pruned "origin" "name"
test_configured_prune_type unset  true unset true  kept   pruned "origin" "link"

# When all remote.origin.fetch settings are deleted a --prune
# --prune-tags still implicitly supplies refs/tags/*:refs/tags/* so
# tags, but not tracking branches, will be deleted.
test_expect_success 'remove remote.origin.fetch "one"' '
	(
		cd one &&
		git config --unset-all remote.origin.fetch
	)
'
test_configured_prune_type unset unset unset unset kept pruned "origin --prune --prune-tags" "name"
test_configured_prune_type unset unset unset unset kept pruned "origin --prune --prune-tags" "link"

test_expect_success 'all boundary commits are excluded' '
	test_commit base &&
	test_commit oneside &&
	git checkout HEAD^ &&
	test_commit otherside &&
	git checkout main &&
	test_tick &&
	git merge otherside &&
	ad=$(git log --no-walk --format=%ad HEAD) &&

	# If the a different name hash function is used here, then no delta
	# pair is found and the bundle does not expand to three objects
	# when fixing the thin object.
	GIT_TEST_NAME_HASH_VERSION=1 \
		git bundle create twoside-boundary.bdl main --since="$ad" &&
	test_bundle_object_count --thin twoside-boundary.bdl 3
'

test_expect_success 'fetch --prune prints the remotes url' '
	git branch goodbye &&
	git clone . only-prunes &&
	git branch -D goodbye &&
	(
		cd only-prunes &&
		git fetch --prune origin 2>&1 | head -n1 >../actual
	) &&
	echo "From $(pwd)/." >expect &&
	test_cmp expect actual
'

test_expect_success 'branchname D/F conflict resolved by --prune' '
	git branch dir/file &&
	git clone . prune-df-conflict &&
	git branch -D dir/file &&
	git branch dir &&
	(
		cd prune-df-conflict &&
		git fetch --prune &&
		git rev-parse origin/dir >../actual
	) &&
	git rev-parse dir >expect &&
	test_cmp expect actual
'

test_expect_success 'branchname D/F conflict rejected with targeted error message' '
	git clone . df-conflict-error &&
	git branch dir_conflict &&
	(
		cd df-conflict-error &&
		git update-ref refs/remotes/origin/dir_conflict/file HEAD &&
		test_must_fail git fetch 2>err &&
		test_grep "error: some local refs could not be updated; try running" err &&
		test_grep " ${SQ}git remote prune origin${SQ} to remove any old, conflicting branches" err &&
		git pack-refs --all &&
		test_must_fail git fetch 2>err-packed &&
		test_grep "error: some local refs could not be updated; try running" err-packed &&
		test_grep " ${SQ}git remote prune origin${SQ} to remove any old, conflicting branches" err-packed
	)
'

test_expect_success 'fetching a one-level ref works' '
	test_commit extra &&
	git reset --hard HEAD^ &&
	git update-ref refs/foo extra &&
	git init one-level &&
	(
		cd one-level &&
		git fetch .. HEAD refs/foo
	)
'

test_expect_success 'fetching with auto-gc does not lock up' '
	write_script askyesno <<-\EOF &&
	echo "$*" &&
	false
	EOF
	git clone "file://$PWD" auto-gc &&
	test_commit test2 &&
	(
		cd auto-gc &&
		git config fetch.unpackLimit 1 &&
		git config gc.autoPackLimit 1 &&
		git config gc.autoDetach false &&
		git config maintenance.strategy gc &&
		GIT_ASK_YESNO="$TRASH_DIRECTORY/askyesno" git fetch --verbose >fetch.out 2>&1 &&
		test_grep "Auto packing the repository" fetch.out &&
		test_grep ! "Should I try again" fetch.out
	)
'

for section in fetch transfer
do
	test_expect_success "$section.hideRefs affects connectivity check" '
		GIT_TRACE="$PWD"/trace git -c $section.hideRefs=refs -c \
			$section.hideRefs="!refs/tags/" fetch &&
		test_grep "git rev-list .*--exclude-hidden=fetch" trace
	'
done

test_expect_success 'prepare source branch' '
	echo one >onebranch &&
	git checkout --orphan onebranch &&
	git rm --cached -r . &&
	git add onebranch &&
	git commit -m onebranch &&
	git rev-list --objects onebranch -- >actual &&
	# 3 objects should be created, at least ...
	test 3 -le $(wc -l <actual)
'

validate_store_type () {
	git -C dest count-objects -v >actual &&
	case "$store_type" in
	packed)
		grep "^count: 0$" actual ;;
	loose)
		grep "^packs: 0$" actual ;;
	esac || {
		echo "store_type is $store_type"
		cat actual
		false
	}
}

test_unpack_limit () {
	store_type=$1

	case "$store_type" in
	packed) fetch_limit=1 transfer_limit=10000 ;;
	loose) fetch_limit=10000 transfer_limit=1 ;;
	esac

	test_expect_success "fetch trumps transfer limit" '
		rm -fr dest &&
		git --bare init dest &&
		git -C dest config fetch.unpacklimit $fetch_limit &&
		git -C dest config transfer.unpacklimit $transfer_limit &&
		git -C dest fetch .. onebranch &&
		validate_store_type
	'
}

test_unpack_limit packed
test_unpack_limit loose

setup_negotiation_tip () {
	SERVER="$1"
	URL="$2"
	USE_PROTOCOL_V2="$3"

	rm -rf "$SERVER" client trace &&
	git init -b main "$SERVER" &&
	test_commit -C "$SERVER" alpha_1 &&
	test_commit -C "$SERVER" alpha_2 &&
	git -C "$SERVER" checkout --orphan beta &&
	test_commit -C "$SERVER" beta_1 &&
	test_commit -C "$SERVER" beta_2 &&

	git clone "$URL" client &&

	if test "$USE_PROTOCOL_V2" -eq 1
	then
		git -C "$SERVER" config protocol.version 2 &&
		git -C client config protocol.version 2
	fi &&

	test_commit -C "$SERVER" beta_s &&
	git -C "$SERVER" checkout main &&
	test_commit -C "$SERVER" alpha_s &&
	git -C "$SERVER" tag -d alpha_1 alpha_2 beta_1 beta_2
}

check_negotiation_tip () {
	# Ensure that {alpha,beta}_1 are sent as "have", but not {alpha_beta}_2
	ALPHA_1=$(git -C client rev-parse alpha_1) &&
	grep "fetch> have $ALPHA_1" trace &&
	BETA_1=$(git -C client rev-parse beta_1) &&
	grep "fetch> have $BETA_1" trace &&
	ALPHA_2=$(git -C client rev-parse alpha_2) &&
	! grep "fetch> have $ALPHA_2" trace &&
	BETA_2=$(git -C client rev-parse beta_2) &&
	! grep "fetch> have $BETA_2" trace
}

test_expect_success '--negotiation-tip limits "have" lines sent' '
	setup_negotiation_tip server server 0 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-tip=alpha_1 --negotiation-tip=beta_1 \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success '--negotiation-tip understands globs' '
	setup_negotiation_tip server server 0 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-tip=*_1 \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success '--negotiation-tip understands abbreviated SHA-1' '
	setup_negotiation_tip server server 0 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-tip=$(git -C client rev-parse --short alpha_1) \
		--negotiation-tip=$(git -C client rev-parse --short beta_1) \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success '--negotiation-tip rejects missing OIDs' '
	setup_negotiation_tip server server 0 &&
	test_must_fail git -C client fetch \
		--negotiation-tip=alpha_1 \
		--negotiation-tip=$(test_oid zero) \
		origin alpha_s beta_s 2>err &&
	cat >fatal-expect <<-EOF &&
	fatal: the object $(test_oid zero) does not exist
EOF
	grep fatal: err >fatal-actual &&
	test_cmp fatal-expect fatal-actual
'

test_expect_success '--negotiation-tip ignores missing refs and invalid hashes' '
	setup_negotiation_tip server server 0 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-tip=alpha_1 --negotiation-tip=beta_1 \
		--negotiation-tip=no-such-ref \
		--negotiation-tip=invalid-hash \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success '--negotiation-restrict limits "have" lines sent' '
	setup_negotiation_tip server server 0 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 --negotiation-restrict=beta_1 \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success '--negotiation-restrict understands globs' '
	setup_negotiation_tip server server 0 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=*_1 \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success '--negotiation-restrict and --negotiation-tip can be mixed' '
	setup_negotiation_tip server server 0 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 \
		--negotiation-tip=beta_1 \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success 'remote.<name>.negotiationRestrict used as default' '
	setup_negotiation_tip server server 0 &&

	# test the reset of the list on an empty value
	git -C client config --add remote.origin.negotiationRestrict alpha_2 &&
	git -C client config --add remote.origin.negotiationRestrict "" &&
	git -C client config --add remote.origin.negotiationRestrict alpha_1 &&
	git -C client config --add remote.origin.negotiationRestrict beta_1 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

test_expect_success 'CLI --negotiation-restrict overrides remote config' '
	setup_negotiation_tip server server 0 &&
	git -C client config --add remote.origin.negotiationRestrict alpha_1 &&
	git -C client config --add remote.origin.negotiationRestrict beta_1 &&
	ALPHA_1=$(git -C client rev-parse alpha_1) &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 \
		origin alpha_s beta_s &&
	test_grep "fetch> have $ALPHA_1" trace &&
	BETA_1=$(git -C client rev-parse beta_1) &&
	test_grep ! "fetch> have $BETA_1" trace
'

test_expect_success '--negotiation-include includes configured refs as haves' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 \
		--negotiation-include=refs/tags/beta_1 \
		origin alpha_s beta_s &&

	ALPHA_1=$(git -C client rev-parse alpha_1) &&
	test_grep "fetch> have $ALPHA_1" trace &&
	BETA_1=$(git -C client rev-parse beta_1) &&
	test_grep "fetch> have $BETA_1" trace
'

test_expect_success '--negotiation-include works with glob patterns' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 \
		--negotiation-include="refs/tags/beta_*" \
		origin alpha_s beta_s &&

	BETA_1=$(git -C client rev-parse beta_1) &&
	test_grep "fetch> have $BETA_1" trace &&
	BETA_2=$(git -C client rev-parse beta_2) &&
	test_grep "fetch> have $BETA_2" trace
'

test_expect_success '--negotiation-include is additive with negotiation' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-include=refs/tags/beta_1 \
		origin alpha_s beta_s &&

	BETA_1=$(git -C client rev-parse beta_1) &&
	test_grep "fetch> have $BETA_1" trace
'

test_expect_success '--negotiation-include ignores non-existent refs silently' '
	setup_negotiation_tip server server 0 &&

	git -C client fetch --quiet \
		--negotiation-restrict=alpha_1 \
		--negotiation-include=refs/tags/nonexistent \
		origin alpha_s beta_s 2>err &&
	test_must_be_empty err
'

test_expect_success '--negotiation-include avoids duplicates with negotiator' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	ALPHA_1=$(git -C client rev-parse alpha_1) &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 \
		--negotiation-include=refs/tags/alpha_1 \
		origin alpha_s beta_s &&

	test_grep "fetch> have $ALPHA_1" trace >matches &&
	test_line_count = 1 matches
'

test_expect_success 'remote.<name>.negotiationInclude used as default for --negotiation-include' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	# test the reset of the list on an empty value
	git -C client config --add remote.origin.negotiationInclude refs/tags/alpha_1 &&
	git -C client config --add remote.origin.negotiationInclude "" &&
	git -C client config --add remote.origin.negotiationInclude refs/tags/beta_1 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=beta_2 \
		origin alpha_s beta_s &&

	ALPHA_1=$(git -C client rev-parse alpha_1) &&
	test_grep ! "fetch> have $ALPHA_1" trace &&
	BETA_1=$(git -C client rev-parse beta_1) &&
	test_grep "fetch> have $BETA_1" trace
'

test_expect_success 'remote.<name>.negotiationInclude works with glob patterns' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	git -C client config --add remote.origin.negotiationInclude "refs/tags/beta_*" &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 \
		origin alpha_s beta_s &&

	BETA_1=$(git -C client rev-parse beta_1) &&
	test_grep "fetch> have $BETA_1" trace &&
	BETA_2=$(git -C client rev-parse beta_2) &&
	test_grep "fetch> have $BETA_2" trace
'

test_expect_success 'CLI --negotiation-include overrides remote.<name>.negotiationInclude' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	git -C client config --add remote.origin.negotiationInclude refs/tags/beta_2 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-restrict=alpha_1 \
		--negotiation-include=refs/tags/beta_1 \
		origin alpha_s beta_s &&

	BETA_1=$(git -C client rev-parse beta_1) &&
	test_grep "fetch> have $BETA_1" trace &&
	BETA_2=$(git -C client rev-parse beta_2) &&
	test_grep ! "fetch> have $BETA_2" trace
'

test_expect_success '--negotiation-include avoids duplicates with v0' '
	test_when_finished rm -f trace &&
	setup_negotiation_tip server server 0 &&

	ALPHA_1=$(git -C client rev-parse alpha_1) &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client \
		-c protocol.version=0 fetch \
		--negotiation-restrict=alpha_1 \
		--negotiation-include=refs/tags/alpha_1 \
		origin alpha_s beta_s &&

	test_grep "fetch> have $ALPHA_1" trace >matches &&
	test_line_count = 1 matches
'

test_expect_success SYMLINKS 'clone does not get confused by a D/F conflict' '
	git init df-conflict &&
	(
		cd df-conflict &&
		ln -s .git a &&
		git add a &&
		test_tick &&
		git commit -m symlink &&
		test_commit a- &&
		rm a &&
		mkdir -p a/hooks &&
		write_script a/hooks/post-checkout <<-EOF &&
		echo WHOOPSIE >&2
		echo whoopsie >"$TRASH_DIRECTORY"/whoops
		EOF
		git add a/hooks/post-checkout &&
		test_tick &&
		git commit -m post-checkout
	) &&
	git clone df-conflict clone 2>err &&
	test_grep ! WHOOPS err &&
	test_path_is_missing whoops
'

test_expect_success CASE_INSENSITIVE_FS,REFFILES 'existing references in a case insensitive filesystem' '
	test_when_finished rm -rf case_insensitive &&
	(
		git init --bare case_insensitive &&
		cd case_insensitive &&
		git remote add origin -- ../case_sensitive &&
		test_must_fail git fetch -f origin "refs/heads/*:refs/heads/*" 2>err &&
		test_grep "You${SQ}re on a case-insensitive filesystem" err &&
		git rev-parse refs/heads/main >expect &&
		git rev-parse refs/heads/branch1 >actual &&
		test_cmp expect actual
	)
'

test_expect_success REFFILES 'existing reference lock in repo' '
	test_when_finished rm -rf base repo &&
	(
		git init --ref-storage-format=reftable base &&
		cd base &&
		echo >file update &&
		git add . &&
		git commit -m "updated" &&
		git branch -M main &&

		git update-ref refs/heads/foo @ &&
		git update-ref refs/heads/branch @ &&
		cd .. &&

		git init --ref-storage-format=files --bare repo &&
		cd repo &&
		git remote add origin ../base &&
		touch refs/heads/foo.lock &&
		test_must_fail git fetch -f origin "refs/heads/*:refs/heads/*" 2>err &&
		test_grep -e "error: cannot lock ref ${SQ}refs/heads/foo${SQ}: Unable to create" -e "refs/heads/foo.lock${SQ}: File exists." err &&
		git rev-parse refs/heads/main >expect &&
		git rev-parse refs/heads/branch >actual &&
		test_cmp expect actual
	)
'

test_expect_success CASE_INSENSITIVE_FS,REFFILES 'F/D conflict on case insensitive filesystem' '
	test_when_finished rm -rf case_insensitive &&
	(
		git init --bare case_insensitive &&
		cd case_insensitive &&
		git remote add origin -- ../case_sensitive_fd &&
		test_must_fail git fetch -f origin "refs/heads/*:refs/heads/*" 2>err &&
		test_grep "cannot process ${SQ}refs/remotes/origin/foo${SQ} and ${SQ}refs/remotes/origin/foo/bar${SQ} at the same time" err &&
		git rev-parse refs/heads/main >expect &&
		git rev-parse refs/heads/foo/bar >actual &&
		test_cmp expect actual
	)
'

test_expect_success CASE_INSENSITIVE_FS,REFFILES 'D/F conflict on case insensitive filesystem' '
	test_when_finished rm -rf case_insensitive &&
	(
		git init --bare case_insensitive &&
		cd case_insensitive &&
		git remote add origin -- ../case_sensitive_df &&
		test_must_fail git fetch -f origin "refs/heads/*:refs/heads/*" 2>err &&
		test_grep "cannot lock ref ${SQ}refs/remotes/origin/foo${SQ}: there is a non-empty directory ${SQ}./refs/remotes/origin/foo${SQ} blocking reference ${SQ}refs/remotes/origin/foo${SQ}" err &&
		git rev-parse refs/heads/main >expect &&
		git rev-parse refs/heads/Foo/bar >actual &&
		test_cmp expect actual
	)
'

test_expect_success REFFILES 'D/F conflict on case sensitive filesystem with lock' '
	test_when_finished rm -rf base repo &&
	(
		git init --ref-storage-format=reftable base &&
		cd base &&
		echo >file update &&
		git add . &&
		git commit -m "updated" &&
		git branch -M main &&

		git update-ref refs/heads/foo @ &&
		git update-ref refs/heads/branch @ &&
		cd .. &&

		git init --ref-storage-format=files --bare repo &&
		cd repo &&
		git remote add origin ../base &&
		mkdir refs/heads/foo &&
		touch refs/heads/foo/random.lock &&
		test_must_fail git fetch origin "refs/heads/*:refs/heads/*" 2>err &&
		test_grep "some local refs could not be updated; try running" err &&
		git rev-parse refs/heads/main >expect &&
		git rev-parse refs/heads/branch >actual &&
		test_cmp expect actual
	)
'

test_expect_success 'fetch --tags fetches existing tags' '
	test_when_finished rm -rf base repo &&

	git init base &&
	git -C base commit --allow-empty -m "empty-commit" &&

	git clone --bare base repo &&

	git -C base tag tag-1 &&
	git -C repo for-each-ref >out &&
	test_grep ! "tag-1" out &&
	git -C repo fetch --tags &&
	git -C repo for-each-ref >out &&
	test_grep "tag-1" out
'

test_expect_success 'fetch --tags fetches non-conflicting tags' '
	test_when_finished rm -rf base repo &&

	git init base &&
	git -C base commit --allow-empty -m "empty-commit" &&
	git -C base tag tag-1 &&

	git clone --bare base repo &&

	git -C base tag tag-2 &&
	git -C repo for-each-ref >out &&
	test_grep ! "tag-2" out &&

	git -C base commit --allow-empty -m "second empty-commit" &&
	git -C base tag -f tag-1 &&

	test_must_fail git -C repo fetch --tags 2>out &&
	test_grep "tag-1  (would clobber existing tag)" out &&
	git -C repo for-each-ref >out &&
	test_grep "tag-2" out
'

test_expect_success "backfill tags when providing a refspec" '
	test_when_finished rm -rf source target &&

	git init source &&
	git -C source commit --allow-empty --message common &&
	git clone file://"$(pwd)"/source target &&
	(
	    cd source &&
	    test_commit history &&
	    test_commit fetch-me
	) &&

	# The "history" tag is backfilled even though we requested
	# to only fetch HEAD
	git -C target fetch origin HEAD:branch &&
	git -C target tag -l >actual &&
	cat >expect <<-\EOF &&
	fetch-me
	history
	EOF
	test_cmp expect actual
'

test_expect_success 'backfilling tags advertises fetched refs as haves' '
	test_when_finished rm -rf source target trace &&

	git init source &&
	test_commit_bulk -C source 10 &&
	git -C source tag -a tag -m tag HEAD~2 &&
	HEAD_OID=$(git -C source rev-parse HEAD) &&

	git init target &&
	git -C target remote add origin ../source &&
	GIT_TEST_PROTOCOL_VERSION=2 GIT_TRACE_PACKET=$(pwd)/trace \
		git -C target fetch --depth 5 origin &&

	test_grep "fetch> have $HEAD_OID" trace &&
	git -C target rev-parse --verify refs/tags/tag
'

test_expect_success 'backfilling tags advertises fetched refs as haves even with atomic' '
	test_when_finished rm -rf source target trace &&

	git init source &&
	test_commit_bulk -C source 10 &&
	git -C source tag -a tag -m tag HEAD~2 &&
	HEAD_OID=$(git -C source rev-parse HEAD) &&

	git init target &&
	git -C target remote add origin ../source &&
	GIT_TEST_PROTOCOL_VERSION=2 GIT_TRACE_PACKET=$(pwd)/trace \
		git -C target fetch --atomic --depth 5 origin &&

	test_grep "fetch> have $HEAD_OID" trace &&
	git -C target rev-parse --verify refs/tags/tag
'

test_expect_success REFFILES "FETCH_HEAD is updated even if ref updates fail" '
	test_when_finished rm -rf base repo &&

	git init base &&
	(
		cd base &&
		test_commit "updated" &&

		git update-ref refs/heads/foo @ &&
		git update-ref refs/heads/branch @
	) &&

	git init --bare repo &&
	(
		cd repo &&
		rm -f FETCH_HEAD &&
		git remote add origin ../base &&
		>refs/heads/foo.lock &&
		test_must_fail git fetch -f origin "refs/heads/*:refs/heads/*" 2>err &&
		test_grep -e "error: cannot lock ref ${SQ}refs/heads/foo${SQ}: Unable to create" -e "refs/heads/foo.lock${SQ}: File exists." err &&
		test_grep "branch ${SQ}branch${SQ} of ../base" FETCH_HEAD &&
		test_grep "branch ${SQ}foo${SQ} of ../base" FETCH_HEAD
	)
'

test_expect_success "upstream tracking info is added with --set-upstream" '
	test_when_finished rm -rf base repo &&

	git init --initial-branch=main base &&
	test_commit -C base "updated" &&

	git init --bare --initial-branch=main repo &&
	(
		cd repo &&
		git remote add origin ../base &&
		git fetch origin --set-upstream main &&
		git config get branch.main.remote >actual &&
		echo "origin" >expect &&
		test_cmp expect actual
	)
'

test_expect_success REFFILES "upstream tracking info is added even with conflicts" '
	test_when_finished rm -rf base repo &&

	git init --initial-branch=main base &&
	test_commit -C base "updated" &&

	git init --bare --initial-branch=main repo &&
	(
		cd repo &&
		git remote add origin ../base &&
		test_must_fail git config get branch.main.remote &&

		mkdir -p refs/remotes/origin &&
		>refs/remotes/origin/main.lock &&
		test_must_fail git fetch origin --set-upstream main &&
		git config get branch.main.remote >actual &&
		echo "origin" >expect &&
		test_cmp expect actual
	)
'

test_expect_success REFFILES "upstream tracking info is added with conflicts and backfilled tags" '
	test_when_finished rm -rf base repo &&

	git init --initial-branch=main base &&
	test_commit -C base one &&
	test_commit -C base two &&
	git -C base branch foo &&
	# Backfilling only takes place for tags which are not pointing at tips.
	git -C base tag -a annotated -m annotated HEAD~1 &&

	git init --bare --initial-branch=main repo &&
	(
		cd repo &&
		git remote add origin ../base &&
		mkdir -p refs/remotes/origin &&
		>refs/remotes/origin/foo.lock &&
		test_must_fail git fetch origin --set-upstream main \
			"+refs/heads/*:refs/remotes/origin/*" &&
		git config get branch.main.remote >actual &&
		echo "origin" >expect &&
		test_cmp expect actual &&
		git rev-parse --verify refs/tags/annotated
	)
'

test_expect_success REFFILES "HEAD is updated even with conflicts" '
	test_when_finished rm -rf base repo &&

	git init base &&
	(
		cd base &&
		test_commit "updated" &&

		git update-ref refs/heads/foo @ &&
		git update-ref refs/heads/branch @
	) &&

	git init --bare repo &&
	(
		cd repo &&
		git remote add origin ../base &&

		test_path_is_missing refs/remotes/origin/HEAD &&
		mkdir -p refs/remotes/origin &&
		>refs/remotes/origin/branch.lock &&
		test_must_fail git fetch origin &&
		test -f refs/remotes/origin/HEAD
	)
'

. "$TEST_DIRECTORY"/lib-httpd.sh
start_httpd

test_expect_success '--negotiation-tip limits "have" lines sent with HTTP protocol v2' '
	setup_negotiation_tip "$HTTPD_DOCUMENT_ROOT_PATH/server" \
		"$HTTPD_URL/smart/server" 1 &&
	GIT_TRACE_PACKET="$(pwd)/trace" git -C client fetch \
		--negotiation-tip=alpha_1 --negotiation-tip=beta_1 \
		origin alpha_s beta_s &&
	check_negotiation_tip
'

# DO NOT add non-httpd-specific tests here, because the last part of this
# test script is only executed when httpd is available and enabled.

test_done
