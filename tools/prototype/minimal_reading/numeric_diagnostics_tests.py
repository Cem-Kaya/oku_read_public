"""Generated negative controls for text-free child diagnostics; no windows."""
import io
import json
import subprocess
import sys
from contextlib import redirect_stdout
from ocr_test import FAILURE_FIELDS, NumericFailures, numeric_failure


def main():
    record = dict(event='native_reading_failure', **{key: index + 1 for index, key in enumerate(FAILURE_FIELDS)})
    encoded = json.dumps(record).encode() + b'\n'
    assert numeric_failure(encoded) == {key: record[key] for key in FAILURE_FIELDS}
    negatives = [b'Generated sensitive source string\n', b'{}', b'null', b'[]', b'{broken']
    for key in FAILURE_FIELDS:
        for invalid in (True, -1, 0x100000000, 'Generated source string'):
            wrong = dict(record)
            wrong[key] = invalid
            negatives.append(json.dumps(wrong).encode())
    extra = dict(record, recognized_text='Generated source string')
    negatives.append(json.dumps(extra).encode())
    assert all(numeric_failure(blob) is None for blob in negatives)
    pipe = io.BytesIO(b'X' * 9000 + b'\n' + b''.join(blob + b'\n' for blob in negatives) + encoded * 40)
    collector = NumericFailures(pipe)
    result = io.StringIO()
    with redirect_stdout(result):
        collector.emit('window', finished=True)
        collector.emit('window', finished=True)
    output = result.getvalue()
    observations = [json.loads(line) for line in output.splitlines()]
    assert len(observations) == 16 and 'Generated source string' not in output and 'XXXX' not in output
    assert all(item == dict(event='one_window_native_failure', role='window', **numeric_failure(encoded)) for item in observations)
    if len(sys.argv) > 1:
        child = subprocess.Popen([sys.argv[1], '--invalid-generated-diagnostic-argument'],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=0x08000000)
        errors = NumericFailures(child.stderr)
        child.wait(timeout=5)
        actual = io.StringIO()
        with redirect_stdout(actual):
            errors.emit('window', finished=True)
        events = [json.loads(line) for line in actual.getvalue().splitlines()]
        assert child.returncode == 1 and len(events) == 1 and events[0]['stage'] == 1
        assert set(events[0]) == {'event', 'role', *FAILURE_FIELDS}
    print(json.dumps(dict(event='numeric_failure_privacy', passed=True, negative_controls=len(negatives), retained_records=16, windows_created=False)))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
