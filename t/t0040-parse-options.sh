#!/bin/sh
#
# Copyright (c) 2007 Johannes Schindelin
#

test_description='our own option parser'

. ./test-lib.sh

cat >expect-part1 <<\EOF
usage: test-tool parse-options <options>

    A helper function for the parse-options API.

    --[no-]yes            get a boolean
    -D, --no-doubt        begins with 'no-'
    --doubt               opposite of --no-doubt
    -B, --no-fear         be brave
    -b, --[no-]boolean    increment by one
    -4, --[no-]or4        bitwise-or boolean with ...0100
    --[no-]neg-or4        same as --no-or4

    -i, --[no-]integer <n>
                          get a integer
    --[no-]i16 <n>        get a 16 bit integer
    -j <n>                get a integer, too
    -u, --unsigned <n>    get an unsigned integer
    --u16 <n>             get a 16 bit unsigned integer
    -J, --[no-]jobs <n>   get a number of jobs
    --[no-]set23          set integer to 23
    --mode1               set integer to 1 (cmdmode option)
    --mode2               set integer to 2 (cmdmode option)
    --[no-]mode34 (3|4)   set integer to 3 or 4 (cmdmode option)
    -L, --[no-]length <str>
                          get length of <str>
    -F, --[no-]file <file>
                          set file to <file>

String options
    -s, --[no-]string <string>
                          get a string
    --[no-]string2 <str>  get another string
    --[no-]st <st>        get another string (pervert ordering)
    -o <str>              get another string
EOF

cat >expect-part2 <<\EOF
    --longhelp            help text of this entry
                          spans multiple lines
    --[no-]list <str>     add str to list

Magic arguments
    -NUM                  set integer to NUM
    +                     same as -b
    --ambiguous           positive ambiguity
    --no-ambiguous        negative ambiguity

Standard options
    --[no-]abbrev[=<n>]   use <n> digits to display object names
    -v, --[no-]verbose    be verbose
    -n, --[no-]dry-run    dry run
    -q, --[no-]quiet      be quiet
    --[no-]expect <string>
                          expected output in the variable dump

Alias
    -A, --[no-]alias-source <string>
                          get a string
    -Z, --[no-]alias-target <string>
                          alias of --alias-source

EOF

cat >expect-noop <<\EOF
    --[no-]obsolete       no-op (backward compatibility)
EOF

cat >expect-hidden <<\EOF
Hidden options
    --[no-]hidden-bool    get a boolean
    -k, --[no-]hidden-integer <n>
                          get a integer

EOF

test_expect_success 'test help' '
	cat expect-part1 expect-part2 >expect &&
	test-tool parse-options -h >output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

test_expect_success 'test --help-all shows hidden group and options' '
	cat expect-part1 expect-noop expect-part2 expect-hidden >expect-help-all &&
	test-tool parse-options --help-all >output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect-help-all output
'

mv expect expect.err

check () {
	what="$1" &&
	shift &&
	expect="$1" &&
	shift &&
	test-tool parse-options --expect="$what $expect" "$@"
}

