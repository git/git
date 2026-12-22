#!/bin/sh

test_description='XFile direct grants to one of two paired devices'

. ./test-lib.sh

if test -n "$NO_XFILE_ENGINE"
then
	skip_all='XFile engine disabled at build time'
	test_done
fi

# Use a loopback port only on a builder that explicitly permits listeners.
if test_have_prereq MINGW || ! test_bool_env GIT_TEST_XFILE_TCP false
then
	skip_all='set GIT_TEST_XFILE_TCP=true on a builder with loopback TCP'
	test_done
fi

. "$TEST_DIRECTORY"/../xfile/tests/lib-peer.sh

test_set_port XFILE_TEST_PORT
XFILE_DEPUTY_PORT=${XFILE_DEPUTY_PORT:-29821}
test_set_port XFILE_DEPUTY_PORT
sane_unset XFILE_HOME XFILE_UNLOCK_FILE XFILE_VAULT_DIR XFILE_UNLOCK_BACKEND

test_expect_success 'three independent identities use a local origin' '
	git init --bare origin &&
	for peer in alpha beta third
	do
		mkdir -m 700 "$peer" &&
		git init "$peer/project" &&
		device "$peer" remote add origin "$PWD/origin" &&
		device "$peer" config xfile.linkBackend git &&
		device "$peer" xfile id >"$peer/id" ||
		return 1
	done &&
	profile alpha "$XFILE_TEST_PORT" beta third &&
	profile beta "$XFILE_DEPUTY_PORT" alpha &&
	profile third 29822 alpha &&
	inventory >before
'

test_expect_success 'one pinned file, sealed fetch and rejection of another paired peer' '
	echo private >alpha/project/model.step &&
	mkdir alpha/project/cad &&
	echo note >alpha/project/cad/note &&
	device alpha xfile add --local-only -- model.step &&
	device alpha xfile add --local-only -- cad &&
	expected=model.step &&
	start_link --file=model.step &&
	test_grep ! cad offered &&
	test_must_fail env HOME="$TRASH_DIRECTORY/third" git -C third/project \
		xfile clone --host=alpha --file=model.step &&
	test_path_is_missing third/project/model.step &&
	device beta xfile clone --host=alpha --file=model.step --sealed-only &&
	test_path_is_missing beta/project/model.step &&
	device beta xfile clone --host=alpha --file=model.step &&
	test_cmp alpha/project/model.step beta/project/model.step &&
	if test_have_prereq PTHREADS
	then
		test_grep -F "[beta] model.step" alpha.err &&
		test_grep "saved encrypted snapshot only" alpha.err &&
		test_grep "Checking cached snapshot" alpha.err &&
		test_grep "ready in worktree" alpha.err &&
		test_grep ! third alpha.err
	fi &&
	echo changed >alpha/project/model.step &&
	device alpha xfile add --local-only -- model.step &&
	device beta xfile list --available --json >updated &&
	test_grep ! model.step updated
'

test_expect_success 'directory grant, withdrawal and unchanged Git inventory' '
	expected=cad &&
	start_link --dir=cad &&
	test_grep ! model.step offered &&
	device beta xfile clone --dir=cad --host=alpha &&
	test_cmp alpha/project/cad/note beta/project/cad/note &&
	device alpha xfile del -- cad &&
	device beta xfile list --available --json >updated &&
	test_grep ! cad updated &&
	inventory >after &&
	test_cmp before after
'

test_expect_success PTHREADS 'link reports verified blocks only for a selected directory' '
	mkdir -p alpha/project/design/md &&
	test-tool genrandom progress 9437184 >alpha/project/design/md/draft &&
	device alpha xfile add --local-only -- design/md &&
	expected=design/md &&
	start_link --dir=design/md &&
	test_grep ! "Receiving" alpha.err &&
	device beta xfile clone --host=alpha --dir=design/md &&
	test_cmp alpha/project/design/md/draft beta/project/design/md/draft &&
	test_grep -F "[beta] design/md" alpha.err &&
	test_grep "100%.*Awaiting confirmation" alpha.err &&
	test_grep "ready in worktree" alpha.err &&
	echo local >beta/project/design/md/draft &&
	echo changed >alpha/project/design/md/draft &&
	device alpha xfile add --local-only -- design/md
'

test_expect_success PTHREADS 'link reports the receiver conflict without reporting success' '
	expected=design/md &&
	start_link --dir=design/md &&
	test_expect_code 3 env HOME="$TRASH_DIRECTORY/beta" git -C beta/project \
		xfile clone --host=alpha --dir=design/md &&
	test_grep "design/md.*conflict" alpha.err &&
	test_grep ! "ready in worktree" alpha.err &&
	test_grep local beta/project/design/md/draft
'

