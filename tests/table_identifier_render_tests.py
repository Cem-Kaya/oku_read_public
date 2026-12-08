"""Literal identifiers and compact numbers from supplied local table images.

Runs on the never-switched desktop. File pixels and recognized text stay in
RAM; output contains only reference indices, coordinates and numeric gates.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype/minimal_reading'))
import ocr_test as ipc

parser = argparse.ArgumentParser()
parser.add_argument('diagnostic', type=Path)
parser.add_argument('attachments', type=Path)
parser.add_argument('--matrix', action='store_true', default=os.environ.get('OKUREAD_TEST_TABLE_MATRIX') == '1')
args = parser.parse_args()
if not ipc.private_desktop():
    raise SystemExit(77)

specifications = (
    ('page-a', '2c426d35-8e5a-4e2f-bc2d-b9ca454edde5', '3e03f556e4928c4d3a864cfc4477b21ce460822f12b90efe7c9fa01892f798e5'),
    ('page-b', '73f3c294-87d5-4601-8fc5-02efd399b63f', '1f8a14b65bed1e955f5f516da65c76ff430900ab0f9cdb782dfca819703e5135'),
    ('identifier', '04cca4c9-f0fd-4749-9779-1c083cf0fad2', '0bc3907c723eee67d478e9bb1368552a8fa84a100a35a44dfad8d8d01349fcdb'),
    ('number', 'a6e49724-bc25-4895-afa6-95cb20674c69', 'a3f58390be4aaef430dbb01c4ccac993a5041491cd60b269072ce50b3f40537c'),
)
# References include the underscore. Normalization must never let iouring or
# an unrelated matching token in the post satisfy the three table cells.
expected = ('io_uring', '81', 'Rust', 'Mojo', 'C', 'SQLite', 'B-tree', 'reads', '82', '28', '117')
passed = True
checks = 0
for case, suffix, digest in specifications:
    image = args.attachments / ('8fc8d0fa-2525-4b67-a860-e6912a12b0be-' + suffix + '.png')
    if not image.is_file():
        raise SystemExit(77)
    assert hashlib.sha256(image.read_bytes()).hexdigest() == digest
    with Image.open(image) as opened:
        width, height = opened.size
        pixels = opened.convert('RGB')
        # Independent source-ink oracle for the isolated CPU number. This
        # uses only supplied-file pixels, never an OS frame or OCR geometry.
        region = (1570, 760, 1630, 810) if case.startswith('page') else (40, 60, 120, 130)
        dark = [(x, y) for y in range(region[1], min(region[3], height))
                for x in range(region[0], min(region[2], width))
                if max(pixels.getpixel((x, y))) < 150] if case != 'identifier' else []
    source_box = (min(x for x, y in dark), min(y for x, y in dark),
                  max(x for x, y in dark) + 1, max(y for x, y in dark) + 1) if dark else None
    variants = [(1, 0, 0, 0, 0, False)]
    if case.startswith('page'):
        variants.append((1, 648, 0, 0, 0, True))
        if args.matrix:
            variants += [(1, offset, 0, 0, 0, True) for offset in (0, 8, 64, 192)]
            variants += [(1, 64, 0, .25, -.25, True), (1.5, 0, 0, 0, 0, True)]
    for variant, (scale, ox, oy, px, py, canvas) in enumerate(variants):
        env = dict(os.environ)
        for name in ('OKUREAD_TEST_CAPTION_SCALE', 'OKUREAD_TEST_FILE_AUGMENT'):
            env.pop(name, None)
        if scale != 1:
            env['OKUREAD_TEST_CAPTION_SCALE'] = str(scale)
        if canvas:
            env['OKUREAD_TEST_FILE_AUGMENT'] = f'3840,2160,{ox},{oy},{px},{py},1,0'
        done = subprocess.run([str(args.diagnostic), '--private-render', str(image), '0', '0', str(width), str(height), *expected],
                              env=env, capture_output=True, timeout=45, creationflags=0x08000000)
        rows = [json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
        for curved in (True, False):
            selected = [r for r in rows if r.get('curved_enabled') is curved]
            tokens = {r['index']: r for r in selected if r['event'] == 'offline_expected_token'}
            boxes = [r for r in selected if r['event'] == 'offline_native_expected_box']
            ink = {r['raw_index']: r for r in selected if r['event'] == 'offline_expected_ink_style'
                   and r['opaque_pixels'] > 0 and not r['approximate'] and not r['displaced']}
            def inside(box, region):
                cx, cy = box['x'] + box['width'] / 2, box['y'] + box['height'] / 2
                return (region[0] * scale + ox + px <= cx <= region[2] * scale + ox + px
                        and region[1] * scale + oy + py <= cy <= region[3] * scale + oy + py)
            def exact(index, region):
                return [r for r in boxes if r['index'] == index and r['drawable']
                        and r['raw_index'] in ink and inside(r, region)]
            requested = (1,) if case == 'number' else ((0, 2, 5, 6, 7) if case == 'identifier' else range(len(expected)))
            okay = (done.returncode == 0 and not done.stderr and len(tokens) == len(expected)
                    and all(all(tokens.get(i, {}).get(k, False) for k in ('recognized', 'readable', 'drawable', 'positioned'))
                            for i in requested))
            cells = [(720, y, 948, y + 140) for y in (435, 575, 715)] if case.startswith('page') else [(0, 0, width, height)]
            if case != 'number':
                okay &= all(len(exact(0, cell)) == 1 for cell in cells)
            error = None
            if source_box:
                candidates = exact(1, region)
                if len(candidates) == 1:
                    b = candidates[0]
                    observed = (b['x'], b['y'], b['x'] + b['width'], b['y'] + b['height'])
                    oracle = (source_box[0] * scale + ox + px, source_box[1] * scale + oy + py,
                              source_box[2] * scale + ox + px, source_box[3] * scale + oy + py)
                    error = max(abs(a - b) for a, b in zip(observed, oracle))
                okay &= error is not None and error <= 3 * scale
            passed &= bool(okay)
            checks += 1
            print(json.dumps(dict(event='table_identifier_render', case=case, variant=variant, curved=curved,
                                  passed=bool(okay), source_coordinate_error=error, literal_underscore=True,
                                  precise_unmoved_drawing=True, capture_used=False, images_saved=False,
                                  recognized_text_saved=False)), flush=True)
            if not okay:
                # Keep complete numeric-only diagnostic evidence on failures.
                for row in selected:
                    if row['event'] in ('offline_expected_token', 'offline_native_expected_box', 'offline_expected_ink_style'):
                        print(json.dumps(row), flush=True)
print(json.dumps(dict(event='table_identifier_gate', passed=passed, checks=checks, models='shipping defaults',
                      native_raster=True, private_desktop=True)), flush=True)
raise SystemExit(0 if passed else 1)
