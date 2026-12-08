"""Tall lines that a horizontal detector tile seam cuts through.

Regression for the seam sweep of 2026-12-03. On a 1920x1080 screen the
scale-2 detector tiles overlap at y=348..384 and y=696..732. Text taller than
that overlap is whole in neither tile: the upper tile saw a line's top, the
lower tile its bottom, and the two halves stayed separate lines. The larger
half was read from letters without their lower part, which lost word gaps
("nickel violet" became one word), and the smaller half was read as a
confident run of letter fragments.

The pages are generated here from installed system fonts: dark bold text on
a light page, and a white outlined caption over a generated picture. No
capture is used and the generated pictures are deleted after the run.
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

WIDTH, HEIGHT = 1920, 1080
FONTS = Path(os.environ['WINDIR']) / 'Fonts'
# (font, size, words, ink top, left, style): each line is placed so that a
# scale-2 seam overlap (y=348..384 or 696..732) crosses its letters.
PAGES = {
    'plain': [('segoeuib.ttf', 100, ['harbor', 'silver', 'meadow'], 312, 420, 'plain'),
              ('segoeuib.ttf', 150, ['lantern', 'pebble'], 650, 300, 'plain')],
    'caption': [('impact.ttf', 100, ['random', 'nickel', 'violet'], 330, 560, 'outline'),
                ('impact.ttf', 120, ['cradle', 'sunset', 'talent'], 668, 380, 'outline')],
}


def picture(path, page):
    from PIL import Image, ImageDraw, ImageFilter, ImageFont
    if page == 'caption':
        # A smooth generated picture: coloured discs blurred together.
        image = Image.new('RGB', (WIDTH, HEIGHT), (70, 120, 90))
        draw = ImageDraw.Draw(image)
        for k in range(18):
            x, y, r = (k * 389) % WIDTH, (k * 241) % HEIGHT, 90 + (k * 53) % 160
            draw.ellipse([x - r, y - r, x + r, y + r], fill=((k * 67) % 256, (k * 131) % 256, (k * 29 + 80) % 256))
        image = image.filter(ImageFilter.GaussianBlur(10))
    else:
        image = Image.new('RGB', (WIDTH, HEIGHT), (246, 246, 244))
    draw = ImageDraw.Draw(image)
    for name, size, words, top, left, style in PAGES[page]:
        font = ImageFont.truetype(str(FONTS / name), size)
        text = ' '.join(words)
        stroke = max(2, size // 14) if style == 'outline' else 0
        ink_top = font.getbbox(text, stroke_width=stroke)[1]
        draw.text((left, top - ink_top), text, font=font, fill=(255, 255, 255) if style == 'outline' else (24, 24, 26),
                  stroke_width=stroke, stroke_fill=(0, 0, 0))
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
    directory = args.evidence / ('horizontal-seam-line-' + uuid.uuid4().hex)
    directory.mkdir()
    image = directory / 'generated-page.png'
    failures, arms = [], []
    for page, lines in PAGES.items():
        names = [word for line in lines for word in line[2]]
        picture(image, page)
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
        (directory / f'{page}-stderr.log').write_bytes(done.stderr)
        assert done.returncode == 0, (page, done.returncode)
        rows = [json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
        for curved in (True, False):
            selected = [row for row in rows if row.get('curved_enabled') is curved]
            tokens = {row['index']: row for row in selected if row['event'] == 'offline_expected_token'}
            exports = {row['index']: row for row in selected if row['event'] == 'offline_expected_export'}
            assert len(tokens) == len(names) and len(exports) == len(names), 'The fixture did not report every expected word.'
            for index, name in enumerate(names):
                token, export = tokens[index], exports[index]
                found = token['recognized'] and token['readable'] and token['positioned']
                # Every word once: not lost, not joined to its neighbour, not read twice.
                if not found or export['recognized'] != 1 or export['displayed'] != 1:
                    failures.append(dict(page=page, curved=curved, index=index, recognized=export['recognized'],
                                         displayed=export['displayed'], found=bool(found)))
            # Nothing else is read: no half line comes back as letter fragments.
            coverage = next(row for row in selected if row['event'] == 'offline_native_coverage')
            if coverage['recognized_words'] > len(names):
                failures.append(dict(page=page, curved=curved, extra_words=coverage['recognized_words'] - len(names)))
            arms.append(dict(page=page, curved=curved, words=len(names), read=coverage['recognized_words']))
    result = dict(passed=not failures, arms=arms, failures=failures, capture_used=False,
                  images_saved=False, recognized_text_saved=False)
    (directory / 'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(dict(event='horizontal_seam_line', passed=result['passed'], failures=len(failures),
                          evidence=str(directory))), flush=True)
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
