#!/bin/sh

test_description='git rebase --whitespace=fix

This test runs git rebase --whitespace=fix and make sure that it works.
'

. ./test-lib.sh

# prepare initial revision of "file" with a blank line at the end
cat >file <<EOF
a
b
c

EOF

# expected contents in "file" after rebase
cat >expect-first <<EOF
a
b
c
EOF

# prepare second revision of "file"
cat >second <<EOF
a
b
c

d
e
f




EOF

# expected contents in second revision after rebase
cat >expect-second <<EOF
a
b
c

d
e
f
EOF

test_expect_success 'blank line at end of file; extend at end of file' '
	git commit --allow-empty -m "Initial empty commit" &&
	git add file && git commit -m first &&
	mv second file &&
	git add file && git commit -m second &&
	git rebase --whitespace=fix HEAD^^ &&
	git diff --exit-code HEAD^:file expect-first &&
	test_cmp expect-second file
'

# prepare third revision of "file"
sed -e's/Z//' >third <<EOF
a
b
c

d
e
f
    Z
 Z
h
i
j
k
l
EOF

sed -e's/ //g' <third >expect-third

test_expect_success 'two blanks line at end of file; extend at end of file' '
	cp third file && git add file && git commit -m third &&
	git rebase --whitespace=fix HEAD^^ &&
	git diff --exit-code HEAD^:file expect-second &&
	test_cmp expect-third file
'

test_expect_success 'same, but do not remove trailing spaces' '
	git config core.whitespace "-blank-at-eol" &&
	git reset --hard HEAD^ &&
	cp third file && git add file && git commit -m third &&
	git rebase --whitespace=fix HEAD^^ &&
	git diff --exit-code HEAD^:file expect-second &&
	test_cmp file third
'

test_expect_success 'interactive rebase fixes whitespace' '
	git config core.whitespace blank-at-eol &&
	git checkout -b interactive-whitespace HEAD^ &&
	test_write_lines "clean" >file &&
	git commit -am clean &&
	test_write_lines "trailing " >>file &&
	git commit -am "add whitespace errors" &&
	write_script sequence-editor <<-\EOF &&
	sed -e "s/^pick/pick/" "$1" >"$1.tmp" &&
	mv "$1.tmp" "$1"
	EOF
	GIT_SEQUENCE_EDITOR=./sequence-editor git rebase -i --whitespace=fix HEAD^^ &&
	test_write_lines clean "trailing" >expect &&
	test_cmp expect file
'

test_expect_success 'interactive rebase fixes whitespace in upstream context' '
	test_create_repo context &&
	(
		cd context &&
		test_write_lines one "two " three >file &&
		git add file && git commit -m base &&
		git checkout -b topic &&
		test_write_lines one two THREE >file &&
		git commit -am topic &&
		git checkout -b upstream HEAD^ &&
		test_write_lines one two three >file &&
		git commit -am whitespace &&
		git checkout topic &&
		write_script sequence-editor <<-\EOF &&
		sed -e "s/^pick/pick/" "$1" >"$1.tmp" &&
		mv "$1.tmp" "$1"
		EOF
		GIT_SEQUENCE_EDITOR=./sequence-editor \
			git rebase -i --whitespace=fix upstream &&
		test_write_lines one two THREE >expect &&
		test_cmp expect file
	)
'

test_expect_success 'interactive rebase preserves other whitespace changes' '
	test_create_repo preserve &&
	(
		cd preserve &&
		git config core.whitespace blank-at-eol &&
		test_write_lines one "two " three >file &&
		git add file && git commit -m base &&
		git checkout -b topic &&
		printf " one\ntwo \nthree \n" >file &&
		git commit -am topic &&
		git checkout -b upstream HEAD^ &&
		printf "one\ntwo\nthree\n" >file &&
		git commit -am whitespace &&
		git checkout topic &&
		write_script sequence-editor <<-\EOF &&
		sed -e "s/^pick/pick/" "$1" >"$1.tmp" &&
		mv "$1.tmp" "$1"
		EOF
		GIT_SEQUENCE_EDITOR=./sequence-editor \
			git rebase -i --whitespace=fix upstream &&
		printf " one\ntwo\nthree\n" >expect &&
		test_cmp expect file
	)
'

