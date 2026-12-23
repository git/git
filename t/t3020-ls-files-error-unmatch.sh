#!/bin/sh
#
# Copyright (c) 2006 Carl D. Worth
#

test_description='git ls-files test for --error-unmatch option

This test runs git ls-files --error-unmatch to ensure it correctly
returns an error when a non-existent path is provided on the command
line.
'

. ./test-lib.sh

test_expect_success 'setup' '
	touch foo bar &&
	git update-index --add foo bar &&
	git commit -m "add foo bar"
'

test_expect_success 'git ls-files --error-unmatch should fail with unmatched path.' '
	test_expect_code 1 git ls-files --error-unmatch foo bar-does-not-match 2>err &&
	test_grep -F "advice.lsFilesErrorUnmatch false" err
'

test_expect_success 'git ls-files --error-unmatch should succeed with matched paths.' '
	git ls-files --error-unmatch foo bar
'

test_expect_success 'disabling advice leaves the pathspec error intact' '
	echo "error: pathspec ${SQ}missing${SQ} did not match any tracked files" >expect &&
	test_expect_code 1 git --no-advice ls-files --error-unmatch missing 2>err &&
	test_cmp expect err &&
	test_expect_code 1 git -c advice.lsFilesErrorUnmatch=false \
		ls-files --error-unmatch missing 2>err &&
	test_cmp expect err
'

test_expect_success '--modified and --deleted exclude a clean tracked file' '
	test_expect_code 1 git ls-files --modified --error-unmatch foo 2>err &&
	test_grep "did not match any modified files" err &&
	test_grep "^hint: .*unstaged changes" err &&
	test_expect_code 1 git ls-files --deleted --error-unmatch foo 2>err &&
	test_grep "did not match any deleted files" err &&
	test_grep "^hint: .*deletion" err
'

test_expect_success 'a mixed listing does not assume a single type of file' '
	test_expect_code 1 git ls-files --cached --others --error-unmatch missing 2>err &&
	test_grep "did not match any selected files" err &&
	test_grep "^hint: .*selection options" err
'

test_done
