#!/usr/bin/env bash
# Install Git XFile 1.4-dev.7 for this user. Compatible with macOS Bash 3.2.
set -euo pipefail
umask 022

commit=5927b4957536bd370783218682cae81934f5e258
checksum=77876c92a25339d37ec96e35dd09f9858f289af7f98261e01f4f509ad4599013
expected='git xfile 1.4-dev.7'
base=${HOME:?HOME is required}/.local/opt/git-xfile
current=$base/current
jobs=${XFILE_BUILD_JOBS:-1}
case $jobs in ''|0|*[!0-9]*) echo 'XFILE_BUILD_JOBS must be a positive integer' >&2; exit 2 ;; esac
case $HOME in /*) ;; *) echo 'HOME must be absolute' >&2; exit 2 ;; esac
platform=$(uname -s)
case $platform in Darwin|Linux) ;; *) echo 'Run in macOS, Linux, or a WSL 2 Linux distribution.' >&2; exit 2 ;; esac

scratch=$(mktemp -d "${TMPDIR:-/tmp}/git-xfile-install.XXXXXXXX")
scratch=$(cd "$scratch" && pwd -P)
release=
pending_link=
keep_release=0
cleanup() {
    [ -z "$pending_link" ] || rm -f -- "$pending_link"
    if [ -n "$release" ] && [ "$keep_release" -eq 0 ]; then rm -rf -- "$release"; fi
    rm -rf -- "$scratch"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
cd "$scratch"
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_EXEC_PATH

# Append only this exact PATH line. Lock the file, keep existing text and follow
# a user's normal symlink to their real rc file. Never create a login file that
# would shadow an existing .bash_login or .profile.
configure_shells() {
    local line login candidate zdir
    line='case "$PATH" in "$HOME/.local/opt/git-xfile/current/bin"|"$HOME/.local/opt/git-xfile/current/bin":*) ;; *) export PATH="$HOME/.local/opt/git-xfile/current/bin:$PATH" ;; esac'
    login="$HOME/.profile"
    for candidate in "$HOME/.bash_profile" "$HOME/.bash_login" "$HOME/.profile"; do
	if [ -f "$candidate" ]; then login=$candidate; break; fi
    done
    local files=("$login" "$HOME/.bashrc")
    zdir=${ZDOTDIR:-$HOME}
    if [ -z "${ZDOTDIR:-}" ] && command -v zsh >/dev/null 2>&1; then
	zsh -c 'print -rn -- "${ZDOTDIR:-$HOME}" > "$1"' zsh "$scratch/zdir" &&
	    zdir=$(cat "$scratch/zdir")
    fi
    case $zdir in /*) ;; *) echo "Cannot resolve an absolute zsh ZDOTDIR: $zdir" >&2; return 1 ;; esac
    if [ "$platform" = Darwin ] || [ -n "${ZDOTDIR:-}" ] ||
       command -v zsh >/dev/null 2>&1 || [ -f "$zdir/.zshrc" ]; then
	mkdir -p "$zdir"
	files+=("$zdir/.zshrc")
    fi
    perl -e '
	use strict; use warnings; use Fcntl qw(:flock);
	my $line = shift @ARGV;
	for my $path (@ARGV) {
	    open(my $fh, "+>>", $path) or die "open $path: $!";
	    flock($fh, LOCK_EX) or die "lock $path: $!";
	    seek($fh, 0, 0) or die "seek $path: $!";
	    my $seen = 0;
	    while (<$fh>) { chomp; if ($_ eq $line) { $seen=1; last; } }
	    unless ($seen) { print {$fh} "\n# Git XFile command path\n$line\n" or die "write $path: $!"; }
	    close($fh) or die "close $path: $!";
	}' "$line" "${files[@]}"
}

complete_install() {
    local root=$1 ex
    [ -f "$root/.xfile-source-commit" ] && [ "$(cat "$root/.xfile-source-commit")" = "$commit" ] &&
	[ -x "$root/bin/git" ] && [ "$("$root/bin/git" xfile --version)" = "$expected" ] || return 1
    ex=$("$root/bin/git" --exec-path) || return 1
    [ -x "$ex/git-remote-https" ] || return 1
    [ "$platform" != Darwin ] || [ -x "$ex/git-credential-osxkeychain" ]
}

linux_tools_ready() {
    local tool
    for tool in cc make curl tar perl sha256sum ssh; do command -v "$tool" >/dev/null 2>&1 || return 1; done
    perl -MExtUtils::MakeMaker -e 1 2>/dev/null || return 1
    cc -x c - -o "$scratch/build-check" -lcurl -lexpat -lssl -lcrypto -lz >/dev/null 2>&1 <<'C'
#include <curl/curl.h>
#include <expat.h>
#include <openssl/ssl.h>
#include <zlib.h>
int main(void) { return 0; }
C
}

if [ -e "$current" ] && [ ! -L "$current" ]; then
    echo "The XFile activation path is occupied: $current" >&2; exit 1
fi
if complete_install "$current"; then
    configure_shells
    printf 'Already installed: %s/bin/git (%s)\n' "$current" "$expected"
    exit 0
fi

if [ "$platform" = Darwin ]; then
    if ! xcode-select -p >/dev/null 2>&1 || ! xcrun --find clang >/dev/null 2>&1; then
	xcode-select --install || true
	echo 'Finish installing Apple Command Line Tools, then rerun this command.' >&2
	exit 1
    fi
elif ! linux_tools_ready; then
    if ! command -v apt-get >/dev/null 2>&1; then
	echo 'Install a C toolchain, make, Perl/ExtUtils::MakeMaker, curl, tar, sha256sum, ssh, and the zlib, libcurl, OpenSSL and Expat development libraries, then rerun.' >&2
	exit 1
    fi
    if [ "$(id -u)" -ne 0 ]; then
	command -v sudo >/dev/null || { echo 'Ask an administrator to install the build dependencies.' >&2; exit 1; }
    fi
    apt_as_admin() {
	if [ "$(id -u)" -eq 0 ]; then apt-get "$@"; else sudo apt-get "$@"; fi
    }
    apt_as_admin update
    apt_as_admin install -y build-essential curl tar perl ca-certificates \
	libcurl4-openssl-dev libexpat1-dev libssl-dev zlib1g-dev openssh-client
    linux_tools_ready || { echo 'Build dependency check still fails after apt-get.' >&2; exit 1; }
fi

url="https://codeload.github.com/jeq430/git/tar.gz/$commit"
curl -fLsS --retry 2 --connect-timeout 20 "$url" -o "$scratch/source.tar.gz"
if command -v sha256sum >/dev/null 2>&1; then
    got=$(sha256sum < "$scratch/source.tar.gz")
else
    got=$(shasum -a 256 < "$scratch/source.tar.gz")
fi
[ "${got%% *}" = "$checksum" ] || { echo 'Source archive SHA-256 does not match the tested dev.7 archive.' >&2; exit 1; }
tar -xzf "$scratch/source.tar.gz" -C "$scratch"
src=$scratch/git-$commit
[ -f "$src/Makefile" ] || { echo 'Unexpected source layout.' >&2; exit 1; }

mkdir -p "$base/releases"
release=$(mktemp -d "$base/releases/dev7-5927b495.XXXXXXXX")
opts=("prefix=$release" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease "GIT_BUILT_FROM_COMMIT=$commit")
# Retain a distribution-specific system configuration directory when the
# original Git can report it. Account configuration and project files stay put.
system_cfg=
old_exec=
if command -v git >/dev/null 2>&1; then
    system_cfg=$(git var GIT_CONFIG_SYSTEM 2>/dev/null) || system_cfg=
    old_exec=$(git --exec-path 2>/dev/null) || old_exec=
fi
if [ -z "$system_cfg" ] && [ -f /etc/gitconfig ]; then system_cfg=/etc/gitconfig; fi
case $system_cfg in /*/gitconfig) opts+=("sysconfdir=${system_cfg%/*}") ;; esac
targets=(install)
if [ "$platform" = Darwin ]; then targets+=(install-git-credential-osxkeychain); fi
make -C "$src" -j"$jobs" "${opts[@]}" "${targets[@]}"
# Keep package-provided credential backends that are outside PATH, e.g.
# libsecret. Preserve original ownership and the new Git's built-in helpers.
case $old_exec in
    /*)
	if [ -d "$old_exec" ] && [ -r "$old_exec" ] && [ -x "$old_exec" ]; then
	    old_exec=$(cd "$old_exec" && pwd -P)
	    new_exec=$("$release/bin/git" --exec-path)
	    for helper in "$old_exec"/git-credential-*; do
		[ -f "$helper" ] && [ -x "$helper" ] || continue
		dest="$new_exec/${helper##*/}"
		if [ ! -e "$dest" ] && [ ! -L "$dest" ]; then ln -s "$helper" "$dest"; fi
	    done
	fi
	;;
esac
printf '%s\n' "$commit" > "$release/.xfile-source-commit"
complete_install "$release" || { echo 'Installed Git failed the version or helper check.' >&2; exit 1; }

# Unique relative target and rename(2) avoid following an existing directory
# symlink, and leave the previous installation usable until validation succeeds.
leaf=${release##*/}
pending_link="$base/.current-$leaf"
ln -s "releases/$leaf" "$pending_link"
# Complete shell setup before activation, so errors leave the old target live.
configure_shells
keep_release=1
if ! perl -e 'rename($ARGV[0], $ARGV[1]) or die "activate Git XFile: $!\n"' "$pending_link" "$current"; then
    keep_release=0
    exit 1
fi
pending_link=
printf 'Installed: %s/bin/git (%s)\n' "$current" "$expected"
printf '%s\n' 'New Bash/zsh terminals select this Git. For the current terminal:'
printf '%s\n' 'export PATH="$HOME/.local/opt/git-xfile/current/bin:$PATH" && hash -r && git xfile --version'
