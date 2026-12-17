"""Matched controls for wide letter spacing and changes in text contrast."""
from PIL import Image, ImageDraw

from accuracy_interfaces import Scene, face, scenery


def _span(fnt, text, tracking):
    if not tracking:
        return fnt.getlength(text)
    return sum(fnt.getlength(ch) for ch in text) + tracking * max(0, len(text) - 1)


def separate_words():
    """Ordinary short headings that can look like tracked capitals."""
    headers = ('A NEW', 'I SEE', 'A WALK', 'A CAT', 'A WAY', 'I AM', 'A MAP',
               'X RAY', 'TYPE A', 'I GO', 'A B C', 'A B TEST', 'A B C D', 'B AND W',
               'UP TO', 'I WIN', 'I KNOW', 'A GRID')
    for i, text in enumerate(headers):
        scene = Scene(f'heading_{i}', 'separate_words', (360, 96), '#202530')
        scene.put(0, (26, 28), text, face('segoeuib.ttf', 26), '#f5f5ff')
        yield scene.case()


def _menu(tracked):
    name = 'spacing_menu_tracked' if tracked else 'spacing_menu_control'
    group = 'spacing_menu' if tracked else 'spacing_menu_control'
    s = Scene(name, group, (560, 340), '#0d121a')
    d = ImageDraw.Draw(s.image)
    d.rounded_rectangle((18, 16, 542, 324), 10, fill='#141c27', outline='#29374a', width=2)
    d.line((36, 68, 524, 68), fill='#2a3a50', width=1)
    s.put(0, (40, 30), 'PAUSE MENU', face('bahnschrift.ttf', 20), '#9fb2c8', tracking=5 if tracked else 0)
    fnt = face('bahnschrift.ttf', 24)
    for i, text in enumerate(('CONTINUE', 'LOAD CHECKPOINT', 'AUDIO SETTINGS', 'QUIT TO TITLE'), 1):
        y = 34 + 56 * i
        if i == 1:
            d.rectangle((34, y - 8, 526, y + 34), fill='#1d2a3b')
            d.rectangle((34, y - 8, 40, y + 34), fill='#eab34c')
        s.put(i, (54, y), text, fnt, '#f7d07a' if i == 1 else '#d6dee8', tracking=7 if tracked else 0)
    return s.case()


def _title_card(tracked):
    name = 'spacing_title_wide' if tracked else 'spacing_title_control'
    group = 'spacing_title' if tracked else 'spacing_title_control'
    s = Scene(name, group, (760, 260), '#0d121a')
    s.image = scenery(s.image.size, 404)
    scrim = Image.new('RGBA', s.image.size)
    ImageDraw.Draw(scrim).rectangle((0, 34, 760, 226), fill=(10, 14, 22, 205))
    s.image = Image.alpha_composite(s.image.convert('RGBA'), scrim).convert('RGB')
    d = ImageDraw.Draw(s.image)
    for y in (46, 214):
        d.line((120, y, 640, y), fill='#b99352', width=1)
        d.polygon([(380, y - 5), (385, y), (380, y + 5), (375, y)], fill='#d6b472')
    specs = ((0, 62, 'CHAPTER IV', face('bahnschrift.ttf', 15), '#d6b472', 5),
             (1, 100, 'CITADEL OF ASH', face('georgia.ttf', 32), '#f7f3e8', 11),
             (2, 166, 'THE SUNKEN CAUSEWAY', face('georgia.ttf', 17), '#c8d0dc', 6))
    for line, y, text, fnt, fill, tr in specs:
        t = tr if tracked else 0
        x = round(380 - _span(fnt, text, t) / 2)
        s.put(line, (x, y), text, fnt, fill, tracking=t)
    return s.case()


def _mixed_hud():
    s = Scene('spacing_mixed_hud', 'spacing_menu', (640, 300), '#111720')
    d = ImageDraw.Draw(s.image)
    d.rounded_rectangle((16, 16, 624, 284), 10, fill='#18202c', outline='#2d3b4e', width=2)
    s.put(0, (38, 34), 'DISPLAY OPTIONS', face('bahnschrift.ttf', 18), '#8eb4e6', tracking=6)
    body = face('segoeui.ttf', 18)
    for idx, (label, val) in enumerate((('Screen Mode', 'Borderless Window'),
                                        ('Shadow Quality', 'High 60 FPS')), 1):
        y = 32 + 52 * idx
        d.rounded_rectangle((336, y - 6, 598, y + 30), 6, fill='#222d3d', outline='#36465d', width=1)
        s.put(idx, (38, y), label, body, '#d6dee8')
        s.put(idx, (354, y), val, body, '#f1f5f9')
    d.line((36, 186, 604, 186), fill='#2a394c', width=1)
    btn_fnt = face('bahnschrift.ttf', 18)
    buttons = ((38, 'DEFAULTS', '#243142', '#d6dee8'),
               (242, 'CANCEL', '#243142', '#d6dee8'),
               (446, 'APPLY', '#2b6cb0', '#ffffff'))
    for bx, text, bg, fg in buttons:
        d.rounded_rectangle((bx, 210, bx + 156, 254), 6, fill=bg, outline='#42556f', width=1)
        tx = round(bx + 78 - _span(btn_fnt, text, 5) / 2)
        s.put(3, (tx, 223), text, btn_fnt, fg, tracking=5)
    return s.case()


