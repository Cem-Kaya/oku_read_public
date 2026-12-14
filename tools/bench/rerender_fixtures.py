"""Independent source ink, word locations and separators for offscreen drawing."""
from dataclasses import dataclass
import hashlib
import json
import math
import struct

from PIL import Image, ImageChops, ImageDraw

from ocr_fixtures import (MAX_BATCH, MAX_BYTES, MAX_CASES, MAX_PIXELS, MAX_SIDE, Case, font,
                          local_file, local_png)


@dataclass(frozen=True)
class Reference:
    case: Case
    mask: Image.Image
    regions: tuple
    gaps: tuple
    layout: bytes

    @property
    def name(self):
        return self.case.name


def separators(row, mask, top, bottom):
    """Locate actual white space near each typeset space, independent of OCR."""
    face = font(row.px, row.bold)
    origin = row.x - (face.getlength(row.text) / 2 if row.anchor == 'mt' else 0)
    space = face.getlength(' ')
    for i, ch in enumerate(row.text):
        if ch != ' ':
            continue
        centre = origin + face.getlength(row.text[:i]) + space / 2
        reach = max(1, math.ceil(space / 2))
        possible = range(max(0, int(centre) - reach), min(mask.width, int(centre) + reach + 1))
        x = min(possible, key=lambda col: (max(mask.getpixel((col, y)) for y in range(top, bottom)) >= 128,
                                          abs(col + .5 - centre)))
        if any(mask.getpixel((x, y)) >= 128 for y in range(top, bottom)):
            raise ValueError('No visible word separator')
        yield x


