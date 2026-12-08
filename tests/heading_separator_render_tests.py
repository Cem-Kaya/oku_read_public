"""Supplied dotted headings: RAM-only transforms, positioned reading and pixels.

Reference alternatives allow the same printed phrase to be recognized as one
punctuated chunk or as separate words. Matches elsewhere in a screenshot do
not satisfy the source-position oracle. Evidence is numeric, never OCR strings.
"""
from pathlib import Path
import argparse
import hashlib
import json
import math
import os
import subprocess
import sys
import uuid

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/prototype'))
from manual_image_augmentation import variants
sys.path.insert(0, str(ROOT / 'tools/prototype/minimal_reading'))
import ocr_test as ipc

LABELS = []


def alternatives(words):
    result = []
    for cuts in range(1 << (len(words)-1)):
        indices, begin = [], 0
        for end in range(1, len(words)+1):
            if end != len(words) and not cuts & (1 << (end-1)):
                continue
            chunk = ''.join(words[begin:end])
            if chunk not in LABELS:
                LABELS.append(chunk)
            indices.append(LABELS.index(chunk))
            begin = end
        result.append(tuple(indices))
    return tuple(result)


HEADING = alternatives(('GRADING', 'BY', 'DOMAIN'))
LEGAL = alternatives(('LEGAL', 'CHAKRA', '20', 'TASKS'))
CHIP = alternatives(('CHIP', 'DESIGN', '34', 'TASKS'))
ABSENT_INDEX = len(LABELS)
LABELS.append('OkuReadAbsentReference')
PREFIX = '8fc8d0fa-2525-4b67-a860-e6912a12b0be-'
SCENES = (
    ('crop', 'a0238f23-3660-4811-9c55-185c4e916ed6', 421, 63,
     ((74, 12, 286, 30, HEADING),)),
    ('slide', '2ce579c6-4549-4073-a41f-7a2dc99b88af', 1735, 1005,
     ((100, 150, 290, 40, HEADING), (120, 332, 252, 33, LEGAL), (738, 344, 310, 34, CHIP))),
    ('browser', '674c2d31-caa7-48c0-a7a6-b3dfb5325baa', 2000, 985,
     ((310, 284, 201, 30, HEADING), (322, 407, 179, 25, LEGAL), (747, 414, 205, 30, CHIP))),
)


def transformed_box(box, width, height, scale, transform):
    x, y, w, h = box[:4]
    if transform:
        _, _, ox, oy, px, py, _, degrees = map(float, transform.split(','))
    else:
        ox = oy = px = py = degrees = 0
    cs, sn = math.cos(math.radians(degrees)), math.sin(math.radians(degrees))
    cx, cy = width * scale / 2, height * scale / 2
    points = []
    for xx, yy in ((x, y), (x+w, y), (x+w, y+h), (x, y+h)):
        dx, dy = xx * scale - cx, yy * scale - cy
        points.append((dx*cs-dy*sn+cx+ox+px, dx*sn+dy*cs+cy+oy+py))
    return (min(p[0] for p in points), min(p[1] for p in points),
            max(p[0] for p in points), max(p[1] for p in points))


def inside(row, box):
    x, y = row['x'] + row['width']/2, row['y'] + row['height']/2
    return box[0] <= x < box[2] and box[1] <= y < box[3]


def match_line(rows, curved, box, alternatives, kind):
    indices = {r['index'] for r in rows if r['event'] == kind and
               r['curved_enabled'] == curved and inside(r, box)}
    return any(set(option) <= indices for option in alternatives)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--attachments', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    args = parser.parse_args()
    if not ipc.private_desktop():
        return 77
    run = args.evidence / ('heading-separators-' + uuid.uuid4().hex)
    run.mkdir()
    result_rows = []
    failed = []
    for scene, identity, width, height, references in SCENES:
        image = args.attachments / (PREFIX + identity + '.png')
        input_hash = hashlib.sha256(image.read_bytes()).hexdigest()
        for variant, scale, transform in variants(width, height):
            environment = os.environ.copy()
            for key in ('OKUREAD_TEST_CAPTION_SCALE', 'OKUREAD_TEST_FILE_AUGMENT'):
                environment.pop(key, None)
            if scale != 1:
                environment['OKUREAD_TEST_CAPTION_SCALE'] = str(scale)
            if transform:
                environment['OKUREAD_TEST_FILE_AUGMENT'] = transform
            command = [str(args.build / 'oku_read_image_diagnostic.exe'), '--private-render',
                       str(image), '0', '0', str(width), str(height), *LABELS]
            process = subprocess.run(command, env=environment, capture_output=True,
                                     creationflags=0x08000000, timeout=60)
            rows = [json.loads(line) for line in process.stdout.splitlines() if line.startswith(b'{')]
            complete = process.returncode == 0 and sum(r['event'] == 'offline_file_render' and
                       r.get('complete') is True for r in rows) == 2
            line_states = []
            for curved in (True, False):
                for index, reference in enumerate(references):
                    box = transformed_box(reference, width, height, scale, transform)
                    reading = match_line(rows, curved, box, reference[4], 'offline_native_expected_box')
                    drawn = match_line(rows, curved, box, reference[4], 'offline_drawn_expected_box')
                    # A reading target must never vanish from the native raster.
                    if reading and not drawn:
                        failed.append((scene, variant, curved, index, 'readable_not_drawn'))
                    # Original supplied headings are hard acceptance gates.
                    if variant == 'original' and (not reading or not drawn):
                        failed.append((scene, variant, curved, index, 'original_missing'))
                    line_states.append(dict(curved=curved, index=index, reading=reading, drawn=drawn))
                wrong = (width+1000, height+1000, width+2000, height+2000)
                assert not match_line(rows, curved, wrong, HEADING, 'offline_native_expected_box')
            absent = [r for r in rows if r['event'] == 'offline_expected_token' and r['index'] == ABSENT_INDEX]
            if len(absent) != 2 or any(r['recognized'] or r['positioned'] for r in absent):
                failed.append((scene, variant, 'absent_reference'))
            if not complete:
                failed.append((scene, variant, 'incomplete'))
            separators = [r for r in rows if r['event'] == 'offline_separator_raster']
            result_rows.append(dict(scene=scene, variant=variant, scale=scale, transform=transform,
                                    input_sha256=input_hash, complete=complete, lines=line_states,
                                    separators=separators,
                                    reading_digests=[r for r in rows if r['event'] == 'offline_reading_digest']))
    report = dict(event='heading_separator_regression', passed=not failed, scenes=len(SCENES),
                  variants=len(result_rows), curved_modes=2, failures=failed, rows=result_rows,
                  capture_used=False, images_saved=False, recognized_text_saved=False)
    (run / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k:v for k,v in report.items() if k != 'rows'}), flush=True)
    print(json.dumps(dict(evidence=str(run))), flush=True)
    return 0 if report['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
