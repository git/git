#!/bin/sh
#
# Copyright (c) 2005 Amos Waterland
#

test_description='git branch assorted tests'

GIT_TEST_DEFAULT_INITIAL_BRANCH_NAME=main
export GIT_TEST_DEFAULT_INITIAL_BRANCH_NAME

. ./test-lib.sh
. "$TEST_DIRECTORY"/lib-rebase.sh

test_expect_success 'prepare a trivial repository' '
	echo Hello >A &&
	git update-index --add A &&
	git commit -m "Initial commit." &&
	git branch -M main &&
	echo World >>A &&
	git update-index --add A &&
	git commit -m "Second commit." &&
	HEAD=$(git rev-parse --verify HEAD)
'

test_expect_success 'git branch --help should not have created a bogus branch' '
	test_might_fail git branch --man --help </dev/null >/dev/null 2>&1 &&
	test_ref_missing refs/heads/--help
'

test_expect_success REFFILES 'branch -h in broken repository' '
	mkdir broken &&
	(
		cd broken &&
		git init -b main &&
		>.git/refs/heads/main &&
		git branch -h >usage 2>&1
	) &&
	test_grep "[Uu]sage" broken/usage
'

test_expect_success 'git branch abc should create a branch' '
	git branch abc &&
	test_ref_exists refs/heads/abc
'

test_expect_success 'git branch abc should fail when abc exists' '
	test_must_fail git branch abc
'

test_expect_success 'git branch --force abc should fail when abc is checked out' '
	test_when_finished git switch main &&
	git switch abc &&
	test_must_fail git branch --force abc HEAD~1
'

test_expect_success 'git branch --force abc should succeed when abc exists' '
	git rev-parse HEAD~1 >expect &&
	git branch --force abc HEAD~1 &&
	git rev-parse abc >actual &&
	test_cmp expect actual
'

test_expect_success 'git branch a/b/c should create a branch' '
	git branch a/b/c &&
	test_ref_exists refs/heads/a/b/c
'

test_expect_success 'git branch mb main... should create a branch' '
	git branch mb main... &&
	test_ref_exists refs/heads/mb
'

test_expect_success 'git branch HEAD should fail' '
	test_must_fail git branch HEAD
'

test_expect_success 'git branch --create-reflog d/e/f should create a branch and a log' '
	GIT_COMMITTER_DATE="2005-05-26 23:30" \
	git -c core.logallrefupdates=false branch --create-reflog d/e/f &&
	test_ref_exists refs/heads/d/e/f &&
	cat >expect <<-EOF &&
	$HEAD refs/heads/d/e/f@{0}: branch: Created from main
	EOF
	git reflog show --no-abbrev-commit refs/heads/d/e/f >actual &&
	test_cmp expect actual
'

test_expect_success 'git branch -d d/e/f should delete a branch and a log' '
	git branch -d d/e/f &&
	test_ref_missing refs/heads/d/e/f &&
	test_must_fail git reflog exists refs/heads/d/e/f
'

test_expect_success 'git branch j/k should work after branch j has been deleted' '
	git branch j &&
	git branch -d j &&
	git branch j/k
'

test_expect_success 'git branch l should work after branch l/m has been deleted' '
	git branch l/m &&
	git branch -d l/m &&
	git branch l
'

test_expect_success 'git branch -m dumps usage' '
	test_expect_code 128 git branch -m 2>err &&
	test_grep "branch name required" err
'

test_expect_success 'git branch -m m broken_symref should work' '
	test_when_finished "git branch -D broken_symref" &&
	git branch --create-reflog m &&
	git symbolic-ref refs/heads/broken_symref refs/heads/i_am_broken &&
	git branch -m m broken_symref &&
	git reflog exists refs/heads/broken_symref &&
	test_must_fail git reflog exists refs/heads/i_am_broken
'

test_expect_success 'git branch -m m m/m should work' '
	git branch --create-reflog m &&
	git branch -m m m/m &&
	git reflog exists refs/heads/m/m
'

test_expect_success 'git branch -m n/n n should work' '
	git branch --create-reflog n/n &&
	git branch -m n/n n &&
	git reflog exists refs/heads/n
'

# The topmost entry in reflog for branch bbb is about branch creation.
# Hence, we compare bbb@{1} (instead of bbb@{0}) with aaa@{0}.

test_expect_success 'git branch -m bbb should rename checked out branch' '
	test_when_finished git branch -D bbb &&
	test_when_finished git checkout main &&
	git checkout -b aaa &&
	git commit --allow-empty -m "a new commit" &&
	git rev-parse aaa@{0} >expect &&
	git branch -m bbb &&
	git rev-parse bbb@{1} >actual &&
	test_cmp expect actual &&
	git symbolic-ref HEAD >actual &&
	echo refs/heads/bbb >expect &&
	test_cmp expect actual
'

test_expect_success 'renaming checked out branch works with d/f conflict' '
	test_when_finished "git branch -D foo/bar || git branch -D foo" &&
	test_when_finished git checkout main &&
	git checkout -b foo &&
	git branch -m foo/bar &&
	git symbolic-ref HEAD >actual &&
	echo refs/heads/foo/bar >expect &&
	test_cmp expect actual
'

test_expect_success 'git branch -m o/o o should fail when o/p exists' '
	git branch o/o &&
	git branch o/p &&
	test_must_fail git branch -m o/o o
'

test_expect_success 'git branch -m o/q o/p should fail when o/p exists' '
	git branch o/q &&
	test_must_fail git branch -m o/q o/p
'

test_expect_success 'git branch -M o/q o/p should work when o/p exists' '
	git branch -M o/q o/p
'

test_expect_success 'git branch -m -f o/q o/p should work when o/p exists' '
	git branch o/q &&
	git branch -m -f o/q o/p
'

test_expect_success 'git branch -m q r/q should fail when r exists' '
	git branch q &&
	git branch r &&
	test_must_fail git branch -m q r/q
'

test_expect_success 'git branch -M foo bar should fail when bar is checked out' '
	git branch bar &&
	git checkout -b foo &&
	test_must_fail git branch -M bar foo
'

test_expect_success 'git branch -M foo bar should fail when bar is checked out in worktree' '
	git branch -f bar &&
	test_when_finished "git worktree remove wt && git branch -D wt" &&
	git worktree add wt &&
	test_must_fail git branch -M bar wt
'

test_expect_success 'git branch -M baz bam should succeed when baz is checked out' '
	git checkout -b baz &&
	git branch bam &&
	git branch -M baz bam &&
	test $(git rev-parse --abbrev-ref HEAD) = bam
'

test_expect_success 'git branch -M baz bam should add entries to HEAD reflog' '
	git reflog show HEAD >actual &&
	test_grep "HEAD@{0}: Branch: renamed refs/heads/baz to refs/heads/bam" actual
'

test_expect_success 'git branch -M should leave orphaned HEAD alone' '
	git init -b main orphan &&
	(
		cd orphan &&
		test_commit initial &&
		git checkout --orphan lonely &&
		git symbolic-ref HEAD >expect &&
		echo refs/heads/lonely >actual &&
		test_cmp expect actual &&
		test_ref_missing refs/head/lonely &&
		git branch -M main mistress &&
		git symbolic-ref HEAD >expect &&
		test_cmp expect actual
	)
'

test_expect_success 'resulting reflog can be shown by log -g' '
	oid=$(git rev-parse HEAD) &&
	cat >expect <<-EOF &&
	HEAD@{0} $oid Branch: renamed refs/heads/baz to refs/heads/bam
	HEAD@{2} $oid checkout: moving from foo to baz
	EOF
	git log -g --format="%gd %H %gs" -2 HEAD >actual &&
	test_cmp expect actual
'

test_expect_success 'git branch -M baz bam should succeed when baz is checked out as linked working tree' '
	git checkout main &&
	git worktree add -b baz bazdir &&
	git worktree add -f bazdir2 baz &&
	git branch -M baz bam &&
	test $(git -C bazdir rev-parse --abbrev-ref HEAD) = bam &&
	test $(git -C bazdir2 rev-parse --abbrev-ref HEAD) = bam &&
	rm -r bazdir bazdir2 &&
	git worktree prune
'

test_expect_success REFFILES 'git branch -M fails if updating any linked working tree fails' '
	git worktree add -b baz bazdir1 &&
	git worktree add -f bazdir2 baz &&
	touch .git/worktrees/bazdir1/HEAD.lock &&
	test_must_fail git branch -M baz bam &&
	test $(git -C bazdir2 rev-parse --abbrev-ref HEAD) = bam &&
	git branch -M bam baz &&
	rm .git/worktrees/bazdir1/HEAD.lock &&
	touch .git/worktrees/bazdir2/HEAD.lock &&
	test_must_fail git branch -M baz bam &&
	test $(git -C bazdir1 rev-parse --abbrev-ref HEAD) = bam &&
	rm -rf bazdir1 bazdir2 &&
	git worktree prune
'

test_expect_success 'git branch -M baz bam should succeed within a worktree in which baz is checked out' '
	git checkout -b baz &&
	git worktree add -f bazdir baz &&
	(
		cd bazdir &&
		git branch -M baz bam &&
		echo bam >expect &&
		git rev-parse --abbrev-ref HEAD >actual &&
		test_cmp expect actual
	) &&
	echo bam >expect &&
	git rev-parse --abbrev-ref HEAD >actual &&
	test_cmp expect actual &&
	rm -r bazdir &&
	git worktree prune
'

test_expect_success 'git branch -M main should work when main is checked out' '
	git checkout main &&
	git branch -M main
'

test_expect_success 'git branch -M main main should work when main is checked out' '
	git checkout main &&
	git branch -M main main
'

test_expect_success 'git branch -M topic topic should work when main is checked out' '
	git checkout main &&
	git branch topic &&
	git branch -M topic topic
'

test_expect_success 'git branch -M and -C fail on detached HEAD' '
	git checkout HEAD^{} &&
	test_when_finished git checkout - &&
	echo "fatal: cannot rename the current branch while not on any" >expect &&
	test_must_fail git branch -M must-fail 2>err &&
	test_cmp expect err &&
	echo "fatal: cannot copy the current branch while not on any" >expect &&
	test_must_fail git branch -C must-fail 2>err &&
	test_cmp expect err
'

test_expect_success 'git branch -m should work with orphan branches' '
	test_when_finished git checkout - &&
	test_when_finished git worktree remove -f wt &&
	git worktree add wt --detach &&
	# rename orphan in another worktreee
	git -C wt checkout --orphan orphan-foo-wt &&
	git branch -m orphan-foo-wt orphan-bar-wt &&
	test orphan-bar-wt=$(git -C orphan-worktree branch --show-current) &&
	# rename orphan in the current worktree
	git checkout --orphan orphan-foo &&
	git branch -m orphan-foo orphan-bar &&
	test orphan-bar=$(git branch --show-current)
'

test_expect_success 'git branch -d on orphan HEAD (merged)' '
	test_when_finished git checkout main &&
	git checkout --orphan orphan &&
	test_when_finished "rm -rf .git/objects/commit-graph*" &&
	git commit-graph write --reachable &&
	git branch --track to-delete main &&
	git branch -d to-delete
'

test_expect_success 'git branch -d on orphan HEAD (merged, graph)' '
	test_when_finished git checkout main &&
	git checkout --orphan orphan &&
	git branch --track to-delete main &&
	git branch -d to-delete
'

test_expect_success 'git branch -d on orphan HEAD (unmerged)' '
	test_when_finished git checkout main &&
	git checkout --orphan orphan &&
	test_when_finished "git branch -D to-delete" &&
	git branch to-delete main &&
	test_must_fail git branch -d to-delete 2>err &&
	test_grep "not fully merged" err
'