def reference(case):
    if case.ink_mask is not None:
        # Transformed lettering has no exact upright layout. Scaled desktops
        # carry source label regions. Other transformed scenes use one region.
        regions = case.ink_regions or ((0, 0, *case.image.size),)
        return Reference(case, case.ink_mask, regions, (), b'')
    if bool(case.rows) != bool(case.reference):
        raise ValueError('Expected labelled typography or a negative control')
    width, height = case.image.size
    mask = Image.new('L', case.image.size)
    regions, gaps = [], []
    layout = bytearray(struct.pack('<I', len(case.rows)))
    for row in case.rows:
        line = Image.new('L', mask.size)
        row.draw(line, mask=True)
        if ImageChops.multiply(mask, line).getbbox():
            raise ValueError('Overlapping reference lines')
        mask = ImageChops.lighter(mask, line)
        left, top, right, bottom = line.getbbox()
        cuts = list(separators(row, line, top, bottom))
        gaps.extend((x, top, bottom) for x in cuts)
        edges = [max(0, left - 4), *cuts, min(width, right + 4)]
        words = row.text.split()
        layout.extend(struct.pack('<I', len(words)))
        boxes = []
        for x0, x1 in zip(edges[:-1], edges[1:], strict=True):
            # Only the search region has padding. Renderer input uses the tight
            # source ink bounds, including the antialiased fringe.
            y0, y1 = max(0, top - 2), min(height, bottom + 2)
            regions.append((x0, y0, x1 - x0, y1 - y0))
            l, t, r, b = line.crop((x0, top, x1, bottom)).getbbox()
            boxes.append((l + x0, t + top, r + x0, b + top))
        # Native source rows require at least four common vertical pixels.
        # Tiny lowercase words sometimes have fewer. Extend their box to the
        # middle four pixels of the line, never the reference ink itself.
        short = min(b for _, _, _, b in boxes) - max(t for _, t, _, _ in boxes) < 4
        for text, (l, t, r, b) in zip(words, boxes, strict=True):
            if short:
                mid = (top + bottom) // 2
                t, b = min(t, mid - 2), max(b, mid + 2)
            encoded = text.encode('utf-16-le')
            layout.extend(struct.pack('<4i5I', l, t, r - l, b - t, int(row.ink[1:], 16),
                                      int(row.paper[1:], 16), 2 if row.bold else 0, row.flat, len(encoded) // 2))
            layout.extend(encoded)
    return Reference(case, mask, tuple(regions), tuple(gaps), bytes(layout))


def supplied(manifest, work):
    """Optional local RGB images with independently labelled grayscale ink."""
    path = local_file(manifest, work, 1_048_576)
    entries = json.loads(path.read_text(encoding='utf-8-sig'))
    if not isinstance(entries, list) or not 1 <= len(entries) <= MAX_CASES:
        raise ValueError('Invalid manifest')
    remaining = MAX_BYTES
    for i, entry in enumerate(entries):
        if (not isinstance(entry, dict) or not {'image', 'mask'} <= entry.keys()
                or entry.keys() - {'image', 'mask', 'regions', 'gaps'}):
            raise ValueError('Invalid local fixture')
        image = local_png(entry['image'], path.parent, remaining)
        mask = local_png(entry['mask'], path.parent, remaining, mask=True)
        if mask.size != image.size:
            raise ValueError('Mask size mismatch')
        remaining -= 4 * image.width * image.height
        regions = entry.get('regions', [[0, 0, *mask.size]] if mask.getbbox() else [])
        gaps = entry.get('gaps', [])
        if not isinstance(regions, list) or not isinstance(gaps, list):
            raise ValueError('Invalid labels')
        yield Reference(Case(f'local_{i + 1:03}', 'local', image, ''), mask, tuple(regions), tuple(gaps), b'')


def validate_labels(sample):
    """Fail closed if labelled areas overlap or omit reference ink."""
    if len(sample.regions) > 2048 or len(sample.gaps) > 2048:
        raise ValueError('Too many labels')
    w, h = sample.mask.size
    occupied = Image.new('L', (w, h))
    draw = ImageDraw.Draw(occupied)
    for region in sample.regions:
        if not isinstance(region, (list, tuple)) or len(region) != 4:
            raise ValueError('Invalid measurement region')
        x, y, width, height = region
        if (any(type(k) is not int for k in region) or min(x, y) < 0 or min(width, height) <= 0
                or x + width > w or y + height > h):
            raise ValueError('Invalid measurement region')
        box = x, y, x + width, y + height
        if occupied.crop(box).getbbox() or sample.mask.crop(box).getextrema()[1] < 128:
            raise ValueError('Overlapping or empty region')
        draw.rectangle((x, y, x + width - 1, y + height - 1), fill=255)
    if ImageChops.subtract(sample.mask, occupied).getbbox():
        raise ValueError('Unlabelled reference ink')
    seen = set()
    remaining = 4 * MAX_PIXELS
    for gap in sample.gaps:
        if not isinstance(gap, (list, tuple)) or len(gap) != 3:
            raise ValueError('Invalid gap')
        x, top, bottom = gap
        if (any(type(k) is not int for k in gap) or not (0 < x < w - 1 and 0 <= top < bottom <= h)
                or tuple(gap) in seen):
            raise ValueError('Invalid gap')
        seen.add(tuple(gap))
        # Mirror word_gap's bounded search. Reject a mislabeled separator
        # before building the executable or loading OCR engines.
        height = bottom - top
        reach = max(8, 2 * height)
        remaining -= height * min(w, 2 * reach + 1)
        if remaining < 0:
            raise ValueError('Too many separator pixels')
        def ink(col):
            histogram = sample.mask.crop((col, top, col + 1, bottom)).histogram()
            return sum(histogram[128:]) >= max(1, height // 16)
        if (ink(x) or not any(ink(col) for col in range(x - 1, max(-1, x - reach - 1), -1))
                or not any(ink(col) for col in range(x + 1, min(w, x + reach + 1)))):
            raise ValueError('Expected a clear reference gap between two strokes')


def fixtures(samples, known):
    if not 1 <= len(samples) <= MAX_BATCH or len({s.name for s in samples}) != len(samples):
        raise ValueError('Invalid sample set')
    data = bytearray(struct.pack('<4sI', b'ORL1' if known else b'ORI1', len(samples)))
    identity = hashlib.sha256()
    remaining = MAX_BYTES
    for sample in samples:
        case = sample.case
        w, h = case.image.size
        remaining -= w * h * 4
        if (min(w, h) < 1 or max(w, h) > MAX_SIDE or w * h > MAX_PIXELS or remaining < 0 or
                sample.mask.mode != 'L' or sample.mask.size != (w, h) or (known and not sample.layout)):
            raise ValueError('Invalid rendering fixture')
        validate_labels(sample)
        identity.update(json.dumps([case.name, case.group]).encode('utf-8'))
        data.extend(struct.pack('<II', w, h))
        data.extend(case.image.convert('RGBA').tobytes('raw', 'BGRA'))
        if known:
            data.extend(sample.layout)
        data.extend(sample.mask.tobytes())
        data.extend(struct.pack('<II', len(sample.regions), len(sample.gaps)))
        for region in sample.regions:
            data.extend(struct.pack('<4i', *region))
        for gap in sample.gaps:
            data.extend(struct.pack('<3i', *gap))
    identity.update(data)
    return bytes(data), identity.hexdigest()
