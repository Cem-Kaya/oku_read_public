"""Reading groups on the frozen corpus pages, two builds compared (numbers only).

  python -B tools/prototype/group_corpus.py run --base B --cand C --out O
         [--groups LEGACY,TUNE] [--pages a,b] [--per-lease 4]
  python -B tools/prototype/group_corpus.py compare --out O
  python -B tools/prototype/group_corpus.py pictures --out O [--pages a,b]

The pages are the OCR accuracy corpus (release_phase2_measure.PAGES; LEGACY and
TUNE are the 58 pages of council_measure.py accuracy). Every page runs once per
build through oku_read_desktop_host.exe offline-image: a never-switched private
desktop, the supplied file's pixels only, production OCR and the same exported
source lines and reading_blocks() that build the app's accessibility Text
elements and its Read document. Each build's image diagnostic must print
offline_reading_word rows (scorer commit 22a43eb or later).

The shared GPU lease (Local\\OkuReadPrivateGpuBenchmark-v1) is held for
--per-lease pages at a time (both builds of a page in one hold). Rows kept per
host: reading words and groups (group, line, drawing, character count, boxes,
silent), grouping time and the host result. No recognized text and no image is
written by `run`; `pictures` draws group outlines over the supplied file for a
person to look at (only on request).

`compare` matches the words of the two arms by box (same character count) and
reports, per page, every place where groups changed: a group of the candidate
that takes words of two or more base groups (a MERGE), and a base group whose
words land in two or more candidate groups (a SPLIT), each with the geometry of
the parts (side by side: horizontal gap and shared band; stacked: vertical gap
in row heights and left-edge offset).
"""
import argparse, collections, colorsys, json, statistics, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import rerender_score as rs  # noqa: E402  (Lease, host)
import release_phase2_measure as corpus  # noqa: E402

KEEP = {'offline_reading_word', 'offline_reading_group', 'offline_reading_timing', 'offline_reading_document',
        'host_result', 'offline_file_ocr_failure', 'offline_exception_identity'}


def pages(selected, groups):
    chosen = [p for p in corpus.PAGES if p['group'] in groups]
    if selected:
        names = selected.split(',')
        chosen = [p for p in corpus.PAGES if p['scene'] in names]
    return chosen


def run(args):
    out = Path(args.out)
    if out.exists():
        raise SystemExit('--out must be a new folder')
    if not str(out.resolve()).replace(chr(92), '/').lower().startswith(str(rs.EVIDENCE).replace(chr(92), '/').lower()):
        raise SystemExit('--out must be under ' + str(rs.EVIDENCE))
    out.mkdir(parents=True)
    todo = pages(args.pages, args.groups.split(','))
    meta = dict(base=str(args.base), cand=str(args.cand), pages=[p['scene'] for p in todo], per_lease=args.per_lease,
                recognized_text_saved=False, images_saved=False)
    (out / 'runs.json').write_text(json.dumps(meta, indent=1))
    status = lambda s: print(json.dumps(s), flush=True)
    for start in range(0, len(todo), args.per_lease):
        batch = todo[start:start + args.per_lease]
        with rs.Lease(status):
            for n, p in enumerate(batch):
                # Alternate which arm runs first so a warm-up effect cannot side with one arm.
                arms = [('base', args.base), ('cand', args.cand)]
                if (start + n) % 2:
                    arms.reverse()
                for arm, build in arms:
                    folder = out / p['scene'] / arm
                    r = host(build, folder, ['offline-image', rs.win(p['path']), '0', '0', str(p['width']), str(p['height']), 'zzzz'])
                    status(dict(scene=p['scene'], arm=arm, code=r['exit_code'], seconds=r['seconds'],
                                words=sum(x['event'] == 'offline_reading_word' for x in r['rows'])))
    compare(args)


def host(build, folder, args, timeout_ms=600000):
    """rerender_score.host with this tool's row filter; the host's own logs are removed."""
    folder.mkdir(parents=True)
    env = {k: v for k, v in rs.os.environ.items() if not k.startswith('OKUREAD_TEST_')}
    env['PATH'] = str(rs.ROOT / 'sdks/cuda-12.9/bin') + ';' + env['PATH']
    cmd = [str(Path(build) / 'oku_read_desktop_host.exe'), rs.win(folder), str(timeout_ms)] + args
    began = time.monotonic()
    done = rs.sp.run(cmd, env=env, capture_output=True, creationflags=rs.sp.CREATE_NO_WINDOW, timeout=timeout_ms / 1000 + 120)
    rows = []
    for line in (done.stdout + done.stderr).decode('utf-8-sig', errors='replace').splitlines():
        if line.startswith('{'):
            try:
                r = json.loads(line)
            except ValueError:
                continue
            if r.get('event') in KEEP:
                rows.append(r)
    for name in ['driver.jsonl', 'host.jsonl']:
        (folder / name).unlink(missing_ok=True)
    result = dict(exit_code=done.returncode, seconds=round(time.monotonic() - began, 2), rows=rows)
    (folder / 'rows.json').write_text(json.dumps(result, separators=(',', ':')))
    return result


