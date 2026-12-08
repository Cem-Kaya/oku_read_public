"""Resident decoder lifecycle: per-request failure isolation, document-bound
frames, no retained text across requests, framing bounds, EOF unload,
mid-frame EOF, and peer-close detection after kill. CPU pipes only.
Also checks resident responses equal fresh --native-app-stdout bytes and the
oracle's bytes for the same payloads.
"""
import json
import struct
import subprocess
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0] if "\\" in __file__ else __file__.rsplit("/", 1)[0])
from native_decoder_wirelib import ORACLE, HELPER, build_payload, grid_words, parse_oan1

MAX_PAYLOAD = 4 * 1024 * 1024
FAILURE, TOO_LARGE = 0xFFFFFFFF, 0xFFFFFFFE

good = build_payload(grid_words([b"Token1", b"Hello"]))
other = build_payload(grid_words([b"Zebra9", b"UniqueWord42"]), token=(21, 22))
bad = build_payload(grid_words([b"a\x80b"]))
truncated = good[:len(good) - 3]
doc_words = [{"utf8": b"a" * 4000, "line": i,
              "quad": (10.0, 10.0 + (i % 10) * 30.0, 500.0, 10.0 + (i % 10) * 30.0,
                       500.0, 30.0 + (i % 10) * 30.0, 10.0, 30.0 + (i % 10) * 30.0)}
             for i in range(200)]
too_large = build_payload(doc_words, page=(0, 0, 20000, 20000))
results = {}


def fresh(payload):
    p = subprocess.run([HELPER, "--native-app-stdout"], input=payload, capture_output=True, timeout=60)
    o = subprocess.run([ORACLE, "--native-app-stdout"], input=payload, capture_output=True, timeout=60)
    assert p.returncode == o.returncode and p.stdout == o.stdout, (p.returncode, o.returncode)
    return p.stdout


def frame(p, payload):
    p.stdin.write(struct.pack("<I", len(payload)) + payload)
    p.stdin.flush()
    head = p.stdout.read(4)
    if len(head) < 4:
        return ("eof", None)
    n = struct.unpack("<I", head)[0]
    if n in (FAILURE, TOO_LARGE):
        return ("error", n)
    return ("ok", p.stdout.read(n))


def start():
    return subprocess.Popen([HELPER, "--native-app-resident"], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)


p = start()
s, body = frame(p, good)
results["good1"] = s
results["good1_equals_fresh_and_oracle"] = body == fresh(good)
results["good1_words"] = parse_oan1(body)["words"]
results["bad_utf8"] = frame(p, bad)
results["truncated"] = frame(p, truncated)
results["zero_length"] = frame(p, b"")
results["too_large"] = frame(p, too_large)
s, body2 = frame(p, other)
results["good_after_failures"] = s
results["alive_after_failures"] = p.poll() is None
o = parse_oan1(body2)
results["token"] = [o["session"], o["request"]]
results["second_equals_fresh_and_oracle"] = body2 == fresh(other)
results["no_retained_text"] = (b"T\x00o\x00k\x00e\x00n\x001\x00" not in body2
                                and b"H\x00e\x00l\x00l\x00o\x00" not in body2)
# Boundary: exactly maximum_payload bytes is framed, then refused by decode.
s, n = frame(p, b"\x00" * MAX_PAYLOAD)
results["max_frame"] = (s, n)
results["alive_after_max_frame"] = p.poll() is None
p.stdin.close()
results["eof_exit"] = p.wait(timeout=10)

p = start()
p.stdin.write(struct.pack("<I", MAX_PAYLOAD + 1))
p.stdin.flush()
results["oversized_exit"] = p.wait(timeout=10)

p = start()
p.stdin.write(struct.pack("<I", 100) + b"\x00" * 10)  # torn frame body
p.stdin.close()
results["mid_frame_eof_exit"] = p.wait(timeout=10)

p = start()
p.stdin.write(b"\x05\x00")  # torn frame header
p.stdin.close()
results["torn_header_exit"] = p.wait(timeout=10)

p = start()
s, _ = frame(p, good)
p.kill()
p.wait(timeout=10)
results["kill_detected_by_peer_close"] = s == "ok" and p.returncode != 0

expected = {
    "good1": "ok", "good1_equals_fresh_and_oracle": True, "good1_words": 2,
    "bad_utf8": ("error", FAILURE), "truncated": ("error", FAILURE),
    "zero_length": ("error", FAILURE), "too_large": ("error", TOO_LARGE),
    "good_after_failures": "ok", "alive_after_failures": True, "token": [21, 22],
    "second_equals_fresh_and_oracle": True, "no_retained_text": True,
    "max_frame": ("error", FAILURE), "alive_after_max_frame": True,
    "eof_exit": 0, "oversized_exit": 2, "mid_frame_eof_exit": 2, "torn_header_exit": 2,
    "kill_detected_by_peer_close": True,
}
got = {k: (tuple(v) if isinstance(v, tuple) else v) for k, v in results.items()}
mismatched = {k: (expected[k], got.get(k)) for k in expected if got.get(k) != expected[k]}
print(json.dumps({"results": {k: str(v) for k, v in results.items()}, "mismatched": str(mismatched)}, indent=1))
print("ALL_OK" if not mismatched else "FAILURES_PRESENT")
sys.exit(1 if mismatched else 0)
