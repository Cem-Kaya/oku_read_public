"""Additional deterministic source scenes shared by both accuracy measurements."""
import calendar
from dataclasses import replace
from itertools import islice
from pathlib import Path
import math
import os
import random

from PIL import Image, ImageDraw, ImageFilter, ImageFont

from ocr_fixtures import Case, Row, arc, browser, font, generated

def scenes():
    yield from generated()
    # Keep the text and paper layers separate. A line, thumbnail or background
    # gradient is never labelled as a letter, even if the detector reads it.
    for name, paper, ink, bold in (
        ('blue_on_paper', '#faf6f0', '#095dac', False),
        ('gold_on_navy', '#162c45', '#ffc452', True),
        ('pale_on_charcoal', '#232427', '#b6bac2', False),
    ):
        image = Image.new('RGB', (642, 144), paper)
        rows = (Row(23, 22, 32, 'Under the old railway bridge', ink, paper, bold),
                Row(23, 83, 18, 'Delays at gates 8 and 13', ink, paper, not bold))
        for row in rows:
            row.draw(image)
        yield Case(name, 'colour_weight', image, '\n'.join(r.text for r in rows), rows)

    for name in ('gradient', 'near_rule', 'bottom_edge', 'top_left_edge'):
        paper = '#f3f3f3'
        image = Image.new('RGB', (496, 128), paper)
        draw = ImageDraw.Draw(image)
        text = 'Road closed for repairs'
        px = 26
        x, y = 32, 43
        if name == 'gradient':
            for i in range(image.width):
                level = 255 - i * 100 // image.width
                draw.line((i, 0, i, image.height - 1), (level, level, min(255, level + 24)))
        if name == 'top_left_edge':
            x, y = 0, 0
        if name == 'bottom_edge':
            box = draw.textbbox((0, 0), text, font=font(px), anchor='lt')
            x, y = image.width - box[2], image.height - box[3]
        if name == 'near_rule':
            bottom = draw.textbbox((x, y), text, font=font(px), anchor='lt')[3]
            draw.line((x, bottom + 1, image.width - x, bottom + 1), '#4d85b6', width=2)
        row = Row(x, y, px, text, '#191c20', paper, flat=name != 'gradient')
        row.draw(image)
        yield Case(name, 'edges_paper', image, text, (row,))


def labelled(name, group, image, rows):
    draw = ImageDraw.Draw(image)
    for row in rows:
        box = draw.textbbox((row.x, row.y), row.text, font=font(row.px, row.bold), anchor=row.anchor)
        if min(box[0], box[1], image.width - box[2], image.height - box[3]) < 0:
            raise ValueError('Clipped label in ' + name)
        row.draw(image)
    return Case(name, group, image, '\n'.join(row.text for row in rows), tuple(rows))


def small_text():
    for size in (8, 10, 12, 14, 17, 22):
        for dark in (False, True):
            for faint in (False, True):
                paper = '#171b22' if dark else '#fafbfc'
                if faint:
                    ink = '#626b77' if dark else '#adb2bd'
                else:
                    ink = '#f9f9fa' if dark else '#20242b'
                name = f"panel_{size}px_{'dark' if dark else 'light'}_{'muted' if faint else 'clear'}"
                image = Image.new('RGB', (544, 140), paper)
                rows = [Row(18, 18 + i * 39, size, line, ink, paper, i == 0) for i, line in enumerate((
                    'Notes from the city archive', 'A map of the old rail line is on file.',
                    'Ask for box 7 at the front desk.'))]
                yield labelled(name, 'low_contrast' if faint else 'ui_sizes', image, rows)

    for size in (9, 11, 13):
        for dark in (False, True):
            for n, titles in enumerate((
                ('New in version 2.04', 'Is it rain or snow?', '10:45 train to Oslo'),
                ('How to use a map', 'Building a tiny boat', 'A day in the park'),
            )):
                yield browser(size, dark, titles, muted=bool(n), regular=bool(n),
                              variant=f'extended_{n}')


def panels():
    # Dates, short codes, accents and punctuation make character errors visible
    # even when a case-folded, punctuation-free word sequence scores well.
    content = (
        ('codes', ('Batch AZ80 and AX08', 'ID 1001 or 1010', 'Row 6, shelf 8, bin 3')),
        ('numbers', ('Balance 1,240.50 EUR', '4 items at 12.75 each', 'Due 04/09/2026 at 08:05')),
        ('turkish', ('İstanbul için bilet al', 'Çıkış kapısı 8', 'Öğle treni geç kaldı.')),
        ('accents', ('Café, crème et thé', 'Mañana en Málaga', 'Straße und Häuser')),
        ('symbols', ('File > Open > Recent', 'Zoom 125% (Ctrl + 1)', 'a+b@example.org')),
        ('navigation', ('Home / Tools / Export', 'Save a copy as PDF', 'Page 2 of 12')),
    )
    for tag, lines in content:
        for size, dark in ((12, True), (16, False), (24, True)):
            paper, ink = ('#0e1824', '#dcf2ff') if dark else ('#fffdfa', '#24394e')
            image = Image.new('RGB', (510, 154), paper)
            rows = [Row(20, 18 + 46 * i, size, line, ink, paper, i == 0) for i, line in enumerate(lines)]
            yield labelled(f'{tag}_{size}px', 'language' if tag in ('accents', 'turkish') else 'numbers_symbols',
                           image, rows)

    for size in (10, 12, 15, 18, 20, 24):
        for light in (False, True):
            paper, ink = ('#e9e3cb', '#4c3320') if light else ('#112131', '#fce8af')
            image = Image.new('RGB', (624, 220), '#3c6166' if light else '#283348')
            draw = ImageDraw.Draw(image)
            draw.rounded_rectangle((11, 9, 612, 211), radius=12, fill=paper, outline='#b88f4c', width=2)
            for j in range(3):
                x = 34 + 175 * j
                draw.rectangle((x, 164, x + 150, 175), fill='#57616a')
                draw.rectangle((x, 164, x + 47 + 23 * j, 175), fill=('#47866b', '#5384b2', '#d5964a')[j])
            labels = ('Quest log', 'Follow the path to the lighthouse', 'Collect 8 of 12 blue stones')
            rows = [Row(34, 29 + j * 43, size + (3 if j == 0 else 0), line, ink, paper, j == 0)
                    for j, line in enumerate(labels)]
            yield labelled(f"quest_{size}px_{'day' if light else 'night'}", 'game_panels', image, rows)


