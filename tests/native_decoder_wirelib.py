"""In-memory IPC payload builder + OAN1/OLS parsers mirroring baseline wire
formats. Generated probe text only; nothing is written to disk by this module.
Binary paths come from the CTest environment (OKUREAD_ORACLE / OKUREAD_HELPER).
"""
import os
import struct
import hashlib

HELPER = os.environ.get("OKUREAD_HELPER", "oku_read_snapshot_decoder.exe")
ORACLE = os.environ.get("OKUREAD_ORACLE")
if not ORACLE:
    # In a product build tree the oracle sits next to the helper.
    sibling = os.path.join(os.path.dirname(os.path.abspath(HELPER)), "oku_read_snapshot_check.exe")
    frozen = (r"Z:\Projects\OkuRead\local-work-data\evidence\fivefold-ce3f283d66204d13b5aabde6640d9e03"
              r"\baseline-binary\oku_read_snapshot_check.exe")
    ORACLE = sibling if os.path.exists(sibling) else frozen
if os.path.samefile(HELPER, ORACLE) or hashlib.sha256(open(HELPER, 'rb').read()).digest() == hashlib.sha256(open(ORACLE, 'rb').read()).digest():
    raise RuntimeError('The native decoder gate requires an independent oracle binary.')
FIXTURE_CHILD = os.environ.get("OKUREAD_FIXTURE_CHILD", "protocol_fixture_child.exe")


def build_payload(words, token=(7, 9), page=(0, 0, 20000, 20000), trailer=(1.0, 0, 0.0, 0.0, 1, 0)):
    """words: list of dicts with utf8 (bytes), line, quad(8 floats), conf, flags, fg, bg, has_colors, curve."""
    out = bytearray()
    out += struct.pack("<QQ", *token)
    out += struct.pack("<I", 1)
    out += struct.pack("<iiii", *page)
    out += struct.pack("<I", len(words))
    for w in words:
        t = w["utf8"]
        out += struct.pack("<I", len(t)) + t
        out += struct.pack("<8f", *w["quad"])
        out += struct.pack("<fIIIIIf", w.get("conf", 0.99), w.get("flags", 8), w.get("line", 0),
                           w.get("fg", 0), w.get("bg", 0xFFFFFF), w.get("has_colors", 1), w.get("curve", 0.0))
    out += struct.pack("<dQddII", *trailer)
    return bytes(out)


def build_multi(pages_words, token=(3, 4), trailer=(12.5, 999, 1.5, 2.5, 1, 1)):
    out = bytearray()
    out += struct.pack("<QQ", *token)
    out += struct.pack("<I", len(pages_words))
    for origin, size, words in pages_words:
        out += struct.pack("<iiii", origin[0], origin[1], size[0], size[1])
        out += struct.pack("<I", len(words))
        for w in words:
            out += struct.pack("<I", len(w["utf8"])) + w["utf8"]
            out += struct.pack("<8f", *w["quad"])
            out += struct.pack("<fIIIIIf", w["conf"], w["flags"], w["line"], w["fg"], w["bg"],
                               w["has_colors"], w["curve"])
    out += struct.pack("<dQddII", *trailer)
    return bytes(out)


def grid_words(items):
    """items: list of utf8 bytes. Returns word dicts, 32 per line, valid boxes."""
    words = []
    for idx, t in enumerate(items):
        line = idx // 32
        x = 10 + (idx % 32) * 60
        y = 10 + line * 40
        words.append({"utf8": t, "line": line,
                      "quad": (float(x), float(y), float(x + 40), float(y),
                               float(x + 40), float(y + 20), float(x), float(y + 20))})
    return words


OLS_MAGICS = {0x32534C4F: "OLS2", 0x33534C4F: "OLS3", 0x34534C4F: "OLS4", 0x35534C4F: "OLS5"}


def parse_ols(data):
    """Return list of lines; each line list of (box tuple, utf16 text str, extra tuple)."""
    pos = 0

    def u32():
        nonlocal pos
        v = struct.unpack_from("<I", data, pos)[0]
        pos += 4
        return v

    magic = u32()
    kind = OLS_MAGICS[magic]
    count = u32()
    lines = []
    for _ in range(count):
        length = u32()
        end = pos + length
        lm = u32()
        assert lm == 0x31534C4F, hex(lm)
        monitor = struct.unpack_from("<iiii", data, pos)
        pos += 16
        _ = monitor
        wc = u32()
        ws = []
        for _ in range(wc):
            box = struct.unpack_from("<iiii", data, pos)
            pos += 16
            n = u32()
            text = data[pos:pos + 2 * n].decode("utf-16-le")
            pos += 2 * n
            ws.append([box, text, None])
        assert pos == end, (pos, end)
        if kind != "OLS2":
            for w in ws:
                flags = u32()
                fg = u32()
                bg = u32()
                extra = [flags, fg, bg]
                if kind in ("OLS4", "OLS5"):
                    extra.append(u32())
                if kind == "OLS5":
                    extra.append(u32())
                    extra.append(struct.unpack_from("<8f", data, pos))
                    pos += 32
                w[2] = tuple(extra)
        lines.append(ws)
    assert pos == len(data), (pos, len(data))
    return lines


def parse_oan1(data):
    magic, src_bytes, doc_chars, recognized, uncertain, words, lines, reserved, session, request = \
        struct.unpack_from("<IIIIIIIIQQ", data, 0)
    assert magic == 0x314E414F, hex(magic)
    src = data[48:48 + src_bytes]
    doc = data[48 + src_bytes:48 + src_bytes + 2 * doc_chars].decode("utf-16-le")
    assert len(data) == 48 + src_bytes + 2 * doc_chars
    return {"source_bytes": src_bytes, "doc_chars": doc_chars, "recognized": recognized,
            "uncertain": uncertain, "words": words, "lines": lines, "reserved": reserved,
            "session": session, "request": request,
            "source": parse_ols(src) if src_bytes else [], "document": doc, "raw_source": src}
