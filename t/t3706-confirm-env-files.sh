#!/bin/sh

test_description='confirmation before staging or committing environment files'

. ./test-lib.sh

GIT_TERMINAL_PROMPT=0
export GIT_TERMINAL_PROMPT

approve () {
	git -c core.confirmEnvFiles=false "$@"
}

test_expect_success 'bulk add lists matching basenames and preserves the existing index' '
	test_commit base &&
	mkdir -p files/sub files/.env.dir &&
	echo public >files/ok &&
	echo private-value >files/.env &&
	>files/sub/.ENV.local &&
	>files/app.env &&
	>files/.env.example &&
	>files/.env.dir/ordinary &&
	>files/environment &&
	>keep &&
	git add keep &&
	git ls-files --stage >before &&
	test_must_fail git add -A files 2>err &&
	for path in files/.env files/sub/.ENV.local files/app.env files/.env.example
	do
		test_grep -F "$path" err || return 1
	done &&
	test_grep ! -E "private-value|environment$|ordinary|files/ok" err &&
	git ls-files --stage >after &&
	test_cmp before after &&
	test_path_is_missing .git/index.lock
'

test_expect_success 'dry run, ignored paths and intent-to-add' '
	git add -n files &&
	git add files/ok files/environment files/.env.dir &&
	echo ignored.env >.gitignore &&
	>ignored.env &&
	test_must_fail git add -- ignored.env 2>err &&
	test_grep ! "Stage these files" err &&
	test_must_fail git add -f ignored.env 2>err &&
	test_grep ignored.env err &&
	git add -N files/.env &&
	git diff --cached --exit-code -- files/.env &&
	test_must_fail git add -u -- files/.env
'

test_expect_success 'NUL pathspecs on stdin, exclusions and escaped names' '
	name="files/line${LF}break.env" &&
	>"$name" &&
	printf "%s\0" "$name" >paths &&
	test_must_fail git add --pathspec-from-file=- --pathspec-file-nul <paths 2>err &&
	test_grep -F "\"files/line\\nbreak.env\"" err &&
	test_must_fail git add files/ ":(exclude,glob)**/*.env" 2>err &&
	test_grep ! "break" err &&
	test_grep "files/.env.example" err
'

test_expect_success 'initial commit examines a staged tree regardless of its origin' '
	git init root &&
	(
		cd root &&
		echo private-value >.env &&
		approve update-index --add .env &&
		test_must_fail git commit --no-verify -m root 2>err &&
		test_grep "Are you sure you want to commit" err &&
		test_grep ! private-value err &&
		test_must_fail git rev-parse --verify HEAD &&
		tree=$(git write-tree) &&
		test_must_fail git commit-tree -m root "$tree" &&
		approve commit -m root &&
		git add .env &&
		test_must_fail git commit --amend --no-edit
	)
'

test_expect_success 'unchanged, deleted, excluded, and implicitly staged files' '
	(
		cd root &&
		test_commit public &&
		echo changed >.env &&
		echo changed >public.t &&
		head=$(git rev-parse HEAD) &&
		git ls-files -s >before &&
		test_must_fail git commit -am changed &&
		test "$head" = "$(git rev-parse HEAD)" &&
		git ls-files -s >after &&
		test_cmp before after &&
		test_must_fail git commit -m partial -- .env &&
		approve add .env &&
		git commit -m public -- public.t &&
		test "$(git show HEAD:.env)" = private-value &&
		test "$(git show :.env)" = changed &&
		git rm -f .env &&
		git commit -m removal
	)
'

test_expect_success 'commit checks a tree loaded directly into the index' '
	git init plumbing &&
	(
		cd plumbing &&
		test_commit base &&
		blob=$(git hash-object -w base.t) &&
		tree=$(printf "100644 blob %s\t.env\n" "$blob" | git mktree) &&
		git read-tree "$tree" &&
		test_must_fail git commit -m imported 2>err &&
		test_grep "Are you sure you want to commit" err &&
		test_must_fail git rev-parse --verify HEAD:.env &&
		test_must_fail git commit-tree -p HEAD -m imported "$tree" &&
		git commit-tree -p HEAD -m identical HEAD^{tree}
	)
'

test_expect_success 'a pre-commit hook changing the proposed tree is covered' '
	git init hook-repo &&
	(
		cd hook-repo &&
		test_commit public &&
		echo changed >>public.t &&
		git add public.t &&
		write_script .git/hooks/pre-commit <<-\EOF &&
		echo from-hook >hook.env &&
		git -c core.confirmEnvFiles=false add hook.env
		EOF
		test_must_fail git commit -m hook 2>err &&
		test_grep hook.env err &&
		test_must_fail git rev-parse --verify HEAD:hook.env
	)
'

