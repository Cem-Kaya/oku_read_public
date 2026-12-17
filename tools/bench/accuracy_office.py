"""Document scans, literal developer strings, file tabs, annotations and mixed headers."""
from dataclasses import replace

from accuracy_diagrams import Scene


def round1():
    # A receipt fragment with a separately stamped endorsement. Preserve the
    # original field order even when the whole sheet was fed in backwards.
    for name, angle, stamp in [('straight', 0, 0), ('inverted_seal', 0, 180),
                               ('slanted_seal', 0, -22), ('sideways', 90, 0),
                               ('reversed', 180, 0)]:
        s = Scene((300, 460) if angle == 90 else (460, 300), '#efece3')
        s.draw.rectangle((9, 9, s.image.width-10, s.image.height-10), outline='#c0bdb4', width=2)
        for y, text, px in [(44, 'Transit reimbursement', 28), (88, 'Ticket No. 72634', 19),
                            (128, 'Fare paid   GBP 13.40', 21), (215, 'REFUNDED', 32)]:
            x, y = {0: (230, y), 90: (y, 230), 180: (230, 300-y)}[angle]
            if px == 32:
                s.label(x, y, text, px, angle+stamp, ink='#a4373c')
            else:
                s.label(x, y, text, px, angle, family='times.ttf')
        yield s.case('work_receipt', name)


def round2():
    # Each literal occupies a single row in the build inspector.
    digest = 'acd076b3b530ec81072f903b121ad63cfbe26ab0997de88396fd4562cc4ab4cd'
    for name, px, field, value in [
        ('large', 19, 'SHA-256', digest), ('small', 13, 'SHA-256', digest),
        ('module', 14, 'Module', '@build/wasm-targets:win32_x64+simd128@0.13.7-rc.1'),
        ('trace', 13, 'Trace ID', '00-4c2b20d82a214713b5ba716230cc9387-ed149102933b0e8b-01'),
        ('filter', 15, 'Filter', 'src/**/tests/{io,ui}/[A-Z]*_fixture.?(spec|test).ts'),
    ]:
        s = Scene((760, 212), '#151b26')
        s.draw.rectangle((0, 0, 759, 40), fill='#344257')
        s.draw.rounded_rectangle((15, 84, 745, 130), 5, fill='#0b1019', outline='#687588')
        s.label(380, 21, 'Build inspector', 19, ink='#ffffff')
        s.label(380, 64, field, 16, ink='#bbcadf')
        s.label(380, 107, value, px, family='consola.ttf', ink='#98e6c2')
        s.label(380, 154, 'stage[2]: pack -> verify', 15, family='consola.ttf', ink='#f3c187')
        s.label(380, 188, 'exit=0; warnings: 0/12', 14, family='consola.ttf', ink='#bac7da')
        yield replace(s.case('work_build', name), long_word=value)


def round3():
    # Read folders left to right. Gridded bin addresses instead read across
    # each row. Their short cells must not fuse into words down the columns.
    for name, pitch in [('flat', 0), ('tight', .87), ('loose', 1.45),
                        ('bins', None), ('mixed', 1.1)]:
        s = Scene((540, 308), '#433d39')
        for i, word in enumerate(('TAX', 'CLAIMS', 'LEASE', 'WILLS')):
            x = 75 + i*130
            colour = ('#f4cb8a', '#efb480', '#f9dfae', '#e4c18f')[i]
            s.draw.rounded_rectangle((x-53, 16, x+12, 66), 9, fill=colour)
            s.draw.rounded_rectangle((x-58, 36, x+58, 294), 8, fill=colour)
            s.draw.rectangle((x-49, 52, x+49, 278), fill='#fffaf1', outline='#987451')
            if pitch is not None:
                angle = 90 if name == 'mixed' and i % 2 else 0
                s.label(x, 165, word, 23, angle, bool(pitch and not angle), pitch=pitch or 1)
        if name == 'bins':
            for j, row in enumerate(('A 3 B 8', 'D 5 F 2', 'J 9 K 6', 'P 4 R 1')):
                for i, cell in enumerate(row.split()):
                    x, y = 75+i*130, 84+j*54
                    s.draw.rectangle((x-44, y-24, x+44, y+24), outline='#ae997d')
                    s.label(x, y, cell, 22)
        yield s.case('work_tabs', name)