def arm_folder(out, scene, arm):
    """An arm may be taken from another run: compare --base-run / --cand-run."""
    source = ARMS.get(arm)
    if source:
        run_dir, run_arm = source
        return Path(run_dir) / scene / run_arm
    return out / scene / arm


ARMS = {}


def load(out, scene, arm):
    d = json.loads((arm_folder(out, scene, arm) / 'rows.json').read_text())
    words = [r for r in d['rows'] if r['event'] == 'offline_reading_word']
    for n, w in enumerate(words):
        w['id'] = n
        w['box'] = (w['x'], w['y'], w['width'], w['height'])
        w['at'] = tuple(w.get('reading') or w['box'])
    timing = [r for r in d['rows'] if r['event'] == 'offline_reading_timing']
    docs = [r for r in d['rows'] if r['event'] == 'offline_reading_document']
    return d['exit_code'], words, timing[0] if timing else None, docs


def iou(a, b):
    ax, ay, aw, ah = a
    bx, by, bw, bh = b
    w = max(0, min(ax + aw, bx + bw) - max(ax, bx))
    h = max(0, min(ay + ah, by + bh) - max(ay, by))
    i = w * h
    u = aw * ah + bw * bh - i
    return i / u if u > 0 else 0


def match(base, cand):
    """Greedy one-to-one match: same character count and box IoU >= 0.5 first,
    then any character count with IoU >= 0.7 (a word whose box changed shape)."""
    pairs, used_b, used_c = [], set(), set()
    for same_chars, limit in [(True, 0.5), (False, 0.7)]:
        candidates = []
        for b in base:
            if b['id'] in used_b:
                continue
            for c in cand:
                if c['id'] in used_c or (same_chars and b['characters'] != c['characters']):
                    continue
                v = max(iou(b['box'], c['box']), iou(b['at'], c['at']))
                if v >= limit:
                    candidates.append((v, b['id'], c['id']))
        for v, i, j in sorted(candidates, reverse=True):
            if i in used_b or j in used_c:
                continue
            used_b.add(i)
            used_c.add(j)
            pairs.append((i, j))
    return pairs


def bounds(ws):
    x0 = min(w['at'][0] for w in ws)
    y0 = min(w['at'][1] for w in ws)
    x1 = max(w['at'][0] + w['at'][2] for w in ws)
    y1 = max(w['at'][1] + w['at'][3] for w in ws)
    return x0, y0, x1 - x0, y1 - y0


def relation(a, b):
    """Geometry between two word sets (reading boxes): side by side or stacked."""
    ba, bb = bounds(a), bounds(b)
    h = statistics.median([w['at'][3] for w in a + b])
    overlap_y = min(ba[1] + ba[3], bb[1] + bb[3]) - max(ba[1], bb[1])
    overlap_x = min(ba[0] + ba[2], bb[0] + bb[2]) - max(ba[0], bb[0])
    if overlap_y > 0.5 * min(ba[3], bb[3]) and overlap_x <= 0:
        gap = max(bb[0] - (ba[0] + ba[2]), ba[0] - (bb[0] + bb[2]))
        return dict(kind='side', gap_h=round(gap / h, 2), height=h)
    gap = max(bb[1] - (ba[1] + ba[3]), ba[1] - (bb[1] + bb[3]))
    return dict(kind='stacked' if overlap_x > 0 else 'diagonal', gap_h=round(gap / h, 2),
                left_offset_h=round(abs(ba[0] - bb[0]) / h, 2), overlap_x=round(overlap_x / h, 2), height=h,
                lines=(len({w['line'] for w in a}), len({w['line'] for w in b})))


