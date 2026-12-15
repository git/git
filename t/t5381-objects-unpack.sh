#!/bin/sh

test_description='git objects unpack'

. ./test-lib.sh

list_all_objects () {
	git -C "$1" cat-file --batch-all-objects --batch-check="%(objectname)"
}

test_expect_success 'setup' '
	git init src &&
	(
		cd src &&

		test_seq 1 1000 >file &&
		git add file &&
		git commit -m base &&
		git tag base &&

		echo 1001 >>file &&
		git add file &&
		git commit -m tip &&
		git tag tip &&

		git rev-list --objects --no-object-names base >objects.raw &&
		sort <objects.raw >../base.objects &&
		git rev-list --objects --no-object-names tip >objects.raw &&
		sort <objects.raw >../tip.objects &&

		git objects pack >../base.pack <<-\EOF &&
		base
		EOF

		git objects pack >../tip.pack <<-\EOF &&
		tip
		EOF

		git objects pack >../incomplete.pack <<-\EOF &&
		tip
		^base
		EOF

		# Generate a thin pack. Note that we have to disable the use of
		# bitmaps, as the bitmap walk never generates thin packs.
		git -c pack.useBitmaps=false objects pack --thin >../thin.pack <<-\EOF &&
		tip
		^base
		EOF
		test_must_fail git index-pack --stdin <../thin.pack &&

		tree=$(git rev-parse "tip^{tree}") &&
		cat >malformed-commit <<-EOF &&
		tree $tree

		This commit is missing its author and committer.
		EOF
		malformed=$(git hash-object -t commit -w --literally malformed-commit) &&
		echo "$malformed" >../malformed.oid &&
		git objects pack --progress=none >../malformed.pack <<-EOF
		$malformed
		EOF
	)
'

test_expect_success 'positional parameters cause an error' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_expect_code 129 git -C repo objects unpack tip.pack 2>err <tip.pack &&
	test_grep "does not accept positional parameters" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack with empty input fails' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_must_fail git -C repo objects unpack </dev/null 2>err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack with garbage input fails' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	echo "this is not a packfile" >garbage.pack &&
	test_must_fail git -C repo objects unpack <garbage.pack 2>err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack with truncated pack fails' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_copy_bytes $(($(test_file_size tip.pack) / 2)) <tip.pack >repo/truncated.pack &&
	test_must_fail git -C repo objects unpack <repo/truncated.pack 2>err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack into empty repository' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects unpack <tip.pack &&
	list_all_objects repo >actual &&
	test_cmp tip.objects actual &&
	git -C src cat-file blob tip:file >expect &&
	git -C repo cat-file blob "$(git -C src rev-parse tip:file)" >actual &&
	test_cmp expect actual
'

test_expect_success 'unpack adds to already-existing objects' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects unpack <base.pack &&
	list_all_objects repo >actual &&
	test_cmp base.objects actual &&
	git -C repo objects unpack <tip.pack &&
	list_all_objects repo >actual &&
	test_cmp tip.objects actual
'

test_expect_success 'unpack of already-existing objects' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects unpack <tip.pack &&
	git -C repo objects unpack <tip.pack &&
	list_all_objects repo >actual &&
	test_cmp tip.objects actual
'

test_expect_success 'unpack completes thin pack' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects unpack <base.pack &&
	git -C repo objects unpack <thin.pack &&
	list_all_objects repo >actual &&
	test_cmp tip.objects actual &&
	git -C src cat-file blob tip:file >expect &&
	git -C repo cat-file blob "$(git -C src rev-parse tip:file)" >actual &&
	test_cmp expect actual
'

test_expect_success 'unpack of thin pack with missing base fails' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_must_fail git -C repo objects unpack <thin.pack 2>err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack accepts malformed objects by default' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects unpack <malformed.pack &&
	git -C repo cat-file -e "$(cat malformed.oid)"
'

test_expect_success 'unpack --verify rejects malformed objects' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_must_fail git -C repo objects unpack --verify <malformed.pack 2>err &&
	test_grep "missingAuthor" err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack --verify accepts well-formed objects' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects unpack --verify <tip.pack &&
	list_all_objects repo >actual &&
	test_cmp tip.objects actual
'

test_expect_success 'unpack --verify rejects objects with missing links' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_must_fail git -C repo objects unpack --verify <incomplete.pack 2>err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack --dry-run does not write objects' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	list_all_objects repo >objects.before &&
	git -C repo objects unpack --dry-run <tip.pack &&
	list_all_objects repo >objects.after &&
	test_cmp objects.before objects.after
'

test_expect_success 'unpack --dry-run does not change already-existing objects' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	git -C repo objects unpack <base.pack &&
	list_all_objects repo >objects.before &&
	git -C repo objects unpack --dry-run <thin.pack &&
	list_all_objects repo >objects.after &&
	test_cmp objects.before objects.after
'

test_expect_success 'unpack --dry-run with truncated pack fails' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	test_copy_bytes $(($(test_file_size tip.pack) / 2)) <tip.pack >repo/truncated.pack &&
	test_must_fail git -C repo objects unpack --dry-run <repo/truncated.pack 2>err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack --max-input-size rejects packs exceeding the limit' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	size=$(test_file_size tip.pack) &&
	test_must_fail git -C repo objects unpack --max-input-size=$((size - 1)) <tip.pack 2>err &&
	test_grep "pack exceeds maximum allowed size" err &&
	test_grep "could not unpack objects" err &&
	list_all_objects repo >actual &&
	test_must_be_empty actual
'

test_expect_success 'unpack --max-input-size accepts packs within the limit' '
	test_when_finished "rm -rf repo" &&
	git init repo &&
	size=$(test_file_size tip.pack) &&
	git -C repo objects unpack --max-input-size=$size <tip.pack &&
	list_all_objects repo >actual &&
	test_cmp tip.objects actual
'

test_done