def round4():
    # Tracked edits on an extract. Draw decorations before the type so
    # every coverage sample in the independent mask survives compositing.
    for name in ('clean', 'marker', 'strike', 'faded', 'combined'):
        s = Scene((622, 268), '#fffdf6')
        s.draw.line((426, 14, 426, 254), fill='#ded8cf')
        s.draw.rounded_rectangle((444, 70, 606, 193), 6, fill='#f4e6de')
        if name in ('marker', 'combined'):
            s.draw.polygon([(56, 88), (346, 74), (352, 101), (60, 114)], fill='#f5df64')
            s.draw.rectangle((132, 165, 361, 190), fill='#bde1ca')
        if name in ('strike', 'combined'):
            s.draw.line((97, 136, 310, 136), fill='#b44344', width=2)
            s.draw.line((82, 192, 332, 192), fill='#187259', width=2)
        faint = name in ('faded', 'combined')
        s.label(212, 39, 'Lease amendment', 26)
        s.label(212, 94, 'Clause 9(b): renewal period', 23, family='times.ttf')
        s.label(212, 136, 'Thirty calendar days', 22, ink='#ad7973' if faint else '#853039')
        s.label(212, 178, 'Fifteen business days', 22, ink='#608a7e' if faint else '#144e41')
        s.label(212, 232, 'Effective 08 Nov 2027', 18, family='timesi.ttf')
        for j, text in enumerate(('Editor note', 'Check dates', 'with legal.')):
            s.label(525, 96+j*35, text, 18, family='segoeui.ttf', ink='#927b78' if faint else '#633837')
        yield s.case('work_edits', name)


def round5():
    # Mail merge field mapper. Read title, table by rows, then footer
    # buttons. Short field codes are upright even beside rotated headers.
    for name, angle in [('plain', 0), ('left', 90), ('right', -90),
                        ('stack', 0), ('codes', 0)]:
        s = Scene((648, 380), '#f4f6fa')
        s.draw.rectangle((0, 0, 647, 41), fill='#204b6f')
        s.label(324, 21, 'Mail merge assistant', 20, ink='#ffffff')
        s.draw.rectangle((17, 51, 630, 162), fill='#d9e5f2')
        for x, title in zip((60, 208, 405, 562), ('KEY', 'SOURCE', 'FIELD', 'USE')):
            s.label(x, 106, title, 16, angle, name == 'stack')
        rows = [('A', 'Salutation', 'Title', 'Y'), ('C', 'Family name', 'Last', 'Y'),
                ('E', 'Postal code', 'Zip', 'N'), ('G', 'Locality', 'City', 'Y')]
        for j, (key, source, field, use) in enumerate(rows):
            y = 182+39*j
            s.draw.rectangle((17, y-19, 630, y+19), fill='#ffffff', outline='#d7dfe9')
            s.draw.rounded_rectangle((322, y-15, 488, y+15), 3, outline='#8492a8')
            s.draw.polygon([(465, y-3), (477, y-3), (471, y+4)], fill='#405574')
            if name == 'codes':
                field = ('01', '04', '06', '09')[j]
            for x, text in ((60, key), (208, source), (405, field), (562, use)):
                s.label(x, y, text, 17, family='segoeui.ttf')
        for x, text, colour in [(401, 'Cancel', '#485e76'), (561, 'Preview', '#1760a1')]:
            s.draw.rounded_rectangle((x-69, 331, x+69, 369), 5, fill=colour)
            s.label(x, 350, text, 17, ink='#ffffff')
        yield s.case('work_merge', name)
