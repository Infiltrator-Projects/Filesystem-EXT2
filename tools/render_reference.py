#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Maintainer-only typesetting. The build installs the checked-in result."""
from functools import lru_cache
from pathlib import Path
import re
from reportlab.lib.colors import HexColor
from reportlab.pdfbase.pdfmetrics import stringWidth
from reference_style import (ACCENT, BOLD, H, HAIR, INK, L, MONO, MUTED, NAVY,
                             PALE, R, SANS, SERIF, SPAN, TINT, WHITE, Manual)

ROOT = Path(__file__).resolve().parents[1]
DOC = ROOT / 'docs'
SOURCE = (DOC / 'EXT2-TECHNICAL-REFERENCE.md').read_text(encoding='utf-8')
PARTS = re.split(r'^## (\d+) (.+)\n', SOURCE, flags=re.M)
CHAPTERS = [(int(i), t, b.strip()) for i, t, b in zip(PARTS[1::3], PARTS[2::3], PARTS[3::3])]
assert [c[0] for c in CHAPTERS] == list(range(1, 46))
book = Manual(ROOT, 'EXT2', len(CHAPTERS), plates=2)
c = book.c
c.setKeywords('EXT2 filesystem Linux inodes group descriptors repair ACL HTree')


def rect(x, y, width, height, color):
    c.setFillColor(HexColor(color))
    c.rect(x, y, width, height, stroke=0, fill=1)


def line(x, y, x1, y1, color=HAIR, width=.6):
    c.setLineWidth(width)
    c.setStrokeColor(HexColor(color))
    c.line(x, y, x1, y1)


def label(x, y, s, size=10, face=SANS, color=INK, right=False):
    book.text(x, H-y, s, size, face, color, right)


def link(target, box):
    c.linkRect('', target, box, relative=0, thickness=0)


def section(n):
    for end, value in [(8, 'Disk geometry'), (12, 'Objects and mapping'),
                       (17, 'Names and indexes'), (23, 'Metadata and access'),
                       (30, 'Linux execution'), (35, 'Constructing media'),
                       (39, 'Recovery and history'), (45, 'Implementation and evidence')]:
        if n <= end:
            return value


def cover():
    book.cover(
        ['Linux EXT2 uses block groups and bitmaps to track space. This handbook covers',
         'the original and dynamic layouts, Linux behaviour, recovery and interoperability.'],
        ('Inside the 8 MB specimen', 'ch31'),
        [(0, 'Boot area', '#506879', WHITE),
         (2, 'Superblock and group descriptor', NAVY, WHITE),
         (4, 'Block and inode bitmaps', '#FFCA85', NAVY),
         (20, 'Inode table', ACCENT, WHITE),
         (21, 'Root directory', '#006960', WHITE),
         (22, 'File data for /hello', '#C6B5EC', NAVY),
         (63, 'Free blocks in this view', '#D4E0E8', NAVY)],
        [('How to read it',
          ['Read across each row. These are the first 64 of 8,192 blocks, each 1,024 bytes long. Starting in',
           'the root directory at block 21, follow the name /hello to inode 11 and its six bytes in block 22.'],
          'plate1'),
         ('Source editions',
          ['The 45 chapters and two technical plates draw on Linux 0.99.7, Linux 2.6.32 and e2fsprogs',
           '1.41.12. Chapter 44 identifies the archived sources and explains which questions each can answer.'],
          'ch44')],
        [('contents', 'Contents, chapters 01 to 23'), ('contents2', 'Contents, chapters 24 to 45'),
         ('plate1', 'From a name to its bytes'), ('plate2', 'Indirect addressing'), ('ch3', 'Superblock'),
         ('ch31', 'Build the specimen'), ('ch33', 'Formatting'), ('ch37', 'Recovery'),
         ('ch41', 'Offline rebuild'), ('ch44', 'Sources'), ('ch45', 'Subject index')])


def contents():
    groups = [(section(i), title) for i, title, _ in CHAPTERS]
    book.contents(groups[:23], 1, 23,
                  [('plate1', 'Plate A. From a name to its bytes'), ('plate2', 'Plate B. Indirect addressing')])
    book.contents(groups[23:], 24, 45,
                  [('ch31', 'Build a volume'), ('ch36', 'Check a volume'),
                   ('ch41', 'Reproduce the laboratory'), ('ch45', 'Look up a subject')])


