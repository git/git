#!/usr/bin/env python3
"""Test the product C pathname functions, optionally with official UCD 15.1 vectors.

Usage: unicode_paths.py /absolute/libxfunicode.so [--ucd /local/UCD-15.1.0]
Build the test .so with cc -O2 -fPIC -shared xfile/xfunicode.c.
"""
import argparse
import bz2
import ctypes as c
from pathlib import Path

args = argparse.ArgumentParser(description=__doc__)
args.add_argument('library', type=Path)
args.add_argument('--ucd', type=Path)
a = args.parse_args()
lib = c.CDLL(str(a.library.resolve()))
lib.xfu_valid_component.argtypes = [c.c_char_p,c.c_size_t]
lib.xfu_cmp_component.argtypes = [c.c_char_p,c.c_size_t,c.c_char_p,c.c_size_t]
lib.xfu_overlap.argtypes = [c.c_char_p,c.c_char_p]
lib.xfu_nfd_path.argtypes = [c.c_char_p,c.c_size_t,c.c_void_p,c.c_size_t,c.POINTER(c.c_size_t)]


def key_equal(x, y):
    left, right = x.encode(), y.encode()
    return (lib.xfu_cmp_component(left,len(left),right,len(right)) == 0 and
            lib.xfu_cmp_component(right,len(right),left,len(left)) == 0)


def nfd(x):
    b = x.encode()
    dest = c.create_string_buffer(4 * len(b) + 8)
    n = c.c_size_t()
    assert not lib.xfu_nfd_path(b, len(b), dest, len(dest), c.byref(n))
    return dest.raw[:n.value].decode()


for value in ['Résumé.DWG', 'Re\u0301sume\u0301.dwg', '목록', 'الكتاب', 'फ़ाइल',
              '👩\u200d🔬.STEP', '𠀀', '尺寸', 'Μέρος.STEP', '私用-\ue001']:
    s=value.encode()
    assert lib.xfu_valid_component(s,len(s)),value
for value in ['.g\u200dit','\ufeff.GIT','\u200d','COM¹.txt','lpt²','CONOUT$.log',
              'CON .json','..','a<','x/child','a\u202efile','a\ufdd0','aux.']:
    s=value.encode()
    assert not lib.xfu_valid_component(s,len(s)),value
for b in (b'\xc0\xaf', b'\xed\xa0\x80', b'\xf4\x90\x80\x80', b'\xe2\x80', b'\x80'):
    assert not lib.xfu_valid_component(b,len(b))
for x,y in [('K','K'), ('Straße','STRASSE'),('Å','A\u030a'),('İ','i\u0307'),
            ('각','각'),('ά\u0345','α\u0345\u0301'),('Σ','ς'),
            ('a\u0301\u0323','a\u0323\u0301'),('👩\u200d🔬','👩🔬')]:
    assert key_equal(x,y),(x,y)
assert not key_equal('i','ı') and not key_equal('é','e') and not key_equal('ß','s')
assert lib.xfu_overlap('資料/É'.encode(),'資料/e\u0301/X'.encode())
assert not lib.xfu_overlap(b'CAD',b'CADENCE/file')
total=folds=0
if a.ucd:
    normal = a.ucd/'NormalizationTest.txt'
    source = normal.open(encoding='utf8') if normal.is_file() else bz2.open(str(normal)+'.bz2','rt',encoding='utf8')
    def chars(s):
        return ''.join(chr(int(cp,16)) for cp in s.split())
    with source:
        for line in source:
            fields=line.partition('#')[0].strip()
            if not fields or fields.startswith('@'): continue
            cols=[chars(v) for v in fields.split(';')[:5]]
            for index in range(5):
                assert nfd(cols[index]) == cols[2 if index<3 else 4], (total,index)
            total+=1
    for line in (a.ucd/'CaseFolding.txt').read_text().splitlines():
        fields=line.partition('#')[0].strip().split(';')
        if len(fields)>2 and fields[1].strip() in ('C','F'):
            assert key_equal(chars(fields[0]),chars(fields[2])), fields
            folds+=1
print(f'Unicode product C pass: portable, reserved, malformed, canonical caseless and HFS aliases; UCD 15.1 rows={total}, full folds={folds}')
