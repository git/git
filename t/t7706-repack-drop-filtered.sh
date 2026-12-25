#!/bin/sh

test_description='git repack --drop-filtered'

. ./test-lib.sh

# Delete a loose or packed object from "repo".
delete_object () {
	local repo="$1" &&
	local obj="$2" &&
	local path="$repo/.git/objects/$(test_oid_to_path "$obj")" &&
	rm "$path"
}

# Pack the objects into a promisor pack inside "repo". It is a pack
# accompanied by an empty ".promisor" marker file. Objects
# in such a pack are treated as recoverable from the promisor remote.
pack_as_from_promisor () {
	HASH=$(git -C repo pack-objects .git/objects/pack/pack) &&
	>repo/.git/objects/pack/pack-$HASH.promisor &&
	echo $HASH
}

# Write a blob of $1 bytes into "repo", record it as coming from the
# promisor remote, and remove the loose copy so the object is only
# present in the promisor pack.
promisor_blob () {
	test-tool genrandom "$1" "$2" >blob_content &&
	OID=$(git -C repo hash-object -w --stdin <blob_content) &&
	printf "%s\n" "$OID" | pack_as_from_promisor >/dev/null &&
	delete_object repo "$OID" &&
	echo "$OID"
}

# Check option validation before any promisor walk
test_expect_success 'setup plain repo for validation' '
	git init plain &&
	test_commit -C plain initial &&
	git clone --bare plain plain.git &&
	git -C plain.git repack -a -d
'

test_expect_success '--drop-filtered requires --filter' '
	test_must_fail git -C plain.git repack --drop-filtered --dry-run -a 2>err &&
	test_grep "drop-filtered requires --filter" err
'

test_expect_success '--drop-filtered cannot be used with --filter-to' '
	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --filter-to=./filter-out 2>err &&
	test_grep "options .--drop-filtered. and .--filter-to. cannot be used together" err
'

test_expect_success '--dry-run only takes effect with --drop-filtered' '
	test_must_fail git -C plain.git repack --dry-run 2>err &&
	test_grep "dry-run only takes effect with --drop-filtered" err
'

test_expect_success '--drop-filtered requires -a' '
	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run 2>err &&
	test_grep "drop-filtered requires -a" err
'

test_expect_success '--drop-filtered fails with --write-bitmap-index' '
	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a -b 2>err &&
	test_grep "options .--drop-filtered. and .--write-bitmap-index. cannot be used together" err
'

test_expect_success '--drop-filtered rejects explicit -b even when repack.writeBitmaps=true' '
	test_must_fail git -C plain.git -c repack.writeBitmaps=true \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a -b 2>err &&
	test_grep "options .--drop-filtered. and .--write-bitmap-index. cannot be used together" err
'

test_expect_success '--drop-filtered fails without a promisor remote' '
	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a 2>err &&
	test_grep "drop-filtered requires a promisor remote" err
'

test_expect_success '--drop-filtered rejects incompatible repack options' '
	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -A 2>err &&
	test_grep "options .--drop-filtered. and .-A. cannot be used together" err &&

	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a --unpack-unreachable=now 2>err &&
	test_grep "options .--drop-filtered. and .--unpack-unreachable. cannot be used together" err &&

	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a -k 2>err &&
	test_grep "options .--drop-filtered. and .-k/--keep-unreachable. cannot be used together" err &&

	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run --cruft 2>err &&
	test_grep "options .--drop-filtered. and .--cruft. cannot be used together" err &&

	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a --cruft 2>err &&
	test_grep "options .--drop-filtered. and .--cruft. cannot be used together" err &&

	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a --geometric=2 2>err &&
	test_grep "options .--drop-filtered. and .--geometric. cannot be used together" err &&

	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a --write-midx=incremental 2>err &&
	test_grep "options .--drop-filtered. and .--write-midx=incremental. cannot be used together" err &&

	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a --pack-kept-objects 2>err &&
	test_grep "options .--drop-filtered. and .--pack-kept-objects. cannot be used together" err &&

	test_must_fail git -C plain.git -c repack.packKeptObjects=true \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a \
		--pack-kept-objects 2>err &&
	test_grep "options .--drop-filtered. and .--pack-kept-objects. cannot be used together" err
'

# Enumeration tests using promisor pack
test_expect_success 'setup repo with a promisor remote' '
	rm -rf repo &&
	test_create_repo repo &&
	test_commit -C repo base &&

	# Mark the repo as a partial clone with a promisor remote so the
	# promisor walk and the safety guard are satisfied.
	git -C repo config core.repositoryformatversion 1 &&
	git -C repo config extensions.partialclone origin &&
	git -C repo config remote.origin.promisor true &&
	git -C repo config remote.origin.url "." &&

	BIG=$(promisor_blob big 3072) &&
	SMALL=$(promisor_blob small 512) &&
	echo "$BIG" >big_oid &&
	echo "$SMALL" >small_oid
'

test_expect_success 'promisor blob over the threshold is listed' '
	BIG=$(cat big_oid) &&
	SMALL=$(cat small_oid) &&

	git -C repo -c repack.writeBitmaps=false \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a >out &&

	test_grep "$BIG" out &&
	test_grep ! "$SMALL" out
'

test_expect_success 'locally created blob is never listed' '
	BIG=$(cat big_oid) &&

	# Large blob that exists only locally must never be a drop candidate.
	# Dropping it would be unrecoverable.
	test-tool genrandom local 4096 >local_content &&
	LOCAL=$(git -C repo hash-object -w --stdin <local_content) &&

	git -C repo -c repack.writeBitmaps=false \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a >out &&

	test_grep "$BIG" out &&
	test_grep ! "$LOCAL" out