test_expect_success 'git branch -d on orphan HEAD (unmerged, graph)' '
	test_when_finished git checkout main &&
	git checkout --orphan orphan &&
	test_when_finished "git branch -D to-delete" &&
	git branch to-delete main &&
	test_when_finished "rm -rf .git/objects/commit-graph*" &&
	git commit-graph write --reachable &&
	test_must_fail git branch -d to-delete 2>err &&
	test_grep "not fully merged" err
'

test_expect_success 'git branch -v -d t should work' '
	git branch t &&
	git rev-parse --verify refs/heads/t &&
	git branch -v -d t &&
	test_must_fail git rev-parse --verify refs/heads/t
'

test_expect_success 'git branch -v -m t s should work' '
	git branch t &&
	git rev-parse --verify refs/heads/t &&
	git branch -v -m t s &&
	test_must_fail git rev-parse --verify refs/heads/t &&
	git rev-parse --verify refs/heads/s &&
	git branch -d s
'

test_expect_success 'git branch -m -d t s should fail' '
	git branch t &&
	git rev-parse refs/heads/t &&
	test_must_fail git branch -m -d t s &&
	git branch -d t &&
	test_must_fail git rev-parse refs/heads/t
'

test_expect_success 'git branch --list -d t should fail' '
	git branch t &&
	git rev-parse refs/heads/t &&
	test_must_fail git branch --list -d t &&
	git branch -d t &&
	test_must_fail git rev-parse refs/heads/t
'

test_expect_success 'deleting checked-out branch from repo that is a submodule' '
	test_when_finished "rm -rf repo1 repo2" &&

	git init repo1 &&
	git init repo1/sub &&
	test_commit -C repo1/sub x &&
	test_config_global protocol.file.allow always &&
	git -C repo1 submodule add ./sub &&
	git -C repo1 commit -m "adding sub" &&

	git clone --recurse-submodules repo1 repo2 &&
	git -C repo2/sub checkout -b work &&
	test_must_fail git -C repo2/sub branch -D work
'

test_expect_success 'bare main worktree has HEAD at branch deleted by secondary worktree' '
	test_when_finished "rm -rf nonbare base secondary" &&

	git init -b main nonbare &&
	test_commit -C nonbare x &&
	git clone --bare nonbare bare &&
	git -C bare worktree add --detach ../secondary main &&
	git -C secondary branch -D main
'

test_expect_success 'secondary worktrees recognize core.bare=true in main config.worktree' '
	test_when_finished "rm -rf bare_repo non_bare_repo secondary_worktree" &&
	git init -b main non_bare_repo &&
	test_commit -C non_bare_repo x &&

	git clone --bare non_bare_repo bare_repo &&
	git -C bare_repo config extensions.worktreeConfig true &&
	git -C bare_repo config unset core.bare &&
	git -C bare_repo config --worktree core.bare true &&

	git -C bare_repo worktree add ../secondary_worktree &&
	git -C secondary_worktree checkout main
'

test_expect_success 'git branch --list -v with --abbrev' '
	test_when_finished "git branch -D t" &&
	git branch t &&
	git branch -v --list t >actual.default &&
	git branch -v --list --abbrev t >actual.abbrev &&
	test_cmp actual.default actual.abbrev &&

	git branch -v --list --no-abbrev t >actual.noabbrev &&
	git branch -v --list --abbrev=0 t >actual.0abbrev &&
	git -c core.abbrev=no branch -v --list t >actual.noabbrev-conf &&
	test_cmp actual.noabbrev actual.0abbrev &&
	test_cmp actual.noabbrev actual.noabbrev-conf &&

	git branch -v --list --abbrev=36 t >actual.36abbrev &&
	# how many hexdigits are used?
	read name objdefault rest <actual.abbrev &&
	read name obj36 rest <actual.36abbrev &&
	objfull=$(git rev-parse --verify t) &&

	# are we really getting abbreviations?
	test "$obj36" != "$objdefault" &&
	expr "$obj36" : "$objdefault" >/dev/null &&
	test "$objfull" != "$obj36" &&
	expr "$objfull" : "$obj36" >/dev/null

'

test_expect_success 'git branch --column' '
	COLUMNS=81 git branch --column=column >actual &&
	cat >expect <<-\EOF &&
	  a/b/c   bam     foo     l     * main    n       o/p     r
	  abc     bar     j/k     m/m     mb      o/o     q       topic
	EOF
	test_cmp expect actual
'

test_expect_success 'git branch --column with an extremely long branch name' '
	long=this/is/a/part/of/long/branch/name &&
	long=z$long/$long/$long/$long &&
	test_when_finished "git branch -d $long" &&
	git branch $long &&
	COLUMNS=80 git branch --column=column >actual &&
	cat >expect <<-EOF &&
	  a/b/c
	  abc
	  bam
	  bar
	  foo
	  j/k
	  l
	  m/m
	* main
	  mb
	  n
	  o/o
	  o/p
	  q
	  r
	  topic
	  $long
	EOF
	test_cmp expect actual
'

test_expect_success 'git branch with column.*' '
	git config column.ui column &&
	git config column.branch "dense" &&
	COLUMNS=80 git branch >actual &&
	git config --unset column.branch &&
	git config --unset column.ui &&
	cat >expect <<-\EOF &&
	  a/b/c   bam   foo   l   * main   n     o/p   r
	  abc     bar   j/k   m/m   mb     o/o   q     topic
	EOF
	test_cmp expect actual
'

test_expect_success 'git branch --column -v should fail' '
	test_must_fail git branch --column -v
'

test_expect_success 'git branch -v with column.ui ignored' '
	git config column.ui column &&
	COLUMNS=80 git branch -v | cut -c -8 | sed "s/ *$//" >actual &&
	git config --unset column.ui &&
	cat >expect <<-\EOF &&
	  a/b/c
	  abc
	  bam
	  bar
	  foo
	  j/k
	  l
	  m/m
	* main
	  mb
	  n
	  o/o
	  o/p
	  q
	  r
	  topic
	EOF
	test_cmp expect actual
'

test_expect_success DEFAULT_REPO_FORMAT 'git branch -m q q2 without config should succeed' '
	test_when_finished mv .git/config-saved .git/config &&
	mv .git/config .git/config-saved &&
	git branch -m q q2 &&
	git branch -m q2 q
'

test_expect_success 'git branch -m s/s s should work when s/t is deleted' '
	git config branch.s/s.dummy Hello &&
	git branch --create-reflog s/s &&
	git reflog exists refs/heads/s/s &&
	git branch --create-reflog s/t &&
	git reflog exists refs/heads/s/t &&
	git branch -d s/t &&
	git branch -m s/s s &&
	git reflog exists refs/heads/s
'

test_expect_success 'config information was renamed, too' '
	test $(git config branch.s.dummy) = Hello &&
	test_must_fail git config branch.s/s.dummy
'

test_expect_success 'git branch -m correctly renames multiple config sections' '
	test_when_finished "git checkout main" &&
	git checkout -b source main &&

	# Assert that a config file with multiple config sections has
	# those sections preserved...
	cat >expect <<-\EOF &&
	branch.dest.key1=value1
	some.gar.b=age
	branch.dest.key2=value2
	EOF
	cat >config.branch <<\EOF &&
;; Note the lack of -\EOF above & mixed indenting here. This is
;; intentional, we are also testing that the formatting of copied
;; sections is preserved.

;; Comment for source. Tabs
[branch "source"]
	;; Comment for the source value
	key1 = value1
;; Comment for some.gar. Spaces
[some "gar"]
    ;; Comment for the some.gar value
    b = age
;; Comment for source, again. Mixed tabs/spaces.
[branch "source"]
    ;; Comment for the source value, again
	key2 = value2
EOF
	cat config.branch >>.git/config &&
	git branch -m source dest &&
	git config -f .git/config -l | grep -F -e source -e dest -e some.gar >actual &&
	test_cmp expect actual &&

	# ...and that the comments for those sections are also
	# preserved.
	sed "s/\"source\"/\"dest\"/" config.branch >expect &&
	sed -n -e "/Note the lack/,\$p" .git/config >actual &&
	test_cmp expect actual
'

test_expect_success 'git branch -c dumps usage' '
	test_expect_code 128 git branch -c 2>err &&
	test_grep "branch name required" err
'

test_expect_success 'git branch --copy dumps usage' '
	test_expect_code 128 git branch --copy 2>err &&
	test_grep "branch name required" err
'

test_expect_success 'git branch -c d e should work' '
	git branch --create-reflog d &&
	git reflog exists refs/heads/d &&
	git config branch.d.dummy Hello &&
	git branch -c d e &&
	git reflog exists refs/heads/d &&
	git reflog exists refs/heads/e &&
	echo Hello >expect &&
	git config branch.e.dummy >actual &&
	test_cmp expect actual &&
	echo Hello >expect &&
	git config branch.d.dummy >actual &&
	test_cmp expect actual
'

test_expect_success 'git branch --copy is a synonym for -c' '
	git branch --create-reflog copy &&
	git reflog exists refs/heads/copy &&
	git config branch.copy.dummy Hello &&
	git branch --copy copy copy-to &&
	git reflog exists refs/heads/copy &&
	git reflog exists refs/heads/copy-to &&
	echo Hello >expect &&
	git config branch.copy.dummy >actual &&
	test_cmp expect actual &&
	echo Hello >expect &&
	git config branch.copy-to.dummy >actual &&
	test_cmp expect actual
'

test_expect_success 'git branch -c ee ef should copy ee to create branch ef' '
	git checkout -b ee &&
	git reflog exists refs/heads/ee &&
	git config branch.ee.dummy Hello &&
	git branch -c ee ef &&
	git reflog exists refs/heads/ee &&
	git reflog exists refs/heads/ef &&
	test $(git config branch.ee.dummy) = Hello &&
	test $(git config branch.ef.dummy) = Hello &&
	test $(git rev-parse --abbrev-ref HEAD) = ee
'

test_expect_success 'git branch -c f/f g/g should work' '
	git branch --create-reflog f/f &&
	git reflog exists refs/heads/f/f &&
	git config branch.f/f.dummy Hello &&
	git branch -c f/f g/g &&
	git reflog exists refs/heads/f/f &&
	git reflog exists refs/heads/g/g &&
	test $(git config branch.f/f.dummy) = Hello &&
	test $(git config branch.g/g.dummy) = Hello
'

test_expect_success 'git branch -c m2 m2 should work' '
	git branch --create-reflog m2 &&
	git reflog exists refs/heads/m2 &&
	git config branch.m2.dummy Hello &&
	git branch -c m2 m2 &&
	git reflog exists refs/heads/m2 &&
	test $(git config branch.m2.dummy) = Hello
'

test_expect_success 'git branch -c zz zz/zz should fail' '
	git branch --create-reflog zz &&
	git reflog exists refs/heads/zz &&
	test_must_fail git branch -c zz zz/zz
'

test_expect_success 'git branch -c b/b b should fail' '
	git branch --create-reflog b/b &&
	test_must_fail git branch -c b/b b
'

test_expect_success 'git branch -C o/q o/p should work when o/p exists' '
	git branch --create-reflog o/q &&
	git reflog exists refs/heads/o/q &&
	git reflog exists refs/heads/o/p &&
	git branch -C o/q o/p
'

test_expect_success 'git branch -c -f o/q o/p should work when o/p exists' '
	git reflog exists refs/heads/o/q &&
	git reflog exists refs/heads/o/p &&
	git branch -c -f o/q o/p
'

test_expect_success 'git branch -c qq rr/qq should fail when rr exists' '
	git branch qq &&
	git branch rr &&
	test_must_fail git branch -c qq rr/qq
'

test_expect_success 'git branch -C b1 b2 should fail when b2 is checked out' '
	git branch b1 &&
	git checkout -b b2 &&
	test_must_fail git branch -C b1 b2