def compare_page(out, scene):
    code_b, base, tb, db = load(out, scene, 'base')
    code_c, cand, tc, dc = load(out, scene, 'cand')
    pairs = match(base, cand)
    bmap = {i: j for i, j in pairs}
    cmap = {j: i for i, j in pairs}
    B = {w['id']: w for w in base}
    C = {w['id']: w for w in cand}
    events = []
    # MERGE: a candidate group holding matched words of 2+ base groups.
    cand_groups = collections.defaultdict(list)
    for w in cand:
        cand_groups[w['group']].append(w)
    for g, ws in sorted(cand_groups.items()):
        parts = collections.defaultdict(list)
        for w in ws:
            if w['id'] in cmap and not w.get('silent'):
                parts[B[cmap[w['id']]]['group']].append(B[cmap[w['id']]])
        if len(parts) > 1:
            keys = sorted(parts, key=lambda k: (bounds(parts[k])[1], bounds(parts[k])[0]))
            rel = [relation(parts[keys[n]], parts[keys[n + 1]]) for n in range(len(keys) - 1)]
            events.append(dict(kind='merge', cand_group=g, base_groups=keys, words=[len(parts[k]) for k in keys],
                               bounds=bounds(ws), relations=rel))
    base_groups = collections.defaultdict(list)
    for w in base:
        base_groups[w['group']].append(w)
    for g, ws in sorted(base_groups.items()):
        parts = collections.defaultdict(list)
        for w in ws:
            if w['id'] in bmap:
                c = C[bmap[w['id']]]
                if not c.get('silent'):
                    parts[c['group']].append(w)
        if len(parts) > 1:
            keys = sorted(parts, key=lambda k: (bounds(parts[k])[1], bounds(parts[k])[0]))
            rel = [relation(parts[keys[n]], parts[keys[n + 1]]) for n in range(len(keys) - 1)]
            events.append(dict(kind='split', base_group=g, cand_groups=keys, words=[len(parts[k]) for k in keys],
                               bounds=bounds(ws), relations=rel))
    silent = [w for w in cand if w.get('silent')]
    joined_silent = []
    for w in silent:
        host_words = [x for x in cand if x['group'] == w['group'] and not x.get('silent')]
        joined_silent.append(dict(box=w['box'], source=w.get('source'), group_words=len(host_words)))
    row = dict(scene=scene, exit=[code_b, code_c], words=[len(base), len(cand)], matched=len(pairs),
               groups=[len({w['group'] for w in base}), len({w['group'] for w in cand})],
               only_base=len(base) - len(pairs), only_cand=len(cand) - len(pairs), silent=len(silent),
               merges=sum(e['kind'] == 'merge' for e in events), splits=sum(e['kind'] == 'split' for e in events),
               grouping_us=[tb and tb['reading_blocks_us'], tc and tc['reading_blocks_us']],
               documents=[db, dc], events=events, silent_words=joined_silent)
    return row


def compare(args):
    out = Path(args.out)
    for arm in ['base', 'cand']:
        spec = getattr(args, arm + '_run', None)
        if spec:
            run_dir, run_arm = spec.rsplit(':', 1)
            ARMS[arm] = (run_dir, run_arm)
    if ARMS:
        out.mkdir(parents=True, exist_ok=True)
        if not (out / 'runs.json').exists():
            first = Path(next(iter(ARMS.values()))[0])
            meta = json.loads((first / 'runs.json').read_text())
            meta.update(compared={k: list(v) for k, v in ARMS.items()})
            (out / 'runs.json').write_text(json.dumps(meta, indent=1))
    meta = json.loads((out / 'runs.json').read_text())
    rows = []
    for scene in meta['pages']:
        if (arm_folder(out, scene, 'base') / 'rows.json').exists() and (arm_folder(out, scene, 'cand') / 'rows.json').exists():
            rows.append(compare_page(out, scene))
    (out / 'compare.json').write_text(json.dumps(rows, indent=1))
    lines = ['| Page | words base/cand | matched | groups base/cand | merges | splits | only base | only cand | silent | grouping us base/cand |',
             '|---|---|---|---|---|---|---|---|---|---|']
    for r in rows:
        us = '/'.join('-' if v is None else f'{v:.0f}' for v in r['grouping_us'])
        lines.append(f"| {r['scene']} | {r['words'][0]}/{r['words'][1]} | {r['matched']} | {r['groups'][0]}/{r['groups'][1]} | "
                     f"{r['merges']} | {r['splits']} | {r['only_base']} | {r['only_cand']} | {r['silent']} | {us} |")
    total = lambda k: sum(r[k] for r in rows)
    lines.append(f"| **{len(rows)} pages** | {sum(r['words'][0] for r in rows)}/{sum(r['words'][1] for r in rows)} | {total('matched')} | "
                 f"{sum(r['groups'][0] for r in rows)}/{sum(r['groups'][1] for r in rows)} | {total('merges')} | {total('splits')} | "
                 f"{total('only_base')} | {total('only_cand')} | {total('silent')} | |")
    lines += ['', '## Every change', '']
    for r in rows:
        for e in r['events']:
            rel = '; '.join(
                (f"side by side, gap {x['gap_h']} h" if x['kind'] == 'side' else
                 f"{x['kind']}, gap {x['gap_h']} h, left offset {x.get('left_offset_h')} h, lines {x.get('lines')}") + f" (h {x['height']:.0f})"
                for x in e['relations'])
            lines.append(f"- {r['scene']}: {e['kind']} of {len(e['words'])} parts {e['words']} at {list(e['bounds'])}: {rel}")
    (out / 'compare.md').write_text('\n'.join(lines) + '\n')
    print('\n'.join(lines[:len(rows) + 3]))
    return rows