'

test_expect_success '--dry-run does not remove the filtered objects' '
	BIG=$(cat big_oid) &&

	git -C repo -c repack.writeBitmaps=false \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a >out &&

	# Candidate blob must still be present after a dry run.
	git -C repo cat-file -e "$BIG"
'

test_expect_success '--dry-run leaves the pack directory untouched' '
	BIG=$(cat big_oid) &&
	packdir=repo/.git/objects/pack &&

	for opt in "" -d
	do
		ls $packdir >before &&

		git -C repo -c repack.writeBitmaps=false \
			repack --drop-filtered --filter=blob:limit=1k \
			--dry-run -a $opt >out &&

		ls $packdir >after &&
		test_cmp before after &&
		test_grep "$BIG" out &&
		git -C repo cat-file -e "$BIG" || return 1
	done
'

test_expect_success '--drop-filtered removes the promisor blob locally' '
	BIG=$(cat big_oid) &&
	SMALL=$(cat small_oid) &&

	git -C repo -c repack.writeBitmaps=false \
		repack --drop-filtered --filter=blob:limit=1k -a &&

	git -C repo cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep ! "$BIG" present &&
	test_grep "$SMALL" present
'

test_expect_success '--drop-filtered refuses when a merge is in progress' '
	test_when_finished "git -C repo merge --abort || :" &&

	# Create a conflicting merge so wt_status reports it.
	git -C repo checkout -B mergebase base &&
	echo one >repo/conflict.txt &&
	git -C repo add conflict.txt &&
	git -C repo commit -m one &&

	git -C repo checkout -B mergeother base &&
	echo two >repo/conflict.txt &&
	git -C repo add conflict.txt &&
	git -C repo commit -m two &&

	test_must_fail git -C repo merge mergebase &&

	test_must_fail git -C repo -c repack.writeBitmaps=false \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a 2>err &&
	test_grep "in progress" err
'

test_expect_success '--drop-filtered preserves index-referenced blobs' '
	# Create a large blob, add it to the index and make it a promisor object
	# alongside an unreferenced large promisor blob.
	test-tool genrandom idx 4096 >repo/tracked-big.bin &&
	git -C repo add tracked-big.bin &&
	IDX_OID=$(git -C repo rev-parse :tracked-big.bin) &&
	printf "%s\n" "$IDX_OID" | pack_as_from_promisor >/dev/null &&
	delete_object repo "$IDX_OID" &&
	UNREF_OID=$(promisor_blob unref-idx 4096) &&

	git -C repo repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out &&
	test_grep ! "$IDX_OID" out &&
	test_grep "$UNREF_OID" out &&

	git -C repo repack --drop-filtered --filter=blob:limit=1k -a &&
	git -C repo cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep "$IDX_OID" present &&
	test_grep ! "$UNREF_OID" present
'

test_expect_success '--drop-filtered preserves HEAD blobs even when replaced in index' '
	test_when_finished "rm -rf head-repo" &&
	test_create_repo head-repo &&
	test_commit -C head-repo base &&
	git -C head-repo config core.repositoryformatversion 1 &&
	git -C head-repo config extensions.partialclone origin &&
	git -C head-repo config remote.origin.promisor true &&
	git -C head-repo config remote.origin.url "." &&

	test-tool genrandom head-blob 4096 >head-repo/head-big.bin &&
	git -C head-repo add head-big.bin &&
	git -C head-repo commit -m "add head-big" &&
	HEAD_OID=$(git -C head-repo rev-parse HEAD:head-big.bin) &&
	HASH=$(printf "%s\n" "$HEAD_OID" |
		git -C head-repo pack-objects .git/objects/pack/pack) &&
	>"head-repo/.git/objects/pack/pack-$HASH.promisor" &&
	delete_object head-repo "$HEAD_OID" &&

	# Replace the file in the index so HEAD_OID is only in HEAD, not the index.
	echo small >head-repo/head-big.bin &&
	git -C head-repo add head-big.bin &&

	test-tool genrandom old-blob 4096 >old-blob &&
	OLD_OID=$(git -C head-repo hash-object -w --stdin <old-blob) &&
	OLD_HASH=$(printf "%s\n" "$OLD_OID" |
		git -C head-repo pack-objects .git/objects/pack/pack) &&
	>"head-repo/.git/objects/pack/pack-$OLD_HASH.promisor" &&
	delete_object head-repo "$OLD_OID" &&

	git -C head-repo repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out &&
	test_grep ! "$HEAD_OID" out &&
	test_grep "$OLD_OID" out &&

	git -C head-repo repack --drop-filtered --filter=blob:limit=1k -a &&
	git -C head-repo cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep "$HEAD_OID" present &&
	test_grep ! "$OLD_OID" present
'

