#!/bin/sh

test_description='git objects optimize'

. ./test-lib.sh
. "$TEST_DIRECTORY"/lib-terminal.sh

list_all_objects () {
	git -C "$1" cat-file --batch-all-objects --batch-check="%(objectname)"
}

setup_repo () {
	git init --initial-branch=main "$1" &&
	(
		cd "$1" &&

		test_commit reachable-optimized &&
		git checkout -b unreachable &&
		test_commit unreachable-optimized &&
		git checkout main &&
		git objects optimize &&
		git branch -D unreachable &&
		git tag -d unreachable-optimized &&
		git reflog expire --expire=now --all &&

		test_commit reachable-unoptimized &&
		echo unreachable-unoptimized >unreachable &&
		git hash-object -w unreachable
	)
}

test_expect_success 'positional parameters cause an error' '
	test_expect_code 129 git objects optimize foobar 2>err &&
	test_grep "does not accept positional parameters" err
'

test_expect_success 'unknown strategy causes an error' '
	test_expect_code 129 git objects optimize --strategy=frotz 2>err &&
	test_grep "unknown optimization strategy .frotz." err
'

test_expect_success 'optimize in empty repository' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects optimize &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

# Tests do not make any assumptions about how exactly the backend optimizes
# objects. The only thing we can assert is thus that none of the objects are
# lost and that the object database remains intact. The actual maintenance
# strategies are exercised in backend-specific test suites.
for args in \
	"" \
	"--strategy=gc" \
	"--strategy=geometric" \
	"--auto" \
	"--auto --strategy=gc" \
	"--auto --strategy=geometric"
do
	test_expect_success "optimize ${args:+$args }retains all objects" '
		test_when_finished "rm -rf repo" &&
		setup_repo repo &&
		list_all_objects repo >expect &&
		git -C repo objects optimize $args &&
		list_all_objects repo >actual &&
		test_cmp expect actual &&
		git -C repo fsck
	'

	test_expect_success "optimize ${args:+$args }can be run repeatedly" '
		test_when_finished "rm -rf repo" &&
		setup_repo repo &&
		list_all_objects repo >expect &&
		git -C repo objects optimize $args &&
		git -C repo objects optimize $args &&
		list_all_objects repo >actual &&
		test_cmp expect actual &&
		git -C repo fsck
	'
done

setup_unoptimized_repo () {
	test_when_finished rm -rf "$1" &&
	git init "$1" &&
	git -C "$1" config set maintenance.auto false &&
	test_commit -C "$1" A &&
	test_commit -C "$1" B &&
	test_commit -C "$1" C
}

test_expect_success TTY 'optimize shows progress by default' '
	setup_unoptimized_repo repo &&
	test_terminal env GIT_PROGRESS_DELAY=0 \
		git -C repo objects optimize >out 2>err &&
	test_must_be_empty out &&
	test_grep "Enumerating objects" err
'

test_expect_success TTY 'optimize is quiet with --no-progress' '
	setup_unoptimized_repo repo &&
	test_terminal env GIT_PROGRESS_DELAY=0 \
		git -C repo objects optimize --no-progress >out 2>err &&
	test_must_be_empty out &&
	test_must_be_empty err
'

test_done
