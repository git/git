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
set --
if test "$(uname -s)" = Linux
then set -- -DXF_TEST_EXCHANGE_CRASH -Wl,--wrap=syscall
fi
"$ccbin" -std=c99 -O2 -I"$tree/xfile" "$@" "$tree/xfile/xfvault.c" "$tree/xfile/xfcrypto.c" \
    "$here/tests/vault_test.c" -o "$tmp/vault"
mkdir "$tmp/run"
(cd "$tmp/run" && "$tmp/vault")
for t in e2e namespace routes peer_resume offline_cache delegate peer_profiles lan_discovery
do
	python3 "$here/tests/$t.py" "$candidate"
done