'

test_expect_success 'git branch -C c1 c2 should succeed when c1 is checked out' '
	git checkout -b c1 &&
	git branch c2 &&
	git branch -C c1 c2 &&
	test $(git rev-parse --abbrev-ref HEAD) = c1
'

test_expect_success 'git branch -C c1 c2 should never touch HEAD' '
	msg="Branch: copied refs/heads/c1 to refs/heads/c2" &&
	git reflog HEAD >actual &&
	test_grep ! "$msg$" actual
'

test_expect_success 'git branch -C main should work when main is checked out' '
	git checkout main &&
	git branch -C main
'

test_expect_success 'git branch -C main main should work when main is checked out' '
	git checkout main &&
	git branch -C main main
'

test_expect_success 'git branch -C main5 main5 should work when main is checked out' '
	git checkout main &&
	git branch main5 &&
	git branch -C main5 main5
'

test_expect_success 'git branch -C ab cd should overwrite existing config for cd' '
	git branch --create-reflog cd &&
	git reflog exists refs/heads/cd &&
	git config branch.cd.dummy CD &&
	git branch --create-reflog ab &&
	git reflog exists refs/heads/ab &&
	git config branch.ab.dummy AB &&
	git branch -C ab cd &&
	git reflog exists refs/heads/ab &&
	git reflog exists refs/heads/cd &&
	test $(git config branch.ab.dummy) = AB &&
	test $(git config branch.cd.dummy) = AB
'

test_expect_success 'git branch -c correctly copies multiple config sections' '
	FOO=1 &&
	export FOO &&
	test_when_finished "git checkout main" &&
	git checkout -b source2 main &&

	# Assert that a config file with multiple config sections has
	# those sections preserved...
	cat >expect <<-\EOF &&
	branch.source2.key1=value1
	branch.dest2.key1=value1
	more.gar.b=age
	branch.source2.key2=value2
	branch.dest2.key2=value2
	EOF
	cat >config.branch <<\EOF &&
;; Note the lack of -\EOF above & mixed indenting here. This is
;; intentional, we are also testing that the formatting of copied
;; sections is preserved.

;; Comment for source2. Tabs
[branch "source2"]
	;; Comment for the source2 value
	key1 = value1
;; Comment for more.gar. Spaces
[more "gar"]
    ;; Comment for the more.gar value
    b = age
;; Comment for source2, again. Mixed tabs/spaces.
[branch "source2"]
    ;; Comment for the source2 value, again
	key2 = value2
EOF
	cat config.branch >>.git/config &&
	git branch -c source2 dest2 &&
	git config -f .git/config -l | grep -F -e source2 -e dest2 -e more.gar >actual &&
	test_cmp expect actual &&

	# ...and that the comments and formatting for those sections
	# is also preserved.
	cat >expect <<\EOF &&
;; Comment for source2. Tabs
[branch "source2"]
	;; Comment for the source2 value
	key1 = value1
;; Comment for more.gar. Spaces
[branch "dest2"]
	;; Comment for the source2 value
	key1 = value1
;; Comment for more.gar. Spaces
[more "gar"]
    ;; Comment for the more.gar value
    b = age
;; Comment for source2, again. Mixed tabs/spaces.
[branch "source2"]
    ;; Comment for the source2 value, again
	key2 = value2
[branch "dest2"]
    ;; Comment for the source2 value, again
	key2 = value2
EOF
	sed -n -e "/Comment for source2/,\$p" .git/config >actual &&
	test_cmp expect actual
'

test_expect_success 'deleting a symref' '
	git branch target &&
	git symbolic-ref refs/heads/symref refs/heads/target &&
	echo "Deleted branch symref (was refs/heads/target)." >expect &&
	git branch -d symref >actual &&
	test_ref_exists refs/heads/target &&
	test_ref_missing refs/heads/symref &&
	test_cmp expect actual
'

test_expect_success 'deleting a dangling symref' '
	git symbolic-ref refs/heads/dangling-symref nowhere &&
	git symbolic-ref --no-recurse refs/heads/dangling-symref &&
	echo "Deleted branch dangling-symref (was nowhere)." >expect &&
	git branch -d dangling-symref >actual &&
	test_ref_missing refs/heads/dangling-symref &&
	test_cmp expect actual
'

test_expect_success 'deleting a self-referential symref' '
	git symbolic-ref refs/heads/self-reference refs/heads/self-reference &&
	test_ref_exists refs/heads/self-reference &&
	echo "Deleted branch self-reference (was refs/heads/self-reference)." >expect &&
	git branch -d self-reference >actual &&
	test_ref_missing refs/heads/self-reference &&
	test_cmp expect actual
'

test_expect_success 'renaming a symref is not allowed' '
	git symbolic-ref refs/heads/topic refs/heads/main &&
	test_must_fail git branch -m topic new-topic &&
	git symbolic-ref refs/heads/topic &&
	test_ref_exists refs/heads/main &&
	test_ref_missing refs/heads/new-topic
'

test_expect_success 'test tracking setup via --track' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --track my1 local/main &&
	test $(git config branch.my1.remote) = local &&
	test $(git config branch.my1.merge) = refs/heads/main
'

test_expect_success 'test tracking setup (non-wildcard, matching)' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/main:refs/remotes/local/main &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --track my4 local/main &&
	test $(git config branch.my4.remote) = local &&
	test $(git config branch.my4.merge) = refs/heads/main
'

test_expect_success 'tracking setup fails on non-matching refspec' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git config remote.local.fetch refs/heads/s:refs/remotes/local/s &&
	test_must_fail git branch --track my5 local/main &&
	test_must_fail git config branch.my5.remote &&
	test_must_fail git config branch.my5.merge
'

test_expect_success 'test tracking setup via config' '
	git config branch.autosetupmerge true &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch my3 local/main &&
	test $(git config branch.my3.remote) = local &&
	test $(git config branch.my3.merge) = refs/heads/main
'

test_expect_success 'test overriding tracking setup via --no-track' '
	git config branch.autosetupmerge true &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track my2 local/main &&
	git config branch.autosetupmerge false &&
	! test "$(git config branch.my2.remote)" = local &&
	! test "$(git config branch.my2.merge)" = refs/heads/main
'

test_expect_success 'no tracking without .fetch entries' '
	git config branch.autosetupmerge true &&
	git branch my6 s &&
	git config branch.autosetupmerge false &&
	test -z "$(git config branch.my6.remote)" &&
	test -z "$(git config branch.my6.merge)"
'

test_expect_success 'test tracking setup via --track but deeper' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/o/o || git fetch local) &&
	git branch --track my7 local/o/o &&
	test "$(git config branch.my7.remote)" = local &&
	test "$(git config branch.my7.merge)" = refs/heads/o/o
'

test_expect_success 'test deleting branch deletes branch config' '
	git branch -d my7 &&
	test -z "$(git config branch.my7.remote)" &&
	test -z "$(git config branch.my7.merge)"
'

test_expect_success 'test deleting branch without config' '
	git branch my7 s &&
	sha1=$(git rev-parse my7 | cut -c 1-7) &&
	echo "Deleted branch my7 (was $sha1)." >expect &&
	git branch -d my7 >actual 2>&1 &&
	test_cmp expect actual
'

test_expect_success 'deleting currently checked out branch fails' '
	git worktree add -b my7 my7 &&
	test_must_fail git -C my7 branch -d my7 &&
	test_must_fail git branch -d my7 2>actual &&
	test_grep "^error: cannot delete branch '"'"'my7'"'"' used by worktree at '"'.*'\$"'" actual &&
	rm -r my7 &&
	git worktree prune
'

test_expect_success 'deleting in-use branch fails' '
	git worktree add my7 &&
	test_commit -C my7 bt7 &&
	git -C my7 bisect start HEAD HEAD~2 &&
	test_must_fail git -C my7 branch -d my7 &&
	test_must_fail git branch -d my7 2>actual &&
	test_grep "^error: cannot delete branch '"'"'my7'"'"' used by worktree at '"'.*' for bisect\$"'" actual &&
	rm -r my7 &&
	git worktree prune
'

test_expect_success 'test --track without .fetch entries' '
	git branch --track my8 &&
	test "$(git config branch.my8.remote)" &&
	test "$(git config branch.my8.merge)"
'

test_expect_success 'branch from non-branch HEAD w/autosetupmerge=always' '
	git config branch.autosetupmerge always &&
	git branch my9 HEAD^ &&
	git config branch.autosetupmerge false
'

test_expect_success 'branch from non-branch HEAD w/--track causes failure' '
	test_must_fail git branch --track my10 HEAD^
'

test_expect_success 'branch from tag w/--track causes failure' '
	git tag foobar &&
	test_must_fail git branch --track my11 foobar
'

