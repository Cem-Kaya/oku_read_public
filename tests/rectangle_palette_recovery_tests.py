"""Actual source pixels through the vetoed-rectangle host confirmation path."""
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
    parser.add_argument('--evidence', type=Path, required=True)
    parser.add_argument("--cascade",action="store_true")
    args = parser.parse_args()
    if not ipc.private_desktop():
        return 77
    directory = args.evidence / ('rectangle-palette-' + uuid.uuid4().hex)
    directory.mkdir()
    image = Path('C:/Users/cemka/.t3/userdata/attachments/8fc8d0fa-2525-4b67-a860-e6912a12b0be-cebd8cab-918e-4900-89f9-108f5bedb8cf.png')
    from PIL import Image
    with Image.open(image) as im:
        width, height = im.size
    command = [str(args.build / 'oku_read_image_diagnostic.exe'), '--private-render', str(image),
               '0', '0', str(width), str(height), 'CAN', 'JUST', 'STAND', 'THERE', 'AND']
    if args.cascade:command.append("CANJUST")
    # Shift the FP16 Medium-only fixture onto a crop that still reaches
    # both injected refusals. Keep the cascade control's original placement.
    x = 80 if args.cascade else 82
    readings = None
    facts = []
    for mode in ('control', 'measurement', 'fit'):
        env = dict(os.environ, OKUREAD_TEST_VERIFIED_CACHE='0', OKUREAD_TEST_CAPTION_SCALE='1',
                   OKUREAD_TEST_NO_OUTLINE_PALETTE='1',
                   OKUREAD_TEST_STRICT_EXPORT='1',
                   OKUREAD_TEST_FILE_AUGMENT=f'{width+160},{height+160},{x},80,0,0,1,-3')
        for key in ['OKUREAD_TEST_ATLAS_OFF','OKUREAD_TEST_RECOGNIZER_OFF']:env.pop(key,None)
        if not args.cascade:env.update(OKUREAD_TEST_ATLAS_OFF='1',OKUREAD_TEST_RECOGNIZER_OFF='1')
        for key in ('OKUREAD_TEST_PALETTE_MEASUREMENT_REFUSAL' , 'OKUREAD_TEST_PALETTE_FIT_REFUSAL'):
            env.pop(key, None)
        if mode != 'control':
            env['OKUREAD_TEST_PALETTE_' + mode.upper() + '_REFUSAL'] = '1'
        done = subprocess.run(command, capture_output=True, timeout=45, env=env, creationflags=0x08000000)
        (directory / (mode + '-stdout.log')).write_bytes(done.stdout)
        (directory / (mode + '-stderr.log')).write_bytes(done.stderr)
        assert done.returncode == 0
        rows = [json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
        digest = {row['curved_enabled']: row['sha256'] for row in rows if row['event'] == 'offline_reading_digest'}
        if readings is None:
            readings = digest
        assert digest == readings, 'Palette failure changed recognized reading data.'
        active = [row for row in rows if row.get('curved_enabled') is True]
        tokens={row['index']:row for row in active if row['event']=='offline_expected_token'}
        target=0
        if args.cascade:
            separate=tokens[0]['recognized'] and tokens[1]['recognized']
            assert separate or tokens[5]['recognized']
            target=0 if separate else 5
        token=tokens[target]
        fit = next(row for row in active if row['event'] == 'offline_expected_ink_fit' and row['index'] == target)
        styles = [row for row in active if row['event'] == 'offline_expected_ink_style' and row['index'] == target]
        assert token['readable'] and fit['fitted'] == 1 and fit['propagation_complete'] == 1
        if mode == 'control':
            assert not done.stderr and token['drawable'] and fit['geometry_valid'] and styles
            assert all(min(row['rendered_rgb']) >= 230 for row in styles), 'Recovered caption used inverted label colour.'
        else:
            injected = [json.loads(line) for line in done.stderr.decode().splitlines()]
            assert len(injected) == 2 and all(row['event'] == 'private_palette_refusal' for row in injected)
            refused=sum(row['measurements' if mode == 'measurement' else 'fits'] for row in injected)
            if refused:
                assert not token['drawable'] and not fit['geometry_valid'] and not styles, 'Failed own-pixel confirmation promoted the retained inverted fit.'
            else:
                assert args.cascade and target==5 and token['drawable'] and fit['geometry_valid'] and styles
                assert all(min(row['rendered_rgb'])>=230 for row in styles)
        facts.append(dict(mode=mode, readable=True, complete_fit_retained=True,
                          drawable=token['drawable'], reading_digest=digest))
    # Default product behavior draws an approximate complete word even when
    # precise own-pixel confirmation is deliberately refused. The strict arm
    # above still proves no rejected fit acquired source-geometry authority.
    for mode in ('measurement', 'fit'):
        env.pop('OKUREAD_TEST_STRICT_EXPORT', None)
        for key in ('OKUREAD_TEST_PALETTE_MEASUREMENT_REFUSAL', 'OKUREAD_TEST_PALETTE_FIT_REFUSAL'):
            env.pop(key, None)
        env['OKUREAD_TEST_PALETTE_' + mode.upper() + '_REFUSAL'] = '1'
        done = subprocess.run(command, capture_output=True, timeout=45, env=env, creationflags=0x08000000)
        (directory / (mode + '-approximate-stdout.log')).write_bytes(done.stdout)
        (directory / (mode + '-approximate-stderr.log')).write_bytes(done.stderr)
        assert done.returncode == 0
        rows = [json.loads(line) for line in done.stdout.decode('utf-8-sig').splitlines() if line.startswith('{')]
        assert {row['curved_enabled']: row['sha256'] for row in rows if row['event'] == 'offline_reading_digest'} == readings
        active = [row for row in rows if row.get('curved_enabled') is True]
        tokens={row['index']:row for row in active if row['event']=='offline_expected_token'}
        target=0
        if args.cascade:
            separate=tokens[0]['recognized'] and tokens[1]['recognized']
            assert separate or tokens[5]['recognized']
            target=0 if separate else 5
        token=tokens[target]
        styles = [row for row in active if row['event'] == 'offline_expected_ink_style' and row['index'] == target]
        assert token['readable'] and styles
        if token['drawable']:
            assert args.cascade and target==5 and all(not row['approximate'] and min(row['rendered_rgb'])>=230 for row in styles)
        else:
            assert all(row['approximate'] and min(row['rendered_rgb']) >= 230 for row in styles)
        facts.append(dict(mode=mode + '_approximate', readable=True, precise_drawable=token['drawable'], visible=True))
    (directory / 'result.json').write_text(json.dumps(dict(passed=True, arms=facts, images_saved=False,
                                                        recognized_text_saved=False), indent=2))
    print(json.dumps(dict(event='rectangle_palette_recovery', passed=True, arms=5,cascade=args.cascade,prefix_coalesced=target==5,
                          reading_unchanged=True, capture_used=False, evidence=str(directory))))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
