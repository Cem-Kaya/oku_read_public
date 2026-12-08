"""One native transparent OCR document; memory-only worker/decoder/window IPC.

Default usage is private qualification. A real screen read and visible window
require --desktop-reserved. This is a test broker, not the product shell.
"""
from __future__ import annotations
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import math
import os
from pathlib import Path
import queue
import secrets
import struct
import subprocess as sp
import threading
import time
import sys
import refresh_broker

MAGIC = 0x3350524F
LIMIT = 4 * 1024 * 1024
ROOT = Path("Z:/Projects/OkuRead/local-work-data")
NO_WINDOW = 0x08000000


class Rejected(Exception):
    pass


def event(name, **fields):
    print(json.dumps({"event": name, **fields}), flush=True)


FAILURE_FIELDS = ('stage', 'source_line', 'source_word', 'block', 'check_line', 'win32_error', 'hresult')


def numeric_failure(blob):
    """Accept an exact numeric schema; never echo a child's arbitrary stderr."""
    try:
        item = json.loads(blob)
    except (ValueError, UnicodeError):
        return None
    if (not isinstance(item, dict) or set(item) != {'event', *FAILURE_FIELDS}
            or item.get('event') != 'native_reading_failure'
            or any(type(item[key]) is not int or not 0 <= item[key] <= 0xffffffff for key in FAILURE_FIELDS)):
        return None
    return {key: item[key] for key in FAILURE_FIELDS}


class NumericFailures:
    def __init__(self, pipe):
        self.pipe, self.records, self.lock = pipe, [], threading.Lock()
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()

    def read(self):
        # Drain even invalid/overlong stderr so a failed child cannot block on
        # its diagnostics. Retain only bounded validated numeric records.
        while True:
            line = self.pipe.readline(4097)
            if not line:
                break
            if len(line) > 4096 or not line.endswith(b'\n'):
                while line and not line.endswith(b'\n'):
                    line = self.pipe.readline(4097)
                continue
            item = numeric_failure(line)
            if item is not None:
                with self.lock:
                    if len(self.records) < 16:
                        self.records.append(item)

    def emit(self, role, finished=False):
        if finished:
            self.reader.join(timeout=2)
        with self.lock:
            records, self.records = self.records, []
        for item in records:
            event('one_window_native_failure', role=role, **item)


def private_desktop():
    user = c.WinDLL("user32", use_last_error=True)
    user.GetThreadDesktop.argtypes, user.GetThreadDesktop.restype = [w.DWORD], w.HANDLE
    user.GetUserObjectInformationW.argtypes = [w.HANDLE, c.c_int, c.c_void_p, w.DWORD, c.POINTER(w.DWORD)]
    kernel = c.WinDLL("kernel32", use_last_error=True)
    desktop = user.GetThreadDesktop(kernel.GetCurrentThreadId())
    name, size, receives = c.create_unicode_buffer(256), w.DWORD(), w.BOOL(True)
    return bool(user.GetUserObjectInformationW(desktop, 2, name, c.sizeof(name), c.byref(size))
                and name.value.startswith("OkuReadTest-")
                and user.GetUserObjectInformationW(desktop, 6, c.byref(receives), c.sizeof(receives), c.byref(size))
                and not receives.value)


