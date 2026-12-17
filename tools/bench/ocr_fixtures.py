"""Reproducible local images and their reading order. No desktop or screen APIs."""
from dataclasses import dataclass
from functools import lru_cache
import json
import math
import os
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

MAX_CASES = 64  # Explicitly supplied local sets
MAX_BATCH = 224  # Also bounded by total BGRA bytes
MAX_SIDE = 8192
MAX_PIXELS = 16 * 1024 * 1024
MAX_BYTES = 128 * 1024 * 1024


@dataclass(frozen=True)
class Row:
    """Source typography for an independent mask and layout in the rendering benchmark."""
    x: int
    y: int
    px: int
    text: str
    ink: str
    paper: str
    bold: bool = False
    anchor: str = 'lt'
    flat: bool = True

    def draw(self, image, *, mask=False):
        ImageDraw.Draw(image).text((self.x, self.y), self.text, font=font(self.px, self.bold),
                                   anchor=self.anchor, fill=255 if mask else self.ink)


@dataclass(frozen=True)
class Case:
    name: str
    group: str
    image: Image.Image
    reference: str
    rows: tuple[Row, ...] = ()
    ink_mask: Image.Image | None = None
    panels: tuple[str, ...] = ()
    ink_regions: tuple[tuple[int, int, int, int], ...] = ()
    long_word: str = ''  # Literal target, separate from surrounding labels.
    literal_labels: bool = False  # Score each reference line including punctuation.


def local_file(path, folder, byte_limit):
    """Reject UNC/absolute escapes, traversal and links outside the selected folder."""
    root = folder.resolve(strict=True)
    if path.drive.startswith('\\\\') or '..' in path.parts or not path.absolute().is_relative_to(root):
        raise ValueError('Invalid local path')
    file = path.resolve(strict=True)
    if not file.is_relative_to(root) or not file.is_file() or file.stat().st_size > byte_limit:
        raise ValueError('Invalid local file')
    return file


def local_png(name, folder, remaining, *, mask=False):
    if not isinstance(name, str) or Path(name).anchor or ':' in name:
        raise ValueError('Expected relative PNG path')
    file = local_file(folder / name, folder, MAX_BYTES)
    with Image.open(file, formats=['PNG']) as image:
        pixels = image.width * image.height
        modes = ('L',) if mask else ('RGB', 'RGBA', 'L')
        if (image.is_animated or max(image.size) > MAX_SIDE or pixels > MAX_PIXELS or 4 * pixels > remaining or
                image.mode not in modes or 'transparency' in image.info):
            raise ValueError('Invalid local PNG')
        if image.mode == 'RGBA' and image.getextrema()[3] != (255, 255):
            raise ValueError('Flatten transparent input onto its intended background')
        return image.copy() if mask else image.convert('RGB')


def supplied(manifest, work):
    """Optional private corpus. Only opaque case numbers leave this function as identifiers."""
    path = local_file(manifest, work, 1_048_576)
    items = json.loads(path.read_text(encoding='utf-8-sig'))
    if not isinstance(items, list) or not 1 <= len(items) <= MAX_CASES:
        raise ValueError('Invalid local case count')
    remaining = MAX_BYTES
    for i, item in enumerate(items):
        if (not isinstance(item, dict) or set(item) != {'image', 'expected'} or
                not isinstance(item['expected'], str) or len(item['expected']) > 4096):
            raise ValueError('Invalid local case')
        image = local_png(item['image'], path.parent, remaining)
        remaining -= 4 * image.width * image.height
        yield Case(f'local_{i + 1:03}', 'local', image, item['expected'])


@lru_cache(maxsize=32)
def font(px, bold=False):
    filename = 'segoeuib.ttf' if bold else 'segoeui.ttf'
    return ImageFont.truetype(str(Path(os.environ['WINDIR']) / 'Fonts' / filename), px)


def page(name, group, rows, *, width=832, height=204, dark=False):
    """Rows are in reading order. Rendering fails if a reference is clipped."""
    paper = '#161a21' if dark else '#ffffff'
    image = Image.new('RGB', (width, height), paper)
    draw = ImageDraw.Draw(image)
    labels = []
    for x, y, px, text in rows:
        face = font(px)
        box = draw.textbbox((x, y), text, font=face, anchor='lt')
        if box[0] < 0 or box[1] < 0 or box[2] > width or box[3] > height:
            raise ValueError('Clipped reference in ' + name)
        label = Row(x, y, px, text, '#f1f3f6' if dark else '#191c20', paper)
        label.draw(image)
        labels.append(label)
    return Case(name, group, image, '\n'.join(row[-1] for row in rows), tuple(labels))


