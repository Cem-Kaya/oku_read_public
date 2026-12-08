"""Bounded offline image-file reproduction; stores numeric evidence only."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import uuid
import math

ROOT = Path(os.environ.get("OKUREAD_WORK_DIR") or (Path(__file__).resolve().parents[2] / ".work"))
parser = argparse.ArgumentParser()
parser.add_argument("--build-directory", type=Path, required=True)
parser.add_argument("--image", type=Path, required=True)
parser.add_argument("--rect", type=int, nargs=4, required=True)
parser.add_argument("--expect", action="append", default=[])
parser.add_argument("--expected-box", type=int, nargs=5, action="append", default=[], metavar=('INDEX','X','Y','WIDTH','HEIGHT'))
parser.add_argument("--require-locations", action="store_true")
parser.add_argument("--private-render", action="store_true")
parser.add_argument("--require-expected", action="store_true")
parser.add_argument("--require-readable", action="store_true")
args = parser.parse_args()
if any(not 0<=box[0]<len(args.expect) or min(box[3:])<1 or min(box[1:3])<0 for box in args.expected_box):
    parser.error('Expected boxes need a valid reference index and a positive source rectangle')
if args.require_locations and (not args.expected_box or not args.private_render):
    parser.error('Location qualification needs explicit independent source boxes and native memory rendering')
build, source = args.build_directory.resolve(), args.image.resolve()
if not str(build).lower().startswith(str(ROOT / "build").lower() + "\\"):
    parser.error("Use the private OkuRead build root")
if not source.is_file() or source.suffix.lower() != ".png":
    parser.error("Provide the owner-supplied PNG fixture")
binary = build / "oku_read_image_diagnostic.exe"
host = build / "oku_read_desktop_host.exe"
probe = subprocess.run([str(binary), "--self-test"], capture_output=True,
                       creationflags=subprocess.CREATE_NO_WINDOW, timeout=10)
if probe.returncode != 0 or json.loads(probe.stdout).get("passed") is not True:
    raise SystemExit("The window-free file decoder must pass its self-test first")
run = ROOT / "evidence" / ("offline-image-" + uuid.uuid4().hex)
run.mkdir()
try:
    command = ([str(host), str(run), "60000", "offline-image"] if args.private_render
               else [str(binary), "--image"])
    command += [str(source), *map(str, args.rect), *args.expect]
    process = subprocess.run(command,
                             capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW,
                             timeout=70 if args.private_render else 60, cwd=run)
    allowed = {"curved_enabled", "width", "height", "words", "readable_words",
               "eligible_replacement_words", "curved_words", "geometry_refusals", "ink_fitted",
               "elapsed_ms", "detector_calls", "recognizer_calls", "expected_tokens",
               "matched_tokens", "placed_tokens", "complete", "stage", "planned_words",
               "surviving_known_tokens", "alpha_pixels", "preparation_ms", "native_drawing"}
    rows = []
    native_rows=[]
    stages=[]
    geometry=[]
    final_geometry=[]
    drawing_guards=[]
    coverage=[]
    expected_token_results=[]
    detection_geometry=[]
    expected_boxes=[]
    isolation = None
    for line in process.stdout.splitlines():
        if not line.startswith(b"{"):
            continue
        item = json.loads(line)
        if item.get('event') in ('offline_native_expected_box','offline_drawn_expected_box') and len(expected_boxes)<2048:
            keys=('curved_enabled','index','x','y','width','height','drawable')
            fields=set(item)
            if (fields in ({'event',*keys},{'event',*keys,'raw_index'}) and
                ('raw_index' not in item or type(item['raw_index']) is int and 0<=item['raw_index']<=0xffffffff) and
                all(type(item.get(k)) in (bool,int) for k in keys) and
                0<=item['index']<len(args.expect) and min(item['width'],item['height'])>0):
                expected_boxes.append({**{key:item[key] for key in keys},'kind':'drawn' if item['event']=='offline_drawn_expected_box' else 'reading'})
        if item.get('event')=='offline_detection_geometry' and len(detection_geometry)<1024:
            keys=('curved_enabled','collected','edge','score')
            if (set(item)=={'event',*keys,'quad'} and all(type(item.get(k)) in (bool,int,float) for k in keys) and
                isinstance(item.get('quad'),list) and len(item['quad'])==8 and all(type(v) in (int,float) and math.isfinite(v) for v in item['quad'])):
                detection_geometry.append({key:item[key] for key in (*keys,'quad')})
        if item.get('event')=='offline_native_coverage':
            keys=('curved_enabled','recognized_words','displayed_words','uncertain_words','geometry_words','ink_words',
                  'curved_words','rotated_words','unsupported_token_words','invalid_box_words','overlap_words','budget_words','reading_only_words')
            if set(item)=={'event',*keys} and all(type(item.get(k)) in (bool,int) for k in keys):
                coverage.append({key:item[key] for key in keys})
        if item.get('event')=='offline_expected_token':
            keys=('curved_enabled','index','recognized','readable','drawable','positioned')
            if set(item)=={'event',*keys} and all(type(item.get(k)) in (bool,int) for k in keys) and 0<=item['index']<len(args.expect):
                expected_token_results.append({key:item[key] for key in keys})
        if item.get("event") == "host_result":
            isolation = {key: item.get(key) for key in ("passed", "host_desktop_leaks", "residual_processes",
                                                       "private_windows_after_exit", "desktop_destroyed")}
        if item.get('event')=='offline_native_reading':
            keys=('curved_enabled','flat_fallback_regions','flat_fallback_crops','readable_matched_tokens','native_readable_words','native_readable_matched_tokens','native_invalid_box_words')
            if set(item)=={'event',*keys,'images_saved','recognized_text_saved'} and all(type(item[k]) in (bool,int) for k in keys):
                native_rows.append({key:item[key] for key in keys})
        if item.get('event')=='offline_recognition_stages':
            keys=('curved_enabled','primary_words','fallback_words','primary_matches','fallback_matches')
            if all(type(item.get(k)) in (bool,int) for k in keys):
                stages.append({key:item[key] for key in keys})
        if item.get('event')=='offline_recognition_geometry' and len(geometry)<1024:
            scalars=('curved_enabled','fallback','characters','confidence','verification','valid_width')
            if (all(type(item.get(k)) in (bool,int,float) for k in scalars) and
                all(isinstance(item.get(k),list) and len(item[k])==8 and
                    all(type(v) in (int,float) and math.isfinite(v) for v in item[k]) for k in ('crop','word'))):
                geometry.append({key:item[key] for key in (*scalars,'crop','word',*(['policy_refused'] if type(item.get('policy_refused')) is bool else []))})
        if item.get('event')=='offline_final_geometry' and len(final_geometry)<1024:
            keys=('curved_enabled','fallback','ink_fitted','geometry_valid','colors_valid')
            if (all(type(item.get(k)) in (bool,int) for k in keys) and isinstance(item.get('word'),list) and len(item['word'])==8 and
                all(type(v) in (int,float) and math.isfinite(v) for v in item['word'])):
                final_geometry.append({key:item[key] for key in (*keys,'word')})
        if item.get('event')=='offline_fallback_drawing_guard':
            keys=('curved_enabled','fallback_words','drawable_fallback_words','passed')
            if all(type(item.get(k)) in (bool,int) for k in keys):
                drawing_guards.append({key:item[key] for key in keys})
        if item.get("event") not in ("offline_file_ocr", "offline_file_render", "offline_file_ocr_failure"):
            continue
        row = {key: value for key, value in item.items()
               if key in allowed and isinstance(value, (int, float, bool))}
        row["kind"] = "render" if item["event"] == "offline_file_render" else "ocr"
        reasons = item.get("ink_fit_reasons")
        if isinstance(reasons, list) and len(reasons) == 7 and all(isinstance(n, int) for n in reasons):
            row["ink_fit_reasons"] = reasons
        rows.append(row)
    isolated = (not args.private_render or isolation and isolation["passed"] is True
                and isolation["host_desktop_leaks"] == isolation["residual_processes"] == isolation["private_windows_after_exit"] == 0
                and isolation["desktop_destroyed"] is True)
    report = dict(completed=bool(process.returncode == 0 and len(rows) == (4 if args.private_render else 2) and isolated),
                  process_exit=process.returncode, results=rows, timed_out=False,
                  stderr_bytes=len(process.stderr), isolation=isolation)
    report["expected_passed"] = bool(expected := len(args.expect)) and report["completed"] and all(
        row.get("complete") is True and
        (row.get("matched_tokens") == row.get("placed_tokens") == expected if row["kind"] == "ocr"
         else row.get("native_drawing") is True and row.get("surviving_known_tokens") == expected and row.get("alpha_pixels", 0) > 0)
        for row in rows)
    report['native_reading']=native_rows
    report['recognition_stages']=stages
    report['recognition_geometry']=geometry
    report['final_geometry']=final_geometry
    report['fallback_drawing_guards']=drawing_guards
    report['native_coverage']=coverage
    report['expected_token_results']=expected_token_results
    report['detection_geometry']=detection_geometry
    report['expected_boxes']=expected_boxes
    def in_reference(item,reference):
        index,x,y,width,height=reference
        return (item['index']==index and x<=item['x']+item['width']/2<x+width and
                y<=item['y']+item['height']/2<y+height and item['width']<=2*width and item['height']<=2*height)
    report['locations_passed']=bool(args.expected_box) and report['completed'] and all(
        any(item['kind']==kind and item['curved_enabled']==curved and in_reference(item,reference)
            for item in expected_boxes) for reference in args.expected_box for curved in (True,False) for kind in ('reading','drawn'))
    report['readable_passed']=bool(expected) and report['completed'] and len(native_rows)==2 and all(
        row['readable_matched_tokens']==row['native_readable_matched_tokens']==expected for row in native_rows)
    if args.require_readable:
        report['readable_passed']=report['readable_passed'] and len(drawing_guards)==2 and all(
            row['passed'] for row in drawing_guards)
except subprocess.TimeoutExpired:
    report = dict(completed=False, timed_out=True)
report.update(input_sha256=hashlib.sha256(source.read_bytes()).hexdigest(),
              binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
              input_rect=args.rect, expected_tokens=len(args.expect),
              independent_expected_boxes=args.expected_box,
              private_render=args.private_render,
              input_is_supplied_file=True, capture_used=False, windows_created=args.private_render,
              owner_windows_created=(bool(report.get("isolation", {}).get("host_desktop_leaks")) if report.get("isolation") else None) if args.private_render else False,
              images_saved=False, recognized_text_saved=False)
(run / "result.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
print(json.dumps(report))
print(json.dumps(dict(evidence=str(run))))
raise SystemExit(0 if report["completed"] and (not args.require_expected or report.get("expected_passed")) and (not args.require_readable or report.get('readable_passed')) and (not args.require_locations or report.get('locations_passed')) else 1)