class Job:
    def __init__(self):
        class Basic(c.Structure):
            _fields_ = [("process_time", c.c_int64), ("job_time", c.c_int64), ("flags", w.DWORD),
                        ("min_working", c.c_size_t), ("max_working", c.c_size_t), ("active", w.DWORD),
                        ("affinity", c.c_size_t), ("priority", w.DWORD), ("scheduling", w.DWORD)]
        class Extended(c.Structure):
            _fields_ = [("basic", Basic), ("io", c.c_uint64 * 6), ("process_limit", c.c_size_t),
                        ("job_limit", c.c_size_t), ("process_peak", c.c_size_t), ("job_peak", c.c_size_t)]
        self.kernel = c.WinDLL("kernel32", use_last_error=True)
        self.kernel.CreateJobObjectW.argtypes, self.kernel.CreateJobObjectW.restype = [c.c_void_p, w.LPCWSTR], w.HANDLE
        self.kernel.SetInformationJobObject.argtypes = [w.HANDLE, c.c_int, c.c_void_p, w.DWORD]
        self.kernel.AssignProcessToJobObject.argtypes = [w.HANDLE, w.HANDLE]
        self.kernel.CloseHandle.argtypes = [w.HANDLE]
        self.handle = self.kernel.CreateJobObjectW(None, None)
        limits = Extended()
        limits.basic.flags = 0x2000  # KILL_ON_JOB_CLOSE, independent of any UI loop.
        if not self.handle or not self.kernel.SetInformationJobObject(self.handle, 9, c.byref(limits), c.sizeof(limits)):
            self.close()
            raise Rejected()

    def start(self, command, **kwargs):
        kwargs.setdefault('stderr', sp.DEVNULL)
        process = sp.Popen(command, creationflags=NO_WINDOW, **kwargs)
        if not self.kernel.AssignProcessToJobObject(self.handle, int(process._handle)):
            process.kill()
            process.wait(timeout=3)
            raise Rejected()
        return process

    def close(self):
        if getattr(self, "handle", None):
            self.kernel.CloseHandle(self.handle)
            self.handle = None


def packet(kind, payload):
    return struct.pack("<III", MAGIC, len(payload), kind) + payload


def read_packets(pipe, messages):
    def exact(size):
        result = bytearray()
        while len(result) < size:
            chunk = pipe.read(size - len(result))
            if not chunk:
                raise Rejected()
            result.extend(chunk)
        return bytes(result)
    try:
        for _ in range(2048):
            magic, size, kind = struct.unpack("<III", exact(12))
            if magic != MAGIC or size > LIMIT or kind not in (101, 102, 103, 104, 105, 106):
                raise Rejected()
            messages.put((kind, exact(size)))
        messages.put(None)
    except (OSError, Rejected):
        messages.put(None)


