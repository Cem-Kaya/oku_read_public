"""Real model preload over the production private-file worker, never OS capture."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import queue
import struct
import sys
import threading
import time
import uuid
import subprocess as sp

sys.path.insert(0, str(Path(__file__).parent / 'minimal_reading'))
import ocr_test as ipc
from diagnose_worker import comparable_snapshot_payload


def run(directory):
    # Admission precedes image generation, worker startup, CUDA and any HWND.
    if not ipc.private_desktop():
        return 77
    from PIL import Image, ImageDraw, ImageFont
    root = Path(r'Z:\Projects\OkuRead\local-work-data\build\preload-fixtures') / uuid.uuid4().hex
    root.mkdir(parents=True)
    image = root / 'generated.png'
    pixels = Image.new('RGB', (640, 160), 'white')
    ImageDraw.Draw(pixels).text((25, 45), 'Please try to read this', fill='black',
                               font=ImageFont.truetype(r'C:\Windows\Fonts\segoeui.ttf', 40))
    pixels.save(image)
    job = ipc.Job()
    children = []
    starts = time.monotonic()
    checks = {}

    class Client:
        def __init__(self, keep=True, budget=1536, over_budget=False):
            env = os.environ.copy()
            env.pop('OKUREAD_TEST_PRELOAD_OVER_BUDGET', None)
            if over_budget:
                env['OKUREAD_TEST_PRELOAD_OVER_BUDGET'] = '1'
            self.child = job.start([str(directory / 'oku_read_worker.exe'), '--private-image-file', str(image)],
                                   stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0, env=env)
            children.append(self.child)
            self.queue = queue.Queue(maxsize=128)
            def reader():
                def exact(n):
                    data = b''
                    while len(data) < n:
                        chunk = self.child.stdout.read(n - len(data))
                        if not chunk:
                            raise EOFError()
                        data += chunk
                    return data
                try:
                    while True:
                        magic, size, kind = struct.unpack('<III', exact(12))
                        assert magic == ipc.MAGIC and size <= ipc.LIMIT and kind in range(101, 108)
                        self.queue.put((kind, exact(size)))
                except (OSError, EOFError, AssertionError):
                    self.queue.put(None)
            threading.Thread(target=reader, daemon=True).start()
            self.wait(101, (0, 0))
            self.send(4, (0, 0), (budget << 8) | int(keep))

        def send(self, kind, token=(0, 0), parameter=0):
            self.child.stdin.write(ipc.packet(kind, struct.pack('<QQQI', *token, 0, parameter)))
            self.child.stdin.flush()

        def wait(self, wanted, token, timeout=15):
            end = time.monotonic() + timeout
            while True:
                item = self.queue.get(timeout=max(.001, end - time.monotonic()))
                assert item is not None, 'Worker channel ended'
                kind, payload = item
                assert len(payload) >= 16
                actual = struct.unpack_from('<QQ', payload)
                if kind == 102:
                    assert actual in (token, (0, 0)) and ipc.message_valid(payload, payload[:16])
                else:
                    assert actual == token, 'Worker authority changed'
                if kind == wanted:
                    return payload
                assert kind == 102, 'Unexpected worker event'
                assert time.monotonic() < end, 'Worker deadline expired'

        def read(self, request):
            token = (11, request)
            self.send(1, token, 1)
            timing = self.wait(107, token)
            assert len(timing) == 16 + 19 * 8 + 3 * 4
            phases = struct.unpack_from('<19d', timing, 16)
            result = self.wait(103, token)
            assert struct.unpack_from('<I', result, 16)[0] == 1
            assert struct.unpack_from('<I', result, 36)[0] >= 5
            return hashlib.sha256(comparable_snapshot_payload(result)).hexdigest(), phases[1]

        def close(self, quit=True):
            if quit:
                self.send(5)
            self.child.stdin.close()
            self.child.wait(timeout=4)
            assert self.child.returncode == 0

    try:
        # A separate lazy process is the unchanged-inference positive control.
        lazy = Client()
        expected, cold_model_ms = lazy.read(1)
        lazy.close()
        assert cold_model_ms > 20
        checks['lazy_model_ms'] = cold_model_ms

        ready = Client()
        ready.send(6, (11, 2))
        ready.wait(106, (11, 2))
        digest, warm_model_ms = ready.read(3)
        assert digest == expected and warm_model_ms < 20
        digest2, second_model_ms = ready.read(4)
        assert digest2 == expected and second_model_ms < 20
        ready.close()
        checks.update(preloaded_read_model_ms=warm_model_ms, second_model_ms=second_model_ms,
                      same_ocr_after_preload=True)

        # Residency disabled must refuse preload; an explicit read still works.
        off = Client(keep=False)
        off.send(6, (11, 5))
        off.wait(104, (11, 5))
        assert off.read(6)[0] == expected
        off.close()
        checks['disabled_preload_refused'] = True

        # The minimum supported cap now fits the selected models.
        small = Client(budget=512)
        small.send(6, (11, 7))
        small.wait(106, (11, 7))
        assert small.read(13)[1] < 20
        small.close()
        checks['minimum_budget_preloaded'] = True

        # Supply an over-cap observation to the private worker's actual
        # admission comparison, independently of allocator granularity.
        over_budget = Client(over_budget=True)
        over_budget.send(6, (11, 14))
        over_budget.wait(104, (11, 14))
        assert over_budget.child.poll() is None
        assert over_budget.read(15)[0] == expected
        over_budget.close()
        checks['budget_refusal'] = True

        # Cancel in actual model setup, then successfully preload and read on
        # that same worker. The status is emitted before Pipeline construction.
        cancelled = Client()
        cancelled.send(6, (11, 8))
        cancelled.wait(102, (11, 8))
        cancelled.send(2, (11, 8))
        cancelled.wait(105, (11, 8))
        assert cancelled.child.poll() is None
        cancelled.send(6, (11, 9))
        cancelled.wait(106, (11, 9))
        assert cancelled.read(10)[0] == expected
        cancelled.close()
        checks['cancel_reuse_exact'] = True

        quitting = Client()
        quitting.send(6, (11, 11))
        quitting.wait(102, (11, 11))
        quitting.close()
        checks['quit_during_setup'] = True

        eof = Client()
        eof.send(6, (11, 12))
        eof.wait(102, (11, 12))
        eof.close(quit=False)
        checks['eof_during_setup'] = True
        ipc.event('native_model_preload', passed=True, checks=checks,
                  elapsed_ms=round((time.monotonic() - starts) * 1000, 3),
                  generated_only=True, capture_used=False, images_saved=False,
                  recognized_text_saved=False, content_sha256=expected)
        return 0
    except (AssertionError, OSError, ValueError, sp.TimeoutExpired, queue.Empty):
        trace = sys.exc_info()[2]
        lines = []
        while trace:
            if Path(trace.tb_frame.f_code.co_filename).resolve() == Path(__file__).resolve():
                lines.append(trace.tb_lineno)
            trace = trace.tb_next
        ipc.event('native_model_preload', passed=False, failure_lines=lines, checks=checks,
                  generated_only=True, capture_used=False, recognized_text_saved=False)
        return 1
    finally:
        for child in children:
            ipc.stop(child)
        job.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--directory', type=Path, required=True)
    raise SystemExit(run(parser.parse_args().directory))