def _columns_counter():
    s = Scene('spacing_columns_counter', 'spacing_counterexample', (600, 280), '#f8fafc')
    d = ImageDraw.Draw(s.image)
    d.rounded_rectangle((18, 16, 582, 264), 8, fill='#ffffff', outline='#cbd5e1', width=1)
    d.rectangle((19, 17, 581, 64), fill='#e8eef5')
    xs = tuple(212 + 64 * c for c in range(6))
    for cx in xs:
        d.line((cx - 32, 17, cx - 32, 263), fill='#e2e8f0', width=1)
    hdr, cell, row_fnt = face('segoeuib.ttf', 17), face('segoeuib.ttf', 18), face('segoeui.ttf', 17)
    s.put(0, (36, 30), 'UNIT', hdr, '#334155')
    for cx, col in zip(xs, ('A', 'B', 'C', 'D', 'E', 'F'), strict=True):
        s.put(0, (cx, 40), col, cell, '#1e293b', anchor='mm')
    rows = (('Vanguard', ('S', 'A', 'B', 'A', 'C', 'B')),
            ('Sentinel', ('A', 'B', 'A', 'S', 'B', 'C')),
            ('Striker', ('B', 'A', 'C', 'B', 'A', 'S')))
    for idx, (unit, grades) in enumerate(rows, 1):
        y = 34 + 62 * idx
        d.line((19, y - 32, 581, y - 32), fill='#e2e8f0', width=1)
        s.put(idx, (36, y - 10), unit, row_fnt, '#0f172a')
        for cx, g in zip(xs, grades, strict=True):
            s.put(idx, (cx, y), g, cell, '#0f766e' if g == 'S' else '#334155', anchor='mm')
    return s.case()


