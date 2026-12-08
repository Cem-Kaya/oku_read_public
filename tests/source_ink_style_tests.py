"""Actual Medium OCR and native raster on owner-supplied caption pixels, in RAM."""
from pathlib import Path
import json
import os
import statistics
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype/minimal_reading'))
import ocr_test as ipc

if not ipc.private_desktop():
    raise SystemExit(77)
exe, original, larger = map(Path, sys.argv[1:4])
cases = [('original', original, (0, 0, 483, 178), 1, set(range(5))),
         ('scale125', original, (0, 0, 483, 178), 1.25, set(range(5))),
         ('scale150', original, (0, 0, 483, 178), 1.5, set(range(5))),
         ('scale200', original, (0, 0, 483, 178), 2, set(range(5))),
         ('scale300', original, (0, 0, 483, 178), 3, {0, 3, 4}),
         ('larger_caption', larger, (18, 20, 795, 293), 1, {0, 1, 3, 4})]
passed = True
for name, image, rect, scale, required in cases:
    env = dict(os.environ, OKUREAD_TEST_CAPTION_SCALE=str(scale))
    done = subprocess.run([str(exe), '--private-render', str(image), *map(str, rect),
                           'CAN', 'JUST', 'STAND', 'THERE', 'AND'], capture_output=True,
                          creationflags=0x08000000, timeout=80, env=env)
    rows = [json.loads(s) for s in done.stdout.decode('utf-8-sig').splitlines() if s.startswith('{')]
    case_passed = done.returncode == 0
    for curved in [True, False]:
        selected = [r for r in rows if r.get('curved_enabled') == curved]
        tokens = [r for r in selected if r['event'] == 'offline_expected_token']
        # The existing larger/curved cases can independently refuse other visual
        # geometry; every recognized caption word must still remain readable.
        readable = len(tokens) == 5 and all(r['recognized'] and r['readable'] and r['positioned'] for r in tokens)
        boxes = {r['index']: r for r in selected if r['event'] == 'offline_drawn_expected_box'}
        styles = {r['index']: r for r in selected if r['event'] == 'offline_expected_ink_style'}
        drawn = required <= boxes.keys() and required <= styles.keys()
        def style_white(s):
            if s['opaque_pixels'] <= 0:
                return False
            if s.get('has_outline'):
                fg = s['source_foreground']
                out = s.get('source_outline', 0)
                fg_ok = min((fg >> 16) & 255, (fg >> 8) & 255, fg & 255) >= 200
                out_ok = max((out >> 16) & 255, (out >> 8) & 255, out & 255) <= 80
                return fg_ok and out_ok and s['bright_pixels'] >= .55 * s['opaque_pixels'] and s['dark_pixels'] == 0
            return s['bright_pixels'] >= .9 * s['opaque_pixels'] and s['dark_pixels'] == 0
        style_failures = sorted(i for i in required & styles.keys() if not style_white(styles[i]))
        cohesive = None if not drawn else not style_failures
        height_ratio = 0
        if 4 in boxes:
            neighbours = [b['height'] for i, b in boxes.items() if i != 4]
            if neighbours:
                height_ratio = boxes[4]['height'] / statistics.median(neighbours)
        sized = .75 <= height_ratio <= 1.3
        mode_passed = bool(readable and drawn and cohesive and sized)
        case_passed &= mode_passed
        print(json.dumps(dict(event='caption_style_render', case=name, curved=curved,
                              passed=mode_passed, all_readable=readable, required_drawn=drawn,
                              actual_pixels_white=cohesive, style_failures=style_failures,
                              final_word_height_ratio=height_ratio,
                              capture_used=False, images_saved=False, recognized_text_saved=False)), flush=True)
    passed &= case_passed
print(json.dumps(dict(event='caption_style_render_gate', passed=bool(passed), cases=len(cases),
                      native_raster=True, models='shipping defaults', private_desktop=True)), flush=True)
raise SystemExit(0 if passed else 1)