def plates():
    book.mark('plate1', 'Plate A. From a name to its bytes')
    book.frame('From a name to its bytes', 'Plate A   /   Chapter 32')
    label(L, 710, 'Trace /hello through the 8 MiB specimen. All addresses are volume-relative.', 13, SANS)
    for j, (address, heading, detail) in enumerate([
        ('1024', 'Read the superblock', 'B = 1024, F = 1, J = 128 and W = 128. Root is inode 2.'),
        ('2048', 'Locate descriptor zero', 'The u32 at byte 2056 points to table block 5.'),
        ('5248', 'Decode the root inode', '5 x 1024 + 128. Its direct word at 5288 contains block 21.'),
        ('21504', 'Walk three directory records', 'At offsets 0, 12 and 24 read dot, dot-dot and hello.'),
        ('21528', 'Match the five name bytes', 'The inode number is 11. The record length is 1000.'),
        ('6400', 'Read inode 11', '5 x 1024 + 10 x 128. Size 6, first data block 22.'),
        ('22528', 'Read the six data bytes', '65 78 74 32 21 0a     ext2! followed by a line feed.')]):
        y = 646-j*74
        if j != 6:
            line(L+42, y-8, L+42, y-61, ACCENT, 1)
        rect(L, y-7, 84, 33, NAVY if j != 6 else ACCENT)
        label(L+69, y+4, address, 13, MONO, WHITE, True)
        label(L+107, y+13, heading, 15.5, SERIF, ACCENT)
        label(L+107, y-6, detail, 10.9, SANS)
    rect(L, 82, SPAN, 60, TINT)
    label(L+15, 119, 'INDEPENDENT CROSS-CHECK', 9, BOLD, ACCENT)
    label(L+15, 97, 'Inode bitmap bit 10 and block bitmap bit 21 must both be set.', 12.3, SANS)
    c.showPage()
    book.mark('plate2', 'Plate B. Indirect addressing')
    book.frame('Indirect addressing', 'Plate B   /   Chapter 11')
    label(L, 710, 'At 1 KiB per block each pointer page holds 256 little-endian block numbers.', 13, SANS)
    for j, (word, logical, off, pages) in enumerate([
            ('0 to 11', '0 to 11', '40 to 84', []),
            ('12', '12 to 267', '88', ['Single']),
            ('13', '268 to 65803', '92', ['Double','Single']),
            ('14', '65804 to 16843019', '96', ['Triple','Double','Single'])]):
        y = 646 - j*107
        label(L, y+13, 'WORD '+word.upper(), 9.5, BOLD, ACCENT)
        label(R, y+13, 'Logical blocks '+logical, 11, SANS, INK, True)
        line(L+10, y-21, R-20, y-21, MUTED, 1.2)
        rect(L, y-41, 89, 39, NAVY)
        label(L+10, y-25, '+'+off, 10.5, MONO, WHITE)
        for k, p in enumerate(pages):
            x=L+111+100*k
            rect(x, y-41, 82, 39, TINT)
            label(x+10, y-25, p, 10.5, BOLD, NAVY)
        rect(R-83, y-41, 83, 39, ACCENT)
        label(R-67, y-25, 'Data', 11, BOLD, WHITE)
    rect(L, 82, SPAN, 143, TINT)
    label(L+16, 196, 'ONE BYTE IN THE FIRST TRIPLE-INDIRECT BLOCK', 10, BOLD, ACCENT)
    for j, s in enumerate(['Byte 67383303 = logical block 65804, displacement 7.',
                            'Follow inode word 14, then slot zero at each of three levels.',
                            'One data block and three pointer blocks cost eight 512-byte sectors.',
                            'The preceding file range can remain entirely sparse.']):
        label(L+16, 169-j*21, s, 12, SANS)
    c.showPage()


def plain(s):
    return re.sub(r'\[([^]]+)\]\([^)]+\)', r'\1', s).replace(chr(96), '')


@lru_cache(maxsize=24000)
def unit(s, face):
    return stringWidth(s, face, 1)


def wrap(s, limit, face, size):
    lines, line_text = [], ''
    for word in s.split():
        trial = (line_text+' '+word).strip()
        if unit(trial, face)*size > limit and line_text:
            lines.append(line_text)
            line_text = word
        else:
            line_text = trial
    return lines + [line_text]


