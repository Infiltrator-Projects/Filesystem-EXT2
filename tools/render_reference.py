#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Maintainer-only typesetting. The build installs the checked-in result."""
from functools import lru_cache
from pathlib import Path
import re
from reportlab.lib.colors import HexColor
from reportlab.lib.pagesizes import A4
from reportlab.pdfbase.pdfmetrics import stringWidth
from reportlab.pdfgen import canvas

ROOT = Path(__file__).resolve().parents[1]
DOC = ROOT / 'docs'
SOURCE = (DOC / 'EXT2-TECHNICAL-REFERENCE.md').read_text(encoding='utf-8')
PARTS = re.split(r'^## (\d+) (.+)\n', SOURCE, flags=re.M)
CHAPTERS = [(int(i), t, b.strip()) for i, t, b in zip(PARTS[1::3], PARTS[2::3], PARTS[3::3])]
assert [c[0] for c in CHAPTERS] == list(range(1, 46))
W, H = A4
L, R = 44, W - 44
SPAN = R - L
NAVY, TEAL, AQUA, RED = '#102839', '#00665F', '#68DCC4', '#994125'
INK, MUTED, HAIR, TINT, WHITE = '#172D39', '#415E6B', '#C4D5D7', '#EBF3F3', '#FFFFFF'
SANS, BOLD, BODY, MONO = 'Helvetica', 'Helvetica-Bold', 'Times-Roman', 'Courier'
BOOK = DOC / 'EXT2.pdf'
c = canvas.Canvas(str(BOOK), pagesize=A4, pageCompression=1, invariant=1)
c.setAuthor('Infiltrator Projects')
c.setTitle('Linux EXT2 | Implementation handbook')
c.setSubject('On-disk records, Linux conventions, worked media and independent verification')
c.setKeywords('EXT2 filesystem Linux inodes group descriptors repair ACL HTree')
c.showOutline()


def rect(x, y, width, height, color):
    c.setFillColor(HexColor(color))
    c.rect(x, y, width, height, stroke=0, fill=1)


def line(x, y, x1, y1, color=HAIR, width=.6):
    c.setLineWidth(width)
    c.setStrokeColor(HexColor(color))
    c.line(x, y, x1, y1)


def label(x, y, s, size=10, face=SANS, color=INK, right=False):
    c.setFillColor(HexColor(color))
    c.setFont(face, size)
    (c.drawRightString if right else c.drawString)(x, y, s)


def link(target, box):
    c.linkRect('', target, box, relative=0, thickness=0)


def mark(key, name):
    c.bookmarkPage(key)
    c.addOutlineEntry(name, key, level=0)


def section(n):
    for end, value in [(8, 'Disk geometry'), (12, 'Objects and mapping'),
                       (17, 'Names and indexes'), (23, 'Metadata and access'),
                       (30, 'Linux execution'), (35, 'Constructing media'),
                       (39, 'Recovery and history'), (45, 'Implementation and evidence')]:
        if n <= end:
            return value


def frame(title, eyebrow, chapter=''):
    page = c.getPageNumber()
    rect(0, H-7, W, 7, TEAL)
    label(L, H-39, 'LINUX  /  EXT2', 9, BOLD, TEAL)
    label(R, H-39, eyebrow.upper(), 9, BOLD, MUTED, True)
    line(L, H-50, R, H-50)
    left = L
    if chapter:
        label(L, H-87, chapter, 19, MONO, TEAL)
        left += 40
    size = min(23, (R-left-2)/stringWidth(title, BOLD, 1))
    label(left, H-87, title, size, BOLD, NAVY)
    line(L, 47, R, 47)
    label(L, 28, 'CONTENTS', 8, BOLD, TEAL)
    label(L+72, 28, 'INDEX', 8, BOLD, TEAL)
    link('contents', (L, 23, L+53, 40))
    link('ch45', (L+68, 23, L+103, 40))
    label(R-34, 28, 'IMPLEMENTATION HANDBOOK', 8, SANS, MUTED, True)
    label(R, 27, f'{page:02d}', 10, BOLD, NAVY, True)