test_expect_success '--drop-filtered handles linked worktrees and bare repos' '
	test_when_finished "rm -rf wt-src wt-bare.git wt-linked wt-sparse" &&
	test_create_repo wt-src &&
	test_commit -C wt-src base &&
	mkdir -p wt-src/in-cone wt-src/out-of-cone &&
	test-tool genrandom wt-head 4096 >wt-src/wt-head.bin &&
	test-tool genrandom wt-sparse-in 4096 >wt-src/in-cone/keep.bin &&
	test-tool genrandom wt-sparse-out 4096 >wt-src/out-of-cone/drop.bin &&
	git -C wt-src add wt-head.bin in-cone/keep.bin out-of-cone/drop.bin &&
	git -C wt-src commit -m "add wt-head and sparse dirs" &&
	WT_HEAD_OID=$(git -C wt-src rev-parse HEAD:wt-head.bin) &&
	WT_SPARSE_IN=$(git -C wt-src rev-parse HEAD:in-cone/keep.bin) &&
	WT_SPARSE_OUT=$(git -C wt-src rev-parse HEAD:out-of-cone/drop.bin) &&

	git clone --bare wt-src wt-bare.git &&
	git -C wt-bare.git repack -a -d &&
	git -C wt-bare.git config core.repositoryformatversion 1 &&
	git -C wt-bare.git config extensions.partialclone origin &&
	git -C wt-bare.git config remote.origin.promisor true &&
	git -C wt-bare.git config remote.origin.url "." &&

	# Mark the existing bare pack as promisor so HEAD blobs are promisor blobs.
	for p in wt-bare.git/objects/pack/pack-*.pack
	do
		>"${p%.pack}.promisor" || return 1
	done &&

	git -C wt-bare.git worktree add ../wt-linked HEAD &&

	# Stage another large promisor blob in the linked worktree index.
	test-tool genrandom wt-idx 4096 >wt-linked/wt-idx.bin &&
	git -C wt-linked add wt-idx.bin &&
	WT_IDX_OID=$(git -C wt-linked rev-parse :wt-idx.bin) &&
	HASH=$(printf "%s\n" "$WT_IDX_OID" |
		git -C wt-bare.git pack-objects objects/pack/pack) &&
	>"wt-bare.git/objects/pack/pack-$HASH.promisor" &&
	rm "wt-bare.git/objects/$(test_oid_to_path "$WT_IDX_OID")" &&

	# Add an unreferenced promisor blob that should be dropped.
	test-tool genrandom wt-unref 4096 >wt-unref &&
	WT_UNREF_OID=$(git -C wt-bare.git hash-object -w --stdin <wt-unref) &&
	UNREF_HASH=$(printf "%s\n" "$WT_UNREF_OID" |
		git -C wt-bare.git pack-objects objects/pack/pack) &&
	>"wt-bare.git/objects/pack/pack-$UNREF_HASH.promisor" &&
	rm "wt-bare.git/objects/$(test_oid_to_path "$WT_UNREF_OID")" &&

	git -C wt-bare.git repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out &&
	test_grep ! "$WT_HEAD_OID" out &&
	test_grep ! "$WT_IDX_OID" out &&
	test_grep "$WT_UNREF_OID" out &&

	git -C wt-bare.git repack --drop-filtered --filter=blob:limit=1k -a &&
	git -C wt-bare.git cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep "$WT_HEAD_OID" present &&
	test_grep "$WT_IDX_OID" present &&
	test_grep ! "$WT_UNREF_OID" present &&

	# Linked worktree with a sparse index and staged edits must not expand
	# or write loose tree objects during --dry-run worktree inspection.
	(
		sane_unset GIT_TEST_SPLIT_INDEX &&
		git -C wt-bare.git worktree add ../wt-sparse HEAD &&
		git -C wt-sparse sparse-checkout init --cone --sparse-index &&
		git -C wt-sparse sparse-checkout set in-cone &&
		git -C wt-sparse ls-files --sparse >sparse-entries &&
		test_grep "^out-of-cone/$" sparse-entries &&
		echo edited >wt-sparse/in-cone/staged.txt &&
		git -C wt-sparse add in-cone/staged.txt &&
		git -C wt-bare.git worktree remove --force ../wt-linked &&

		git -C wt-bare.git count-objects >count.before &&
		GIT_TRACE2_EVENT="$(pwd)/trace2-bare.txt" \
			GIT_TRACE2_EVENT_NESTING=10 \
			git -C wt-bare.git repack --drop-filtered \
			--filter=blob:limit=1k --dry-run -a >out &&
		git -C wt-bare.git count-objects >count.after &&
		test_cmp count.before count.after &&
		test_region ! index ensure_full_index trace2-bare.txt &&
		test_grep ! "$WT_SPARSE_IN" out &&
		test_grep "$WT_SPARSE_OUT" out
	) &&

	# Refuse when a linked worktree has a rebase or cherry-pick in progress.
	git -C wt-bare.git worktree remove --force ../wt-sparse &&
	git -C wt-bare.git worktree add ../wt-linked HEAD &&
	git -C wt-linked checkout -b conflict-a &&
	echo one >wt-linked/conflict.txt &&
	git -C wt-linked add conflict.txt &&
	git -C wt-linked commit -m one &&
	git -C wt-linked checkout -b conflict-b HEAD~1 &&
	echo two >wt-linked/conflict.txt &&
	git -C wt-linked add conflict.txt &&
	git -C wt-linked commit -m two &&

	test_must_fail git -C wt-linked rebase conflict-a &&
	test_must_fail git -C wt-bare.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a 2>err &&
	test_grep "in progress" err &&
	git -C wt-linked rebase --abort &&

	test_must_fail git -C wt-linked cherry-pick conflict-a &&
	test_must_fail git -C wt-bare.git repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a 2>err &&
	test_grep "in progress" err &&
	git -C wt-linked cherry-pick --abort
'

