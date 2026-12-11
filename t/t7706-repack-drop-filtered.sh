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

test_expect_success '--drop-filtered refuses to drop an index-referenced blob' '
	# Create a large blob, add it to the index and make it a promisor object
	# so the index references it and enumeration picks it up.
	test-tool genrandom idx 4096 >repo/tracked-big.bin &&
	git -C repo add tracked-big.bin &&
	OID=$(git -C repo rev-parse :tracked-big.bin) &&
	printf "%s\n" "$OID" | pack_as_from_promisor >/dev/null &&
	delete_object repo "$OID" &&

	test_must_fail git -C repo -c repack.writeBitmaps=false \
		repack --drop-filtered --filter=blob:limit=1k --dry-run -a 2>err &&
	test_grep "referenced by the current index" err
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

test_done
