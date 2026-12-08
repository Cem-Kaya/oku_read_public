"""Build the frozen source-ink references for the council re-render scorer.

Reads a labels.json (hand-typed rectangles, see rerender-targets/labels.json)
and the supplied PNGs next to it, and writes one RGBA reference per image:
R = source ink membership 0..255, G = 255 where the reference is defined
(inside a labelled region, outside 'ignore' rectangles), B = region number
(1-based order in the labels file), A = 255. The reference uses only the
labels and the image pixels, never anything the product measured, so a wrong
product colour or box cannot be scored against itself.

Ink separation per region:
  polarity dark/light: two-means in CIELAB over the region's pixels gives the
    ink lightness (darker/lighter centre). The paper level is local: the
    lightest (dark ink) or darkest (light ink) lightness within 61 px,
    smoothed. t = (paper - L) / (paper - ink L); S = clamp((t - 0.2) / 0.6,
    0, 1) keeps anti-aliased edges soft and flattens paper noise.
  ink [r,g,b] with band [lo, hi]: S = clamp((hi - dE) / (hi - lo), 0, 1),
    dE = CIE76 distance to the ink colour (photos, coloured display text).

  python -B tools/prototype/rerender_reference.py --targets DIR [--check]

Writes DIR/reference/<n>-reference.png and DIR/reference/manifest.json with
SHA-256 of every input and output. --check rebuilds in memory and fails if a
frozen reference differs. Pictures of the masks are for inspection only.
"""
import argparse, hashlib, json, sys
from pathlib import Path
import numpy as np
from scipy import ndimage
from PIL import Image


def srgb_to_lab(rgb):
    c = rgb.astype(np.float64) / 255.0
    c = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    m = np.array([[0.4124, 0.3576, 0.1805], [0.2126, 0.7152, 0.0722], [0.0193, 0.1192, 0.9505]])
    xyz = c @ m.T / np.array([0.95047, 1.0, 1.08883])
    f = np.where(xyz > 0.008856, np.cbrt(xyz), 7.787 * xyz + 16 / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)


def two_means(lab, iterations=20):
    l = lab[:, 0]
    a, b = lab[l <= np.percentile(l, 20)].mean(0), lab[l >= np.percentile(l, 80)].mean(0)
    for _ in range(iterations):
        near_a = ((lab - a) ** 2).sum(1) <= ((lab - b) ** 2).sum(1)
        if near_a.all() or (~near_a).all():
            break
        a, b = lab[near_a].mean(0), lab[~near_a].mean(0)
    return a, b  # a is the darker start


def region_ink(rgb, region):
    lab = srgb_to_lab(rgb)
    flat = lab.reshape(-1, 3)
    if 'ink' in region:
        lo, hi = region.get('band', [10, 30])
        ink = srgb_to_lab(np.array(region['ink'], np.float64).reshape(1, 3))[0]
        d = np.sqrt(((lab - ink) ** 2).sum(-1))
        return np.clip((hi - d) / (hi - lo), 0, 1)
    a, b = two_means(flat)
    dark, light = (a, b) if a[0] <= b[0] else (b, a)
    ink, paper = (dark, light) if region['polarity'] == 'dark' else (light, dark)
    # Lightness against the LOCAL paper level (the lightest/darkest level
    # within 61 px), so a gradient behind the text (speech bubble shading)
    # is not taken for ink. Ink level is the region's ink centre.
    l = lab[..., 0]
    local = (ndimage.maximum_filter if region['polarity'] == 'dark' else ndimage.minimum_filter)(l, size=61, mode='nearest')
    local = ndimage.uniform_filter(local, size=31, mode='nearest')
    span = local - ink[0]
    t = (local - l) / np.where(np.abs(span) < 8, np.sign(span + 1e-9) * 8, span)
    return np.clip((t - 0.2) / 0.6, 0, 1)


def build(targets, key, spec):
    image = np.asarray(Image.open(targets / spec['file']).convert('RGB'))
    h, w = image.shape[:2]
    assert [w, h] == spec['size'], (spec['file'], w, h)
    out = np.zeros((h, w, 4), np.uint8)
    out[..., 3] = 255
    assert len(spec['regions']) < 256
    for number, region in enumerate(spec['regions'], 1):
        x0, y0, x1, y1 = region['rect']
        s = region_ink(image[y0:y1, x0:x1], region)
        out[y0:y1, x0:x1, 0] = np.round(s * 255).astype(np.uint8)
        out[y0:y1, x0:x1, 1] = 255
        out[y0:y1, x0:x1, 2] = number
    for x0, y0, x1, y1 in spec.get('ignore', []):
        out[y0:y1, x0:x1, :3] = 0
    return out


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser()
    default_work = Path(os.environ.get('OKUREAD_WORK_DIR') or (Path(__file__).resolve().parents[2] / '.work'))
    p.add_argument('--targets', default=str(default_work / 'evidence/rerender-targets'))
    p.add_argument('--check', action='store_true')
    p.add_argument('--pictures', help='write mask pictures for inspection into this folder')
    o = p.parse_args()
    targets = Path(o.targets)
    labels = json.loads((targets / 'labels.json').read_text(encoding='utf-8'))
    folder = targets / 'reference'
    manifest = dict(labels_sha256=digest(targets / 'labels.json'), images={})
    for key, spec in labels['images'].items():
        reference = build(targets, key, spec)
        path = folder / f'{key}-reference.png'
        if o.check:
            frozen = np.asarray(Image.open(path).convert('RGBA'))
            if not np.array_equal(frozen, reference):
                print(f'image {key}: frozen reference differs from labels', file=sys.stderr)
                raise SystemExit(1)
            continue
        folder.mkdir(exist_ok=True)
        Image.fromarray(reference, 'RGBA').save(path)
        manifest['images'][key] = dict(file=spec['file'], file_sha256=digest(targets / spec['file']),
                                       reference=path.name, reference_sha256=digest(path),
                                       known_pixels=int((reference[..., 1] > 127).sum()),
                                       ink_mass=round(float(reference[..., 0].sum()) / 255, 1))
        if o.pictures:
            source = np.asarray(Image.open(targets / spec['file']).convert('RGB')).astype(np.float32)
            view = source * 0.35
            known = reference[..., 1] > 127
            view[known] = view[known] * 0.4 + 60
            view[..., 1] += reference[..., 0] * 0.75
            Image.fromarray(np.clip(view, 0, 255).astype(np.uint8)).save(Path(o.pictures) / f'mask-{key}.png')
    if not o.check:
        (folder / 'manifest.json').write_text(json.dumps(manifest, indent=1))
        print(json.dumps(manifest, indent=1))
    else:
        print('frozen references match labels')


if __name__ == '__main__':
    main()
