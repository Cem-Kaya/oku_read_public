"""One-shot worker protocol diagnosis. Never persists images or recognized text.

--self-test uses generated packets only. --capture requires current explicit
desktop availability and a complete isolated qualification for the exact build.
No Qt application, overlay, input or Windows setting is created/changed here.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import math
import os
from pathlib import Path
import queue
import struct
import subprocess
import threading
import time
import uuid

MAGIC, LIMIT = 0x3350524F, 4 * 1024 * 1024
ROOT = Path(r"Z:\Projects\OkuRead\local-work-data")


class InvalidPacket(Exception):
    def __init__(self, code: str, **numbers):
        self.code, self.numbers = code, numbers


class Reader:
    def __init__(self, data: bytes):
        self.data, self.at = data, 0

    def value(self, fmt: str):
        size = struct.calcsize("<" + fmt)
        if self.at + size > len(self.data):
            raise InvalidPacket("truncated", offset=self.at, payload_bytes=len(self.data))
        result = struct.unpack_from("<" + fmt, self.data, self.at)
        self.at += size
        return result[0] if len(result) == 1 else result

    def text(self):
        n = self.value("I")
        if n > 8192 or n > len(self.data) - self.at:
            raise InvalidPacket("text_size", byte_count=n)
        raw = self.data[self.at:self.at + n]
        self.at += n
        try:
            return raw.decode("utf-8", "strict")
        except UnicodeError:
            raise InvalidPacket("text_encoding") from None

    def end(self):
        if self.at != len(self.data):
            raise InvalidPacket("trailing_payload", offset=self.at, payload_bytes=len(self.data))


def _snapshot(payload: bytes):
    """Independent wire oracle; a native generated regression must confirm a defect."""
    r = Reader(payload)
    token = r.value("QQ")
    count = r.value("I")
    if not 1 <= count <= 32:
        raise InvalidPacket("monitor_count", monitors=count)
    total, pages = 0, []
    for monitor in range(count):
        x, y, width, height = r.value("iiii")
        if not 0 < width <= 30720 or not 0 < height <= 30720:
            raise InvalidPacket("display_bounds", monitor=monitor, width=width, height=height)
        words = r.value("I")
        total += words
        if words > 32768 or total > 65536:
            raise InvalidPacket("word_count", monitor=monitor, words=words, total_words=total)
        summary = dict(confident=0, verification_flagged=0, geometry_refused=0,
                       ink_fitted=0, curved=0, wire_visual_candidates=0)
        lines, candidate_bounds = set(), []
        for word in range(words):
            text = r.text()
            if not text or any(ord(c) < 32 or ord(c) == 127 for c in text):
                raise InvalidPacket("text_encoding_or_control", monitor=monitor, word=word)
            quad = r.value("8f")
            for axis, coordinate in enumerate(quad):
                maximum = height if axis % 2 else width
                if not math.isfinite(coordinate) or not 0 <= coordinate <= maximum:
                    raise InvalidPacket("word_coordinates", monitor=monitor, word=word,
                                        coordinate_index=axis, coordinate=coordinate,
                                        width=width, height=height)
            confidence, flags, line, foreground, background, colors, error = r.value("fIIIIIf")
            if (not math.isfinite(confidence) or not 0 <= confidence <= 1 or flags & ~111 or (flags & 64 and not flags & 32)
                    or line > 32768 or foreground > 0xFFFFFF or background > 0xFFFFFF
                    or colors & ~0xFF01 or not math.isfinite(error) or not -1 <= error <= 30720
                    or min(quad[::2]) == max(quad[::2]) or min(quad[1::2]) == max(quad[1::2])):
                raise InvalidPacket("word_metadata", monitor=monitor, word=word,
                                    confidence=confidence, flags=flags, line=line,
                                    colors_valid=colors, curve_error=error)
            if flags & 4 and not flags & 2 and not 0 <= error <= 1:
                raise InvalidPacket("curve_geometry", monitor=monitor, word=word, curve_error=error)
            if flags & 32:
                letters = text
                apostrophe = text.find("'")
                if len(text) >= 4:
                    if 0 < apostrophe < len(text) - 1:
                        letters = text[:apostrophe] + text[apostrophe + 1:]
                    elif text.endswith("!"):
                        letters = text[:-1]
                if (flags & 14 != 8 or not 2 <= len(text) <= 16
                        or not letters.isascii() or not letters.isalpha()):
                    raise InvalidPacket("letter_bands", monitor=monitor, word=word)
                previous_right = -1
                for _ in text:
                    left, right, top, bottom = r.value("4B")
                    if left >= right or top >= bottom or previous_right >= left:
                        raise InvalidPacket("letter_bands", monitor=monitor, word=word)
                    previous_right = right
            summary["confident"] += confidence >= 0.8
            summary["verification_flagged"] += bool(flags & 1)
            summary["geometry_refused"] += bool(flags & 2)
            summary["ink_fitted"] += bool(flags & 8)
            summary["curved"] += bool(flags & 4)
            lines.add(line)
            if confidence >= 0.8 and not flags & 3 and flags & 8:
                summary["wire_visual_candidates"] += 1
                if len(candidate_bounds) < 64:
                    candidate_bounds.append([min(quad[::2]), min(quad[1::2]),
                                             max(quad[::2]), max(quad[1::2])])
        # These are wire eligibility counts, before the native high-risk-text
        # policy, font shaping, overlap clipping or compositor presentation.
        # Store numeric geometry only; never the words or source pixels.
        pages.append(dict(width=width, height=height, words=words, **summary,
                          lines=len(lines), candidate_bounds=candidate_bounds))
    measurements = r.at
    elapsed, copied, gpu_ms, receipt_ms, timestamps, masked = r.value("dQddII")
    trailer = r.at
    styled = covered = False
    while len(payload) - r.at >= 4:
        tag = r.value("I")
        if tag == 0x3154534F and not styled and not covered:  # OST1
            styled = True
            for _ in range(total):
                packed = r.value("I")
                outline_width = (packed >> 3) & 7
                has_outline = bool(packed & 4)
                if (packed & 0xC0 or (has_outline and not 1 <= outline_width <= 4)
                        or (not has_outline and packed & ~3)):
                    raise InvalidPacket("word_style")
        elif tag == 0x3243494F and not covered:  # OIC2
            covered = True
            for _ in range(total):
                length = r.value("I")
                if length and not 20 <= length <= min(1048576, len(payload) - r.at):
                    raise InvalidPacket("ink_cover")
                # The C++ snapshot decoders validate the pixels inside each bounded record.
                r.at += length
            if r.at - trailer > 1048576 + (4 + 4 * total if styled else 0):
                raise InvalidPacket("ink_cover")
        else:
            raise InvalidPacket("trailing_payload", offset=r.at - 4, payload_bytes=len(payload))
    r.end()
    if any(not math.isfinite(v) or v < 0 for v in (elapsed, gpu_ms, receipt_ms)) or masked > count:
        raise InvalidPacket("measurements")
    summary = dict(session=token[0], request=token[1], monitors=count, words=total,
                pages=pages, elapsed_ms=elapsed, gpu_copy_bytes=copied,
                gpu_copy_ms=gpu_ms, copy_receipt_ms=receipt_ms,
                copy_timestamps=bool(timestamps), masked_monitors=masked)
    return summary, measurements, trailer


def snapshot(payload: bytes):
    return _snapshot(payload)[0]


def comparable_snapshot_payload(payload: bytes):
    """Preserve result bytes except the request token and per-read measurements."""
    _, measurements, trailer = _snapshot(payload)
    return payload[16:measurements] + payload[trailer:]


def generated(x=10.0, text="Generated Şehir", confidence=0.99):
    raw = text.encode("utf-8")
    return (struct.pack("<QQIiiiiII", 1, 1, 1, 0, 0, 640, 480, 1, len(raw)) + raw
            + struct.pack("<8ffIIIIIf", x, 10, 120, 10, 120, 40, 10, 40,
                          confidence, 8, 0, 0, 0xFFFFFF, 1, 0)
            + struct.pack("<dQddII", 1, 0, 0, 0, 1, 0))


def self_test():
    good = generated()
    assert snapshot(good)["words"] == 1
    page = snapshot(good)["pages"][0]
    assert page["wire_visual_candidates"] == page["ink_fitted"] == 1
    assert page["geometry_refused"] == 0 and page["candidate_bounds"] == [[10, 10, 120, 40]]
    styled = good + struct.pack("<II", 0x3154534F, 1)
    covered = styled + struct.pack("<II", 0x3243494F, 0)
    later = bytearray(covered)
    struct.pack_into("<QQ", later, 0, 3, 9)
    struct.pack_into("<d", later, len(good) - 40, 17.5)
    assert comparable_snapshot_payload(later) == comparable_snapshot_payload(covered)
    assert comparable_snapshot_payload(styled) != comparable_snapshot_payload(good)
    assert comparable_snapshot_payload(covered) != comparable_snapshot_payload(styled)
    cases = [(generated(x=-0.25), "word_coordinates"),
             (good + struct.pack("<II", 0x3154534F, 0x40), "word_style"),
             (styled + struct.pack("<II", 0x3243494F, 20), "ink_cover"),
             (generated(text="bad\nword"), "text_encoding_or_control"),
             (generated(confidence=2), "word_metadata"),
             (generated(x=float("nan")), "word_coordinates"),
             (good[:-1], "truncated"), (good + b"x", "trailing_payload")]
    for data, expected in cases:
        try:
            snapshot(data)
        except InvalidPacket as exc:
            assert exc.code == expected, (exc.code, expected)
        else:
            raise AssertionError("A generated invalid packet was accepted")
    print(json.dumps(dict(event="worker_diagnostic_self_test", passed=True,
                          negative_cases=len(cases), windows_created=False, capture_used=False)))


def command(kind: int, parameter=0):
    body = struct.pack("<QQQI", 1, 1, 0, parameter)
    return struct.pack("<III", MAGIC, len(body), kind) + body


def capture(build: Path, evidence: Path):
    manifest = json.loads((evidence / "manifest.json").read_text(encoding="utf-8-sig"))
    if (manifest.get("test_scope") != "window-methods"
            or manifest.get("window_methods_isolated") is not True
            or manifest.get("window_tests_authorized") is not True
            or manifest.get("tests_executed_in_this_run") is not True
            or manifest.get("exit_code") != 0 or manifest.get("test_filter")
            or str(build).lower() != manifest.get("build_directory", "").lower()):
        raise RuntimeError("Complete isolated method qualification is required")
    if not str(build).lower().startswith(str(ROOT / "build").lower() + "\\"):
        raise RuntimeError("Use the private build root")
    for item in manifest["binaries"]:
        if hashlib.sha256((build / item["name"]).read_bytes()).hexdigest() != item["sha256"].lower():
            raise RuntimeError("Qualified binaries changed")
    native = build / "oku_read_snapshot_check.exe"
    if not native.is_file():
        raise RuntimeError("Build and self-test the window-free native snapshot decoder first")
    run = ROOT / "evidence" / ("worker-diagnostic-" + uuid.uuid4().hex)
    run.mkdir()
    events, buffer, terminal = queue.Queue(maxsize=32), bytearray(), None
    counts = dict(packets=0, progress_packets=0, stderr_bytes=0)
    process = subprocess.Popen([str(build / "oku_read_worker.exe"), "--parent-pid", str(os.getpid())],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               cwd=run, creationflags=subprocess.CREATE_NO_WINDOW, bufsize=0)

    def read(pipe, stream):
        while data := pipe.read(65536):
            events.put((stream, data))
        events.put((stream, None))

    threading.Thread(target=read, args=(process.stdout, "out"), daemon=True).start()
    threading.Thread(target=read, args=(process.stderr, "err"), daemon=True).start()
    began = time.monotonic()
    try:
        deadline = began + 45
        while time.monotonic() < deadline and terminal is None:
            try:
                stream, data = events.get(timeout=0.2)
            except queue.Empty:
                continue
            if stream == "err":
                counts["stderr_bytes"] += len(data or b"")
                continue
            if data is None:
                terminal = dict(passed=False, error="worker_stdout_closed")
                break
            buffer.extend(data)
            if len(buffer) > LIMIT + 65536:
                raise InvalidPacket("buffer_limit", byte_count=len(buffer))
            while len(buffer) >= 12 and terminal is None:
                magic, size, kind = struct.unpack_from("<III", buffer)
                if magic != MAGIC or size > LIMIT:
                    raise InvalidPacket("protocol_header", magic_valid=magic == MAGIC, payload_bytes=size)
                if len(buffer) < 12 + size:
                    break
                payload = bytes(buffer[12:12 + size])
                del buffer[:12 + size]
                counts["packets"] += 1
                if kind == 103:
                    oracle = snapshot(payload)
                    checked = subprocess.run([str(native), "--stdin"], input=payload,
                                             stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                             creationflags=subprocess.CREATE_NO_WINDOW, timeout=5)
                    native_result = json.loads(checked.stdout)
                    terminal = dict(passed=checked.returncode == 0 and native_result.get("passed") is True,
                                    result=oracle, native_decoder=native_result)
                    break
                r = Reader(payload)
                r.value("QQ")
                message = r.text()
                r.end()
                if kind == 101:
                    process.stdin.write(command(4, 512 << 8) + command(1))
                    process.stdin.flush()
                elif kind == 102:
                    counts["progress_packets"] += 1
                elif kind in (104, 105):
                    terminal = dict(passed=False, error="worker_failure" if kind == 104 else "cancelled",
                                    message_bytes=len(message.encode("utf-8")))
                else:
                    raise InvalidPacket("unexpected_event", event_kind=kind)
        if terminal is None:
            terminal = dict(passed=False, error="deadline")
    except InvalidPacket as exc:
        terminal = dict(passed=False, error=exc.code, numbers=exc.numbers)
    finally:
        try:
            if process.poll() is None:
                process.stdin.write(command(5))
                process.stdin.flush()
                process.stdin.close()
                process.wait(timeout=3)
        except (OSError, subprocess.TimeoutExpired):
            process.kill()
            process.wait(timeout=3)
        terminal = terminal or dict(passed=False, error="probe_failure")
        terminal.update(event="real_worker_diagnostic", **counts,
                        duration_ms=(time.monotonic() - began) * 1000,
                        worker_exit_code=process.returncode, images_saved=False,
                        recognized_text_saved=False, cpu_image_bytes=0,
                        windows_shown=False, os_capture_used=True, input_sent=False,
                        build_directory=str(build), qualification=str(evidence))
        # Only validated numeric/boolean metadata and fixed error identifiers
        # reach disk. Raw packets, stderr and recognized strings stay in RAM.
        (run / "result.json").write_text(json.dumps(terminal, indent=2), encoding="utf-8")
        print(json.dumps(terminal))
        print(json.dumps(dict(evidence=str(run))))
    return 0 if terminal["passed"] else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--capture", action="store_true")
    parser.add_argument("--desktop-reserved", action="store_true")
    parser.add_argument("--build-directory", type=Path)
    parser.add_argument("--qualification", type=Path)
    args = parser.parse_args()
    if args.self_test and not args.capture:
        self_test()
    elif args.capture and args.desktop_reserved and args.build_directory and args.qualification:
        raise SystemExit(capture(args.build_directory.resolve(), args.qualification.resolve()))
    else:
        parser.error("Choose --self-test, or an explicitly reserved --capture with a qualified build")