test_expect_success 'interactive rebase rejects unsupported whitespace actions' '
	test_create_repo unsupported &&
	(
		cd unsupported &&
		test_write_lines base >file &&
		git add file && git commit -m base &&
		test_write_lines change >>file &&
		git commit -am change &&
		test_must_fail env GIT_SEQUENCE_EDITOR=: \
			git rebase -i --whitespace=warn HEAD^
	)
'

test_expect_success 'interactive rebase fixes blank-at-eof' '
	test_create_repo eof &&
	(
		cd eof &&
		test_write_lines one >file &&
		git add file && git commit -m base &&
		test_write_lines one two >file &&
		printf "\n\n" >>file &&
		git commit -am whitespace &&
		write_script sequence-editor <<-\EOF &&
		sed -e "s/^pick/pick/" "$1" >"$1.tmp" &&
		mv "$1.tmp" "$1"
		EOF
		GIT_SEQUENCE_EDITOR=./sequence-editor \
			git rebase -i --whitespace=fix HEAD^ &&
		test_write_lines one two >expect &&
		test_cmp expect file
	)
'

test_expect_success 'interactive rebase handles upstream blank-at-eof fixes' '
	test_create_repo eof-context &&
	(
		cd eof-context &&
		test_write_lines one >file &&
		printf "\n\n" >>file &&
		git add file && git commit -m base &&
		git checkout -b topic &&
		test_write_lines one two >file &&
		printf "\n\n" >>file &&
		git commit -am topic &&
		git checkout -b upstream HEAD^ &&
		test_write_lines one >file &&
		git commit -am whitespace &&
		git checkout topic &&
		write_script sequence-editor <<-\EOF &&
		sed -e "s/^pick/pick/" "$1" >"$1.tmp" &&
		mv "$1.tmp" "$1"
		EOF
		GIT_SEQUENCE_EDITOR=./sequence-editor \
			git rebase -i --whitespace=fix upstream &&
		test_write_lines one two >expect &&
		test_cmp expect file
	)
'

test_expect_success 'interactive rebase honors path whitespace rules' '
	test_create_repo attr &&
	(
		cd attr &&
		echo "file whitespace=-blank-at-eol" >.gitattributes &&
		test_write_lines one >file &&
		git add .gitattributes file && git commit -m base &&
		printf "one \n" >file &&
		git commit -am whitespace &&
		write_script sequence-editor <<-\EOF &&
		sed -e "s/^pick/pick/" "$1" >"$1.tmp" &&
		mv "$1.tmp" "$1"
		EOF
		GIT_SEQUENCE_EDITOR=./sequence-editor \
			git rebase -i --whitespace=fix HEAD^ &&
		printf "one \n" >expect &&
		test_cmp expect file
	)
'

test_expect_success 'interactive rebase fixes whitespace in added files' '
	test_create_repo added &&
	(
		cd added &&
		test_write_lines base >file &&
		git add file && git commit -m base &&
		printf "new file with whitespace \n" >new-file &&
		git add new-file && git commit -m add &&
		write_script sequence-editor <<-\EOF &&
		sed -e "s/^pick/pick/" "$1" >"$1.tmp" &&
		mv "$1.tmp" "$1"
		EOF
		GIT_SEQUENCE_EDITOR=./sequence-editor \
			git rebase -i --whitespace=fix HEAD^ &&
		printf "new file with whitespace\n" >expect &&
		test_cmp expect new-file
	)
'

test_expect_success 'interactive rebase preserves binary files' '
	test_create_repo binary &&
	(
		cd binary &&
		test_write_lines base >file &&
		git add file && git commit -m base &&
		printf "a\\0b \\n" >binary-file &&
		cp binary-file expect &&
		git add binary-file && git commit -m binary &&
		GIT_SEQUENCE_EDITOR=: git rebase -i --whitespace=fix HEAD^ &&
		git show HEAD:binary-file >actual &&
		test_cmp expect actual &&
		test_cmp expect binary-file
	)
'

sed -e's/Z//' >beginning <<EOF
a
		    Z
       Z
EOF

cat >expect-beginning <<EOF
a


1
2
3
4
5
EOF

test_expect_success 'at beginning of file' '
	git config core.whitespace "blank-at-eol" &&
	cp beginning file &&
	git commit -m beginning file &&
	test_write_lines 1 2 3 4 5 >>file &&
	git commit -m more file &&
	git rebase --whitespace=fix HEAD^^ &&
	test_cmp expect-beginning file
'

test_done
