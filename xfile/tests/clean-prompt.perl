# SPDX-License-Identifier: GPL-2.0-only
# Wait for the real prompt before publishing a worktree protection rule.
use strict;
use warnings;
use IPC::Open2;
my $pid = open2(my $from, my $to, "git", "-C", "sub", "clean", "-ix", "--", "aaa", "z");
alarm 30;
local $/ = "> ";
my $prompt = <$from>;
die "no prompt" unless defined $prompt && $prompt =~ /> $/;
open my $file, ">", ".git/xfile-protected.lock" or die $!;
print $file "sub/z\n" or die $!;
close $file or die $!;
rename ".git/xfile-protected.lock", ".git/xfile-protected" or die $!;
print $to "1\n" or die $!;
close $to or die $!;
while (<$from>) { print; }
waitpid($pid, 0) == $pid or die $!;
exit($? >> 8);
