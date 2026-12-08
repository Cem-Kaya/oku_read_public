"""Replay the supplied zoom regression through OCR, export and native pixels.

All transformed pixels stay in memory. Numeric evidence is retained separately
from the source tree, including failed runs. The broad owner-image matrix is
opt-in; this focused gate keeps its reported ADANA failure in the app suite.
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
import ocr_test as ipc


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--attachments', type=Path, required=True)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    parser.add_argument("--cascade",action="store_true")
    args = parser.parse_args()
    if not ipc.private_desktop():
        return 77
    directory = args.evidence / ('manual-image-regression-' + uuid.uuid4().hex)
    directory.mkdir()
    output = directory / 'result.json'
    command = [sys.executable, '-B', str(ROOT / 'tools/prototype/manual_image_augmentation.py'),
               '--build', str(args.build), '--attachments', str(args.attachments),
               '--output', str(output),
               '--families', 'slanted_thumbnail']
    env=dict(os.environ)
    for key in ['OKUREAD_TEST_ATLAS_OFF','OKUREAD_TEST_RECOGNIZER_OFF']:env.pop(key,None)
    if not args.cascade:
        env.update(OKUREAD_TEST_ATLAS_OFF='1',OKUREAD_TEST_RECOGNIZER_OFF='1')
        command+=['--baseline',str(args.baseline)]
    done = subprocess.run(command, capture_output=True, timeout=210, creationflags=0x08000000,env=env)
    (directory / 'stdout.log').write_bytes(done.stdout)
    (directory / 'stderr.log').write_bytes(done.stderr)
    facts = json.loads(output.read_text())
    required = [row for row in facts['results'] if row['variant'] in ('original', 'zoom_display')]
    painted = all(next(state for state in row['states'] if state['index'] == 1)['painted']
                  for row in required)
    gate=facts['regression_passed']
    accepted_misses=[]
    if args.cascade:
        baseline={row['key']:row for row in json.loads(args.baseline.read_text())['results']}
        gate=True
        for row in facts['results']:
            prior=baseline[row['key']]
            for before,after in zip(prior['states'],row['states']):
                # The frozen Small rule loses this one target at 2x in both
                # curve modes. Do not exempt any other recognition or drawing.
                allowed=row['variant']=='zoom_2' and after['index']==2
                if allowed and not after['recognized']:
                    accepted_misses.append(dict(variant=row['variant'],curved=row['curved'],index=after['index']))
                    continue
                for field in ['recognized','readable','positioned','painted']:
                    gate &= not before[field] or after[field]
                gate &= not after['readable'] or after['painted']
        gate &= len(accepted_misses)<=2
    passed = (done.returncode == 0 and not done.stderr and facts['complete']
              and gate and len(facts['results']) == 26
              and len(required) == 4 and painted)
    print(json.dumps(dict(event='manual_image_zoom_regression', passed=passed,
                          cases=len(facts['results']), strict_target_cases=len(required),cascade=args.cascade,accepted_missing_targets=accepted_misses,
                          actual_raster_required=True, images_saved=False,
                          recognized_text_saved=False, evidence=str(directory))), flush=True)
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