def cover():
    mark('cover', 'Linux EXT2')
    rect(0, 0, W, H, NAVY)
    rect(L, H-67, 38, 5, AQUA)
    label(L, H-95, 'INFILTRATOR PROJECTS     /     FILESYSTEM REFERENCE', 10, BOLD, AQUA)
    label(L-3, H-194, 'Linux EXT2', 69, BOLD, WHITE)
    label(L, H-238, 'Implementation handbook', 28, BODY, WHITE)
    label(L, H-297, 'Original and dynamic disk layouts', 14, SANS, WHITE)
    label(L, H-319, 'Linux behaviour, recovery and interoperability', 14, SANS, WHITE)
    # The first 64 block positions of the actual specimen, eight per row.
    w = 24
    for i in range(64):
        x, y = L+(i%8)*w, 410-(i//8)*w
        col = ('#415969' if i == 0 else '#FCB17E' if i < 5 else
               AQUA if i < 21 else WHITE if i < 23 else '#244355')
        rect(x, y, w-3, w-3, col)
        if i in (0, 1, 5, 21, 22, 63):
            label(x+4.8, y+7, f'{i:02}', 8.4, MONO, NAVY if 1 <= i <= 22 else WHITE)
    label(272, 411, 'THE 8 MiB SPECIMEN', 10, BOLD, AQUA)
    label(272, 387, 'First 64 blocks at 1 KiB each', 12, SANS, WHITE)
    for i, (key, txt, color) in enumerate([
            ('00', 'Boot area', '#77919F'), ('01-04', 'Geometry and allocation maps', '#FCB17E'),
            ('05-20', 'Inode table', AQUA), ('21-22', 'Root directory and file', WHITE),
            ('23-63', 'Free blocks in this view', '#426276')]):
        y = 358-i*24
        rect(272, y, 9, 9, color)
        label(291, y, key, 10, MONO, WHITE)
        label(347, y, txt, 10.5, SANS, WHITE)
    line(L, 156, R, 156, '#507382')
    label(L, 126, 'SOURCE EDITIONS', 9, BOLD, AQUA)
    label(L, 102, 'Linux 0.99.7     /     Linux 2.6.32     /     e2fsprogs 1.41.12', 12, SANS, WHITE)
    label(L, 55, '45 CHAPTERS      2 TECHNICAL PLATES', 9, BOLD, WHITE)
    label(R, 55, 'OPEN CONTENTS  >', 9, BOLD, AQUA, True)
    link('contents', (R-116, 46, R, 71))
    c.showPage()


def contents(start, stop):
    mark('contents' if start == 1 else 'contents2', f'Contents {start:02} to {stop:02}')
    frame('Contents', f'Chapters {start:02} to {stop:02}')
    y = H-121
    current = ''
    for i, title, _ in CHAPTERS[start-1:stop]:
        group = section(i)
        if group != current:
            current = group
            rect(L, y-6, SPAN, 21, TINT)
            label(L+9, y+1, group.upper(), 9, BOLD, TEAL)
            y -= 24
        label(L+9, y, f'{i:02}', 10, MONO, TEAL)
        label(L+42, y, title, 11.3, SANS)
        label(R-8, y, f'{i+5:02}', 10, BOLD, MUTED, True)
        link('ch'+str(i), (L, y-5, R, y+13))
        y -= 21.7
    if start == 1:
        label(L, 66, 'TECHNICAL PLATES', 8.5, BOLD, TEAL)
        for x, name, key in [(L+111, '04    From a name to its bytes', 'plate1'),
                             (L+310, '05    Indirect addressing', 'plate2')]:
            label(x, 66, name, 10, SANS)
            link(key, (x, 60, x+174, 80))
    assert y > 53
    c.showPage()


def plates():
    mark('plate1', 'Plate A. From a name to its bytes')
    frame('From a name to its bytes', 'Plate A   /   Chapter 32')
    label(L, 710, 'Trace /hello through the 8 MiB specimen. All addresses are volume-relative.', 13, BODY)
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
            line(L+42, y-8, L+42, y-61, TEAL, 1)
        rect(L, y-7, 84, 33, NAVY if j != 6 else TEAL)
        label(L+69, y+4, address, 13, MONO, WHITE, True)
        label(L+107, y+13, heading, 13, BOLD, NAVY)
        label(L+107, y-6, detail, 11.7, BODY)
    rect(L, 82, SPAN, 60, TINT)
    label(L+15, 119, 'INDEPENDENT CROSS-CHECK', 9, BOLD, TEAL)
    label(L+15, 97, 'Inode bitmap bit 10 and block bitmap bit 21 must both be set.', 12.3, BODY)
    c.showPage()
    mark('plate2', 'Plate B. Indirect addressing')
    frame('Indirect addressing', 'Plate B   /   Chapter 11')
    label(L, 710, 'At 1 KiB per block each pointer page holds 256 little-endian block numbers.', 13, BODY)
    for j, (word, logical, off, pages) in enumerate([
            ('0 to 11', '0 to 11', '40 to 84', []),
            ('12', '12 to 267', '88', ['Single']),
            ('13', '268 to 65803', '92', ['Double','Single']),
            ('14', '65804 to 16843019', '96', ['Triple','Double','Single'])]):
        y = 646 - j*107
        label(L, y+13, 'WORD '+word.upper(), 9.5, BOLD, TEAL)
        label(R, y+13, 'Logical blocks '+logical, 11, SANS, INK, True)
        line(L+10, y-21, R-20, y-21, MUTED, 1.2)
        rect(L, y-41, 89, 39, NAVY)
        label(L+10, y-25, '+'+off, 10.5, MONO, WHITE)
        for k, p in enumerate(pages):
            x=L+111+100*k
            rect(x, y-41, 82, 39, TINT)
            label(x+10, y-25, p, 10.5, BOLD, NAVY)
        rect(R-83, y-41, 83, 39, TEAL)
        label(R-67, y-25, 'Data', 11, BOLD, WHITE)
    rect(L, 82, SPAN, 143, TINT)
    label(L+16, 196, 'ONE BYTE IN THE FIRST TRIPLE-INDIRECT BLOCK', 10, BOLD, TEAL)
    for j, s in enumerate(['Byte 67383303 = logical block 65804, displacement 7.',
                            'Follow inode word 14, then slot zero at each of three levels.',
                            'One data block and three pointer blocks cost eight 512-byte sectors.',
                            'The preceding file range can remain entirely sparse.']):
        label(L+16, 169-j*21, s, 12, BODY)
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
    y = H-110
    for kind, value in items:
        if kind == 'para':
            lines = wrap(value, SPAN, BODY, sz)
            for s in lines:
                if draw:
                    assert unit(s, BODY)*sz <= SPAN+.01, s
                    label(L, y-sz, s, sz, BODY)
                y -= sz*1.26
            y -= sz*.61
        elif kind == 'head':
            y -= .45*sz
            if draw:
                label(L, y-sz, value, sz*1.04, BOLD, TEAL)
            y -= sz*1.68
        elif kind == 'code':
            fs = min(sz*.85, (SPAN-24)/max(unit(s, MONO) for s in value))
            h = fs*1.26*len(value)+15
            if draw:
                rect(L, y-h, SPAN, h, TINT)
                rect(L, y-h, 2.3, h, TEAL)
                for j, s in enumerate(value):
                    label(L+11, y-6-fs-j*fs*1.26, s, fs, MONO, NAVY)
            y -= h+sz*.65
        else:
            fs = sz*.807
            widths = table_widths(value, fs)
            for j, row in enumerate(value):
                faces = [BOLD if j == 0 else SANS for col in row]
                cells = [wrap(s, w-12, face, fs) for s,w,face in zip(row,widths,faces)]
                h = fs*(max(map(len,cells))*1.18+.64)
                if draw:
                    rect(L, y-h, SPAN, h, NAVY if not j else WHITE if j%2 else TINT)
                    x = L
                    for words, w, face in zip(cells,widths,faces):
                        for k, s in enumerate(words):
                            actual = min(fs, (w-10)/max(unit(s,face),.01))
                            if actual < 7.2:
                                print('Small type', c.getPageNumber(), s, actual)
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
    contents(1, 23)
    contents(24, 45)
    plates()
    sizes = []
    for i, title, b in CHAPTERS:
        assert c.getPageNumber() == i+5
        items = list(blocks(b))
        mark('ch'+str(i), f'{i:02}   {title}')
        frame(title, section(i), f'{i:02}')
        # Keep each chapter together for a two-page spread or a bench printout.
        sz = 12.6
        while layout(items,sz) < 54:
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
    target.write_bytes(BOOK.read_bytes())


if __name__ == '__main__':
    build()
