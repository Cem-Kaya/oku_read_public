"""Official re-render scorer for UI council rounds 7-9 (one command, numbers only).

  python -B tools/prototype/rerender_score.py --build B --out O [--baseline A]
         [--reads 6] [--no-latency] [--pictures] [--targets T]
  python -B tools/prototype/rerender_score.py --rescore O

B (and A) are Release build directories that contain the scorer commit
(oku_read_image_diagnostic.exe with OKUREAD_TEST_FIT_REFERENCE support).
O must be a NEW folder under <work>/evidence/ (OKUREAD_WORK_DIR or <repo>/.work).

What it measures, on the four owner targets (rerender-targets/):
 1. Fit of the product's REAL drawn overlay against frozen source ink. Each
    image runs through oku_read_desktop_host.exe offline-image (never-switched
    private desktop, supplied file pixels only, production OCR and native
    raster). Inside the diagnostic the drawn blocks are composed into one
    plane and compared with rerender-targets/reference/<n>-reference.png
    (built from labels.json by rerender_reference.py; renderer-independent).
    Per labelled region and per drawn word: soft IoU, uncovered source ink,
    spill, ink mass ratio, ink colour difference (CIE76 dE).
 2. Phrase grouping: every word's reading group (the same reading_blocks()
    the app's accessibility view uses) against the frozen phrase rectangles
    in labels.json.
 3. Word gaps: rerender_gap_labels.json marks the middle of spaces on the
    supplied source images. Each row contains top, bottom (exclusive) and
    the x coordinates of its word separators. No OCR boxes define them.
    Measure the clear interval through each mark in the reference and bare
    drawn ink, including when OCR joined several words. Older diagnostics
    require --pictures for this metric.
 4. Read latency: oku_read_desktop_host.exe offline-latency, `--reads` reads
    per host (first is cold and not counted), ABBA order per image when
    --baseline is given (base, cand, cand, base), else two candidate hosts.
    total_ms = OCR + native raster preparation of the whole page.
Round 8: a cover of the original letters (decision 0026; --cand-env
OKUREAD_TEST_COVER=1 scores the Settings option) is scored as opacity and ink
separately. Fit IoU, spill, mass and colour then describe the drawn letters
alone; "uncovered" is source ink a person still sees beside ours (not under
the cover's opacity, not under our ink); the Cover table adds hidden source
ink, paper repainted ("cover spill"), and the step between a solid fill and
the source pixel it replaced over plain paper.
The shared GPU lease (Local\\OkuReadPrivateGpuBenchmark-v1) is taken ONCE for
all hosts of a run. No OS capture, no visible window, no input. Rows are
numeric; no recognized text is written. --pictures additionally writes the
supplied file with the overlay composed on it (and the overlay alone) per
image for visual before/after comparison.
"""
import argparse, collections, ctypes as c, hashlib, json, math, os, statistics, subprocess as sp, sys, time
from ctypes import wintypes as w
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import rerender_reference  # noqa: E402

ROOT = Path(os.environ.get('OKUREAD_WORK_DIR') or (HERE.parents[1] / '.work'))
EVIDENCE = ROOT / 'evidence'
TARGETS = EVIDENCE / 'ui-council-20261128/rerender-targets'
# Published scorer run of 68d211c (rounds 1-6, before any round 7 change). A
# --baseline build without the scorer commit takes its fit and grouping rows
# from here; its latency is still measured live (ABBA).
BASELINE_RUN = EVIDENCE / 'ui-council-20261128/r7-opus/baseline-68d211c'
KEEP = {'fit_word', 'fit_region', 'fit_gap', 'fit_outside', 'fit_pictures', 'offline_reading_word', 'offline_reading_group',
        'offline_file_ocr', 'offline_file_render', 'offline_native_coverage', 'offline_reading_digest',
        'host_result', 'offline_reading_timing', 'offline_file_ocr_failure', 'offline_exception_identity', 'latency_iteration', 'latency_setup'}


# ---------------------------------------------------------------- GPU lease
class Lease:
    def __init__(self, status):
        self.k = c.WinDLL('kernel32', use_last_error=True)
        self.k.CreateMutexW.argtypes = [c.c_void_p, w.BOOL, w.LPCWSTR]
        self.k.CreateMutexW.restype = w.HANDLE
        self.k.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]
        self.k.ReleaseMutex.argtypes = [w.HANDLE]
        self.k.CloseHandle.argtypes = [w.HANDLE]
        self.status = status

    def __enter__(self):
        self.h = self.k.CreateMutexW(None, False, 'Local\\OkuReadPrivateGpuBenchmark-v1')
        started = time.monotonic()
        while True:
            r = self.k.WaitForSingleObject(self.h, 60000)
            if r in (0, 0x80):
                self.waited = time.monotonic() - started
                self.status(dict(state='lease_held', wait_s=round(self.waited, 1)))
                return self
            self.status(dict(state='waiting_for_lease', waited_s=round(time.monotonic() - started)))
            if time.monotonic() - started > 4 * 3600:
                raise SystemExit(75)

    def __exit__(self, *a):
        self.k.ReleaseMutex(self.h)
        self.k.CloseHandle(self.h)