test_expect_success '--drop-filtered skips mode-160000 submodule gitlinks in HEAD' '
	test_when_finished "rm -rf gitlink-repo" &&
	test_create_repo gitlink-repo &&
	test_commit -C gitlink-repo base &&
	git -C gitlink-repo config core.repositoryformatversion 1 &&
	git -C gitlink-repo config extensions.partialclone origin &&
	git -C gitlink-repo config remote.origin.promisor true &&
	git -C gitlink-repo config remote.origin.url "." &&

	test-tool genrandom gl-keep 4096 >gitlink-repo/keep.bin &&
	git -C gitlink-repo add keep.bin &&
	FAKE_SUB=$(test_oid deadbeef) &&
	git -C gitlink-repo update-index --add --cacheinfo "160000,$FAKE_SUB,sub" &&
	git -C gitlink-repo commit -m "add keep and gitlink" &&
	KEEP_OID=$(git -C gitlink-repo rev-parse HEAD:keep.bin) &&
	HASH=$(printf "%s\n" "$KEEP_OID" |
		git -C gitlink-repo pack-objects .git/objects/pack/pack) &&
	>"gitlink-repo/.git/objects/pack/pack-$HASH.promisor" &&
	delete_object gitlink-repo "$KEEP_OID" &&

	test-tool genrandom gl-drop 4096 >gl-drop &&
	DROP_OID=$(git -C gitlink-repo hash-object -w --stdin <gl-drop) &&
	DROP_HASH=$(printf "%s\n" "$DROP_OID" |
		git -C gitlink-repo pack-objects .git/objects/pack/pack) &&
	>"gitlink-repo/.git/objects/pack/pack-$DROP_HASH.promisor" &&
	delete_object gitlink-repo "$DROP_OID" &&

	git -C gitlink-repo repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out &&
	test_grep ! "$KEEP_OID" out &&
	test_grep "$DROP_OID" out &&

	git -C gitlink-repo repack --drop-filtered --filter=blob:limit=1k -a &&
	git -C gitlink-repo cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep "$KEEP_OID" present &&
	test_grep ! "$DROP_OID" present
'

test_expect_success '--drop-filtered drops sparse-excluded blobs in cone and non-cone mode' '
	test_when_finished "rm -rf sparse-cone sparse-noncone" &&
	(
		sane_unset GIT_TEST_SPLIT_INDEX &&
		for mode in cone noncone
		do
			dir="sparse-$mode" &&
			test_create_repo "$dir" &&
			mkdir -p "$dir/in-cone" "$dir/out-of-cone" &&
			test-tool genrandom "in-$mode" 4096 >"$dir/in-cone/keep.bin" &&
			test-tool genrandom "out-$mode" 4096 >"$dir/out-of-cone/drop.bin" &&
			git -C "$dir" add in-cone/keep.bin out-of-cone/drop.bin &&
			git -C "$dir" commit -m "initial" &&
			IN_OID=$(git -C "$dir" rev-parse HEAD:in-cone/keep.bin) &&
			OUT_OID=$(git -C "$dir" rev-parse HEAD:out-of-cone/drop.bin) &&

			git -C "$dir" config core.repositoryformatversion 1 &&
			git -C "$dir" config extensions.partialclone origin &&
			git -C "$dir" config remote.origin.promisor true &&
			git -C "$dir" config remote.origin.url "." &&

			HASH=$(printf "%s\n%s\n" "$IN_OID" "$OUT_OID" |
				git -C "$dir" pack-objects .git/objects/pack/pack) &&
			>"$dir/.git/objects/pack/pack-$HASH.promisor" &&
			delete_object "$dir" "$IN_OID" &&
			delete_object "$dir" "$OUT_OID" &&

			if test "$mode" = cone
			then
				git -C "$dir" sparse-checkout init --cone --sparse-index &&
				git -C "$dir" sparse-checkout set in-cone &&
				git -C "$dir" ls-files --sparse >sparse-entries &&
				test_grep "^out-of-cone/$" sparse-entries
			else
				git -C "$dir" sparse-checkout set --no-cone "/in-cone/*"
			fi &&

			GIT_TRACE2_EVENT="$(pwd)/trace2-$mode.txt" \
				GIT_TRACE2_EVENT_NESTING=10 \
				git -C "$dir" repack --drop-filtered \
				--filter=blob:limit=1k --dry-run -a >out &&
			test_region ! index ensure_full_index "trace2-$mode.txt" &&
			test_grep ! "$IN_OID" out &&
			test_grep "$OUT_OID" out &&

			git -C "$dir" repack --drop-filtered --filter=blob:limit=1k -a &&
			git -C "$dir" cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
			test_grep "$IN_OID" present &&
			test_grep ! "$OUT_OID" present || return 1
		done
	)
'

test_expect_success '--drop-filtered handles index with FSMN extension without leaking' '
	test_when_finished "rm -rf fsmn-repo" &&
	test_create_repo fsmn-repo &&
	test_commit -C fsmn-repo base &&
	git -C fsmn-repo config core.repositoryformatversion 1 &&
	git -C fsmn-repo config extensions.partialclone origin &&
	git -C fsmn-repo config remote.origin.promisor true &&
	git -C fsmn-repo config remote.origin.url "." &&

	test-tool genrandom fsmn-keep 4096 >fsmn-repo/keep.bin &&
	git -C fsmn-repo add keep.bin &&
	KEEP_OID=$(git -C fsmn-repo rev-parse :keep.bin) &&
	git -C fsmn-repo update-index --fsmonitor &&
	(cd fsmn-repo && test-tool dump-fsmonitor) >fsmn-dump &&
	test_grep "^fsmonitor last update" fsmn-dump &&

	test-tool genrandom fsmn-drop 4096 >fsmn-drop &&
	DROP_OID=$(git -C fsmn-repo hash-object -w --stdin <fsmn-drop) &&
	HASH=$(printf "%s\n%s\n" "$KEEP_OID" "$DROP_OID" |
		git -C fsmn-repo pack-objects .git/objects/pack/pack) &&
	>"fsmn-repo/.git/objects/pack/pack-$HASH.promisor" &&
	delete_object fsmn-repo "$KEEP_OID" &&
	delete_object fsmn-repo "$DROP_OID" &&

	git -C fsmn-repo repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out &&
	test_grep ! "$KEEP_OID" out &&
	test_grep "$DROP_OID" out
