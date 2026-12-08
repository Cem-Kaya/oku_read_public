"""Local supplied-file paragraph, order and real native UIA regressions.

The caption is an independent reference supplied by the owner. Images and
recognized text stay in memory; only numeric membership and gate results are
logged. The host must have selected a never-switched private desktop.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype'))
from benchmark_file_app import run as native_file_app
from minimal_reading import ocr_test as ipc

parser = argparse.ArgumentParser()
parser.add_argument('--directory', type=Path, required=True)
parser.add_argument('--attachments', type=Path, required=True)
parser.add_argument('--matrix', action='store_true')
args = parser.parse_args()
if not ipc.private_desktop():
    raise SystemExit(77)

specs = (
    ('meme', 'e6c28127-64ac-4101-9a4b-e4180a347464', '57050baafe10829f05ccb7264cdbd113946a62465b3e85738922e7b1076f5bfb', 630, 736, (60, 20, 550, 220)),
    ('page', '74850527-17c8-49d4-85f4-ad36b80c140b', 'ac770ebb14ad26704745dbe775bdfd0321b79ccad866c97b718fec1a3b1756ca', 2000, 1104, (735, 335, 1110, 490)),
    ('phrase', '80d8988d-2018-4f03-8aa4-7030c5436a78', 'eab688a16d7a9a3949615b931610633991ce6977e3a998ba33e0a852451f4867', 763, 340, (90, 45, 680, 310)),
)
images = [(spec, args.attachments / ('8fc8d0fa-2525-4b67-a860-e6912a12b0be-' + spec[1] + '.png')) for spec in specs]
if any(not image.is_file() for _, image in images):
    raise SystemExit(77)
references = ('Realizing', 'the', 'computer', 'asks', 'are', 'you', 'a', 'robot', 'cuz', 'maybe', 'hes', 'searching', 'for', 'his', 'family')
passed, checks = True, 0
for (case, _, digest, width, height, region), image in images:
    assert hashlib.sha256(image.read_bytes()).hexdigest() == digest
    variants = [(1, 0, 0, False), (1, 64, 0, True)]
    if case == 'phrase':
        # These placements reproduce the owner's fresh-read split. A crop
        # alone passes the former implementation, so it is insufficient.
        variants += [(.75, 0, 0, True), (.75, 0, 256, True), (.75, 192, 0, True),
                     (1.25, 648, 256, True), (1.5, 64, 256, True), (2, 64, 256, True), (2, 648, 0, True)]
    if args.matrix:
        variants += [(scale, shift, 0, True) for scale in (.75, 1.5, 2) for shift in (0, 192)]
    for variant, (scale, shift, vertical, canvas) in enumerate(variants):
        env = dict(os.environ)
        for key in ('OKUREAD_TEST_CAPTION_SCALE', 'OKUREAD_TEST_FILE_AUGMENT'):
            env.pop(key, None)
        if scale != 1:
            env['OKUREAD_TEST_CAPTION_SCALE'] = str(scale)
        if canvas:
            env['OKUREAD_TEST_FILE_AUGMENT'] = f'3840,2160,{shift},{vertical},0,0,1,0' if case == 'phrase' else f'5000,3000,{shift},{vertical},0,0,1,0'
        done = subprocess.run([str(args.directory / 'oku_read_image_diagnostic.exe'), '--private-render', str(image),
                               '0', '0', str(width), str(height), *references], env=env, capture_output=True, timeout=45,
                              creationflags=0x08000000)
        rows = [json.loads(line) for line in done.stdout.splitlines() if line.startswith(b'{')]
        for curved in (True, False):
            selected = [r for r in rows if r.get('curved_enabled') is curved]
            members = [r for r in selected if r['event'] == 'offline_reading_member'
                       and region[0] * scale + shift <= r['x'] < region[2] * scale + shift
                       and region[1] * scale + vertical <= r['y'] < region[3] * scale + vertical]
            # Retained pointer aliases must refer to a word spoken in the same group.
            spoken = [r for r in members if not r.get('silent', False)]
            aliases = [r for r in members if r.get('silent', False)]
            spoken_ids = {(r['group'], r['index']) for r in spoken}
            aliases_valid = all((r['group'], r['index']) in spoken_ids for r in members)
            members = spoken
            groups = {r['group'] for r in members}
            order = [r['index'] for r in selected if r['event'] == 'offline_reading_order' and r['group'] in groups]
            paragraph_words = sum(r.get('spoken_words', 0) for r in selected
                                  if r['event'] == 'offline_reading_group' and r['group'] in groups)
            aliases_hidden = all(not r.get('planned_draw', False) for r in aliases)
            whole_phrase = case != 'phrase' or paragraph_words == 15
            okay = (aliases_valid and aliases_hidden and whole_phrase
                    and done.returncode == 0 and not done.stderr and len(members) == 15
                    and sorted(r['index'] for r in members) == list(range(15))
                    and len(groups) == 1 and order == list(range(15)))
            passed &= okay
            checks += 1
            print(json.dumps(dict(event='supplied_reading_groups', case=case, variant=variant, curved=curved,
                                  passed=okay, matched_words=len(members), targets=len(groups), correct_order=order == list(range(15)),
                                  silent_aliases=len(aliases), planned_alias_draws=sum(r.get('planned_draw', False) for r in aliases),
                                  paragraph_words=paragraph_words,
                                  capture_used=False, recognized_text_saved=False)), flush=True)
            if not okay:
                for row in selected:
                    if row['event'] in ('offline_reading_member', 'offline_reading_order'):
                        print(json.dumps(row), flush=True)
                if curved:
                    for row in rows:
                        if row['event'] == 'offline_reading_word' and row['group'] in groups:
                            print(json.dumps(row), flush=True)

    # An independent process reads the actual production app's system Text
    # providers at every accepted source word point, including the 15 caption
    # words. It checks the literal paragraph Name, UIA/legacy names, order,
    # capture exclusion, retirement and two fresh publications.
    if not args.matrix:
        okay = native_file_app(args.directory.resolve(), image.resolve(), 2, 'calibrate', reading_caption=True) == 0
        passed &= okay
        checks += 1
        print(json.dumps(dict(event='supplied_caption_uia', case=case, passed=okay, real_native_app=True,
                              speech_verified=False, private_desktop=True)), flush=True)
print(json.dumps(dict(event='supplied_reading_group_gate', passed=passed, checks=checks, private_desktop=True,
                      images_saved=False, recognized_text_saved=False)), flush=True)
raise SystemExit(0 if passed else 1)
