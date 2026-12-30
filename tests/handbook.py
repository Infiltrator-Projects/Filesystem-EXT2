#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare published handbook vectors with actual bytes and period tools."""
import re
import subprocess as sp
import sys
import tempfile
from pathlib import Path
from struct import unpack_from

root = Path(__file__).resolve().parents[1]
source = (root / 'docs/EXT2-TECHNICAL-REFERENCE.md').read_text()
chapters = re.split(r'(?m)^## \d\d [^\n]+\n', source)
if not __debug__:
    sys.exit('Run without -O to enable the assertions')
assert len(chapters) == 46
pdf = (root / 'docs/EXT2.pdf').read_bytes()
assert pdf.startswith(b'%PDF-') and pdf == (root / 'preview/Filesystem-EXT2.pdf').read_bytes()
runner, module = [Path(p).resolve() for p in sys.argv[1:]]
cases = [row.split()[0] for row in sp.check_output([runner, '--list'], text=True).splitlines()]
assert len(cases) == len(set(cases)) == 34
assert f'all {len(cases)} registered cases' in chapters[41]
assert f'All {len(cases)} registered cases' in (root/'tests/README.md').read_text()
for row in re.findall(r'(?m)^\| ([A-Z][0-9]{2}[^|]*) \|', chapters[42]):
    if ' to ' in row:
        first, last = row.split(' to ')
        assert first[0] == last[0]
        ids = [f'{first[0]}{n:02d}' for n in range(int(first[1:]),int(last[1:])+1)]
    else:
        ids = row.split(', ')
    for ident in ids:
        if ident != 'E01':
            cases.remove(ident)
assert not cases, cases
with tempfile.TemporaryDirectory() as d:
    work = Path(d)
    disk = work / 'example.img'
    sp.run([runner, module, 'image', 'hand', disk, '0', '0'], check=True)
    v = disk.read_bytes()
    assert len(v) == 8388608
    assert unpack_from('<IIIII', v, 1024) == (128,8192,0,8169,117)
    assert unpack_from('<IIIHHH', v, 2048) == (3,4,5,8169,117,1)
    assert v[3072:3075] == bytes.fromhex('ff ff 3f') and v[4095] == 128
    assert v[4096:4098] == bytes.fromhex('ff 07') and v[4112:5120] == bytes([255])*1008
    assert unpack_from('<I',v,5288)[0] == 21 and unpack_from('<I',v,6440)[0] == 22
    dump = chapters[32].split(chr(96)*3+'text\n')[1].split(chr(96)*3)[0]
    assert bytes.fromhex(dump).ljust(1024,b'\0') == v[21504:22528]
    assert bytes.fromhex(chapters[32].split('At 22528 write ')[1].split(chr(96))[1]) == v[22528:22534]
    for b in [1024,2048,4096]:
        fan = b//4
        tri = 12+fan+fan**2
        limit = min(tri+fan**3,(2**32-1)//(b//512)-(fan**2+2*fan+3))*b
        assert f'| {b} | {12+fan} | {tri} | {tri+fan**3} | {limit} |' in chapters[11]
    # Build the unchanged hash function in isolation. Minimal ABI declarations
    # stand in for the utility's larger build environment in this temporary tree.
    lib = root/'reference/e2fsprogs-1.41.12/lib/ext2fs'
    header = (lib/'ext2_fs.h').read_text()
    constants = '\n'.join(s for s in header.splitlines() if s.startswith('#define EXT2_HASH_'))
    (work/'ext2_fs.h').write_text(constants+'\n')
    (work/'ext2fs.h').write_text('typedef unsigned __u32,ext2_dirhash_t;\ntypedef int errcode_t;\n'
                                '#define EXT2_ET_DIRHASH_UNSUPP 1\n')
    (work/'dirhash.c').write_bytes((lib/'dirhash.c').read_bytes())
    (work/'probe.c').write_text(r'''
#include "dirhash.c"
int main(void){
    const char *names[]={"hello","\x80\xff""A","0123456789abcdef0123456789abcdefX"};
    for(int i=0;i<6;i++){
        printf("| %d |",i);
        for(int j=0;j<3;j++){
            unsigned h,m;
            if(ext2fs_dirhash(i,names[j],strlen(names[j]),NULL,&h,&m))return 1;
            printf(" %08x/%08x |",h,m);
        }
        puts("");
    }
}
''')
    sp.run(['cc','-std=c11','-fwrapv','probe.c','-o','probe'],check=True,cwd=work)
    vectors = sp.check_output([work/'probe'],text=True)
    assert vectors.strip() in chapters[17]
    print('PASS handbook specimen, three file size ceilings, 18 hash pairs and both PDF copies')
