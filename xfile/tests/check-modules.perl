#!/usr/bin/perl
# SPDX-License-Identifier: GPL-2.0-only
# Run from the source root. Check source paths, not generated object files.
use strict;
use warnings;

sub contents {
	my ($file) = @_;
	open my $fh, '<', $file or die "$file: $!";
	local $/;
	return scalar <$fh>;
}

my $make = contents('Makefile');
my $meson = contents('meson.build');
my @modules = qw(cli core crypto identity protect tests transport vault);
for my $module (@modules) {
	my @sources = glob "xfile/$module/*.c";
	die "no sources for $module\n" unless @sources;
	for my $file (@sources) {
		(my $obj = $file) =~ s/\.c$/.o/;
		die "$file missing from Makefile\n" unless $make =~ /\Q$obj\E$/m;
		die "$file missing from meson.build\n" unless $meson =~ /'\Q$file\E'/;
	}
	for my $file (@sources, glob "xfile/$module/*.h") {
		my $text = contents($file);
		while ($text =~ /^#\s*include\s+"(xfile\/([^\/]+)\/([^"]+))"/mg) {
			my ($target, $owner, $name) = ($1, $2, $3);
			die "$file: missing $target\n" unless -f $target;
			next if $owner eq $module;
			die "$file includes private $target\n"
				if $name =~ /(?:-internal|_int)\.h$/;
			die "$file should not depend on $target\n"
				if $owner eq 'cli' || $module eq 'crypto' ||
				   ($module eq 'identity' && $owner eq 'transport') ||
				   ($module eq 'transport' && $owner eq 'vault' && $name ne 'stream.h') ||
				   ($module eq 'cli' && $owner eq 'vault');
		}
		die "$file bypasses Core pairing or grant validation\n"
			if $module eq 'cli' && $text =~ /\b(?:xp_pair_(?:check|merge)|xp_load_profile|xfile_resolve_grants|xv_pair_grant|xfile_link_binding|xfile_local_record|xg_list|xl_project)\b/;
		die "$file bypasses the device key handle\n"
			if $module ne 'identity' && $text =~ /\bxp_load_secret\b/;
		die "$file passes a raw device key\n"
			if $module eq 'transport' && $file =~ /\.h$/ &&
			   $text =~ /unsigned char (?:secret|sk|server_secret)\[32\]/;
		die "$file leaks the vault context\n"
			if $module eq 'transport' && $text =~ /\bstruct xv_(?:store|ctx)\b/;
	}
}

for my $file (qw(builtin/checkout.c builtin/clean.c builtin/update-index.c
		 entry.c read-cache.c repository.c unpack-trees.c)) {
	my $text = contents($file);
	die "$file bypasses the protection interface\n"
		if $text =~ /^#\s*include\s+"xfile\/(?!protect\/protect\.h")/m;
}
