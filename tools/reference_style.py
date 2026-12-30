# SPDX-License-Identifier: GPL-3.0-or-later
"""Infiltrator reference manuals. Keep this local copy usable offline."""
import os
from pathlib import Path
from reportlab.lib.colors import HexColor
from reportlab.lib.pagesizes import A4
from reportlab.pdfbase.pdfmetrics import registerFont, stringWidth
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen.canvas import Canvas

W, H = A4
L, R = 44, W - 44
SPAN = R - L
NAVY, INK, MUTED, HAIR = '#102D42', '#1C3447', '#425E71', '#CBDBDF'
ACCENT, TINT, PALE = '#60419A', '#F0EBFB', '#F3F6F7'
WHITE, GOLD = '#FFFFFF', '#FFC777'
SANS, BOLD, SERIF = 'LiberationSans', 'LiberationSans-Bold', 'LiberationSerif-Bold'
MONO, STRONG = 'LiberationMono', 'LiberationMono-Bold'


def fonts():
    folders = [Path(os.environ['LIBERATION_FONTS'])] if 'LIBERATION_FONTS' in os.environ else [
        Path('/usr/share/fonts/truetype') / d for d in ('liberation', 'liberation2')]
    files = {name: name + ('' if '-' in name else '-Regular') + '.ttf'
             for name in (SANS, BOLD, SERIF, MONO, STRONG)}
    for folder in folders:
        if all((folder / name).is_file() for name in files.values()):
            for face, name in files.items():
                registerFont(TTFont(face, str(folder / name)))
            return
    raise FileNotFoundError('Set LIBERATION_FONTS to the directory containing the Liberation TTF files')