def host(build, folder, args, env_extra, timeout_ms=600000):
    folder.mkdir(parents=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith('OKUREAD_TEST_')}
    env.update(env_extra)
    cuda_path = os.environ.get('CUDA_PATH')
    if cuda_path:
        cuda_root = Path(cuda_path)
        cuda_bins = [str(p) for p in (cuda_root / 'bin/x64', cuda_root / 'bin') if p.is_dir()]
        if cuda_bins:
            env['PATH'] = ';'.join(cuda_bins) + ';' + env['PATH']
    cmd = [str(Path(build) / 'oku_read_desktop_host.exe'), str(folder).replace('/', '\\'), str(timeout_ms)] + args
    began = time.monotonic()
    done = sp.run(cmd, env=env, capture_output=True, creationflags=sp.CREATE_NO_WINDOW, timeout=timeout_ms / 1000 + 120)
    rows = []
    for line in (done.stdout + done.stderr).decode('utf-8-sig', errors='replace').splitlines():
        if line.startswith('{'):
            try:
                r = json.loads(line)
            except ValueError:
                continue
            if r.get('event') in KEEP:
                rows.append(r)
    for name in ['driver.jsonl']:  # full numeric log duplicates rows; keep only the filtered set
        (folder / name).unlink(missing_ok=True)
    result = dict(exit_code=done.returncode, seconds=round(time.monotonic() - began, 2), rows=rows)
    (folder / 'rows.json').write_text(json.dumps(result, separators=(',', ':')))
    return result


def has_fit(build):
    return 'OKUREAD_TEST_FIT_REFERENCE'.encode('utf-16-le') in (Path(build) / 'oku_read_image_diagnostic.exe').read_bytes()


def win(p):
    return str(p).replace('/', '\\')


# ---------------------------------------------------------------- scoring
def lab(rgb):
    v = [x / 255 for x in rgb]
    v = [x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in v]
    X = (0.4124 * v[0] + 0.3576 * v[1] + 0.1805 * v[2]) / 0.95047
    Y = 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2]
    Z = (0.0193 * v[0] + 0.1192 * v[1] + 0.9505 * v[2]) / 1.08883
    f = lambda t: t ** (1 / 3) if t > 0.008856 else 7.787 * t + 16 / 116
    return 116 * f(Y) - 16, 500 * (f(X) - f(Y)), 200 * (f(Y) - f(Z))


def delta_e(a, b):
    return math.dist(lab(a), lab(b))


COVER_SUMS = ['hidden', 'fill', 'fill_paper', 'fill_step', 'fill_step_pixels', 'fill_visible', 'seam_step', 'seam_edges', 'seam_visible']


def ratios(r):
    s = max(r['source'], 1e-9)
    out = dict(iou=r['intersection'] / r['union'] if r['union'] > 0 else 0.0, uncovered=r['uncovered'] / s,
               spill=r['spill'] / s, mass=r['drawn'] / s, source_ink=round(r['source'], 1),
               hidden=r.get('hidden', 0.0) / s, cover_spill=r.get('fill_paper', 0.0) / s)
    if r['source_pixels'] >= 4 and r['drawn_pixels'] >= 4:
        out['colour_de'] = delta_e(r['source_rgb'], r['drawn_rgb'])
    return out


def med(values):
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else None


