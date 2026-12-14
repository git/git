# XFile Unicode tables

The checked-in tables use Unicode 15.1.0. See LICENSE.txt for the Unicode
copyright and license.

Obtain UnicodeData.txt, CaseFolding.txt and DerivedCoreProperties.txt from
the [Unicode Character Database](https://www.unicode.org/Public/15.1.0/ucd/).
The generator checks the hashes of its inputs. To reproduce the tables,
run the following commands from the repository root.

    python3 contrib/xfile/unicode/generate.py /usr/share/unicode /tmp/xfunicode-data.inc
    cmp /tmp/xfunicode-data.inc xfile/xfunicode-data.inc

The ordinary build compiles the checked-in tables. Python is required only
to regenerate them.
