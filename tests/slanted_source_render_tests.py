"""Actual Medium OCR and native pixels on supplied slanted labels, RAM only."""
from pathlib import Path
import json
import math
import os
import subprocess
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype/minimal_reading'))
import ocr_test as ipc

if not ipc.private_desktop():
    raise SystemExit(77)

exe, thumbnail, page, baseline_exe = map(Path, sys.argv[1:5])
# Independently assigned source intervals, not derived from the fitter.
sources = [
    (thumbnail, (0, 0, 889, 612), [(90, 330, 294, 410), (380, 330, 540, 410), (620, 330, 850, 410)]),
    (page, (0, 0, 2000, 1144), [(752, 548, 927, 615), (986, 548, 1122, 615), (1178, 548, 1360, 615)]),
    (page, (748, 308, 619, 345), [(752, 548, 927, 615), (986, 548, 1122, 615), (1178, 548, 1360, 615)]),
]

passed = True
cases = 0
for scene, (image, crop, regions) in enumerate(sources):
    rgb = np.asarray(Image.open(image).convert('RGB'))
    truth = []
    for left, top, right, bottom in regions:
        part = rgb[top:bottom, left:right].astype(int)
        mask = (part[:, :, 0] >= 210) & (part[:, :, 1] >= 180) & (part[:, :, 2] < 155)
        ys, xs = np.nonzero(mask)
        assert len(xs) > 40
        truth.append((int(xs.min()) + left - crop[0], int(ys.min()) + top - crop[1],
                      int(xs.max()) + left + 1 - crop[0], int(ys.max()) + top + 1 - crop[1]))
    for scale in (.75, 1., 1.25, 1.5, 2.):
        env = dict(os.environ, OKUREAD_TEST_CAPTION_SCALE=str(scale), OKUREAD_TEST_VERIFIED_CACHE='0')
        control = subprocess.run([str(baseline_exe), '--private-render', str(image), *map(str, crop),
                                  'ANTALYA', 'ADANA', 'ADIYAMAN'], capture_output=True,
                                 creationflags=0x08000000, timeout=100, env=env)
        prior_rows = [json.loads(line) for line in control.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
        done = subprocess.run([str(exe), '--private-render', str(image), *map(str, crop),
                               'ANTALYA', 'ADANA', 'ADIYAMAN'], capture_output=True,
                              creationflags=0x08000000, timeout=100, env=env)
        rows = [json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
        for curved in (True, False):
            selected = [r for r in rows if r.get('curved_enabled') == curved]
            tokens = [r for r in selected if r['event'] == 'offline_expected_token']
            prior_tokens = {r['index']: r for r in prior_rows if r.get('curved_enabled') == curved and r['event'] == 'offline_expected_token'}
            # Both diagnostic generations emit these boxes only after real
            # native pixels exist. The older control predates raster_bounds.
            prior_pixels = {r['index'] for r in prior_rows if r.get('curved_enabled') == curved
                            and r['event'] == 'offline_drawn_expected_box' and r['drawable']}
            styles = {r['index']: r for r in selected if r['event'] == 'offline_expected_ink_style'}
            fits = {r['index']: r for r in selected if r['event'] == 'offline_expected_ink_fit'}
            boxes = {r['index']: r for r in selected if r['event'] == 'offline_native_expected_box'}
            readable = len(tokens) == 3 and all(r['recognized'] and r['readable'] and r['positioned'] for r in tokens)
            drawn = len(styles) == 3 and all(r['drawable'] for r in tokens)
            correct_colour = correct_bounds = correct_slant = True
            new_recognition_loss = new_drawing_loss = new_positioned_loss = 0
            actual_pixels = {r['index'] for r in selected if r['event'] == 'offline_drawn_expected_box' and r['drawable']}
            new_rendered_loss = len(prior_pixels - actual_pixels)
            for token in tokens:
                prior = prior_tokens[token['index']]
                new_recognition_loss += bool(prior['readable'] and not token['readable'])
                new_drawing_loss += bool(prior['drawable'] and not token['drawable'])
                new_positioned_loss += bool(prior['positioned'] and not token['positioned'])
            worst_error = 0.
            for index, style in styles.items():
                fg = [(style['source_foreground'] >> shift) & 255 for shift in (16, 8, 0)]
                correct_colour &= style['opaque_pixels'] > 20 and fg[0] >= 210 and fg[1] >= 180 and fg[2] < 155
                correct_colour &= all(abs(a - b) <= 2 for a, b in zip(fg, style['rendered_rgb']))
                x, y, w, h = style['raster_bounds']
                expected = [v * scale for v in truth[index]]
                box = boxes[index]
                fitted = (box['x'], box['y'], box['x']+box['width'], box['y']+box['height'])
                error = max(abs(a - b) for a, b in zip(fitted, expected))
                worst_error = max(worst_error, error)
                # Native font aspect is preserved; condensed source lettering
                # need not have the same glyph height as Segoe UI. Check the
                # measured source frame, actual span/centre and nonzero ink.
                ew, eh = expected[2]-expected[0], expected[3]-expected[1]
                correct_bounds &= w >= .85*ew and .45*eh <= h <= 1.2*eh
                correct_bounds &= abs((x+w*.5)-(expected[0]+expected[2])*.5) <= 3*scale+2
                correct_bounds &= abs((y+h*.5)-(expected[1]+expected[3])*.5) <= 3*scale+2
                correct_bounds &= error <= 4 * scale + 2
                q = fits[index]['word']
                angle = math.degrees(math.atan2(q[3]-q[1], q[2]-q[0]))
                if scale == 1. and scene in (0, 1):
                    correct_slant &= -6 <= angle <= -1  # Independent original source baseline.
            # Original supplied images are strict all-word reproductions.
            # Scaled/cropped stress cases compare against the frozen worker:
            # existing recognition/geometry refusals remain visible in counts.
            strict = scale == 1. and scene in (0, 1)
            okay = bool(control.returncode == 0 and done.returncode == 0 and len(tokens) == len(prior_tokens) == 3
                        and not new_recognition_loss and not new_drawing_loss and not new_positioned_loss and not new_rendered_loss
                        and (not strict or (readable and drawn)) and correct_colour and correct_slant
                        and (not strict or correct_bounds))
            passed &= okay
            cases += 1
            print(json.dumps(dict(event='slanted_source_render', scene=scene, scale=scale, curved=curved,
                                  passed=okay, all_readable=readable, all_drawn=drawn,
                                  actual_pixels_correct_colour=correct_colour, actual_pixel_bounds=correct_bounds,
                                  slant_checked=strict, slant_preserved=correct_slant if strict else None,
                                  worst_box_error=worst_error,
                                  strict_original=strict, new_recognition_loss=new_recognition_loss, new_drawing_loss=new_drawing_loss,
                                  actual_raster_compared=True, new_rendered_loss=new_rendered_loss,
                                  baseline_rendered=len(prior_pixels), actual_rendered=len(actual_pixels),
                                  new_positioned_loss=new_positioned_loss,
                                  baseline_readable=sum(t['readable'] for t in prior_tokens.values()), baseline_drawable=sum(t['drawable'] for t in prior_tokens.values()),
                                  readable_targets=sum(t['readable'] for t in tokens), drawn_targets=len(styles),
                                  capture_used=False, images_saved=False, recognized_text_saved=False)), flush=True)
            if not okay:
                for r in selected:
                    if r['event'] in ('offline_expected_token', 'offline_expected_ink_fit', 'offline_expected_ink_style'):
                        print(json.dumps(r), flush=True)
print(json.dumps(dict(event='slanted_source_render_gate', passed=bool(passed), cases=cases,
                      native_raster=True, models='shipping defaults', private_desktop=True)), flush=True)
raise SystemExit(0 if passed else 1)
