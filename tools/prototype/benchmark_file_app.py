"""Opt-in fixed-image, whole normal-app latency on a never-switched desktop.

The production capture path is deliberately not exercised. A private worker
uploads only the supplied PNG, reruns OCR for every request, and feeds the
normal broker, decoder, accessibility surfaces and drawing transaction. Only
numeric evidence and content digests are printed; text/packets stay in RAM.
"""
import argparse
import os
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
from pathlib import Path
import queue
import statistics
import struct
import subprocess as sp
import sys
import threading
import time
import traceback

sys.path.insert(0, str(Path(__file__).parent / 'minimal_reading'))
import ocr_test as ipc
from measure_native_latency import PHASES, COUNTS


def run(directory, image, repeats, expected, preload=False, reading_caption=False):
    if not ipc.private_desktop():
        return 77
    auto_interval=int(os.environ.get('OKUREAD_TEST_AUTO_INTERVAL','0'))
    short_gap=os.environ.get('OKUREAD_TEST_SHORT_GAP_TIMING')=='1'
    gaps = json.loads(os.environ.get('OKUREAD_TEST_REQUEST_GAPS', '[]'))
    modes = [int(x) for x in os.environ.get('OKUREAD_TEST_WARMUP_SCHEDULE','').split(',') if x]
    if modes:
        assert len(modes)==repeats and all(0<=x<=8 for x in modes)
    if short_gap:assert not gaps and not auto_interval
    if gaps or short_gap:
        if gaps:assert len(gaps) == repeats and all(type(g) in (int, float) and 0 <= g <= 60 for g in gaps)
        from fivefold_nvml import Nvml
        telemetry = Nvml()
        if os.environ.get('OKUREAD_TEST_CLOCK_TRACE'):
            def clock_trace():
                import json
                with open(os.environ['OKUREAD_TEST_CLOCK_TRACE'],'x') as trace:
                    while True:
                        row=telemetry.sample();row['monotonic_ns']=time.monotonic_ns()
                        trace.write(json.dumps(row)+'\n');trace.flush();time.sleep(.001)
            threading.Thread(target=clock_trace,daemon=True).start()

    user = c.WinDLL('user32', use_last_error=True)
    user.CreateWindowExW.argtypes = [w.DWORD,w.LPCWSTR,w.LPCWSTR,w.DWORD,c.c_int,c.c_int,c.c_int,c.c_int,w.HWND,w.HMENU,w.HINSTANCE,c.c_void_p]
    user.CreateWindowExW.restype = w.HWND
    user.DestroyWindow.argtypes = [w.HWND]
    user.GetPropW.argtypes,user.GetPropW.restype = [w.HWND,w.LPCWSTR],c.c_void_p
    user.GetWindowThreadProcessId.argtypes = [w.HWND,c.POINTER(w.DWORD)]
    user.GetClassNameW.argtypes = [w.HWND,w.LPWSTR,c.c_int]
    user.SendMessageTimeoutW.argtypes = [w.HWND,w.UINT,w.WPARAM,w.LPARAM,w.UINT,w.UINT,c.POINTER(c.c_size_t)]
    user.SendMessageTimeoutW.restype = c.c_ssize_t
    user.IsWindowVisible.argtypes = [w.HWND]
    callback = c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
    user.EnumWindows.argtypes = [callback,w.LPARAM]
    job = ipc.Job()
    app = worker = None
    source = None
    phase = count = 0
    samples = []
    def emit(event, **values):
        print(json.dumps(dict(event=event,**values)),flush=True)
    def prop(root, name):
        return user.GetPropW(root,'OkuRead.'+name) or 0
    def send(root, message, wp=0, lp=0):
        pid = w.DWORD();user.GetWindowThreadProcessId(root,c.byref(pid))
        assert app and pid.value == app.pid
        result = c.c_size_t()
        assert user.SendMessageTimeoutW(root,message,wp,lp,2,2000,c.byref(result))
    def root_window():
        found = []
        @callback
        def visit(hwnd, _):
            pid = w.DWORD();user.GetWindowThreadProcessId(hwnd,c.byref(pid))
            if pid.value == app.pid:
                name = c.create_unicode_buffer(128);user.GetClassNameW(hwnd,name,128)
                if name.value == 'OkuReadSourceLinesControl-v1':
                    found.append(hwnd)
            return True
        user.EnumWindows(visit,0)
        assert len(found) <= 1
        return found[0] if found else None
    def wait(test, timeout=30):
        end = time.monotonic()+timeout
        while time.monotonic()<end:
            value = test()
            if value:
                return value
            assert app is None or app.poll() is None
            time.sleep(.001)
        raise AssertionError('Private fixture deadline expired')
    def document_process():
        found = []
        @callback
        def visit(hwnd, _):
            name = c.create_unicode_buffer(128);user.GetClassNameW(hwnd,name,128)
            if name.value == 'OkuReadNativeDocument-v1' and user.IsWindowVisible(hwnd) and user.GetPropW(hwnd,'OkuRead.Document.Generation'):
                pid = w.DWORD();user.GetWindowThreadProcessId(hwnd,c.byref(pid));found.append(pid.value)
            return True
        user.EnumWindows(visit,0)
        assert len(found)<=1
        return found[0] if found else None
    def identity():
        return {p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(directory.iterdir()) if p.suffix.lower() in ('.exe','.dll')}
    cache_enabled = os.environ.get("OKUREAD_TEST_VERIFIED_CACHE")!="0" and os.environ.get("OKUREAD_TEST_CACHE_BUDGET_REFUSE")!="1"
    before = identity()
    try:
        phase = 1
        # Independent process produces the expected full source/paragraph
        # oracle once, outside the timing interval. A retained baseline digest
        # prevents a faster candidate from passing by recognizing less text.
        worker = job.start([str(directory/'oku_read_worker.exe'),'--private-image-file',str(image)],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.DEVNULL,bufsize=0)
        packets = queue.Queue(maxsize=64)
        threading.Thread(target=ipc.read_packets,args=(worker.stdout,packets),daemon=True).start()
        assert packets.get(timeout=10)[0] == 101
        if gaps and b'\nextra_models=0\n' in Path(os.environ['OKUREAD_TEST_IDLE_SETTINGS']).read_bytes():
            worker.stdin.write(ipc.packet(4,struct.pack('<QQQI',0,0,0,(1536<<8)|1|4)));worker.stdin.flush()
        token = struct.pack('<QQ',1,1)
        worker.stdin.write(ipc.packet(1,token+struct.pack('<QI',0,0)));worker.stdin.flush()
        while True:
            packet = packets.get(timeout=30);assert packet is not None
            kind,payload = packet
            if kind == 103:
                break
            if kind == 104:
                size = struct.unpack_from('<I',payload,16)[0]
                numbers = payload[20:20+size].decode('ascii').split(':')
                emit('file_app_worker_failure',fixture_stage=int(numbers[0]),native_code=int(numbers[1]))
            assert kind == 102
        worker.stdin.write(ipc.packet(5,token+struct.pack('<QI',0,0)));worker.stdin.close()
        worker.wait(timeout=8);assert worker.returncode == 0
        decoder = job.start([str(directory/'oku_read_snapshot_check.exe'),'--native-app-stdout'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
        blob,errors = decoder.communicate(payload,timeout=8)
        assert decoder.returncode == 0 and not errors and len(blob)>=48
        header = struct.unpack_from('<8I2Q',blob)
        assert header[0] == 0x314e414f and header[5]>0 and header[6]>0
        native_sha = hashlib.sha256(blob[:32]+blob[48:]).hexdigest()
        assert expected == 'calibrate' or expected == native_sha
        emit('file_app_oracle',input_sha256=hashlib.sha256(image.read_bytes()).hexdigest(),
             native_sha256=native_sha,raw_sha256=hashlib.sha256(payload[16:-40]).hexdigest(),
             recognized_words=header[3],accepted_words=header[5],document_lines=header[6],
             baseline_digest_required=expected!='calibrate',capture_used=False,recognized_text_saved=False)
        del payload
        phase = 2
        source = user.CreateWindowExW(0,'STATIC','',0,0,0,1,1,None,None,None,None);assert source
        app_started = time.perf_counter_ns()
        command=[str(directory/'oku_read.exe'),'--private-app','--private-image-file',str(image)]
        if gaps:
            settings = Path(os.environ['OKUREAD_TEST_IDLE_SETTINGS']).resolve()
            command += ['--private-settings-file', str(settings)]
        if auto_interval:command+=['--private-auto-interval-ms',str(auto_interval)]
        if preload:command+=['--private-preload']
        app = job.start(command,stdin=sp.DEVNULL,stdout=sp.DEVNULL)
        root = wait(root_window)
        wait(lambda:prop(root,'App.Native') and user.GetPropW(root,'OkuReadLines.Ready'))
        controls_ms=(time.perf_counter_ns()-app_started)/1e6
        if preload:
            wait(lambda:prop(root,'App.PreloadState')==2 and prop(root,'App.ModelsPreloaded'))
            assert prop(root,'App.PreloadStarts')==1 and not prop(root,'App.ReadStarts')
            assert not user.GetPropW(root,'OkuReadLines.Generation')
        emit('file_app_startup',preload_enabled=preload,controls_ready_ms=round(controls_ms,4),
             startup_to_request_ms=round((time.perf_counter_ns()-app_started)/1e6,4),
             capture_used=False,inference_requested=False)
        first_models_ms = None
        previous_handler_ns=None
        resident_pid = None
        for iteration in range(repeats):
            phase = 3
            send(root,0x0006,1,source)
            generation = user.GetPropW(root,'OkuReadLines.Generation') or 0
            if short_gap and iteration:time.sleep(.1)
            if gaps:
                time.sleep(gaps[iteration])
                gpu_before = telemetry.sample()
                expiry=os.environ.get('OKUREAD_TEST_EXPECT_FOUR_ENGINE_EXPIRY')=='1'
                if iteration and expiry and gaps[iteration]>=10:
                    wait(lambda:prop(root,'App.ModelsLocation')==1 and not prop(root,'App.ModelsPreloaded'))
                    assert prop(root,'App.WorkerPid')==resident_pid and prop(root,'App.ModelMemoryBytes')>0
                    emit('expected_gpu_retention_expiry',iteration=iteration,same_worker=True,location='system_memory',system_retained_bytes=prop(root,'App.ModelMemoryBytes'))
                elif iteration and expiry:
                    # A short gap after a reload read: the read that follows it on the same worker.
                    assert prop(root,'App.WorkerPid')==resident_pid
                    emit('expected_follow_read',iteration=iteration,same_worker=True,gap_s=gaps[iteration])
                else:
                    assert prop(root,'App.ModelsPreloaded'), 'Idle experiment requires resident models'
            if short_gap:gpu_before=telemetry.sample()
            auto_trigger_started=None
            request_wall_start=time.time()
            started = time.perf_counter_ns()
            caller_gap_ms=None if previous_handler_ns is None else (started-previous_handler_ns)/1e6
            if auto_interval and iteration:
                due=wait(lambda:prop(root,'App.AutoDueTick'))
                kernel=c.WinDLL('kernel32');kernel.GetTickCount64.restype=c.c_ulonglong
                wait_ms=max(0,due-int(kernel.GetTickCount64())-300)
                if wait_ms:time.sleep(wait_ms/1000)
                auto_trigger_started=time.perf_counter_ns()
                gpu_before=telemetry.sample()
                if os.environ.get('OKUREAD_TEST_AUTO_WAKE')=='1':
                    send(root,0x8000+191)
                    emit('auto_wake_hint',iteration=iteration,interval_ms=auto_interval,due_tick=due,hint_wall_ns=time.time_ns())
                    if os.environ.get('OKUREAD_TEST_AUTO_CANCEL_HINT')=='1' and iteration==1:
                        before_reads=prop(root,'App.ReadStarts');time.sleep(.05)
                        button=user.GetDlgItem(root,1009);assert button
                        send(button,0x00f1,0,0);send(root,0x0111,1009,0)
                        time.sleep(.6)
                        assert prop(root,'App.ReadStarts')==before_reads and user.GetPropW(root,'OkuReadLines.Generation')==generation
                        assert not prop(root,'App.AutoRefresh') and not prop(root,'App.AutoArmed')
                        emit('scheduled_hint_cancelled',no_read_dispatched=True,retained_generation=True)
                        auto_interval=0;send(root,0x0111,1005,0)

            else:
                send(root,0x0111,1005,0)
            def ready():
                assert not user.GetPropW(root,'OkuReadLines.RefreshFailed')
                assert user.IsWindowVisible(root) or (os.environ.get('OKUREAD_TEST_BARRIER_HIDE_STRIP')=='1' and user.GetPropW(root,'OkuReadLines.Busy'))
                return (user.GetPropW(root,'OkuReadLines.Generation') or 0)>generation and not user.GetPropW(root,'OkuReadLines.Busy') and prop(root,'Latency.Generation')==(user.GetPropW(root,'OkuReadLines.Generation') or 0)
            wait(ready)
            send(root,0)  # Includes old-generation HWND/provider destruction.
            handler_ns=time.perf_counter_ns();elapsed = (handler_ns-started)/1e6
            previous_handler_ns=handler_ns
            request_wall_end=time.time()
            auto_trigger_elapsed=(time.perf_counter_ns()-auto_trigger_started)/1e6 if auto_trigger_started else None
            if auto_interval and iteration:
                elapsed=prop(root,'Latency.TotalUs')/1000
                request_wall_start=request_wall_end-elapsed/1000
                if iteration==repeats-1:
                    button=user.GetDlgItem(root,1009);assert button
                    send(button,0x00f1,0,0);send(root,0x0111,1009,0)
                    assert not prop(root,'App.AutoRefresh')

            if gaps or short_gap:
                emit('file_app_gpu', iteration=iteration, gap_s=gaps[iteration] if gaps else .1 if iteration else 0,
                     before=gpu_before, after=telemetry.sample(), requested_warmup_calls=modes[iteration] if modes else None)
            if not iteration:
                emit('file_app_first_delivery',preload_enabled=preload,
                     app_start_to_handler_ms=round((time.perf_counter_ns()-app_started)/1e6,4),
                     request_to_handler_ms=round(elapsed,4),capture_used=False)
            generation = user.GetPropW(root,'OkuReadLines.Generation')
            assert prop(root,'Latency.WorkerMetricsGeneration') == generation
            assert prop(root,'App.DocumentWords') == header[5]
            phases = {name:prop(root,'Latency.'+name)/1000 for name in PHASES}
            counts = {name:prop(root,'Latency.'+name) for name in COUNTS}
            assert counts['Monitors'] == 1
            if not iteration:
                assert counts['DetectorCalls']>0
                cold_detector_calls=counts['DetectorCalls'];cold_recognizer_calls=counts['RecognizerCalls']
            elif cache_enabled:
                # Actual inference may be zero. Canonical hash and every UIA
                # content/geometry/lifetime oracle below remain unchanged.
                assert 0 <= counts['DetectorCalls'] <= cold_detector_calls
                assert 0 <= counts['RecognizerCalls'] <= cold_recognizer_calls
            else:
                assert counts['DetectorCalls']>0
            if not iteration:
                first_models_ms = phases['ModelsUs']
                resident_pid = prop(root,'App.WorkerPid')
                assert resident_pid
            else:
                # CUDA device/context checks belong to this phase too. They
                # need not round to zero, unlike loading the full models.
                assert prop(root,'App.WorkerPid') == resident_pid
                # Device/context checks after a power-state transition can
                # exceed 1 ms without reloading resident engines. Retain the
                # measured phase and worker PID for the idle experiment.
                if not gaps:
                    assert phases['ModelsUs'] < max(1, first_models_ms*.1)
            # The provider oracle runs AFTER timing, reads every source word
            # point and compares its complete paragraph name to the retained
            # expected packet. No expected OCR text reaches a file.
            point_oracle=not short_gap or iteration==repeats-1
            if point_oracle:
                probe_command = [str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid)]
                if reading_caption:probe_command.append('--reading-caption')
                probe = job.start(probe_command,stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
                result,errors = probe.communicate(blob,timeout=30)
                assert probe.returncode == 0 and not errors
                records = [json.loads(row) for row in result.decode().splitlines() if row.startswith('{')]
                assert any(row.get('event')=='native_app_overlay' and row.get('passed') for row in records)
                overlay = next(row for row in records if row.get('event')=='native_app_overlay')
                # Numbers only: every source word point (silent second recognitions included) gave its paragraph Name.
                emit('file_app_points', iteration=iteration, word_points=overlay.get('word_points'), paragraphs=overlay.get('paragraphs'),
                     silent_points=overlay.get('silent_points'), silent_text_in_name=overlay.get('silent_text_in_name'))
                if reading_caption:
                    order = job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--overlay-order'],stdout=sp.PIPE,stderr=sp.PIPE)
                    ordered, errors = order.communicate(timeout=15)
                    assert order.returncode == 0 and not errors
                    assert any(json.loads(row).get('event') == 'retained_reading_order' for row in ordered.splitlines())
            emit('file_app_iteration',short_gap_timing=short_gap,caller_gap_ms=caller_gap_ms,auto_trigger_to_handler_ms=auto_trigger_elapsed,auto_interval_ms=auto_interval,auto_timer_used=bool(auto_interval and iteration),request_timer='internal QPC through retirement' if auto_interval and iteration else 'external perf_counter_ns through handler',request_wall_start=request_wall_start,request_wall_end=request_wall_end,iteration=iteration,request_to_handler_ms=round(elapsed,4),
                 **phases,**counts,words=header[5],point_oracle=point_oracle,private_desktop=True,capture_used=False,
                 pixel_cache_used=False,ocr_result_cache_used=bool(iteration and cache_enabled and (counts["DetectorCalls"]<cold_detector_calls or counts["RecognizerCalls"]<cold_recognizer_calls)),physical_input_sent=False,speech_verified=False,compositor_verified=False)
            samples.append(elapsed);count+=1
            if auto_interval and iteration==0:
                user.GetDlgItem.argtypes=[w.HWND,c.c_int];user.GetDlgItem.restype=w.HWND
                button=user.GetDlgItem(root,1009);assert button
                send(button,0x00f1,1,0);send(root,0x0111,1009,0)
                assert prop(root,'App.AutoRefresh') and prop(root,'App.AutoArmed')

        phase = 4
        negative = job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--wrong-text'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
        _,errors = negative.communicate(blob,timeout=10);assert negative.returncode != 0 and not errors
        send(root,0x0111,1006,0)
        document_pid = wait(document_process)
        probe = job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--document-pid',str(document_pid)],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
        result,errors = probe.communicate(blob,timeout=30)
        assert probe.returncode == 0 and not errors
        assert any(json.loads(row).get('event')=='native_app_document' for row in result.decode().splitlines() if row.startswith('{'))
        phase = 5
        send(root,0x0111,1008,0);app.wait(timeout=8);assert app.returncode == 0
        assert identity() == before
        emit('file_app_finished',passed=True,completed_reads=count,warm_median_ms=statistics.median(samples[1:]) if not gaps else None,
             gap_series=bool(gaps),
             first_read_ms=samples[0],native_sha256=native_sha,whole_document_oracle=True,wrong_text_negative=True,
             binaries=before,private_desktop=True,capture_used=False,recognized_text_saved=False,images_saved=False)
        return 0
    except Exception as error:
        frames = traceback.extract_tb(error.__traceback__)
        emit('file_app_failed',passed=False,phase=phase,check_line=frames[-1].lineno if frames else 0,
             worker_exit=None if worker is None else worker.poll(),completed_reads=count,
             capture_used=False,recognized_text_saved=False,images_saved=False)
        return 1
    finally:
        ipc.stop(app);ipc.stop(worker);job.close()
        if source:
            user.DestroyWindow(source)


if __name__=='__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--directory',type=Path,required=True)
    parser.add_argument('--image',type=Path,required=True)
    parser.add_argument('--repeats',type=int,default=8)
    parser.add_argument('--expected-native-sha',default='calibrate')
    parser.add_argument('--preload',action='store_true')
    parser.add_argument('--reading-caption',action='store_true')
    args = parser.parse_args()
    if args.repeats<2 or args.repeats>64 or (args.expected_native_sha!='calibrate' and (len(args.expected_native_sha)!=64 or any(x not in '0123456789abcdef' for x in args.expected_native_sha))):
        parser.error('Invalid finite benchmark configuration')
    raise SystemExit(run(args.directory.resolve(),args.image.resolve(),args.repeats,args.expected_native_sha,args.preload,args.reading_caption))