def blocks(body):
    parts, i = body.splitlines(), 0
    while i < len(parts):
        s = parts[i]
        if s.startswith(chr(96)*3):
            j = parts.index(chr(96)*3, i+1)
            yield 'code', parts[i+1:j]
            i = j+1
            continue
        if s.startswith('|'):
            rows = []
            while i < len(parts) and parts[i].startswith('|'):
                row = [plain(t.strip()) for t in parts[i].strip('|').split('|')]
                if not row[0].startswith('---'):
                    rows.append(row)
                i += 1
            assert all(len(row) == len(rows[0]) for row in rows)
            yield 'table', rows
            continue
        if s.startswith('### '):
            yield 'head', plain(s[4:])
        elif s.strip():
            yield 'para', plain(s.removeprefix('> '))
        i += 1


def table_widths(rows, fs):
    natural = [max(unit(x, BOLD if j == 0 else SANS)
                   for j, x in enumerate(col))*fs+15 for col in zip(*rows)]
    if rows[0][0] == 'Subject':
        return [SPAN*q for q in [.31, .19, .31, .19]]
    if sum(natural) < SPAN:
        extra = SPAN-sum(natural)
        return [x + extra*x/sum(natural) for x in natural]
    # Preserve room for field names while wrapping explanatory text.
    for _ in range(30):
        reduction = (sum(natural)-SPAN)
        if reduction < .01:
            break
        big = max(natural)
        at = [i for i, x in enumerate(natural) if x >= big-.1]
        next_size = max((x for x in natural if x < big-.1), default=0)
        for k in at:
            natural[k] -= min(big-next_size, reduction/len(at))
    return natural


def layout(items, sz, draw=False):
    y = H-120
    for kind, value in items:
        if kind == 'para':
            lines = wrap(value, SPAN, SANS, sz)
            for s in lines:
                if draw:
                    assert unit(s, SANS)*sz <= SPAN+.01, s
                    label(L, y-sz, s, sz, SANS)
                y -= sz*1.345
            y -= sz*.56
        elif kind == 'head':
            y -= .45*sz
            if draw:
                label(L, y-sz*1.42, value, sz*1.42, SERIF, ACCENT)
            y -= sz*2.0
        elif kind == 'code':
            fs = min(9.3, sz*.9, (SPAN-24)/max(unit(s, MONO) for s in value))
            h = fs*1.26*len(value)+15
            if draw:
                rect(L, y-h, SPAN, h, PALE)
                for j, s in enumerate(value):
                    label(L+11, y-6-fs-j*fs*1.26, s, fs, MONO, NAVY)
            y -= h+sz*.65
        else:
            fs = min(sz*.91, 10.0)
            widths = table_widths(value, fs)
            for j, row in enumerate(value):
                faces = [BOLD if j == 0 else SANS for col in row]
                cells = [wrap(s, w-12, face, fs) for s,w,face in zip(row,widths,faces)]
                h = fs*(max(map(len,cells))*1.18+.64)
                if draw:
                    rect(L, y-h, SPAN, h, NAVY if not j else TINT if j%2 else PALE)
                    x = L
                    for words, w, face in zip(cells,widths,faces):
                        for k, s in enumerate(words):
                            actual = min(fs, (w-10)/max(unit(s,face),.01))
                            if actual < 7.2:
                                raise ValueError(('Small type', c.getPageNumber(), s, actual))
                            label(x+6, y-fs*(1.17+k*1.18), s, actual, face, WHITE if not j else INK)
                        if value[0][0] == 'Subject' and j and re.fullmatch(r'[\d, ]+', words[0]):
                            offset = x + 6
                            for token in words[0].split(', '):
                                link('ch'+str(int(token)), (offset, y-h, offset+unit(token, face)*actual, y))
                                offset += unit(token+', ', face)*actual
                        x += w
                y -= h
            if draw:
                line(L,y,R,y)
            y -= .75*sz
    return y


def build():
    cover()
    contents()
    plates()
    sizes = []
    for i, title, b in CHAPTERS:
        assert c.getPageNumber() == i+5
        items = list(blocks(b))
        book.mark('ch'+str(i), f'{i:02}   {title}')
        book.frame(title, section(i), i)
        # Keep each chapter together for a two-page spread or a bench printout.
        sz = 10.9
        while layout(items,sz) < 61:
            sz = round(sz-.05,2)
        assert sz > 8.8, (i,sz)
        y = layout(items,sz,True)
        sizes.append(sz)
        if y > 120 or sz < 10.1:
            print('Chapter', i, 'body', sz, 'remaining', round(y-47))
        c.showPage()
    c.save()
    print('50 pages, body sizes', min(sizes), max(sizes))
    target = ROOT/'preview'/'Filesystem-EXT2.pdf'
    target.parent.mkdir(exist_ok=True)
    target.write_bytes(book.output.read_bytes())


if __name__ == '__main__':
    build()
