#!/bin/sh
# Install the pinned dev.7 release or a committed local checkout for this account.
set -eu
umask 022

source_mode=0
case $#:${1-} in
	0:) ;;
	1:--from-source) source_mode=1 ;;
	1:-h|1:--help)
		printf '%s\n' 'Usage: /bin/sh git-xfile-install.sh [--from-source]' \
			'Without options, install the pinned dev.7 release.' \
			'--from-source builds the committed HEAD containing this script; tracked changes must be committed first.'
		exit 0 ;;
	*) echo 'Usage: /bin/sh git-xfile-install.sh [--from-source]' >&2; exit 2 ;;
esac

commit=5927b4957536bd370783218682cae81934f5e258
checksum=77876c92a25339d37ec96e35dd09f9858f289af7f98261e01f4f509ad4599013
release_prefix=dev7-5927b495
expected='git xfile 1.4-dev.7'
base=${HOME:?HOME is required}/.local/opt/git-xfile
current=$base/current
jobs=${XFILE_BUILD_JOBS:-1}
case $jobs in
	''|*[!0-9]*) echo 'XFILE_BUILD_JOBS must be a positive integer' >&2; exit 2 ;;
	*[1-9]*) ;;
	*) echo 'XFILE_BUILD_JOBS must be a positive integer' >&2; exit 2 ;;