class Manual:
    """All positions in this class are measured down from the top of the page."""

    def __init__(self, root, ident, chapters, plates=0):
        fonts()
        self.title = 'Linux ' + ident
        self.repo = 'Filesystem-' + ident
        self.version = (root / 'VERSION').read_text().strip()
        self.ident = ident.lower()
        self.chapters = chapters
        self.offset = 3 + plates
        self.output = root / 'docs' / (ident + '.pdf')
        self.c = Canvas(str(self.output), pagesize=A4, invariant=True, pageCompression=1,
                        pdfVersion=(1, 7))
        self.c.setTitle(self.title + ' | Reference manual and implementation handbook')
        self.c.setAuthor('Infiltrator Projects')
        self.c.setCreator('Infiltrator Projects')
        self.c.setSubject('Storage systems')
        self.c.showOutline()
        self.destinations = {'cover': 1, 'contents': 2, 'contents2': 3}
        self.destinations.update({f'plate{i}': 3+i for i in range(1, plates+1)})
        self.destinations.update({f'ch{i}': self.offset+i for i in range(1, chapters+1)})
        self.index = f'ch{chapters}'

    def box(self, x, y, width, height, colour):
        self.c.setFillColor(HexColor(colour))
        self.c.rect(x, H-y-height, width, height, stroke=0, fill=1)

    def text(self, x, y, value, size, face=SANS, colour=INK, right=False, limit=None):
        width = stringWidth(value, face, size)
        left = x-width if right else x
        if left < L-.1 or left+width > R+.1 or (limit and width > limit+.1):
            raise ValueError((self.c.getPageNumber(), value, width, limit))
        self.c.setFillColor(HexColor(colour))
        self.c.setFont(face, size)
        self.c.drawString(left, H-y, value)
        return width

    def link(self, dest, x, y, width, height):
        if dest not in self.destinations:
            raise ValueError(dest)
        self.c.linkRect('', dest, (x, H-y-height, x+width, H-y), thickness=0)

    def mark(self, dest, title):
        if self.c.getPageNumber() != self.destinations[dest]:
            raise ValueError('Incorrect destination for ' + dest)
        self.c.bookmarkPage(dest)
        self.c.addOutlineEntry(title, dest, 0)

    def footer(self, section):
        page = self.c.getPageNumber()
        self.box(L, 793.7, SPAN, .6, HAIR)
        self.text(L, 812.7, self.repo, 8.5, BOLD, MUTED)
        self.text(R-34, 812.7, section, 8.5, SANS, MUTED, True)
        self.text(R, 812.05, f'{page:02}', 10, BOLD, ACCENT, True)
        if page > 1:
            for x, target, caption in [(L+106, 'contents', 'Contents'), (L+161, self.index, 'Index')]:
                width = self.text(x, 812.7, caption, 8.5, BOLD, ACCENT)
                self.link(target, x-3, 800, width+6, 18)

    def frame(self, title, section, number=None):
        self.box(0, 0, W, 5, ACCENT)
        self.text(L, 36.79, 'INFILTRATOR   /   FILESYSTEMS', 8.6, BOLD, ACCENT)
        tw = self.text(R, 36.51, self.title, 10.5, BOLD, NAVY, True)
        self.link('cover', R-tw-4, 23, tw+4, 19)
        self.box(L, 49.7, SPAN, .6, HAIR)
        self.footer(section)
        prefix = f'CHAPTER   {number:02}     /     ' if number else ''
        self.text(L, 73.97, prefix+section.upper(), 8.8, BOLD, ACCENT)
        size = min(23.8, SPAN/stringWidth(title, SERIF, 1))
        self.text(L, 104.04, title, size, SERIF, NAVY)

    def cover(self, intro, specimen, groups, notes, navigation):
        self.mark('cover', 'Reading guide')
        self.box(0, 0, W, 185, NAVY)
        self.box(L, 29, 27, 3, GOLD)
        self.text(80, 32.15, 'INFILTRATOR   /   STORAGE SYSTEMS', 9, BOLD, WHITE)
        self.text(R, 32.15, 'REFERENCE MANUAL', 9, BOLD, GOLD, True)
        self.text(L, 84.19, self.title, 35, SERIF, WHITE)
        self.text(L, 157.32, f'InfiltratorOS     /     {self.version}     /     {self.ident}',
                  10.3, SANS, '#BBD7DE')
        for j, line in enumerate(intro):
            self.text(L, 216.77 + j*17.49, line, 13, SANS, NAVY)
        title, dest = specimen
        self.text(L, 264.83, title, 15.5, SERIF, ACCENT)
        self.diagram(groups)
        self.link(dest, L, 249, SPAN, 216)
        for j, (heading, lines, target) in enumerate(notes):
            y = 493+j*77
            self.text(L, y, heading, 15.5, SERIF, ACCENT)
            for k, line in enumerate(lines):
                self.text(L, y+19+k*14.66, line, 10.9)
            self.link(target, L, y-15, SPAN, 22+len(lines)*14.66)
        self.box(L, 666, SPAN, 106, TINT)
        self.text(57, 683.8, 'IN THIS MANUAL', 8.6, BOLD, ACCENT)
        for i, (target, label) in enumerate(navigation):
            x, y = (57+244*(i//5), 706+14*(i%5)) if i < 10 else (301, 684)
            page = self.destinations[target]
            self.text(x, y, f'{page:02}', 8.7, BOLD, ACCENT)
            self.text(x+21, y, label, 9.35, SANS if i < 10 else BOLD, NAVY, limit=205)
            self.link(target, x-3, y-10, 231, 14)
        self.footer('Reading guide')
        self.c.showPage()

    def diagram(self, groups):
        # Map and legend come from the same contiguous ranges, including free space.
        side = {16: 4, 64: 8}[groups[-1][0]+1]
        scale, first, x = 184/side, 0, L+201
        self.box(x, 279, R-x, 24, NAVY)
        self.text(x+11, 295, 'Blocks', 10, BOLD, WHITE)
        self.text(x+87, 295, 'Contents', 10, BOLD, WHITE)
        step = 160/len(groups)
        for j, (last, name, colour, text) in enumerate(groups):
            if first > last:
                raise ValueError('Invalid block range')
            for i in range(first, last+1):
                cx, cy = L+(i%side)*scale, 279+(i//side)*scale
                self.box(cx, cy, scale-1.7, scale-1.7, colour)
                size = 14 if side == 4 else 9
                num = f'{i:02}'
                self.text(cx+(scale-1.7-stringWidth(num,BOLD,size))/2,
                          cy+(scale-1.7)/2+.34*size, num, size, BOLD, text)
            y = 303 + j*step
            self.box(x, y, R-x, step, TINT if j%2 == 0 else PALE)
            self.box(x+11, y+step/2-5, 10, 10, colour)
            key = f'{first:02}' + (f'–{last:02}' if first != last else '')
            self.text(x+29, y+step/2+3.5, key, 10, MONO)
            self.text(x+87, y+step/2+3.5, name, 10.5)
            first = last+1

    def contents(self, groups, first, last, links=()):
        key = 'contents' if first == 1 else 'contents2'
        label = f'Chapters {first:02} to {last:02}'
        self.mark(key, 'Contents, '+label.lower())
        self.frame('Contents', label)
        current, y = None, 121
        reserved = 30+20*((len(links)+1)//2) if links else 0
        space = 622 - reserved - 24*len({g for g, _ in groups})
        pitch = min(23, space/len(groups))
        if pitch < 16 or len(groups) != last-first+1:
            raise ValueError('Check contents ranges and page capacity')
        for i, (group, title) in enumerate(groups, first):
            if group != current:
                current = group
                self.box(L, y, SPAN, 19, TINT)
                self.text(L+7, y+13, group.upper(), 9.4, BOLD, ACCENT)
                self.text(R-7, y+13, 'PAGE', 8.3, BOLD, MUTED, True)
                y += 24
            self.text(L+7, y+11, f'{i:02}', 10, BOLD, ACCENT)
            self.text(L+42, y+11, title, 11.1, limit=SPAN-84)
            self.text(R-7, y+11, f'{i+self.offset:02}', 10, BOLD, NAVY, True)
            self.link(f'ch{i}', L, y-1, SPAN, pitch)
            y += pitch
        if links:
            y += 4
            rows = (len(links)+1)//2
            self.box(L, y, SPAN, 26+20*rows, PALE)
            self.text(L+7, y+15, 'QUICK LINKS', 8.7, BOLD, ACCENT)
            for j, (dest, name) in enumerate(links):
                x, yy = L+7+(j%2)*249, y+33+20*(j//2)
                self.text(x, yy, f'{self.destinations[dest]:02}', 10, BOLD, ACCENT)
                self.text(x+26, yy, name, 10.5, limit=211)
                self.link(dest, x-2, yy-12, 238, 17)
            y += 26+20*rows
        if y > 754:
            raise ValueError(('Contents overflow', y))
        target, name = (('contents2', f'Continue to chapters {last+1:02} to {self.chapters}')
                        if first == 1 else ('contents', f'Back to chapters 01 to {first-1:02}'))
        width = self.text(R, 773, name, 9.5, BOLD, ACCENT, True)
        self.link(target, R-width-5, 760, width+5, 18)
        self.c.showPage()
