#!/bin/sh

test_description='git objects pack'

. ./test-lib.sh

packed_objects () {
	git show-index <"$1" >tmp-object-list &&
	cut -d' ' -f2 tmp-object-list | sort &&
	rm tmp-object-list
}

test_expect_success 'setup' '
	test_commit A &&
	test_commit B &&
	test_commit C &&
	git tag -m annotated annotated HEAD
'

test_expect_success 'unknown option on stdin causes an error' '
	test_must_fail git objects pack >/dev/null 2>err <<-\EOF &&
	--frotz
	EOF
	test_grep "bad revision .--frotz." err
'

test_expect_success 'invalid revision causes an error' '
	test_must_fail git objects pack >/dev/null 2>err <<-\EOF &&
	does-not-exist
	EOF
	test_grep "bad revision .does-not-exist." err
'

test_expect_success 'invalid shallow object ID causes an error' '
	test_must_fail git objects pack --shallow-boundary=garbage >/dev/null 2>err </dev/null &&
	test_grep "not an object name: .garbage." err
'

test_expect_success 'pack with wants' '
	git rev-list --objects --no-object-names HEAD >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack >wants.pack <<-\EOF &&
	HEAD
	EOF
	git index-pack wants.pack &&
	packed_objects wants.idx >actual &&
	test_cmp expect actual
'

test_expect_success 'pack with haves' '
	git rev-list --objects --no-object-names HEAD ^HEAD~2 >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack >haves.pack <<-\EOF &&
	HEAD
	^HEAD~2
	EOF
	git index-pack haves.pack &&
	packed_objects haves.idx >actual &&
	test_cmp expect actual
'

test_expect_success 'revisions are accepted in multiple formats' '
	git rev-list --objects --no-object-names HEAD ^HEAD~2 >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack >formats.pack <<-EOF &&
	$(git symbolic-ref HEAD)
	^$(git rev-parse HEAD~2)
	EOF
	git index-pack formats.pack &&
	packed_objects formats.idx >actual &&
	test_cmp expect actual
'

test_expect_success 'shallow boundary limits the object walk' '
	tree=$(git rev-parse "HEAD^{tree}") &&
	{
		git rev-parse HEAD &&
		git rev-list --objects --no-object-names "$tree"
	} | sort >expect &&

	git objects pack --shallow --shallow-boundary=$(git rev-parse HEAD) >shallow.pack <<-\EOF &&
	HEAD
	EOF
	git index-pack shallow.pack &&
	packed_objects shallow.idx >actual &&
	test_cmp expect actual
'

test_expect_success 'thin packs can be generated' '
	git objects pack --thin >thin.pack <<-\EOF &&
	HEAD
	^HEAD~1
	EOF
	git index-pack --fix-thin --stdin <thin.pack
'

test_expect_success '--include-tag packs annotated tags' '
	{
		git rev-parse annotated &&
		git rev-list --objects --no-object-names HEAD
	} | sort >expect &&

	git objects pack --include-tag >tag.pack <<-\EOF &&
	HEAD
	EOF
	git index-pack tag.pack &&
	packed_objects tag.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--filter=blob:none omits blobs' '
	git rev-list --objects --no-object-names --filter=blob:none HEAD >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack --filter=blob:none >filter.pack <<-\EOF &&
	HEAD
	EOF
	git index-pack filter.pack &&
	packed_objects filter.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--filter with abbreviated blob limit is expanded' '
	test_seq 1 400 >large.file &&
	git add large.file &&
	git commit -m "large file" &&

	git rev-list --objects --no-object-names --filter=blob:limit=1k HEAD >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack --filter=blob:limit=1k >limit.pack <<-\EOF &&
	HEAD
	EOF
	git index-pack limit.pack &&
	packed_objects limit.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--no-filter cancels a previously-given filter' '
	git rev-list --objects --no-object-names HEAD >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack --filter=blob:none --no-filter >nofilter.pack <<-\EOF &&
	HEAD
	EOF
	git index-pack nofilter.pack &&
	packed_objects nofilter.idx >actual &&
	test_cmp expect actual
'

test_expect_success 'invalid filter spec causes an error' '
	test_must_fail git objects pack --filter=frotz >/dev/null 2>err </dev/null &&
	test_grep "invalid filter-spec .frotz." err
'

test_expect_success 'progress can be disabled' '
	git objects pack >/dev/null 2>err <<-\EOF &&
	HEAD
	EOF
	test_grep "Enumerating objects" err &&

	git objects pack --progress=none >/dev/null 2>err <<-\EOF &&
	HEAD
	EOF
	test_must_be_empty err
'

test_expect_success '--no-walk packs only the given commit' '
	git rev-parse HEAD >expect &&

	git objects pack --no-walk >no-walk-commit.pack <<-\EOF &&
	HEAD
	EOF
	git index-pack no-walk-commit.pack &&
	packed_objects no-walk-commit.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--no-walk does not peel annotated tags' '
	git rev-parse annotated >expect &&

	git objects pack --no-walk >no-walk-tag.pack <<-\EOF &&
	annotated
	EOF
	git index-pack no-walk-tag.pack &&
	packed_objects no-walk-tag.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--no-walk packs multiple objects' '
	git rev-parse HEAD HEAD~ "HEAD^{tree}" HEAD:A.t >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack --no-walk >no-walk-multiple.pack <<-EOF &&
	HEAD
	$(git rev-parse HEAD~)
	HEAD^{tree}
	HEAD:A.t
	EOF
	git index-pack no-walk-multiple.pack &&
	packed_objects no-walk-multiple.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--no-walk with duplicate objects' '
	git rev-parse HEAD >expect &&

	git objects pack --no-walk >no-walk-duplicate.pack <<-EOF &&
	HEAD
	$(git symbolic-ref HEAD)
	EOF
	git index-pack no-walk-duplicate.pack &&
	packed_objects no-walk-duplicate.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--no-walk with empty input generates an empty pack' '
	git objects pack --no-walk >no-walk-empty.pack </dev/null &&
	git index-pack no-walk-empty.pack &&
	packed_objects no-walk-empty.idx >actual &&
	test_must_be_empty actual
'

test_expect_success '--no-walk with --include-tag' '
	git rev-parse annotated C >expect.raw &&
	sort <expect.raw >expect &&

	git objects pack --no-walk --include-tag >no-walk-include-tag.pack <<-EOF &&
	C
	EOF
	git index-pack no-walk-include-tag.pack &&
	packed_objects no-walk-include-tag.idx >actual &&
	test_cmp expect actual
'

test_expect_success '--no-walk rejects excluded revisions' '
	test_must_fail git objects pack --no-walk >/dev/null 2>err <<-EOF &&
	HEAD
	^HEAD~
	EOF
	test_grep "cannot exclude revision" err
'

test_expect_success '--no-walk with missing object fails' '
	test_must_fail git objects pack --no-walk >/dev/null 2>err <<-EOF &&
	$(test_oid deadbeef)
	EOF
	test_grep "unable to read $(test_oid deadbeef)" err
'

test_done