check_unknown_i18n() {
	case "$1" in
	--*)
		echo error: unknown option \`${1#--}\' >expect ;;
	-*)
		echo error: unknown switch \`${1#-}\' >expect ;;
	esac &&
	cat expect.err >>expect &&
	test_must_fail test-tool parse-options $* >output 2>output.err &&
	test_must_be_empty output &&
	test_cmp expect output.err
}

test_expect_success 'OPT_BOOL() #1' 'check boolean: 1 --yes'
test_expect_success 'OPT_BOOL() #2' 'check boolean: 1 --no-doubt'
test_expect_success 'OPT_BOOL() #3' 'check boolean: 1 -D'
test_expect_success 'OPT_BOOL() #4' 'check boolean: 1 --no-fear'
test_expect_success 'OPT_BOOL() #5' 'check boolean: 1 -B'

test_expect_success 'OPT_BOOL() is idempotent #1' 'check boolean: 1 --yes --yes'
test_expect_success 'OPT_BOOL() is idempotent #2' 'check boolean: 1 -DB'

test_expect_success 'OPT_BOOL() negation #1' 'check boolean: 0 -D --no-yes'
test_expect_success 'OPT_BOOL() negation #2' 'check boolean: 0 -D --no-no-doubt'

test_expect_success 'OPT_BOOL() no negation #1' 'check_unknown_i18n --fear'
test_expect_success 'OPT_BOOL() no negation #2' 'check_unknown_i18n --no-no-fear'

test_expect_success 'OPT_BOOL() positivation' 'check boolean: 0 -D --doubt'

test_expect_success 'OPT_INTEGER() negative' 'check integer: -2345 -i -2345'
test_expect_success 'OPT_INTEGER() kilo' 'check integer: 239616 -i 234k'
test_expect_success 'OPT_INTEGER() negative kilo' 'check integer: -239616 -i -234k'

test_expect_success 'OPT_UNSIGNED() simple' '
	check unsigned: 2345678 -u 2345678
'

test_expect_success 'OPT_UNSIGNED() kilo' '
	check unsigned: 239616 -u 234k
'

test_expect_success 'OPT_UNSIGNED() mega' '
	check unsigned: 104857600 -u 100m
'

test_expect_success 'OPT_UNSIGNED() giga' '
	check unsigned: 1073741824 -u 1g
'

test_expect_success 'OPT_UNSIGNED() 3giga' '
	check unsigned: 3221225472 -u 3g
'

test_expect_success 'OPT__JOBS() simple' '
	check jobs: 8 --jobs=8
'

test_expect_success 'OPT__JOBS() short' '
	check jobs: 3 -J 3
'

test_expect_success 'OPT__JOBS() zero' '
	check jobs: 0 --jobs=0
'

test_expect_success 'OPT__JOBS() reads the value in base 10' '
	check jobs: 10 --jobs=010 &&
	test_must_fail test-tool parse-options --jobs=0x10 >out 2>err &&
	test_grep "invalid value for ${SQ}--jobs${SQ}: ${SQ}0x10${SQ}" err &&
	test_must_be_empty out
'

test_expect_success 'OPT__JOBS() rejects a unit suffix' '
	test_must_fail test-tool parse-options --jobs=2k >out 2>err &&
	test_grep "invalid value for ${SQ}--jobs${SQ}: ${SQ}2k${SQ}" err &&
	test_must_be_empty out
'

test_expect_success 'OPT__JOBS() negated' '
	check jobs: 1 --jobs=8 --no-jobs
'

test_expect_success 'OPT__JOBS() rejects a negative value' '
	test_must_fail test-tool parse-options --jobs=-1 >out 2>err &&
	test_grep "${SQ}--jobs${SQ} cannot be negative" err &&
	test_must_be_empty out
'

test_expect_success 'OPT__JOBS() rejects a value that is not an int' '
	test_must_fail test-tool parse-options --jobs=abc >out 2>err &&
	test_grep "invalid value for ${SQ}--jobs${SQ}: ${SQ}abc${SQ}" err &&
	test_must_be_empty out &&
	test_must_fail test-tool parse-options --jobs=3000000000 >out 2>err &&
	test_grep "invalid value for ${SQ}--jobs${SQ}: ${SQ}3000000000${SQ}" err &&
	test_must_be_empty out
'

cat >expect <<\EOF
boolean: 2
integer: 1729
i16: 0
unsigned: 16384
u16: 0
jobs: 0
timestamp: 0
string: 123
abbrev: 7
verbose: 2
quiet: 0
dry run: yes
file: prefix/my.file
EOF

test_expect_success 'short options' '
	test-tool parse-options -s123 -b -i 1729 -u 16k -b -vv -n -F my.file \
	>output 2>output.err &&
	test_cmp expect output &&
	test_must_be_empty output.err
'

cat >expect <<\EOF
boolean: 2
integer: 1729
i16: 9000
unsigned: 16384
u16: 32768
jobs: 0
timestamp: 0
string: 321
abbrev: 10
verbose: 2
quiet: 0
dry run: no
file: prefix/fi.le
EOF

test_expect_success 'long options' '
	test-tool parse-options --boolean --integer 1729 --i16 9000 --unsigned 16k \
		--u16 32k --boolean --string2=321 --verbose --verbose --no-dry-run \
		--abbrev=10 --file fi.le --obsolete \
		>output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

test_expect_success 'abbreviate to something longer than SHA1 length' '
	cat >expect <<-EOF &&
	boolean: 0
	integer: 0
	i16: 0
	unsigned: 0
	u16: 0
	jobs: 0
	timestamp: 0
	string: (not set)
	abbrev: 100
	verbose: -1
	quiet: 0
	dry run: no
	file: (not set)
	EOF
	test-tool parse-options --abbrev=100 >output &&
	test_cmp expect output
'

test_expect_success 'missing required value' '
	cat >expect <<-\EOF &&
	error: switch `s'\'' requires a value
	EOF
	test_expect_code 129 test-tool parse-options -s 2>actual &&
	test_cmp expect actual &&

	cat >expect <<-\EOF &&
	error: option `string'\'' requires a value
	EOF
	test_expect_code 129 test-tool parse-options --string 2>actual &&
	test_cmp expect actual &&

	cat >expect <<-\EOF &&
	error: option `file'\'' requires a value
	EOF
	test_expect_code 129 test-tool parse-options --file 2>actual &&
	test_cmp expect actual