def transformed():
    # Keep the pre-composited opacity layer. These cases have no reliable
    # upright reference word boxes and are evaluated in the OCR modes.
    def compose(name, group, text, mask, dark):
        paper, ink = ('#0a1930', '#f0ebe0') if dark else ('#f2f0ed', '#16191d')
        image = Image.new('RGB', mask.size, paper)
        image.paste(ink, (0, 0, *mask.size), mask)
        return Case(name, group, image, text, ink_mask=mask)

    for family in ('consola', 'georgia', 'arial', 'tahoma'):
        for px in (12, 18, 25):
            text = 'Boarding ends at gate 16'
            face = ImageFont.truetype(str(Path(os.environ['WINDIR']) / 'Fonts' / (family + '.ttf')), px)
            mask = Image.new('L', (504, 104))
            draw = ImageDraw.Draw(mask)
            draw.text((252, 52), text, font=face, anchor='mm', fill=255)
            yield compose(f'{family}_{px}px', 'other_fonts', text, mask, px == 18)

    for degrees in (-32, -20, -11, -6, -3, 3, 6, 11, 20, 32):
        text = 'Next stop Harbor Lane'
        mask = Image.new('L', (448, 264))
        ImageDraw.Draw(mask).text((224, 132), text, font=font(24, True), anchor='mm', fill=255)
        mask = mask.rotate(degrees, resample=Image.Resampling.BICUBIC)
        yield compose(f"slant_{'up' if degrees > 0 else 'down'}_{abs(degrees)}", 'slanted', text, mask, degrees < 0)

    for px in (11, 14, 18, 23):
        for strength in (0.5, 0.9, 1.25):
            text = 'Read this line before closing'
            mask = Image.new('L', (428, 96))
            ImageDraw.Draw(mask).text((214, 48), text, font=font(px, True), anchor='mm', fill=255)
            blurred = mask.filter(ImageFilter.GaussianBlur(strength))
            yield compose(f'soft_{px}px_{int(strength * 100)}', 'soft_edges', text, blurred, px % 2 == 0)

    for i, (text, px, angle) in enumerate((
            ('Into the mountains', 24, 55), ('The old moon', 28, -60), ('Blue river trail', 32, 110),
            ('The last bus', 24, -120), ('Night sky', 42, 160), ('MORNING NEWS', 32, -150))):
        for suffix, width in (('single', 448), ('seam', 736)):
            yield arc(f'arc_extended_{i}_{suffix}', text, px, angle, canvas_width=width)


def negatives():
    # All text-free images count towards the image false-positive rate.
    for i in range(32):
        rng = random.Random(4103 + i)
        paper, ink = ('#192333', '#c2e5ed') if i % 2 else ('#f1f4f4', '#19516c')
        image = Image.new('RGB', (384, 144), paper)
        draw = ImageDraw.Draw(image)
        kind = i // 8
        if kind == 0:
            for x in range(24, 362, 32):
                y = rng.randrange(35, 120)
                draw.rounded_rectangle((x, y, x + 20, 125), radius=3, fill=ink)
            draw.line((12, 129, 370, 129), fill=ink, width=2)
        elif kind == 1:
            for j in range(10):
                x = 21 + j * 35
                y = rng.randrange(39, 78)
                draw.ellipse((x, y, x + 20, y + 20), outline=ink, width=2)
                if rng.randrange(2):
                    draw.ellipse((x + 6, y + 6, x + 14, y + 14), fill=ink)
        elif kind == 2:
            x = 30
            while x < 344:
                width = rng.randrange(1, 8)
                draw.rectangle((x, 27, x + width, 118), fill=ink)
                x += width + rng.randrange(2, 8)
        else:
            for j in range(4):
                offset = rng.randrange(12)
                points = [(x, 25 + 31 * j + round(7 * math.sin(x / (5 + j) + offset))) for x in range(20, 363)]
                draw.line(points, fill=ink, width=2)
        label = ('bars', 'indicators', 'barcode', 'waves')[kind]
        yield Case(f'no_text_{label}_{i:02}', 'no_text', image, '')


