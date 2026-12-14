"""Protocol, ordering and aggregation tests. No native processes or GPU needed."""
import io
import struct
from types import SimpleNamespace
import unittest

from ocr_paired import exchange, gpu_sample, order, paired_stats, split_frames


class PairedMeasurements(unittest.TestCase):
    def test_first_worker_balances_each_input_with_even_and_odd_suite_sizes(self):
        for width in (1, 4, 5):
            for reverse in (True, False):
                for i in range(width):
                    first = [order(r, i, reverse)[0] for r in range(6)]
                    self.assertEqual(first.count('reference'), 3)
                    self.assertEqual(first, first[:2] * 3)
                    self.assertEqual(order(0, i, reverse), order(0, i + 1, reverse)[::-1])

    def test_ratio_uses_each_pair_before_aggregation(self):
        # The ratio of the pooled medians is 10. Each frame must get one vote.
        result = paired_stats([
            dict(first='reference', reference=[10, 10, 500], candidate=[5, 5, 50]),
            dict(first='candidate', reference=[100, 100, 100], candidate=[100, 100, 100]),
            dict(first='reference', reference=[100, 100, 100], candidate=[10, 10, 10]),
        ])
        self.assertEqual(result['speedup'], dict(count=3, wins=2, median=2, p10=1, p90=10))
        self.assertEqual(result['first']['candidate']['median'], 1)
        self.assertEqual(result['first']['reference']['median'], 6)
        self.assertEqual(result['latency']['reference']['samples'], 9)
        with self.assertRaises(ValueError):
            paired_stats([])
        with self.assertRaises(ValueError):
            paired_stats([dict(first='candidate', reference=[2], candidate=[0])])

    def test_frame_boundaries_and_total_length(self):
        frames = [struct.pack('<II', 1, 1) + bytes(4), struct.pack('<II', 2, 3) + bytes(24)]
        request = struct.pack('<4sI', b'ORA1', 2) + b''.join(frames)
        self.assertEqual(list(split_frames(request, 2)), frames)
        for damaged in (request[:-1], request + b'x'):
            with self.assertRaises(ValueError):
                list(split_frames(damaged, 2))

    def test_exchange_checks_mode_count_and_document_framing(self):
        request = struct.pack('<4sI', b'ORA1', 1)
        header = b'ORS2' + request[4:] + b'a' * 256 + b'\x02' * 4 + struct.pack('<IQ', 2, 10)
        for output in (header[:-1], b'FAIL' + header[4:], header[:264] + bytes(16)):
            with self.assertRaises(ValueError):
                exchange(SimpleNamespace(stdin=io.BytesIO(), stdout=io.BytesIO(output)), request)
        doc = struct.pack('<7I', 0, 1, 0, 1, 1, 0, 1) + b'x\x00'
        worker = SimpleNamespace(stdin=io.BytesIO(), stdout=io.BytesIO(header + doc))
        self.assertEqual(exchange(worker, request), header)
        self.assertEqual(exchange(worker, b'frame', index=0), doc)
        self.assertEqual(worker.stdin.getvalue(), request + b'frame')
        for bad in (doc[:4], doc[:-1], b'\x01' + doc[1:], doc[:24] + struct.pack('<I', 524289)):
            with self.assertRaises(ValueError):
                exchange(SimpleNamespace(stdin=io.BytesIO(), stdout=io.BytesIO(bad)), b'frame', index=0)

    def test_device_samples_enforce_valid_ranges(self):
        self.assertEqual(gpu_sample('stamp, bus, 87, 2490, 9700, 24564')['busy_percent'], 87)
        for invalid in ('stamp, bus, 110, 2490, 0, 200', 'stamp, bus, 10, 2490, 300, 200', 'no device'):
            with self.assertRaises(ValueError):
                gpu_sample(invalid)