def colour(n):
    r, g, b = colorsys.hsv_to_rgb((n * 0.618034) % 1, 0.85, 1)
    return int(r * 255), int(g * 255), int(b * 255), 255


def pictures(args):
    """Group outlines over the supplied page, base and cand side by side, cropped
    to each change (with margin). For a person to look at; no text drawn."""
    from PIL import Image, ImageDraw
    out = Path(args.out)
    for arm in ['base', 'cand']:
        spec = getattr(args, arm + '_run', None)
        if spec:
            run_dir, run_arm = spec.rsplit(':', 1)
            ARMS[arm] = (run_dir, run_arm)
    rows = json.loads((out / 'compare.json').read_text())
    folder = out / 'pictures'
    folder.mkdir(exist_ok=True)
    wanted = set(args.pages.split(',')) if args.pages else None
    for r in rows:
        if not r['events'] or (wanted and r['scene'] not in wanted):
            continue
        p = next(p for p in corpus.PAGES if p['scene'] == r['scene'])
        source = Image.open(p['path']).convert('RGBA')
        drawn = {}
        for arm in ['base', 'cand']:
            _, words, _, _ = load(out, r['scene'], arm)
            image = source.copy()
            image.alpha_composite(Image.new('RGBA', image.size, (0, 0, 0, 110)))
            draw = ImageDraw.Draw(image)
            order = {g: n for n, g in enumerate(sorted({w['group'] for w in words}))}
            for w in words:
                c = colour(order[w['group']])
                x, y, wd, ht = w['box']
                draw.rectangle([x, y, x + wd - 1, y + ht - 1], outline=c, width=2)
                if w['at'] != w['box']:
                    rx, ry, rw, rh = w['at']
                    draw.rectangle([rx, ry, rx + rw - 1, ry + rh - 1], outline=c, width=1)
                if w.get('silent'):
                    draw.line([(x, y), (x + wd - 1, y + ht - 1)], fill=c, width=2)
            drawn[arm] = image
        for n, e in enumerate(r['events']):
            x, y, w, h = e['bounds']
            m = max(40, h // 2)
            box = (max(0, x - m), max(0, y - m), min(source.width, x + w + m), min(source.height, y + h + m))
            a, b = drawn['base'].crop(box), drawn['cand'].crop(box)
            pair = Image.new('RGB', (a.width * 2 + 12, a.height), (255, 255, 255))
            pair.paste(a.convert('RGB'), (0, 0))
            pair.paste(b.convert('RGB'), (a.width + 12, 0))
            pair.save(folder / f"{r['scene']}-{n:02d}-{e['kind']}.png")
        print(r['scene'], len(r['events']))


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='mode', required=True)
    a = sub.add_parser('run')
    a.add_argument('--base', required=True)
    a.add_argument('--cand', required=True)
    a.add_argument('--out', required=True)
    a.add_argument('--groups', default='LEGACY,TUNE')
    a.add_argument('--pages', default='')
    a.add_argument('--per-lease', type=int, default=4)
    c = sub.add_parser('compare')
    c.add_argument('--out', required=True)
    c.add_argument('--base-run', default='', help='RUN_DIR:ARM to take the base arm from another run')
    c.add_argument('--cand-run', default='', help='RUN_DIR:ARM to take the candidate arm from another run')
    p = sub.add_parser('pictures')
    p.add_argument('--out', required=True)
    p.add_argument('--pages', default='')
    p.add_argument('--base-run', default='')
    p.add_argument('--cand-run', default='')
    args = ap.parse_args()
    {'run': run, 'compare': compare, 'pictures': pictures}[args.mode](args)


if __name__ == '__main__':
    main()