test_expect_success 'simple tracking works when remote branch name matches' '
	test_when_finished "rm -rf otherserver" &&
	git init otherserver &&
	test_commit -C otherserver my_commit 1 &&
	git -C otherserver branch feature &&
	test_config branch.autosetupmerge simple &&
	test_config remote.otherserver.url otherserver &&
	test_config remote.otherserver.fetch refs/heads/*:refs/remotes/otherserver/* &&
	git fetch otherserver &&
	git branch feature otherserver/feature &&
	test_cmp_config otherserver branch.feature.remote &&
	test_cmp_config refs/heads/feature branch.feature.merge
'

test_expect_success 'simple tracking skips when remote branch name does not match' '
	test_config branch.autosetupmerge simple &&
	test_config remote.local.url . &&
	test_config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git fetch local &&
	git branch my-other local/main &&
	test_cmp_config "" --default "" branch.my-other.remote &&
	test_cmp_config "" --default "" branch.my-other.merge
'

test_expect_success 'simple tracking skips when remote ref is not a branch' '
	test_config branch.autosetupmerge simple &&
	test_config remote.localtags.url . &&
	test_config remote.localtags.fetch refs/tags/*:refs/remotes/localtags/* &&
	git tag mytag12 main &&
	git fetch localtags &&
	git branch mytag12 localtags/mytag12 &&
	test_cmp_config "" --default "" branch.mytag12.remote &&
	test_cmp_config "" --default "" branch.mytag12.merge
'

test_expect_success '--set-upstream-to fails on multiple branches' '
	echo "fatal: too many arguments to set new upstream" >expect &&
	test_must_fail git branch --set-upstream-to main a b c 2>err &&
	test_cmp expect err
'

test_expect_success '--set-upstream-to fails on detached HEAD' '
	git checkout HEAD^{} &&
	test_when_finished git checkout - &&
	echo "fatal: could not set upstream of HEAD to main when it does not point to any branch" >expect &&
	test_must_fail git branch --set-upstream-to main 2>err &&
	test_cmp expect err
'

test_expect_success '--set-upstream-to fails on a missing dst branch' '
	echo "fatal: branch '"'"'does-not-exist'"'"' does not exist" >expect &&
	test_must_fail git branch --set-upstream-to main does-not-exist 2>err &&
	test_cmp expect err
'

test_expect_success '--set-upstream-to suggests <remote>/<branch> on slip' '
	test_when_finished "git remote remove slip-remote" &&
	git remote add slip-remote . &&
	git update-ref refs/remotes/slip-remote/slip-feature HEAD &&
	test_must_fail git branch --set-upstream-to slip-remote slip-feature 2>err &&
	test_grep "takes a single <remote>/<branch> argument" err &&
	test_grep "hint: Did you mean to use: git branch --set-upstream-to=slip-remote/slip-feature?" err &&
	test_must_fail git -c advice.setUpstreamFailure=false \
		branch --set-upstream-to slip-remote slip-feature 2>err &&
	test_grep ! "Did you mean" err
'

test_expect_success '--set-upstream-to does not suggest when no matching remote ref' '
	test_when_finished "git remote remove slip-remote" &&
	git remote add slip-remote . &&
	test_must_fail git branch --set-upstream-to slip-remote no-such-branch 2>err &&
	test_grep "branch ${SQ}no-such-branch${SQ} does not exist" err &&
	test_grep ! "Did you mean" err
'

test_expect_success '--set-upstream-to to a local branch is not mistaken for a slip' '
	git branch slip-local-upstream &&
	git branch slip-local-target &&
	git branch --set-upstream-to=slip-local-upstream slip-local-target 2>err &&
	test_grep ! "Did you mean" err &&
	echo refs/heads/slip-local-upstream >expect &&
	git config branch.slip-local-target.merge >actual &&
	test_cmp expect actual
'

test_expect_success '--set-upstream-to slip suggestion keeps a slashed branch name' '
	test_when_finished "git remote remove slip-remote" &&
	git remote add slip-remote . &&
	git update-ref refs/remotes/slip-remote/slip/feature HEAD &&
	test_must_fail git branch --set-upstream-to slip-remote slip/feature 2>err &&
	test_grep "hint: Did you mean to use: git branch --set-upstream-to=slip-remote/slip/feature?" err
'

test_expect_success '--set-upstream-to fails on a missing src branch' '
	test_must_fail git branch --set-upstream-to does-not-exist main 2>err &&
	test_grep "the requested upstream branch '"'"'does-not-exist'"'"' does not exist" err
'

test_expect_success '--set-upstream-to fails on a non-ref' '
	echo "fatal: cannot set up tracking information; starting point '"'"'HEAD^{}'"'"' is not a branch" >expect &&
	test_must_fail git branch --set-upstream-to HEAD^{} 2>err &&
	test_cmp expect err
'

test_expect_success '--set-upstream-to fails on locked config' '
	test_when_finished "rm -f .git/config.lock" &&
	>.git/config.lock &&
	git branch locked &&
	test_must_fail git -c core.configLockTimeout=0 \
		branch --set-upstream-to locked 2>err &&
	test_grep "could not lock config file .git/config" err
'

test_expect_success '--set-upstream-to hint uses short remote-tracking branch name on locked config' '
	test_when_finished "git branch -D hint-local" &&
	test_when_finished "git update-ref -d refs/remotes/hintremote/hintbranch" &&
	test_config remote.hintremote.url . &&
	test_config remote.hintremote.fetch "+refs/heads/*:refs/remotes/hintremote/*" &&
	git update-ref refs/remotes/hintremote/hintbranch HEAD &&
	git branch hint-local &&
	test_when_finished "rm -f .git/config.lock" &&
	>.git/config.lock &&
	test_must_fail git -c core.configLockTimeout=0 \
		branch --set-upstream-to=hintremote/hintbranch hint-local 2>err &&
	cat >expect <<-\EOF &&
	hint:
	hint: After fixing the error cause you may try to fix up
	hint: the remote tracking information by invoking:
	hint:   git branch --set-upstream-to=hintremote/hintbranch
	EOF
	grep "^hint:" err >actual &&
	test_cmp expect actual &&
	rm -f .git/config.lock &&
	git branch --set-upstream-to=hintremote/hintbranch hint-local &&
	test_cmp_config hintremote branch.hint-local.remote &&
	test_cmp_config refs/heads/hintbranch branch.hint-local.merge
'

test_expect_success 'branch with start point fails when tracking config cannot be written' '
	test_when_finished "git branch -D lock-new || :" &&
	test_when_finished "git update-ref -d refs/remotes/lockremote/lockbranch" &&
	test_config remote.lockremote.url . &&
	test_config remote.lockremote.fetch "+refs/heads/*:refs/remotes/lockremote/*" &&
	git update-ref refs/remotes/lockremote/lockbranch HEAD &&
	test_when_finished "rm -f .git/config.lock" &&
	>.git/config.lock &&
	test_must_fail git -c core.configLockTimeout=0 \
		branch lock-new lockremote/lockbranch 2>err &&
	test_grep "unable to write upstream branch configuration" err
'

test_expect_success 'use --set-upstream-to modify HEAD' '
	test_config branch.main.remote foo &&
	test_config branch.main.merge foo &&
	git branch my12 &&
	git branch --set-upstream-to my12 &&
	test "$(git config branch.main.remote)" = "." &&
	test "$(git config branch.main.merge)" = "refs/heads/my12"
'

test_expect_success 'use --set-upstream-to modify a particular branch' '
	git branch my13 &&
	git branch --set-upstream-to main my13 &&
	test_when_finished "git branch --unset-upstream my13" &&
	test "$(git config branch.my13.remote)" = "." &&
	test "$(git config branch.my13.merge)" = "refs/heads/main"
'

test_expect_success '--unset-upstream should fail if given a non-existent branch' '
	echo "fatal: branch '"'"'i-dont-exist'"'"' has no upstream information" >expect &&
	test_must_fail git branch --unset-upstream i-dont-exist 2>err &&
	test_cmp expect err
'

test_expect_success '--unset-upstream should fail if config is locked' '
	test_when_finished "rm -f .git/config.lock" &&
	git branch --set-upstream-to locked &&
	>.git/config.lock &&
	test_must_fail git -c core.configLockTimeout=0 \
		branch --unset-upstream 2>err &&
	test_grep "could not lock config file .git/config" err
'

test_expect_success 'test --unset-upstream on HEAD' '
	git branch my14 &&
	test_config branch.main.remote foo &&
	test_config branch.main.merge foo &&
	git branch --set-upstream-to my14 &&
	git branch --unset-upstream &&
	test_must_fail git config branch.main.remote &&
	test_must_fail git config branch.main.merge &&
	# fail for a branch without upstream set
	echo "fatal: branch '"'"'main'"'"' has no upstream information" >expect &&
	test_must_fail git branch --unset-upstream 2>err &&
	test_cmp expect err
'

test_expect_success '--unset-upstream should fail on multiple branches' '
	echo "fatal: too many arguments to unset upstream" >expect &&
	test_must_fail git branch --unset-upstream a b c 2>err &&
	test_cmp expect err
'

test_expect_success '--unset-upstream should fail on detached HEAD' '
	git checkout HEAD^{} &&
	test_when_finished git checkout - &&
	echo "fatal: could not unset upstream of HEAD when it does not point to any branch" >expect &&
	test_must_fail git branch --unset-upstream 2>err &&
	test_cmp expect err
'

test_expect_success 'test --unset-upstream on a particular branch' '
	git branch my15 &&
	git branch --set-upstream-to main my14 &&
	git branch --unset-upstream my14 &&
	test_must_fail git config branch.my14.remote &&
	test_must_fail git config branch.my14.merge
'

test_expect_success 'disabled option --set-upstream fails' '
	test_must_fail git branch --set-upstream origin/main
'

test_expect_success '--set-upstream-to notices an error to set branch as own upstream' "
	git branch --set-upstream-to refs/heads/my13 my13 2>actual &&
	cat >expect <<-\EOF &&
	warning: not setting branch 'my13' as its own upstream
	EOF
	test_expect_code 1 git config branch.my13.remote &&
	test_expect_code 1 git config branch.my13.merge &&
	test_cmp expect actual
"

test_expect_success 'git checkout -b g/h/i -l should create a branch and a log' '
	test_when_finished git checkout main &&
	GIT_COMMITTER_DATE="2005-05-26 23:30" \
	git checkout -b g/h/i -l main &&
	test_ref_exists refs/heads/g/h/i &&
	cat >expect <<-EOF &&
	$HEAD refs/heads/g/h/i@{0}: branch: Created from main
	EOF
	git reflog show --no-abbrev-commit refs/heads/g/h/i >actual &&
	test_cmp expect actual
'

test_expect_success 'checkout -b makes reflog by default' '
	git checkout main &&
	git config --unset core.logAllRefUpdates &&
	git checkout -b alpha &&
	git rev-parse --verify alpha@{0}
'

test_expect_success 'checkout -b does not make reflog when core.logAllRefUpdates = false' '
	git checkout main &&
	git config core.logAllRefUpdates false &&
	git checkout -b beta &&
	test_must_fail git rev-parse --verify beta@{0}
'

test_expect_success 'checkout -b with -l makes reflog when core.logAllRefUpdates = false' '
	git checkout main &&
	git checkout -lb gamma &&
	git config --unset core.logAllRefUpdates &&
	git rev-parse --verify gamma@{0}
'

test_expect_success 'avoid ambiguous track and advise' '
	git config branch.autosetupmerge true &&
	git config remote.ambi1.url lalala &&
	git config remote.ambi1.fetch refs/heads/lalala:refs/heads/main &&
	git config remote.ambi2.url lilili &&
	git config remote.ambi2.fetch refs/heads/lilili:refs/heads/main &&
	cat <<-EOF >expected &&
	fatal: not tracking: ambiguous information for ref '\''refs/heads/main'\''
	hint: There are multiple remotes whose fetch refspecs map to the remote
	hint: tracking ref '\''refs/heads/main'\'':
	hint:   ambi1
	hint:   ambi2
	hint:
	hint: This is typically a configuration error.
	hint:
	hint: To support setting up tracking branches, ensure that
	hint: different remotes'\'' fetch refspecs map into different
	hint: tracking namespaces.
	EOF
	test_must_fail git branch all1 main 2>actual &&
	test_cmp expected actual &&
	test -z "$(git config branch.all1.merge)"
'

test_expect_success 'autosetuprebase local on a tracked local branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase local &&
	(git show-ref -q refs/remotes/local/o || git fetch local) &&
	git branch mybase &&
	git branch --track myr1 mybase &&
	test "$(git config branch.myr1.remote)" = . &&
	test "$(git config branch.myr1.merge)" = refs/heads/mybase &&
	test "$(git config branch.myr1.rebase)" = true
'

test_expect_success 'autosetuprebase always on a tracked local branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase always &&
	(git show-ref -q refs/remotes/local/o || git fetch local) &&
	git branch mybase2 &&
	git branch --track myr2 mybase &&
	test "$(git config branch.myr2.remote)" = . &&
	test "$(git config branch.myr2.merge)" = refs/heads/mybase &&
	test "$(git config branch.myr2.rebase)" = true
'

test_expect_success 'autosetuprebase remote on a tracked local branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase remote &&
	(git show-ref -q refs/remotes/local/o || git fetch local) &&
	git branch mybase3 &&
	git branch --track myr3 mybase2 &&
	test "$(git config branch.myr3.remote)" = . &&
	test "$(git config branch.myr3.merge)" = refs/heads/mybase2 &&
	! test "$(git config branch.myr3.rebase)" = true
'

test_expect_success 'autosetuprebase never on a tracked local branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase never &&
	(git show-ref -q refs/remotes/local/o || git fetch local) &&
	git branch mybase4 &&
	git branch --track myr4 mybase2 &&
	test "$(git config branch.myr4.remote)" = . &&
	test "$(git config branch.myr4.merge)" = refs/heads/mybase2 &&
	! test "$(git config branch.myr4.rebase)" = true
'

test_expect_success 'autosetuprebase local on a tracked remote branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase local &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --track myr5 local/main &&
	test "$(git config branch.myr5.remote)" = local &&
	test "$(git config branch.myr5.merge)" = refs/heads/main &&
	! test "$(git config branch.myr5.rebase)" = true
'

test_expect_success 'autosetuprebase never on a tracked remote branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase never &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --track myr6 local/main &&
	test "$(git config branch.myr6.remote)" = local &&
	test "$(git config branch.myr6.merge)" = refs/heads/main &&
	! test "$(git config branch.myr6.rebase)" = true
'

test_expect_success 'autosetuprebase remote on a tracked remote branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase remote &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --track myr7 local/main &&
	test "$(git config branch.myr7.remote)" = local &&
	test "$(git config branch.myr7.merge)" = refs/heads/main &&
	test "$(git config branch.myr7.rebase)" = true
'

test_expect_success 'autosetuprebase always on a tracked remote branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	git config branch.autosetuprebase remote &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --track myr8 local/main &&
	test "$(git config branch.myr8.remote)" = local &&
	test "$(git config branch.myr8.merge)" = refs/heads/main &&
	test "$(git config branch.myr8.rebase)" = true
'

test_expect_success 'autosetuprebase unconfigured on a tracked remote branch' '
	git config --unset branch.autosetuprebase &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --track myr9 local/main &&
	test "$(git config branch.myr9.remote)" = local &&
	test "$(git config branch.myr9.merge)" = refs/heads/main &&
	test "z$(git config branch.myr9.rebase)" = z
'

test_expect_success 'autosetuprebase unconfigured on a tracked local branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/o || git fetch local) &&
	git branch mybase10 &&
	git branch --track myr10 mybase2 &&
	test "$(git config branch.myr10.remote)" = . &&
	test "$(git config branch.myr10.merge)" = refs/heads/mybase2 &&
	test "z$(git config branch.myr10.rebase)" = z
'

test_expect_success 'autosetuprebase unconfigured on untracked local branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr11 mybase2 &&
	test "z$(git config branch.myr11.remote)" = z &&
	test "z$(git config branch.myr11.merge)" = z &&
	test "z$(git config branch.myr11.rebase)" = z
'

test_expect_success 'autosetuprebase unconfigured on untracked remote branch' '
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr12 local/main &&
	test "z$(git config branch.myr12.remote)" = z &&
	test "z$(git config branch.myr12.merge)" = z &&
	test "z$(git config branch.myr12.rebase)" = z
'

test_expect_success 'autosetuprebase never on an untracked local branch' '
	git config branch.autosetuprebase never &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr13 mybase2 &&
	test "z$(git config branch.myr13.remote)" = z &&
	test "z$(git config branch.myr13.merge)" = z &&
	test "z$(git config branch.myr13.rebase)" = z
'

test_expect_success 'autosetuprebase local on an untracked local branch' '
	git config branch.autosetuprebase local &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr14 mybase2 &&
	test "z$(git config branch.myr14.remote)" = z &&
	test "z$(git config branch.myr14.merge)" = z &&
	test "z$(git config branch.myr14.rebase)" = z
'

test_expect_success 'autosetuprebase remote on an untracked local branch' '
	git config branch.autosetuprebase remote &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr15 mybase2 &&
	test "z$(git config branch.myr15.remote)" = z &&
	test "z$(git config branch.myr15.merge)" = z &&
	test "z$(git config branch.myr15.rebase)" = z
'

test_expect_success 'autosetuprebase always on an untracked local branch' '
	git config branch.autosetuprebase always &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr16 mybase2 &&
	test "z$(git config branch.myr16.remote)" = z &&
	test "z$(git config branch.myr16.merge)" = z &&
	test "z$(git config branch.myr16.rebase)" = z
'

test_expect_success 'autosetuprebase never on an untracked remote branch' '
	git config branch.autosetuprebase never &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr17 local/main &&
	test "z$(git config branch.myr17.remote)" = z &&
	test "z$(git config branch.myr17.merge)" = z &&
	test "z$(git config branch.myr17.rebase)" = z
'

test_expect_success 'autosetuprebase local on an untracked remote branch' '
	git config branch.autosetuprebase local &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr18 local/main &&
	test "z$(git config branch.myr18.remote)" = z &&
	test "z$(git config branch.myr18.merge)" = z &&
	test "z$(git config branch.myr18.rebase)" = z
'

test_expect_success 'autosetuprebase remote on an untracked remote branch' '
	git config branch.autosetuprebase remote &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr19 local/main &&
	test "z$(git config branch.myr19.remote)" = z &&
	test "z$(git config branch.myr19.merge)" = z &&
	test "z$(git config branch.myr19.rebase)" = z
'

test_expect_success 'autosetuprebase always on an untracked remote branch' '
	git config branch.autosetuprebase always &&
	git config remote.local.url . &&
	git config remote.local.fetch refs/heads/*:refs/remotes/local/* &&
	(git show-ref -q refs/remotes/local/main || git fetch local) &&
	git branch --no-track myr20 local/main &&
	test "z$(git config branch.myr20.remote)" = z &&
	test "z$(git config branch.myr20.merge)" = z &&
	test "z$(git config branch.myr20.rebase)" = z
'

test_expect_success 'autosetuprebase always on detached HEAD' '
	git config branch.autosetupmerge always &&
	test_when_finished git checkout main &&
	git checkout HEAD^0 &&
	git branch my11 &&
	test -z "$(git config branch.my11.remote)" &&
	test -z "$(git config branch.my11.merge)"
'

test_expect_success 'detect misconfigured autosetuprebase (bad value)' '
	git config branch.autosetuprebase garbage &&
	test_must_fail git branch
'

test_expect_success 'detect misconfigured autosetuprebase (no value)' '
	git config --unset branch.autosetuprebase &&
	echo "[branch] autosetuprebase" >>.git/config &&
	test_must_fail git branch &&
	git config --unset branch.autosetuprebase
'

test_expect_success 'attempt to delete a branch without base and unmerged to HEAD' '
	git checkout my9 &&
	git config --unset branch.my8.merge &&
	test_must_fail git branch -d my8
'

test_expect_success 'attempt to delete a branch merged to its base' '
	# we are on my9 which is the initial commit; traditionally
	# we would not have allowed deleting my8 that is not merged
	# to my9, but it is set to track main that already has my8
	git config branch.my8.merge refs/heads/main &&
	git branch -d my8
'

test_expect_success 'attempt to delete a branch merged to its base' '
	git checkout main &&
	echo Third >>A &&
	git commit -m "Third commit" A &&
	git branch -t my10 my9 &&
	git branch -f my10 HEAD^ &&
	# we are on main which is at the third commit, and my10
	# is behind us, so traditionally we would have allowed deleting
	# it; but my10 is set to track my9 that is further behind.
	test_must_fail git branch -d my10
'

test_expect_success 'branch --delete --force removes dangling branch' '
	git checkout main &&
	test_commit unstable &&
	hash=$(git rev-parse HEAD) &&
	objpath=$(echo $hash | sed -e "s|^..|.git/objects/&/|") &&
	git branch --no-track dangling &&
	mv $objpath $objpath.x &&
	test_when_finished "mv $objpath.x $objpath" &&
	git branch --delete --force dangling &&
	git for-each-ref refs/heads/dangling >actual &&
	test_must_be_empty actual
'

test_expect_success 'use --edit-description' '
	EDITOR=: git branch --edit-description &&
	test_expect_code 1 git config branch.main.description &&

	write_script editor <<-\EOF &&
		echo "New contents" >"$1"
	EOF
	EDITOR=./editor git branch --edit-description &&
		write_script editor <<-\EOF &&
		git stripspace -s <"$1" >"EDITOR_OUTPUT"
	EOF
	EDITOR=./editor git branch --edit-description &&
	echo "New contents" >expect &&
	test_cmp expect EDITOR_OUTPUT
'

test_expect_success 'detect typo in branch name when using --edit-description' '
	write_script editor <<-\EOF &&
		echo "New contents" >"$1"
	EOF
	test_must_fail env EDITOR=./editor git branch --edit-description no-such-branch
'

test_expect_success 'refuse --edit-description on unborn branch for now' '
	test_when_finished "git checkout main" &&
	write_script editor <<-\EOF &&
		echo "New contents" >"$1"
	EOF
	git checkout --orphan unborn &&
	test_must_fail env EDITOR=./editor git branch --edit-description
'

test_expect_success '--merged catches invalid object names' '
	test_must_fail git branch --merged $ZERO_OID 2>err &&
	test_grep "must point to a commit" err
'

test_expect_success '--list during rebase' '
	test_when_finished "reset_rebase" &&
	git checkout main &&
	FAKE_LINES="1 edit 2" &&
	export FAKE_LINES &&
	set_fake_editor &&
	git rebase -i HEAD~2 &&
	git branch --list >actual &&
	test_grep "rebasing main" actual
'

test_expect_success '--list during rebase from detached HEAD' '
	test_when_finished "reset_rebase && git checkout main" &&
	git checkout main^0 &&
	oid=$(git rev-parse --short HEAD) &&
	FAKE_LINES="1 edit 2" &&
	export FAKE_LINES &&
	set_fake_editor &&
	git rebase -i HEAD~2 &&
	git branch --list >actual &&
	test_grep "rebasing detached HEAD $oid" actual
'

test_expect_success 'tracking with unexpected .fetch refspec' '
	rm -rf a b c d &&
	git init -b main a &&
	(
		cd a &&
		test_commit a
	) &&
	git init -b main b &&
	(
		cd b &&
		test_commit b
	) &&
	git init -b main c &&
	(
		cd c &&
		test_commit c &&
		git remote add a ../a &&
		git remote add b ../b &&
		git fetch --all
	) &&
	git init -b main d &&
	(
		cd d &&
		git remote add c ../c &&
		git config remote.c.fetch "+refs/remotes/*:refs/remotes/*" &&
		git fetch c &&
		git branch --track local/a/main remotes/a/main &&
		test "$(git config branch.local/a/main.remote)" = "c" &&
		test "$(git config branch.local/a/main.merge)" = "refs/remotes/a/main" &&
		git rev-parse --verify a >expect &&
		git rev-parse --verify local/a/main >actual &&
		test_cmp expect actual
	)
'

test_expect_success 'configured committerdate sort' '
	git init -b main sort &&
	test_config -C sort branch.sort "committerdate" &&

	(
		cd sort &&
		test_commit initial &&
		git checkout -b a &&
		test_commit a &&
		git checkout -b c &&
		test_commit c &&
		git checkout -b b &&
		test_commit b &&
		git branch >actual &&
		cat >expect <<-\EOF &&
		  main
		  a
		  c
		* b
		EOF
		test_cmp expect actual
	)
'

test_expect_success 'option override configured sort' '
	test_config -C sort branch.sort "committerdate" &&

	(
		cd sort &&
		git branch --sort=refname >actual &&
		cat >expect <<-\EOF &&
		  a
		* b
		  c
		  main
		EOF
		test_cmp expect actual
	)
'

test_expect_success '--no-sort cancels config sort keys' '
	test_config -C sort branch.sort "-refname" &&

	(
		cd sort &&

		# objecttype is identical for all of them, so sort falls back on
		# default (ascending refname)
		git branch \
			--no-sort \
			--sort="objecttype" >actual &&
		cat >expect <<-\EOF &&
		  a
		* b
		  c
		  main
		EOF
		test_cmp expect actual
	)

'

test_expect_success '--no-sort cancels command line sort keys' '
	(
		cd sort &&

		# objecttype is identical for all of them, so sort falls back on
		# default (ascending refname)
		git branch \
			--sort="-refname" \
			--no-sort \
			--sort="objecttype" >actual &&
		cat >expect <<-\EOF &&
		  a
		* b
		  c
		  main
		EOF
		test_cmp expect actual
	)
'

test_expect_success '--no-sort without subsequent --sort prints expected branches' '
	(
		cd sort &&

		# Sort the results with `sort` for a consistent comparison
		# against expected
		git branch --no-sort | sort >actual &&
		cat >expect <<-\EOF &&
		  a
		  c
		  main
		* b
		EOF
		test_cmp expect actual
	)
'

test_expect_success 'invalid sort parameter in configuration' '
	test_config -C sort branch.sort "v:notvalid" &&

	(
		cd sort &&

		# this works in the "listing" mode, so bad sort key
		# is a dying offence.
		test_must_fail git branch &&

		# these do not need to use sorting, and should all
		# succeed
		git branch newone main &&
		git branch -c newone newerone &&
		git branch -m newone newestone &&
		git branch -d newerone newestone
	)
'

test_expect_success 'tracking info copied with --track=inherit' '
	git branch --track=inherit foo2 my1 &&
	test_cmp_config local branch.foo2.remote &&
	test_cmp_config refs/heads/main branch.foo2.merge
'

test_expect_success 'tracking info copied with autoSetupMerge=inherit' '
	test_unconfig branch.autoSetupMerge &&
	# default config does not copy tracking info
	git branch foo-no-inherit my1 &&
	test_cmp_config "" --default "" branch.foo-no-inherit.remote &&
	test_cmp_config "" --default "" branch.foo-no-inherit.merge &&
	# with autoSetupMerge=inherit, we copy tracking info from my1
	test_config branch.autoSetupMerge inherit &&
	git branch foo3 my1 &&
	test_cmp_config local branch.foo3.remote &&
	test_cmp_config refs/heads/main branch.foo3.merge &&
	# no tracking info to inherit from main
	git branch main2 main &&
	test_cmp_config "" --default "" branch.main2.remote &&
	test_cmp_config "" --default "" branch.main2.merge
'

test_expect_success '--track overrides branch.autoSetupMerge' '
	test_config branch.autoSetupMerge inherit &&
	git branch --track=direct foo4 my1 &&
	test_cmp_config . branch.foo4.remote &&
	test_cmp_config refs/heads/my1 branch.foo4.merge &&
	git branch --no-track foo5 my1 &&
	test_cmp_config "" --default "" branch.foo5.remote &&
	test_cmp_config "" --default "" branch.foo5.merge
'

test_expect_success 'errors if given a bad branch name' '
	cat <<-EOF >expect &&
	fatal: ${SQ}foo..bar${SQ} is not a valid branch name
	hint: See ${SQ}git help check-ref-format${SQ}
	hint: Disable this message with "git config set --global advice.refSyntax false"
	EOF
	test_must_fail git branch foo..bar >actual 2>&1 &&
	test_cmp expect actual
'

test_expect_success '--forked: setup' '
	test_create_repo forked-upstream &&
	(
		cd forked-upstream &&
		test_commit base &&
		git branch one base &&
		git branch two base
	) &&

	test_create_repo forked-other &&
	(
		cd forked-other &&
		test_commit other-base &&
		git branch foreign other-base
	) &&

	git clone forked-upstream forked &&
	(
		cd forked &&
		git remote add -f other ../forked-other &&
		git branch local-base &&
		git branch --track local-one origin/one &&
		git branch --track local-two origin/two &&
		git branch --track local-foreign other/foreign &&
		git branch --track local-onbase local-base &&

		git checkout local-one &&
		test_commit --no-tag local-one-work local-one.t &&
		git checkout local-foreign &&
		test_commit --no-tag local-foreign-work local-foreign.t
	)
'

test_expect_success '--forked <upstream-tracking-branch> filters by upstream' '
	git -C forked branch --forked origin/one \
		--format="%(refname:short)" >actual &&
	echo local-one >expect &&
	test_cmp expect actual
'

test_expect_success '--forked <glob> filters by wildmatch' '
	git -C forked branch --forked "origin/*" \
		--format="%(refname:short)" >actual &&
	cat >expect <<-\EOF &&
	local-one
	local-two
	main
	EOF
	test_cmp expect actual
'

test_expect_success '--forked <local-branch> matches branches with local upstream' '
	git -C forked branch --forked local-base \
		--format="%(refname:short)" >actual &&
	echo local-onbase >expect &&
	test_cmp expect actual
'

test_expect_success '--forked can be repeated to widen the filter' '
	git -C forked branch --forked origin/one \
		--forked other/foreign \
		--format="%(refname:short)" >actual &&
	cat >expect <<-\EOF &&
	local-foreign
	local-one
	EOF
	test_cmp expect actual
'

test_expect_success '--forked combines literal and glob arguments' '
	git -C forked branch --forked local-base \
		--forked "other/*" \
		--format="%(refname:short)" >actual &&
	cat >expect <<-\EOF &&
	local-foreign
	local-onbase
	EOF
	test_cmp expect actual
'

test_expect_success '--forked "*/*" covers every remote-tracking upstream' '
	git -C forked branch --forked "*/*" \
		--format="%(refname:short)" >actual &&
	cat >expect <<-\EOF &&
	local-foreign
	local-one
	local-two
	main
	EOF
	test_cmp expect actual