def _shortcuts_counter():
    s = Scene('spacing_shortcuts_counter', 'spacing_counterexample', (660, 280), '#151a22')
    d = ImageDraw.Draw(s.image)
    d.rounded_rectangle((16, 16, 644, 264), 10, fill='#1c232e', outline='#303c4e', width=2)
    key_fnt, lbl_fnt = face('segoeuib.ttf', 18), face('segoeui.ttf', 18)

    def keycap(line, x, y, ch, bg='#2a3444', edge='#5c6e87', w=34):
        d.rounded_rectangle((x, y, x + w, y + 36), 5, fill=bg, outline=edge, width=1)
        d.line((x + 3, y + 37, x + w - 3, y + 37), fill='#0d121a', width=2)
        s.put(line, (x + w // 2, y + 18), ch, key_fnt, '#f8fafc', anchor='mm')

    for i, ch in enumerate(('W', 'A', 'S', 'D')):
        keycap(0, 36 + 44 * i, 36, ch)
    s.put(0, (224, 54), 'Move', lbl_fnt, '#cbd5e1', anchor='lm')
    for i, ch in enumerate(('Q', 'E', 'R', 'F')):
        keycap(0, 344 + 44 * i, 36, ch)
    s.put(0, (532, 54), 'Skills', lbl_fnt, '#cbd5e1', anchor='lm')

    s.put(1, (36, 134), 'Format', lbl_fnt, '#94a3b8', anchor='lm')
    for i, ch in enumerate(('B', 'I', 'U', 'S')):
        keycap(1, 128 + 38 * i, 116, ch, bg='#253041', edge='#3e4e66', w=32)
    s.put(1, (318, 134), 'Slot', lbl_fnt, '#94a3b8', anchor='lm')
    for i, ch in enumerate(('1', '2', '3', '4', '5')):
        keycap(1, 378 + 40 * i, 116, ch, bg='#253041', edge='#3e4e66', w=32)

    for i, (k, word) in enumerate((('Y', 'Yes'), ('N', 'No'), ('M', 'Map'), ('X', 'Exit'))):
        bx = 36 + 150 * i
        keycap(2, bx, 196, k, bg='#26384d', edge='#5f82a8', w=32)
        s.put(2, (bx + 44, 214), word, lbl_fnt, '#e2e8f0', anchor='lm')
    return s.case()


def spaced_labels():
    yield _menu(False)
    yield _menu(True)
    yield _title_card(False)
    yield _title_card(True)
    yield _mixed_hud()
    yield _columns_counter()
    yield _shortcuts_counter()


def contrast_cases():
    for challenge in (False, True):
        variant = 'tight' if challenge else 'control'
        scene = Scene('contrast_hud_' + variant, 'contrast_counters_' + variant,
                      (320, 192), '#101923')
        draw = ImageDraw.Draw(scene.image)
        digits = face('bahnschrift.ttf', 17)
        for row, (label, value) in enumerate((('AMMO', '11/120'), ('TIME', '01:17'),
                                               ('LAPS', '3/12'), ('FUEL', '8.6%'))):
            y = 30 + 44 * row
            draw.rounded_rectangle((20, y - 16, 300, y + 16), 5, fill='#223448')
            scene.put(row, (34, y), label, digits, '#bdcfdf', anchor='lm')
            right = 282
            if challenge:
                right -= round(sum(digits.getlength(ch) - 1 for ch in value[:-1]))
            scene.put(row, (right, y), value, digits, '#ffdc83', anchor='rm',
                      tracking=-1 if challenge else 0)
        yield scene.case()

        variant = 'split' if challenge else 'control'
        scene = Scene('contrast_progress_' + variant, 'contrast_bars_' + variant,
                      (504, 188), '#202630')
        for row, (percent, label) in enumerate(((41, 'Copying 41%'), (52, 'Restoring 52%'),
                                                 (57, 'Verifying 57%'))):
            y = 40 + 54 * row
            scene.image.paste('#edf2f5', (32, y - 16, 472, y + 16))
            fill = (32, y - 16, 32 + round(440 * percent / 100), y + 16)
            scene.image.paste('#064886' if challenge else '#9bd1ff', fill)
            scene.put(row, (252, y), label, face('segoeuib.ttf', 17), '#111827',
                      anchor='mm', clip_fill=(fill, '#ffffff') if challenge else None)
        yield scene.case()

        variant = 'inverted' if challenge else 'control'
        scene = Scene('contrast_selection_' + variant, 'contrast_editor_' + variant,
                      (560, 218), '#fafafa')
        mono = face('consola.ttf', 19)
        for row, (line, selected) in enumerate((('Export report as plain text', 'port report as pl'),
                                                 ('Include page numbers', 'page numbers'),
                                                 ('Keep original formatting', 'Keep original'))):
            y = 36 + row * 43
            start = line.index(selected)
            x = 28 + round(mono.getlength(line[:start]))
            box = (x, y - 14, x + round(mono.getlength(selected)), y + 14)
            scene.image.paste('#153e88' if challenge else '#cbe4ff', box)
            scene.put(row, (28, y), line, mono, '#151515', anchor='lm',
                      clip_fill=(box, '#ffffff') if challenge else None)
        draw = ImageDraw.Draw(scene.image)
        for x, label, paper, ink in ((348, 'Cancel', '#e2e7ec', '#141d26'),
                                     (468, 'Apply', '#145995', '#ffffff')):
            draw.rounded_rectangle((x - 52, 158, x + 52, 196), 6, fill=paper)
            scene.put(3, (x, 177), label, face('segoeui.ttf', 16), ink, anchor='mm')
        yield scene.case()


def _center(s, line, cx, y, text, fnt, fill, tr):
    span = sum(fnt.getlength(c) for c in text) + tr * max(0, len(text) - 1)
    s.put(line, (round(cx - span / 2), y), text, fnt, fill, tracking=tr)

def _map_chart():
    s = Scene('holdout_spacing_map_chart', 'holdout_spacing_maps', (680, 340), '#b7cfe0')
    d = ImageDraw.Draw(s.image)
    for seg in ((170, 0, 170, 340), (340, 0, 340, 340), (510, 0, 510, 340), (0, 70, 680, 70), (0, 224, 680, 224)):
        d.line(seg, fill='#a4bfd4')
    for poly, bg, edge in (([(0, 74), (244, 86), (266, 146), (232, 204), (0, 212)], '#ebe3cf', '#9c8f78'),
                           ([(304, 88), (680, 78), (680, 210), (324, 206), (296, 152)], '#ebe3cf', '#9c8f78'),
                           ([(0, 276), (680, 268), (680, 340), (0, 340)], '#e4dbc4', '#9c8f78'),
                           ([(634, 18), (640, 36), (654, 40), (640, 44), (634, 62), (628, 44), (614, 40), (628, 36)], '#466885', None)):
        d.polygon(poly, fill=bg, outline=edge)
    land = face('pala.ttf', 18)
    s.put(1, (26, 134), 'ALDERNEY', land, '#3b2f24', tracking=8)
    s.put(1, (326, 134), 'GREYSTONE CAPE', land, '#3b2f24', tracking=7)
    for row in ((0, 305, 24, 'NORTHERN STRAIT', face('palab.ttf', 22), '#1c3d59', 10),
                (2, 340, 228, 'KELP BASIN', face('palab.ttf', 20), '#1c3d59', 9),
                (3, 340, 298, 'OLD HARBOUR POINT', face('pala.ttf', 16), '#4a3a2a', 6)):
        _center(s, *row)
    return s.case()

def _circuit_diagram():
    s = Scene('holdout_spacing_circuit_diagram', 'holdout_spacing_diagrams', (680, 320), '#f4f7fb')
    d = ImageDraw.Draw(s.image)
    for box, r, bg, edge in (((14, 14, 666, 306), 8, '#ffffff', '#cbd5e1'), ((38, 82, 310, 138), 6, '#f8fbff', '#3b6ea5'),
                             ((370, 82, 642, 138), 6, '#f8fbff', '#3b6ea5'), ((92, 174, 588, 226), 6, '#e8f1fb', '#1d4e89'),
                             ((38, 250, 310, 292), 6, '#f8fafc', '#64748b'), ((370, 250, 642, 292), 6, '#f8fafc', '#64748b')):
        d.rounded_rectangle(box, r, fill=bg, outline=edge, width=2)
    for seg, c, w in (((34, 62, 646, 62), '#dbe4ee', 1), ((310, 110, 362, 110), '#3b6ea5', 2),
                      ((174, 138, 174, 168), '#3b6ea5', 2), ((506, 138, 506, 168), '#3b6ea5', 2),
                      ((174, 226, 174, 249), '#64748b', 2), ((506, 226, 506, 249), '#64748b', 2)):
        d.line(seg, fill=c, width=w)
    for tip in ([(368, 110), (358, 105), (358, 115)], [(174, 173), (169, 164), (179, 164)], [(506, 173), (501, 164), (511, 164)]):
        d.polygon(tip, fill='#3b6ea5')
    mod, foot = face('corbelb.ttf', 17), face('corbelb.ttf', 16)
    for row in ((0, 340, 28, 'THERMAL CONTROL LOOP', face('corbelb.ttf', 19), '#17324d', 7),
                (1, 174, 101, 'INLET VALVE', mod, '#0f2942', 6), (1, 506, 101, 'HEAT SINK', mod, '#0f2942', 6),
                (2, 340, 192, 'PRIMARY COOLANT PUMP', face('consolab.ttf', 16), '#1d4e89', 5),
                (3, 174, 263, 'FLOW SENSOR', foot, '#334155', 6), (3, 506, 263, 'BYPASS LINE', foot, '#334155', 6)):
        _center(s, *row)
    return s.case()

def _floorplan_diagram():
    s = Scene('holdout_spacing_floorplan_diagram', 'holdout_spacing_diagrams', (640, 300), '#132238')
    d = ImageDraw.Draw(s.image)
    for i in range(32, 640, 32):
        d.line((i, 0, i, 300), fill='#1b304d')
        if i < 300: d.line((0, i, 640, i), fill='#1b304d')
    d.rectangle((24, 58, 616, 278), outline='#93c5fd', width=3)
    for seg in ((24, 130, 114, 130), (158, 130, 396, 130), (448, 130, 616, 130), (240, 58, 240, 130),
                (24, 204, 114, 204), (158, 204, 396, 204), (448, 204, 616, 204), (240, 204, 240, 278)):
        d.line(seg, fill='#93c5fd', width=2)
    hdr, room = face('trebucbd.ttf', 18), face('Candarab.ttf', 17)
    s.put(0, (24, 20), 'WEST WING PLAN', hdr, '#93c5fd', tracking=7)
    for row in ((1, 132, 86, 'ARCHIVE', room, '#f1f5f9', 8), (1, 428, 86, 'READING HALL', room, '#f1f5f9', 6),
                (2, 320, 158, 'CENTRAL GALLERY', hdr, '#fde68a', 7),
                (3, 132, 232, 'VAULT', room, '#f1f5f9', 9), (3, 428, 232, 'LOADING DOCK', room, '#f1f5f9', 6)):
        _center(s, *row)
    return s.case()

def _sports_card():
    s = Scene('holdout_spacing_sports_card', 'holdout_spacing_sports', (720, 280), '#0b1b34')
    d = ImageDraw.Draw(s.image)
    for poly, bg in (([(0, 0), (26, 0), (26, 280), (0, 280)], '#c81e32'), ([(26, 0), (46, 0), (34, 280), (18, 280)], '#f4c430'),
                     ([(648, 0), (720, 0), (720, 280), (608, 280)], '#132a4f')):
        d.polygon(poly, fill=bg)
    d.rounded_rectangle((66, 28, 356, 64), 4, fill='#f4c430')
    d.rectangle((66, 184, 246, 189), fill='#c81e32')
    d.rounded_rectangle((66, 210, 628, 252), 4, fill='#12274a', outline='#264575')
    d.polygon([(350, 226), (356, 231), (350, 236), (344, 231)], fill='#f4c430')
    meta = face('verdanab.ttf', 15)
    _center(s, 0, 211, 37, 'WORLD ATHLETICS', meta, '#0b1b34', 5)
    for line, xy, text, fnt, fg, tr in ((1, (66, 84), 'AUTUMN MARATHON', face('ARIALNB.TTF', 34), '#ffffff', 9),
                                        (2, (66, 144), 'FINAL QUALIFIER', face('trebucbd.ttf', 22), '#fca5a5', 8),
                                        (3, (84, 222), 'CENTRAL ARENA', meta, '#e2e8f0', 5), (3, (412, 222), 'HEAT FOUR', meta, '#f4c430', 5)):
        s.put(line, xy, text, fnt, fg, tracking=tr)
    return s.case()

def _multiword_sign():
    s = Scene('holdout_spacing_multiword_sign', 'holdout_spacing_multiword', (660, 300), '#f5f2eb')
    d = ImageDraw.Draw(s.image)
    d.rectangle((16, 14, 644, 286), fill='#faf8f3', outline='#d6cfc2', width=2)
    d.rectangle((16, 14, 644, 72), fill='#1e293b')
    for y in (128, 180, 232):
        d.line((36, y, 624, y), fill='#ddd6c7')
    serif = face('constanb.ttf', 20)
    rows = ((32, 'SOUTH CONCOURSE DIRECTORY', face('tahomabd.ttf', 19), '#f8fafc', 6), (90, 'BRONZE AGE GALLERY', serif, '#1f2937', 8),
            (144, 'RARE MAPS AND PRINTS', face('tahoma.ttf', 18), '#334155', 7), (194, 'EAST COURTYARD CAFE', serif, '#1f2937', 8),
            (248, 'TICKET DESK OPEN', face('tahomabd.ttf', 16), '#0f766e', 6))
    for i, (y, text, fnt, fg, tr) in enumerate(rows):
        s.put(i, (38, y), text, fnt, fg, tracking=tr)
    return s.case()

def _separate_letters():
    s = Scene('holdout_spacing_separate_letters', 'holdout_spacing_control', (640, 280), '#eef2f6')
    d = ImageDraw.Draw(s.image)
    d.rounded_rectangle((18, 16, 622, 264), 8, fill='#ffffff', outline='#cbd5e1')
    lbl, key = face('corbel.ttf', 18), face('verdanab.ttf', 17)
    rows = (('Zones', 54, 68, True, zip('ACEGK', ('#1d4ed8', '#0f766e', '#b45309', '#6d28d9', '#be123c'), ['#ffffff'] * 5)),
            ('Days', 114, 68, False, ((c, '#e2e8f0', '#0f172a') for c in 'MTWFS')),
            ('Channels', 174, 74, False, zip('RGBA', ('#fee2e2', '#dcfce7', '#dbeafe', '#f1f5f9'), ('#991b1b', '#166534', '#1e40af', '#334155'))),
            ('Ports', 234, 74, False, ((c, '#1e293b', '#f8fafc') for c in 'NESW')))
    for line, (title, y, step, circle, items) in enumerate(rows):
        s.put(line, (38, y), title, lbl, '#334155', anchor='lm')
        for i, (ch, bg, fg) in enumerate(items):
            cx = 180 + step * i
            if circle:
                d.ellipse((cx - 17, y - 17, cx + 17, y + 17), fill=bg)
            else:
                d.rounded_rectangle((cx - 20, y - 17, cx + 20, y + 17), 6, fill=bg, outline='#94a3b8')
            s.put(line, (cx, y), ch, key, fg, anchor='mm')
    return s.case()

def spaced_signs():
    return (fn() for fn in (_map_chart, _circuit_diagram, _floorplan_diagram, _sports_card, _multiword_sign, _separate_letters))
