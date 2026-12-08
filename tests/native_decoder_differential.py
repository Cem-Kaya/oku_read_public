"""Byte-exact differential: qualified Qt oracle vs candidate native helper.

Compares exit codes, stdout bytes and (for batch modes) stderr bytes over:
BMP per-unit probe batches, the UTF-8 battery, supplementary batches, seeded
multi-monitor torture payloads, and every shared CLI mode. The one intended
difference is --trace-play, which stays oracle-only (helper returns 77).
Exit code 0 only when every comparison matches. Payloads stay in memory.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
import json
import random
import subprocess
import sys
from pathlib import Path
import struct
import unicodedata

sys.path.insert(0, __file__.rsplit("\\", 1)[0] if "\\" in __file__ else __file__.rsplit("/", 1)[0])
from native_decoder_wirelib import ORACLE, HELPER, build_payload, build_multi, grid_words, parse_oan1
from native_decoder_utf8_cases import CASES

MODE_IDS = {
    ("--native-app-stdout",): 0,
    ("--stdin",): 1,
    ("--native-stdout",): 2,
    ("--native-source-line-stdout",): 3,
    ("--native-source-lines-stdout",): 4,
    ("--native-source-lines-stdout", "--retain-readable"): 5,
}

fails = []
total = 0
queued = []


def run(binary, args, payload):
    return subprocess.run([binary] + args, input=payload, capture_output=True, timeout=120)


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
        err = self._read_exact(err_len) if err_len else b""
        return rc, out, err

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


def check(label, payload, args=("--native-app-stdout",), compare_stderr=False):
    global total
    total += 1
    queued.append((label, payload, tuple(args), compare_stderr))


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
            for label, payload, args, compare_stderr in items:
                mode_id = MODE_IDS[args]
                a_rc, a_out, a_err = o.call(mode_id, payload)
                b_rc, b_out, b_err = h.call(mode_id, payload)
                same = (a_rc == b_rc and a_out == b_out and (not compare_stderr or a_err == b_err))
                if not same:
                    shard_fails.append({
                        "label": label, "args": list(args), "oracle_exit": a_rc, "helper_exit": b_rc,
                        "oracle_sha": hashlib.sha256(a_out).hexdigest(),
                        "helper_sha": hashlib.sha256(b_out).hexdigest(),
                        "oracle_len": len(a_out), "helper_len": len(b_out),
                        "oracle_stderr_sha": hashlib.sha256(a_err).hexdigest(),
                        "helper_stderr_sha": hashlib.sha256(b_err).hexdigest(),
                    })
                    print("MISMATCH", label, list(args), a_rc, b_rc, flush=True)
        finally:
            o.close()
            h.close()
        return shard_fails

    with ThreadPoolExecutor(max_workers=workers) as pool:
        for shard_fails in pool.map(run_shard, shards):
            fails.extend(shard_fails)
    queued.clear()


def check_args(label, args, payload=b""):
    """CLI-shape comparison without a payload decode (stdin is empty)."""
    global total
    total += 1
    a = run(ORACLE, args, payload)
    b = run(HELPER, args, payload)
    if a.returncode != b.returncode or a.stdout != b.stdout:
        fails.append({"label": label, "args": args, "oracle_exit": a.returncode, "helper_exit": b.returncode})
        print("ARGS MISMATCH", label, args, a.returncode, b.returncode, flush=True)


# 0. CLI shape: self-test bytes, unknown modes, argument rules.
check_args("self-test", ["--self-test"])
check_args("no-args", [])
check_args("unknown-mode", ["--frobnicate"])
check_args("extra-on-app", ["--native-app-stdout", "--retain-readable"])
check_args("duplicate-retain", ["--native-source-lines-stdout", "--retain-readable", "--retain-readable"])
check_args("delayed-off-isolated-desktop", ["--native-app-delayed-stdout"], build_payload(grid_words([b"Token1"])))
# Intended difference: --trace-play remains oracle-only.
total += 1
oracle_trace = run(ORACLE, ["--native-source-lines-stdout", "--trace-play"],
                   build_payload(grid_words([b"Play", b"Token1"])))
helper_trace = run(HELPER, ["--native-source-lines-stdout", "--trace-play"],
                   build_payload(grid_words([b"Play", b"Token1"])))
if helper_trace.returncode != 77 or oracle_trace.returncode == 77:
    fails.append({"label": "trace-play-policy", "oracle_exit": oracle_trace.returncode,
                  "helper_exit": helper_trace.returncode})
    print("TRACE POLICY MISMATCH", oracle_trace.returncode, helper_trace.returncode, flush=True)
print("cli done, fails", len(fails), flush=True)

# Readable heading separators must survive both the document and positioned
# source modes, including several words recognized as one literal chunk.
headings = ["GRADING\u00b7BY", "LEGAL\u2022CHAKRA\u202220", "\u2022Token", "Token\u00b7",
            "Alpha\u30fbBeta", "Alpha\uff65Beta", "\u300cToken\u300d", "Word\u060cWord",
            "\u00a5123", "123\u20ba", "\u20b9123", "\u30b2\u30fc\u30e0", "\u6642\u3005", "\uff76\uff9e",
            "a\U00020000b", "a\U0002a6d6b", "Brand\u00ae", "Name\u2122", "\u00a92026", "20\u2103", "68\u2109", "\uff11\uff12\uff13",
            "(io_uring,", "__init__", "snake_case", "x_2", "value_", "81"]
heading_payload = build_payload(grid_words([text.encode() for text in headings]))
for args in (("--native-app-stdout",), ("--native-source-lines-stdout", "--retain-readable")):
    check("heading-separators", heading_payload, args)
    output = run(ORACLE, list(args), heading_payload)
    if args == ("--native-app-stdout",):
        parsed = parse_oan1(output.stdout)
        if parsed["words"] != len(headings) or any(text not in parsed["document"] for text in headings):
            fails.append({"label": "heading-separators-document", "words": parsed["words"]})

# 1. Representative BMP sweeps A (aXb) and C (Xab) covering ASCII, Latin,
# punctuation, symbols, CJK, Hangul, Cyrillic, Arabic, and surrogate boundaries.
bmp = (
    list(range(0x20, 0x7F)) +
    list(range(0xA0, 0x250)) +
    list(range(0x370, 0x500)) +
    list(range(0x2000, 0x2100)) +
    list(range(0x3000, 0x3100)) +
    [0x4E00, 0x4E2D, 0x6587, 0xAC00, 0xD7A3, 0xD7FF, 0xE000, 0xFF01, 0xFF65, 0xFFFE, 0xFFFF]
)
for base in range(0, len(bmp), 1024):
    chunk = bmp[base:base + 1024]
    check("bmpA-%d" % base, build_payload(grid_words([("a" + chr(c) + "b").encode() for c in chunk])))
    sub = [c for c in chunk if c != 0xFEFF]
    check("bmpC-%d" % base, build_payload(grid_words([(chr(c) + "ab").encode() for c in sub])))
# Trailing FEFF probe (leading FEFF is a decode-level BOM rejection, below).
check("feff-trailing", build_payload(grid_words(["ab\ufeff".encode(), "a\ufeffb".encode()])))
print("bmp done, fails", len(fails), flush=True)

# 2. UTF-8 battery in app and stdin modes (stdin compares error offsets too).
for name, raw in CASES:
    payload = build_payload(grid_words([raw]))
    check("utf8-" + name, payload, ("--native-app-stdout",))
    check("utf8stdin-" + name, payload, ("--stdin",))
print("utf8 done, fails", len(fails), flush=True)

# 3. Representative supplementary scalars (accepted CJK/letters, emoji, symbols, unassigned).
supp_ranges = [
    range(0x10000, 0x10100),
    range(0x1F300, 0x1F650),
    range(0x20000, 0x20200),
    range(0x2A6C0, 0x2A700),
    range(0x10FF00, 0x110000),
]
for bi, r in enumerate(supp_ranges):
    payload = build_payload(grid_words([("a" + chr(c) + "b").encode() for c in r]))
    check("supp-%d" % bi, payload)
print("supp done, fails", len(fails), flush=True)

# Independent model-reachability gate. The literal dictionary classes must
# survive both decoders rather than merely producing equal empty documents.
dictionary_path = Path(os.environ["OKUREAD_TEST_DICTIONARY"])
raw = dictionary_path.read_bytes()
assert hashlib.sha256(raw).hexdigest() == "81cd1b0b70ba51cf7e7706cb9835c2b781f22f6b647863d4cd31b2c389ee787a"
assert raw[:8] == b"ORDICT01"
count = struct.unpack_from("<I", raw, 8)[0]
offset = 12
model_letters = []
for _ in range(count):
    size = struct.unpack_from("<I", raw, offset)[0]
    offset += 4
    token = raw[offset:offset + size].decode()
    offset += size
    if token and ord(token[0]) > 0xffff and unicodedata.category(token[0]).startswith("L"):
        assert len(token) == 1
        model_letters.append(token)
assert offset == len(raw) and len(model_letters) == 204
model_payload = build_payload(grid_words([("a" + token + "b").encode() for token in model_letters]))
check("supplementary-dictionary-letters", model_payload)
for binary in (ORACLE, HELPER):
    result = run(binary, ["--native-app-stdout"], model_payload)
    parsed = parse_oan1(result.stdout)
    if parsed["words"] != 204 or any("a" + token + "b" not in parsed["document"] for token in model_letters):
        fails.append({"label": "supplementary-dictionary-retention", "words": parsed["words"]})

# All new character families retain the confidence and explicit-verification
# gates. Their strong neighbour must remain available as a separate word.
for confidence, flags in ((.799, 8), (.99, 9)):
    specs = grid_words([text.encode() for text in headings])
    for spec in specs:
        spec["conf"] = confidence
        spec["flags"] = flags
    negative_payload = build_payload(specs)
    check("character-family-gate-%s-%d" % (confidence, flags), negative_payload)
    result = run(HELPER, ["--native-app-stdout"], negative_payload)
    if parse_oan1(result.stdout)["words"] != 0:
        fails.append({"label": "character-family-confidence-verification"})

# 4. Seeded torture payloads across three monitor geometries, in every mode.
rng = random.Random(20261031)
ALPHABET = list("abcXYZ019 .,;:!?'\"()[]-/&%$+=*#@_|\\^~<>eE") + \
    ["\u00e9", "\u015f", "\u011f", "\u0131", "\u00f6", "\u00fc", "\u00e7", "\u20ac", "\u00a3", "\u2019", "\u2014",
     "\u4e2d", "\u6587", "\u3042", "\ud55c", "\u03b1", "\u0416", "\u05d0", "\u0627", "\u00bd", "\u00b0", "\u25b3",
     "\u00a0", "\u2003", "\u2028", "\ufeff", "\u0301", "\u02b0", "\u0660", "\u0966", "\u00b2",
     "\u00a5", "\u20ba", "\u30fc", "\u3005", "\uff9e", "\U00020000", "\U0001f600"]


def torture_page(nwords, size):
    words = []
    for _ in range(nwords):
        kind = rng.randrange(6)
        if kind == 0:
            t = "".join(rng.choice(ALPHABET) for _ in range(rng.randrange(1, 14)))
            if not t.strip("\u00a0\u2003 "):
                t = "x" + t
        elif kind == 1:
            t = "file_name%02d.txt" % rng.randrange(100)
        elif kind == 2:
            t = "x_%d" % rng.randrange(10)
        elif kind == 3:
            t = "Token%d" % rng.randrange(10000)
        elif kind == 4:
            t = "".join(rng.choice("0123456789.,") for _ in range(rng.randrange(1, 9)))
        else:
            t = rng.choice(["Play", "a.b", "C:\\path\\to.exe", "e=mc2", "100%", "don't", "(test)", "a-b", "x|y", "  pad  "])
        if any(ord(ch) < 32 or ord(ch) == 127 for ch in t) or t.startswith("\ufeff"):
            t = "x" + t.lstrip("\ufeff")
        wpx = rng.uniform(20, 220)
        hpx = rng.uniform(8, 40)
        x = rng.uniform(0, size[0] - wpx - 2)
        y = rng.uniform(0, size[1] - hpx - 2)
        tilt = rng.choice([0.0, 0.0, rng.uniform(-6, 6), rng.uniform(-1.5, 1.5)])
        quad = (x, y, x + wpx, y + tilt, x + wpx, y + hpx + tilt, x, y + hpx)
        quad = tuple(min(max(v, 0.0), float(size[0] if k % 2 == 0 else size[1])) for k, v in enumerate(quad))
        words.append({"utf8": t.encode("utf-8"), "line": rng.randrange(40), "quad": quad,
                      "conf": rng.choice([0.99, 0.8, 0.799, 0.5, 1.0, 0.0]),
                      "flags": rng.choice([8, 8, 0, 2, 10, 12, 9, 15, 4]),
                      "fg": rng.randrange(0x1000000), "bg": rng.randrange(0x1000000),
                      "has_colors": rng.randrange(2), "curve": rng.choice([0.0, 0.5, 1.0, -0.0])})
    return words


MODES = [("--native-app-stdout",), ("--stdin",), ("--native-stdout",),
         ("--native-source-line-stdout",), ("--native-source-lines-stdout",),
         ("--native-source-lines-stdout", "--retain-readable")]
for trial in range(4):
    pages = []
    for origin, size, n in [((0, 0), (1920, 1080), 300), ((-2560, -300), (2560, 1440), 180),
                            ((1920, 100), (1080, 1920), 90)]:
        pages.append((origin, size, torture_page(n, size)))
    payload = build_multi(pages)
    for mode in MODES:
        check("torture-%d-%s" % (trial, mode[0]), payload, mode,
              compare_stderr=mode[0] == "--native-source-lines-stdout")
print("torture done, fails", len(fails), flush=True)

# 5. Empty and boundary shapes in every mode.
boundary = {
    "no-words": build_payload([]),
    "uncertain-only": build_payload([{"utf8": b"Token1", "line": 0, "conf": 0.5,
                                      "quad": (10.0, 10.0, 50.0, 10.0, 50.0, 30.0, 10.0, 30.0)}]),
    "zero-token": build_payload(grid_words([b"Token1"]), token=(0, 0)),
}
for label, payload in boundary.items():
    for mode in MODES:
        check("boundary-%s-%s" % (label, mode[0]), payload, mode,
              compare_stderr=mode[0] == "--native-source-lines-stdout")
print("boundary done, fails", len(fails), flush=True)

# 6. Rounded-fringe retention must match in both independent implementations.
# Shared sloping geometry reproduces the observed one-pixel axis-box conflict.
fringe_words = [
    {"utf8": b"Alpha", "line": 0, "conf": .99, "flags": 8,
     "quad": (233.48349, 62.13409, 319.55771, 62.43665, 319.44171, 95.43645, 233.36748, 95.13389)},
    {"utf8": b"Beta", "line": 0, "conf": .99, "flags": 8,
     "quad": (319.55771, 62.43665, 421.55707, 62.7952, 421.41293, 103.79494, 319.41357, 103.4364)},
]
fringe_cases = {
    "shared-sloping-edge": fringe_words,
    "duplicate": [fringe_words[0], fringe_words[0]],
    "common-band-four": [
        {"utf8": b"Block", "line": 0, "conf": .99, "flags": 8, "quad": (30.,0.,40.,0.,40.,7.,30.,7.)},
        {"utf8": b"Left", "line": 1, "conf": .99, "flags": 8, "quad": (10.,0.,20.,0.,20.,10.,10.,10.)},
        {"utf8": b"Lower", "line": 1, "conf": .99, "flags": 8, "quad": (30.,6.,40.,6.,40.,16.,30.,16.)},
    ],
}
fringe_cases["shared-edge-before-next-row"] = fringe_words + [
    {"utf8": b"Gamma", "line": 1, "conf": .99, "flags": 8,
     "quad": (229.,100.,385.,100.,385.,148.,229.,148.)},
]
for label, words in fringe_cases.items():
    payload = build_payload(words)
    for mode in MODES:
        check("fringe-%s-%s" % (label, mode[0]), payload, mode,
              compare_stderr=mode[0] == "--native-source-lines-stdout")

flush_queued()
fails.sort(key=lambda item: (item.get("label", ""), item.get("args", [])))
print(json.dumps({"total": total, "fails": fails}, indent=1))
sys.exit(1 if fails else 0)