'

test_expect_success '--forked composes with --no-merged' '
	git -C forked branch --forked "origin/*" \
		--no-merged origin/one \
		--format="%(refname:short)" >actual &&
	echo local-one >expect &&
	test_cmp expect actual
'

test_expect_success '--forked <remote> uses the branch <remote>/HEAD points at' '
	git -C forked branch --forked origin \
		--format="%(refname:short)" >actual &&
	echo main >expect &&
	test_cmp expect actual
'

test_expect_success '--forked narrows a <pattern> argument' '
	git -C forked branch --forked "origin/*" "local-*" \
		--format="%(refname:short)" >actual &&
	cat >expect <<-\EOF &&
	local-one
	local-two
	EOF
	test_cmp expect actual
'

test_expect_success '--forked rejects unknown branch/pattern' '
	test_must_fail git -C forked branch --forked nope 2>err &&
	test_grep "not a valid branch or pattern" err
'

test_expect_success '--forked requires a value' '
	test_must_fail git -C forked branch --forked 2>err &&
	test_grep "requires a value" err
'

test_expect_success '--delete-merged: setup' '
	git init -b main upstream &&
	(
		cd upstream &&
		test_commit base &&
		git checkout -b next &&
		test_commit next-work &&
		git checkout main
	) &&
	git init -b main other &&
	test_commit -C other other-base &&
	git init -b main fork