'

test_expect_success 'superfluous value provided: boolean' '
	cat >expect <<-\EOF &&
	error: option `yes'\'' takes no value
	EOF
	test_expect_code 129 test-tool parse-options --yes=hi 2>actual &&
	test_cmp expect actual &&

	cat >expect <<-\EOF &&
	error: option `no-yes'\'' takes no value
	EOF
	test_expect_code 129 test-tool parse-options --no-yes=hi 2>actual &&
	test_cmp expect actual
'

test_expect_success 'superfluous value provided: boolean, abbreviated' '
	cat >expect <<-\EOF &&
	error: option `yes'\'' takes no value
	EOF
	test_expect_code 129 env GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --ye=hi 2>actual &&
	test_cmp expect actual &&

	cat >expect <<-\EOF &&
	error: option `no-yes'\'' takes no value
	EOF
	test_expect_code 129 env GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --no-ye=hi 2>actual &&
	test_cmp expect actual
'

test_expect_success 'superfluous value provided: cmdmode' '
	cat >expect <<-\EOF &&
	error: option `mode1'\'' takes no value
	EOF
	test_expect_code 129 test-tool parse-options --mode1=hi 2>actual &&
	test_cmp expect actual
'

cat >expect <<\EOF
boolean: 1
integer: 13
i16: 0
unsigned: 0
u16: 0
jobs: 0
timestamp: 0
string: 123
abbrev: 7
verbose: -1
quiet: 0
dry run: no
file: (not set)
arg 00: a1
arg 01: b1
arg 02: --boolean
EOF

test_expect_success 'intermingled arguments' '
	test-tool parse-options a1 --string 123 b1 --boolean -j 13 -- --boolean \
		>output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

cat >expect <<\EOF
boolean: 0
integer: 2
i16: 0
unsigned: 0
u16: 0
jobs: 0
timestamp: 0
string: (not set)
abbrev: 7
verbose: -1
quiet: 0
dry run: no
file: (not set)
EOF

test_expect_success 'unambiguously abbreviated option' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --int 2 --boolean --no-bo >output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

test_expect_success 'unambiguously abbreviated option with "="' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --expect="integer: 2" --int=2
'

test_expect_success 'ambiguously abbreviated option' '
	test_expect_code 129 env GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --strin 123
'

test_expect_success 'non ambiguous option (after two options it abbreviates)' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --expect="string: 123" --st 123
'

test_expect_success 'Alias options do not contribute to abbreviation' '
	test-tool parse-options --alias-source 123 >output &&
	test_grep "^string: 123" output &&
	test-tool parse-options --alias-target 123 >output &&
	test_grep "^string: 123" output &&
	test_must_fail test-tool parse-options --alias &&
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --alias 123 >output &&
	test_grep "^string: 123" output
'

cat >typo.err <<\EOF
error: did you mean `--boolean` (with two dashes)?
EOF

test_expect_success 'detect possible typos' '
	test_must_fail test-tool parse-options -boolean >output 2>output.err &&
	test_must_be_empty output &&
	test_cmp typo.err output.err
'

cat >typo.err <<\EOF
error: did you mean `--ambiguous` (with two dashes)?
EOF

test_expect_success 'detect possible typos' '
	test_must_fail test-tool parse-options -ambiguous >output 2>output.err &&
	test_must_be_empty output &&
	test_cmp typo.err output.err
'

cat >expect <<\EOF
Callback: "four", 0
boolean: 5
integer: 4
i16: 0
unsigned: 0
u16: 0
jobs: 0
timestamp: 0
string: (not set)
abbrev: 7
verbose: -1
quiet: 0
dry run: no
file: (not set)
EOF

test_expect_success 'OPT_CALLBACK() and OPT_BIT() work' '
	test-tool parse-options --length=four -b -4 >output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

test_expect_success 'OPT_CALLBACK() and callback errors work' '
	test_must_fail test-tool parse-options --no-length >output 2>output.err &&
	test_must_be_empty output &&
	test_must_be_empty output.err
'

cat >expect <<\EOF
boolean: 1
integer: 23
i16: 0
unsigned: 0
u16: 0
jobs: 0
timestamp: 0
string: (not set)
abbrev: 7
verbose: -1
quiet: 0
dry run: no
file: (not set)
EOF

test_expect_success 'OPT_BIT() and OPT_SET_INT() work' '
	test-tool parse-options --set23 -bbbbb --no-or4 >output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

test_expect_success 'OPT_NEGBIT() and OPT_SET_INT() work' '
	test-tool parse-options --set23 -bbbbb --neg-or4 >output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

test_expect_success 'OPT_BIT() works' '
	test-tool parse-options --expect="boolean: 6" -bb --or4
'

test_expect_success 'OPT_NEGBIT() works' '
	test-tool parse-options --expect="boolean: 6" -bb --no-neg-or4
'

test_expect_success 'OPT_CMDMODE() works' '
	test-tool parse-options --expect="integer: 1" --mode1 &&
	test-tool parse-options --expect="integer: 3" --mode34=3
'

test_expect_success 'OPT_CMDMODE() detects incompatibility (1)' '
	test_must_fail test-tool parse-options --mode1 --mode2 >output 2>output.err &&
	test_must_be_empty output &&
	test_grep "mode1" output.err &&
	test_grep "mode2" output.err &&
	test_grep "cannot be used together" output.err
'

test_expect_success 'OPT_CMDMODE() detects incompatibility (2)' '
	test_must_fail test-tool parse-options --set23 --mode2 >output 2>output.err &&
	test_must_be_empty output &&
	test_grep "mode2" output.err &&
	test_grep "set23" output.err &&
	test_grep "cannot be used together" output.err
'

test_expect_success 'OPT_CMDMODE() detects incompatibility (3)' '
	test_must_fail test-tool parse-options --mode2 --set23 >output 2>output.err &&
	test_must_be_empty output &&
	test_grep "mode2" output.err &&
	test_grep "set23" output.err &&
	test_grep "cannot be used together" output.err
'

test_expect_success 'OPT_CMDMODE() detects incompatibility (4)' '
	test_must_fail test-tool parse-options --mode2 --mode34=3 \
		>output 2>output.err &&
	test_must_be_empty output &&
	test_grep "mode2" output.err &&
	test_grep "mode34.3" output.err &&
	test_grep "cannot be used together" output.err
'

test_expect_success 'OPT_COUNTUP() with PARSE_OPT_NODASH works' '
	test-tool parse-options --expect="boolean: 6" + + + + + +
'

test_expect_success 'OPT_NUMBER_CALLBACK() works' '
	test-tool parse-options --expect="integer: 12345" -12345
'

cat >expect <<\EOF
boolean: 0
integer: 0
i16: 0
unsigned: 0
u16: 0
jobs: 0
timestamp: 0
string: (not set)
abbrev: 7
verbose: -1
quiet: 0
dry run: no
file: (not set)
EOF

test_expect_success 'negation of OPT_NONEG flags is not ambiguous' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool parse-options --no-ambig >output 2>output.err &&
	test_must_be_empty output.err &&
	test_cmp expect output
'

cat >>expect <<\EOF
list: foo
list: bar
list: baz
EOF
test_expect_success '--list keeps list of strings' '
	test-tool parse-options --list foo --list=bar --list=baz >output &&
	test_cmp expect output
'

test_expect_success '--no-list resets list' '
	test-tool parse-options --list=other --list=irrelevant --list=options \
		--no-list --list=foo --list=bar --list=baz >output &&
	test_cmp expect output
'

test_expect_success 'multiple quiet levels' '
	test-tool parse-options --expect="quiet: 3" -q -q -q
'

test_expect_success 'multiple verbose levels' '
	test-tool parse-options --expect="verbose: 3" -v -v -v
'

test_expect_success '--no-quiet sets --quiet to 0' '
	test-tool parse-options --expect="quiet: 0" --no-quiet
'

test_expect_success '--no-quiet resets multiple -q to 0' '
	test-tool parse-options --expect="quiet: 0" -q -q -q --no-quiet
'

test_expect_success '--no-verbose sets verbose to 0' '
	test-tool parse-options --expect="verbose: 0" --no-verbose
'

test_expect_success '--no-verbose resets multiple verbose to 0' '
	test-tool parse-options --expect="verbose: 0" -v -v -v --no-verbose
'

test_expect_success 'GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS works' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
		test-tool parse-options --ye &&
	test_must_fail env GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=true \
		test-tool parse-options --ye
'

test_expect_success '--end-of-options treats remainder as args' '
	test-tool parse-options \
	    --expect="verbose: -1" \
	    --expect="arg 00: --verbose" \
	    --end-of-options --verbose
'

test_expect_success 'KEEP_DASHDASH works' '
	test-tool parse-options-flags --keep-dashdash cmd --opt=1 -- --opt=2 --unknown >actual &&
	cat >expect <<-\EOF &&
	opt: 1
	arg 00: --
	arg 01: --opt=2
	arg 02: --unknown
	EOF
	test_cmp expect actual
'

test_expect_success 'KEEP_ARGV0 works' '
	test-tool parse-options-flags --keep-argv0 cmd arg0 --opt=3 >actual &&
	cat >expect <<-\EOF &&
	opt: 3
	arg 00: cmd
	arg 01: arg0
	EOF
	test_cmp expect actual
'

test_expect_success 'STOP_AT_NON_OPTION works' '
	test-tool parse-options-flags --stop-at-non-option cmd --opt=4 arg0 --opt=5 --unknown >actual &&
	cat >expect <<-\EOF &&
	opt: 4
	arg 00: arg0
	arg 01: --opt=5
	arg 02: --unknown
	EOF
	test_cmp expect actual
'

test_expect_success 'KEEP_UNKNOWN_OPT works' '
	test-tool parse-options-flags --keep-unknown-opt cmd --unknown=1 --opt=6 -u2 >actual &&
	cat >expect <<-\EOF &&
	opt: 6
	arg 00: --unknown=1
	arg 01: -u2
	EOF
	test_cmp expect actual
'

test_expect_success 'NO_INTERNAL_HELP works for -h' '
	test_expect_code 129 test-tool parse-options-flags --no-internal-help cmd -h 2>err &&
	test_grep "^error: unknown switch \`h$SQ" err &&
	test_grep "^usage: " err
'

for help_opt in help help-all
do
	test_expect_success "NO_INTERNAL_HELP works for --$help_opt" "
		test_expect_code 129 test-tool parse-options-flags --no-internal-help cmd --$help_opt 2>err &&
		test_grep '^error: unknown option \`'$help_opt\' err &&
		test_grep '^usage: ' err
	"
done

test_expect_success 'KEEP_UNKNOWN_OPT | NO_INTERNAL_HELP works' '
	test-tool parse-options-flags --keep-unknown-opt --no-internal-help cmd -h --help --help-all >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	arg 00: -h
	arg 01: --help
	arg 02: --help-all
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - usage lists subcommands with help text under their group' '
	test-tool parse-subcommand cmd -h >actual &&
	cat >expect <<-\EOF &&
	usage: <...> cmd subcmd-one
	   or: <...> cmd subcmd-two

	Subcommands
	    subcmd-one            the first subcommand

	Options
	    -o, --[no-]opt <n>    an integer option

	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - no subcommand shows error and usage' '
	test_expect_code 129 test-tool parse-subcommand cmd 2>err &&
	test_grep "^error: need a subcommand" err &&
	test_grep ^usage: err
'

test_expect_success 'subcommand - subcommand after -- shows error and usage' '
	test_expect_code 129 test-tool parse-subcommand cmd -- subcmd-one 2>err &&
	test_grep "^error: need a subcommand" err &&
	test_grep ^usage: err
'

test_expect_success 'subcommand - subcommand after --end-of-options shows error and usage' '
	test_expect_code 129 test-tool parse-subcommand cmd --end-of-options subcmd-one 2>err &&
	test_grep "^error: need a subcommand" err &&
	test_grep ^usage: err
'

test_expect_success 'subcommand - unknown subcommand shows error and usage' '
	test_expect_code 129 test-tool parse-subcommand cmd nope 2>err &&
	test_grep "^error: unknown subcommand: \`nope$SQ" err &&
	test_grep ^usage: err
'

test_expect_success 'subcommand - subcommands cannot be abbreviated' '
	test_expect_code 129 test-tool parse-subcommand cmd subcmd-o 2>err &&
	test_grep "^error: unknown subcommand: \`subcmd-o$SQ$" err &&
	test_grep ^usage: err
'

test_expect_success 'subcommand - no negated subcommands' '
	test_expect_code 129 test-tool parse-subcommand cmd no-subcmd-one 2>err &&
	test_grep "^error: unknown subcommand: \`no-subcmd-one$SQ" err &&
	test_grep ^usage: err
'

test_expect_success 'subcommand - simple' '
	test-tool parse-subcommand cmd subcmd-two >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_two
	arg 00: subcmd-two
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - stop parsing at the first subcommand' '
	test-tool parse-subcommand cmd --opt=1 subcmd-two subcmd-one --opt=2 >actual &&
	cat >expect <<-\EOF &&
	opt: 1
	fn: subcmd_two
	arg 00: subcmd-two
	arg 01: subcmd-one
	arg 02: --opt=2
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - KEEP_ARGV0' '
	test-tool parse-subcommand --keep-argv0 cmd subcmd-two >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_two
	arg 00: cmd
	arg 01: subcmd-two
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL + subcommand not given' '
	test-tool parse-subcommand --subcommand-optional cmd >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_one
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL + given subcommand' '
	test-tool parse-subcommand --subcommand-optional cmd subcmd-two branch file >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_two
	arg 00: subcmd-two
	arg 01: branch
	arg 02: file
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL + subcommand not given + unknown dashless args' '
	test-tool parse-subcommand --subcommand-optional cmd branch file >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_one
	arg 00: branch
	arg 01: file
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL + subcommand not given + unknown option' '
	test_expect_code 129 test-tool parse-subcommand --subcommand-optional cmd --subcommand-opt 2>err &&
	test_grep "^error: unknown option" err &&
	test_grep ^usage: err
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL | KEEP_UNKNOWN_OPT + subcommand not given + unknown option' '
	test-tool parse-subcommand --subcommand-optional --keep-unknown-opt cmd --subcommand-opt >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_one
	arg 00: --subcommand-opt
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL | KEEP_UNKNOWN_OPT + subcommand ignored after unknown option' '
	test-tool parse-subcommand --subcommand-optional --keep-unknown-opt cmd --subcommand-opt subcmd-two >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_one
	arg 00: --subcommand-opt
	arg 01: subcmd-two
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL | KEEP_UNKNOWN_OPT + command and subcommand options cannot be mixed' '
	test-tool parse-subcommand --subcommand-optional --keep-unknown-opt cmd --subcommand-opt branch --opt=1 >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_one
	arg 00: --subcommand-opt
	arg 01: branch
	arg 02: --opt=1
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL | KEEP_UNKNOWN_OPT | KEEP_ARGV0' '
	test-tool parse-subcommand --subcommand-optional --keep-unknown-opt --keep-argv0 cmd --subcommand-opt branch >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_one
	arg 00: cmd
	arg 01: --subcommand-opt
	arg 02: branch
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - SUBCOMMAND_OPTIONAL | KEEP_UNKNOWN_OPT | KEEP_DASHDASH' '
	test-tool parse-subcommand --subcommand-optional --keep-unknown-opt --keep-dashdash cmd -- --subcommand-opt file >actual &&
	cat >expect <<-\EOF &&
	opt: 0
	fn: subcmd_one
	arg 00: --
	arg 01: --subcommand-opt
	arg 02: file
	EOF
	test_cmp expect actual
'

test_expect_success 'subcommand - completion helper' '
	test-tool parse-subcommand cmd --git-completion-helper >actual &&
	echo "subcmd-one subcmd-two --opt= --no-opt" >expect &&
	test_cmp expect actual
'

test_expect_success 'subcommands are incompatible with STOP_AT_NON_OPTION' '
	test_must_fail test-tool parse-subcommand --stop-at-non-option cmd subcmd-one 2>err &&
	test_grep ^BUG err
'

test_expect_success 'subcommands are incompatible with KEEP_UNKNOWN_OPT unless in combination with SUBCOMMAND_OPTIONAL' '
	test_must_fail test-tool parse-subcommand --keep-unknown-opt cmd subcmd-two 2>err &&
	test_grep ^BUG err
'

test_expect_success 'subcommands are incompatible with KEEP_DASHDASH unless in combination with SUBCOMMAND_OPTIONAL' '
	test_must_fail test-tool parse-subcommand --keep-dashdash cmd subcmd-two 2>err &&
	test_grep ^BUG err
'

test_expect_success 'negative unsigned' '
	test_must_fail test-tool parse-options --unsigned -1 >out 2>err &&
	test_grep "non-negative integer" err &&
	test_must_be_empty out
'

test_expect_success 'unsigned with units but no numbers' '
	test_must_fail test-tool parse-options --unsigned m >out 2>err &&
	test_grep "non-negative integer" err &&
	test_must_be_empty out
'

test_expect_success 'i16 limits range' '
	test-tool parse-options --i16 32767 >out &&
	test_grep "i16: 32767" out &&
	test_must_fail test-tool parse-options --i16 32768 2>err &&
	test_grep "value 32768 for option .i16. not in range \[-32768,32767\]" err &&

	test-tool parse-options --i16 -32768 >out &&
	test_grep "i16: -32768" out &&
	test_must_fail test-tool parse-options --i16 -32769 2>err &&
	test_grep "value -32769 for option .i16. not in range \[-32768,32767\]" err
'

test_expect_success 'u16 limits range' '
	test-tool parse-options --u16 65535 >out &&
	test_grep "u16: 65535" out &&
	test_must_fail test-tool parse-options --u16 65536 2>err &&
	test_grep "value 65536 for option .u16. not in range \[0,65535\]" err
'

test_expect_success 'early_scan_options() finds a wanted option' '
	test-tool early-scan-options --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 0
	stopped at: 1 of 1
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() reads a stuck or separate value' '
	test-tool early-scan-options --wanted-value=one >actual &&
	cat >expect <<-\EOF &&
	found: wanted-value at 0 value: one
	stopped at: 1 of 1
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --wanted-value two >actual &&
	cat >expect <<-\EOF &&
	found: wanted-value at 0 value: two
	stopped at: 2 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() skips the value of other options' '
	test-tool early-scan-options --skipped-value --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 2 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --skipped-value one --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 2
	stopped at: 3 of 3
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --number --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 2 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() stops at a last option missing its value' '
	test-tool early-scan-options --wanted-value >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 1
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --wanted --skipped-value >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 0
	stopped at: 1 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() always stops at "--"' '
	test-tool early-scan-options -- --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --stop-at-non-option -- --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --skipped-value -- --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 2
	stopped at: 3 of 3
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() always stops at "--end-of-options"' '
	test-tool early-scan-options --end-of-options --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --stop-at-non-option \
		--end-of-options --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() can stop at a non-option' '
	test-tool early-scan-options --stop-at-non-option \
		arg --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --stop-at-non-option \
		--skipped-value arg --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 2
	stopped at: 3 of 3
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() matches unambiguous abbreviations' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool early-scan-options --wanted-v=x >actual &&
	cat >expect <<-\EOF &&
	found: wanted-value at 0 value: x
	stopped at: 1 of 1
	EOF
	test_cmp expect actual &&
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool early-scan-options --wanted-v x --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted-value at 0 value: x
	found: wanted at 2
	stopped at: 3 of 3
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() skips the value of an abbreviation' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool early-scan-options --skipped --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 2 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() stops at an ambiguous abbreviation' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=false \
	test-tool early-scan-options --want --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() stops at disallowed abbreviations' '
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=true \
	test-tool early-scan-options --wanted-v=x >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 1
	EOF
	test_cmp expect actual &&
	GIT_TEST_DISALLOW_ABBREVIATED_OPTIONS=true \
	test-tool early-scan-options --skipped --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() stops at an unknown option' '
	test-tool early-scan-options --bogus --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() resolves aliases' '
	test-tool early-scan-options --alias-of-skipped --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 2 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --alias-of-skipped x --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 2
	stopped at: 3 of 3
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() does not skip an optional value' '
	test-tool early-scan-options --optarg --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 1
	stopped at: 2 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --optarg=5 --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 1
	stopped at: 2 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() skips a last argument default value' '
	test-tool early-scan-options --lastarg --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 2 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --wanted --lastarg >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 0
	stopped at: 2 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() matches a stuck optional value' '
	test-tool early-scan-options --early-optarg=one >actual &&
	cat >expect <<-\EOF &&
	found: early-optarg at 0 value: one
	stopped at: 1 of 1
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --early-lastarg=two >actual &&
	cat >expect <<-\EOF &&
	found: early-lastarg at 0 value: two
	stopped at: 1 of 1
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() does not take a separate optional value' '
	test-tool early-scan-options --early-optarg --wanted >actual &&
	cat >expect <<-\EOF &&
	found: early-optarg at 0
	found: wanted at 1
	stopped at: 2 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() takes a last argument default value' '
	test-tool early-scan-options --early-lastarg --wanted >actual &&
	cat >expect <<-\EOF &&
	found: early-lastarg at 0 value: --wanted
	stopped at: 2 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --early-lastarg >actual &&
	cat >expect <<-\EOF &&
	found: early-lastarg at 0
	stopped at: 1 of 1
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() stops at short options' '
	test-tool early-scan-options -s --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() stops at low-level callbacks' '
	test-tool early-scan-options --low-level --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --ll-value x --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 3
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() stops after what the callback consumed' '
	test-tool early-scan-options --stop-at-found --wanted --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 0
	stopped at: 1 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --stop-at-found \
		--wanted-value x --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted-value at 0 value: x
	stopped at: 2 of 3
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() reports negated options' '
	test-tool early-scan-options --no-wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted at 0 unset
	stopped at: 1 of 1
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --early >actual &&
	cat >expect <<-\EOF &&
	found: no-early at 0 unset
	stopped at: 1 of 1
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --no-early >actual &&
	cat >expect <<-\EOF &&
	found: no-early at 0
	stopped at: 1 of 1
	EOF
	test_cmp expect actual
'

test_expect_success 'early_scan_options() does not take a value for negated options' '
	test-tool early-scan-options --no-wanted-value --wanted >actual &&
	cat >expect <<-\EOF &&
	found: wanted-value at 0 unset
	found: wanted at 1
	stopped at: 2 of 2
	EOF
	test_cmp expect actual &&
	test-tool early-scan-options --no-wanted-value=x --wanted >actual &&
	cat >expect <<-\EOF &&
	stopped at: 0 of 2
	EOF
	test_cmp expect actual
'

test_done
