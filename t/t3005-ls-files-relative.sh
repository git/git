#!/bin/sh

test_description='ls-files tests with relative paths

This test runs git ls-files with various relative path arguments.
'

. ./test-lib.sh

test_expect_success 'prepare' '
	: >never-mind-me &&
	git add never-mind-me &&
	mkdir top &&
	(
		cd top &&
		mkdir sub &&
		x="x xa xbc xdef xghij xklmno" &&
		y=$(echo "$x" | tr x y) &&
		touch $x &&
		touch $y &&
		cd sub &&
		git add ../x*
	)
'

test_expect_success 'ls-files with mixed levels' '
	(
		cd top/sub &&
		cat >expect <<-EOF &&
		../../never-mind-me
		../x
		EOF
		git ls-files $(cat expect) >actual &&
		test_cmp expect actual
	)
'

test_expect_success 'ls-files -c' '
	(
		cd top/sub &&
		printf "error: pathspec $SQ%s$SQ did not match any file(s) known to git\n" ../y* >expect.err &&
		echo "Did you forget to ${SQ}git add${SQ}?" >>expect.err &&
		ls ../x* >expect.out &&
		test_must_fail git ls-files -c --error-unmatch ../[xy]* >actual.out 2>actual.err &&
		test_cmp expect.out actual.out &&
		test_cmp expect.err actual.err
	)
'

test_expect_success 'ls-files -o' '
	(
		cd top/sub &&
		printf "error: pathspec $SQ%s$SQ did not match any file(s) known to git\n" ../x* >expect.err &&
		echo "Did you forget to ${SQ}git add${SQ}?" >>expect.err &&
		ls ../y* >expect.out &&
		test_must_fail git ls-files -o --error-unmatch ../[xy]* >actual.out 2>actual.err &&
		test_cmp expect.out actual.out &&
		test_cmp expect.err actual.err
	)
'

test_expect_success 'read pathspecs relative to the current directory' '
	printf "%s\n" ../x ../xa >top/sub/list &&
	git -C top/sub ls-files -- ../x ../xa >expect &&
	git -C top/sub ls-files --pathspec-from-file=list >actual &&
	test_cmp expect actual
'

test_expect_success 'empty pathspec file keeps the current directory prefix' '
	git -C top ls-files >expect &&
	git -C top ls-files --pathspec-from-file=- </dev/null >actual &&
	test_cmp expect actual
'

test_expect_success 'read a NUL-delimited list outside the work tree' '
	printf "%s\0" y ya >list &&
	printf "%s\n" y ya >expect &&
	git --git-dir=.git --work-tree=top ls-files --others \
		--pathspec-from-file=list --pathspec-file-nul >actual &&
	test_cmp expect actual
'

test_expect_success 'reject conflicting pathspec options' '
	test_must_fail git ls-files --pathspec-from-file=- -- top/x </dev/null 2>err &&
	test_grep "and pathspec arguments cannot be used together" err &&
	test_must_fail git ls-files --pathspec-file-nul 2>err &&
	test_grep "requires .*--pathspec-from-file" err
'

test_done
