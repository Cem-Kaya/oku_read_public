"""Screens reported by users, and generated tilted text that reproduces them.

The reported pictures can show a private desktop. They are read from
private/user-hard-cases, which exists only in the private repository.
"""
import json
from pathlib import Path

from PIL import Image, ImageDraw

from accuracy_interfaces import face
from ocr_fixtures import MAX_BYTES, MAX_CASES, MAX_PIXELS, MAX_SIDE, Case, local_file, local_png

USER_CASES = Path(__file__).resolve().parents[2] / 'private' / 'user-hard-cases'
MISSING = 'The reported screens are kept in private/user-hard-cases of the private repository'
REQUIRED = {'name', 'image', 'expected', 'phrases'}


def integers(values, count):
    return (isinstance(values, list) and len(values) == count and
            all(type(v) is int and 0 <= v <= MAX_SIDE for v in values))


def require_user_cases(parser, name, folder=USER_CASES):
    """Say why the suite cannot run. Later failures are reported without their text, which may be private."""
    if name == 'user-hard' and not (folder / 'cases.json').is_file():
        parser.error(MISSING)


def user_cases(folder=USER_CASES):
    """Each entry crops and then resizes one reported picture. Phrases must be read in one piece."""
    if not (folder / 'cases.json').is_file():
        raise ValueError(MISSING)
    entries = json.loads(local_file(folder / 'cases.json', folder, 1_048_576).read_text(encoding='utf-8'))
    if not isinstance(entries, list) or not 1 <= len(entries) <= MAX_CASES:
        raise ValueError('Invalid reported case count')
    remaining = MAX_BYTES
    for entry in entries:
        if (not isinstance(entry, dict) or not REQUIRED <= entry.keys() or entry.keys() - REQUIRED - {'crop', 'size'} or
                not all(isinstance(entry[k], list) and all(isinstance(v, str) for v in entry[k])
                        for k in ('expected', 'phrases')) or not isinstance(entry['name'], str)):
            raise ValueError('Invalid reported case')
        image = local_png(entry['image'], folder, remaining)
        if 'crop' in entry:
            box = entry['crop']
            if not integers(box, 4) or not (box[0] < box[2] <= image.width and box[1] < box[3] <= image.height):
                raise ValueError('Invalid crop in ' + entry['name'])
            image = image.crop(tuple(box))
        if 'size' in entry:
            if not integers(entry['size'], 2) or not min(entry['size']):
                raise ValueError('Invalid size in ' + entry['name'])
            pixels = entry['size'][0] * entry['size'][1]
            if pixels > MAX_PIXELS or 4 * pixels > remaining:
                raise ValueError('Too many pixels in ' + entry['name'])
            image = image.resize(tuple(entry['size']), Image.Resampling.LANCZOS)
        remaining -= 4 * image.width * image.height
        yield Case(entry['name'], 'user_hard_cases', image, '\n'.join(entry['expected']),
                   panels=tuple(entry['phrases']))