test_expect_success 'update-index, indexed patch, and rename ask before staging' '
	(
		cd root &&
		echo new >config.env &&
		test_must_fail git update-index --add config.env &&
		oid=$(git hash-object -w config.env) &&
		test_must_fail git update-index --add --cacheinfo "100644,$oid,config.env" &&
		test_must_fail git mv public.t moved.env &&
		test_path_is_file public.t &&
		test_path_is_missing moved.env &&
		approve add config.env &&
		git diff --cached -- config.env >delta &&
		git reset HEAD -- config.env &&
		rm config.env &&
		test_must_fail git apply --cached delta &&
		test_must_fail git apply --index delta &&
		test_path_is_missing config.env &&
		test_must_fail git rev-parse --verify :config.env
	)
'

test_expect_success 'interactive, patch and edited-patch add guard the selection' '
	(
		cd root &&
		echo value >interactive.env &&
		printf "a\n1\n\nq\n" >commands &&
		test_must_fail git add -i interactive.env <commands 2>err &&
		test_grep interactive.env err &&
		approve add interactive.env &&
		approve commit -m seed -- interactive.env &&
		echo change >interactive.env &&
		oid=$(git rev-parse :interactive.env) &&
		echo n | git add -p interactive.env &&
		echo y >yes &&
		test_must_fail git add -p interactive.env <yes 2>err &&
		test_grep "Stage these files" err &&
		test_must_fail env GIT_EDITOR=: git add -e interactive.env &&
		test "$oid" = "$(git rev-parse :interactive.env)"
	)
'

test_expect_success 'alternate index and stdin cannot implicitly approve' '
	(
		cd root &&
		GIT_INDEX_FILE="$PWD/alternate" &&
		export GIT_INDEX_FILE &&
		echo yes >yes &&
		test_must_fail git add interactive.env <yes &&
		test_path_is_missing alternate &&
		approve add interactive.env &&
		test_must_fail git commit -m alternate &&
		test_path_is_missing alternate.lock
	)
'

test_expect_success 'alias, mode change, renormalization, and partial commit preview' '
	git init modes &&
	(
		cd modes &&
		echo val >.env &&
		test_must_fail git stage . &&
		approve add .env &&
		approve commit -m initial &&
		test_must_fail git add --chmod=+x -- .env &&
		git diff --cached --exit-code &&
		echo "*.env text" >.gitattributes &&
		printf "updated\r\n" >.env &&
		test_must_fail git add --renormalize . &&
		echo y >answer &&
		git commit --dry-run -p -m preview .env <answer &&
		test_must_fail git commit -p -m selected .env <answer 2>err &&
		test_grep "Are you sure you want to commit" err &&
		test_grep ! "Stage these files" err &&
		git diff --cached --exit-code
	)
'

test_expect_success 'conflict resolution needs approval before replacing unmerged stages' '
	git init conflict &&
	(
		cd conflict &&
		echo base >.env &&
		approve add .env &&
		approve commit -m base &&
		git checkout -b topic &&
		echo theirs >.env &&
		approve commit -am theirs &&
		git checkout - &&
		echo ours >.env &&
		approve commit -am ours &&
		test_must_fail git merge topic &&
		git ls-files -u >before &&
		echo resolved >.env &&
		test_must_fail git add --resolved &&
		git ls-files -u >after &&
		test_cmp before after &&
		approve add --resolved &&
		test_must_fail git commit -m resolution
	)
'

test_lazy_prereq EXPECT_TTY '
	command -v expect &&
	expect -c "spawn sh -c {test -r /dev/tty && exec </dev/tty}; expect eof; exit [lindex [wait] 3]"
'

test_expect_success EXPECT_TTY 'only explicit affirmative terminal responses approve' '
	write_script answer "$(command -v expect)" <<-\EOF &&
	set timeout 10
	set env(GIT_TERMINAL_PROMPT) 1
	set response [lindex $argv 0]
	spawn -noecho git {*}[lrange $argv 1 end]
	expect {
		-ex {[y/N] } {
			if {$response eq "EOF"} {
				send -- "\004"
			} else {
				send -- "$response\r"
			}
		}
		timeout { exit 124 }
		eof { exit 125 }
	}
	expect eof
	exit [lindex [wait] 3]
	EOF
	git init tty &&
	(
		cd tty &&
		>.env &&
		for reply in "" n nope EOF
		do
			test_expect_code 128 ../answer "$reply" add .env || return 1
		done &&
		test_must_fail git rev-parse --verify :.env &&
		../answer YES add .env &&
		test_expect_code 128 ../answer n commit -m tty &&
		test_must_fail git rev-parse --verify HEAD &&
		../answer y commit -m tty &&
		git rev-parse --verify HEAD:.env
	)
'

test_done