esac
case $HOME in /*) ;; *) echo 'HOME must be absolute' >&2; exit 2 ;; esac
platform=$(uname -s)
case $platform in
	Darwin|Linux) ;;
	*) echo 'Use macOS, Linux, or the Windows .cmd launcher with WSL 2.' >&2; exit 2 ;;
esac

# A patch applied with git am is a new committed source version. Keep its
# archive separate from the download path, and never include generated or
# untracked files. Resolve paths before changing into the build directory.
source_command() (
	unset GIT_DIR GIT_COMMON_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_EXEC_PATH \
		GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_NAMESPACE
	GIT_NO_REPLACE_OBJECTS=1
	export GIT_NO_REPLACE_OBJECTS
	"$source_git" -C "$source_root" "$@"
)
if [ "$source_mode" -eq 1 ]; then
	source_git=$(command -v git) || { echo '--from-source requires an existing Git command.' >&2; exit 2; }
	case $source_git in
		/*) ;;
		*) source_git=$(pwd -P)/$source_git ;;
	esac
	case $0 in
		/*) script_path=$0 ;;
		*) script_path=$(pwd -P)/$0 ;;
	esac
	source_root=$(CDPATH= cd -P "$(dirname "$script_path")" && pwd -P)
	if ! source_root=$(source_command rev-parse --show-toplevel 2>/dev/null) ||
	   ! commit=$(source_command rev-parse --verify 'HEAD^{commit}' 2>/dev/null) ||
	   ! source_command cat-file -e "$commit:Makefile" 2>/dev/null ||
	   ! source_command cat-file -e "$commit:builtin/xfile.c" 2>/dev/null; then
		echo '--from-source must run from the script in a committed Git XFile source checkout.' >&2
		exit 2
	fi
	if ! source_status=$(source_command status --porcelain --untracked-files=no --ignore-submodules=none); then
		echo 'Cannot check the source checkout; no installation was changed.' >&2
		exit 2
	fi
	if [ -n "$source_status" ]; then
		echo '--from-source requires a clean tracked worktree and index. Commit or save your changes, then retry. No files were changed.' >&2
		exit 2
	fi
	release_prefix=dev7-source-$commit
	printf 'Building committed local source %s; untracked files are excluded.\n' "$commit"
fi

# Git's build executes generated programs. Keep scratch on the installation
# filesystem so a read-only or noexec system temp directory is harmless.
mkdir -p "$base/releases"
scratch=$(mktemp -d "$base/releases/.build.XXXXXXXX")
scratch=$(cd "$scratch" && pwd -P)
release=
pending_link=
keep_release=0
cleanup() {
	[ -z "$pending_link" ] || rm -f -- "$pending_link"
	if [ -n "$release" ] && [ "$keep_release" -eq 0 ]; then rm -rf -- "$release"; fi
	rm -rf -- "$scratch"
}
trap cleanup 0
trap 'exit 130' INT
trap 'exit 143' TERM
cd "$scratch"
TMPDIR=$scratch
export TMPDIR
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_EXEC_PATH

# Append only this exact PATH line. Lock the file, keep existing text and follow
# a user's normal symlink to their real rc file. Never create a login file that
# would shadow an existing .bash_login or .profile.
configure_shells() (
	line='case "$PATH" in "$HOME/.local/opt/git-xfile/current/bin"|"$HOME/.local/opt/git-xfile/current/bin":*) ;; *) export PATH="$HOME/.local/opt/git-xfile/current/bin:$PATH" ;; esac'
	login="$HOME/.profile"
	for candidate in "$HOME/.bash_profile" "$HOME/.bash_login" "$HOME/.profile"; do
		if [ -f "$candidate" ]; then login=$candidate; break; fi
	done
	set -- "$login" "$HOME/.bashrc"
	zdir=${ZDOTDIR:-$HOME}
	if [ -z "${ZDOTDIR:-}" ] && command -v zsh >/dev/null 2>&1; then
		zsh -c 'print -rn -- "${ZDOTDIR:-$HOME}" > "$1"' zsh "$scratch/zdir" &&
			zdir=$(cat "$scratch/zdir")
	fi
	case $zdir in /*) ;; *) echo "Cannot resolve an absolute zsh ZDOTDIR: $zdir" >&2; return 1 ;; esac
	if [ "$platform" = Darwin ] || [ -n "${ZDOTDIR:-}" ] ||
	   command -v zsh >/dev/null 2>&1 || [ -f "$zdir/.zshrc" ]; then
		mkdir -p "$zdir"
		set -- "$@" "$zdir/.zshrc"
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
		}' "$line" "$@"
)

complete_install() (
	root=$1
	[ -f "$root/.xfile-source-commit" ] && [ "$(cat "$root/.xfile-source-commit")" = "$commit" ] &&
		[ -x "$root/bin/git" ] && [ "$("$root/bin/git" xfile --version)" = "$expected" ] || return 1
	ex=$("$root/bin/git" --exec-path) || return 1
	[ -x "$ex/git-remote-https" ] || return 1
	[ "$platform" != Darwin ] || [ -x "$ex/git-credential-osxkeychain" ]
)

linux_tools_ready() (
	for tool in cc make curl tar gzip perl sha256sum ssh; do command -v "$tool" >/dev/null 2>&1 || return 1; done
	perl -MExtUtils::MakeMaker -e 1 2>/dev/null || return 1
	cc -x c - -o "$scratch/build-check" -lcurl -lexpat -lssl -lcrypto -lz >/dev/null 2>&1 <<'C'
#include <curl/curl.h>
#include <expat.h>
#include <openssl/ssl.h>
#include <zlib.h>
int main(void) { return 0; }
C
)

if [ -e "$current" ] && [ ! -L "$current" ]; then
	echo "The XFile activation path is occupied: $current" >&2; exit 1
fi
if complete_install "$current"; then
	configure_shells
	printf 'Already installed: %s/bin/git (%s). Open a new Bash/zsh terminal to use it.\n' "$current" "$expected"
	exit 0
fi

# Check that programs can run on this volume before invoking a package manager.
printf '#!/bin/sh\nexit 0\n' > "$scratch/exec-check"
chmod 700 "$scratch/exec-check"
if ! "$scratch/exec-check"; then
	echo "This account cannot execute programs in $base/releases. Check its mount options and execution policy." >&2
	exit 1
fi

as_admin() {
	if [ "$(id -u)" -eq 0 ]; then
		"$@"
	elif command -v sudo >/dev/null 2>&1; then
		sudo "$@"
	else
		echo "An administrator must install the missing build dependencies ($1)." >&2
		return 1
	fi
}

apple_tools_ready() {
	xcode-select -p >/dev/null 2>&1 && xcrun --find clang >/dev/null 2>&1
}

if [ "$platform" = Darwin ]; then
	if ! apple_tools_ready; then
		xcode-select --install || :
		if [ -t 0 ]; then
			printf '%s' 'Complete the Apple Command Line Tools dialog, then press Return here to continue: ' >&2
			IFS= read -r answer || :
		fi
		apple_tools_ready || { echo 'Finish installing Apple Command Line Tools, then rerun this installer.' >&2; exit 1; }
	fi
elif ! linux_tools_ready; then
	if command -v apt-get >/dev/null 2>&1; then
		as_admin apt-get update
		as_admin apt-get --no-remove install -y build-essential curl tar perl ca-certificates \
			libcurl4-openssl-dev libexpat1-dev libssl-dev zlib1g-dev openssh-client
	elif command -v dnf >/dev/null 2>&1; then
		as_admin dnf install -y gcc make perl-core perl-ExtUtils-MakeMaker \
			curl tar gzip ca-certificates libcurl-devel expat-devel openssl-devel zlib-devel openssh-clients
	elif command -v apk >/dev/null 2>&1; then
		as_admin apk add build-base linux-headers perl perl-dev perl-utils \
			curl tar gzip ca-certificates curl-dev expat-dev openssl-dev zlib-dev openssh-client
	else
		echo 'Install a C toolchain, make, Perl/ExtUtils::MakeMaker, curl, gzip, tar, sha256sum, ssh, and zlib, libcurl, OpenSSL and Expat headers, then rerun.' >&2
		exit 1
	fi
	linux_tools_ready || { echo 'The C toolchain or required libraries are still unavailable.' >&2; exit 1; }
fi

if [ "$source_mode" -eq 1 ]; then
	source_command archive --format=tar --output="$scratch/source.tar" "$commit"
	src=$scratch/source
	mkdir "$src"
	tar -xf "$scratch/source.tar" -C "$src"
else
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
fi
[ -f "$src/Makefile" ] || { echo 'Unexpected source layout.' >&2; exit 1; }

release=$(mktemp -d "$base/releases/$release_prefix.XXXXXXXX")
set -- "prefix=$release" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease "GIT_BUILT_FROM_COMMIT=$commit"
# Retain a distribution-specific system configuration directory when the
# original Git can report it. Account configuration and project files stay put.
system_cfg=
old_exec=
if command -v git >/dev/null 2>&1; then
	system_cfg=$(git var GIT_CONFIG_SYSTEM 2>/dev/null) || system_cfg=
	old_exec=$(git --exec-path 2>/dev/null) || old_exec=
fi
if [ -z "$system_cfg" ] && [ -f /etc/gitconfig ]; then system_cfg=/etc/gitconfig; fi
case $system_cfg in /*/gitconfig) set -- "$@" "sysconfdir=${system_cfg%/*}" ;; esac
set -- "$@" install
if [ "$platform" = Darwin ]; then set -- "$@" install-git-credential-osxkeychain; fi
make -C "$src" -j"$jobs" "$@"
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