def tilted(name, group, rows, degrees, *, size, pitch=1.2, ink='#1c2430', paper='#f6f4ee', desk='#39404a', centred=True):
    """Set a tight block of lines, then turn it with its card. rows holds (text, typeface, px).

    Neighbouring lines never touch. Their upright bounding boxes can still
    overlap by most of their area once a long line is tilted.
    """
    scale = 4
    faces = [face(family, scale * px) for _, family, px in rows]
    widths = [f.getlength(text) for (text, _, _), f in zip(rows, faces, strict=True)]
    steps = [round(scale * px * pitch) for _, _, px in rows]
    margin = 5 * scale * max(px for _, _, px in rows) // 4
    width, height = round(max(widths)) + 2 * margin, sum(steps) + 2 * margin
    mask = Image.new('L', (width, height))
    draw = ImageDraw.Draw(mask)
    y = margin
    for (text, _, _), f, length, step in zip(rows, faces, widths, steps, strict=True):
        draw.text((round((width - length) / 2) if centred else margin, y), text, font=f, fill=255)
        y += step
    if ink == 'rainbow':
        # One hue sweep across the block, dark enough to read on white paper.
        hues = Image.linear_gradient('L').rotate(90).resize(mask.size)
        colours = Image.merge('HSV', (hues, Image.new('L', mask.size, 230), Image.new('L', mask.size, 165))).convert('RGB')
    else:
        colours = Image.new('RGB', mask.size, ink)
    card = Image.new('L', mask.size, 255)
    layers = [layer.rotate(degrees, resample=Image.Resampling.BICUBIC, expand=True) for layer in (mask, card, colours)]
    layers = [layer.resize(tuple(round(n / scale) for n in layer.size), Image.Resampling.LANCZOS) for layer in layers]
    ink_layer, card_layer, colour_layer = layers
    at = tuple((a - b) // 2 for a, b in zip(size, ink_layer.size, strict=True))
    if min(at) < 2:
        raise ValueError('Clipped card in ' + name)
    image, truth = Image.new('RGB', size, desk), Image.new('L', size)
    image.paste(paper, (*at, at[0] + card_layer.width, at[1] + card_layer.height), card_layer)
    image.paste(colour_layer, at, ink_layer)
    truth.paste(ink_layer, at)
    lines = tuple(text for text, _, _ in rows)
    # The upright controls use the same words. Only tilted lines count as rotated labels.
    return Case(name, group, image, '\n'.join(lines), ink_mask=truth, panels=lines if degrees else ())


def slanted_lines():
    """Several lines on one tilted card. The other rotation suites turn one line at a time."""
    notes = (('serif', 'georgiab.ttf', 24, ('Sow your seeds in', 'every garden bed,', 'then you can share', 'a warm supper!')),
             ('sans', 'segoeui.ttf', 19, ('If the lamp goes out', 'on the north stair, use', 'the spare key by the', 'yellow door')))
    for kind, family, px, lines in notes:
        rows = [(line, family, px) for line in lines]
        for ink in ('plain', 'rainbow'):
            colour = {'ink': 'rainbow'} if ink == 'rainbow' else {}
            for degrees in (0, 5, 8, -8, 12, -18):
                yield tilted(f'note_{kind}_{ink}_{degrees}', f'slanted_note_{ink}', rows, degrees, size=(448, 320), **colour)

    # A small tilt is enough for long lines. This page crosses tile joins.
    page = ('The ferry leaves the old harbour at seven and stops at both islands before noon.',
            'Bring a coat, because the upper deck stays cold until the fog has lifted.',
            'Tickets are sold at the blue kiosk next to the clock, not on the boat itself.',
            'Children under six travel free, but they still need a numbered seat card.',
            'The last boat back waits for the evening train from the northern line.')
    for theme, colours in (('light', {}), ('dark', dict(ink='#e9edf2', paper='#1b2129', desk='#5a6472'))):
        for degrees in (0, 2, -3, 5, -7):
            yield tilted(f'page_{theme}_{degrees}', 'slanted_page', [(line, 'segoeui.ttf', 17) for line in page], degrees,
                         size=(800, 300), pitch=1.35, centred=False, **colours)

    # Neighbouring lines can differ in size by less than the merge limit.
    poster = [('Harvest supper', 'georgiab.ttf', 32), ('Saturday at the mill', 'georgia.ttf', 22),
              ('Bring one dish to share', 'georgia.ttf', 18), ('Doors open at 18:30', 'segoeuib.ttf', 15)]
    for degrees in (0, 9, -14):
        yield tilted(f'poster_{degrees}', 'slanted_poster', poster, degrees, size=(448, 320))

    steep = [(line, 'segoeuib.ttf', 20) for line in ('Loading bay three', 'closed on Monday', 'use the west gate')]
    for degrees in (28, -40, 55, -70):
        yield tilted(f'steep_{degrees}', 'slanted_steep', steep, degrees, size=(336, 336))

    # The same word sits under itself. The upright box of one copy reaches
    # into the other, which must not pass for a second reading of its ink.
    repeats = [(line, 'segoeui.ttf', 22) for line in ('Open Saturday from nine', 'Shut Saturday from one',
                                                     'Late Saturday from six')]
    for degrees in (0, 8, 15, -25, 40):
        yield tilted(f'repeat_{degrees}', 'slanted_repeat', repeats, degrees, size=(400, 400))
    # At a steep angle even different long words share most of their boxes.
    long_words = [(line, 'segoeuib.ttf', 24) for line in ('International', 'Administrative', 'Transportation')]
    for degrees in (0, 25, 40, -45):
        yield tilted(f'long_{degrees}', 'slanted_long_words', long_words, degrees, size=(336, 336))
