#!/bin/sh

test_description='git objects verify'

. ./test-lib.sh

test_expect_success 'positional parameters cause an error' '
	test_expect_code 129 git objects verify foobar 2>err &&
	test_grep "does not accept positional parameters" err
'

test_expect_success 'verify in empty repository' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects verify
'

test_expect_success 'verify with objects' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_commit -C repo A &&
	git -C repo objects verify
'

test_expect_success 'verify shows progress by default' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_commit -C repo A &&
	git -C repo objects verify 2>err &&
	test_grep "100%.*done" err
'

test_expect_success 'verify --no-progress disables progress' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_commit -C repo A &&
	git -C repo objects optimize &&
	test_commit -C repo B &&
	git -C repo objects verify --no-progress 2>err &&
	test_must_be_empty err
'

test_expect_success 'verify --progress overrides --no-progress' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_commit -C repo A &&
	git -C repo objects verify --no-progress --progress 2>err &&
	test_grep "100%.*done" err
'

test_expect_success 'setup repo with malformed commit' '
	git init malformed-commit &&
	(
		cd malformed-commit &&
		test_commit A &&
		cat >malformed-commit <<-EOF &&
		tree $(git rev-parse "HEAD^{tree}")
		committer $GIT_COMMITTER_NAME <$GIT_COMMITTER_EMAIL> 1234567890 +0000

		This commit is missing its author.
		EOF
		git hash-object -t commit -w --literally malformed-commit >oid
	)
'

test_expect_success 'verify detects malformed object' '
	test_must_fail git -C malformed-commit objects verify 2>err &&
	test_grep "object $(cat malformed-commit/oid): missingAuthor" err
'

test_expect_success 'verify honors fsck.<msg-id>' '
	git -C malformed-commit -c fsck.missingAuthor=ignore objects verify --no-progress 2>err &&
	test_must_be_empty err &&
	git -C malformed-commit -c fsck.missingAuthor=warn objects verify 2>err &&
	test_grep "warning: object $(cat malformed-commit/oid): missingAuthor" err
'

test_expect_success 'verify honors fsck.skipList' '
	git -C malformed-commit -c fsck.skipList=oid objects verify --no-progress 2>err &&
	test_must_be_empty err
'

test_expect_success 'verify --strict treats warnings as errors' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_commit -C repo A &&
	git -C repo cat-file commit HEAD >commit &&
	printf "NUL byte: \0\n" >>commit &&
	oid=$(git -C repo hash-object -t commit -w --literally ../commit) &&

	git -C repo objects verify --no-progress 2>err &&
	test_grep "warning: object $oid: nulInCommit" err &&
	test_must_fail git -C repo objects verify --no-progress --strict 2>err &&
	test_grep "error: object $oid: nulInCommit" err
'

test_expect_success 'verify detects malformed .gitmodules' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	cat >repo/.gitmodules <<-\EOF &&
	[submodule "../../escape"]
		path = submodule
		url = https://example.com/submodule.git
	EOF
	git -C repo add .gitmodules &&
	git -C repo commit -m "add malformed .gitmodules" &&

	test_must_fail git -C repo objects verify 2>err &&
	test_grep "gitmodulesName" err
'

test_expect_success 'verify does not check object connectivity' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_commit -C repo A &&
	missing=$(echo missing | git -C repo hash-object --stdin) &&
	cat >disconnected-commit <<-EOF &&
	tree $missing
	author $GIT_AUTHOR_NAME <$GIT_AUTHOR_EMAIL> 1234567890 +0000
	committer $GIT_COMMITTER_NAME <$GIT_COMMITTER_EMAIL> 1234567890 +0000

	This commit refers to a tree that does not exist.
	EOF
	commit=$(git -C repo hash-object -t commit -w ../disconnected-commit) &&
	git -C repo update-ref refs/heads/disconnected "$commit" &&
	test_must_fail git -C repo fsck &&
	git -C repo objects verify
'

test_expect_success 'verify does not lazy-fetch missing promisor objects' '
	test_when_finished "rm -rf server client" &&
	git init server &&
	git -C server config set uploadpack.allowFilter true &&
	cat >server/.gitmodules <<-\EOF &&
	[submodule "sub"]
		path = sub
		url = https://example.com/sub.git
	EOF
	git -C server add .gitmodules &&
	git -C server commit -m "add .gitmodules" &&

	git clone --filter=blob:none --no-checkout --no-local ./server client &&
	git -C client rev-list --objects --missing=print HEAD >expect &&
	test_grep "^?" expect &&
	git -C client objects verify &&
	git -C client rev-list --objects --missing=print HEAD >actual &&
	test_cmp expect actual
'

test_done