'

setup_repo_for_delete_merged () {
	rm -rf repo &&
	git clone upstream repo &&
	(
		cd repo &&
		git remote add fork ../fork &&
		git remote add other ../other &&
		git config push.default current &&
		git fetch other
	)
}

create_merged_branch () {
	(
		cd repo &&
		git checkout -b "$1" --track origin/next &&
		git commit --allow-empty -m "$1 work" &&
		git push origin "$1:next"
	)
}

check_branches () {
	git for-each-ref --format="%(refname:short)" refs/heads/ >actual &&
	cat >expect &&
	test_cmp expect actual
}

test_expect_success '--delete-merged does not delete unrelated branches' '
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git checkout -b unrelated-topic --track origin/next &&
		test_write_lines 1 2 3 4 >file &&
		git add file &&
		git commit -m "add file" &&
		git push origin unrelated-topic &&
		git checkout --detach
	) &&
	(
		cd upstream &&
		git checkout next &&
		test_write_lines 1 2 3 4 >file &&
		test_write_lines 5 6 7 >elif &&
		git add file elif &&
		git commit --author="unrelated user <uu@example.com>" \
			-m "unrelated commit adding an identical file" &&
		git checkout main
	) &&
	(
		cd repo &&
		git fetch origin &&
		git branch --delete-merged origin/next >actual 2>&1 &&
		test_must_be_empty actual &&
		check_branches <<-\EOF
		main
		unrelated-topic
		EOF
	)
'

