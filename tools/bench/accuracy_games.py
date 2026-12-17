"""Cards, heads-up displays, signs and game captions. Masks include glyph outlines and trails."""
from functools import reduce
import math

from PIL import Image, ImageChops, ImageDraw, ImageFilter

from accuracy_diagrams import Scene, lettering
from accuracy_interfaces import face, scenery
from ocr_fixtures import Case

FONT = dict(seg='segoeuib.ttf', reg='segoeui.ttf', bahn='bahnschrift.ttf', geo='georgiab.ttf',
            ver='verdanab.ttf', tre='trebucbd.ttf', imp='impact.ttf')

def rot(cx, cy, dx, dy, a):
    """Card-frame offset (y down) to screen, for a card turned a degrees anticlockwise."""
    c, s = math.cos(math.radians(a)), math.sin(math.radians(a))
    return round(cx + dx * c + dy * s), round(cy - dx * s + dy * c)

def quad(cx, cy, w, h, a):
    return [rot(cx, cy, dx, dy, a) for dx, dy in ((-w, -h), (w, -h), (w, h), (-w, h))]

class Play(Scene):
    def __init__(self, size, paper, busy=None):
        super().__init__(size, paper)
        if busy is not None:
            self.image = scenery(size, busy)
            self.draw = ImageDraw.Draw(self.image)
        self.rows, self.boxes = {}, []

    def text(self, x, y, s, px, angle=0, ink='#ffffff', *, fam=None, stack=False, pitch=1, line=None,
             join=False, left=False, outline=None):
        g = lettering(s, px, angle, stack, fam and FONT[fam], pitch)
        layer = Image.new('L', self.image.size)
        layer.paste(g, (x if left else x - g.width // 2, y - g.height // 2))
        return self.ink(layer, s, ink, len(self.rows) if line is None else line, join, outline, 0)

    def words(self, x, y, parts, px, fam='seg', *, outline=None, smear=0, back=None):
        """One baseline line of (word, ink) centred on x; back gives a band colour per word."""
        f, key = face(FONT[fam], px), len(self.rows)
        gap = f.getlength(' ')
        x -= f.getlength(' '.join(w for w, _ in parts)) / 2
        for i, (w, ink) in enumerate(parts):
            if back:
                self.draw.rectangle((round(x - gap / 2), 0, round(x + f.getlength(w) + gap / 2),
                                     self.image.height), fill=back[i])
            layer = Image.new('L', self.image.size)
            ImageDraw.Draw(layer).text((x, y), w, font=f, fill=255, anchor='ls')
            self.ink(layer, w, ink, key, i > 0, outline, smear)
            x += f.getlength(w) + gap

    def ink(self, core, s, ink, key, join, outline, smear):
        if smear:  # Motion trail: fading copies behind the glyphs count as glyph ink.
            core = reduce(ImageChops.lighter, (ImageChops.offset(core, -i, 0).point(
                lambda v, i=i: v * (smear + 1 - i) // (smear + 1)) for i in range(smear + 1)))
        full = core.filter(ImageFilter.MaxFilter(2 * outline[0] + 1)) if outline else core
        box, (w, h) = full.getbbox(), self.image.size
        if not box or min(box[0], box[1], w - box[2], h - box[3]) < 5:
            raise ValueError('Clipped text: ' + s)
        if ImageChops.multiply(self.mask, full).getbbox():
            raise ValueError('Overlapping text: ' + s)
        if outline:
            self.image.paste(outline[1], (0, 0, w, h), full)
        self.image.paste(ink, (0, 0, w, h), core)
        self.mask = ImageChops.lighter(self.mask, full)
        self.rows.setdefault(key, []).append(s)
        box = (box[0] - 3, box[1] - 3, box[2] + 3, box[3] + 3)
        if join:
            p = self.boxes.pop()
            box = (min(p[0], box[0]), min(p[1], box[1]), max(p[2], box[2]), max(p[3], box[3]))
        self.boxes.append(box)
        return box[2] - 3

    def case(self, name, group):
        for i, (l, t, r, b) in enumerate(self.boxes):
            if any(l < r2 and l2 < r and t < b2 and t2 < b for l2, t2, r2, b2 in self.boxes[:i]):
                raise ValueError('Overlapping regions in ' + name)
        reference = '\n'.join(' '.join(self.rows[k]) for k in sorted(self.rows))
        return Case(name, group, self.image, reference, ink_mask=self.mask,
                    ink_regions=tuple((l, t, r - l, b - t) for l, t, r, b in self.boxes))

# Round 1: tabletop cards, each read in its own frame, cards left to right.
CARDS = (('Ember Drake', 'Deal 3 damage.'), ('Tide Oracle', 'Draw 2, discard 1.'),
         ('Iron Wall', 'Block +4/+0'), ('Night Fox', 'Steal 1 coin!'))

def table(name, angles, mirror=False):
    s = Play((250 * len(angles), 300), '#1d4d36')
    for i, a in enumerate(angles):
        cx, cy, (title, rule) = 125 + 250 * i, 150, CARDS[i]
        s.draw.polygon(quad(cx, cy, 70, 98, a), fill='#f3ead3', outline='#6b5a3a', width=3)
        s.text(*rot(cx, cy, 0, -66, a), title, 18, a, '#2a1d12')
        s.text(*rot(cx, cy, 0, 4 if mirror else 30, a), rule, 13, a, '#3b3026', join=True)
        if mirror:  # Two-headed card: the title repeats, inverted, at the far end.
            s.text(*rot(cx, cy, 0, 66, a), title, 18, a + 180, '#2a1d12', join=True)
    return s.case(name, 'play_cards')

def round1():
    yield table('play_cards_upside', (180, 0, 180))
    yield table('play_cards_past90', (115, -125, 150, -160))
    yield table('play_cards_near_flip', (170, -172, 164, 178))
    yield table('play_cards_two_headed', (0, 180, 0), mirror=True)
    yield table('play_cards_upright_control', (0, 0, 0, 0))  # Matched control for past90/near_flip.

# Round 2: small punctuation-heavy HUD counters and stats.
STATS = ('K/D/A: 7/2/11', 'DMG: 1,204.5 (+12%)', 'Crit: 38.6% / x2.25', 'Ping: 42ms; FPS: 143')

def stats(name, px):
    pitch = round(px * 1.9)
    s = Play((px * 13 + 40, pitch * 4 + 30), '#141a22')
    s.draw.rectangle((6, 6, 10, pitch * 4 + 22), fill='#3fa7d6')
    for i, line in enumerate(STATS):
        s.text(22, 15 + pitch * i + pitch // 2, line, px, 0, '#e6edf3', fam='bahn', left=True)
    return s.case(name, 'play_hud')

def counters():
    s, x = Play((760, 150), '#000000', busy=517), 18
    kw = dict(fam='bahn', outline=(2, '#000000'), left=True)
    for text, ink in (('[3/5]', '#ffffff'), ('x12!', '#ffd84a'), ('-0:04.7', '#ff7a6b'),
                      ('#2/16', '#ffffff'), ('+250 XP', '#8dff8a'), ('(1.5x)', '#9fd8ff')):
        x = s.text(x, 46, text, 15, 0, ink, line=0, **kw) + 26
    x = s.text(18, 108, 'Ammo: 24/120 | Mag: 6/6', 14, 0, '#ffffff', line=1, **kw)
    s.text(x + 30, 108, 'HP 63.5%', 14, 0, '#ff9e9e', line=1, **kw)
    return s.case('play_hud_counters_busy', 'play_hud')

def tooltip():
    s = Play((340, 150), '#3a3f46')
    s.draw.rounded_rectangle((10, 10, 330, 140), 6, fill='#101317', outline='#c9a54a', width=2)
    s.text(24, 32, 'Rusted Saber +2', 14, 0, '#e8c25a', left=True)
    for i, line in enumerate(('ATK 12-18 | SPD 1.4/s', 'Cost: 3 (-1); Req. Lv. 24+', '"Sharp." -5% crit, +2 range')):
        s.text(24, 62 + 24 * i, line, 11, 0, '#d0d4da', fam='reg', left=True)
    return s.case('play_hud_tooltip_tiny', 'play_hud')

def pips():
    # Counterexample: pips, dashes and dot pairs sit between labels and digits; only words are text.
    s = Play((460, 170), '#1b1f27')
    for i, (label, value) in enumerate((('Lives', '3'), ('Wave', '12'), ('Keys', '0'))):
        y = 34 + 50 * i
        s.text(20, y, label, 18, 0, '#cfd6df', fam='tre', line=i, left=True)
        for x in range(130, 280, 30):
            if i == 0:
                s.draw.ellipse((x, y - 5, x + 10, y + 5), fill='#e04848' if x < 220 else None, outline='#e04848')
            elif i == 1:
                s.draw.rectangle((x, y - 1, x + 16, y + 2), fill='#8b95a3')
            else:
                s.draw.ellipse((x, y - 9, x + 5, y - 4), fill='#d8b64a')
                s.draw.ellipse((x, y + 4, x + 5, y + 9), fill='#d8b64a')
        s.text(320, y, value, 20, 0, '#ffffff', fam='tre', line=i, left=True)
    return s.case('play_hud_pips_counter', 'play_hud')

def round2():
    yield stats('play_hud_stats_small', 13)
    yield stats('play_hud_stats_control', 22)  # Matched large control.
    yield counters()
    yield tooltip()
    yield pips()

# Round 3: stacked letters on signage and grids, then a letter-grid counterexample.
def parking():
    s = Play((520, 320), '#2b2f33')
    s.draw.rectangle((30, 10, 100, 310), fill='#1f5fa8')
    s.draw.polygon([(52, 282), (78, 282), (65, 300)], fill='#ffffff')
    s.text(65, 150, 'PARKING', 24, stack=True, pitch=1.1)
    s.draw.rectangle((150, 110, 500, 200), fill='#e9e4d8')
    s.text(325, 138, 'Level 2', 26, 0, '#1b1f24')
    s.text(325, 178, 'Bays 40-88', 16, 0, '#4a4f55', fam='ver')
    return s.case('play_stacks_parking', 'play_stacks')

def short(name, stacked):
    s = Play((420, 200), '#5a4636')
    for i, (word, ink) in enumerate((('BAR', '#ff6f91'), ('INN', '#ffe28a'), ('SPA', '#8ff0e4'))):
        x = 80 + 130 * i
        s.draw.rectangle((x - 30, 12, x + 30, 188), fill='#201a17')
        s.text(x, 100, word, 30 if stacked else 26, 0 if stacked else 90, ink, fam='geo',
               stack=stacked, pitch=.95 if stacked else 1)
    return s.case(name, 'play_stacks')

def timetable():
    s = Play((560, 210), '#f7f7f2')
    for y in (20, 105, 190):
        s.draw.line((20, y, 540, y), fill='#b9bdb4', width=2)
    s.draw.line((80, 20, 80, 190), fill='#b9bdb4', width=2)
    for i, (tag, times) in enumerate((('AM', '06:10 06:40 07:15 07:50'), ('PM', '16:05 16:45 17:20 18:00'))):
        y = 62 + 85 * i
        s.text(50, y, tag, 22, 0, '#a23b2a', stack=True, line=i)
        for j, t in enumerate(times.split()):
            s.text(150 + 110 * j, y, t, 20, 0, '#20262c', fam='tre', line=i)
    return s.case('play_stacks_timetable', 'play_stacks')

def tiles():
    # Counterexample: word tiles read across rows; the columns are not words.
    s = Play((300, 300), '#d8cfb8')
    for r, word in enumerate(('CRANE', 'SLOTH', 'PIXEL', 'MANGO', 'TRUCK')):
        for c, ch in enumerate(word):
            x, y = 50 + 48 * c, 54 + 48 * r
            s.draw.rounded_rectangle((x - 21, y - 21, x + 21, y + 21), 4, fill='#f4e7c5', outline='#a8926a')
            s.text(x, y, ch, 24, 0, '#2a2118', line=r, join=c > 0)
        s.rows[r] = [word]
    return s.case('play_stacks_tile_rows', 'play_stacks')

def round3():
    yield parking()
    yield short('play_stacks_short', True)
    yield short('play_stacks_short_rotated', False)  # Matched rotated control.
    yield timetable()
    yield tiles()

# Round 4: game captions under motion, uneven light and per-word contrast.
def karaoke(name, sung):
    s = Play((880, 150), '#10151d')
    s.draw.rounded_rectangle((40, 22, 840, 128), 10, fill='#1b2230')
    s.words(440, 56, [('Captain Ruiz', '#f0b84a')], 18)
    line = 'Hold the gate until the bells stop ringing.'.split()
    s.words(440, 104, [(w, '#ffffff' if i < sung else '#69727f') for i, w in enumerate(line)], 26)
    return s.case(name, 'play_captions')

def motion():
    s = Play((880, 200), '#0d1117')
    for y in range(30, 190, 14):
        s.draw.line((8, y, 120 - y % 50, y), fill='#3a4656', width=2)
        s.draw.line((760 + y % 50, y, 872, y), fill='#3a4656', width=2)
    s.words(440, 100, [('DOUBLE', '#ffcc33'), ('TAKEDOWN', '#ffcc33')], 44, 'imp', smear=8)
    s.words(440, 165, [(w, '#e8eef5') for w in 'Rook: Nice shot, keep moving!'.split()], 22, smear=3)
    return s.case('play_captions_motion', 'play_captions')

def spotlight():
    s = Play((880, 190), '#000000', busy=902)
    for i, text in enumerate(('Vey: The lanterns only burn till dawn.', 'Stay inside the circle of light.')):
        s.words(440, 90 + 50 * i, [(w, '#ffffff') for w in text.split()], 26, outline=(2, '#000000'))
    light = Image.linear_gradient('L').rotate(90).resize(s.image.size).point(lambda v: 255 - v * 160 // 255)
    s.image = ImageChops.multiply(s.image, Image.merge('RGB', (light,) * 3))  # Dims words to the right.
    return s.case('play_captions_spotlight', 'play_captions')

def polarity():
    s = Play((880, 120), '#000000')
    text, inks = 'Follow the river north past the broken mill'.split(), ('#1d2228', '#f2f4f6', '#6f7880', '#8c949c')
    s.words(440, 72, [(w, inks[i % 4]) for i, w in enumerate(text)], 26,
            back=['#252a31' if i % 2 else '#e8edf1' for i in range(len(text))])
    return s.case('play_captions_polarity', 'play_captions')

def round4():
    yield karaoke('play_captions_karaoke', 4)
    yield motion()
    yield spotlight()
    yield polarity()
    yield karaoke('play_captions_control', 99)  # Matched control: uniform white caption.

# Round 5: unseen mixed scenes with wrong-rotation and wrong-stack counterexamples.
def board():
    # Edge spaces face their own side; read by label centre, top to bottom, left to right.
    s = Play((460, 460), '#e9e3d2')
    for v in (20, 120, 230, 340, 440):
        for line in ((v, 20, v, 120), (v, 340, v, 440), (20, v, 120, v), (340, v, 440, v)):
            s.draw.line(line, fill='#6b5d45', width=2)
    s.draw.rectangle((20, 20, 440, 440), outline='#6b5d45', width=3)
    for x, y, text, a in ((70, 70, 'Camp', -135), (175, 70, 'Salt Pier', 180), (285, 70, 'Old Forge', 180),
                          (390, 70, 'Toll', 135), (70, 175, 'Quarry', -90), (390, 175, 'Bell Tower', 90),
                          (230, 230, 'HARBOR TRADE', 0), (70, 285, 'Lantern St', -90), (390, 285, 'Glass Row', 90),
                          (70, 390, 'Rest', -45), (175, 390, 'Mill Road', 0), (285, 390, 'Ferry Dock', 0),
                          (390, 390, 'Start', 45)):
        s.text(x, y, text, 24 if y == 230 else 15, a, '#2d2618')
    return s.case('play_mixed_board_edges', 'play_mixed')

def ambigrams():
    # Counterexample: upright words that still look like words when turned 180 degrees.
    s = Play((440, 200), '#111820')
    for i, text in enumerate(('SWIMS 101', 'pod NOON', 'MOW 69 dollop')):
        s.text(220, 45 + 55 * i, text, 30, 0, '#f4f4f4', fam='ver')
    return s.case('play_mixed_ambigrams_upright', 'play_mixed')

def toolbar():
    # Counterexample: separate one-letter buttons in a column, not the stacked word "BIUS".
    s = Play((240, 280), '#f1f3f5')
    s.text(120, 28, 'Format', 20, 0, '#222222')
    for i, ch in enumerate('BIUS'):
        y = 82 + 52 * i
        s.draw.rounded_rectangle((98, y - 22, 142, y + 22), 6, fill='#ffffff', outline='#9aa3ad', width=2)
        s.text(120, y, ch, 22, 0, '#1f2328')
    return s.case('play_mixed_toolbar_column', 'play_mixed')

def corkboard(name, turned):
    s = Play((920, 300), '#b48a5a')
    for x, a, text, paper in ((150, -100, 'Buy milk', '#fff59d'), (400, 170, 'Call Ines', '#ffccbc'),
                              (650, 8, 'Fix the gate', '#c8e6c9')):
        a = a if turned else 0
        s.draw.polygon(quad(x, 150, 75, 75, a), fill=paper)
        s.text(x, 150, text, 20, a, '#30261c')
    s.draw.rectangle((818, 10, 898, 290), fill='#7b2d3a')
    s.text(858, 150, 'TODO', 24, 0, '#fdf2e0', stack=turned, pitch=1.1)
    return s.case(name, 'play_mixed')

def round5():
    yield board()
    yield ambigrams()
    yield toolbar()
    yield corkboard('play_mixed_corkboard', True)
    yield corkboard('play_mixed_corkboard_control', False)  # Matched upright control.
