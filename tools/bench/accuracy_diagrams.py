"""Binder spines, signed slopes, and flowchart labels."""
from PIL import Image, ImageDraw
from accuracy_interfaces import face
from ocr_fixtures import Case, font


def lettering(text, px, angle, stacked, family=None, pitch=1):
    # Rotate coverage only, so the reference contains no panel or line pixels.
    scale = 4
    typeface = face(family, scale * px) if family else font(scale * px, True)
    tiles = []
    for run in (text if stacked else [text]):
        l, t, r, b = typeface.getbbox(run)
        tile = Image.new('L', (r-l+16, b-t+16))
        ImageDraw.Draw(tile).text((8-l, 8-t), run, font=typeface, fill=255)
        tiles.append(tile.crop(tile.getbbox()))
    pitch = round(scale * px * pitch) if stacked or not family else tiles[0].height
    mask = Image.new('L', (max(i.width for i in tiles), pitch * len(tiles)))
    for index, tile in enumerate(tiles):
        if tile.height > pitch:
            raise ValueError("Letter exceeds its stack position")
        mask.paste(tile, ((mask.width-tile.width)//2, index*pitch+(pitch-tile.height)//2))
    if angle:
        mask = mask.rotate(angle, expand=True, resample=Image.Resampling.BICUBIC)
    mask = mask.resize(tuple(round(n/scale) for n in mask.size), Image.Resampling.LANCZOS)
    return mask.crop(mask.getbbox())


class Scene:
    def __init__(self, size, paper):
        self.image = Image.new('RGB', size, paper)
        self.draw = ImageDraw.Draw(self.image)
        self.mask = Image.new('L', size)
        self.lines = []
        self.regions = []

    def label(self, x, y, text, px, angle=0, stacked=False, ink='#152d40', *, family=None, pitch=1):
        glyphs = lettering(text, px, angle, stacked, family, pitch)
        w, h = glyphs.size
        l, t = x-w//2, y-h//2
        if min(l, t, self.image.width-l-w, self.image.height-t-h) < 4:
            raise ValueError("Clipped diagram label")
        self.image.paste(ink, (l, t, l+w, t+h), glyphs)
        self.mask.paste(glyphs, (l, t))
        self.regions.append((l-4, t-4, w+8, h+8))
        self.lines.append(text)

    def case(self, group, variant):
        return Case(group+'_'+variant, group, self.image,
                    '\n'.join(self.lines), ink_mask=self.mask, ink_regions=tuple(self.regions))


def cases():
    # Read spines left to right. Each stacked column spells one word from the top.
    for variant, angle in [('flat', 0), ('down', -90), ('up', 90), ('stack', 0)]:
        s = Scene((800, 368), '#13212f')
        for i, word in enumerate(('INDEX', 'NOTES', 'DRAFT', 'FILES')):
            x = 115 + 190*i
            s.draw.rounded_rectangle((x-87, 14, x+87, 354), 12,
                                     fill=('#235073', '#245657', '#614466', '#774236')[i])
            s.draw.ellipse((x-17, 290, x+17, 324), fill='#13212f', outline='#9cafbc', width=3)
            s.label(x, 148, word, 36, angle, variant == 'stack', '#ffffff')
        yield s.case('spines', variant)

    # Series annotations, ordered by the first data point of each segment.
    # The graph stays fixed. Each label turns about its own centre.
    for variant, tilt in [('flat', 0), ('slope', 30)]:
        s = Scene((936, 416), '#f8fafc')
        for y in range(40, 385, 43):
            s.draw.line((24, y, 912, y), fill='#dae5ed', width=2)
        points = [(36, 332), (324, 166), (612, 332), (900, 166)]
        s.draw.line(points, fill='#127467', width=5)
        for x, y in points:
            s.draw.ellipse((x-9, y-9, x+9, y+9), fill='#127467')
        for i, title in enumerate(('Early surge', 'Brief decline', 'Late recovery')):
            s.label(180+288*i, 165, title, 25, tilt if i != 1 else -tilt)
        yield s.case('trend', variant)

    # Read the pipeline from left to right. The same labels are progressively
    # enclosed and connected to isolate false positives from line art.
    for variant in ('plain', 'nodes', 'arrows'):
        s = Scene((896, 256), '#f5f8fa')
        edge = '#324d60'
        if variant != 'plain':
            s.draw.ellipse((18, 62, 230, 194), outline=edge, width=4)
            s.draw.polygon([(306, 128), (448, 20), (590, 128), (448, 236)], outline=edge, width=4)
            s.draw.rounded_rectangle((666, 62, 878, 194), 12, outline=edge, width=4)
        if variant == 'arrows':
            for x in (230, 590):
                s.draw.line((x, 128, x+76, 128), fill=edge, width=4)
                s.draw.polygon([(x+76, 128), (x+56, 117), (x+56, 139)], fill=edge)
        for x, text in [(124, 'Load batch'), (448, 'Valid ID?'), (772, 'Save record')]:
            s.label(x, 128, text, 28)
        yield s.case('flow', variant)


def stacks():
    # Bar chart. Category axis labels under each bar, left to right; the title
    # is read first. Stacked labels spell one word per column from the top.
    for variant, angle, stacked in [('stack', 0, True), ('rotated', 90, False)]:
        s = Scene((640, 400), '#ffffff')
        s.label(320, 26, 'Sales', 24)
        for i, (word, height) in enumerate(zip(('EAST', 'WEST', 'NORTH', 'SOUTH'), (150, 90, 190, 120))):
            x = 110 + 140 * i
            s.draw.rectangle((x - 34, 230 - height, x + 34, 230), fill='#4a7fb0')
            s.label(x, 314, word, 22, angle, stacked)
        s.draw.line((40, 231, 600, 231), fill='#5b6670', width=2)
        yield s.case('stacked_chart', variant)

    # Shop front. A narrow vertical blade sign next to a horizontal fascia.
    # Reading order: blade first (left), then the fascia, then the door plate.
    for variant, stacked in [('stack', True), ('flat', False)]:
        s = Scene((560, 420), '#d9d3c7')
        s.draw.rectangle((24, 14, 104, 406), fill='#7a1f24')
        if stacked:
            s.label(64, 210, 'HOTEL', 46, 0, True, '#fff4d6')
        else:
            s.label(64, 210, 'HOTEL', 34, 90, False, '#fff4d6')
        s.draw.rectangle((140, 40, 540, 120), fill='#1f3b4d')
        s.label(340, 80, 'Corner Bakery', 36, ink='#ffffff')
        s.draw.rectangle((280, 180, 400, 406), fill='#6b4f3a')
        s.label(340, 230, 'OPEN', 24, ink='#ffffff')
        yield s.case('stacked_sign', variant)

    # Application window. Upright stacked side tabs on the left edge, read
    # top to bottom, then the horizontal panel title and body line.
    s = Scene((640, 420), '#f3f5f8')
    s.draw.rectangle((0, 0, 56, 420), fill='#26323d')
    for y, word in [(70, 'MAIL'), (200, 'FILES'), (330, 'TASKS')]:
        s.label(28, y, word, 20, 0, True, '#e8eef3')
    s.draw.rectangle((80, 20, 620, 400), fill='#ffffff', outline='#c9d2db')
    s.label(220, 60, 'Inbox', 30)
    s.label(300, 120, 'No new messages today', 22, ink='#44515c')
    yield s.case('stacked_tabs', 'stack')

    # Counterexample: a seat map. Letters are aligned in columns, but each
    # row is read left to right ("A B C D"), never as columns ("AAA").
    s = Scene((520, 330), '#ffffff')
    rows = []
    for r in range(4):
        y = 50 + 76 * r
        s.label(40, y, str(r + 1), 26, ink='#6a7580')
        for c, letter in enumerate('ABCD'):
            x = 130 + 96 * c + (40 if c > 1 else 0)
            s.draw.rounded_rectangle((x - 32, y - 30, x + 32, y + 30), 8, outline='#9aa6b1', width=2)
            s.label(x, y, letter, 30)
        rows.append(' '.join(str(r + 1) + 'ABCD'))
    s.lines = rows
    yield s.case('stacked_seats', 'rows')


class ColumnScene(Scene):
    def label(self, x, y, text, px, family, ink, angle=0, pitch=0):
        fonts = {'serif': 'georgiab.ttf', 'wide': 'verdanab.ttf', 'humanist': 'trebucbd.ttf'}
        super().label(x, y, text, px, angle, bool(pitch), ink, family=fonts[family], pitch=pitch)


def ladder(s, x, top, bottom, colour):
    # Rails with evenly spaced rungs: column-aligned strokes that are not text.
    for rail in (x - 18, x + 18):
        s.draw.line((rail, top, rail, bottom), fill=colour, width=4)
    for y in range(top + 14, bottom, 28):
        s.draw.line((x - 18, y, x + 18, y), fill=colour, width=4)


def column_controls():
    # Marquee: serif stack (loose pitch) or the same word turned, then the board.
    for variant, angle, pitch in [('marquee_stack', 0, 1.25), ('marquee_rotated', 90, 0.0)]:
        s = ColumnScene((600, 420), '#20172a')
        s.draw.rectangle((30, 12, 110, 408), fill='#8c2f39')
        s.label(70, 210, 'CINEMA', 44 if pitch else 40, 'serif', '#ffe9a8', angle, pitch)
        s.draw.rectangle((160, 150, 570, 250), fill='#f4efe2')
        s.label(365, 200, 'Matinee at noon', 32, 'serif', '#2b1d30')
        yield s.case('holdout_columns', variant)

    # Archive shelf, left to right: wide stack, title turned down, tight stack.
    s = ColumnScene((560, 440), '#e8e2d6')
    for x, fill in [(90, '#2e4a62'), (280, '#5a6b3c'), (470, '#7b4b2a')]:
        s.draw.rectangle((x - 50, 16, x + 50, 424), fill=fill)
    s.label(90, 220, 'MINUTES', 28, 'wide', '#ffffff', 0, 1.15)
    s.label(280, 220, 'Annual Reports', 30, 'humanist', '#ffffff', -90)
    s.label(470, 220, 'LEDGERS', 34, 'humanist', '#fff6dc', 0, 1.02)
    yield s.case('holdout_columns', 'shelf')

    # Control: gauge bars and a rung ladder beside a separate number column.
    s = ColumnScene((520, 440), '#f6f8fa')
    s.label(260, 30, 'Pressure', 26, 'wide', '#1d2b36')
    ladder(s, 90, 70, 420, '#8899a6')
    for i, height in enumerate((300, 210, 250, 140)):
        x = 180 + 52 * i
        s.draw.rectangle((x, 420 - height, x + 30, 420), fill='#3c7fb1')
    for i, value in enumerate(('120', '80', '40', '0')):
        s.label(470, 90 + 105 * i, value, 22, 'humanist', '#425360')
    yield s.case('holdout_columns', 'gauge')

    # Lift panel: title turned up, a wide stack, then floor numbers top to bottom.
    s = ColumnScene((520, 460), '#c9ccd1')
    s.label(40, 230, 'Service Lift', 26, 'serif', '#1f2a33', 90)
    s.draw.rectangle((80, 20, 170, 440), fill='#30363d')
    s.label(125, 230, 'FLOORS', 28, 'wide', '#e6edf3', 0, 1.4)
    for i, floor in enumerate(('12', '11', '10', '9', '8')):
        y = 60 + 84 * i
        s.draw.ellipse((300, y - 26, 352, y + 26), outline='#596570', width=4)
        s.label(420, y, floor, 26, 'wide', '#1f2a33')
    yield s.case('holdout_columns', 'lift')

    # Control: equaliser bars and two ladders; only the caption is text.
    s = ColumnScene((560, 360), '#101418')
    for x in (60, 500):
        ladder(s, x, 30, 290, '#4f6170')
    for i, height in enumerate((120, 200, 160, 240, 90, 180, 220, 140)):
        x = 130 + 44 * i
        for y in range(290 - height, 290, 18):
            s.draw.rectangle((x, y, x + 30, y + 12), fill='#47c28a')
    s.label(280, 326, 'Output level', 22, 'humanist', '#d5dde4')
    yield s.case('holdout_columns', 'meter')
