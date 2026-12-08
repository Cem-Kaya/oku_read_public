"""A tall line crosses both tile rows and columns on an odd-sized display."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import uuid

from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype/minimal_reading'))
import ocr_test as ipc


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    args = parser.parse_args()
    if not ipc.private_desktop():
        return 77

    work = args.evidence / ('horizontal-seam-' + uuid.uuid4().hex)
    work.mkdir()
    width, height = 1541, 1283
    font = ImageFont.truetype(str(Path(os.environ['WINDIR']) / 'Fonts/segoeuib.ttf'), 144)
    mask = Image.new('L', (1024, 256))
    ImageDraw.Draw(mask).text((0, 0), 'River stone', fill=255, font=font)
    mask = mask.crop(mask.getbbox())
    # Scale-2 rows overlap at y=417.5..448. The ink reaches beyond both.
    x, y = 561 - mask.width // 2, 433 - (mask.height + 1) // 2
    picture = Image.new('RGB', (width, height), '#fafafa')
    picture.paste('#101010', (x, y, x + mask.width, y + mask.height), mask)
    png = work / 'page.png'
    try:
        picture.save(png)
        p = subprocess.run([str(args.build / 'oku_read_image_diagnostic.exe'), '--private-render',
                            str(png), '0', '0', str(width), str(height), 'River', 'stone'],
                           capture_output=True, timeout=90, creationflags=subprocess.CREATE_NO_WINDOW)
    finally:
        png.unlink(missing_ok=True)
    (work / 'numeric.log').write_bytes(p.stdout + p.stderr)
    rows = [json.loads(s) for s in p.stdout.splitlines() if s.startswith(b'{')]
    assert p.returncode == 0, work
    for curved in (True, False):
        arm = [r for r in rows if r.get('curved_enabled') is curved]
        frames = [r['quad'] for r in arm if r['event'] == 'offline_detection_geometry' and r['collected']]
        assert len(frames) == 1, (work, curved, len(frames))
        xs, ys = frames[0][::2], frames[0][1::2]
        assert min(xs) <= x + 4 and max(xs) >= x + mask.width - 4, (work, curved, xs)
        assert min(ys) <= y + 4 and max(ys) >= y + mask.height - 4, (work, curved, ys)
        words = [r['recognized'] for r in arm if r['event'] == 'offline_expected_export']
        assert words == [1, 1], (work, curved, words)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