'

test_expect_success '--drop-filtered preserves split-index blobs without freshening shared index' '
	test_when_finished "rm -rf split-repo" &&
	test_create_repo split-repo &&
	test_commit -C split-repo base &&
	git -C split-repo config core.repositoryformatversion 1 &&
	git -C split-repo config extensions.partialclone origin &&
	git -C split-repo config remote.origin.promisor true &&
	git -C split-repo config remote.origin.url "." &&

	# Backdate staged.bin before adding so racy-git smudging does not copy
	# KEEP_OID into .git/index; only merging the split-index base preserves
	# it. Then backdate the active shared index to verify it is not freshened.
	test-tool genrandom split-keep 4096 >split-repo/staged.bin &&
	test-tool chmtime =-10 split-repo/staged.bin &&
	git -C split-repo add staged.bin &&
	KEEP_OID=$(git -C split-repo rev-parse :staged.bin) &&
	git -C split-repo update-index --split-index &&
	(cd split-repo && test-tool dump-split-index .git/index) >split-dump &&
	test_grep ! "$KEEP_OID" split-dump &&
	SHARED_OID=$(sed -n -e "s/^base //p" split-dump) &&
	SHARED_IDX="split-repo/.git/sharedindex.$SHARED_OID" &&
	test_path_is_file "$SHARED_IDX" &&
	test-tool chmtime =-3600 "$SHARED_IDX" &&
	MTIME_BEFORE=$(test-tool chmtime --get "$SHARED_IDX") &&

	test-tool genrandom split-drop 4096 >split-drop &&
	DROP_OID=$(git -C split-repo hash-object -w --stdin <split-drop) &&
	HASH=$(printf "%s\n%s\n" "$KEEP_OID" "$DROP_OID" |
		git -C split-repo pack-objects .git/objects/pack/pack) &&
	>"split-repo/.git/objects/pack/pack-$HASH.promisor" &&
	delete_object split-repo "$KEEP_OID" &&
	delete_object split-repo "$DROP_OID" &&

	git -C split-repo repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out &&
	test_grep ! "$KEEP_OID" out &&
	test_grep "$DROP_OID" out &&
	MTIME_AFTER=$(test-tool chmtime --get "$SHARED_IDX") &&
	test "$MTIME_BEFORE" = "$MTIME_AFTER"
'

test_expect_success '--drop-filtered does not lazy-fetch missing HEAD subtrees' '
	test_when_finished "rm -rf nofetch-repo" &&
	test_create_repo nofetch-repo &&
	mkdir nofetch-repo/sub &&
	echo "in subtree" >nofetch-repo/sub/file.txt &&
	test-tool genrandom nf-keep 4096 >nofetch-repo/keep.bin &&
	git -C nofetch-repo add sub/file.txt keep.bin &&
	git -C nofetch-repo commit -m "initial" &&
	KEEP_OID=$(git -C nofetch-repo rev-parse HEAD:keep.bin) &&
	SUBTREE_OID=$(git -C nofetch-repo rev-parse HEAD:sub) &&

	git -C nofetch-repo config core.repositoryformatversion 1 &&
	git -C nofetch-repo config extensions.partialclone origin &&
	git -C nofetch-repo config remote.origin.promisor true &&
	git -C nofetch-repo config remote.origin.url "file://$(pwd)/no-such-remote" &&

	test-tool genrandom nf-drop 4096 >nf-drop &&
	DROP_OID=$(git -C nofetch-repo hash-object -w --stdin <nf-drop) &&
	HASH=$(printf "%s\n%s\n" "$KEEP_OID" "$DROP_OID" |
		git -C nofetch-repo pack-objects .git/objects/pack/pack) &&
	>"nofetch-repo/.git/objects/pack/pack-$HASH.promisor" &&
	delete_object nofetch-repo "$KEEP_OID" &&
	delete_object nofetch-repo "$DROP_OID" &&
	delete_object nofetch-repo "$SUBTREE_OID" &&

	git -C nofetch-repo repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out 2>err &&
	test_must_be_empty err &&
	test_grep ! "$KEEP_OID" out &&
	test_grep "$DROP_OID" out
'

