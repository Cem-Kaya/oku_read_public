"""Compare the public Extra Models Off setting with a forced Medium-only control."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import uuid

import graph_replay_worker as api
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/prototype'))
import release_phase2_memory as memory
import release_phase3_retries as fixtures


def read(build, image, public_setting):
    api.B, api.IMAGE = build, image
    for key in ('OKUREAD_TEST_ATLAS_OFF', 'OKUREAD_TEST_RECOGNIZER_OFF'):
        if public_setting:
            os.environ.pop(key, None)
        else:
            os.environ[key] = '1'
    worker = api.Worker('disabled', cache=False)
    try:
        memory.state(worker, extra=not public_setting)
        token = worker.command(1)
        value = worker.receive(timeout=120)
        assert value and value[0] == 103 and value[1][:16] == token
        payload = api.comparable_snapshot_payload(value[1])
        assert len(payload) >= 24 and struct.unpack_from('<I', payload)[0] == 1
        worker.command(5)
        worker.p.wait(timeout=15)
        worker.close()
        loaded = [row for row in worker.rows if row.get('event') == 'model_memory'
                  and row.get('action') == 'loaded']
        assert len(loaded) == 1
        assert loaded[0]['medium_detector'] and loaded[0]['medium_recognizer']
        assert not loaded[0]['tiny_detector'] and not loaded[0]['small_recognizer']
        return payload
    finally:
        worker.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--directory', type=Path, required=True)
    args = parser.parse_args()
    if not api.ipc.private_desktop():
        return 77
    for key in list(os.environ):
        if key.startswith('OKUREAD_TEST_'):
            del os.environ[key]
    os.environ['OKUREAD_TEST_MODEL_MEMORY'] = '1'
    out = fixtures.R / 'evidence' / ('extra-off-parity-' + uuid.uuid4().hex)
    out.mkdir()
    fixtures.m.save(out / 'identity.json.gz', dict(
        control='Current worker, both optional accelerators individually disabled',
        worker_sha256=hashlib.sha256((args.directory / 'oku_read_worker.exe').read_bytes()).hexdigest(),
        input_fixtures=fixtures.fixtures()))
    rows = []
    for page in fixtures.m.PAGES:
        if page['group'] not in ('LEGACY', 'TUNE'):
            continue
        image = Path(page['path'])
        control = read(args.directory, image, public_setting=False)
        actual = read(args.directory, image, public_setting=True)
        row = dict(scene=page['scene'], group=page['group'],
                   control_sha256=hashlib.sha256(control).hexdigest(),
                   off_sha256=hashlib.sha256(actual).hexdigest(),
                   passed=actual == control)
        rows.append(row)
        print(json.dumps(dict(event='extra_off_main_parity', **row)), flush=True)
    fixtures.m.save(out / 'results.json.gz', dict(
        cells=rows, passed=all(row['passed'] for row in rows),
        recognized_text_saved=False, images_saved=False))
    assert len(rows) == 58
    assert all(row['passed'] for row in rows), [row['scene'] for row in rows if not row['passed']]
    print(json.dumps(dict(event='extra_off_main_complete', passed=True, pages=len(rows),
                          full_word_payload_equal=True, evidence=str(out))), flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
