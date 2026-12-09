#!/bin/sh

# Helper functions for testing commit-graphs.

# Initialize OID cache with oid_version
test_oid_cache <<-EOF
oid_version sha1:1
oid_version sha256:2
EOF

graph_git_two_modes() {
	git -c core.commitGraph=true $1 >output &&
	git -c core.commitGraph=false $1 >expect &&
	test_cmp expect output
}

# graph_git_behavior <name> <directory> <branch> <compare>
#
# Ensures that a handful of traversal operations produce the same
# results with and without the commit-graph in use.
#
# NOTE: it is a bug to call this function with <directory> containing
# any characters in $IFS.
graph_git_behavior() {
	MSG=$1
	DIR=$2
	BRANCH=$3
	COMPARE=$4
	test_expect_success "check normal git operations: $MSG" '
		graph_git_two_modes "${DIR:+-C $DIR} log --oneline $BRANCH" &&
		graph_git_two_modes "${DIR:+-C $DIR} log --topo-order $BRANCH" &&
		graph_git_two_modes "${DIR:+-C $DIR} log --graph $COMPARE..$BRANCH" &&
		graph_git_two_modes "${DIR:+-C $DIR} branch -vv" &&
		graph_git_two_modes "${DIR:+-C $DIR} merge-base -a $BRANCH $COMPARE"
	'
}

# graph_read_expect <commits> [<options>...]
#
# Ensure that the commit graph exists and that it contains the specified number
# of commits. Supported options:
#
#   -C <path>: Read the commit graph from the given repository.
#
#   -c <chunks>: Require the space-separated list of chunks to exist.
#
#   -v <version>: Require the specified generation version.
#
#   -o <options>: Require the space-separated list of options to exist.
#
#   -l <layers>: Require the chained commit graph to have the number of
#                specified layers.
graph_read_expect () {
	OPTIONAL=""
	NUM_CHUNKS=3
	DIR="."
	GENERATION_VERSION=2
	OPTIONS=
	LAYERS=1
	COMMITS=$1
	shift

	while test "$#" != 0
	do
		case "$1" in
		-C)
			DIR="$2"
			shift
			;;
		-c)
			OPTIONAL="$OPTIONAL $2"
			NUM_CHUNKS=$(($NUM_CHUNKS + $(echo "$2" | wc -w)))
			shift
			;;
		-v)
			GENERATION_VERSION="$2"
			shift
			;;
		-o)
			OPTIONS=" $2"
			shift
			;;
		-l)
			LAYERS="$2"
			if test "$2" -gt 1
			then
				OPTIONAL=" base_graphs$OPTIONAL"
				NUM_CHUNKS=$(($NUM_CHUNKS + 1))
			fi
			shift
			;;
		*)
			BUG "unknown argument for graph_read_expect: $1"
			;;
		esac
		shift
	done

	if test "$GENERATION_VERSION" -gt 1
	then
		OPTIONS="$OPTIONS read_generation_data"
	fi

	cat >"$DIR/expect" <<-EOF
	header: 43475048 1 $(test_oid oid_version) $NUM_CHUNKS $(($LAYERS - 1))
	num_commits: $COMMITS
	layers: $LAYERS
	chunks: oid_fanout oid_lookup commit_metadata$OPTIONAL
	options:$OPTIONS
	EOF
	(
		cd "$DIR" &&
		test-tool read-graph >output &&
		test_cmp expect output
	)
}