def screens():
    # Keep the words identical while varying the monitor layout and demand
    # on the 2x detector. These are synthetic pages, never screen captures.
    sections = (
        ('Route planner', 'Select a station to see its departure times.', 'The last update was at 09:45.'),
        ('North station', 'The local line stops at every platform.', 'Use the footbridge for trains to the coast.'),
        ('Central station', 'Take the express line to the airport.', 'Change at the next stop for the museum.'),
        ('South station', 'Buses leave every twenty minutes.', 'The last service runs at 23:10 on Fridays.'),
        ('Travel advice', 'Keep your ticket until you leave the station.', 'Ask for help at the information desk.'),
        ('Saved journeys', 'You have 3 trips saved for next month.', 'Open the calendar to review your plans.'),
    )
    for w, h in ((1280, 720), (1920, 1080), (2560, 1440), (3840, 2160),
                 (1080, 1920), (3440, 1440), (5120, 1440)):
        paper, ink = '#fffefa', '#162235'
        image = Image.new('RGB', (w, h), '#dce3e9')
        draw = ImageDraw.Draw(image)
        columns = 1 if h > w else 3 if w > 2 * h else 2
        rows = []
        cw, ch = w // columns, h // (len(sections) // columns)
        px = min(cw // 26, ch // 7)
        for i, section in enumerate(sections):
            col, line = divmod(i, len(sections) // columns)
            x, y = col * cw, line * ch
            margin = max(px // 2, 4)
            draw.rounded_rectangle((x + margin, y + margin, x + cw - margin, y + ch - margin),
                                   radius=margin, fill=paper)
            for j, text in enumerate(section):
                rows.append(Row(x + px * 2, y + ch * (j + 1) // 4, px + (px // 3 if j == 0 else 0),
                                text, '#185273' if j == 0 else ink, paper, j == 0))
        name = f'page_{w}x{h}'
        yield replace(labelled(name, name, image, rows), panels=tuple(' '.join(text) for text in sections))


DESKTOP_NOTES = (
    'Check the latest route map before you start your journey.',
    'The local service stops at every station on the way.',
    'A new path runs along the river to the south.',
    'The last bus leaves the square at half past ten.',
    'Use the east entrance for buses to the city centre.',
    'Keep your ticket ready until you leave the arrival hall.',
    'A map of the old town is available at reception.',
    'Take your bike on the ferry for no extra charge.',
    'The bridge near the museum is open again this week.',
    'Change at the next stop to reach the market square.',
    'Look for the green signs on the main station platform.',
    'The walking tour starts near the clock on the corner.',
    'Ask at the front desk for a printed travel guide.',
    'The park is open from early spring until late autumn.',
    'Please allow extra time for the walk to the pier.',
    'Save this journey to check for changes before you travel.',
)


def desktop_panes(width):
    return width // 4, 3 * width // 8, 7 * width // 10


def desktops():
    """A busy workspace drawn from scratch. Read each pane row by row, left pane first."""
    places = ('Oak', 'Red', 'Sea', 'West', 'Hill', 'Elm', 'Pine')
    items = ('Park', 'Map', 'View', 'Bank', 'Bay', 'Hill')
    for w, h, px, dark in ((2000, 563, 8, True), (1920, 1080, 12, False),
                            (2560, 1440, 14, True), (3440, 1440, 15, False),
                            (3840, 2160, 18, True), (5120, 1440, 18, True)):
        paper, ink, side, accent = (('#10131a', '#edf1f6', '#21252c', '#87c9ff') if dark else
                                    ('#ffffff', '#16191e', '#e5ebef', '#164674'))
        image = Image.new('RGB', (w, h), paper)
        draw = ImageDraw.Draw(image)
        rows = []
        nav, body, files = desktop_panes(w)
        draw.rectangle((0, 0, nav - 1, h - 1), fill='#202341')
        draw.rectangle((nav, 0, body - 1, h - 1), fill=side)
        draw.rectangle((files, 0, w - 1, h - 1), fill=side)
        for i, place in enumerate(places):
            for j, item in enumerate(items):
                x = (2 * j + 1) * nav // (2 * len(items))
                y = (2 * i + 1) * h // (2 * len(places))
                radius = 2 * px
                colour = ('#15acc1', '#af58e0', '#da8242')[(i + j) % 3]
                draw.rounded_rectangle((x - radius, y - radius, x + radius, y + radius),
                                       radius=px, fill=colour)
                rows.append(Row(x, y + radius + px, px, place + ' ' + item, '#ffffff', '#202341', anchor='mt'))
        for i in range(12):
            y = (i * 2 + 1) * h // 25
            rows.append(Row(nav + px, y, px, f'Saved route {i + 1}', accent, side, True))
            rows.append(Row(nav + px, y + 2 * px, px, places[i % len(places)] + ' station', ink, side))
        for i in range(8):
            y = (i + 1) * h // 28
            x = body + 2 * px
            rows.append(Row(x, y, px, f'Line {i + 1}', ink, paper))
            draw.rectangle((x + 7 * px, y, x + (10 + i) * px, y + px // 2), fill=accent)
            rows.append(Row(x + 20 * px, y, px, f'{8 + 3 * i} min', ink, paper, True))
        for i, text in enumerate(DESKTOP_NOTES):
            rows.append(Row(body + 2 * px, (i + 10) * h // 28, px, text, ink, paper, i % 4 == 0))
        for i in range(24):
            y = (i + 1) * h // 26
            columns = ((1, places[i % len(places)] + ' report'), (12, f'{i + 1:02} May 2026'),
                       (23, 'File folder'), (32, f'{i + 30} KB'))
            for offset, label in columns:
                rows.append(Row(files + offset * px, y, px, label, ink, side))
        name = f'desktop_{w}x{h}'
        yield labelled(name, name, image, rows)


def small_desktops(*, renderer=False):
    """Small anti-aliased labels, numbers and symbols in separate desktop panes."""
    apps = ('City Maps', 'Editor', 'Word Tools', 'Mail', 'Route 8', 'Video Lab', 'Calendar',
            'Studio 24', 'Backups', 'Weather', 'Music Box', 'Photo View', 'Transit', 'Storage')
    files = ('notes', 'station_map', 'weekly', 'Trip', 'save_01', 'meeting', 'garden', 'schedule')
    extensions = ('csv', 'txt', 'mp4', 'zip', 'log', 'png')
    # Draw the desktop at a higher resolution, like a scaled display. Keep an
    # independent reference in pane order, including repetitions, file sizes,
    # decimal points, slashes and the labels inside the icons.
    for index, (w, h) in enumerate(((2000, 563), (1920, 1080), (2304, 648), (1680, 945),
                                   (2048, 768), (1600, 900), (2560, 720), (1800, 684))):
        dark = index % 3 != 2
        paper, ink, pane = (('#101015', '#e2e3ec', '#202127') if dark else
                            ('#f3f4f6', '#292835', '#e0e5ef'))
        muted = ('#9398a6' if dark else '#606675') if index % 4 < 2 else ink
        scale = 3
        width, height = w * scale, h * scale
        image = Image.new('RGB', (width, height), paper)
        draw = ImageDraw.Draw(image)
        nav, content, table = width // 4, width * 37 // 100, width * 68 // 100
        draw.rectangle((0, 0, nav - 1, height - 1), fill='#18203c')
        draw.rectangle((nav, 0, content - 1, height - 1), fill=pane)
        draw.rectangle((table, 0, width - 1, height - 1), fill=pane)
        size = (22, 24, 23, 21, 19, 20, 25, 22)[index]
        name = f'small_desktop_{w}x{h}'
        rows = []
        for i in range(42):
            x = (i % 7 * 2 + 1) * nav // 14
            y = (i // 7 * 2 + 1) * height // 12
            radius = 3 * size
            colour = ('#1f76c6', '#80367b', '#ab4c1f', '#146049')[(i + index) % 4]
            draw.rounded_rectangle((x - radius, y - radius, x + radius, y + radius),
                                   radius=size, fill=colour)
            if i % 4 == 0:
                rows.append(Row(x, y, size * 2, ('HD', '360', 'A1', 'Go')[i // 4 % 4],
                                '#ffffff', colour, True, 'mm'))
            else:
                draw.ellipse((x - size, y - size, x + size, y + size), outline='#f8f8f8', width=scale * 2)
            rows.append(Row(x, y + radius + size // 2, size, apps[(i + index) % len(apps)],
                            '#e2e3ec', '#18203c', anchor='mt'))
        for i in range(14):
            y = (i + 1) * height // 16
            rows.append(Row(nav + size, y, size, f'Saved journey #{i + 2}', ink, pane, i % 2 == 0))
            rows.append(Row(nav + size, y + size * 2, size, f'Gate {i + 1} / {i + 8:02}:15', muted, pane))
        chart_labels = set()
        for i in range(8):
            chart_labels.add(len(rows))
            y = (i + 1) * height // 28
            rows.append(Row(content + size, y, size, f'{(i + 1) * 20}', muted, paper))
            x = content + size * 6
            draw.rectangle((x, y, x + (i + 3) * size, y + size // 2), fill='#418fe4')
            rows.append(Row(x + 13 * size, y, size, f'{14 + i * 3}.{i} ms', ink, paper, True))
            rows.append(Row(x + 22 * size, y, size, f'{92 + i}.{(i + 1) % 10}%', ink, paper))
        for i, text in enumerate(DESKTOP_NOTES):
            rows.append(Row(content + size, (10 + i) * height // 28, size, text, ink, paper, i % 5 == 0))
        for i in range(25):
            y = (i + 1) * height // 27
            values = (f'{files[(i + index) % len(files)]}_{i:02}.{extensions[i % len(extensions)]}',
                      f'{i + 1:02}/07/2026', f'{i % 12 + 1}:{(i * 7) % 60:02} PM',
                      'Archive' if i % 3 == 0 else 'File folder', f'{30 + 17 * i} KB')
            for j, (fraction, label) in enumerate(zip((2, 29, 48, 64, 84), values)):
                rows.append(Row(table + (width - table) * fraction // 100, y, size, label,
                                ink if j == 0 else muted, pane))
        # Check the source typography while its coordinates are still exact.
        boxes = []
        for row in rows:
            box = draw.textbbox((row.x, row.y), row.text, font=font(row.px, row.bold), anchor=row.anchor)
            x, y, r, b = box
            if any(x < edge < r for edge in (nav, content, table)) or any(
                    x < right and left < r and y < bottom and top < b for left, top, right, bottom in boxes):
                raise ValueError('Overlapping labels in ' + name)
            boxes.append(box)
        reference = labelled(name, name, image, rows)
        method = Image.Resampling.LANCZOS if index % 2 == 0 else Image.Resampling.BILINEAR
        # Source glyph boxes cannot supply an exact final drawing layout.
        # Make a separate lettering-only mask at the original resolution
        # and filter it identically, excluding bars, icons and backgrounds.
        mask = None
        regions = []
        if renderer:
            layer = Image.new('L', image.size)
            for row in rows:
                row.draw(layer, mask=True)
            mask = layer.resize((w, h), method)
            i = 0
            while i < len(boxes):
                # Some resampled tick labels have no half-opacity pixels.
                # Each chart row is one consistent unit across all displays.
                count = 3 if i in chart_labels else 1
                cells = boxes[i:i + count]
                # Include the full Lanczos filter support on every side.
                l = max(0, min(b[0] for b in cells) // scale - 3)
                t = max(0, min(b[1] for b in cells) // scale - 3)
                r = min(w, math.ceil(max(b[2] for b in cells) / scale) + 3)
                b = min(h, math.ceil(max(b[3] for b in cells) / scale) + 3)
                regions.append((l, t, r - l, b - t))
                i += count
        yield Case(name, name, image.resize((w, h), method), reference.reference,
                   ink_mask=mask, ink_regions=tuple(regions))


def long_words():
    """One unbroken target per image, plus ordinary spaced prose as a control."""
    payload = '{"layout":{"spacing":8},"style":"paper.dark","requestId":"sample","mode":"read"}'
    url = 'https://archive.example.org/guide/documents/reading-options.html?mode=compact&region=GB'
    for group, text, target in (
        ('json', payload, payload),
        ('url', url, url),
        ('mixed', 'Details ' + payload + ' Close', payload),
        ('prose', 'Open the reading panel to see your saved documents and choose a new font.', ''),
    ):
        for px in (12, 16, 20, 30):
            paper, ink = ('#2c2c2c', '#dedede') if px in (12, 30) else ('#f8f8f8', '#202020')
            width = math.ceil(font(px).getlength(text)) + 4 * px
            row = Row(2 * px, 2 * px, px, text, ink, paper)
            case = labelled(f'{group}_{px}px', group, Image.new('RGB', (width, 5 * px), paper), [row])
            yield replace(case, long_word=target)

    for group, target in (
        ('path', r'C:\Projects\Reader\Resources\Localization\English\Documents\Templates\ReportPreview.xaml'),
        ('identifier', 'archive::documents::preview::layout::PageRenderer::calculateVisibleParagraphBounds'),
        ('repeated_json', '[{"page":11,"range":[120,125]},{"page":12,"range":[125,130]},'
                          '{"page":13,"range":[130,135]},{"page":14,"range":[135,140]}]'),
        ('dialog', '{"options":{"columns":3},"command":"preview.open","requestId":"item-27"}'),
    ):
        for px in (11, 14, 22):
            paper, ink = ('#2c2c2c', '#dedede') if px != 14 else ('#fafafa', '#202020')
            width = math.ceil(font(px).getlength(target)) + 4 * px
            dialog = group == 'dialog'
            image = Image.new('RGB', (width, (11 if dialog else 5) * px), paper)
            rows = [Row(2 * px, (5 if dialog else 2) * px, px, target, ink, paper)]
            if dialog:
                # A visible heading and footer can hide a lost middle line in page-level scores.
                ImageDraw.Draw(image).rounded_rectangle((px, 4 * px, width - px, 7 * px),
                                                        radius=px // 3, outline='#808080')
                rows.insert(0, Row(2 * px, px, px + 3, 'Review changes', ink, paper, True))
                rows.append(Row(2 * px, 8 * px, px + 2, 'Apply or cancel', ink, paper))
            yield replace(labelled(f'{group}_{px}px', group, image, rows), long_word=target)


def recognition_scenes():
    """Many short independent labels, longer phrases and tiny resampled type."""
    # The calendars have the same six-month structure at four scales. Keep the
    # words in date order, including every repeated weekday and day number.
    months = ('January', 'February', 'March', 'April', 'May', 'June')
    days = ('Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat', 'Sun')
    places = ('Kent', 'Hill', 'Red', 'Forest', 'Lake', 'Park', 'Gate', 'Coast', 'Stone', 'Pine')
    actions = ('Check', 'Open', 'View', 'Visit', 'Find', 'Show', 'Select', 'Save', 'Join')
    for i, (w, h, size) in enumerate(((1600, 900, 13), (1920, 1080, 15), (2000, 563, 9), (1440, 900, 12))):
        paper, ink, muted = (('#161a21', '#f0f0f2', '#b3bbcc') if i % 2 == 0 else
                             ('#f8f8f7', '#19212c', '#455470'))
        rows = []
        year = 2024 + i
        for j, month in enumerate(months):
            x = (j % 3) * w // 3
            y = (j // 3) * h // 2
            rows.append(Row(x + w // 6, y + h // 36, size + 2, f'{month} {year}', ink, paper, True, 'mm'))
            first, count = calendar.monthrange(year, j + 1)
            for k, text in enumerate(days):
                rows.append(Row(x + (2 * k + 1) * w // 42, y + 3 * h // 36, size, text, muted, paper,
                                anchor='mm'))
            for n in range(count):
                week, day = divmod(first + n, 7)
                rows.append(Row(x + (2 * day + 1) * w // 42, y + (2 * week + 5) * h // 36, size, str(n + 1),
                                ink, paper, anchor='mm'))
        yield labelled(f'calendar_{w}x{h}', 'calendar', Image.new('RGB', (w, h), paper), rows)

        # Vary text width independently of line count. Batching nearby phrases
        # is a different accuracy risk from batching numbers and file names.
        for long in (False, True):
            group = 'phrases' if long else 'file_list'
            rng = random.Random(7801 + i)
            rows = []
            cols, lines = (5, 42) if long else (8, 28)
            for n in range(cols * lines):
                col, line = divmod(n, lines) if long else (n % cols, n // cols)
                if long:
                    text = ' '.join((rng.choice(actions), rng.choice(places), rng.choice(places)))
                else:
                    text = (f'{rng.choice(places)}_{n:03}.txt', f'{n % 27 + 1:02}/08/{year}',
                            f'{rng.randrange(100)}.{n % 100:02} MB', rng.choice(actions))[col % 4]
                rows.append(Row((2 * col + 1) * w // (2 * cols), (2 * line + 1) * h // (2 * lines),
                                size, text, muted if line % 9 == 0 else ink, paper, col == 0, 'mm'))
            yield labelled(f'{group}_{w}x{h}', group, Image.new('RGB', (w, h), paper), rows)

    # Stress the retry path by retaining known labels through downsampling.
    # These variants share their source with small-desktop. Report separately.
    for i, case in enumerate(islice(small_desktops(), 4)):
        w, h = case.image.size
        size = (w * 4 // 5, h * 4 // 5)
        method = Image.Resampling.LANCZOS if i % 2 == 0 else Image.Resampling.BILINEAR
        yield Case(f'resampled_{w}x{h}', 'resampled', case.image.resize(size, method), case.reference)



def number_tables():
    """Upright values with known cell locations and independent row-major labels."""
    sizes = ((1920, 1080), (2392, 680), (1600, 900), (1536, 864), (1440, 900), (1680, 945))
    shapes = ((12, 18), (16, 14), (15, 16), (14, 16), (20, 11), (16, 13), (12, 20), (17, 14), (16, 15))
    for i in range(12):
        rng = random.Random(171611 + i * 193)
        w, h = sizes[i % len(sizes)]
        columns, rows = rng.choice(shapes)
        px = max(9, int(round(min(w / 100, h / 53)) * rng.choice((.75, .8, 1, 1.1))))
        paper, ink, faint, stripe = (('#161a20', '#efeff9', '#b8d5d9', '#1f252e') if i % 2 == 0 else
                                     ('#fafafa', '#212c34', '#595f73', '#f1f4f7'))
        image = Image.new('RGB', (w, h), paper)
        draw = ImageDraw.Draw(image)
        labels = []
        for y in range(rows):
            background = stripe if i % 3 and y % 2 else paper
            if background != paper:
                draw.rectangle((0, round(y * h / rows), w - 1, round((y + 1) * h / rows) - 1), fill=background)
            for x in range(columns):
                labels.append(Row((2 * x + 1) * w // (2 * columns), (2 * y + 1) * h // (2 * rows), px,
                                  f'{rng.randrange(1, 100):02}', faint if y % 5 == 0 else ink,
                                  background, i % 4 == 0, 'mm'))
        yield labelled(f'values_{i:02}_{w}x{h}', 'values', image, labels)


def density_scenes():
    """Add a single label without moving any earlier ink or background pixels."""
    # Each label is one unique word. Page dimensions are fixture parameters,
    # independent of the runtime's crop counts and packing decisions.
    for group, w, h, px, columns, rows, counts, dark in (
        ('seats', 2000, 563, 9, 12, 8, range(94, 97), False),
        ('scores', 1366, 768, 14, 14, 7, range(94, 98), True),
        ('codes', 2000, 563, 9, 16, 13, range(191, 194), True),
        ('stock', 1440, 900, 16, 16, 17, range(255, 258), False),
    ):
        paper, stripe, ink, dim = (('#151520', '#1c1d28', '#f7f8ff', '#ced5e4') if dark else
                                   ('#ffffff', '#f1f4f8', '#14151d', '#404356'))
        base = Image.new('RGB', (w, h), paper)
        draw = ImageDraw.Draw(base)
        labels = []
        for y in range(rows):
            bg = stripe if y % 2 else paper
            draw.rectangle((0, round(h * y / rows), w - 1, round(h * (y + 1) / rows) - 1), fill=bg)
            for x in range(columns):
                i = len(labels)
                if group == 'seats':
                    text = chr(65 + y) + str(x + 1)
                elif group == 'scores':
                    text = f'{(37 * i + 17) % 100:02d}'
                elif group == 'codes':
                    text = f'{chr(65 + y)}{(131 * i + 67) % 1000:03d}'
                else:
                    text = f'{(73 * i + 11) % 1000:03d}'
                labels.append(Row(round(w * (x + .5) / columns), round(h * (y + .5) / rows),
                                  px, text, ink if x % 5 else dim, bg, False, 'mm'))
        for n in counts:
            yield labelled(f'{group}_{n:03d}_{w}x{h}', group, base.copy(), labels[:n])


def single_glyphs():
    """Small real characters and matched text-free controls on colourful surfaces."""
    scale = 3
    w, h = 1188, 612
    for style in ('solid', 'gradient', 'badge', 'gradient_badge', 'framed', 'doodle', 'plain_doodle'):
        for variant in (0, 1):
            # Reset per style. The five labelled surfaces show the same
            # characters in the same locations, including repeated digits.
            rng = random.Random(55127 + variant)
            paper = (230, 235, 245) if variant else (16, 19, 34)
            image = Image.new('RGB', (w * scale, h * scale), paper)
            draw = ImageDraw.Draw(image)
            labels = []
            for j in range(16 * 14):
                row, col = divmod(j, 16)
                x, y = (42 + col * 73) * scale, (21 + row * 43) * scale
                px = (7, 9, 11, 15, 19, 12, 8, 10)[(row + col * 3) % 8] * scale
                half = round(.84 * px)
                bounds = (x - half, y - half, x + half, y + half)
                fill = (19, 20, 30) if variant else (245, 250, 250)
                colour = rng.choice(((36, 90, 146), (164, 34, 91), (35, 112, 83), (109, 47, 168)))
                if 'gradient' in style:
                    left, right = (((198, 225, 255), (253, 185, 207)) if variant else
                                   ((34, 57, 137), (138, 38, 96)))
                    for i in range(2 * half + 1):
                        d = i / (2 * half)
                        rgb = tuple(round(a * (1 - d) + b * d) for a, b in zip(left, right))
                        draw.line((x - half + i, y - half, x - half + i, y + half), rgb)
                if style in ('badge', 'doodle', 'plain_doodle'):
                    if style == 'plain_doodle':
                        colour = (210,) * 3 if variant else (42,) * 3
                    else:
                        fill = (255,) * 3
                    draw.rounded_rectangle(bounds, half // 2, fill=colour)
                if style == 'framed':
                    draw.rounded_rectangle(bounds, half // 4, outline=colour, width=scale)
                if 'doodle' in style:
                    for _ in range(3):
                        points = [(x + rng.randrange(-2 * half // 3, 2 * half // 3),
                                   y + rng.randrange(-2 * half // 3, 2 * half // 3)) for _ in range(3)]
                        draw.line(points, fill=fill, width=max(2, px // 8))
                    continue
                char = rng.choice('2345678901579ABCDEFGHJKMNPRSTUVWXYZ')
                face = font(px, j % 3 == 0)
                x1, y1, x2, y2 = draw.textbbox((0, 0), char, font=face)
                draw.text((x - (x2 + x1) // 2, y - (y2 + y1) // 2), char, font=face, fill=fill)
                labels.append(char)
                if style == 'gradient_badge':
                    draw.ellipse((x - half, y - half, x - half + half // 2, y - half + half // 2),
                                 fill=(227, 156, 36))
            yield Case(f'{style}_{variant}', style, image.resize((w, h), Image.Resampling.LANCZOS),
                       '\n'.join(labels))


def colour_scenes():
    """Matched UI labels on saturated, low-contrast and nearly isoluminant papers."""
    vocabulary = ('Trace', 'Read', 'Edit', 'Upload', 'Fast', 'Save', 'Done', 'ABC', 'Extra', 'Audio',
                  'Cancel', 'Reload', 'Open', 'Help', 'Boot', 'Local', 'Tag', 'Dark', 'Scale', 'Scan',
                  'Notes', 'Reset', 'Styles', 'Team')
    sizes = (7, 8, 9, 10, 11, 12, 14, 16, 17, 19, 21, 24)
    scale, w, h = 3, 1512, 724
    for name, pairs in (
        ('syntax', (('#141720', '#a098ef'), ('#141720', '#a9d365'), ('#12151b', '#f48c7c'),
                    ('#e4f5ff', '#227391'), ('#ebeae7', '#952134'), ('#fff9ec', '#8141b5'))),
        ('warm', (('#e82d29', '#ffd95a'), ('#321a34', '#e78a37'), ('#6c1220', '#f782a4'),
                  ('#fff050', '#d00628'), ('#f88984', '#461987'), ('#97492b', '#ffdea8'))),
        ('chromatic', (('#396040', '#fb1114'), ('#ff1338', '#2744ff'), ('#e4394e', '#0a9b05'),
                       ('#986612', '#366ebf'), ('#3432ea', '#bb1845'), ('#81359b', '#3a9332'))),
        ('muted', (('#323839', '#545d68'), ('#191924', '#504368'), ('#d8f1d9', '#87b1c5'),
                   ('#efe8e3', '#b7b299'), ('#6c1320', '#a3523d'), ('#117460', '#408a49'))),
        ('theme', (('#05475f', '#f9ffff'), ('#a43027', '#fff0b0'), ('#ffeba8', '#275612'),
                   ('#16acd6', '#103950'), ('#e9ffff', '#252525'), ('#33265c', '#ffddc6')))
    ):
        for variant in range(4):
            rng = random.Random(625232 + variant * 2)
            image = Image.new('RGB', (w * scale, h * scale), '#1b1727')
            draw = ImageDraw.Draw(image)
            words = []
            for j in range(12 * 18):
                row, col = divmod(j, 12)
                x, y = (12 + 124 * col) * scale, (13 + 39 * row) * scale
                bg, fg = pairs[(col // 2 + variant % 3) % len(pairs)]
                if variant == 2:
                    bg, fg = fg, bg
                draw.rectangle((x, y, x + 124 * scale - 1, y + 39 * scale - 1), fill=bg)
                if variant == 3:
                    continue  # Same panels as variant zero with the ink removed.
                px = sizes[(row * 5 + col * 7 + variant) % len(sizes)]
                token = rng.choice(vocabulary) if j % 4 else str(rng.randrange(1, 800))
                face = font(px * scale, j % 2 == 0)
                left, top, right, bottom = draw.textbbox((0, 0), token, font=face)
                if right - left > 114 * scale or bottom - top > 39 * scale:
                    raise ValueError('Colour benchmark label exceeds its cell')
                draw.text((x + 10 * scale - left, y + (39 * scale - bottom - top) // 2),
                          token, font=face, fill=fg)
                words.append(token)
            group = name if words else 'empty_panels'
            yield Case(f'{name}_{variant}', group, image.resize((w, h), Image.Resampling.LANCZOS),
                       '\n'.join(words))


def list_order():
    """Read independent lists down each panel and comparison tables across."""
    layouts = ((1440, 900, 3, 12, 15), (1920, 1080, 4, 18, 12),
               (1080, 1920, 3, 24, 17), (3440, 1440, 5, 20, 21))
    for index, (width, height, groups, lines, size) in enumerate(layouts):
        paper, alt, ink = (('#202429', '#344651', '#f4f8fa') if index % 2 else
                           ('#fcfcfa', '#d5e8ef', '#162635'))
        for style in ('lists', 'striped', 'plain'):
            image = Image.new('RGB', (width, height), paper)
            draw, rows = ImageDraw.Draw(image), []
            for col in range(2 * groups):
                start = col * width // (2 * groups)
                end = (col + 1) * width // (2 * groups)
                shade = col // 2 if style == 'lists' else col if style == 'striped' else 0
                bg = alt if shade % 2 else paper
                draw.rectangle((start, 0, end - 1, height - 1), fill=bg)
                for line in range(lines):
                    number = (col // 2) * lines + line
                    value = f'{1213 + 13 * number}' if col % 2 else f'Route {311 + number}'
                    rows.append(Row(start + (end - start) // 6, (2 * line + 1) * height // (2 * lines),
                                    size, value, ink, bg, False, 'lm'))
            if style == 'lists':
                rows.sort(key=lambda row: (row.x * groups // width, row.y, row.x))
            else:
                rows.sort(key=lambda row: (row.y, row.x))
            yield labelled(f'{style}_{width}x{height}_{size}px', style, image, rows)


def mixed_scale_boards():
    """Most labels are large. Score the small status cards separately too."""
    stops = ('Market Road', 'North Pier', 'County Park', 'Central Hall', 'Old Town',
             'Harbour Gate', 'Mint Street', 'Kings Cross', 'City Library', 'Main Square')
    # Width, height, normal size, small size and number of small cards.
    profiles = ((2560, 1440, 22, 8, 1), (2560, 1440, 22, 8, 3),
                (2560, 1440, 22, 9, 12), (2560, 1440, 18, 11, 24),
                (1440, 2560, 20, 8, 4), (1440, 2560, 24, 12, 8),
                (1920, 1080, 16, 9, 6), (3840, 2160, 30, 9, 2))
    for case, (w, h, px, small, count) in enumerate(profiles):
        light = case % 2
        paper, ink, badge, accent = (('#ffffff', '#142134', '#d5eafc', '#103152') if light else
                                     ('#181b20', '#eef4fa', '#273b54', '#c2e5ff'))
        image = Image.new('RGB', (w, h), paper)
        draw = ImageDraw.Draw(image)
        rows, cards = [], []
        # Spread rare small type over the board, including near tile boundaries.
        positions = {(i * 7 + case * 5 + 3) % 24 for i in range(count)}
        for i in range(24):
            y = (2 * i + 1) * h // 48
            labels = (f'Route {i + 10}', stops[(i + case) % len(stops)],
                      f'Bay {1 + i % 9}', f'{i:02} h {i * 7 % 60:02}', f'{(i * 13 + 4) % 87} min')
            for col, text in enumerate(labels):
                rows.append(Row((col * 2 + 1) * w // 12, y, px, text, ink, paper, col == 1, 'mm'))
            text = f'ID {3000 + case * 100 + i}'
            size = small if i in positions else px
            if i in positions:
                cards.append(text)
            x = 11 * w // 12
            draw.rounded_rectangle((x - 4 * px, y - px, x + 4 * px, y + px), radius=px // 3, fill=badge)
            rows.append(Row(x, y, size, text, accent, badge, True, 'mm'))
        name = f'board_{w}x{h}_{count}_at_{small}px'
        yield replace(labelled(name, 'mixed_scale', image, rows), panels=tuple(cards))


def numeric_scenes():
    """Tiny values beside generated icons. Only the text belongs in the transcript."""
    sizes = ((2000, 563, 20), (1920, 720, 24), (1536, 864, 24), (2136, 720, 24),
             (1600, 900, 24), (1680, 945, 26))
    names = ('Transit', 'Editor', 'Sample', 'Maps', 'Payment', 'Today', 'Music', 'Photo', 'Now',
             'Gallery', 'New', 'Mailbox', 'Weather', 'System', 'Search', 'Studio', 'Help', 'Detail',
             'Updates', 'Send', 'Inbox', 'Box', 'Apps', 'Options', 'Opening', 'History', 'Status',
             'Steam', 'Track', 'Library', 'Settings', 'Images', 'Recent', 'Control', 'Report', 'Main',
             'Open', 'Window', 'Archive', 'My Files', 'Downloads', 'Folder', 'Watch', 'Saved', 'Ready')
    methods = (Image.Resampling.BILINEAR, Image.Resampling.BICUBIC, Image.Resampling.LANCZOS)
    scale = 4
    for i, (w, h, rows) in enumerate(sizes * 2):
        rng = random.Random(40434 + 93 * i)
        paper, ink, muted = (('#060719', '#fcfcfc', '#afbec6') if i % 2 == 0 else
                             ('#dcdee5', '#10192a', '#353f58'))
        image = Image.new('RGB', (w * scale, h * scale), paper)
        draw = ImageDraw.Draw(image)
        base = i % 3 + 6
        side = base + 2
        lines = []
        for j in range(rows * 12):
            x, y = (j % 12 + .08) * w / 12, (j // 12 + .25) * h / rows
            colour = rng.choice(('#b65e75', '#508ccc', '#499d76', '#e99e35', '#8b66b1', '#5d6479'))
            badge = tuple(int(a * scale) for a in (x, y, x + side, y + side))
            draw.rounded_rectangle(badge, radius=int(.2 * side * scale), fill=colour)
            for _ in range(2):
                points = [(round((x + side * rng.uniform(.1, .9)) * scale),
                           round((y + side * rng.uniform(.1, .9)) * scale)) for _ in range(3)]
                draw.line(points, fill=rng.choice(('#fafafa', '#fbe75d', '#c6e9f2')),
                          width=max(1, int(.09 * side * scale)))

            text = rng.choice((f'{rng.randrange(1, 999)}.{rng.randrange(100):02}', rng.choice(names),
                               f'{rng.randrange(60):02}:{rng.randrange(60):02}', f'{rng.randrange(190)}%',
                               f'v{rng.randrange(99)}b', str(rng.randrange(9)),
                               rng.choice(('Go', 'OK', 'A1', 'HD', '8K', 'NVMe', 'Pro', 'IO', 'SSD', 'UI', '15+'))))
            position = round((x + base + 7) * scale), round(y * scale)
            face = font((base + (j % 3 == 0)) * scale, j % 5 == 0)
            left, top, right, bottom = draw.textbbox(position, text, font=face, anchor='lt')
            # Require every label to fit its cell without covering the icon.
            if not (badge[2] < left < right <= (j % 12 + 1) * w * scale / 12 and
                    0 <= top < bottom <= (j // 12 + 1) * h * scale / rows):
                raise ValueError('Numeric label outside its cell')
            draw.text(position, text, font=face, fill=muted if j % 4 else ink, anchor='lt')
            lines.append(text)
        yield Case(f'numeric_{w}x{h}_{i // 6}', 'numeric', image.resize((w, h), methods[i % 3]), '\n'.join(lines))


REFRESH_SIZES = {
    'refresh': (2000, 563),
    'refresh-motion': (2000, 563),
    'refresh-4k': (3840, 2160),
    'refresh-scale': (3840, 2160),
    'refresh-ultrawide': (5120, 1440),
}


def moving_desktops(original):
    """Move real fixture pixels without letting partially clipped words enter the reference."""
    w, h = original.image.size
    _, body, files = desktop_panes(w)
    for name, left, right, skip in (
        ('scroll_file_list', files, w, 1),
        ('scroll_centre_line', body, files, 1),
        ('scroll_centre_page', body, files, 10),
        ('shift_all', 0, w, 0),
    ):
        # The first retained line keeps a margin. A one-pixel whole-screen
        # shift exercises widespread invalidation without changing any words.
        starts = sorted({r.y for r in original.rows if left <= r.x < right})
        dy = starts[skip] - original.rows[0].px if skip else 1
        image = original.image.copy()
        image.paste(original.image.crop((left, dy, right, h)), (left, 0))
        if skip:
            image.paste(original.image.getpixel((left, 0)), (left, h - dy, right, h))
        rows = tuple(replace(r, y=r.y - dy) if left <= r.x < right else r
                     for r in original.rows if not (left <= r.x < right and r.y < dy))
        yield Case(name, 'refresh', image, '\n'.join(r.text for r in rows), rows)
    other = next(c for c in small_desktops() if c.image.size == original.image.size)
    yield replace(other, name='different_screen', group='refresh')


def refreshes(scenario='refresh'):
    """Every edit starts from the same original, including the unchanged control."""
    original = next(c for c in desktops() if c.image.size == REFRESH_SIZES[scenario])
    yield replace(original, name='unchanged', group='refresh')
    if scenario == 'refresh-scale':
        # Only the size of the last date changes. The surrounding rows,
        # including their positions and words, must survive the transition.
        index = next(i for i in reversed(range(len(original.rows))) if original.rows[i].text == '24 May 2026')
        date = original.rows[index]
        for px in (8, 10, 12):
            image = original.image.copy()
            draw = ImageDraw.Draw(image)
            left, top, right, bottom = draw.textbbox((date.x, date.y), date.text,
                                                    font=font(date.px, date.bold), anchor=date.anchor)
            draw.rectangle((left, top, right - 1, bottom - 1), fill=date.paper)
            rows = list(original.rows)
            rows[index] = replace(date, px=px)
            rows[index].draw(image)
            yield replace(original, name=f'date_{px}px', group='refresh', image=image, rows=tuple(rows))
        return
    if scenario == 'refresh-motion':
        yield from moving_desktops(original)
        return
    # Four large frames fit the same 128 MiB input limit as the other suites.
    large = scenario != 'refresh'
    if not large:
        image = original.image.copy()
        draw = ImageDraw.Draw(image)
        draw.ellipse((image.width - 60, image.height - 28, image.width - 42, image.height - 10), fill='#da8242')
        yield replace(original, name='indicator', group='refresh', image=image)
    # Change separate panes and the first and last labels. Erase the old
    # glyphs before drawing replacements, retaining independent references.
    for name, old, new in (
        ('shortcut', 'Oak Park', 'Sky Park'),
        ('sidebar', 'Saved route 10', 'Saved route 17'),
        ('chart', '17 min', '24 min'),
        ('sentence', 'The last bus leaves the square at half past ten.', 'The last train leaves the city at eleven.'),
        ('removed', 'Look for the green signs on the main station platform.', ''),
        ('file_size', '53 KB', '87 KB'),
    ):
        if large and name not in ('sidebar', 'sentence', 'file_size'):
            continue
        image = original.image.copy()
        draw = ImageDraw.Draw(image)
        rows = list(original.rows)
        i, = [i for i, row in enumerate(rows) if row.text == old]
        row = rows[i]
        left, top, right, bottom = draw.textbbox((row.x, row.y), old, font=font(row.px, row.bold), anchor=row.anchor)
        draw.rectangle((left, top, right - 1, bottom - 1), fill=row.paper)
        if new:
            rows[i] = replace(row, text=new)
            rows[i].draw(image)
        else:
            del rows[i]
        yield Case(name, 'refresh', image, '\n'.join(r.text for r in rows), tuple(rows))


def angle_labels(*, short=False, inverted=False):
    """Hold type and placement constant while varying the reading direction."""
    for px, text in ((20, 'Net revenue'), (14, 'December'), (25, 'Sales by region')):
        if short and px != 25:
            continue
        mask = Image.new('L', (320, 320))
        ImageDraw.Draw(mask).text((160, 160), text, fill=255, font=font(px), anchor='mm')
        angles = (45, -45, 90, -90) if short else (0, 20, -20, 35, -35, 45, -45, 55, -55,
                                                   70, -70, 80, -80, 87, -87, 90, -90)
        if inverted:
            angles = (95, -95, 110, -110, 135, -135, 160, -160, 180)
        for angle in angles:
            ink = mask.rotate(angle, resample=Image.Resampling.BICUBIC)
            image = Image.new('RGB', ink.size, '#fafafa')
            image.paste('#222222', (0, 0, *ink.size), ink)
            group = 'inverted' if inverted else 'angle_labels'
            yield Case(f'axis_{px}_{angle}', group, image, text, ink_mask=ink)


def typography():
    from accuracy_diagrams import column_controls, stacks
    from accuracy_typography import contrast_cases, spaced_labels, spaced_signs
    from accuracy_headers import rotated_headers

    yield from stacks()
    yield from spaced_labels()
    yield from contrast_cases()
    yield from rotated_headers()
    yield from column_controls()
    yield from spaced_signs()


STRESS_SUITES = ('stress', 'stress-1', 'stress-2', 'stress-3', 'stress-4', 'stress-5')


def stress(name):
    """Keep each round independently runnable, including the last evaluation set."""
    import accuracy_games
    import accuracy_office
    import accuracy_plots

    for index, subset in enumerate(STRESS_SUITES[1:], 1):
        if name in ('stress', subset):
            for module in (accuracy_office, accuracy_plots, accuracy_games):
                for case in getattr(module, f'round{index}')():
                    yield replace(case, literal_labels=True)


def suite(name, *, renderer=False):
    if name == 'screens':
        yield from screens()
    elif name == 'desktop':
        yield from desktops()
    elif name == 'small-desktop':
        yield from small_desktops(renderer=renderer)
    elif name == 'tables':
        yield from number_tables()
    elif name == 'density':
        yield from density_scenes()
    elif name == 'long-words':
        yield from long_words()
    elif name == 'separators':
        from accuracy_typography import separate_words
        yield from separate_words()
    elif name == 'typography':
        yield from typography()
    elif name == 'inverted':
        yield from angle_labels(inverted=True)
    elif name == 'slanted-lines':
        from accuracy_hard import slanted_lines
        yield from slanted_lines()
    elif name == 'user-hard' and not renderer:
        from accuracy_hard import user_cases
        yield from user_cases()
    elif name in STRESS_SUITES:
        yield from stress(name)
    elif name in ('charts', 'challenges', 'challenges-83'):
        from accuracy_charts import cases as charts
        yield from charts()
        if name != 'charts':
            from accuracy_diagrams import cases as diagrams
            from accuracy_interfaces import cases as interfaces
            yield from diagrams()
            yield from interfaces()
            yield from angle_labels()
            if name == 'challenges':
                yield from typography()
    elif name == 'recognition' and not renderer:
        yield from recognition_scenes()
    elif name == 'list-order' and not renderer:
        yield from list_order()
    elif name == 'mixed-scale' and not renderer:
        yield from mixed_scale_boards()
    elif name == 'numeric' and not renderer:
        yield from numeric_scenes()
    elif name == 'single-glyphs' and not renderer:
        yield from single_glyphs()
    elif name == 'colour' and not renderer:
        yield from colour_scenes()
    elif name in REFRESH_SIZES and not renderer:
        yield from refreshes(name)
    elif name == 'core':
        yield from scenes() if renderer else generated()
    elif name in ('expanded', 'expanded-220', 'expanded-192'):
        yield from scenes()
        yield from small_text()
        yield from panels()
        yield from transformed()
        yield from negatives()
        if name != 'expanded-192':
            yield from long_words()
        if name == 'expanded':
            yield from angle_labels(short=True)
    else:
        raise ValueError('Unknown suite')
