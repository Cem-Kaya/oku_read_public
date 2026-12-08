"""Supplied heading across three detector tiles; pixels and OCR stay in RAM."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype/minimal_reading'))
import ocr_test as ipc

if not ipc.private_desktop():
    raise SystemExit(77)
diagnostic, image = map(Path, sys.argv[1:3])
if not image.is_file():
    raise SystemExit(77)
assert hashlib.sha256(image.read_bytes()).hexdigest() == '13db266486ea3b1d760b0c639c25b308f145a0d7bbfef1355a06cf85eabd4135'
cascade="--cascade" in sys.argv
passed = True
for offset in (0, 960):
    env = dict(os.environ, OKUREAD_TEST_CAPTION_SCALE='1',
               OKUREAD_TEST_FILE_AUGMENT=f'3840,2160,{offset},0,0,0,1,0')
    for key in ['OKUREAD_TEST_ATLAS_OFF','OKUREAD_TEST_RECOGNIZER_OFF']:env.pop(key,None)
    if not cascade:env.update(OKUREAD_TEST_ATLAS_OFF='1',OKUREAD_TEST_RECOGNIZER_OFF='1')
    done = subprocess.run([str(diagnostic), '--private-render', str(image), '0', '0', '1432', '1438',
                           'Structure', 'Interpretation', 'Tensor', 'Programs', 'First'],
                          env=env, capture_output=True, timeout=45, creationflags=0x08000000)
    rows = [json.loads(x) for x in done.stdout.decode('utf-8-sig').splitlines() if x.startswith('{')]
    for curved in (True, False):
        selected = [r for r in rows if r.get('curved_enabled') == curved]
        tokens = [r for r in selected if r['event'] == 'offline_expected_token']
        painted = {r['index'] for r in selected if r['event'] == 'offline_expected_ink_style'
                   and r['opaque_pixels'] > 0}
        # Recover the clipped word and retain precise drawing for its neighbour.
        # An approximate fallback alone must not satisfy this regression.
        okay = (done.returncode == 0 and not done.stderr and len(tokens) == 5 and
                all(r['recognized'] and r['readable'] and r['drawable'] and r['positioned'] for r in tokens)
                and painted == set(range(5)))
        if cascade:
            styles=[row for row in selected if row['event']=='offline_expected_ink_style' and row['opaque_pixels']>0]
            reading=next(row for row in selected if row['event']=='offline_native_reading')
            okay=done.returncode==0 and not done.stderr and len(tokens)==5 and painted==set(range(5))
            okay &= all(row['recognized'] and row['readable'] and row['positioned'] for row in tokens)
            okay &= reading['native_readable_matched_tokens']>=5
            for token in tokens:
                if not token['drawable']:
                    own=[row for row in styles if row['index']==token['index']]
                    okay &= bool(own) and all(row['approximate'] for row in own)
            for row in styles:
                x,y,w,h=row['raster_bounds'];okay &= x>=0 and y>=0 and w>0 and h>0 and x+w<=3840 and y+h<=2160
        if not okay:
            for row in selected:
                if row['event'] in ['offline_expected_token','offline_expected_ink_style','offline_expected_ink_fit','offline_native_reading','offline_file_ocr']:
                    print(json.dumps(row),flush=True)
        passed &= okay
        print(json.dumps(dict(event='structure_seam_render', offset=offset, curved=curved,
                              passed=bool(okay), expected_tokens=5, precise_render_required=not cascade,
                              capture_used=False, images_saved=False, recognized_text_saved=False)), flush=True)
print(json.dumps(dict(event='structure_seam_gate', passed=bool(passed), placements=2, modes=2,
                      native_raster=True, models='shipping cascades' if cascade else 'Medium fallback', private_desktop=True)), flush=True)
raise SystemExit(0 if passed else 1)
