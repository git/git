#!/bin/sh

test_description='worktree protection without the XFile engine'

. ./test-lib.sh

test_expect_success 'no registry leaves ordinary paths alone' '
	test_commit base &&
	echo ordinary >model &&
	git add model &&
	git ls-files --error-unmatch model &&
	git reset -- model &&
	echo sensitive >model
'

test_expect_success 'manual registration is local to this worktree' '
	echo model >.git/xfile-protected &&
	git worktree add --detach other &&
	echo second >other/model &&
	git -C other add model &&
	git -C other ls-files --error-unmatch model &&
	test_must_fail git add -f model &&
	git worktree remove -f other
'

test_expect_success 'forced and alternate-index staging leave no object' '
	oid=$(git hash-object model) &&
	test_must_fail git add -A &&
	test_must_fail git update-index --add model &&
	test_must_fail env GIT_INDEX_FILE="$PWD/alternate" git add -f model &&
	test_path_is_missing alternate &&
	test_must_fail git ls-files --error-unmatch model &&
	test_must_fail git cat-file -e "$oid"
'

test_expect_success 'directory, ancestor, case and component boundaries' '
	mkdir -p drawings/part &&
	echo contents >drawings/part/shape &&
	echo Drawings >.git/xfile-protected &&
	test_must_fail git add -f drawings/part/shape &&
	echo drawings/part/shape >.git/xfile-protected &&
	echo retain >aaa &&
	echo ordinary >drawings-old &&
	git add drawings-old &&
	for mode in -ndx -fdx -idx
	do
		test_must_fail git clean "$mode" </dev/null >out 2>err &&
		test_grep XFile-protected err &&
		test_path_is_file aaa &&
		test_path_is_file drawings/part/shape || return 1
	done
'

test_expect_success 'malformed registry blocks clean and staging' '
	for bad in "../model" "a//b" "/absolute" ".git/index" ""
	do
		printf "%s\n" "$bad" >.git/xfile-protected &&
		test_must_fail git add -f model &&
		test_must_fail git clean -fdx &&
		test_path_is_file model || return 1
	done
'

test_expect_success PERL,!MINGW 'clean rechecks the entire selection after user input' '
	test_create_repo paused &&
	(
		cd paused &&
		mkdir sub &&
		echo keep >sub/aaa &&
		echo private >sub/z &&
		test_expect_code 128 "$PERL_PATH" \
			"$TEST_DIRECTORY/../xfile/tests/clean-prompt.perl" 2>err &&
		test_grep "XFile-protected path: sub/z" err &&
		test_path_is_file sub/aaa &&
		test_path_is_file sub/z
	)
'

test_done