test_expect_success '--drop-filtered preserves packed local blobs' '
	test_when_finished "rm -rf local-repo" &&
	test_create_repo local-repo &&
	test_commit -C local-repo base &&
	git -C local-repo config core.repositoryformatversion 1 &&
	git -C local-repo config extensions.partialclone origin &&
	git -C local-repo config remote.origin.promisor true &&
	git -C local-repo config remote.origin.url "." &&

	# Commit a large local blob, then remove it from HEAD/index so it is
	# reachable only via HEAD~1 (not --indexed-objects), and pack it into
	# a non-promisor pack with the loose copy removed.
	test-tool genrandom local-committed 4096 >local-repo/local-big.bin &&
	git -C local-repo add local-big.bin &&
	git -C local-repo commit -m "add local big blob" &&
	LOCAL_BLOB=$(git -C local-repo rev-parse HEAD:local-big.bin) &&
	git -C local-repo rm local-big.bin &&
	git -C local-repo commit -m "remove local big blob" &&
	git -C local-repo repack -a -d &&
	test_path_is_missing "local-repo/.git/objects/$(test_oid_to_path "$LOCAL_BLOB")" &&

	# Add a promisor pack with a big blob and a small blob.
	test-tool genrandom pbig 3072 >pbig &&
	PROM_BIG=$(git -C local-repo hash-object -w --stdin <pbig) &&
	test-tool genrandom psmall 512 >psmall &&
	PROM_SMALL=$(git -C local-repo hash-object -w --stdin <psmall) &&
	HASH=$(printf "%s\n%s\n" "$PROM_BIG" "$PROM_SMALL" |
		git -C local-repo pack-objects .git/objects/pack/pack) &&
	>"local-repo/.git/objects/pack/pack-$HASH.promisor" &&
	delete_object local-repo "$PROM_BIG" &&
	delete_object local-repo "$PROM_SMALL" &&

	git -C local-repo repack --drop-filtered --filter=blob:limit=1k -a &&

	git -C local-repo cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep "$LOCAL_BLOB" present &&
	test_grep "$PROM_SMALL" present &&
	test_grep ! "$PROM_BIG" present &&
	git -C local-repo cat-file -e "$LOCAL_BLOB"
'

test_expect_success '--pack-kept-objects still packs kept objects without --drop-filtered' '
	test_when_finished "rm -rf normal-keep" &&
	test_create_repo normal-keep &&
	test_commit -C normal-keep kept-commit &&
	KEPT_OID=$(git -C normal-keep rev-parse HEAD:kept-commit.t) &&
	git -C normal-keep repack -a -d &&
	for p in normal-keep/.git/objects/pack/pack-*.pack
	do
		KEPT_PACK="$p" || return 1
	done &&
	>"${KEPT_PACK%.pack}.keep" &&

	test_commit -C normal-keep second-commit &&
	git -C normal-keep repack -a -d --pack-kept-objects &&

	>new-objects &&
	for p in normal-keep/.git/objects/pack/pack-*.pack
	do
		if test "$p" != "$KEPT_PACK"
		then
			git -C normal-keep verify-pack -v "${p#normal-keep/}" >>new-objects ||
				return 1
		fi
	done &&
	test_grep "$KEPT_OID" new-objects
'

test_expect_success '--drop-filtered rejects precious-objects repo even on --dry-run' '
	test_when_finished "rm -rf precious-repo" &&
	test_create_repo precious-repo &&
	test_commit -C precious-repo base &&
	git -C precious-repo config core.repositoryformatversion 1 &&
	git -C precious-repo config extensions.partialclone origin &&
	git -C precious-repo config extensions.preciousObjects true &&
	git -C precious-repo config remote.origin.promisor true &&
	git -C precious-repo config remote.origin.url "." &&

	test_must_fail git -C precious-repo repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a 2>err &&
	test_grep "cannot delete packs in a precious-objects repo" err
'