def browser(px, dark, titles, *, regular=False, muted=False, variant=''):
    # At 2x, the 832-pixel fixture has a detector tile overlap in its centre.
    # The centre card's title spans that overlap at each font size.
    paper = '#141414' if dark else '#fdfdfd'
    image = Image.new('RGB', (832, 236 if variant == 'wrapped' else 214), paper)
    draw = ImageDraw.Draw(image)
    labels = []
    for i, (centre, title) in enumerate(zip((148, 416, 684), titles, strict=True)):
        x = centre - 126
        draw.rounded_rectangle((x, 20, x + 252, 160), radius=9,
                               fill=('#668aa4', '#4d6e69', '#895453')[i])
        draw.ellipse((x + 126, 39, x + 194, 107), fill='#edcb97')
        draw.polygon([(x + 9, 149), (x + 88, 58), (x + 169, 149)], fill='#33485c')
        draw.polygon([(x + 72, 149), (x + 180, 81), (x + 242, 149)], fill='#243640')
        face = font(px, not regular)
        ink = ('#919191' if dark else '#737373') if muted else ('#f4f4f4' if dark else '#141414')
        for row, line in enumerate(title.splitlines()):
            if face.getlength(line) > 249:
                raise ValueError('Browser reference exceeds card width')
            label = Row(centre, 173 + row * (px + 4), px, line, ink, paper, not regular, 'mt')
            label.draw(image)
            labels.append(label)
    name = f'browser_{px}px_{"dark" if dark else "light"}'
    # Each reference line is one complete title, including wrapped ones.
    return Case(name + ('_' + variant if variant else ''), 'browser_titles', image,
                '\n'.join(title.replace('\n', ' ') for title in titles), tuple(labels))


def arc(name, text, px, degrees, *, canvas_width=736):
    # Place each glyph on the tangent to a circular baseline. Supersampling
    # avoids rotation artefacts in the more tightly curved examples.
    scale = 4
    width, height = canvas_width * scale, 280 * scale
    mask = Image.new('L', (width, height))
    face = font(px * scale, True)
    length, sweep = face.getlength(text), math.radians(degrees)
    radius = length / sweep
    baseline = height * 0.5 + px * scale * 0.35 - 0.5 * radius * (1 - math.cos(sweep / 2))
    pivot = 2 * px * scale
    for i, char in enumerate(text):
        if char.isspace():
            continue
        midpoint = face.getlength(text[:i + 1]) - 0.5 * face.getlength(char)
        angle = midpoint / radius - sweep / 2
        x = width / 2 + radius * math.sin(angle)
        y = baseline + radius * (1 - math.cos(angle))
        glyph = Image.new('L', (2 * pivot, 2 * pivot))
        ImageDraw.Draw(glyph).text((pivot, pivot), char, font=face, fill=255, anchor='ms')
        glyph = glyph.rotate(-math.degrees(angle), resample=Image.Resampling.BICUBIC)
        left, top = round(x) - pivot, round(y) - pivot
        l, t, r, b = glyph.getbbox()
        if min(left + l, top + t, width - left - r, height - top - b) < 0:
            raise ValueError('Clipped glyph in ' + name)
        mask.paste(255, (left, top, left + 2 * pivot, top + 2 * pivot), glyph)
    image = Image.new('RGB', mask.size, '#172339')
    image.paste('#ffe6a7', (0, 0, width, height), mask)
    size = (canvas_width, 280)
    return Case(name, 'curved_captions', image.resize(size, Image.Resampling.LANCZOS), text,
                ink_mask=mask.resize(size, Image.Resampling.LANCZOS))


