"""Subtitles, game HUDs, progress indicators, keyboard cues and editor text."""
from pathlib import Path
import os
import random

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

from ocr_fixtures import Case, Row, font

FONTS = Path(os.environ['WINDIR']) / 'Fonts'


def face(name, px):
    return ImageFont.truetype(str(FONTS / name), px)


class Scene:
    """Draws text on an RGB image and an independent L mask, tracking lines and regions."""

    def __init__(self, name, group, size, paper):
        self.name, self.group = name, group
        self.image = Image.new('RGB', size, paper)
        self.mask = Image.new('L', size)
        self.lines = {}
        self.boxes = []

    def put(self, line, xy, text, fnt, fill, *, anchor='la', stroke=0, stroke_fill=None, tracking=0,
            clip_fill=None, join=False):
        """Draw text. clip_fill=(box, colour) redraws the part inside box in another colour."""
        layer = Image.new('L', self.image.size)
        draw = ImageDraw.Draw(layer)
        if tracking:
            x, y = xy
            for ch in text:
                if ch != ' ':
                    draw.text((x, y), ch, font=fnt, fill=255, anchor=anchor)
                x += fnt.getlength(ch) + tracking
        else:
            draw.text(xy, text, font=fnt, fill=255, anchor=anchor, stroke_width=stroke, stroke_fill=255)
        box = layer.getbbox()
        w, h = self.image.size
        if not box or box[0] < 1 or box[1] < 1 or box[2] > w - 1 or box[3] > h - 1:
            raise ValueError(f'Clipped text in {self.name}: {text}')
        if ImageChops.multiply(self.mask, layer).getbbox():
            raise ValueError(f'Overlapping text in {self.name}: {text}')
        if stroke:
            core = Image.new('L', self.image.size)
            ImageDraw.Draw(core).text(xy, text, font=fnt, fill=255, anchor=anchor)
            self.image.paste(stroke_fill, (0, 0, w, h), layer)
            self.image.paste(fill, (0, 0, w, h), core)
        else:
            self.image.paste(fill, (0, 0, w, h), layer)
        if clip_fill:
            (l, t, r, b), colour = clip_fill
            part = Image.new('L', self.image.size)
            part.paste(layer.crop((l, t, r, b)), (l, t))
            self.image.paste(colour, (0, 0, w, h), part)
        self.mask = ImageChops.lighter(self.mask, layer)
        self.lines.setdefault(line, []).append(text)
        if join:
            prev = self.boxes.pop()
            box = (min(prev[0], box[0]), min(prev[1], box[1]), max(prev[2], box[2]), max(prev[3], box[3]))
        self.boxes.append(box)

    def case(self):
        w, h = self.image.size
        regions = []
        for l, t, r, b in self.boxes:
            l, t, r, b = max(0, l - 2), max(0, t - 2), min(w, r + 2), min(h, b + 2)
            for x, y, rw, rh in regions:
                if l < x + rw and x < r and t < y + rh and y < b:
                    raise ValueError(f'Overlapping regions in {self.name}')
            regions.append((l, t, r - l, b - t))
        reference = '\n'.join(' '.join(self.lines[k]) for k in sorted(self.lines))
        return Case(self.name, self.group, self.image, reference, ink_mask=self.mask,
                    ink_regions=tuple(regions))


def labelled(name, group, image, rows, reference=None):
    draw = ImageDraw.Draw(image)
    for row in rows:
        box = draw.textbbox((row.x, row.y), row.text, font=font(row.px, row.bold), anchor=row.anchor)
        if min(box[0], box[1], image.width - box[2], image.height - box[3]) < 0:
            raise ValueError('Clipped label in ' + name)
        row.draw(image)
    return Case(name, group, image, reference or '\n'.join(r.text for r in rows), tuple(rows))