test_expect_success '--drop-filtered respects .keep, --keep-pack, and -l' '
	test_when_finished "rm -rf kept-repo alt-repo" &&
	test_create_repo alt-repo &&
	test_commit -C alt-repo alt-base &&
	test-tool genrandom alt-big 3072 >alt-big &&
	ALT_BIG=$(git -C alt-repo hash-object -w --stdin <alt-big) &&
	test-tool genrandom alt-small 512 >alt-small &&
	ALT_SMALL=$(git -C alt-repo hash-object -w --stdin <alt-small) &&
	ALT_HASH=$(printf "%s\n%s\n" "$ALT_BIG" "$ALT_SMALL" |
		git -C alt-repo pack-objects .git/objects/pack/pack) &&
	>"alt-repo/.git/objects/pack/pack-$ALT_HASH.promisor" &&
	delete_object alt-repo "$ALT_BIG" &&
	delete_object alt-repo "$ALT_SMALL" &&

	test_create_repo kept-repo &&
	test_commit -C kept-repo base &&
	git -C kept-repo config core.repositoryformatversion 1 &&
	git -C kept-repo config extensions.partialclone origin &&
	git -C kept-repo config remote.origin.promisor true &&
	git -C kept-repo config remote.origin.url "." &&
	echo "$(pwd)/alt-repo/.git/objects" >kept-repo/.git/objects/info/alternates &&

	test-tool genrandom keep-dot 3072 >keep-dot &&
	KEEP_DOT=$(git -C kept-repo hash-object -w --stdin <keep-dot) &&
	KD_HASH=$(printf "%s\n" "$KEEP_DOT" |
		git -C kept-repo pack-objects .git/objects/pack/pack) &&
	>"kept-repo/.git/objects/pack/pack-$KD_HASH.promisor" &&
	>"kept-repo/.git/objects/pack/pack-$KD_HASH.keep" &&
	delete_object kept-repo "$KEEP_DOT" &&

	test-tool genrandom keep-opt 3072 >keep-opt &&
	KEEP_OPT=$(git -C kept-repo hash-object -w --stdin <keep-opt) &&
	KO_HASH=$(printf "%s\n" "$KEEP_OPT" |
		git -C kept-repo pack-objects .git/objects/pack/pack) &&
	>"kept-repo/.git/objects/pack/pack-$KO_HASH.promisor" &&
	delete_object kept-repo "$KEEP_OPT" &&

	test-tool genrandom drop-me 3072 >drop-me &&
	DROP_ME=$(git -C kept-repo hash-object -w --stdin <drop-me) &&
	DM_HASH=$(printf "%s\n" "$DROP_ME" |
		git -C kept-repo pack-objects .git/objects/pack/pack) &&
	>"kept-repo/.git/objects/pack/pack-$DM_HASH.promisor" &&
	delete_object kept-repo "$DROP_ME" &&

	# Even without -l, --dry-run does not list alternate-only blobs.
	git -C kept-repo repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a --keep-pack="pack-$KO_HASH.pack" >out &&
	test_grep "$DROP_ME" out &&
	test_grep ! "$KEEP_DOT" out &&
	test_grep ! "$KEEP_OPT" out &&
	test_grep ! "$ALT_BIG" out &&

	# Configured repack.packKeptObjects=true is ignored so .keep packs
	# stay untouched and are not reported as drop candidates.
	git -C kept-repo -c repack.packKeptObjects=true \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a -l \
		--keep-pack="pack-$KO_HASH.pack" >out &&
	test_grep "$DROP_ME" out &&
	test_grep ! "$KEEP_DOT" out &&
	test_grep ! "$KEEP_OPT" out &&
	test_grep ! "$ALT_BIG" out &&

	git -C kept-repo -c repack.packKeptObjects=true \
		repack --drop-filtered --filter=blob:limit=1k -a -l \
		--keep-pack="pack-$KO_HASH.pack" &&

	(
		cd kept-repo/.git/objects/pack &&
		printf "%s\n" pack-*.promisor | sort
	) >actual-promisors &&
	printf "%s\n" "pack-$KD_HASH.promisor" "pack-$KO_HASH.promisor" |
		sort >expect-promisors &&
	test_cmp expect-promisors actual-promisors &&

	git -C kept-repo cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep ! "$DROP_ME" present &&
	test_grep "$KEEP_DOT" present &&
	test_grep "$KEEP_OPT" present &&
	test_grep "$ALT_BIG" present &&
	test_grep "$ALT_SMALL" present &&

	# Verify -l did not copy alternate blobs into the local repo.
	mv kept-repo/.git/objects/info/alternates kept-repo/alternates.bak &&
	git -C kept-repo cat-file --batch-all-objects \
		--batch-check="%(objectname)" >local-after-l &&
	test_grep ! "$ALT_BIG" local-after-l &&
	test_grep ! "$ALT_SMALL" local-after-l &&

	# Without -l, a live repack copies surviving alternate promisor blobs
	# locally while still excluding filtered alternate blobs.
	mv kept-repo/alternates.bak kept-repo/.git/objects/info/alternates &&
	git -C kept-repo repack --drop-filtered --filter=blob:limit=1k -a \
		--keep-pack="pack-$KO_HASH.pack" &&
	rm kept-repo/.git/objects/info/alternates &&
	git -C kept-repo cat-file --batch-all-objects \
		--batch-check="%(objectname)" >local-after-nol &&
	test_grep "$ALT_SMALL" local-after-nol &&
	test_grep ! "$ALT_BIG" local-after-nol
'

test_expect_success 'repack without -l repacks alternate .keep promisor packs' '
	test_when_finished "rm -rf alt-keep dissoc-normal dissoc-drop ak-big ak-small" &&
	test_create_repo alt-keep &&
	test_commit -C alt-keep alt-base &&
	test-tool genrandom ak-big 3072 >ak-big &&
	ALT_BIG=$(git -C alt-keep hash-object -w --stdin <ak-big) &&
	test-tool genrandom ak-small 512 >ak-small &&
	ALT_SMALL=$(git -C alt-keep hash-object -w --stdin <ak-small) &&
	ALT_HASH=$(printf "%s\n%s\n" "$ALT_BIG" "$ALT_SMALL" |
		git -C alt-keep pack-objects .git/objects/pack/pack) &&
	>"alt-keep/.git/objects/pack/pack-$ALT_HASH.promisor" &&
	>"alt-keep/.git/objects/pack/pack-$ALT_HASH.keep" &&
	delete_object alt-keep "$ALT_BIG" &&
	delete_object alt-keep "$ALT_SMALL" &&

	for r in dissoc-normal dissoc-drop
	do
		test_create_repo "$r" &&
		git -C "$r" config core.repositoryformatversion 1 &&
		git -C "$r" config extensions.partialclone origin &&
		git -C "$r" config remote.origin.promisor true &&
		git -C "$r" config remote.origin.url "." &&
		echo "$(pwd)/alt-keep/.git/objects" >"$r/.git/objects/info/alternates" ||
			return 1
	done &&

	# Normal repack -a -d (e.g. clone --dissociate) copies all alternate
	# .keep promisor objects locally.
	git -C dissoc-normal repack -a -d &&
	rm dissoc-normal/.git/objects/info/alternates &&
	git -C dissoc-normal cat-file --batch-all-objects \
		--batch-check="%(objectname)" >normal-present &&
	test_grep "$ALT_BIG" normal-present &&
	test_grep "$ALT_SMALL" normal-present &&

	# --dry-run still omits alternate-only blobs, while live --drop-filtered
	# without -l copies surviving alternate .keep blobs and drops filtered ones.
	git -C dissoc-drop repack --drop-filtered --filter=blob:limit=1k \
		--dry-run -a >out &&
	test_grep ! "$ALT_BIG" out &&

	git -C dissoc-drop repack --drop-filtered --filter=blob:limit=1k -a &&
	rm dissoc-drop/.git/objects/info/alternates &&
	git -C dissoc-drop cat-file --batch-all-objects \
		--batch-check="%(objectname)" >drop-present &&
	test_grep "$ALT_SMALL" drop-present &&
	test_grep ! "$ALT_BIG" drop-present