def generated():
    titles = ('How rivers find the sea', 'A walk in the old town', 'Making music at home')
    for size in (10, 12, 14):
        for dark in (False, True):
            yield browser(size, dark, titles)
    yield browser(11, True, ('Building a tiny library', 'Why does the sky glow', 'The last train to Leeds'))
    yield browser(13, False, ('Quiet cafes in winter', 'Life under the waves', 'Hidden paths in Rome'))
    for px, dark in ((8, False), (9, True)):
        yield browser(px, dark, ('Maps of a changing city', 'The mystery of 11:11', 'A 4K guide to Iceland'),
                      regular=True, variant='regular')
    for dark in (False, True):
        yield browser(11, dark, ('Small tools, big projects', 'From 3D to 2D in five steps', 'Cameras in low light'),
                      regular=True, muted=True, variant='muted')
        yield browser(12, dark, ('How a coastal village\nrepaired its fishing boats',
                                'Across the old stone bridge\nand into the forest',
                                'World of sound\nEpisode 8'), variant='wrapped')

    # Keep identical glyphs and scale. At detector scale 2, 448 px fits
    # within one tile and 736 px puts the caption across a tile boundary.
    for name, text, px, degrees in (
        ('arc_gentle', 'Across the open water', 36, 40),
        ('arc_rising', 'FOLLOW THE NORTH STAR', 32, 95),
        ('arc_falling', 'Welcome to the valley', 34, -85),
        ('arc_tight', 'THE CLOCK TOWER', 42, 145),
        ('arc_small', 'Beyond the bridge', 19, 75),
    ):
        yield arc(name + '_single', text, px, degrees, canvas_width=448)
        yield arc(name + '_seam', text, px, degrees)

    yield page('short_connectors', 'missing_words', [
        (34, 40, 18, 'Take a map of the bay and go to the pier.'),
        (34, 72, 18, 'It is on the left at the end of the path.')])
    yield page('dense_small_print', 'missing_words', [
        (23, 27, 12, 'When the light is on, wait for a signal from the desk.'),
        (23, 44, 12, 'If it is off, use the bell by the door and go back.'),
        (23, 61, 12, 'Do not leave the box on the floor or in the hall.')], dark=True)
    yield page('tile_join', 'missing_words', [
        (224, 54, 24, 'Read the complete sentence across the boundary'),
        (200, 104, 20, 'Move the small blue label to the top of the second page')])
    yield page('small_suffixes', 'missing_words', [
        (32, 24, 16, 'Platform 7 at 09:45'), (32, 58, 16, 'Gate B closes in 5 min'),
        (32, 92, 16, 'Room 12 on level 3')], width=340, height=160)
    yield page('accented_words', 'missing_words', [
        (26, 47, 24, 'Çocuklar küçük köprüden geçti.'),
        (26, 96, 24, 'Café au lait et crème brûlée.')])

    yield page('repeated_words', 'duplicates', [
        (78, 62, 30, 'go go stop stop go'), (78, 116, 23, 'again again and again')])
    yield page('repeated_lines', 'duplicates', [
        (70, 32, 21, 'Read this line twice'), (70, 72, 21, 'Read this line twice'),
        (70, 112, 21, 'Then finish here')], dark=True)
    yield page('one_word_on_seam', 'duplicates', [(335, 76, 28, 'Independent')])
    yield page('repeated_at_tile_join', 'duplicates', [
        (270, 62, 22, 'One step step closer to home'),
        (260, 110, 22, 'One step closer to home')], dark=True)
    yield page('similar_neighbours', 'duplicates', [
        (32, 29, 18, 'North road 21'), (32, 58, 18, 'North road 22'), (32, 87, 18, 'North road 23')])

    yield page('numbered_steps', 'reading_order', [
        (48, 28, 20, '1 Open the drawer'), (48, 71, 20, '2 Find a pencil'),
        (48, 114, 20, '3 Write your name'), (48, 157, 20, '4 Close it gently')])
    yield page('two_columns', 'reading_order', [
        (32, 30, 20, 'First pick a colour'), (32, 63, 20, 'Next draw a circle'),
        (32, 96, 20, 'Then add a square'), (473, 30, 20, 'Now choose a brush'),
        (473, 63, 20, 'Afterwards paint a tree'), (473, 96, 20, 'Finally sign below')])
    yield page('heading_and_body', 'reading_order', [
        (33, 20, 31, 'Travel notes'), (33, 75, 17, 'We left early in the morning.'),
        (33, 106, 17, 'A ferry took us across the river.'), (33, 157, 14, 'End of chapter')], dark=True)
    yield page('portrait_sections', 'reading_order', [
        (32, 30, 27, 'Breakfast'), (32, 85, 18, 'Bread and tea'),
        (32, 224, 27, 'Lunch'), (32, 280, 18, 'Rice and beans'),
        (32, 426, 27, 'Dinner'), (32, 480, 18, 'Soup and salad')], width=336, height=568)
    yield page('plain_control', 'controls', [(36, 45, 32, 'A clear line of text')])
    yield page('empty_control', 'controls', [], width=384, height=192, dark=True)
    shapes = Image.new('RGB', (736, 206), '#e6e9f2')
    draw = ImageDraw.Draw(shapes)
    for i in range(5):
        x = 32 + i * 140
        draw.ellipse((x, 54, x + 94, 148), fill='#4e6872')
        draw.polygon([(x + 33, 77), (x + 68, 101), (x + 33, 125)], fill='#fafafa')
    yield Case('icons_without_text', 'controls', shapes, '')
