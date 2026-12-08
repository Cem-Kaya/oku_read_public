"""Systematic malformed-input differential: counts, coordinates, NaN/Inf,
metadata caps, trailer measurements, truncations and size bounds. Every
case compares oracle vs helper on exit code and full stdout bytes in both
--stdin (error code + reader offset) and --native-app-stdout modes.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
import struct
import subprocess
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0] if "\\" in __file__ else __file__.rsplit("/", 1)[0])
from native_decoder_wirelib import ORACLE, HELPER, build_payload, grid_words

MODE_IDS = {
    "--native-app-stdout": 0,
    "--stdin": 1,
    "--native-stdout": 2,
}
MAX_BATCH_PAYLOAD = 4 * 1024 * 1024

fails = []
total = 0
queued = []


class BatchClient:
    def __init__(self, binary):
        self.p = subprocess.Popen(
            [binary, "--differential-batch"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, bufsize=0,
        )

    def _read_exact(self, n):
        buf = bytearray()
        while len(buf) < n:
            chunk = self.p.stdout.read(n - len(buf))
            if not chunk:
                raise RuntimeError("Batch decoder closed unexpectedly")
            buf += chunk
        return bytes(buf)

    def call(self, mode_id, payload):
        self.p.stdin.write(struct.pack("<II", mode_id, len(payload)))
        if payload:
            self.p.stdin.write(payload)
        self.p.stdin.flush()
        rc, out_len, err_len = struct.unpack("<III", self._read_exact(12))
        out = self._read_exact(out_len) if out_len else b""
        if err_len:
            self._read_exact(err_len)
        return rc, out

    def close(self):
        try:
            self.p.stdin.close()
        except OSError:
            pass
        try:
            self.p.wait(timeout=15)
        except Exception:
            self.p.kill()
            self.p.wait(timeout=5)


def check(label, payload, args=("--stdin", "--native-app-stdout")):
    global total
    for mode in args:
        total += 1
        if len(payload) > MAX_BATCH_PAYLOAD or mode not in MODE_IDS:
            a = subprocess.run([ORACLE, mode], input=payload, capture_output=True, timeout=120)
            b = subprocess.run([HELPER, mode], input=payload, capture_output=True, timeout=120)
            if a.returncode != b.returncode or a.stdout != b.stdout:
                fails.append({"label": label, "mode": mode, "oracle_exit": a.returncode, "helper_exit": b.returncode,
                              "oracle": a.stdout[:200].decode(errors="replace"),
                              "helper": b.stdout[:200].decode(errors="replace")})
                print("MISMATCH", label, mode, a.returncode, b.returncode, flush=True)
        else:
            queued.append((label, mode, payload))


def flush_queued():
    if not queued:
        return
    workers = min(4, max(1, os.cpu_count() or 2), len(queued))
    shards = [queued[i::workers] for i in range(workers)]

    def run_shard(items):
        shard_fails = []
        o = BatchClient(ORACLE)
        h = BatchClient(HELPER)
        try:
            for label, mode, payload in items:
                mode_id = MODE_IDS[mode]
                a_rc, a_out = o.call(mode_id, payload)
                b_rc, b_out = h.call(mode_id, payload)
                if a_rc != b_rc or a_out != b_out:
                    shard_fails.append({
                        "label": label, "mode": mode, "oracle_exit": a_rc, "helper_exit": b_rc,
                        "oracle": a_out[:200].decode(errors="replace"),
                        "helper": b_out[:200].decode(errors="replace"),
                    })
                    print("MISMATCH", label, mode, a_rc, b_rc, flush=True)
        finally:
            o.close()
            h.close()
        return shard_fails

    with ThreadPoolExecutor(max_workers=workers) as pool:
        for shard_fails in pool.map(run_shard, shards):
            fails.extend(shard_fails)
    queued.clear()


def word(**over):
    base = {"utf8": b"Token", "line": 0, "quad": (10.0, 10.0, 120.0, 10.0, 120.0, 40.0, 10.0, 40.0)}
    base.update(over)
    return base


def f32(bits):
    return struct.unpack("<f", struct.pack("<I", bits))[0]


NAN_Q = f32(0x7FC00000)
NAN_S = f32(0x7F800001)
NAN_N = f32(0xFFC00000)
INF = float("inf")

# Coordinates: specials and exact boundaries (page is 640x480 here).
for name, quad in [
    ("nan-q", (NAN_Q, 10.0, 120.0, 10.0, 120.0, 40.0, 10.0, 40.0)),
    ("nan-s", (10.0, NAN_S, 120.0, 10.0, 120.0, 40.0, 10.0, 40.0)),
    ("nan-neg", (10.0, 10.0, NAN_N, 10.0, 120.0, 40.0, 10.0, 40.0)),
    ("inf", (10.0, 10.0, 120.0, INF, 120.0, 40.0, 10.0, 40.0)),
    ("neg-inf", (10.0, 10.0, 120.0, 10.0, -INF, 40.0, 10.0, 40.0)),
    ("neg-zero", (-0.0, -0.0, 120.0, 10.0, 120.0, 40.0, 10.0, 40.0)),
    ("denormal", (1e-42, 10.0, 120.0, 10.0, 120.0, 40.0, 10.0, 40.0)),
    ("at-max", (640.0, 480.0, 640.0, 480.0, 640.0, 480.0, 10.0, 40.0)),
    ("past-max-ulp", (640.00006, 10.0, 120.0, 10.0, 120.0, 40.0, 10.0, 40.0)),
    ("empty-x", (10.0, 10.0, 10.0, 10.0, 10.0, 40.0, 10.0, 40.0)),
    ("empty-y", (10.0, 10.0, 120.0, 10.0, 120.0, 10.0, 10.0, 10.0)),
    ("reversed", (120.0, 40.0, 10.0, 40.0, 10.0, 10.0, 120.0, 10.0)),
]:
    check("coord-" + name, build_payload([word(quad=quad)], page=(0, 0, 640, 480)))

# Metadata: confidence, flags, line, colors, curve error.
for name, over in [
    ("conf-nan", {"conf": NAN_Q}), ("conf-inf", {"conf": INF}), ("conf-neg-zero", {"conf": -0.0}),
    ("conf-zero", {"conf": 0.0}), ("conf-one", {"conf": 1.0}),
    ("conf-above", {"conf": f32(0x3F800001)}), ("conf-below", {"conf": -1e-8}),
    ("flags-15", {"flags": 15}), ("flags-16", {"flags": 16}), ("flags-max", {"flags": 0xFFFFFFFF}),
    ("line-32768", {"line": 32768}), ("line-32769", {"line": 32769}),
    ("fg-max", {"fg": 0xFFFFFF}), ("fg-above", {"fg": 0x1000000}),
    ("bg-above", {"bg": 0x1000000}), ("has-colors-2", {"has_colors": 2}),
    ("curve-neg1", {"curve": -1.0}), ("curve-below", {"curve": -1.0001}),
    ("curve-max", {"curve": 30720.0}), ("curve-above", {"curve": 30721.0}),
    ("curve-nan", {"curve": NAN_Q}), ("curve-inf", {"curve": INF}),
    ("curve-valid-1", {"curve": 1.0, "flags": 12}), ("curve-valid-above", {"curve": 1.0001, "flags": 12}),
    ("curve-invalid-geom", {"curve": 5.0, "flags": 14}), ("curve-neg-valid", {"curve": -0.5, "flags": 12}),
]:
    check("meta-" + name, build_payload([word(**over)], page=(0, 0, 640, 480)))

# Monitor/page/count structure.
def raw(token=(7, 9), count=1, pages=(), trailer=(1.0, 0, 0.0, 0.0, 1, 0)):
    out = bytearray()
    out += struct.pack("<QQ", *token)
    out += struct.pack("<I", count)
    for page, nwords, body in pages:
        out += struct.pack("<iiii", *page)
        out += struct.pack("<I", nwords)
        out += body
    out += struct.pack("<dQddII", *trailer)
    return bytes(out)


check("count-0", raw(count=0))
check("count-33", raw(count=33))
check("page-zero-w", raw(pages=[((0, 0, 0, 480), 0, b"")]))
check("page-neg-h", raw(pages=[((0, 0, 640, -1), 0, b"")]))
check("page-30720", raw(pages=[((0, 0, 30720, 30720), 0, b"")]))
check("page-30721", raw(pages=[((0, 0, 30721, 480), 0, b"")]))
check("words-32769", raw(pages=[((0, 0, 640, 480), 32769, b"")]))
check("words-truncated-body", raw(pages=[((0, 0, 640, 480), 32768, b"")]))
# Text size gates: 8192 accepted by the reader, 8193 refused (code 10).
check("text-8192", build_payload([word(utf8=b"a" * 8192)], page=(0, 0, 640, 480)))
big_text = bytearray()
big_text += struct.pack("<QQ", 7, 9) + struct.pack("<I", 1) + struct.pack("<iiii", 0, 0, 640, 480)
big_text += struct.pack("<I", 1) + struct.pack("<I", 8193) + b"a" * 8193
check("text-8193", bytes(big_text))
huge_text = bytearray(big_text[:40]) + struct.pack("<I", 0xFFFFFFFF)
check("text-huge-size", bytes(huge_text))

# Trailer measurements.
good_word = build_payload([word()], page=(0, 0, 640, 480))
body = good_word[:-36]  # strip <dQddII trailer (8+8+8+8+4+4 = 40? recompute below)
# Trailer is d(8) Q(8) d(8) d(8) I(4) I(4) = 40 bytes.
body = good_word[:-40]
for name, trailer in [
    ("elapsed-neg-zero", (-0.0, 0, 0.0, 0.0, 1, 0)),
    ("elapsed-nan", (float("nan"), 0, 0.0, 0.0, 1, 0)),
    ("elapsed-inf", (INF, 0, 0.0, 0.0, 1, 0)),
    ("elapsed-neg", (-1.0, 0, 0.0, 0.0, 1, 0)),
    ("copy-nan", (1.0, 0, float("nan"), 0.0, 1, 0)),
    ("receipt-inf", (1.0, 0, 0.0, INF, 1, 0)),
    ("copy-bytes-max", (1.0, 0xFFFFFFFFFFFFFFFF, 0.0, 0.0, 1, 0)),
    ("timestamps-2", (1.0, 0, 0.0, 0.0, 2, 0)),
    ("masked-eq", (1.0, 0, 0.0, 0.0, 1, 1)),
    ("masked-above", (1.0, 0, 0.0, 0.0, 1, 2)),
]:
    check("trailer-" + name, body + struct.pack("<dQddII", *trailer))

# Truncation at every prefix length of a valid payload, plus trailing bytes.
valid = build_payload(grid_words([b"Alpha", b"Beta"]), page=(0, 0, 2000, 2000))
for cut in range(0, len(valid), 7):
    check("trunc-%d" % cut, valid[:cut], args=("--stdin",))
for extra in (b"\x00", b"\x00\x00\x00", b"garbage"):
    check("trailing-%d" % len(extra), valid + extra)

# Oversize stdin (beyond the 4 MiB payload bound) exits 2 in both.
check("stdin-oversize", b"\x00" * (4 * 1024 * 1024 + 1))

# Document character bound: >524288 accepted characters exits 2 in app mode.
doc_words = []
for i in range(200):
    doc_words.append({"utf8": b"a" * 4000, "line": i,
                      "quad": (10.0, 10.0 + (i % 10) * 30.0, 500.0, 10.0 + (i % 10) * 30.0,
                               500.0, 30.0 + (i % 10) * 30.0, 10.0, 30.0 + (i % 10) * 30.0)})
check("document-too-large", build_payload(doc_words, page=(0, 0, 20000, 20000)),
      args=("--native-app-stdout", "--native-stdout"))

flush_queued()
fails.sort(key=lambda item: (item["label"], item["mode"]))
print(json.dumps({"total": total, "fails": fails}, indent=1))
print("digest", hashlib.sha256(json.dumps(fails).encode()).hexdigest())
sys.exit(1 if fails else 0)