'

test_expect_success '--drop-filtered fails with exit code 1 on corrupt promisor pack' '
	test_when_finished "rm -rf corrupt-repo" &&
	test_create_repo corrupt-repo &&
	test_commit -C corrupt-repo base &&
	git -C corrupt-repo config core.repositoryformatversion 1 &&
	git -C corrupt-repo config extensions.partialclone origin &&
	git -C corrupt-repo config remote.origin.promisor true &&
	git -C corrupt-repo config remote.origin.url "." &&

	test-tool genrandom corrupt-blob 4096 >corrupt-blob &&
	OID=$(git -C corrupt-repo hash-object -w --stdin <corrupt-blob) &&
	HASH=$(printf "%s\n" "$OID" |
		git -C corrupt-repo pack-objects .git/objects/pack/pack) &&
	>"corrupt-repo/.git/objects/pack/pack-$HASH.promisor" &&
	delete_object corrupt-repo "$OID" &&

	# Corrupt the first packed object type/size header byte while leaving
	# the pack header and .idx valid so reading the object type during
	# pack-order enumeration fails.
	chmod +w "corrupt-repo/.git/objects/pack/pack-$HASH.pack" &&
	echo | dd of="corrupt-repo/.git/objects/pack/pack-$HASH.pack" \
		count=1 bs=1 conv=notrunc seek=12 &&
	test_expect_code 1 git -C corrupt-repo repack --drop-filtered \
		--filter=blob:limit=1k --dry-run -a 2>err &&
	test_grep "failed to enumerate promisor objects" err
'

test_expect_success '--drop-filtered rejects unsupported filter specs' '
	test_must_fail git -C plain.git repack --drop-filtered \
		--filter=tree:0 --dry-run -a 2>err &&
	test_grep "only supports --filter=blob:none and --filter=blob:limit=<n>" err
'

test_expect_success '--drop-filtered --filter=blob:none drops historical blobs and allows lazy re-fetch' '
	test_when_finished "rm -rf srv partial" &&
	test_create_repo srv &&
	git -C srv config uploadpack.allowfilter true &&
	git -C srv config uploadpack.allowanysha1inwant true &&

	echo "old small content" >srv/file-small.txt &&
	test-tool genrandom old-big 4096 >srv/file-big.bin &&
	git -C srv add file-small.txt file-big.bin &&
	git -C srv commit -m "first" &&
	OLD_SMALL=$(git -C srv rev-parse HEAD:file-small.txt) &&
	OLD_BIG=$(git -C srv rev-parse HEAD:file-big.bin) &&
	OLD_COMMIT=$(git -C srv rev-parse HEAD) &&

	echo "new small content" >srv/file-small.txt &&
	test-tool genrandom new-big 4096 >srv/file-big.bin &&
	git -C srv add file-small.txt file-big.bin &&
	git -C srv commit -m "second" &&
	NEW_SMALL=$(git -C srv rev-parse HEAD:file-small.txt) &&
	NEW_BIG=$(git -C srv rev-parse HEAD:file-big.bin) &&

	git clone --filter=blob:none "file://$(pwd)/srv" partial &&

	# Hydrate historical blobs into local promisor packs.
	git -C partial checkout HEAD~1 &&
	git -C partial checkout - &&

	# Add a locally committed packed blob, then remove it from HEAD/index
	# so it is reachable only via HEAD~1 (not --indexed-objects).
	test-tool genrandom local-only 2048 >partial/local.bin &&
	git -C partial add local.bin &&
	git -C partial commit -m "local commit" &&
	LOCAL_BLOB=$(git -C partial rev-parse HEAD:local.bin) &&
	git -C partial rm local.bin &&
	git -C partial commit -m "remove local blob" &&
	git -C partial repack -a -d &&

	git -C partial repack --drop-filtered --filter=blob:none \
		--dry-run -a >out &&
	test_grep "$OLD_SMALL" out &&
	test_grep "$OLD_BIG" out &&
	test_grep ! "$NEW_SMALL" out &&
	test_grep ! "$NEW_BIG" out &&
	test_grep ! "$LOCAL_BLOB" out &&
	test_grep ! "$OLD_COMMIT" out &&

	git -C partial repack --drop-filtered --filter=blob:none -a &&

	git -C partial cat-file --batch-all-objects --batch-check="%(objectname)" >present &&
	test_grep ! "$OLD_SMALL" present &&
	test_grep ! "$OLD_BIG" present &&
	test_grep "$NEW_SMALL" present &&
	test_grep "$NEW_BIG" present &&
	test_grep "$LOCAL_BLOB" present &&
	test_grep "$OLD_COMMIT" present &&
	git -C partial fsck &&

	# Dropped promisor blobs are lazily re-fetched cleanly on demand.
	git -C partial cat-file -p "$OLD_COMMIT:file-small.txt" >refetched &&
	echo "old small content" >expect &&
	test_cmp expect refetched &&
	git -C partial cat-file -p "$OLD_COMMIT:file-big.bin" >refetched-big &&
	test-tool genrandom old-big 4096 >expect-big &&
	test_cmp expect-big refetched-big &&
	git -C partial fsck
'

test_done
