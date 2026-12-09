#!/bin/sh
# Local reproducible acceptance; documentation names optional physical-host gates.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
tree=$(CDPATH= cd -- "$here/../.." && pwd)
candidate=${1:-"$tree/git"}
case "$candidate" in /*) ;; *) candidate=$(pwd)/$candidate ;; esac
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ccbin=${CC:-cc}
"$ccbin" -std=c99 -O2 -I"$tree/xfile" "$tree/xfile/xfcrypto.c" "$here/tests/crypto_vectors.c" -o "$tmp/vectors"
"$tmp/vectors"
"$ccbin" -std=c99 -O2 -pthread -I"$tree/xfile" "$tree/xfile/xfrate.c" "$here/tests/rate_test.c" -o "$tmp/rate"
mkdir -m 700 "$tmp/slots"
(cd "$tmp/slots" && "$tmp/rate")
"$ccbin" -std=c99 -O2 -I"$tree/xfile" "$tree/xfile/xfprofile.c" "$tree/xfile/xfcrypto.c" \
    "$here/tests/keychain_policy.c" -o "$tmp/key-policy"
mkdir -m 700 "$tmp/key-test"
(cd "$tmp/key-test" && "$tmp/key-policy")
set --
if test "$(uname -s)" = Linux
then set -- -DXF_TEST_EXCHANGE_CRASH -Wl,--wrap=syscall
fi
"$ccbin" -std=c99 -O2 -I"$tree/xfile" "$@" "$tree/xfile/xfvault.c" "$tree/xfile/xfcrypto.c" "$tree/xfile/xfunicode.c" "$tree/xfile/xfaudit.c" \
    "$here/tests/vault_test.c" -o "$tmp/vault"
mkdir "$tmp/run"
(cd "$tmp/run" && "$tmp/vault")
set -- "$tree/xfile/xfvault.c" "$tree/xfile/xfcrypto.c" "$tree/xfile/xfunicode.c" "$tree/xfile/xfaudit.c"
"$ccbin" -std=c99 -O2 -fPIC -shared -I"$tree/xfile" "$@" -o "$tmp/storage.so"
python3 "$here/tests/unicode_paths.py" "$tmp/storage.so"
python3 "$here/tests/vault_portability.py" "$tmp/storage.so"
if test "$(uname -s)" = Linux
then
	"$ccbin" -std=c99 -O2 -DXF_TEST_AUDIT_CRASH -Wl,--wrap=renameat -I"$tree/xfile" \
	    "$@" "$here/tests/audit_crash.c" -o "$tmp/audit-crash"
	mkdir -m 700 "$tmp/audit-dir"
	(cd "$tmp/audit-dir" && "$tmp/audit-crash")
fi
if test "$(uname -s)" = Linux
then
	"$ccbin" -std=c99 -O2 -DXF_TEST_PAIR_CRASH -Wl,--wrap=renameat -I"$tree/xfile" \
		"$@" "$here/tests/pair_transactions.c" -o "$tmp/pair-tx"
else
	"$ccbin" -std=c99 -O2 -I"$tree/xfile" "$@" "$here/tests/pair_transactions.c" -o "$tmp/pair-tx"
fi
mkdir -m 700 "$tmp/pair-dir"
(cd "$tmp/pair-dir" && "$tmp/pair-tx")
if test -x "$tree/t/helper/test-tool"
then
	python3 "$here/tests/stun.py" "$tree/t/helper/test-tool"
else
	echo "SKIP native STUN fixture: run make all in the source checkout to build t/helper/test-tool"
fi
for t in pick_directories invitations link git_rendezvous publisher_startup automatic_link directed_file bulletin_security publisher_reconnect auto_init e2e publish_lock namespace routes peer_resume offline_cache delegate peer_profiles lan_discovery
do
	python3 "$here/tests/$t.py" "$candidate"
done