def receive(messages, deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise Rejected()
    try:
        result = messages.get(timeout=remaining)
    except queue.Empty:
        raise Rejected() from None
    if result is None:
        raise Rejected()
    return result


def message_valid(data, token):
    return len(data) >= 20 and data[:16] == token and struct.unpack_from("<I", data, 16)[0] <= 8192 and len(data) == 20 + struct.unpack_from("<I", data, 16)[0]


def root_for(pid):
    user = c.WinDLL("user32", use_last_error=True)
    callback_type = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    user.EnumWindows.argtypes = [callback_type, w.LPARAM]
    user.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
    user.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
    user.IsWindowVisible.argtypes = [w.HWND]
    user.GetWindowLongPtrW.argtypes, user.GetWindowLongPtrW.restype = [w.HWND, c.c_int], c.c_ssize_t
    user.GetWindowTextLengthW.argtypes = [w.HWND]
    roots, extra, planes = [], [], []
    @callback_type
    def collect(hwnd, _):
        owner = w.DWORD()
        user.GetWindowThreadProcessId(hwnd, c.byref(owner))
        if owner.value == pid and user.IsWindowVisible(hwnd):
            name = c.create_unicode_buffer(128)
            user.GetClassNameW(hwnd, name, len(name))
            (roots if name.value == "OkuReadSingleReadingOverlay-v1" else planes if name.value == 'OkuReadSourceVisualPlane-v1' else extra).append(hwnd)
        return True
    user.EnumWindows(collect, 0)
    if len(roots) != 1 or extra:
        for hwnd in extra:
            name = c.create_unicode_buffer(128)
            user.GetClassNameW(hwnd, name, len(name))
            event("one_window_ocr_extra_root", class_name=name.value)
        raise Rejected()
    if planes:
        user.GetWindow.argtypes, user.GetWindow.restype = [w.HWND, w.UINT], w.HWND
        user.GetPropW.argtypes, user.GetPropW.restype = [w.HWND, w.LPCWSTR], w.HANDLE
        if len(planes) != 1 or user.GetWindow(planes[0], 4) != roots[0] or user.GetPropW(roots[0], 'OkuReadSingle.VisualPlane') != planes[0]:
            raise Rejected()
    return roots[0]


def stop(process):
    if process and process.poll() is None:
        process.kill()
        process.wait(timeout=3)


def native_text(blob, source_line):
    if not source_line:
        if len(blob) < 4:
            raise Rejected()
        count = struct.unpack_from('<I', blob)[0]
        if not 0 < count <= 524288 or len(blob) != 4 + count * 2:
            raise Rejected()
        return blob[4:].decode('utf-16-le', errors='strict')
    if len(blob) < 24 or len(blob) > 16384:
        raise Rejected()
    magic, _, _, _, _, count = struct.unpack_from('<IiiiiI', blob)
    if magic != 0x31534C4F or not 1 <= count <= 32:
        raise Rejected()
    at, words = 24, []
    for _ in range(count):
        if at + 20 > len(blob):
            raise Rejected()
        _, _, _, _, characters = struct.unpack_from('<iiiiI', blob, at)
        at += 20
        if not 0 < characters <= 2048 or at + characters * 2 > len(blob):
            raise Rejected()
        words.append(blob[at:at + characters * 2].decode('utf-16-le', errors='strict'))
        at += characters * 2
    if at != len(blob):
        raise Rejected()
    return '\t'.join(words)


def native_batch(blob, include_policy=False, include_geometry=False):
    if not 8 <= len(blob) <= 1048576:
        raise Rejected()
    magic, count = struct.unpack_from('<II', blob)
    if magic not in (0x32534C4F, 0x33534C4F, 0x34534C4F, 0x35534C4F) or not 1 <= count <= 512:
        raise Rejected()
    at, lines, policies, geometries = 8, [], [], []
    for _ in range(count):
        if at + 4 > len(blob):
            raise Rejected()
        length = struct.unpack_from('<I', blob, at)[0]
        at += 4
        if not 24 <= length <= 16384 or at + length > len(blob):
            raise Rejected()
        line_blob = blob[at:at + length]
        words = struct.unpack_from('<I', line_blob, 20)[0]
        lines.append(native_text(line_blob, True))
        at += length
        if magic != 0x32534C4F:
            word_at = 24
            for _ in range(words):
                box = struct.unpack_from('<iiii', line_blob, word_at)
                word_at += 20 + 2 * struct.unpack_from('<I', line_blob, word_at + 16)[0]
                if at + 12 > len(blob):
                    raise Rejected()
                flags, foreground, background = struct.unpack_from('<III', blob, at)
                if flags > 1 or foreground > 0xffffff or background > 0xffffff:
                    raise Rejected()
                at += 12
                policy = 0
                if magic in (0x34534C4F, 0x35534C4F):
                    if at + 4 > len(blob):
                        raise Rejected()
                    policy = struct.unpack_from('<I', blob, at)[0]
                    at += 4
                    if policy > 3:
                        raise Rejected()
                quad = None
                if magic == 0x35534C4F:
                    if at + 36 > len(blob):
                        raise Rejected()
                    present, *corners = struct.unpack_from('<I8f', blob, at)
                    at += 36
                    if present > 1 or (not present and any(value != 0 for value in corners)):
                        raise Rejected()
                    if present:
                        points = list(zip(corners[::2], corners[1::2]))
                        if any(not math.isfinite(x) or not math.isfinite(y) or x < -.5001 or y < -.5001
                               or x > box[2]+.5001 or y > box[3]+.5001 for x, y in points):
                            raise Rejected()
                        for index, (x, y) in enumerate(points):
                            ax, ay = points[(index+1) % 4]
                            bx, by = points[(index+2) % 4]
                            if (ax-x)*(by-ay) - (ay-y)*(bx-ax) <= 1e-6:
                                raise Rejected()
                        quad = tuple(corners)
                        if policy != 1:
                            policy = 0  # Qualified skew/curve has a drawing now.
                policies.append(policy)
                geometries.append(quad)
        else:
            policies.extend([0] * words)
            geometries.extend([None] * words)
    if at != len(blob):
        raise Rejected()
    if include_geometry:
        return lines, policies, geometries
    return (lines, policies) if include_policy else lines


def source_coverage(blob):
    records = [json.loads(line) for line in blob.splitlines()]
    if len(records) != 1 or records[0].get('event') != 'native_source_coverage':
        raise Rejected()
    record = records[0]
    reasons = ('uncertain_words', 'geometry_words', 'ink_words', 'curved_words', 'rotated_words',
               'unsupported_token_words', 'invalid_box_words', 'overlap_words', 'budget_words')
    reading = ('reading_only_words', 'reading_only_ink_words', 'reading_only_curved_words', 'reading_only_rotated_words')
    counts = ('monitors', 'recognized_words', 'displayed_words', 'displayed_lines', 'omitted_words', *reasons, *reading)
    if set(record) != {'event', *counts} or any(type(record.get(key)) is not int or not 0 <= record[key] <= 65536 for key in counts):
        raise Rejected()
    if (not 1 <= record['monitors'] <= 32 or record['displayed_lines'] > 512 or record['displayed_words'] > 2048
            or record['omitted_words'] != sum(record[key] for key in reasons)
            or record['recognized_words'] != record['displayed_words'] + record['omitted_words']
            or record['reading_only_words'] > record['displayed_words']
            or record['reading_only_words'] != sum(record[key] for key in reading[1:])):
        raise Rejected()
    return record


def decoder_coverage(blob, trace_play):
    records = [json.loads(line) for line in blob.splitlines()]
    if not trace_play:
        return source_coverage(blob), None
    if (len(records) != 2 or records[1].get('event') != 'native_target_coverage'
            or type(records[1].get('target_id')) is not int or records[1].get('target_id') != 1):
        raise Rejected()
    coverage = source_coverage(json.dumps(records[0]).encode())
    target = dict(records[1])
    del target['target_id']
    target['event'] = 'native_source_coverage'
    target = source_coverage(json.dumps(target).encode())
    for key, count in target.items():
        if key != 'event' and count > coverage[key]:
            raise Rejected()
    if target['monitors'] != coverage['monitors']:
        raise Rejected()
    return coverage, target


def run(args):
    if args.private_check and not private_desktop():
        return 77
    if not args.private_check and not args.desktop_reserved:
        return 77
    if args.desktop_reserved and (args.fixture != "screen" or private_desktop()):
        return 77
    for binary in (args.worker_dir / "oku_read_worker.exe", args.worker_dir / "oku_read_snapshot_check.exe", args.window):
        if not binary.resolve().is_relative_to(ROOT / "build") or not binary.is_file():
            raise Rejected()
    job, worker, window, inspector, phase = Job(), None, None, None, 0
    window_failures = None
    launched = False
    began = time.monotonic()
    try:
        flags = {"protocol": "--protocol-fixture", "invalid": "--invalid-protocol-fixture", "stall": "--chatty-protocol-fixture", "generated": "--generated-ocr-once"}
        command = [str(args.worker_dir / "oku_read_worker.exe")]
        command += [flags[args.fixture]] if args.fixture != "screen" else ["--parent-pid", str(os.getpid())]
        worker = job.start(command, stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0)
        messages = queue.Queue(maxsize=8)
        threading.Thread(target=read_packets, args=(worker.stdout, messages), daemon=True).start()
        deadline = began + args.timeout_ms / 1000
        kind, ready = receive(messages, deadline)
        if kind != 101 or not message_valid(ready, bytes(16)):
            raise Rejected()
        token = secrets.token_bytes(8) + struct.pack("<Q", 1)
        worker.stdin.write(packet(1, token + struct.pack("<QI", 0, 0)))
        worker.stdin.flush()
        phase = 1
        while True:
            kind, data = receive(messages, deadline)  # Absolute budget; progress cannot re-arm it.
            if kind == 103:
                if len(data) < 16 or data[:16] != token:
                    raise Rejected()
                break
            if kind != 102 or not (message_valid(data, token) or message_valid(data, bytes(16))):
                raise Rejected()
        phase = 2
        if worker.poll() is None:
            try:
                worker.stdin.write(packet(5, token + struct.pack("<QI", 0, 0)))
                worker.stdin.close()
            except (OSError, BrokenPipeError):
                pass
            try:
                worker.wait(timeout=5)
            except sp.TimeoutExpired:
                raise Rejected() from None
        if worker.returncode != 0:
            raise Rejected()
        decoder_mode = '--native-source-lines-stdout' if args.source_lines else '--native-source-line-stdout' if args.source_line else '--native-stdout'
        decoder_command = [str(args.worker_dir / "oku_read_snapshot_check.exe"), decoder_mode]
        if args.trace_play:
            decoder_command.append('--trace-play')
        if args.reading_blocks:
            decoder_command.append('--retain-readable')
        decoder = job.start(decoder_command, stdin=sp.PIPE,
                            stdout=sp.PIPE, stderr=sp.PIPE if args.source_lines else sp.DEVNULL)
        try:
            native, diagnostics = decoder.communicate(data, timeout=8)
        except sp.TimeoutExpired:
            stop(decoder)
            raise Rejected() from None
        coverage, traced = decoder_coverage(diagnostics, args.trace_play) if args.source_lines else (None, None)
        if coverage:
            event('source_lines_ocr_coverage', **{key: value for key, value in coverage.items() if key != 'event'})
        if traced:
            event('source_target_trace', target_id=1, **{key: value for key, value in traced.items() if key != 'event'})
        if decoder.returncode:
            raise Rejected()
        # Expected fixture text is checked only in RAM and never printed.
        lines = native_batch(native) if args.source_lines else []
        if args.reading_blocks:
            _, policies, geometries = native_batch(native, include_geometry=True)
            if (coverage['reading_only_words'] != sum(value != 0 for value in policies)
                    or any(coverage[key] != policies.count(index) for index, key in enumerate(
                        ('reading_only_ink_words', 'reading_only_curved_words', 'reading_only_rotated_words'), 1))):
                raise Rejected()
        if coverage and (coverage['displayed_lines'] != len(lines)
                         or coverage['displayed_words'] != sum(len(line.split('\t')) for line in lines)):
            raise Rejected()
        document = '\n'.join(lines) if args.source_lines else native_text(native, args.source_line)
        characters = len(document.encode('utf-16-le')) // 2
        if args.source_lines and args.private_check and len(lines) < 2:
            raise Rejected()
        if not (args.source_line or args.source_lines) and args.fixture == "protocol" and (not all(word in document for word in ("Generated", "12345", "Dialogue")) or "Uncertain" in document):
            raise Rejected()
        if not (args.source_line or args.source_lines) and args.fixture == "generated" and not all(word in document.lower() for word in ("please", "river", "transparent", "finish")):
            raise Rejected()
        phase = 3
        launch_mode = "--private-fixture" if args.private_check else "--desktop-reserved"
        input_mode = '--source-lines-stdin' if args.source_lines else '--source-line-stdin' if args.source_line else '--ocr-stdin'
        coverage_arguments = ['--recognized-words', str(coverage['recognized_words']), '--uncertain-words', str(coverage['uncertain_words'])] if coverage else []
        if args.reading_blocks:
            coverage_arguments.append('--reading-blocks')
        if args.text_only:
            coverage_arguments.append('--text-only')
        session_arguments=['--refresh-session'] if args.refreshable else []
        window = job.start([str(args.window), launch_mode, "--overlay", "--transparent", input_mode, "--points", "32", *coverage_arguments,*session_arguments], stdin=sp.PIPE, stdout=sp.PIPE if args.refreshable else sp.DEVNULL, stderr=sp.PIPE)
        window_failures = NumericFailures(window.stderr)
        refresh_events=None
        if args.refreshable:
            refresh_events=queue.Queue(maxsize=8)
            threading.Thread(target=refresh_broker.read_events,args=(window.stdout,refresh_events),daemon=True).start()
            window.stdin.write(refresh_broker.update(1,struct.pack('<QQ',1,1),native,coverage['recognized_words'],coverage['uncertain_words']))
            window.stdin.flush()
            refresh_broker.await_event(refresh_events,window,103,struct.pack('<QQ',1,1))
        else:
            window.stdin.write(native)
            window.stdin.close()
        launched = True
        inspect_command = [str(args.window), "--inspect-pid", str(window.pid), "--overlay", "--transparent", input_mode, *coverage_arguments]
        if args.private_check and not args.read_only_inspect:
            inspect_command.append("--private-inspect")
        inspector = job.start(inspect_command, stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE)
        try:
            output, errors = inspector.communicate(native, timeout=30)
        except sp.TimeoutExpired:
            stop(inspector)
            raise Rejected() from None
        for line in errors.splitlines():
            failure = numeric_failure(line)
            if failure is not None:
                event('one_window_native_failure', role='inspector', **failure)
        window_failures.emit('window')
        # This tool emits only numeric metadata; reject any non-JSON output.
        observations = [json.loads(line) for line in output.splitlines()]
        for item in observations:
            if item.get('event') == 'single_source_point_failure':
                event('one_window_source_point_failure', index=item['index'], percent=item['percent'], expected_characters=item['expected_characters'], actual_characters=item['actual_characters'])
        contract_event = 'source_lines_contract' if args.source_lines else 'single_reading_contract'
        if inspector.returncode or not any(item.get("event") == contract_event and item.get("passed") for item in observations):
            raise Rejected()
        batch_contract = None
        if args.source_lines:
            contracts = [item for item in observations if item.get('event') == contract_event and item.get('passed')]
            if (len(contracts) != 1 or contracts[0]['lines'] != len(lines)
                    or contracts[0]['recognized_words'] != coverage['recognized_words']
                    or contracts[0]['uncertain_words'] != coverage['uncertain_words']):
                raise Rejected()
            batch_contract = contracts[0]
            event('source_lines_ocr_geometry', **{key: batch_contract[key] for key in ('lines', 'words', 'word_points', 'surface_bytes', 'initial_raster_us', 'toggle_rerasterizations', 'scrolling')})
            if args.reading_blocks:
                if 'paragraphs' not in batch_contract or batch_contract.get('text_pattern') is not False:
                    raise Rejected()
                if (batch_contract.get('reading_only_words') != coverage['reading_only_words']
                        or batch_contract.get('projected_words') != sum(quad is not None and policy == 0
                                                                     for quad, policy in zip(geometries, policies))):
                    raise Rejected()
                event('source_reading_independence', reading_only_words=coverage['reading_only_words'],
                      drawn_words=coverage['displayed_words']-coverage['reading_only_words'],
                      projected_words=batch_contract['projected_words'])
                event('source_paragraphs_ocr_geometry', **{key: batch_contract[key] for key in ('paragraphs', 'multiline_paragraphs', 'semantic_mask_bytes', 'semantic_bounds_pixels', 'contrast_outline', 'text_pattern')})
                if (batch_contract.get('text_only') is not args.text_only
                        or batch_contract.get('filled_word_background') is not (not args.text_only)):
                    raise Rejected()
                event('source_paragraph_appearance', text_only=args.text_only, filled_word_background=not args.text_only)
        if args.source_line:
            geometry = [item for item in observations if item.get('event') == 'single_source_geometry' and item.get('passed')]
            contract = [item for item in observations if item.get('event') == 'single_reading_contract' and item.get('passed')]
            if len(geometry) != 1 or len(contract) != 1:
                raise Rejected()
            event('one_window_source_geometry', x=geometry[0]['x'], y=geometry[0]['y'], width=geometry[0]['width'], height=geometry[0]['height'],
                  words=geometry[0]['words'], font_pixels=geometry[0]['font_pixels'], word_points=contract[0]['word_points'],
                  surface_bytes=contract[0]['surface_bytes'], last_present_us=contract[0]['last_present_us'], scrolling=False,
                  gaps_mouse_pass_through=geometry[0]['gaps_mouse_pass_through'], gaps_uia_document=geometry[0]['gaps_uia_document'],
                  speech_verified=False, scanout_verified=False)
        phase = 4
        if args.source_lines:
            hwnd = batch_contract['hwnd']
        elif args.private_check:
            inventory = job.start([str(args.window), "--private-inventory-pid", str(window.pid)], stdout=sp.PIPE)
            try:
                recorded, _ = inventory.communicate(timeout=5)
            except sp.TimeoutExpired:
                stop(inventory)
                raise Rejected() from None
            inventory_events = [json.loads(line) for line in recorded.splitlines()]
            roots = [item for item in inventory_events if item.get("event") == "single_private_inventory"]
            if inventory.returncode or len(roots) != 1 or not roots[0].get("passed"):
                raise Rejected()
            hwnd = roots[0]["hwnd"]
        else:
            hwnd = root_for(window.pid)
        event("one_window_ocr_ready", passed=True, pid=window.pid, hwnd=hwnd, characters=characters,
              source_positioned=args.source_line or args.source_lines, source_scope='bounded_native_paragraphs' if args.reading_blocks else 'bounded_flat_lines' if args.source_lines else 'one_flat_line' if args.source_line else 'complete_transcript',
              worker_stopped=worker.poll() == 0, generated_only=args.fixture != "screen", capture_used=args.fixture == "screen",
              private_desktop=args.private_check, elapsed_ms=round((time.monotonic() - began) * 1000, 3),
              images_saved=False, recognized_text_saved=False, speech_verified=False,
              visible_roots=batch_contract['visible_roots'] if args.source_lines else 2 if args.source_line else 1,
              drawing_planes=batch_contract['drawing_planes'] if args.source_lines else 1 if args.source_line else 0, extra_roots=0)
        if args.private_check and not args.private_refresh_cycles:
            user = c.WinDLL("user32", use_last_error=True)
            user.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
            if not user.PostMessageW(hwnd, 0x0010, 0, 0):
                raise Rejected()
            window.wait(timeout=3)
        else:
            if args.refreshable:
                refresh_broker.hold(sys.modules[__name__],job,args,window,refresh_events,hwnd)
            window.wait()  # Retain unchanged until Close; Refresh is explicit.
        if window.returncode:
            raise Rejected()
        window_failures.emit('window', finished=True)
        event("one_window_ocr_closed", passed=True, private_desktop=args.private_check)
        return 0
    except (Rejected, OSError, ValueError, sp.TimeoutExpired):
        expected_phase = {"invalid": 2, "stall": 1}.get(args.fixture)
        rejected_as_expected = args.expect_rejected and phase == expected_phase and not launched
        window_exit = window.poll() if window else None
        inspector_exit = inspector.poll() if inspector else None
        stop(window)
        if window_failures:
            window_failures.emit('window', finished=True)
        event("one_window_ocr_rejected", phase=phase, passed=rejected_as_expected, window_launched=launched,
              window_exit=window_exit, inspector_exit=inspector_exit,
              elapsed_ms=round((time.monotonic() - began) * 1000, 3), text_saved=False)
        return 0 if rejected_as_expected else 1
    finally:
        stop(window)
        stop(inspector)
        stop(worker)
        job.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker-dir", type=Path, required=True)
    parser.add_argument("--window", type=Path, required=True)
    parser.add_argument("--private-check", action="store_true")
    parser.add_argument("--desktop-reserved", action="store_true")
    parser.add_argument("--fixture", choices=("protocol", "invalid", "stall", "generated", "screen"), default="protocol")
    parser.add_argument("--expect-rejected", action="store_true")
    parser.add_argument("--source-line", action="store_true")
    parser.add_argument("--source-lines", action="store_true")
    parser.add_argument("--reading-blocks", action="store_true")
    parser.add_argument("--read-only-inspect", action="store_true")
    parser.add_argument("--text-only", action="store_true")
    parser.add_argument("--trace-play", action="store_true")
    parser.add_argument("--refreshable", action="store_true")
    parser.add_argument('--private-refresh-cycles',type=int,default=0)
    parser.add_argument('--refresh-fixture',choices=('protocol','generated','invalid','stall'))
    parser.add_argument("--timeout-ms", type=int, default=90000)
    args = parser.parse_args()
    if args.private_check == args.desktop_reserved or not 100 <= args.timeout_ms <= 120000 or (args.private_check and args.fixture == "screen") or (args.source_line and args.source_lines) or (args.read_only_inspect and not args.private_check):
        return 77
    if (args.text_only and not args.reading_blocks) or (args.trace_play and not args.source_lines):
        return 77
    if args.refreshable and not (args.source_lines and args.reading_blocks):
        return 77
    if (not 0<=args.private_refresh_cycles<=3 or
            ((args.private_refresh_cycles or args.refresh_fixture) and not (args.private_check and args.refreshable))):
        return 77
    try:
        return run(args)
    except (Rejected, OSError):
        event("one_window_ocr_refused", passed=False, text_saved=False)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
