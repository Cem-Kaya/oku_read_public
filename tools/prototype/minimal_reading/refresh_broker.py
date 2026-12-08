"""Memory-only Refresh adapter for the native diagnostic, not product logging.

The native UI owns command authority and capture exclusion. This adapter owns
absolute worker deadlines and cancellation independently of the UI thread.
"""
from __future__ import annotations
import queue
import struct
import subprocess as sp
import threading
import time
import ctypes as c
from ctypes import wintypes as w

MAGIC = 0x3153524F
HEADER = struct.Struct('<IIIIQQ')


def update(kind, token, native=b'', recognized=0, uncertain=0):
    payload = struct.pack('<II', recognized, uncertain) + native if kind == 1 else b''
    if kind not in (1, 2) or len(payload) > 1048584 or len(token) != 16:
        raise ValueError('Invalid bounded refresh update')
    return HEADER.pack(MAGIC, kind, len(payload), 0, *struct.unpack('<QQ', token)) + payload


def read_events(pipe, messages):
    try:
        def exact(size):
            data = bytearray()
            while len(data) < size:
                part = pipe.read(size-len(data))
                if not part:
                    raise ValueError()
                data.extend(part)
            return data
        while True:
            magic, kind, size, reserved, session, request = HEADER.unpack(exact(HEADER.size))
            if (magic != MAGIC or kind not in (101, 103, 104) or reserved or not session or not request
                    or size != (8 if kind == 101 else 0)):
                raise ValueError()
            item = (kind, struct.pack('<QQ', session, request))
            if kind == 101:
                source, = struct.unpack('<Q', exact(8))
                if not source:
                    raise ValueError()
                item += (source,)
            messages.put(item, timeout=1)
    except (OSError, ValueError, queue.Full):
        try:
            messages.put(None, timeout=1)
        except queue.Full:
            pass