def picture_gaps(reference_path, overlay_path, marks):
    """Compatibility with builds predating numeric fit_gap. Both planes use the same half-ink threshold."""
    import numpy as np
    from PIL import Image
    with Image.open(reference_path) as source, Image.open(overlay_path) as overlay:
        planes = [np.asarray(source.convert('RGBA'))[:, :, 0], np.asarray(overlay.convert('RGBA'))[:, :, 3]]
    def width(plane, x, top, bottom):
        occupied = (plane[top:bottom] >= 128).sum(axis=0) >= max(1, (bottom-top)//16)
        if occupied[x]:
            return 0
        reach = max(8, 2*(bottom-top))
        left = np.flatnonzero(occupied[max(0, x-reach):x])
        right = np.flatnonzero(occupied[x+1:x+reach+1])
        if not len(left) or not len(right):
            return -1
        return int(x + right[0] - (max(0, x-reach) + left[-1]))
    return [dict(event='fit_gap', x=x, top=top, bottom=bottom,
                 source=width(planes[0], x, top, bottom), drawn=width(planes[1], x, top, bottom))
            for x, top, bottom in marks]


def score_gaps(rows):
    pairs = [r for r in rows if r['event'] == 'fit_gap']
    if not pairs:
        return None
    if any(r['source'] <= 0 for r in pairs):
        raise ValueError('A word gap label lacks two source ink edges.')
    measured = [r for r in pairs if r['drawn'] >= 0]
    return dict(pairs=len(pairs), missing=len(pairs)-len(measured), closed=sum(r['drawn']==0 for r in measured),
                mean_absolute_px=statistics.mean(abs(r['source']-r['drawn']) for r in measured) if measured else None,
                pairs_px=[[r['x'], r['top'], r['bottom'], r['source'], r['drawn']] for r in pairs])


def score_fit(rows, spec):
    regions = [r for r in rows if r['event'] == 'fit_region']
    words = [r for r in rows if r['event'] == 'fit_word']
    outside = next((r for r in rows if r['event'] == 'fit_outside'), None)
    if outside is None:
        raise SystemExit('no fit rows: the build lacks the scorer commit (cherry-pick it and rebuild)')
    per_region = {}
    total = collections.Counter()
    for r in regions:
        name = spec['regions'][r['region'] - 1]['id']
        per_region[name] = ratios(r)
        for k in ['source', 'drawn', 'intersection', 'union', 'uncovered', 'spill']:
            total[k] += r[k]
        for k in COVER_SUMS:
            total[k] += r.get(k, 0)
    s = max(total['source'], 1e-9)
    image = dict(iou=total['intersection'] / max(total['union'], 1e-9), uncovered=total['uncovered'] / s,
                 spill=total['spill'] / s, mass=total['drawn'] / s,
                 hidden=total['hidden'] / s, cover_spill=total['fill_paper'] / s, fill=round(total['fill'], 1),
                 fill_step=total['fill_step'] / total['fill_step_pixels'] if total['fill_step_pixels'] else None,
                 fill_visible=total['fill_visible'] / total['fill_step_pixels'] if total['fill_step_pixels'] else None,
                 fill_step_pixels=total['fill_step_pixels'],
                 seam_step=total['seam_step'] / total['seam_edges'] if total['seam_edges'] else None,
                 seam_visible=total['seam_visible'] / total['seam_edges'] if total['seam_edges'] else None,
                 seam_edges=total['seam_edges'])
    labelled = [r for r in words if r['region'] and r['known'] * 2 >= r['pixels'] and r['source'] >= 4]
    per_word = [dict(ratios(r), height=r['box'][3], drawing=r['drawing']) for r in labelled]
    des = [x['colour_de'] for x in per_word if 'colour_de' in x]
    bins = {}
    for name, lo, hi in [('small (<16 px)', 0, 16), ('medium (16-40 px)', 16, 41), ('large (>40 px)', 41, 10 ** 9)]:
        part = [x for x in per_word if lo <= x['height'] < hi]
        bins[name] = dict(words=len(part), iou=med(x['iou'] for x in part), mass=med(x['mass'] for x in part))
    word = dict(drawn=len(words), labelled=len(labelled),
                approximate=sum(r['drawing'] in (4, 5) for r in words),
                approximate_labelled=sum(r['drawing'] in (4, 5) for r in labelled),
                iou=med(x['iou'] for x in per_word), mass=med(x['mass'] for x in per_word),
                uncovered=med(x['uncovered'] for x in per_word), spill=med(x['spill'] for x in per_word),
                colour_de=med(des), wrong_colour=sum(d > 25 for d in des), colour_words=len(des), by_height=bins)
    out = dict(drawn_alpha_outside_labels=round(outside['drawn'], 1), strong_pixels_outside_labels=outside['strong_pixels'],
               drawn_words_outside_labels=sum(1 for r in words if not r['region']),
               fill_outside_labels=round(outside.get('fill', 0.0), 1), cover_mode=outside.get('cover', 0))
    return dict(image=image, words=word, regions=per_region, outside=out)


def score_weights(rows, spec):
    """Round 10 (Neon's line): weight along a drawn row, from the drawn words'
    weight tiers (0 Regular, 1 Semibold, 2 Bold, 3 Black). The drawn words of one
    labelled region are put in rows (a word joins the first row whose first word
    it overlaps vertically by at least half the smaller height) and ordered by x;
    a 'weight break' is two neighbouring words of a row drawn in different tiers.
    A run of same-style words drawn in one weight has none; real emphasis (a bold
    name before a grey handle) is one break per row. Tiers counts the region's
    drawn words per tier."""
    words = [r for r in rows if r['event'] == 'fit_word' and r['region'] and 'weight_tier' in r]
    out = {}
    for number, region in enumerate(spec['regions'], 1):
        mine = sorted((r for r in words if r['region'] == number), key=lambda r: (r['box'][1] + r['box'][3] / 2, r['box'][0]))
        lines_ = []
        for r in mine:
            y0, h_ = r['box'][1], r['box'][3]
            for line in lines_:
                first = line[0]['box']
                if (min(y0 + h_, first[1] + first[3]) - max(y0, first[1])) * 2 >= min(h_, first[3]):
                    line.append(r)
                    break
            else:
                lines_.append([r])
        breaks = mixed = 0
        for line in lines_:
            line.sort(key=lambda r: r['box'][0])
            b = sum(a['weight_tier'] != c['weight_tier'] for a, c in zip(line, line[1:]))
            breaks += b
            mixed += b > 0
        tiers = collections.Counter(r['weight_tier'] for r in mine)
        out[region['id']] = dict(rows=len(lines_), mixed_rows=mixed, breaks=breaks,
                                 tiers=[tiers.get(t, 0) for t in range(4)])
    return out


def brightness_mass(targets, run, arm, labels):
    """Round 10 (Neon's line): brightness mass per labelled region, from the
    arm's composite pictures, for arms drawn with the cover on (the original
    letters are hidden, so the picture holds only our letters). For a region of
    light ink: sum of max(0, L - paper) over the composite divided by the same
    sum over the source (L = sRGB luma, paper = the region's 10th percentile of
    source luma); dark ink mirrors it (paper = 90th percentile). This is the
    weight a viewer compares: unlike 'mass' (drawn alpha against a reference
    that counts an anti-aliased pixel as full ink from 80% of the region's ink
    level), it does not reward over-heavy small grey text. Regions labelled by
    ink colour (over a photo, coloured display text) are left out. None when
    the arm has no pictures."""
    import numpy as np
    from PIL import Image
    out = {}
    weights = np.array([0.299, 0.587, 0.114])
    for key, spec in labels['images'].items():
        picture = run / arm / f'image-{key}' / 'pictures' / 'composite.png'
        if not picture.exists():
            return None
        src = np.asarray(Image.open(targets / spec['file']).convert('RGB')).astype(np.float64) @ weights
        comp = np.asarray(Image.open(picture).convert('RGB')).astype(np.float64) @ weights
        keep = np.ones(src.shape, bool)
        for x0, y0, x1, y1 in spec.get('ignore', []):
            keep[y0:y1, x0:x1] = False
        regions, total_s, total_d = {}, 0.0, 0.0
        for region in spec['regions']:
            if 'polarity' not in region:
                continue
            x0, y0, x1, y1 = region['rect']
            s, d, k = src[y0:y1, x0:x1], comp[y0:y1, x0:x1], keep[y0:y1, x0:x1]
            if region['polarity'] == 'light':
                paper = np.percentile(s[k], 10)
                ms, md = np.clip(s - paper, 0, None)[k].sum(), np.clip(d - paper, 0, None)[k].sum()
            else:
                paper = np.percentile(s[k], 90)
                ms, md = np.clip(paper - s, 0, None)[k].sum(), np.clip(paper - d, 0, None)[k].sum()
            if ms > 0:
                regions[region['id']] = md / ms
                total_s += ms
                total_d += md
        out[key] = dict(regions=regions, image=total_d / total_s if total_s else None,
                        error=statistics.mean(abs(1 - v) for v in regions.values()) if regions else None)
    return out


def centre(r):
    # A displaced drawing is read at its source box (round 7 'reading' field).
    x, y, w_, h_ = r.get('reading') or (r['x'], r['y'], r['width'], r['height'])
    return x + w_ / 2, y + h_ / 2


def inside(pt, b):
    return b[0] <= pt[0] < b[2] and b[1] <= pt[1] < b[3]


def score_groups(rows, spec):
    words = [r for r in rows if r['event'] == 'offline_reading_word']
    result = {}
    for phrase in spec['phrases']:
        rect, box = phrase['rect'], phrase.get('container', phrase['rect'])
        mine = [r for r in words if inside(centre(r), rect)]
        groups = {r['group'] for r in mine}
        foreign = sum(1 for r in words if r['group'] in groups and not inside(centre(r), box))
        result[phrase['id']] = dict(words=len(mine), groups=len(groups), foreign=foreign,
                                    whole=bool(mine) and len(groups) == 1 and foreign == 0)
    return result


def score_latency(runs):
    cells = collections.defaultdict(list)
    for r in runs:
        it = [x for x in r['rows'] if x['event'] == 'latency_iteration']
        for x in it[1:]:
            cells[r['arm']].append(x)
    out = {}
    for arm, xs in cells.items():
        out[arm] = dict(n=len(xs), total_ms=med(x['total_ms'] for x in xs), ocr_ms=med(x['ocr_ms'] for x in xs),
                        render_ms=med(x['render_ms'] for x in xs), ink_ms=med(x['ink_ms'] for x in xs),
                        drawn_words=med(x['drawn_words'] for x in xs),
                        content=sorted({x['content_sha256'] for x in xs}))
    if 'base' in out and 'cand' in out:
        out['added_ms'] = {k: out['cand'][k] - out['base'][k] for k in ['total_ms', 'ocr_ms', 'render_ms', 'ink_ms']}
        out['same_ocr_content'] = out['cand']['content'] == out['base']['content']
    for arm in ['base', 'cand']:
        if arm in out:
            out[arm]['content_digests'] = len(out[arm].pop('content'))
    return out


def summarize(out, labels):
    data = json.loads((out / 'runs.json').read_text())
    score = dict(labels_sha256=data['identity']['labels_sha256'], arms={})
    for arm, images in data['fit'].items():
        per = {}
        for key, run in images.items():
            spec = labels['images'][key]
            timing = next((r for r in run['rows'] if r['event'] == 'offline_reading_timing'), None)
            per[key] = dict(fit=score_fit(run['rows'], spec), groups=score_groups(run['rows'], spec), gaps=score_gaps(run['rows']),
                            weights=score_weights(run['rows'], spec),
                            reading_blocks_us=timing and timing['reading_blocks_us'],
                            ocr=next((dict(words=r['words'], readable=r['readable_words']) for r in run['rows'] if r['event'] == 'offline_file_ocr' and r['curved_enabled']), None))
        phrases = [p for v in per.values() for p in v['groups'].values()]
        headline = dict(
            fit_iou=statistics.mean(v['fit']['image']['iou'] for v in per.values()),
            uncovered=statistics.mean(v['fit']['image']['uncovered'] for v in per.values()),
            spill=statistics.mean(v['fit']['image']['spill'] for v in per.values()),
            mass=statistics.mean(v['fit']['image']['mass'] for v in per.values()),
            word_iou=statistics.mean(v['fit']['words']['iou'] for v in per.values()),
            wrong_colour_words=sum(v['fit']['words']['wrong_colour'] for v in per.values()),
            hidden=statistics.mean(v['fit']['image']['hidden'] for v in per.values()),
            cover_spill=statistics.mean(v['fit']['image']['cover_spill'] for v in per.values()),
            whole_phrases=f"{sum(p['whole'] for p in phrases)}/{len(phrases)}",
            whole_phrase_count=sum(p['whole'] for p in phrases), phrases=len(phrases),
            weight_breaks=sum(w['breaks'] for v in per.values() for w in v['weights'].values()),
            mixed_weight_rows=sum(w['mixed_rows'] for v in per.values() for w in v['weights'].values()))
        score['arms'][arm] = dict(headline=headline, images=per)
    if data.get('latency'):
        score['latency'] = {key: score_latency(runs) for key, runs in data['latency'].items()}
        if all('added_ms' in v for v in score['latency'].values()):
            score['latency_added_ms_mean'] = {k: statistics.mean(v['added_ms'][k] for v in score['latency'].values())
                                              for k in ['total_ms', 'ocr_ms', 'render_ms', 'ink_ms']}
    if data['identity'].get('fit_rows_from'):
        score['fit_rows_from'] = data['identity']['fit_rows_from']
    # Round 10: brightness mass for arms drawn with the cover on (pictures needed).
    covered_env = {'cand': data['identity'].get('cand_env', {}), 'base': data['identity'].get('base_env', {})}
    for arm in score['arms']:
        if covered_env.get(arm, {}).get('OKUREAD_TEST_COVER') == '1' and not data['identity'].get('fit_rows_from', {}).get(arm):
            b = brightness_mass(TARGETS, out, arm, labels)
            if b:
                score.setdefault('brightness', {})[arm] = b
    (out / 'score.json').write_text(json.dumps(score, indent=1), encoding='utf-8')
    (out / 'score.md').write_text(report(score, labels), encoding='utf-8')
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    print(report(score, labels))
    return score


def f3(v):
    return '—' if v is None else f'{v:.3f}'


def brightness_report(brightness, labels):
    names = {k: v['file'].split('.')[0] for k, v in labels['images'].items()}
    lines = ['', '## Brightness mass, cover on (drawn brightness over source brightness; 1.000 = the source\'s weight)', '',
             'Arms drawn with the cover only (the original letters are hidden). Regions labelled by ink colour are left out. '
             'Error = mean |1 - region value| over the image\'s regions.', '',
             '| Image | Arm | Pooled | Error |', '|---|---|---|---|']
    for key in labels['images']:
        for arm, b in brightness.items():
            if key in b:
                lines.append(f"| {names[key]} | {arm} | {f3(b[key]['image'])} | {f3(b[key]['error'])} |")
    for arm, b in brightness.items():
        errors = [v['error'] for v in b.values() if v['error'] is not None]
        lines.append(f"| mean of images | {arm} | | {f3(statistics.mean(errors)) if errors else '—'} |")
    lines.append('')
    for key, spec in labels['images'].items():
        cells = {}
        for arm, b in brightness.items():
            for region, value in b.get(key, {}).get('regions', {}).items():
                cells.setdefault(region, []).append(f'{arm} {value:.3f}')
        if cells:
            lines.append(f"- {names[key]}")
            lines += [f"  - {region}: " + '; '.join(v) for region, v in cells.items()]
    return lines


def report(score, labels):
    names = {k: v['file'].split('.')[0] for k, v in labels['images'].items()}
    lines = ['# Re-render score', '', f"labels sha256 {score['labels_sha256'][:12]}", '']
    for arm, source in score.get('fit_rows_from', {}).items():
        lines += [f"Fit and grouping rows of arm '{arm}' come from the published run {source['run']} (its build lacks the scorer commit); its latency was measured live.", '']
    arms = list(score['arms'])
    lines += ['| Arm | Fit IoU (mean of images) | Uncovered | Spill | Ink mass | Word IoU (median, mean of images) | Wrong-colour words (dE>25) | Whole phrases |',
              '|---|---|---|---|---|---|---|---|']
    for arm in arms:
        h = score['arms'][arm]['headline']
        lines.append(f"| {arm} | {f3(h['fit_iou'])} | {f3(h['uncovered'])} | {f3(h['spill'])} | {f3(h['mass'])} | {f3(h['word_iou'])} | {h['wrong_colour_words']} | {h['whole_phrases']} |")
    lines += ['', '| Image | Arm | Fit IoU | Uncovered | Spill | Mass | Words drawn / labelled / approx. | Word IoU | Word mass | dE median | Wrong colour | Drawn alpha outside labels | Whole phrases |',
              '|---|---|---|---|---|---|---|---|---|---|---|---|---|']
    for key in labels['images']:
        for arm in arms:
            v = score['arms'][arm]['images'].get(key)
            if not v:
                continue
            i, wd, g = v['fit']['image'], v['fit']['words'], v['groups']
            lines.append(f"| {names[key]} | {arm} | {f3(i['iou'])} | {f3(i['uncovered'])} | {f3(i['spill'])} | {f3(i['mass'])} | "
                         f"{wd['drawn']} / {wd['labelled']} / {wd['approximate']} | {f3(wd['iou'])} | {f3(wd['mass'])} | "
                         f"{'—' if wd['colour_de'] is None else round(wd['colour_de'], 1)} | {wd['wrong_colour']}/{wd['colour_words']} | "
                         f"{v['fit']['outside']['drawn_alpha_outside_labels']:.0f} | {sum(p['whole'] for p in g.values())}/{len(g)} |")
    if any(v.get('gaps') for arm in arms for v in score['arms'][arm]['images'].values()):
        lines += ['', '## Word spacing', '',
                  'At each source-labelled word separator, count clear columns between the flanking strokes. '
                  'Ink at the source midpoint closes the gap. Columns need half-opacity ink on at least one '
                  'sixteenth of the sampled row height (rounded down, minimum one pixel). '
                  'Missing means a flanking word was absent within two row heights (minimum eight pixels). '
                  'Absolute error includes closed gaps and excludes missing pairs, reported separately. '
                  'The JSON contains x, top, bottom, source width and drawn width for every pair.', '',
                  '| Image | Arm | Pairs | Mean absolute error (px) | Closed | Missing |','|---|---|---|---|---|---|']
        for key in labels['images']:
            for arm in arms:
                gap = score['arms'][arm]['images'].get(key, {}).get('gaps')
                if gap:
                    lines.append(f"| {names[key]} | {arm} | {gap['pairs']} | {f3(gap['mean_absolute_px'])} | {gap['closed']} | {gap['missing']} |")
    covered = [arm for arm in arms if any(v['fit']['image']['fill'] > 0 for v in score['arms'][arm]['images'].values())]
    if covered:
        lines += ['', '## Cover (opacity apart from ink; decision 0026)', '',
                  'Uncovered = source ink still visible beside ours; hidden = source ink under the cover; '
                  'cover spill = paper repainted (relative to source ink); fill step = largest channel difference '
                  'between a solid fill and the source pixel it replaced over plain paper (mean levels; share above 12; includes '
                  'anti-aliased fringe rightly erased); seam = step between a fill pixel and its untouched plain-paper '
                  'neighbour, the patch edge a viewer sees (mean levels; share above 12; edges).', '',
                  '| Image | Arm | Uncovered | Hidden | Cover spill | Fill step | Steps > 12 | Seam | Seams > 12 | Seam edges | Fill outside labels |',
                  '|---|---|---|---|---|---|---|---|---|---|---|']
        for key in labels['images']:
            for arm in covered:
                v = score['arms'][arm]['images'].get(key)
                if not v:
                    continue
                i = v['fit']['image']
                lines.append(f"| {names[key]} | {arm} | {f3(i['uncovered'])} | {f3(i['hidden'])} | {f3(i['cover_spill'])} | "
                             f"{'—' if i['fill_step'] is None else round(i['fill_step'], 1)} | {f3(i['fill_visible'])} | "
                             f"{'—' if i.get('seam_step') is None else round(i['seam_step'], 1)} | {f3(i.get('seam_visible'))} | {i.get('seam_edges', 0)} | "
                             f"{v['fit']['outside'].get('fill_outside_labels', 0):.0f} |")
        for arm in covered:
            h = score['arms'][arm]['headline']
            lines.append(f"| mean of images | {arm} | {f3(h['uncovered'])} | {f3(h['hidden'])} | {f3(h['cover_spill'])} | | | | | | |")
    lines += ['', '## Regions (fit IoU / uncovered / mass / dE)', '']
    for key, spec in labels['images'].items():
        lines.append(f"- {names[key]}")
        for region in spec['regions']:
            cells = []
            for arm in arms:
                r = score['arms'][arm]['images'].get(key, {}).get('fit', {}).get('regions', {}).get(region['id'])
                if r:
                    de = r.get('colour_de')
                    cells.append(f"{arm} {r['iou']:.3f} / {r['uncovered']:.3f} / {r['mass']:.3f} / {'—' if de is None else round(de, 1)}")
            lines.append(f"  - {region['id']}: " + '; '.join(cells))
    if all('weights' in v for arm in arms for v in score['arms'][arm]['images'].values()):
        lines += ['', '## Weight along rows (rows / rows drawn in mixed weights / weight breaks / words per tier R-S-B-K)', '',
                  'A weight break is two neighbouring drawn words of one row, inside one labelled region, drawn in '
                  'different weight tiers. Same-style runs should have none; real emphasis (a bold name before a grey '
                  'handle) is one per row.', '',
                  '| Arm | Weight breaks (all regions) | Rows drawn in mixed weights |', '|---|---|---|']
        for arm in arms:
            h = score['arms'][arm]['headline']
            lines.append(f"| {arm} | {h.get('weight_breaks', '—')} | {h.get('mixed_weight_rows', '—')} |")
        lines.append('')
        for key, spec in labels['images'].items():
            lines.append(f"- {names[key]}")
            for region in spec['regions']:
                cells = []
                for arm in arms:
                    wt = score['arms'][arm]['images'].get(key, {}).get('weights', {}).get(region['id'])
                    if wt and wt['rows']:
                        cells.append(f"{arm} {wt['rows']} / {wt['mixed_rows']} / {wt['breaks']} / {'-'.join(map(str, wt['tiers']))}")
                if cells:
                    lines.append(f"  - {region['id']}: " + '; '.join(cells))
    if score.get('brightness'):
        lines += brightness_report(score['brightness'], labels)
    lines += ['', '## Phrases (groups / foreign words / whole)', '']
    for key, spec in labels['images'].items():
        for phrase in spec['phrases']:
            cells = []
            for arm in arms:
                p = score['arms'][arm]['images'].get(key, {}).get('groups', {}).get(phrase['id'])
                if p:
                    cells.append(f"{arm} {p['groups']} / {p['foreign']} / {'whole' if p['whole'] else 'split'} ({p['words']} words)")
            lines.append(f"- {names[key]} — {phrase['id']}: " + '; '.join(cells))
    if score.get('latency'):
        lines += ['', '## Read latency (warm median ms; first read of each host not counted)', '',
                  '| Image | Arm | n | total (OCR + raster) | OCR | ink stage | raster preparation |', '|---|---|---|---|---|---|---|']
        for key, v in score['latency'].items():
            for arm in ['base', 'cand']:
                if arm in v:
                    x = v[arm]
                    lines.append(f"| {names[key]} | {arm} | {x['n']} | {x['total_ms']:.1f} | {x['ocr_ms']:.1f} | {x['ink_ms']:.2f} | {x['render_ms']:.1f} |")
            if 'added_ms' in v:
                a = v['added_ms']
                lines.append(f"| {names[key]} | added | | {a['total_ms']:+.1f} | {a['ocr_ms']:+.1f} | {a['ink_ms']:+.2f} | {a['render_ms']:+.1f} |")
        if score.get('latency_added_ms_mean'):
            a = score['latency_added_ms_mean']
            lines.append(f"| mean of images | added | | {a['total_ms']:+.1f} | {a['ocr_ms']:+.1f} | {a['ink_ms']:+.2f} | {a['render_ms']:+.1f} |")
    return '\n'.join(lines) + '\n'


# ---------------------------------------------------------------- driver
def main():
    p = argparse.ArgumentParser()
    p.add_argument('--build')
    p.add_argument('--baseline')
    p.add_argument('--out')
    p.add_argument('--targets', default=str(TARGETS))
    p.add_argument('--reads', type=int, default=6)
    p.add_argument('--no-latency', action='store_true')
    p.add_argument('--pictures', action='store_true')
    p.add_argument('--rescore')
    p.add_argument('--cand-env', action='append', default=[], metavar='NAME=VALUE',
                   help='private OKUREAD_TEST_ switch for the candidate hosts only (fit and latency), e.g. '
                        'OKUREAD_TEST_COVER=1; recorded in runs.json')
    p.add_argument('--base-env', action='append', default=[], metavar='NAME=VALUE',
                   help='private OKUREAD_TEST_ switch for baseline fit and latency hosts')
    p.add_argument('--baseline-run', default=str(BASELINE_RUN),
                   help='scorer run whose cand fit rows stand in for a baseline build without the scorer commit')
    p.add_argument('--brightness', action='append', default=[], metavar='RUN',
                   help='read-only: print the cover-on brightness mass of earlier runs\' candidate arms (writes nothing)')
    o = p.parse_args()
    targets = Path(o.targets)
    labels = json.loads((targets / 'labels.json').read_text(encoding='utf-8'))
    if o.brightness:
        table = {}
        for run in o.brightness:
            env = json.loads((Path(run) / 'runs.json').read_text())['identity'].get('cand_env', {})
            if env.get('OKUREAD_TEST_COVER') != '1':
                raise SystemExit(f'{run}: candidate arm was not drawn with the cover')
            b = brightness_mass(targets, Path(run), 'cand', labels)
            if not b:
                raise SystemExit(f'{run}: no pictures')
            table[Path(run).parent.name + '/' + Path(run).name] = b
        sys.stdout.reconfigure(encoding='utf-8', errors='replace')
        print('\n'.join(brightness_report(table, labels)))
        return
    if o.rescore:
        summarize(Path(o.rescore), labels)
        return
    out = Path(o.out).resolve()
    if not str(out).lower().startswith(str(EVIDENCE.resolve()).lower()):
        raise SystemExit('--out must be under ' + str(EVIDENCE))
    if not has_fit(o.build):
        raise SystemExit('--build lacks the scorer commit (no OKUREAD_TEST_FIT_REFERENCE in its image diagnostic): cherry-pick it and rebuild')
    out.mkdir(parents=True)
    # The frozen references must still be the ones the labels produce.
    for key, spec in labels['images'].items():
        import numpy as np
        from PIL import Image
        frozen = np.asarray(Image.open(targets / 'reference' / f'{key}-reference.png').convert('RGBA'))
        if not np.array_equal(frozen, rerender_reference.build(targets, key, spec)):
            raise SystemExit(f'reference {key} differs from labels.json: rebuild with rerender_reference.py')
    builds = {'cand': Path(o.build)} | ({'base': Path(o.baseline)} if o.baseline else {})
    cand_env = dict(item.split('=', 1) for item in o.cand_env)
    base_env = dict(item.split('=', 1) for item in o.base_env)
    if base_env and not o.baseline:
        raise SystemExit('--base-env requires --baseline')
    if any(not name.startswith('OKUREAD_TEST_') for name in cand_env | base_env):
        raise SystemExit('scorer environment options take OKUREAD_TEST_ names only')
    digest = lambda q: hashlib.sha256(Path(q).read_bytes()).hexdigest()
    gap_file = HERE / 'rerender_gap_labels.json'
    gap_labels = json.loads(gap_file.read_text())
    probes = {}
    for key, spec in labels['images'].items():
        record = gap_labels.get(spec['file'])
        if record and record['sha256'] == digest(targets / spec['file']):
            probes[key] = [(x, top, bottom) for top, bottom, *xs in record['rows'] for x in xs]
    identity = dict(labels_sha256=digest(targets / 'labels.json'),
                    gap_labels_sha256=digest(gap_file),
                    references={k: digest(targets / 'reference' / f'{k}-reference.png') for k in labels['images']},
                    builds={arm: dict(path=str(b), **{x: digest(b / x) for x in ['oku_read_image_diagnostic.exe', 'oku_read_desktop_host.exe']})
                            for arm, b in builds.items()},
                    reads=o.reads, pictures=o.pictures, cand_env=cand_env, base_env=base_env)
    status_path = out / 'status.json'
    status = lambda d: status_path.write_text(json.dumps(d))
    data = dict(identity=identity, fit={}, latency={})
    save = lambda: (out / 'runs.json').write_text(json.dumps(data, separators=(',', ':')))
    with Lease(status) as lease:
        identity['lease_wait_s'] = round(lease.waited, 1)
        for arm, build in builds.items():
            if not has_fit(build):
                if base_env:
                    raise SystemExit('baseline fit rows from a frozen run cannot apply --base-env')
                frozen = json.loads((Path(o.baseline_run) / 'runs.json').read_text())
                data['fit'][arm] = frozen['fit']['cand']
                identity['fit_rows_from'] = {arm: dict(run=str(o.baseline_run), build=frozen['identity']['builds']['cand'])}
                save()
                continue
            data['fit'][arm] = {}
            for key, spec in labels['images'].items():
                folder = out / arm / f'image-{key}'
                env = {'OKUREAD_TEST_FIT_REFERENCE': win(targets / 'reference' / f'{key}-reference.png')}
                env.update(cand_env if arm == 'cand' else base_env)
                marks = probes.get(key, [])
                if marks:
                    env['OKUREAD_TEST_FIT_GAPS'] = ' '.join(str(n) for mark in marks for n in mark)
                if o.pictures:
                    (folder / 'pictures').mkdir(parents=True)
                    env['OKUREAD_TEST_FIT_PICTURES'] = win(folder / 'pictures')
                w_, h_ = spec['size']
                status(dict(state='fit', arm=arm, image=key))
                if o.pictures:
                    run_folder = folder / 'run'
                else:
                    run_folder = folder
                r = host(build, run_folder, ['offline-image', win(targets / spec['file']), '0', '0', str(w_), str(h_), 'zzzz'], env)
                if r['exit_code']:
                    raise SystemExit(f'{arm} image {key}: host exit {r["exit_code"]} (see {run_folder})')
                if marks and not any(row['event']=='fit_gap' for row in r['rows']) and o.pictures:
                    # Old diagnostics export the total overlay in a picture. If it contains paper,
                    # replay with the same build and bare letters under the same GPU lease.
                    pic = folder / 'pictures'
                    if any(row.get('cover') for row in r['rows'] if row['event']=='fit_outside'):
                        pic = folder / 'gap-ink' / 'pictures'
                        pic.mkdir(parents=True)
                        bare_env = dict(env, OKUREAD_TEST_COVER='0', OKUREAD_TEST_FIT_PICTURES=win(pic))
                        bare = host(build, pic.parent / 'run', ['offline-image', win(targets / spec['file']), '0', '0', str(w_), str(h_), 'zzzz'], bare_env)
                        if bare['exit_code'] or any(row.get('cover') for row in bare['rows'] if row['event']=='fit_outside'):
                            raise SystemExit('Could not measure the baseline bare-letter gaps.')
                    r['rows'] += picture_gaps(targets / 'reference' / f'{key}-reference.png', pic / 'overlay.png', marks)
                    (run_folder / 'rows.json').write_text(json.dumps(r, separators=(',', ':')))
                if marks and (o.pictures or any(row['event']=='fit_gap' for row in r['rows'])):
                    if [(row['x'], row['top'], row['bottom']) for row in r['rows'] if row['event']=='fit_gap'] != marks:
                        raise SystemExit('Incomplete word gap measurements.')
                data['fit'][arm][key] = r
                save()
        if not o.no_latency:
            order = ['base', 'cand', 'cand', 'base'] if 'base' in builds else ['cand', 'cand']
            for key, spec in labels['images'].items():
                runs = []
                for n, arm in enumerate(order):
                    w_, h_ = spec['size']
                    status(dict(state='latency', arm=arm, image=key, host=n))
                    r = host(builds[arm], out / 'latency' / f'image-{key}-{n}-{arm}',
                             ['offline-latency', win(targets / spec['file']), '0', '0', str(w_), str(h_), str(o.reads)],
                             {'OKUREAD_TEST_VERIFIED_CACHE': '0'} | (cand_env if arm == 'cand' else base_env))
                    if r['exit_code']:
                        raise SystemExit(f'latency {arm} image {key}: host exit {r["exit_code"]}')
                    runs.append(dict(arm=arm, rows=r['rows']))
                data['latency'][key] = runs
                save()
    status(dict(state='finished', lease_wait_s=identity['lease_wait_s']))
    save()
    summarize(out, labels)


if __name__ == '__main__':
    main()
