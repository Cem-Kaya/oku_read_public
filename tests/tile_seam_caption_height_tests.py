"""A large caption that a detector tile seam cuts along its length.

Regression for display text drawn as two half-height copies. On a 1920x1080
screen the scale-2 detector tiles meet at y=348..384 and y=696..732. A caption
taller than that overlap lies whole in neither tile: each tile holds half of
every letter, the halves were read separately (wrong letters, or the same words
twice) and each was drawn at about half the height of the letters.

The pipeline now detects such a line once more, whole, in a window centred on
its pieces (src/prototype/detection_merge.hpp, seam_windows). This test places
captions on both seams and checks that every word is read once, shown once and
drawn at the height of its letters. A third caption lies whole inside a tile:
it must read the same as before.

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

WIDTH, HEIGHT = 1920, 1080
# text, letter height in pixels, centre x, centre y
CAPTIONS = [
    ('GAME OVER', 100, 960, 366),     # on the first horizontal seam, and across two vertical seams
    ('FINAL SCORE', 72, 700, 714),    # on the second horizontal seam
    ('PRESS START', 72, 1300, 180),   # control: whole inside one row of tiles
]


def font_for(letter_height):
    from PIL import ImageFont
    fonts = Path(os.environ['WINDIR']) / 'Fonts'
    path = next(str(fonts / name) for name in ('impact.ttf', 'ariblk.ttf', 'arialbd.ttf') if (fonts / name).exists())
    size = letter_height
    for _ in range(4):
        box = ImageFont.truetype(path, size).getbbox('H')
        size = max(8, round(size * letter_height / max(1, box[3] - box[1])))
    return ImageFont.truetype(path, size)


def picture(path):
    """Draws the page; returns each word with the box of its letters."""
    from PIL import Image, ImageDraw
    image = Image.new('RGB', (WIDTH, HEIGHT), (18, 22, 30))
    draw = ImageDraw.Draw(image)
    words = []
    for text, letter_height, cx, cy in CAPTIONS:
        font = font_for(letter_height)
        box = draw.textbbox((0, 0), text, font=font)
        x, y = cx - (box[0] + box[2]) / 2, cy - (box[1] + box[3]) / 2
        draw.text((x, y), text, font=font, fill=(255, 255, 255))
        offset = 0
        for word in text.split(' '):
            start = text.index(word, offset)
            offset = start + len(word)
            left = x + draw.textlength(text[:start], font=font)
            ink = draw.textbbox((left, y), word, font=font)
            words.append(dict(text=word, box=ink))
    image.save(path)
    return words


def evaluate(rows, words, file_only=False):
    """Every word read once, shown once and drawn once at the height of its letters, in both arms."""
    failures = []
    arms = []
    for curved in (True, False):
        selected = [row for row in rows if row.get('curved_enabled') is curved]
        tokens = {row['index']: row for row in selected if row['event'] == 'offline_expected_token'}
        exports = {row['index']: row for row in selected if row['event'] == 'offline_expected_export'}
        drawn = [row for row in selected if row['event'] == 'offline_drawn_expected_box' and row['drawable']]
        assert len(tokens) == len(words) and len(exports) == len(words), 'The fixture did not report every expected word.'
        for index, word in enumerate(words):
            token, export = tokens[index], exports[index]
            found = token['recognized'] and token['readable'] and token['positioned']
            boxes = [row for row in drawn if row['index'] == index]
            letters = word['box'][3] - word['box'][1]
            # Drawn once, at the height of the letters: not as half-height copies.
            heights = [round(row['height'] / letters, 3) for row in boxes]
            fits = (not file_only and len(boxes) == 1 and .8 <= heights[0] <= 1.3) or (file_only and not boxes)
            if not found or export['recognized'] != 1 or export['displayed'] != 1 or export['uncertain'] or not fits:
                failures.append(dict(curved=curved, index=index, recognized=export['recognized'], displayed=export['displayed'],
                                     uncertain=export['uncertain'], found=bool(found), drawn=len(boxes), height_ratio=heights))
        arms.append(dict(curved=curved, words=len(words)))
    return failures, arms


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
    directory = args.evidence / ('tile-seam-caption-height-' + uuid.uuid4().hex)
    directory.mkdir()
    image = directory / 'generated-page.png'
    words = picture(image)
    names = [word['text'] for word in words]
    try:
        env = dict(os.environ, OKUREAD_TEST_VERIFIED_CACHE='0')
        for key in ('OKUREAD_TEST_CAPTION_SCALE', 'OKUREAD_TEST_FILE_AUGMENT', 'OKUREAD_TEST_STRICT_EXPORT', 'OKUREAD_TEST_NO_SEAM_WINDOWS'):
            env.pop(key, None)
        done = subprocess.run([str(args.build / 'oku_read_image_diagnostic.exe'),
                               '--image' if args.file_only else '--private-render', str(image),
                               '0', '0', str(WIDTH), str(HEIGHT), *names],
                              env=env, capture_output=True, timeout=90, creationflags=0x08000000)
    finally:
        image.unlink(missing_ok=True)
    (directory / 'stderr.log').write_bytes(done.stderr)
    assert done.returncode == 0, done.returncode
    rows = [json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
    failures, arms = evaluate(rows, words, args.file_only)
    result = dict(passed=not failures, arms=arms, failures=failures, capture_used=False,
                  images_saved=False, recognized_text_saved=False)
    (directory / 'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(dict(event='tile_seam_caption_height', passed=result['passed'], failures=len(failures),
                          evidence=str(directory))), flush=True)
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
