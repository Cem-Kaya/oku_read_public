"""A straight line that starts in one detector tile and continues in the next.

Regression for a reading that began "he cost of ..." instead of "can bring
down the cost of ...". The first tile's piece of the line ("can bring down
the", cut by the tile seam) has an uneven ascender and descender outline, so
its optional curve fit was refused. The refusal removed the piece from the
primary candidates, and its flat retry was then skipped because the merged
line was already mostly read from the neighbouring tiles.

The page is generated here from an installed system font. No capture is used
and the generated picture is deleted after the run.
"""
from pathlib import Path
import argparse
import json
import os
import subprocess
import sys
import uuid

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/prototype/minimal_reading'))

WIDTH, HEIGHT = 2560, 1440
LINES = [
    'Screen reading tools should describe every part of a page. They',
    'can bring down the cost of reading for people in many places.',
    'Careful testing could also help us improve accuracy and build',
    'defenses against missing words. A reading aid can also be a',
    'teaching aid. More capable systems could help protect private',
    'information, defend against mistakes, and develop new reading',
    'measures.',
]
# Words that begin lines at the left margin, and the words beside the seam.
EXPECTED = {'Screen': 1, 'can': 2, 'bring': 1, 'down': 1, 'the': 1, 'cost': 1,
            'Careful': 1, 'defenses': 1, 'teaching': 1, 'information': 1, 'measures': 1}


# Left margins at which the released 0.2.15 build lost the start of line two.
MARGINS = (50, 60)


def picture(path, margin):
    from PIL import Image, ImageDraw, ImageFont
    image = Image.new('RGB', (WIDTH, HEIGHT), (0, 0, 0))
    draw = ImageDraw.Draw(image)
    font = ImageFont.truetype(os.path.join(os.environ['WINDIR'], 'Fonts', 'segoeui.ttf'), 50)
    for row, line in enumerate(LINES):
        draw.text((margin, 478 + 81 * row), line, font=font, fill=(255, 255, 255))
    image.save(path)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    # File recognition only, for diagnosis outside the private desktop host.
    parser.add_argument('--file-only', action='store_true')
    args = parser.parse_args()
    if not args.file_only:
        import ocr_test as ipc
        if not ipc.private_desktop():
            return 77
    directory = args.evidence / ('tile-seam-line-start-' + uuid.uuid4().hex)
    directory.mkdir()
    image = directory / 'generated-page.png'
    names = list(EXPECTED)
    failures = []
    arms = []
    for margin in MARGINS:
        picture(image, margin)
        try:
            env = dict(os.environ, OKUREAD_TEST_VERIFIED_CACHE='0')
            for key in ('OKUREAD_TEST_CAPTION_SCALE', 'OKUREAD_TEST_FILE_AUGMENT', 'OKUREAD_TEST_STRICT_EXPORT'):
                env.pop(key, None)
            done = subprocess.run([str(args.build / 'oku_read_image_diagnostic.exe'),
                                   '--image' if args.file_only else '--private-render', str(image),
                                   '0', '0', str(WIDTH), str(HEIGHT), *names],
                                  env=env, capture_output=True, timeout=90, creationflags=0x08000000)
        finally:
            image.unlink(missing_ok=True)
        (directory / f'margin-{margin}-stderr.log').write_bytes(done.stderr)
        assert done.returncode == 0, (margin, done.returncode)
        rows = [json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
        for curved in (True, False):
            selected = [row for row in rows if row.get('curved_enabled') is curved]
            tokens = {row['index']: row for row in selected if row['event'] == 'offline_expected_token'}
            exports = {row['index']: row for row in selected if row['event'] == 'offline_expected_export'}
            assert len(tokens) == len(names) and len(exports) == len(names), 'The fixture did not report every expected word.'
            for index, name in enumerate(names):
                token, export = tokens[index], exports[index]
                found = token['recognized'] and token['readable'] and token['positioned']
                if not found or export['recognized'] != EXPECTED[name] or export['displayed'] != EXPECTED[name]:
                    failures.append(dict(margin=margin, curved=curved, index=index, recognized=export['recognized'],
                                         displayed=export['displayed'], expected=EXPECTED[name], found=bool(found)))
            arms.append(dict(margin=margin, curved=curved, words=len(names)))
    result = dict(passed=not failures, arms=arms, failures=failures, capture_used=False,
                  images_saved=False, recognized_text_saved=False)
    (directory / 'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(dict(event='tile_seam_line_start', passed=result['passed'], failures=len(failures),
                          evidence=str(directory))), flush=True)
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
