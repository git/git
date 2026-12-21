# Shared helpers for isolated, loopback-only XFile peers.

device () {
	name=$1 &&
	shift &&
	HOME="$TRASH_DIRECTORY/$name" git -C "$name/project" "$@"
}

inventory () {
	for peer in alpha beta third
	do
		device "$peer" for-each-ref &&
		device "$peer" ls-files --stage &&
		device "$peer" cat-file --batch-all-objects --batch-check ||
		return 1
	done &&
	git -C origin for-each-ref &&
	git -C origin cat-file --batch-all-objects --batch-check
}

profile () {
	local who="$1" port="$2" peer endpoint &&
	shift 2 &&
	(
		umask 077 &&
		echo "workspace 00112233445566778899aabbccddeeff" &&
		echo "name $who" &&
		echo "root $(cd "$who/project" && pwd -P)" &&
		echo "listen tcp:127.0.0.1:$port" &&
		for peer
		do
			case "$peer" in
			alpha) endpoint=$XFILE_TEST_PORT ;;
			beta) endpoint=$XFILE_DEPUTY_PORT ;;
			third) endpoint=29822 ;;
			esac &&
			echo "peer $peer $(cat "$peer/id") tcp:127.0.0.1:$endpoint" ||
			exit 1
		done
	) >"$who/profile.tmp" &&
	chmod 600 "$who/profile.tmp" &&
	device "$who" xfile--service config import --file "$TRASH_DIRECTORY/$who/profile.tmp"
}

start_server () {
	local server="$1" client="$2" match="$3" pid attempt &&
	shift 3 || return 1
	HOME="$TRASH_DIRECTORY/$server" "$GIT_EXEC_PATH/git" -C "$server/project" \
		"$@" >"$server.out" 2>"$server.err" &
	pid=$! &&
	test_when_finished "kill $pid && { wait $pid || :; }" &&
	for attempt in 1 2 3 4 5
	do
		kill -0 "$pid" || return 1
		if device "$client" xfile list --available --json >offered &&
		   grep "$match" offered
		then
			return 0
		fi
		sleep 1
	done &&
	return 1
}

start_link () {
	start_server alpha beta "$expected" xfile link "$@" --to=beta
}