def await_event(messages, window, kind, token, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and window.poll() is None:
        try:
            item = messages.get(timeout=.05)
        except queue.Empty:
            continue
        if item is None or item != (kind, token):
            raise ValueError('Unexpected native refresh authority')
        return
    raise ValueError('Native refresh acknowledgement missing')


def cancel_worker(ipc, process, token):
    if process is None or process.poll() is not None:
        return
    try:
        for kind in (2, 5):
            process.stdin.write(ipc.packet(kind, token + struct.pack('<QI', 0, 0)))
        process.stdin.flush()
        process.stdin.close()
        process.wait(timeout=5)
    except (OSError, sp.TimeoutExpired):
        ipc.stop(process)


def screen_request(worker_dir, owner_pid, source, token):
    """Validate a generated source fixture; product OCR needs no source HWND."""
    if (type(source) is not int or not 0 < source < 2**64 or len(token) != 16
            or type(owner_pid) is not int or not 0 < owner_pid < 2**32):
        raise ValueError('The source app is unavailable')
    user = c.WinDLL('user32', use_last_error=True)
    user.IsWindow.argtypes = [w.HWND]
    user.GetAncestor.argtypes, user.GetAncestor.restype = [w.HWND, w.UINT], w.HWND
    user.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
    process = w.DWORD()
    if (not user.IsWindow(source) or user.GetAncestor(source, 2) != source
            or not user.GetWindowThreadProcessId(source, c.byref(process))
            or not process.value or process.value == owner_pid):
        raise ValueError('The source app is unavailable')
    return ([str(worker_dir/'oku_read_worker.exe'), '--parent-pid', str(owner_pid)],
            token + struct.pack('<QI', source, 0))


def snapshot(ipc, job, args, token, window, source):
    worker = decoder = None
    deadline = time.monotonic() + args.timeout_ms / 1000
    try:
        flags = {'protocol': '--protocol-fixture', 'generated': '--generated-ocr-once',
                 'invalid': '--invalid-protocol-fixture', 'stall': '--chatty-protocol-fixture'}
        fixture=args.refresh_fixture or args.fixture
        if fixture == 'screen':
            command, request = screen_request(args.worker_dir, window.pid, source, token)
        else:
            command = [str(args.worker_dir/'oku_read_worker.exe'), flags[fixture]]
            request = token + struct.pack('<QI', source, 0)
        worker = job.start(command, stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0)
        messages = queue.Queue(maxsize=8)
        threading.Thread(target=ipc.read_packets, args=(worker.stdout, messages), daemon=True).start()

        def receive():
            while time.monotonic() < deadline and window.poll() is None:
                try:
                    item = messages.get(timeout=.05)
                except queue.Empty:
                    continue
                if item is None:
                    raise ValueError('Worker channel ended')
                return item
            raise ValueError('Read cancelled or its deadline expired')

        kind, ready = receive()
        if kind != 101 or not ipc.message_valid(ready, bytes(16)):
            raise ValueError('Invalid worker ready message')
        worker.stdin.write(ipc.packet(1, request))
        worker.stdin.flush()
        while True:
            kind, data = receive()
            if kind == 103 and len(data) >= 16 and data[:16] == token:
                break
            if kind != 102 or not (ipc.message_valid(data, token) or ipc.message_valid(data, bytes(16))):
                raise ValueError('Worker read failed')
        if worker.poll() is None:
            try:
                worker.stdin.write(ipc.packet(5, token + struct.pack('<QI', 0, 0)))
                worker.stdin.close()
            except OSError:
                pass
            worker.wait(timeout=5)
        if worker.returncode:
            raise ValueError('Worker did not stop cleanly')
        command = [str(args.worker_dir/'oku_read_snapshot_check.exe'), '--native-source-lines-stdout', '--retain-readable']
        if args.trace_play:
            command.append('--trace-play')
        decoder = job.start(command, stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE)
        native, diagnostics = decoder.communicate(data, timeout=8)
        coverage, traced = ipc.decoder_coverage(diagnostics, args.trace_play)
        if decoder.returncode and coverage['displayed_words']:
            raise ValueError('Snapshot decoding failed')
        if coverage['displayed_words']:
            lines, policies, quads = ipc.native_batch(native, include_geometry=True)
            if (len(lines) != coverage['displayed_lines'] or
                    sum(len(line.split('\t')) for line in lines) != coverage['displayed_words'] or
                    sum(policy != 0 for policy in policies) != coverage['reading_only_words']):
                raise ValueError('Refresh export differs from its coverage')
        else:
            native = b''
        if window.poll() is not None:
            raise ValueError('Refresh was closed')
        ipc.event('source_refresh_coverage', **{key: value for key, value in coverage.items() if key != 'event'})
        if traced:
            ipc.event('source_target_trace', target_id=1, **{key: value for key, value in traced.items() if key != 'event'})
        return native, coverage
    except ipc.Rejected as error:
        raise ValueError('Refresh data was rejected') from error
    finally:
        ipc.stop(decoder)
        cancel_worker(ipc, worker, token)


def hold(ipc, job, args, window, messages, hwnd):
    # The private fixture owns its synthetic source HWND. It never queries or
    # captures a window from the input desktop, and never activates this source.
    source = None
    user = c.WinDLL('user32', use_last_error=True)
    user.CreateWindowExW.argtypes = [w.DWORD,w.LPCWSTR,w.LPCWSTR,w.DWORD,c.c_int,c.c_int,c.c_int,c.c_int,
                                   w.HWND,w.HMENU,w.HINSTANCE,c.c_void_p]
    user.CreateWindowExW.restype = w.HWND
    user.DestroyWindow.argtypes = [w.HWND]
    if args.private_refresh_cycles:
        if not args.private_check or not ipc.private_desktop():
            raise ValueError('Background Refresh requires the private desktop')
        source = user.CreateWindowExW(0,'STATIC','',0,0,0,1,1,None,None,None,None)
        if not source:
            raise ValueError('Private source fixture failed')
    try:
        return hold_requests(ipc, job, args, window, messages, hwnd, source)
    finally:
        if source:
            user.DestroyWindow(source)


def hold_requests(ipc, job, args, window, messages, hwnd, private_source):
    # No idle inference or capture; a native Refresh request is the only trigger.
    previous = struct.pack('<QQ', 1, 1)
    cycles = 0
    user=c.WinDLL('user32',use_last_error=True)
    user.PostMessageW.argtypes=[w.HWND,w.UINT,w.WPARAM,w.LPARAM]
    user.GetWindowDisplayAffinity.argtypes=[w.HWND,c.POINTER(w.DWORD)]
    user.GetPropW.argtypes,user.GetPropW.restype=[w.HWND,w.LPCWSTR],c.c_void_p
    def private_request():
        if not args.private_check or not ipc.private_desktop():
            raise ValueError('Background Refresh requires the private desktop')
        if (not user.PostMessageW(hwnd,0x0006,1,private_source)
                or not user.PostMessageW(hwnd,0x0111,1005,0)):
            raise ValueError('Own Refresh command failed')
    if args.private_refresh_cycles:
        private_request()
    while window.poll() is None:
        try:
            item = messages.get(timeout=.05)
        except queue.Empty:
            continue
        if item is None:
            if window.poll() is None:
                window.wait(timeout=3)
            break
        if len(item) != 3:
            raise ValueError('Invalid refresh request')
        kind, token, source = item
        session, request = struct.unpack('<QQ', token)
        old_session, old_request = struct.unpack('<QQ', previous)
        if kind != 101 or session != old_session or request <= old_request:
            raise ValueError('Stale or duplicate refresh request')
        if private_source and source != private_source:
            raise ValueError('Refresh selected the wrong private source')
        previous = token
        affinity=w.DWORD()
        if not user.GetWindowDisplayAffinity(hwnd,c.byref(affinity)) or affinity.value!=0x11:
            raise ValueError('The native controls were not excluded before Refresh')
        began = time.monotonic()
        success = False
        try:
            native, coverage = snapshot(ipc, job, args, token, window, source)
            response = update(1, token, native, coverage['recognized_words'], coverage['uncertain_words'])
            success = True
        except (ValueError, OSError, sp.TimeoutExpired):
            response = update(2, token)
        if window.poll() is not None:
            break
        window.stdin.write(response)
        window.stdin.flush()
        await_event(messages, window, 104, token)
        cycles += 1
        ipc.event('source_refresh_completed', request=request, passed=success,
                  previous_snapshot_retained_on_failure=not success, worker_stopped=True,
                  elapsed_ms=round((time.monotonic()-began)*1000, 3), images_saved=False,
                  recognized_text_saved=False)
        if args.private_refresh_cycles:
            expected_success=args.refresh_fixture not in ('invalid','stall')
            if success != expected_success:
                raise ValueError('Injected Refresh result differed from its oracle')
            generation=user.GetPropW(hwnd,'OkuReadLines.Generation') or 0
            if generation != (request if success else 1):
                raise ValueError('Refresh published or retained the wrong generation')
            if cycles>=args.private_refresh_cycles:
                if not user.PostMessageW(hwnd,0x0010,0,0):
                    raise ValueError('Own Close command failed')
                window.wait(timeout=3)
                break
            private_request()
    return cycles