def scenery(size, seed):
    """Busy, high-frequency game-like foliage and sky. Contains no glyphs."""
    rng = random.Random(seed)
    w, h = size
    image = Image.new('RGB', size)
    draw = ImageDraw.Draw(image)
    for y in range(h):
        k = y / h
        draw.line((0, y, w, y), fill=(int(120 + 110 * k), int(170 + 50 * k), int(230 - 90 * k)))
    for _ in range(900):
        x, y, r = rng.randrange(w), rng.randrange(h // 4, h), rng.randrange(4, 22)
        g = rng.randrange(70, 210)
        draw.ellipse((x - r, y - r, x + r, y + r),
                     fill=(rng.randrange(20, 120), g, rng.randrange(10, 80)) if rng.random() < .85
                     else (250, 245, 220))
    for _ in range(40):
        x = rng.randrange(w)
        draw.line((x, h, x + rng.randrange(-60, 60), rng.randrange(h // 3, h)), fill=(60, 40, 25), width=3)
    return image.filter(ImageFilter.GaussianBlur(0.6))


def subtitles():
    lines = ('Keep close. The bridge will not hold for long.', 'Mara: Then we cross one at a time.')
    fnt = face('segoeuib.ttf', 26)
    for variant in ('flat', 'outline', 'box'):
        s = Scene(f'subtitle_{variant}', 'game_subtitles', (900, 220), '#1c2330')
        if variant != 'flat':
            s.image = scenery(s.image.size, 71)
        if variant == 'box':
            shade = Image.new('RGBA', s.image.size)
            ImageDraw.Draw(shade).rounded_rectangle((60, 96, 840, 204), 8, fill=(0, 0, 0, 150))
            s.image = Image.alpha_composite(s.image.convert('RGBA'), shade).convert('RGB')
        for i, text in enumerate(lines):
            s.put(i, (450, 132 + 40 * i), text, fnt, '#ffffff', anchor='ms',
                  stroke=2 if variant == 'outline' else 0, stroke_fill='#000000')
        yield s.case()


def progress_bars():
    """Text inverts where the bar fill passes beneath it."""
    fnt, hud = face('segoeuib.ttf', 20), face('bahnschrift.ttf', 22)
    for split in (False, True):
        s = Scene(f'progress_text_{"split" if split else "plain"}', 'two_tone_bars', (640, 200), '#f4f5f7')
        draw = ImageDraw.Draw(s.image)
        bars = (((40, 40, 600, 80), 0.47, 'Installing updates 47%', fnt, '#dfe3ea', '#2f6fd6', '#1d2430'),
                ((40, 120, 600, 160), 0.5, 'HP 70 / 140', hud, '#3a1d1d', '#c8322f', '#f2d6d6'))
        for i, ((l, t, r, b), frac, text, f, track, filled, ink) in enumerate(bars):
            edge = l + round((r - l) * frac) if split else l
            draw.rounded_rectangle((l, t, r, b), 6, fill=track)
            if split:
                draw.rounded_rectangle((l, t, edge, b), 6, fill=filled)
            clip = ((l, t, edge, b), '#ffffff' if ink != '#f2d6d6' else '#1a0d0d') if split else None
            s.put(i, ((l + r) // 2, (t + b) // 2), text, f, ink, anchor='mm', clip_fill=clip)
        yield s.case()


def hud(busy):
    s = Scene(f'hud_{"busy" if busy else "flat"}', 'game_hud', (960, 260), '#26303c')
    if busy:
        s.image = scenery(s.image.size, 1234)
    draw = ImageDraw.Draw(s.image)
    big, small = face('bahnschrift.ttf', 30), face('segoeuib.ttf', 18)
    kw = dict(stroke=2, stroke_fill='#101010')
    # Top row, left to right: level badge, heart, coin, clock.
    draw.rounded_rectangle((20, 18, 110, 60), 8, fill='#5b3fa0')
    s.put(0, (65, 39), 'Lv 23', small, '#ffffff', anchor='mm')
    draw.ellipse((140, 24, 158, 42), fill='#e03b3b')
    draw.ellipse((154, 24, 172, 42), fill='#e03b3b')
    draw.polygon([(141, 36), (171, 36), (156, 55)], fill='#e03b3b')
    s.put(0, (184, 39), '87/120', big, '#ffffff', anchor='lm', **kw)
    draw.ellipse((640, 22, 674, 56), fill='#e8b730', outline='#8a6410', width=3)
    draw.ellipse((650, 32, 664, 46), outline='#8a6410', width=2)
    s.put(0, (684, 39), '12,450', big, '#ffe58a', anchor='lm', **kw)
    draw.ellipse((818, 22, 852, 56), outline='#ffffff', width=3)
    draw.line((835, 39, 835, 27), fill='#ffffff', width=3)
    draw.line((835, 39, 845, 39), fill='#ffffff', width=3)
    s.put(0, (862, 39), '04:32', big, '#ffffff', anchor='lm', **kw)
    # Bottom row: objective, then ammo counter.
    draw.rectangle((20, 196, 26, 236), fill='#f2c14e')
    s.put(1, (38, 216), 'Reach the harbour before dusk', small, '#ffffff', anchor='lm', **kw)
    s.put(1, (940, 216), '18 | 90', big, '#ffffff', anchor='rm', **kw)
    return s.case()


def menu(tracked):
    s = Scene(f'menu_caps_{"tracked" if tracked else "normal"}', 'tracked_caps', (520, 300), '#0f141c')
    fnt = face('bahnschrift.ttf', 24)
    for i, text in enumerate(('CONTINUE', 'NEW GAME', 'LOAD SAVE 3', 'QUIT TO DESKTOP')):
        y = 40 + 62 * i
        if i == 0:
            ImageDraw.Draw(s.image).rectangle((24, y - 8, 30, y + 32), fill='#e8b04a')
        s.put(i, (48, y), text, fnt, '#e8b04a' if i == 0 else '#c9d2de', anchor='la',
              tracking=9 if tracked else 0)
    return s.case()


def terminal():
    s = Scene('terminal_cursor', 'terminal', (760, 230), '#0c0c0c')
    fnt = face('consola.ttf', 18)
    draw = ImageDraw.Draw(s.image)
    cell = fnt.getlength('M')
    lines = ('PS C:\\work\\atlas> git status -sb', '## main...origin/main [ahead 2]',
             ' M src/route_map.cpp', '?? notes/todo-v2.txt', 'PS C:\\work\\atlas> ls -la')
    for i, text in enumerate(lines):
        y = 22 + 38 * i
        colour = '#ef5b5b' if text.startswith(' M') else '#7fd88f' if text.startswith('??') else '#d6d6d6'
        if i == len(lines) - 1:
            # Block cursor over the final character, which is drawn inverted.
            x = 20 + cell * (len(text) - 1)
            draw.rectangle((round(x), y - 2, round(x + cell), y + 22), fill='#d6d6d6')
            s.put(i, (20, y), text[:-1], fnt, colour)
            s.put(i, (round(x), y), text[-1], fnt, '#0c0c0c', join=True)
            s.lines[i] = [text]
        else:
            s.put(i, (20, y), text, fnt, colour)
    # Idle cursor after a prompt on the first line: a bar-like block, not a letter.
    x = 20 + cell * (len(lines[0]) + 1)
    draw.rectangle((round(x), 20, round(x + cell), 44), fill='#6a6a6a')
    return s.case()


def row_line(parts, y, px, *, bold=False, x=24):
    """Sequential Rows on one line; parts are (text, ink, paper, flat). Returns rows and segment boxes."""
    rows, spans, f = [], [], font(px, bold)
    for text, ink, paper, flat in parts:
        width = f.getlength(text)
        rows.append(Row(round(x), y, px, text, ink, paper, bold, 'lt', flat))
        spans.append((round(x), round(x + width)))
        x += width + f.getlength(' ') + 6  # Row word regions pad 4 px at each end.
    return rows, spans


def editor_marks():
    paper, ink = '#ffffff', '#1f2328'
    image = Image.new('RGB', (760, 190), paper)
    draw = ImageDraw.Draw(image)
    rows = []
    # Line 1: selected words become white on blue mid-sentence.
    r, spans = row_line((('The review moved to', ink, paper, True),
                         ('Thursday at 3 pm', '#ffffff', '#2563c9', True),
                         ('in room B.', ink, paper, True)), 24, 20)
    l, rr = spans[1]
    draw.rectangle((l - 3, 22, rr + 3, 52), fill='#2563c9')
    rows += r
    # Line 2: search hit highlight in yellow.
    r, spans = row_line((('Find all invoices from', ink, paper, True), ('Hollis', ink, '#ffe066', True),
                         ('in March', ink, paper, True)), 72, 20)
    l, rr = spans[1]
    draw.rectangle((l - 2, 70, rr + 2, 100), fill='#ffe066')
    rows += r
    # Line 3: misspellings with red squiggles; read literally, never corrected.
    r, spans = row_line((('Plese', ink, paper, False), ('check the', ink, paper, True),
                         ('shedule', ink, paper, False), ('before Friday.', ink, paper, True)), 120, 20)
    f = font(20)
    base = 120 + f.getbbox('Plese', anchor='lt')[3] + 2
    for i in (0, 2):
        l, rr = spans[i]
        draw.line([(x, base + (2 if (x - l) // 3 % 2 else 0)) for x in range(l, rr + 1, 3)],
                  fill='#e02424', width=1)
    rows += r
    image2 = labelled('editor_marks', 'text_decorations', image, rows,
                      'The review moved to Thursday at 3 pm in room B.\nFind all invoices from Hollis in March\n'
                      'Plese check the shedule before Friday.')
    return image2


def links_and_prices():
    paper, ink, link = '#ffffff', '#1f2328', '#0b57d0'
    image = Image.new('RGB', (700, 210), paper)
    draw = ImageDraw.Draw(image)
    rows = []
    # Underlined links: the underline touches descenders in g, p and y.
    r, spans = row_line((('Read our', ink, paper, True), ('privacy policy', link, paper, False),
                         ('or the', ink, paper, True), ('getting started guide', link, paper, False)), 22, 18)
    f = font(18)
    under = 22 + f.getbbox('x', anchor='lt')[3] + 2
    for i in (1, 3):
        draw.line((spans[i][0], under, spans[i][1], under), fill=link, width=1)
    rows += r
    # Price with strikethrough, new price, and a discount badge.
    r, spans = row_line((('Was', '#6b7280', paper, True), ('$49.99', '#6b7280', paper, False),
                         ('now', ink, paper, True)), 80, 22)
    l, rr = spans[1]
    mid = 80 + (f2 := font(22)).getbbox('4', anchor='lt')[1] + (f2.getbbox('4', anchor='lt')[3] - f2.getbbox('4', anchor='lt')[1]) // 2
    draw.line((l - 1, mid, rr + 1, mid), fill='#6b7280', width=2)
    rows += r
    x = spans[2][1] + 12
    rows.append(Row(x, 76, 28, '$29.99', '#b42318', paper, True))
    bx = x + round(font(28, True).getlength('$29.99')) + 16
    draw.rounded_rectangle((bx, 78, bx + 70, 110), 6, fill='#d92d20')
    rows.append(Row(bx + 35, 84, 18, '-40%', '#ffffff', '#d92d20', True, 'mt'))
    rows.append(Row(24, 134, 15, '4.6 out of 5 stars (1,283 reviews)', '#4b5563', paper))
    rows.append(Row(24, 166, 13, 'Free delivery by Tue 14 Jan', '#067647', paper))
    return labelled('links_prices', 'text_decorations', image, rows,
                    'Read our privacy policy or the getting started guide\nWas $49.99 now $29.99 -40%\n'
                    '4.6 out of 5 stars (1,283 reviews)\nFree delivery by Tue 14 Jan')


def keycaps():
    paper, ink = '#f7f7f8', '#202124'
    image = Image.new('RGB', (720, 150), paper)
    draw = ImageDraw.Draw(image)
    rows = []
    for y, parts in ((30, ('Press', '[Ctrl]', '+', '[Shift]', '+', '[S]', 'to save a copy')),
                     (92, ('Hold', '[Alt]', 'and drag to duplicate'))):
        x, px = 24, 18
        for part in parts:
            key = part.startswith('[')
            text = part.strip('[]')
            f = font(px, key)
            w = f.getlength(text)
            if key:
                draw.rounded_rectangle((x, y - 6, x + w + 16, y + 28), 5, fill='#ffffff', outline='#9aa0a6',
                                       width=1)
                draw.line((x + 3, y + 29, x + w + 13, y + 29), fill='#9aa0a6', width=2)
                rows.append(Row(round(x + 8), y, px, text, ink, '#ffffff', True))
                x += w + 16 + 8
            else:
                rows.append(Row(round(x), y, px, text, ink, paper))
                x += w + 8
    return labelled('keycap_shortcuts', 'inline_keys', image, rows,
                    'Press Ctrl + Shift + S to save a copy\nHold Alt and drag to duplicate')


def cases():
    yield from subtitles()
    yield from progress_bars()
    yield hud(False)
    yield hud(True)
    yield menu(False)
    yield menu(True)
    yield terminal()
    yield editor_marks()
    yield links_and_prices()
    yield keycaps()