test_expect_success '--delete-merged keeps cloned main without explicit push configuration' '
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		test_cmp_config origin branch.main.remote &&
		test_cmp_config refs/heads/main branch.main.merge &&
		git checkout --detach &&

		git branch --delete-merged */* &&

		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success '--delete-merged deletes only selected merged branches' '
	setup_repo_for_delete_merged &&
	create_merged_branch also-merged &&
	create_merged_branch merged &&
	(
		cd repo &&
		git checkout -b unmerged --track origin/next &&
		git commit --allow-empty -m "unmerged work" &&
		git checkout -b tracks-other --track other/main &&
		sha=$(git rev-parse --short merged) &&

		git branch --dry-run --delete-merged origin/next merged \
			>actual 2>&1 &&
		echo "Would delete branch merged (was $sha)." >expect &&
		test_cmp expect actual &&
		git rev-parse --verify refs/heads/merged &&

		check_branches <<-\EOF &&
		also-merged
		main
		merged
		tracks-other
		unmerged
		EOF

		git branch --delete-merged origin/next merged >actual 2>&1 &&
		echo "Deleted branch merged (was $sha)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF
		also-merged
		main
		tracks-other
		unmerged
		EOF
	)
'

test_expect_success '--delete-merged lists branches in name order' '
	setup_repo_for_delete_merged &&
	create_merged_branch alpha &&
	create_merged_branch bravo &&
	create_merged_branch charlie &&
	create_merged_branch delta &&
	create_merged_branch echo &&
	(
		cd repo &&
		git checkout --detach &&
		alpha=$(git rev-parse --short alpha) &&
		bravo=$(git rev-parse --short bravo) &&
		charlie=$(git rev-parse --short charlie) &&
		delta=$(git rev-parse --short delta) &&
		echo=$(git rev-parse --short echo) &&

		git branch --dry-run --delete-merged origin/next >actual 2>&1 &&

		cat >expect <<-EOF &&
		Would delete branch alpha (was $alpha).
		Would delete branch bravo (was $bravo).
		Would delete branch charlie (was $charlie).
		Would delete branch delta (was $delta).
		Would delete branch echo (was $echo).
		EOF
		test_cmp expect actual
	)
'

push_topic () {
	branch=$1 &&
	shift &&
	(
		cd repo &&
		git checkout -b "$branch" --track origin/next &&
		for commit in "$@"
		do
			test_commit "$commit" || return 1
		done &&
		git push origin "$branch" &&
		git checkout --detach
	)
}

squash_merge_upstream () {
	(
		cd upstream &&
		git checkout next &&
		git merge --squash "$1" &&
		git commit -m "Squash merge of $1" &&
		git checkout main
	)
}

rebase_merge_upstream () {
	(
		cd upstream &&
		git rebase next "$1" &&
		git checkout next &&
		git merge --ff-only "$1" &&
		git checkout main
	)
}

test_expect_success '--delete-integrated deletes a rebase merged branch' '
	setup_repo_for_delete_merged &&
	push_topic rebased rebased-one rebased-two &&
	(
		cd upstream &&
		git checkout next &&
		test_commit before-rebase &&
		git checkout main
	) &&
	rebase_merge_upstream rebased &&
	landed=$(git -C upstream rev-parse --short next) &&
	(
		cd repo &&
		git fetch origin &&
		sha=$(git rev-parse --short rebased) &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		echo "Deleted branch rebased (was $sha, landed as $landed)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success '--delete-integrated deletes a squash merged branch' '
	setup_repo_for_delete_merged &&
	push_topic squashed squashed-one squashed-two &&
	push_topic partial lands-upstream stays-local &&
	squash_merge_upstream partial~1 &&
	squash_merge_upstream squashed &&
	squash=$(git -C upstream rev-parse --short next) &&
	(
		cd repo &&
		git fetch origin &&
		sha=$(git rev-parse --short squashed) &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		echo "Deleted branch squashed (was $sha, landed as $squash)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF
		main
		partial
		EOF
	)
'

test_expect_success '--delete-integrated deletes a squash merged branch that was reverted' '
	setup_repo_for_delete_merged &&
	push_topic reverted reverted-work &&
	squash_merge_upstream reverted &&
	squash=$(git -C upstream rev-parse --short next) &&
	(
		cd upstream &&
		git checkout next &&
		git revert --no-edit HEAD &&
		git checkout main
	) &&
	(
		cd repo &&
		git fetch origin &&
		sha=$(git rev-parse --short reverted) &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		echo "Deleted branch reverted (was $sha, landed as $squash)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success '--delete-integrated deletes a squash merged branch after upstream changed the same file' '
	(
		cd upstream &&
		git checkout next &&
		test_write_lines 1 2 3 4 5 6 7 8 9 10 >shared &&
		git add shared &&
		git commit -m "add shared" &&
		git checkout main
	) &&
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git checkout -b edits-shared --track origin/next &&
		test_write_lines 1 two 3 4 5 6 7 8 9 10 >shared &&
		git commit -a -m "edit line 2" &&
		git push origin edits-shared &&
		git checkout --detach
	) &&
	(
		cd upstream &&
		git checkout next &&
		test_write_lines 1 2 3 4 five 6 7 8 9 10 >shared &&
		git commit -a -m "edit line 5" &&
		git checkout main
	) &&
	squash_merge_upstream edits-shared &&
	squash=$(git -C upstream rev-parse --short next) &&
	(
		cd repo &&
		git fetch origin &&
		sha=$(git rev-parse --short edits-shared) &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		echo "Deleted branch edits-shared (was $sha, landed as $squash)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success '--delete-integrated keeps branches whose changes did not land' '
	(
		cd upstream &&
		git checkout next &&
		test_write_lines 1 2 3 4 5 6 7 8 9 10 >doc &&
		git add doc &&
		git commit -m "add doc" &&
		git checkout main
	) &&
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git checkout -b unmerged --track origin/next &&
		test_write_lines 1 2 3 4 5 6 7 eight 9 10 >doc &&
		git commit -a -m "edit line 8" &&
		git push origin unmerged &&
		git checkout -b half-landed --track origin/next &&
		test_write_lines one 2 3 4 5 6 7 8 9 ten >doc &&
		git commit -a -m "edit lines 1 and 10" &&
		git push origin half-landed &&
		git checkout -b conflicting --track origin/next &&
		test_write_lines 1 2 three 4 5 6 7 8 9 10 >doc &&
		git commit -a -m "edit line 3" &&
		git push origin conflicting &&
		git checkout --detach
	) &&
	(
		cd upstream &&
		git checkout next &&
		test_write_lines 1 2 3 4 five 6 7 8 9 10 >doc &&
		git commit -a -m "edit line 5" &&
		test_write_lines one 2 3 4 five 6 7 8 9 10 >doc &&
		git commit -a -m "take line 1 from half-landed" &&
		test_write_lines one 2 THREE 4 five 6 7 8 9 10 >doc &&
		git commit -a -m "edit line 3 differently" &&
		git checkout main
	) &&
	(
		cd repo &&
		git fetch origin &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		test_must_be_empty actual &&

		check_branches <<-\EOF
		conflicting
		half-landed
		main
		unmerged
		EOF
	)
'

test_expect_success '--delete-integrated keeps a branch that replaced a submodule with a file' '
	(
		cd upstream &&
		git checkout next &&
		git init lib &&
		test_commit -C lib in-lib &&
		git add lib &&
		git commit -m "add lib as a submodule" &&
		git checkout main
	) &&
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git checkout -b replaces-lib --track origin/next &&
		rmdir lib &&
		echo "from the branch" >lib &&
		git add lib &&
		git commit -m "replace lib with a file" &&
		git push origin replaces-lib &&
		git checkout --detach
	) &&
	(
		cd upstream &&
		git checkout next &&
		rm -rf lib &&
		echo "from upstream" >lib &&
		git add lib &&
		git commit -m "replace lib with another file" &&
		git checkout main
	) &&
	(
		cd repo &&
		git fetch origin &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		test_must_be_empty actual &&

		check_branches <<-\EOF
		main
		replaces-lib
		EOF
	)
'

test_expect_success '--delete-integrated ignores merge drivers' '
	(
		cd upstream &&
		git checkout next &&
		test_write_lines 1 2 3 4 5 6 7 8 9 10 >unioned &&
		git add unioned &&
		git commit -m "add unioned" &&
		git checkout main
	) &&
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		mkdir -p .git/info &&
		echo "unioned merge=union" >.git/info/attributes &&
		git checkout -b drops-line --track origin/next &&
		test_write_lines 1 2 3 4 6 7 8 9 10 >unioned &&
		git commit -a -m "drop line 5" &&
		git push origin drops-line &&
		git checkout --detach
	) &&
	(
		cd upstream &&
		git checkout next &&
		test_write_lines 1 2 3 4 five 6 7 8 9 10 >unioned &&
		git commit -a -m "edit line 5" &&
		git checkout main
	) &&
	(
		cd repo &&
		git fetch origin &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		test_must_be_empty actual &&

		check_branches <<-\EOF
		drops-line
		main
		EOF
	)
'

test_expect_success '--delete-integrated reports a merge plainly next to an unmerged branch' '
	setup_repo_for_delete_merged &&
	push_topic a-unmerged unmerged-work &&
	push_topic b-merged merged-work &&
	(
		cd upstream &&
		git checkout next &&
		test_commit upstream-work &&
		git merge --no-ff b-merged &&
		git checkout main
	) &&
	(
		cd repo &&
		git fetch origin &&
		sha=$(git rev-parse --short b-merged) &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		echo "Deleted branch b-merged (was $sha)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF
		a-unmerged
		main
		EOF
	)
'

test_expect_success '--delete-integrated deletes a squash merged branch that turned a file into a directory' '
	(
		cd upstream &&
		git checkout next &&
		echo content >item &&
		git add item &&
		git commit -m "add item" &&
		git checkout main
	) &&
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git checkout -b file-to-dir --track origin/next &&
		git rm item &&
		mkdir item &&
		echo content >item/part &&
		git add item &&
		git commit -m "turn item into a directory" &&
		git push origin file-to-dir &&
		git checkout --detach
	) &&
	squash_merge_upstream file-to-dir &&
	squash=$(git -C upstream rev-parse --short next) &&
	(
		cd repo &&
		git fetch origin &&
		sha=$(git rev-parse --short file-to-dir) &&

		git branch --delete-integrated origin/next >actual 2>&1 &&
		echo "Deleted branch file-to-dir (was $sha, landed as $squash)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success '--delete-integrated honors --dry-run and --quiet' '
	setup_repo_for_delete_merged &&
	push_topic previewed previewed-work &&
	squash_merge_upstream previewed &&
	squash=$(git -C upstream rev-parse --short next) &&
	(
		cd repo &&
		git fetch origin &&
		sha=$(git rev-parse --short previewed) &&

		git branch --dry-run --delete-integrated origin/next >actual 2>&1 &&
		echo "Would delete branch previewed (was $sha, landed as $squash)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF &&
		main
		previewed
		EOF

		git branch --quiet --delete-integrated origin/next >actual 2>&1 &&
		test_must_be_empty actual &&

		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success '--delete-merged keeps main despite a different default push remote' '
	setup_repo_for_delete_merged &&
	create_merged_branch on-next &&
	create_merged_branch checked-out &&
	create_merged_branch upstream-gone &&
	(
		cd repo &&
		git config remote.pushDefault fork &&
		git checkout -b local-to-delete --track main &&
		git config branch.upstream-gone.merge refs/heads/topic &&
		git checkout -b tracks-other --track other/main &&
		git checkout checked-out &&

		git branch --delete-merged origin/* --delete-merged main &&

		check_branches <<-\EOF
		checked-out
		main
		tracks-other
		upstream-gone
		EOF
	)
'

test_expect_success '--delete-merged maps push refspecs to upstreams' '
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git checkout -b topic &&
		git config remote.origin.push \
			"refs/heads/topic:refs/heads/published" &&
		git push origin &&
		git branch --set-upstream-to=origin/published topic &&
		git checkout -b other-topic --track origin/published &&
		git checkout --detach &&

		git branch --delete-merged origin/published &&

		check_branches <<-\EOF
		main
		topic
		EOF
	)
'

test_expect_success '--delete-merged keeps the upstream of a surviving branch' '
	setup_repo_for_delete_merged &&
	create_merged_branch feature &&
	(
		cd repo &&
		git checkout -b topic --track feature &&
		git commit --allow-empty -m "topic work" &&

		git branch --dry-run --delete-merged origin/next >out &&
		test_grep ! "feature" out &&

		git branch --delete-merged origin/next 2>err &&
		test_must_be_empty err &&

		check_branches <<-\EOF &&
		feature
		main
		topic
		EOF

		pattern="branch\\.(feature|topic)\\.(merge|remote)" &&
		git config --local --get-regexp "$pattern" >actual &&
		cat >expect <<-\EOF &&
		branch.feature.remote origin
		branch.feature.merge refs/heads/next
		branch.topic.remote .
		branch.topic.merge refs/heads/feature
		EOF
		test_cmp expect actual
	)
'

test_expect_success '--delete-merged clears the deleted upstream of a protected branch' '
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git branch --track lower origin/next &&
		git branch --track mid lower &&
		git checkout -b tip --track mid &&
		git commit --allow-empty -m "tip work" &&
		sha=$(git rev-parse --short lower) &&

		git branch --dry-run --delete-merged origin/next \
			--delete-merged lower >actual 2>&1 &&
		echo "Would delete branch lower (was $sha)." >expect &&
		test_cmp expect actual &&

		pattern="branch\\.(lower|mid|tip)\\.(merge|remote)" &&
		git config --local --get-regexp "$pattern" >actual &&
		cat >expect <<-\EOF &&
		branch.lower.remote origin
		branch.lower.merge refs/heads/next
		branch.mid.remote .
		branch.mid.merge refs/heads/lower
		branch.tip.remote .
		branch.tip.merge refs/heads/mid
		EOF
		test_cmp expect actual &&

		git branch --delete-merged origin/next \
			--delete-merged lower >actual 2>&1 &&
		echo "Deleted branch lower (was $sha)." >expect &&
		test_cmp expect actual &&

		check_branches <<-\EOF &&
		main
		mid
		tip
		EOF

		pattern="branch\\.(mid|tip)\\.(merge|remote)" &&
		git config --local --get-regexp "$pattern" >actual &&
		cat >expect <<-\EOF &&
		branch.tip.remote .
		branch.tip.merge refs/heads/mid
		EOF
		test_cmp expect actual
	)
'

test_expect_success '--delete-merged result is independent of stacked branch names' '
	setup_repo_for_delete_merged &&
	(
		cd repo &&
		git branch --track c-lower origin/next &&
		git branch --track b-mid c-lower &&
		git checkout -b a-tip --track b-mid &&
		git commit --allow-empty -m "tip work" &&

		git branch --delete-merged origin/next --delete-merged "c-*" &&

		check_branches <<-\EOF &&
		a-tip
		b-mid
		main
		EOF

		git branch --delete-merged origin/next \
			--delete-merged "c-*" >actual 2>&1 &&
		test_must_be_empty actual &&

		check_branches <<-\EOF
		a-tip
		b-mid
		main
		EOF
	)
'

test_expect_success '--delete-merged requires a value' '
	test_must_fail git -C forked branch --delete-merged 2>err &&
	test_grep "requires a value" err
'

test_expect_success '--delete-merged honours branch.<name>.deleteMerged=false' '
	setup_repo_for_delete_merged &&
	create_merged_branch deleted &&
	create_merged_branch kept &&
	(
		cd repo &&
		git config branch.kept.deleteMerged false &&
		git checkout --detach &&

		git branch --delete-merged origin/next 2>err &&

		test_grep "Skipping .kept." err &&
		check_branches <<-\EOF
		kept
		main
		EOF
	)
'

test_expect_success '--delete-integrated honours branch.<name>.deleteMerged=false' '
	setup_repo_for_delete_merged &&
	push_topic deleted opted-in-work &&
	push_topic kept opted-out-work &&
	squash_merge_upstream deleted &&
	squash_merge_upstream kept &&
	(
		cd repo &&
		git fetch origin &&
		git config branch.kept.deleteMerged false &&

		git branch --delete-integrated origin/next 2>err &&

		test_grep "Skipping .kept." err &&
		check_branches <<-\EOF
		kept
		main
		EOF
	)
'

test_expect_success '--delete-merged names the worktree that keeps a merged branch' '
	test_when_finished "rm -rf merged-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch merged &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add ../merged-wt merged &&
		merged_wt=$(git -C ../merged-wt rev-parse --show-toplevel) &&

		git branch --delete-merged origin/next >actual 2>&1 &&

		echo "Skipping ${SQ}merged${SQ} (checked out in ${SQ}$merged_wt${SQ})" >expect &&
		test_cmp expect actual &&
		check_branches <<-\EOF
		main
		merged
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged removes clean worktrees' '
	test_when_finished "rm -rf clean-wt dirty-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch clean &&
	create_merged_branch dirty &&
	create_merged_branch no-worktree &&
	create_merged_branch current &&
	(
		cd repo &&
		git worktree add ../clean-wt clean &&
		git worktree add ../dirty-wt dirty &&
		echo work >../dirty-wt/untracked &&
		repo=$(git rev-parse --show-toplevel) &&
		clean_wt=$(git -C ../clean-wt rev-parse --show-toplevel) &&
		dirty_wt=$(git -C ../dirty-wt rev-parse --show-toplevel) &&
		clean=$(git rev-parse --short clean) &&
		cat >expect.err <<-EOF &&
		Skipping ${SQ}current${SQ} (checked out in ${SQ}$repo${SQ})
		Skipping ${SQ}dirty${SQ} (worktree ${SQ}$dirty_wt${SQ} contains modified or untracked files)
		EOF

		git worktree remove --dry-run --delete-merged origin/next >actual 2>err &&
		cat >expect <<-EOF &&
		Would remove worktree ${SQ}$clean_wt${SQ}.
		Would delete branch clean (was $clean).
		EOF
		test_cmp expect actual &&
		test_cmp expect.err err &&
		test_path_is_dir ../clean-wt &&

		git worktree remove --delete-merged origin/next >actual 2>err &&
		cat >expect <<-EOF &&
		Removed worktree ${SQ}$clean_wt${SQ}.
		Deleted branch clean (was $clean).
		EOF
		test_cmp expect actual &&
		test_cmp expect.err err &&
		test_path_is_missing ../clean-wt &&
		test_path_is_file ../dirty-wt/untracked &&
		check_branches <<-\EOF
		current
		dirty
		main
		no-worktree
		EOF
	)
'

test_expect_success 'worktree remove --delete-integrated removes the worktree of a squashed branch' '
	test_when_finished "rm -rf squashed-wt" &&
	setup_repo_for_delete_merged &&
	push_topic squashed-in-wt squashed-in-wt-one squashed-in-wt-two &&
	squash_merge_upstream squashed-in-wt &&
	(
		cd repo &&
		git fetch origin &&
		git worktree add ../squashed-wt squashed-in-wt &&
		squashed_wt=$(git -C ../squashed-wt rev-parse --show-toplevel) &&
		squashed=$(git rev-parse --short squashed-in-wt) &&
		landed=$(git rev-parse --short origin/next) &&

		git worktree remove --delete-merged origin/next >actual 2>&1 &&
		test_must_be_empty actual &&

		git worktree remove --delete-integrated origin/next >actual 2>&1 &&
		cat >expect <<-EOF &&
		Removed worktree ${SQ}$squashed_wt${SQ}.
		Deleted branch squashed-in-wt (was $squashed, landed as $landed).
		EOF
		test_cmp expect actual &&
		test_path_is_missing ../squashed-wt &&
		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged keeps a worktree in the middle of a rebase' '
	test_when_finished "rm -rf rebasing-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch rebasing &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add ../rebasing-wt rebasing &&
		rebasing_wt=$(git -C ../rebasing-wt rev-parse --show-toplevel) &&
		test_must_fail git -C ../rebasing-wt rebase --exec false HEAD~1 &&

		git worktree remove --delete-merged origin/next >actual 2>&1 &&

		echo "Skipping ${SQ}rebasing${SQ} (checked out in ${SQ}$rebasing_wt${SQ})" >expect &&
		test_cmp expect actual &&
		test_path_is_dir ../rebasing-wt &&
		check_branches <<-\EOF
		main
		rebasing
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged keeps a worktree in the middle of a bisect' '
	test_when_finished "rm -rf bisecting-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch bisecting &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add ../bisecting-wt bisecting &&
		bisecting_wt=$(git -C ../bisecting-wt rev-parse --show-toplevel) &&
		git -C ../bisecting-wt bisect start --no-checkout &&

		git worktree remove --delete-merged origin/next >actual 2>&1 &&

		echo "Skipping ${SQ}bisecting${SQ} (checked out in ${SQ}$bisecting_wt${SQ})" >expect &&
		test_cmp expect actual &&
		test_path_is_dir ../bisecting-wt &&
		check_branches <<-\EOF
		bisecting
		main
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged keeps a worktree in the middle of a cherry-pick' '
	test_when_finished "rm -rf picking-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch picking &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add ../picking-wt picking &&
		picking_wt=$(git -C ../picking-wt rev-parse --show-toplevel) &&
		test_must_fail git -C ../picking-wt cherry-pick HEAD &&
		echo "Skipping ${SQ}picking${SQ} (worktree ${SQ}$picking_wt${SQ} is in the middle of a cherry-pick)" >expect &&

		git worktree remove --dry-run --delete-merged origin/next >actual 2>&1 &&
		test_cmp expect actual &&

		git worktree remove --delete-merged origin/next >actual 2>&1 &&
		test_cmp expect actual &&
		test_path_is_dir ../picking-wt &&
		check_branches <<-\EOF
		main
		picking
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged keeps a branch that is checked out twice' '
	test_when_finished "rm -rf twice-wt twice-wt2" &&
	setup_repo_for_delete_merged &&
	create_merged_branch twice &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add ../twice-wt twice &&
		git worktree add --force ../twice-wt2 twice &&

		git worktree remove --delete-merged origin/next 2>err &&

		test_grep "^Skipping ${SQ}twice${SQ} (checked out in " err &&
		test_path_is_dir ../twice-wt &&
		test_path_is_dir ../twice-wt2 &&
		check_branches <<-\EOF
		main
		twice
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged keeps the base of a branch with a locked worktree' '
	test_when_finished "rm -rf lower-wt upper-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch lower &&
	(
		cd repo &&
		git checkout --detach &&
		git branch --track upper lower &&
		git worktree add ../lower-wt lower &&
		git worktree add --lock ../upper-wt upper &&
		upper_wt=$(git -C ../upper-wt rev-parse --show-toplevel) &&

		git worktree remove --delete-merged origin/next \
			--delete-merged lower >actual 2>&1 &&

		echo "Skipping ${SQ}upper${SQ} (worktree ${SQ}$upper_wt${SQ} is locked)" >expect &&
		test_cmp expect actual &&
		test_path_is_dir ../lower-wt &&
		check_branches <<-\EOF
		lower
		main
		upper
		EOF
	)
'

test_expect_success 'worktree remove --force --delete-merged removes an unclean worktree' '
	test_when_finished "rm -rf unclean-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch unclean &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add ../unclean-wt unclean &&
		echo work >../unclean-wt/untracked &&
		unclean_wt=$(git -C ../unclean-wt rev-parse --show-toplevel) &&
		unclean=$(git rev-parse --short unclean) &&

		git worktree remove --force --delete-merged origin/next >actual 2>&1 &&

		cat >expect <<-EOF &&
		Removed worktree ${SQ}$unclean_wt${SQ}.
		Deleted branch unclean (was $unclean).
		EOF
		test_cmp expect actual &&
		test_path_is_missing ../unclean-wt &&
		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success 'worktree remove --force --delete-merged removes a worktree in the middle of a cherry-pick' '
	test_when_finished "rm -rf picking-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch picking &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add ../picking-wt picking &&
		test_must_fail git -C ../picking-wt cherry-pick HEAD &&

		git worktree remove --force --delete-merged origin/next &&

		test_path_is_missing ../picking-wt &&
		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged removes a locked worktree with --force twice' '
	test_when_finished "rm -rf locked-wt" &&
	setup_repo_for_delete_merged &&
	create_merged_branch locked &&
	(
		cd repo &&
		git checkout --detach &&
		git worktree add --lock ../locked-wt locked &&
		locked_wt=$(git -C ../locked-wt rev-parse --show-toplevel) &&
		locked=$(git rev-parse --short locked) &&

		git worktree remove --force --delete-merged origin/next >actual 2>&1 &&

		echo "Skipping ${SQ}locked${SQ} (worktree ${SQ}$locked_wt${SQ} is locked)" >expect &&
		test_cmp expect actual &&
		test_path_is_dir ../locked-wt &&

		git worktree remove --force --force --delete-merged origin/next >actual 2>&1 &&

		cat >expect <<-EOF &&
		Removed worktree ${SQ}$locked_wt${SQ}.
		Deleted branch locked (was $locked).
		EOF
		test_cmp expect actual &&
		test_path_is_missing ../locked-wt &&
		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success 'worktree remove --delete-merged does not take a worktree' '
	test_expect_code 129 git -C forked worktree remove --delete-merged origin wt
'

test_expect_success "branch -d still deletes a deleteMerged=false branch" '
	setup_repo_for_delete_merged &&
	create_merged_branch kept &&
	(
		cd repo &&
		git config branch.kept.deleteMerged false &&
		git checkout --detach &&

		git branch -d kept &&

		check_branches <<-\EOF
		main
		EOF
	)
'

test_expect_success '--dry-run with -d and -D deletes nothing' '
	setup_repo_for_delete_merged &&
	create_merged_branch merged &&
	(
		cd repo &&
		git checkout -b unmerged --track origin/next &&
		git commit --allow-empty -m "unmerged work" &&
		merged=$(git rev-parse --short merged) &&
		unmerged=$(git rev-parse --short unmerged) &&
		next=$(git rev-parse --short origin/next) &&

		test_must_fail git branch -d --dry-run unmerged 2>err &&
		test_grep "cannot delete branch .unmerged. used by worktree" err &&
		git checkout --detach &&

		test_must_fail git branch -d --dry-run unmerged 2>err &&
		test_grep "not fully merged" err &&

		git branch -D --dry-run unmerged >actual &&
		echo "Would delete branch unmerged (was $unmerged)." >expect &&
		test_cmp expect actual &&

		git branch -d --dry-run merged >actual &&
		echo "Would delete branch merged (was $merged)." >expect &&
		test_cmp expect actual &&

		git branch -d -r --dry-run origin/next >actual &&
		echo "Would delete remote-tracking branch origin/next (was $next)." >expect &&
		test_cmp expect actual &&
		git rev-parse --verify refs/remotes/origin/next &&

		check_branches <<-\EOF
		main
		merged
		unmerged
		EOF
	)
'

test_expect_success '--dry-run is not supported when not deleting branches' '
	(
		cd forked &&
		test_must_fail git branch --dry-run new-branch 2>err &&
		test_grep "not supported for branch creation" err &&
		test_must_fail git branch --dry-run -m new-name 2>err &&
		test_grep "not supported for branch renaming" err &&
		test_must_fail git branch --dry-run -c new-copy 2>err &&
		test_grep "not supported for branch copying" err &&
		test_must_fail git branch --dry-run 2>err &&
		test_grep "not supported for this operation" err
	)
'

test_expect_success '--delete-integrated cannot be combined with --delete-merged' '
	test_must_fail git -C forked branch --delete-merged origin/next \
		--delete-integrated origin/next 2>err &&
	test_grep "cannot be used together" err
'

test_done
