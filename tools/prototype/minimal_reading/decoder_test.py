"""Window-free negative controls for the memory-only native OCR text bridge."""
import argparse
import json
from pathlib import Path
import struct
import subprocess


def snapshot(words, bad_x=False, spatial=False, origin=(0, 0)):
    data = bytearray(struct.pack("<QQIiiiii", 5, 7, 1, *origin, 640, 480, len(words)))
    for index, (value, confidence, flags) in enumerate(words):
        raw = value if isinstance(value, bytes) else value.encode("utf-8")
        data += struct.pack("<I", len(raw)) + raw
        x = 10.0 + index * 130 if spatial else 10.0
        quad = [-1.0 if bad_x else x, 10.0, x+110.0, 10.0, x+110.0, 40.0, x, 40.0]
        data += struct.pack("<8ffIIIIIf", *quad, confidence, flags, 0 if spatial else index, 0, 0xFFFFFF, 1, 0.0)
    data += struct.pack("<dQddII", 1.0, 0, 0.0, 0.0, 0, 0)
    return bytes(data)


def located_snapshot(items, width=640, height=480, origin=(0, 0)):
    data = bytearray(struct.pack('<QQIiiiii', 5, 7, 1, *origin, width, height, len(items)))
    for item in items:
        raw = item['text'].encode('utf-8')
        x, y, dx, dy = item['box']
        quad = item.get('quad', (x, y, x+dx, y, x+dx, y+dy, x, y+dy))
        data += struct.pack('<I', len(raw)) + raw
        data += struct.pack('<8ffIIIIIf', *quad, item.get('confidence', .99), item.get('flags', 8),
                            item.get('line', 0), item.get('foreground', 0), item.get('background', 0xFFFFFF), item.get('has_colors', 1), 0.0)
    return bytes(data) + struct.pack('<dQddII', 1., 0, 0., 0., 0, 0)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--worker-dir", type=Path, required=True)
    args = parser.parse_args()
    binary = args.worker_dir / "oku_read_snapshot_check.exe"
    if not binary.resolve().is_relative_to(Path("Z:/Projects/OkuRead/local-work-data/build")):
        return 77
    def decode(payload, okay):
        result = subprocess.run([str(binary), "--native-stdout"], input=payload, capture_output=True, timeout=5, creationflags=0x08000000)
        if not okay:
            assert result.returncode != 0 and not result.stdout
            return ""
        assert result.returncode == 0 and len(result.stdout) >= 4
        count = struct.unpack_from("<I", result.stdout)[0]
        assert len(result.stdout) == 4 + 2 * count
        return result.stdout[4:].decode("utf-16-le", errors="strict")
    words = [("First", .99, 2), ("Hidden", .4, 1), ("café", .99, 8), ("Αλφα", .99, 8)]
    text = decode(snapshot(words), True)
    assert text == "Screen snapshot — capture and OCR are stopped\nMonitor 1\nFirst\ncafé\nΑλφα\n\n"
    # Refused visual geometry retains accepted text; uncertain text stays out.
    for payload in (snapshot([("Hidden", .4, 1)]), snapshot([(b"\xc3\x28", .99, 8)]),
                    snapshot([("First", .99, 8)], bad_x=True), snapshot(words)[:-1], snapshot(words) + b"x",
                    snapshot([("First", float("nan"), 8)]), snapshot([("bad\nword", .99, 8)])):
        decode(payload, False)
    from ocr_test import native_text, native_batch, source_coverage, decoder_coverage, Rejected
    spatial_words = [('Please', .99, 8), ('read', .99, 8), ('this', .99, 8)]
    for origin in ((0, 0), (-1920, -1080), (2560, 300)):
        result = subprocess.run([str(binary), '--native-source-line-stdout'], input=snapshot(spatial_words, spatial=True, origin=origin), capture_output=True, timeout=5, creationflags=0x08000000)
        assert result.returncode == 0 and native_text(result.stdout, True) == 'Please\tread\tthis'
        assert struct.unpack_from('<iiii', result.stdout, 4) == (*origin, 640, 480)
        assert struct.unpack_from('<iiii', result.stdout, 24) == (origin[0]+10, origin[1]+10, 110, 30)
    # Invalid/absent visual geometry must produce no source-positioned text.
    # The separate complete transcript above still retains accepted text.
    for payload in (snapshot([('Readable', .99, 2)]), snapshot([('Hidden', .4, 1)]), snapshot(spatial_words, spatial=True)[:-1], snapshot([('Bad\nword', .99, 8)])):
        result = subprocess.run([str(binary), '--native-source-line-stdout'], input=payload, capture_output=True, timeout=5, creationflags=0x08000000)
        assert result.returncode != 0 and not result.stdout
    pages = [snapshot(spatial_words, spatial=True, origin=origin) for origin in ((-1920, -1080), (2560, 300))]
    payload = struct.pack('<QQI', 5, 7, 2) + b''.join(page[20:-40] for page in pages) + pages[0][-40:]
    result = subprocess.run([str(binary), '--native-source-lines-stdout'], input=payload, capture_output=True, timeout=5, creationflags=0x08000000)
    assert result.returncode == 0 and native_batch(result.stdout) == ['Please\tread\tthis'] * 2
    at = 8
    for origin in ((-1920, -1080), (2560, 300)):
        length = struct.unpack_from('<I', result.stdout, at)[0]
        assert struct.unpack_from('<iiii', result.stdout, at + 8) == (*origin, 640, 480)
        words = struct.unpack_from('<I', result.stdout, at + 4 + 20)[0]
        at += 4 + length + 12 * words
    for bad in (payload[:-1], payload + b'x', snapshot([('Hidden', .4, 1)])):
        result = subprocess.run([str(binary), '--native-source-lines-stdout'], input=bad, capture_output=True, timeout=5, creationflags=0x08000000)
        assert result.returncode != 0 and not result.stdout
    def batch(payload):
        result = subprocess.run([str(binary), '--native-source-lines-stdout'], input=payload,
                                capture_output=True, timeout=5, creationflags=0x08000000)
        assert result.returncode == 0
        lines, coverage = native_batch(result.stdout), source_coverage(result.stderr)
        assert coverage['displayed_lines'] == len(lines)
        assert coverage['displayed_words'] == sum(len(line.split('\t')) for line in lines)
        return lines, coverage, result.stdout
    # The earlier diagnostic silently stopped at eight. More valid source
    # lines must now survive, in their independent source order.
    many = [dict(text=f'Label{i}', box=(10, 10+i*34, 110, 30), line=i) for i in range(12)]
    lines, counts, _ = batch(located_snapshot(many))
    assert lines == [item['text'] for item in many] and counts['recognized_words'] == 12 and counts['omitted_words'] == 0
    # One bad box or a long/discontinuous line cannot erase valid neighbours.
    damaged = [dict(text='Alpha', box=(10, 10, 100, 30)), dict(text='Beta', box=(140, 10, 90, 3)),
               dict(text='Gamma', box=(260, 10, 100, 30))]
    lines, counts, _ = batch(located_snapshot(damaged))
    assert lines == ['Alpha\tGamma'] and counts['invalid_box_words'] == 1 and counts['displayed_words'] == 2
    damaged[1]['box'] = (140, 80, 90, 30)
    lines, counts, _ = batch(located_snapshot(damaged))
    assert lines == ['Alpha', 'Beta', 'Gamma'] and counts['omitted_words'] == 0
    long_line = [dict(text=f'Word{i}', box=(10+i*40, 10, 30, 20)) for i in range(33)]
    lines, counts, _ = batch(located_snapshot(long_line, width=4096))
    assert len(lines) == 2 and '\t'.join(lines) == '\t'.join(item['text'] for item in long_line)
    assert counts['displayed_words'] == 33 and counts['omitted_words'] == 0
    overlapping = [dict(text='Alpha', box=(10, 10, 110, 30)), dict(text='Beta', box=(100, 10, 110, 30)),
                   dict(text='Gamma', box=(240, 10, 110, 30))]
    lines, counts, _ = batch(located_snapshot(overlapping))
    assert lines == ['Alpha', 'Gamma'] and counts['overlap_words'] == 1 and counts['displayed_words'] == 2
    # Quantization must not inflate fractional OCR bounds before glyph fitting.
    lines, counts, encoded = batch(located_snapshot([dict(text='Fractional', box=(10.9, 20.9, 19.2, 9.2))], origin=(2560, 300)))
    assert struct.unpack_from('<iiii', encoded, 36) == (2571, 321, 19, 9)
    # Refusal reasons partition every recognized token; confidence is not
    # relaxed just to increase the displayed count.
    reasons = [dict(text='Visible', box=(10, 10, 80, 20)),
               dict(text='Uncertain', box=(10, 50, 80, 20), confidence=.4),
               dict(text='Geometry', box=(10, 90, 80, 20), flags=2),
               dict(text='Ink', box=(10, 130, 80, 20), flags=0),
               dict(text='Curve', box=(10, 170, 80, 20), flags=12),
               dict(text='Tilt', box=(10, 210, 80, 23), quad=(10, 210, 90, 213, 90, 233, 10, 230))]
    lines, counts, _ = batch(located_snapshot(reasons))
    assert lines == ['Visible'] and counts['recognized_words'] == 6 and counts['omitted_words'] == 5
    assert all(counts[key] == 1 for key in ('uncertain_words', 'geometry_words', 'ink_words', 'curved_words', 'rotated_words'))
    capped = [dict(text=f'Line{i}', box=(10, 10+i*34, 110, 30), line=i) for i in range(513)]
    lines, counts, _ = batch(located_snapshot(capped, height=20000))
    assert len(lines) == 512 and counts['budget_words'] == 1
    _, _, styled = batch(located_snapshot([dict(text='Palette', box=(10, 10, 80, 20), foreground=0x884422, background=0xf0dfce)]))
    size = struct.unpack_from('<I', styled, 8)[0]
    assert struct.unpack_from('<III', styled, 12 + size) == (1, 0x884422, 0xf0dfce)
    # OLS2 remains accepted, while malformed OLS3 colour metadata is refused.
    legacy = struct.pack('<II', 0x32534c4f, 1) + styled[8:12 + size]
    assert native_batch(legacy) == ['Palette']
    for field, invalid in ((0, 2), (4, 0x1000000), (8, 0x1000000)):
        corrupt = bytearray(styled)
        struct.pack_into('<I', corrupt, 12 + size + field, invalid)
        try:
            native_batch(corrupt)
        except Rejected:
            continue
        raise AssertionError('Invalid source colour metadata was accepted')
    wide = [dict(text=f'Wide{i}', box=(0, 10+i*40, 8192, 32), line=i) for i in range(100)]
    lines, counts, _ = batch(located_snapshot(wide, width=8192, height=5000))
    assert len(lines) == 16 and counts['budget_words'] == 84
    words = [dict(text=f'Item{i}', box=(10+(i%32)*8, 10+(i//32)*8, 6, 5), line=i//32) for i in range(2049)]
    lines, counts, _ = batch(located_snapshot(words, width=640, height=640))
    assert counts['displayed_words'] == 2048 and counts['budget_words'] == 1
    # A corrupt numeric side channel must not publish a misleading UI status.
    for key in ('recognized_words', 'omitted_words', 'displayed_words'):
        wrong = dict(counts)
        wrong[key] += 1
        try:
            source_coverage(json.dumps(wrong).encode())
        except Rejected:
            continue
        raise AssertionError('Corrupt coverage counters were accepted')
    def trace(items, **dimensions):
        payload = located_snapshot(items, **dimensions)
        baseline = subprocess.run([str(binary), '--native-source-lines-stdout'], input=payload,
                                  capture_output=True, timeout=5, creationflags=0x08000000)
        result = subprocess.run([str(binary), '--native-source-lines-stdout', '--trace-play'],
                                input=payload, capture_output=True,
                                timeout=5, creationflags=0x08000000)
        all_words, target = decoder_coverage(result.stderr, True)
        assert result.returncode == baseline.returncode and result.stdout == baseline.stdout
        assert all_words == source_coverage(baseline.stderr)
        assert b'Play' not in result.stderr and b'PLAY' not in result.stderr
        return result, all_words, target
    matched = [dict(text='Play:', box=(10, 10, 80, 20)),
               dict(text='PLAY', box=(10, 50, 80, 20), confidence=.4),
               dict(text='(play)', box=(10, 90, 80, 20), flags=2),
               dict(text='Play', box=(10, 130, 80, 20), flags=0),
               dict(text='Play', box=(10, 170, 80, 20), flags=12),
               dict(text='Play', box=(10, 210, 80, 23), quad=(10, 210, 90, 213, 90, 233, 10, 230)),
               dict(text='Play', box=(10, 250, 80, 3)),
               dict(text='Alpha', box=(10, 300, 80, 20)),
               dict(text='Play', box=(10, 300, 80, 20))]
    result, all_words, target = trace(matched)
    assert result.returncode == 0 and target['recognized_words'] == 8 and target['displayed_words'] == 1
    assert all(target[key] == 1 for key in ('uncertain_words', 'geometry_words', 'ink_words', 'curved_words',
                                          'rotated_words', 'invalid_box_words', 'overlap_words'))
    result, _, target = trace([dict(text=value, box=(10, 10+i*30, 80, 20), line=i)
                              for i, value in enumerate(('Player', 'Gameplay', 'Plav'))])
    assert result.returncode == 0 and target['recognized_words'] == 0 and target['omitted_words'] == 0
    target_budget = [dict(text='Filler', box=(10, 10+i*34, 80, 20), line=i) for i in range(512)]
    target_budget.append(dict(text='Play', box=(10, 10+512*34, 80, 20), line=512))
    result, _, target = trace(target_budget, height=20000)
    assert result.returncode == 0 and target['recognized_words'] == 1 and target['budget_words'] == 1
    result, _, target = trace([dict(text='Play', box=(10, 10, 80, 20), confidence=.4)])
    assert result.returncode != 0 and target['uncertain_words'] == 1 and target['displayed_words'] == 0
    corrupt = [json.loads(line) for line in result.stderr.splitlines()]
    corrupt[1]['recognized_text'] = 'Generated private text'
    try:
        decoder_coverage(b'\n'.join(json.dumps(item).encode() for item in corrupt), True)
    except Rejected:
        pass
    else:
        raise AssertionError('Target diagnostics accepted a text field')
    # Reading eligibility no longer depends on the renderer's flat/ink path.
    # Keep the older flat-only diagnostic unchanged as the negative control.
    independent = subprocess.run([str(binary), '--native-source-lines-stdout', '--retain-readable'],
                                 input=located_snapshot(reasons), capture_output=True, timeout=5,
                                 creationflags=0x08000000)
    assert independent.returncode == 0
    retained, policies, quads = native_batch(independent.stdout, include_geometry=True)
    coverage = source_coverage(independent.stderr)
    assert retained == ['Visible', 'Geometry', 'Ink', 'Curve', 'Tilt'] and policies == [0, 1, 1, 0, 0]
    assert coverage['displayed_words'] == 5 and coverage['reading_only_words'] == 2
    assert coverage['omitted_words'] == coverage['uncertain_words'] == 1 and coverage['geometry_words'] == 0
    assert coverage['reading_only_ink_words'] == 2 and coverage['reading_only_curved_words'] == coverage['reading_only_rotated_words'] == 0
    assert [quad is not None for quad in quads] == [True, False, False, True, True]
    assert quads[4] == (0., 0., 80., 3., 80., 23., 0., 20.)
    assert struct.unpack_from('<I', independent.stdout)[0] == 0x35534c4f
    length = struct.unpack_from('<I', independent.stdout, 8)[0]
    metadata = 12 + length
    bad_projection = [independent.stdout[:-1], independent.stdout+b'x']
    for offset, value in ((12, 4), (16, 2), (16, 0), (20, 0x7fc00000), (20, 0x47800000)):
        corrupt = bytearray(independent.stdout)
        struct.pack_into('<I', corrupt, metadata+offset, value)
        bad_projection.append(corrupt)
    for blob in bad_projection:
        try:
            native_batch(blob)
        except Rejected:
            continue
        raise AssertionError('Invalid projected drawing metadata was accepted')
    only_target = located_snapshot([dict(text='Play', box=(10, 50, 80, 23),
                                        quad=(10, 50, 90, 53, 90, 73, 10, 70))])
    target_reading = subprocess.run([str(binary), '--native-source-lines-stdout', '--trace-play', '--retain-readable'],
                                   input=only_target, capture_output=True, timeout=5, creationflags=0x08000000)
    all_words, target = decoder_coverage(target_reading.stderr, True)
    assert target_reading.returncode == 0 and native_batch(target_reading.stdout) == ['Play']
    assert target['recognized_words'] == target['displayed_words'] == 1
    assert target['reading_only_rotated_words'] == target['rotated_words'] == target['omitted_words'] == 0
    _, _, target_quads = native_batch(target_reading.stdout, include_geometry=True)
    assert target_quads == [(0.,0.,80.,3.,80.,23.,0.,20.)]
    # A malformed/folded visual frame cannot remove its valid positioned
    # reading target. It is retained as reading-only, never flattened.
    folded = located_snapshot([dict(text='Folded', box=(10,10,80,20),
                                   quad=(10,10,90,30,90,10,10,30))])
    refused_mapping = subprocess.run([str(binary), '--native-source-lines-stdout', '--retain-readable'],
                                    input=folded, capture_output=True, timeout=5, creationflags=0x08000000)
    assert refused_mapping.returncode == 0
    assert native_batch(refused_mapping.stdout, include_policy=True) == (['Folded'], [1])
    assert source_coverage(refused_mapping.stderr)['reading_only_words'] == 1
    # Fractional corners remain relative to the unchanged reading box and
    # survive negative/nonzero monitor origins without rounded re-projection.
    fractional = located_snapshot([dict(text='Fractional',box=(10.75,20.875,79.0,23.0),
                                        quad=(10.75,20.875,89.75,23.875,89.75,43.875,10.75,40.875))],
                                  origin=(-1920,300))
    projected = subprocess.run([str(binary), '--native-source-lines-stdout', '--retain-readable'],
                              input=fractional, capture_output=True, timeout=5, creationflags=0x08000000)
    assert projected.returncode == 0
    _, _, fractional_quads = native_batch(projected.stdout, include_geometry=True)
    assert fractional_quads == [(-.25,-.125,78.75,2.875,78.75,22.875,-.25,19.875)]
    # Privacy remains strict for the new numeric fields too.
    for key in ('reading_only_words', 'reading_only_ink_words', 'reading_only_rotated_words'):
        corrupt = dict(all_words);corrupt[key] += 1
        try:
            source_coverage(json.dumps(corrupt).encode())
        except Rejected:
            continue
        raise AssertionError('Inconsistent independent-reading counters were accepted')
    print('{"event":"native_independent_reading_regression","passed":true,"tilted_target_retained":true,"drawing_refusal_preserves_text":true,"confidence_unchanged":true,"windows_created":false,"text_saved":false}')
    print('{"event":"native_projected_decoder_regression","passed":true,"source_corners_retained":true,"fractional_origins":true,"folded_mapping_retains_reading":true,"confidence_unchanged":true,"windows_created":false,"text_saved":false}')
    print('{"event":"native_ocr_decoder_contract","passed":true,"negative_cases":7,"complete_unicode_text":true,"geometry_independent_text":true,"windows_created":false,"text_saved":false}')
    print('{"event":"native_source_decoder_contract","passed":true,"origins":3,"negative_cases":4,"source_coordinates_retained":true,"text_saved":false}')
    print('{"event":"native_source_batch_decoder_contract","passed":true,"monitors":2,"negative_cases":3,"source_coordinates_retained":true,"text_saved":false}')
    print('{"event":"native_source_coverage_regression","passed":true,"cases":10,"counter_negatives":3,"eight_line_cap_removed":true,"resource_bounds_retained":true,"fractional_box_rule":true,"windows_created":false,"text_saved":false}')
    print('{"event":"native_target_trace_regression","passed":true,"target_id":1,"cases":4,"numeric_only":true,"windows_created":false}')
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