test_expect_success 'delegated access needs both owner grants and ends on withdrawal' '
	profile beta "$XFILE_DEPUTY_PORT" alpha third &&
	profile third 29822 alpha beta &&
	echo confidential >alpha/project/delegated &&
	test_expect_code 2 env HOME="$TRASH_DIRECTORY/alpha" git -C alpha/project \
		xfile add --to=third --serve-via=beta -- delegated &&
	device alpha xfile add --to=beta --to=third --serve-via=beta --ttl=1h -- delegated &&
	start_server alpha beta delegated xfile--service run --role=peer &&
	device beta xfile clone --host=alpha --file=delegated --sealed-only &&
	test_path_is_missing beta/project/delegated &&
	start_server beta third beta xfile--service run --role=peer &&
	device third xfile clone --host=beta --file=delegated &&
	test_cmp alpha/project/delegated third/project/delegated &&
	device alpha xfile add --local-only -- delegated &&
	test_expect_code 5 env HOME="$TRASH_DIRECTORY/third" git -C third/project \
		xfile clone --host=beta --file=delegated &&
	test_cmp alpha/project/delegated third/project/delegated &&
	inventory >after &&
	test_cmp before after
'

test_lazy_prereq XFILE_PYTHON '
	python3 -c "import socket, hashlib"
'

test_expect_success XFILE_PYTHON 'foreground cancellation reaps the isolated Git helper' '
	git init cancel &&
	git -C cancel remote add origin ssh://127.0.0.1:1/test &&
	write_script mock-ssh <<-\EOF &&
	echo $$ >"$TEST_PID" &&
	exec sleep 30
	EOF
	python3 "$TEST_DIRECTORY"/../xfile/tests/cancel.py
'

test_expect_success XFILE_PYTHON 'TURN checks authentication, cancellation, renewal and reconnect limits' '
	slow= &&
	if test_have_prereq EXPENSIVE
	then
		slow=--slow &&
		test-tool genrandom turn 1048576 >alpha/project/turn.step
	else
		test-tool genrandom turn 16384 >alpha/project/turn.step
	fi &&
	device alpha xfile add --local-only -- turn.step &&
	expected=turn.step &&
	start_link --file=turn.step &&
	python3 "$TEST_DIRECTORY"/../xfile/tests/turn.py "$XFILE_TEST_PORT" $slow &&
	test_cmp alpha/project/turn.step beta/project/turn.step &&
	inventory >after &&
	test_cmp before after
'

# Unlike the loopback-only fixtures above, pairing binds the default
# TCP listeners. Require explicit opt-in on an isolated test host.
test_lazy_prereq XFILE_PAIRING '
	test_bool_env GIT_TEST_XFILE_PAIRING false &&
	python3 -c "import pty"
'

prepare_pair () {
	for who in publisher receiver
	do
		mkdir -m 700 "$who" &&
		git init "$who/project" &&
		git -C "$who/project" remote add origin "$TRASH_DIRECTORY/origin" ||
		return 1
	done &&
	mkdir publisher/project/docs &&
	echo draft >publisher/project/docs/note &&
	HOME="$PWD/publisher" git -C publisher/project xfile add docs
}

test_expect_success XFILE_PAIRING 'first link pairs the selected device without configuration' '
	prepare_pair &&
	mkdir publisher/project/private &&
	echo model >publisher/project/model.step &&
	device publisher xfile add --local-only -- private &&
	device publisher xfile add model.step &&
	python3 "$TEST_DIRECTORY"/../xfile/tests/pair.py directory &&
	test_cmp publisher/project/docs/note receiver/project/docs/note &&
	test_path_is_missing receiver/project/private &&
	test_path_is_missing receiver/project/model.step &&
	python3 "$TEST_DIRECTORY"/../xfile/tests/pair.py file &&
	test_cmp publisher/project/model.step receiver/project/model.step &&
	inventory >after &&
	test_cmp before after
'

test_expect_success XFILE_PAIRING,PTHREADS 'link shows the paired receiver and each selected directory' '
	mkdir multi &&
	(
		cd multi &&
		prepare_pair &&
		mkdir publisher/project/extra &&
		echo second >publisher/project/extra/note &&
		HOME="$PWD/publisher" git -C publisher/project xfile add extra &&
		python3 "$TEST_DIRECTORY"/../xfile/tests/pair.py all &&
		test_cmp publisher/project/docs/note receiver/project/docs/note &&
		test_cmp publisher/project/extra/note receiver/project/extra/note
	)
'

test_expect_success XFILE_PAIRING 'a single-use invitation works without echoing the code' '
	mkdir invitation &&
	(
		cd invitation &&
		prepare_pair &&
		python3 "$TEST_DIRECTORY"/../xfile/tests/pair.py code &&
		test_cmp publisher/project/docs/note receiver/project/docs/note
	)
'

test_done
