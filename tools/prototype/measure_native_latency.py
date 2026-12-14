"""Opt-in numeric timing of the qualified app, with an owned-process watchdog.

Real captures require current desktop availability and --desktop-reserved.
The private self-check uses generated metadata and never initializes capture.
Neither mode sends input to the source app or saves pixels or recognized text.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import threading
import time
import uuid

sys.path.insert(0, str(Path(__file__).parent / 'minimal_reading'))
import ocr_test as ipc

ROOT = Path(os.environ.get('OKUREAD_WORK_DIR') or (Path(__file__).resolve().parents[2] / '.work'))
PHASES = ('WakeLeadUs', 'PaceWaitUs', 'BuildSurfacesUs', 'PostCommitUs', 'TotalUs', 'ReadyUs', 'HideUs', 'PreflightUs', 'UIFlushUs', 'ReadQueueUs', 'DocumentHideUs', 'CaptureBarrierUs',
          'BrokerFinishUs', 'ResultQueueUs', 'PublishPrepareUs', 'PublishCommitUs', 'PublishMetadataUs', 'ReclipUs',
          'BeforeReadUs', 'WorkerStartUs', 'WorkerUs', 'DecoderStartUs', 'DecodeUs',
          'InventoryUs', 'ModelsUs', 'PrivacyBeforeUs', 'CaptureUs', 'PrivacyAfterUs', 'OcrUs',
          'FrameReleaseUs', 'TopologyUs', 'EncodeUs',
          'CaptureItemUs', 'CapturePoolUs', 'CaptureSessionUs', 'CaptureFirstFrameUs', 'CaptureCopyUs', 'CaptureCloseUs', 'InventoryFirstUs', 'InventorySecondUs', 'CaptureDeviceUs', 'CaptureTargetUs', 'GroupUs', 'VisualUs', 'TargetUs',
          'VisualCreateUs', 'VisualPolicyUs', 'VisualRegionUs', 'VisualRasterUs',
          'TargetCreateUs', 'TargetChildUs', 'TargetNamesUs', 'TargetPolicyUs', 'TargetRegionUs', 'TargetModeUs',
          'ModeUs', 'ControlsUs', 'ClipUs', 'RevealUs', 'AnnounceUs', 'RetireUs',
          'RasterGlyphsUs', 'RasterPixelsUs', 'RasterCopyUs', 'RasterClearUs', 'RasterPresentUs', 'RasterProjectedUs', 'RasterCompressedUs', 'RasterComposeUs', 'RasterProjectedGlyphUs')
COUNTS = ('OwnerMode', 'DwmTimingAvailable', 'DwmRefreshPeriodUs', 'DwmComposeMilliHz', 'Monitors', 'HybridMonitors', 'CaptureFailureStage', 'CaptureHresult', 'DetectorCalls', 'RecognizerCalls', 'UIFlushCalls', 'CaptureBarrierCalls', 'CaptureBarrierPassed', 'CaptureBarrierFlushes', 'CaptureExposureSource', 'RasterAllocations', 'RasterPeakBytes',
          'RasterWorkspacePeakBytes', 'RasterWorkers',
          'Visuals', 'Targets', 'VisibilityBatch', 'HideBatch')


def qualification(build, evidence, owner_kit=False):
    proof = json.loads((evidence / 'manifest.json').read_text(encoding='utf-8-sig'))
    if not (proof.get('schema') == 1 and proof.get('exit_code') == 0 and proof.get('complete') is True
            and proof.get('owner_kit_qualified' if owner_kit else 'private_qualified') is True and Path(proof['build_directory']).resolve() == build):
        raise ipc.Rejected()
    if owner_kit:
        host = Path(proof.get('private_host', '')).resolve()
        if not host.is_relative_to((ROOT / 'evidence').resolve()) or Path(proof.get('source_directory', '')).resolve() != Path(__file__).resolve().parents[2]:
            raise ipc.Rejected()
        receipts = [json.loads(line) for line in host.read_text(encoding='utf-8-sig').splitlines()]
        created = next(row for row in receipts if row.get('event') == 'desktop_created')
        finished = next(row for row in receipts if row.get('event') == 'host_result')
        if not (created.get('isolated') and not created.get('private_receives_input') and not created.get('switch_access_requested')
                and finished.get('passed') and finished.get('desktop_destroyed') and not finished.get('host_desktop_leaks')
                and not finished.get('residual_processes') and not finished.get('private_windows_after_exit')
                and proof.get('generated_capture_only') and proof.get('case_count') == 8 and proof.get('reading_hold_seconds') == 60):
            raise ipc.Rejected()
    repo = Path(__file__).resolve().parents[2]
    for key, base in (('sources', repo), ('binaries', build)):
        entries = proof.get(key)
        if not isinstance(entries, list) or not entries:
            raise ipc.Rejected()
        for item in entries:
            target = (base / item['path']).resolve()
            if not target.is_relative_to(base) or hashlib.sha256(target.read_bytes()).hexdigest() != item['sha256']:
                raise ipc.Rejected()
    return proof


def measure(build, evidence, private=False, reads=3, gap_seconds=0, reading_hold=0, generated_capture=False, owner_kit=False, output_root=None):
    if private != bool(ipc.private_desktop()):
        return 77
    if not 2 <= reads <= 64 or not 0 <= gap_seconds <= 20 or not 0 <= reading_hold <= 60 or (generated_capture and not private):
        return 77
    proof = None if private else qualification(build, evidence, owner_kit)
    parent = (ROOT / 'evidence') if output_root is None else output_root.resolve()
    if not parent.is_relative_to((ROOT / 'evidence').resolve()):
        return 77
    parent.mkdir(parents=True, exist_ok=True)
    run = parent / ('native-latency-' + ('private-' if private else 'screen-') + uuid.uuid4().hex)
    run.mkdir()
    user = c.WinDLL('user32', use_last_error=True)
    user.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
    user.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
    user.GetPropW.argtypes, user.GetPropW.restype = [w.HWND, w.LPCWSTR], c.c_void_p
    user.SetPropW.argtypes, user.SetPropW.restype = [w.HWND, w.LPCWSTR, c.c_void_p], w.BOOL
    user.SendMessageTimeoutW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM, w.UINT, w.UINT, c.POINTER(c.c_size_t)]
    user.SendMessageTimeoutW.restype = c.c_ssize_t
    callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    user.EnumWindows.argtypes = [callback, w.LPARAM]
    user.CreateWindowExW.argtypes = [w.DWORD, w.LPCWSTR, w.LPCWSTR, w.DWORD, c.c_int, c.c_int,
                                    c.c_int, c.c_int, w.HWND, w.HMENU, w.HINSTANCE, c.c_void_p]
    user.CreateWindowExW.restype = w.HWND
    user.DestroyWindow.argtypes = [w.HWND]
    user.IsWindowVisible.argtypes = [w.HWND]
    job = ipc.Job()
    job.kernel.TerminateJobObject.argtypes = [w.HANDLE, w.UINT]
    done, expired = threading.Event(), threading.Event()
    app, source, root, result, count, phase = None, None, None, 1, 0, 0
    response_stop, responder = threading.Event(), None
    watchdog_seconds = 90 + reads * 30 + gap_seconds * (reads - 1) + reading_hold
    deadline = time.monotonic() + watchdog_seconds
    def watchdog():
        if not done.wait(watchdog_seconds):
            expired.set()
            job.kernel.TerminateJobObject(job.handle, 2)
    watcher = threading.Thread(target=watchdog)
    watcher.start()
    output = (run / 'metrics.jsonl').open('w', encoding='utf-8')
    def event(name, **values):
        row = dict(event=name, **values)
        output.write(json.dumps(row) + '\n'); output.flush()
        print(json.dumps(row), flush=True)
    def prop(root, name):
        return user.GetPropW(root, ('OkuRead' if name.startswith('Lines.') else 'OkuRead.') + name) or 0
    def own(root):
        pid = w.DWORD(); user.GetWindowThreadProcessId(root, c.byref(pid))
        if not app or pid.value != app.pid:
            raise ipc.Rejected()
    def send(root, message, wp=0, lp=0):
        own(root); reply = c.c_size_t()
        if not user.SendMessageTimeoutW(root, message, wp, lp, 2, 2000, c.byref(reply)):
            raise ipc.Rejected()
    def wait(test):
        while time.monotonic() < deadline and not expired.is_set():
            value = test()
            if value:
                return value
            if app.poll() is not None:
                raise ipc.Rejected()
            time.sleep(.002)
        raise ipc.Rejected()
    def find():
        found = []
        @callback
        def visit(hwnd, _):
            pid = w.DWORD(); user.GetWindowThreadProcessId(hwnd, c.byref(pid))
            if pid.value == app.pid:
                name = c.create_unicode_buffer(128); user.GetClassNameW(hwnd, name, 128)
                if name.value == 'OkuReadSourceLinesControl-v1':
                    found.append(hwnd)
            return True
        user.EnumWindows(visit, 0)
        if len(found) > 1:
            raise ipc.Rejected()
        return found[0] if found else None
    def responses(root, samples):
        # Only our stable control HWND; WM_NULL sends no keyboard/mouse input.
        # These are app message-response measurements, not physical pointer
        # latency, GPU preemption or compositor/scanout measurements.
        while not response_stop.is_set() and not expired.is_set():
            reply = c.c_size_t()
            began = time.perf_counter_ns()
            answered = bool(user.SendMessageTimeoutW(root, 0, 0, 0, 2, 250, c.byref(reply)))
            samples.append(((time.perf_counter_ns() - began) / 1e6, answered))
            if len(samples) >= 5000 or response_stop.wait(.016):
                return
    def snapshot_ready(generation):
        # Source/privacy/worker failures leave the old generation intact.
        # Report failure immediately instead of waiting for a success-only
        # predicate until the overall watchdog expires.
        if not user.IsWindowVisible(root) or (prop(root, 'Lines.RefreshFailed') and not prop(root, 'Lines.Busy')):
            raise ipc.Rejected()
        return prop(root, 'Lines.Generation') > generation and not prop(root, 'Lines.Busy') and \
            prop(root, 'Latency.Generation') == prop(root, 'Lines.Generation')
    try:
        phase = 1
        command = [str(build / 'oku_read.exe')]
        if private:
            source = user.CreateWindowExW(0, 'STATIC', '', 0, 0, 0, 1, 1, None, None, None, None)
            if not source:
                raise ipc.Rejected()
            command += ['--private-app', '--private-worker', 'capture' if generated_capture else 'dense']
        app = job.start(command, stdin=sp.DEVNULL, stdout=sp.DEVNULL)
        phase = 2
        root = wait(find)
        wait(lambda: prop(root, 'App.Native') and prop(root, 'Lines.Ready'))
        if owner_kit and not prop(root, 'Latency.OwnerMode'):
            raise ipc.Rejected()
        for iteration in range(reads):
            if iteration and gap_seconds:
                if expired.wait(gap_seconds):
                    raise ipc.Rejected()
            if private:
                send(root, 0x0006, 1, source)  # Own generated-source activation seam.
            generation = prop(root, 'Lines.Generation')
            own(root)
            samples = []
            response_stop.clear()
            responder = threading.Thread(target=responses, args=(root, samples))
            responder.start()
            started = time.perf_counter_ns()
            phase = 3
            send(root, 0x0111, 1005, 0)  # Only our Refresh button.
            phase = 4
            wait(lambda: snapshot_ready(generation))
            send(root, 0)  # Finish the publication handler, including old-window teardown.
            elapsed = (time.perf_counter_ns() - started) / 1e6
            response_stop.set(); responder.join(timeout=1)
            if responder.is_alive() or not samples:
                raise ipc.Rejected()
            responder = None
            delays = sorted(value for value, answered in samples)
            generation = prop(root, 'Lines.Generation')
            if (prop(root, 'Lines.RefreshFailed') or ((not private or generated_capture) and
                    prop(root, 'Latency.WorkerMetricsGeneration') != generation)):
                raise ipc.Rejected()
            phases = {key: prop(root, 'Latency.' + key) / 1000 for key in PHASES}
            counts = {key: prop(root, 'Latency.' + key) for key in COUNTS}
            if private and not generated_capture and (prop(root, 'App.DocumentWords') != 512 or not counts['RasterAllocations'] or
                            not counts['Visuals'] or not counts['VisibilityBatch'] or not counts['Targets'] or
                            not counts['RasterWorkspacePeakBytes'] or not 0 <= counts['RasterWorkers'] <= 4 or
                            not counts['RasterWorkspacePeakBytes'] <= counts['RasterPeakBytes'] <=
                                max(1, counts['RasterWorkers']) * counts['RasterWorkspacePeakBytes'] or
                            counts['HideBatch'] or not prop(root, 'App.CaptureRetained')):
                raise ipc.Rejected()
            if generated_capture and (not prop(root, 'App.DocumentWords') or phases['CaptureCopyUs'] <= 0 or phases['InventoryFirstUs'] <= 0 or phases['InventorySecondUs'] <= 0 or any(phases[k] != 0 for k in ['CaptureItemUs','CapturePoolUs','CaptureSessionUs','CaptureFirstFrameUs'])):
                raise ipc.Rejected()
            event('native_latency_snapshot', iteration=iteration, request_to_handler_ms=round(elapsed, 4),
                  **phases, **counts, words=prop(root, 'App.DocumentWords'),
                  response_samples=len(samples), response_timeouts=sum(not answered for _, answered in samples),
                  response_max_ms=round(delays[-1], 4), response_p95_ms=round(delays[int((len(delays)-1)*.95)], 4),
                  private_desktop=private, capture_used=not private, generated_capture=generated_capture, gap_seconds=gap_seconds, keep_models=prop(root, 'App.KeepModels'), speech_verified=False,
                  compositor_verified=False, physical_input_sent=False,
                  overlay_retained=bool(prop(root, 'App.CaptureRetained')))
            count += 1
        if reading_hold:
            phase = 6
            generation = prop(root, 'Lines.Generation'); words = prop(root, 'App.DocumentWords')
            if not words:
                raise ipc.Rejected()
            event('native_latency_reading_hold_started', seconds=reading_hold)
            until = time.monotonic() + reading_hold
            while time.monotonic() < until:
                if expired.is_set() or app.poll() is not None or prop(root, 'Lines.Generation') != generation or prop(root, 'App.DocumentWords') != words or prop(root, 'Lines.Busy'):
                    raise ipc.Rejected()
                expired.wait(min(.1, max(0, until-time.monotonic())))
            event('native_latency_reading_hold_finished', seconds=reading_hold, generation_unchanged=True)
        if private:
            # A source hint is optional. Fail the mandatory composition
            # barrier instead: retain the accepted snapshot without sending
            # another worker read or starting any OS capture.
            user.DestroyWindow(source); source = None
            if not user.SetPropW(root, 'OkuRead.Test.FailCaptureBarrier', 1):
                raise ipc.Rejected()
            starts, generation = prop(root, 'App.ReadStarts'), prop(root, 'Lines.Generation')
            send(root, 0x0111, 1005, 0)
            wait(lambda: prop(root, 'Lines.RefreshFailed') and not prop(root, 'Lines.Busy'))
            rejected = False
            try:
                snapshot_ready(generation)
            except ipc.Rejected:
                rejected = True
            user.SetPropW(root, 'OkuRead.Test.FailCaptureBarrier', None)
            if not rejected or prop(root, 'App.ReadStarts') != starts or prop(root, 'Lines.Generation') != generation:
                raise ipc.Rejected()
            event('native_latency_failure_control', passed=True, private_desktop=True, capture_used=False)
        phase = 5
        send(root, 0x0111, 1008, 0)  # Only our Quit button.
        app.wait(timeout=8)
        if app.returncode:
            raise ipc.Rejected()
        result = 0
    except Exception:
        state = {}
        if root and app and app.poll() is None:
            state = {name: prop(root, name) for name in ('Lines.Ready', 'Lines.Busy', 'Lines.RefreshFailed',
                     'Lines.Generation', 'App.ReadStarts', 'App.WorkerPid', 'Latency.BeforeReadUs',
                     'Latency.WorkerStartUs', 'Latency.WorkerMetricsGeneration', 'Latency.RasterAllocations',
                     'Latency.RasterPeakBytes', 'Latency.RasterWorkspacePeakBytes', 'Latency.RasterWorkers')}
        event('native_latency_failed', passed=False, phase=phase, completed_snapshots=count,
              timed_out=expired.is_set(), numeric_state=state)
    finally:
        response_stop.set()
        if responder:
            responder.join(timeout=1)
        done.set(); watcher.join()
        ipc.stop(app); job.close()
        if source:
            user.DestroyWindow(source)
        event('native_latency_finished', passed=result == 0, completed_snapshots=count, private_desktop=private,
              capture_requested=not private, capture_used=(False if private else True if count else None),
              images_saved=False, recognized_text_saved=False,
              product_logs_written=False, settings_changed=False)
        output.close()
        receipt = dict(schema=1, exit_code=result, build_directory=str(build),
                       qualification_evidence=None if private else str(evidence), private_desktop=private,
                       capture_requested=not private, capture_used=(False if private else True if count else None),
                       test_logs_only=True, generated_capture_only=generated_capture, reading_hold_seconds=reading_hold, reads=reads, gap_seconds=gap_seconds, speech_verified=False,
                       compositor_verified=False, gpu=None if proof is None else proof.get('gpu'),
                       binaries=None if proof is None else proof['binaries'])
        (run / 'manifest.json').write_text(json.dumps(receipt, indent=2), encoding='utf-8')
        print('Latency evidence: ' + str(run), flush=True)
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-directory', required=True, type=Path)
    parser.add_argument('--qualified-evidence', type=Path)
    parser.add_argument('--desktop-reserved', action='store_true')
    parser.add_argument('--private-check', action='store_true')
    parser.add_argument('--generated-capture', action='store_true')
    parser.add_argument('--owner-kit', action='store_true')
    parser.add_argument('--reads', type=int, default=3)
    parser.add_argument('--gap-seconds', type=float, default=0)
    parser.add_argument('--reading-hold', type=float, default=0)
    parser.add_argument('--numeric-root', type=Path)
    args = parser.parse_args()
    build = args.build_directory.resolve()
    if not build.is_relative_to((ROOT / 'build').resolve()):
        parser.error('Use the private OkuRead build directory')
    if args.private_check:
        if args.desktop_reserved or args.qualified_evidence:
            parser.error('Private generated check does not take visible-test options')
    elif not args.desktop_reserved or not args.qualified_evidence:
        parser.error('Actual capture requires current desktop availability and complete qualification')
    if args.generated_capture and not args.private_check:
        parser.error("Generated capture requires the private check")
    raise SystemExit(measure(build, args.qualified_evidence, args.private_check, args.reads, args.gap_seconds, args.reading_hold, args.generated_capture, args.owner_kit, args.numeric_root))
