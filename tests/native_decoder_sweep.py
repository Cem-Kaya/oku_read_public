"""Differential extraction of the oracle decoder's per-UTF-16-unit acceptance.
Probe A word = 'a'+X+'b' -> document presence = high_risk_token accepts X;
                             source presence = accepted and not isSpace(X).
Probe C word = X+'ab'     -> document presence when A rejects means trimmed()
                             removed X, i.e. QChar::isSpace(X).
Writes numeric JSON only (unit -> bits) to the path in argv[1]. Run manually
when the qualified oracle or Qt changes, then tools/gen_native_decoder_tables.py, then the
full differential suite. Payloads stay in memory.
"""
import json
import subprocess
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0] if "\\" in __file__ else __file__.rsplit("/", 1)[0])
from native_decoder_wirelib import ORACLE, build_payload, grid_words, parse_oan1

BATCH = 1024


def run_decoder(payload):
    p = subprocess.run([ORACLE, "--native-app-stdout"], input=payload, capture_output=True, timeout=120)
    assert p.returncode == 0, p.returncode
    return parse_oan1(p.stdout)


def sweep(units, kind):
    result = {}
    for base in range(0, len(units), BATCH):
        chunk = units[base:base + BATCH]
        texts = ["a" + chr(c) + "b" for c in chunk] if kind == "A" else [chr(c) + "ab" for c in chunk]
        o = run_decoder(build_payload(grid_words([t.encode("utf-8") for t in texts])))
        src = {w[1] for line in o["source"] for w in line}
        doc_count = 0
        for c, t in zip(chunk, texts):
            in_doc = t in o["document"]
            doc_count += in_doc
            result[c] = (1 if in_doc else 0) | (2 if t in src else 0)
        assert doc_count == o["words"], (kind, base, doc_count, o["words"])
        print(kind, base, "accepted", doc_count, "/", len(chunk), flush=True)
    return result


def main():
    if len(sys.argv) != 2:
        print("usage: sweep.py <output sweep.json>")
        return 2
    bmp = [c for c in range(0x20, 0x10000) if c != 0x7F and not (0xD800 <= c <= 0xDFFF)]
    a = sweep(bmp, "A")
    # U+FEFF word-initial is stripped by QString::fromUtf8, rejecting the whole
    # decode; its isSpace was measured trailing instead ('ab'+FEFF not accepted
    # -> trimmed did not remove it -> isSpace false).
    c_probe = sweep([c for c in bmp if c != 0xFEFF], "C")
    c_probe[0xFEFF] = 0
    table = {}
    for c in bmp:
        accept = bool(a[c] & 1)
        table[c] = {"accept": accept,
                    "space": (not bool(a[c] & 2)) if accept else bool(c_probe[c] & 1),
                    "a_src": bool(a[c] & 2), "c_doc": bool(c_probe[c] & 1)}
    # Paired UTF-16 scalars require an independent oracle measurement too.
    # Save intervals rather than a million-entry classification dictionary.
    supplementary_ranges = []
    accepted = 0
    for base in range(0x10000, 0x110000, BATCH):
        chunk = list(range(base, min(base + BATCH, 0x110000)))
        texts = ["a" + chr(cp) + "b" for cp in chunk]
        output = run_decoder(build_payload(grid_words([t.encode() for t in texts])))
        source = {word[1] for line in output["source"] for word in line}
        count = 0
        for cp, text in zip(chunk, texts):
            if text not in output["document"]:
                continue
            assert text in source, ("supplementary-source", cp)
            count += 1
            if supplementary_ranges and supplementary_ranges[-1][1] + 1 == cp:
                supplementary_ranges[-1][1] = cp
            else:
                supplementary_ranges.append([cp, cp])
        assert count == output["words"], (base, count, output["words"])
        accepted += count
    with open(sys.argv[1], "w") as f:
        json.dump({"bmp": table, "supplementary_ranges": supplementary_ranges,
                   "supplementary_accepted": accepted}, f)
    print("Supplementary scalars probed", 0x100000, "accept", accepted,
          "ranges", len(supplementary_ranges))
    print("BMP units probed", len(table), "accept", sum(v["accept"] for v in table.values()),
          "space", sum(v["space"] for v in table.values()))
    print("space units:", [hex(int(k)) for k, v in table.items() if v["space"]])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
