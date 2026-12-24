"""Generated-data tests of the normal native application on a private desktop."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import queue
import struct
import subprocess as sp
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).parent / 'minimal_reading'))
import ocr_test as ipc


class GuiThread(c.Structure):
    _fields_ = [
        ('cbSize', w.DWORD), ('flags', w.DWORD), ('hwndActive', w.HWND),
        ('hwndFocus', w.HWND), ('hwndCapture', w.HWND), ('hwndMenuOwner', w.HWND),
        ('hwndMoveSize', w.HWND), ('hwndCaret', w.HWND), ('rcCaret', w.RECT),
    ]


class Harness:
    """Private-desktop Win32 harness shared by the generated native runtime scenarios."""

    def __init__(self, directory: Path, case: str):
        self.directory = directory
        self.case = case
        self.user = c.WinDLL('user32', use_last_error=True)
        u = self.user
        u.CreateWindowExW.argtypes = [w.DWORD, w.LPCWSTR, w.LPCWSTR, w.DWORD, c.c_int, c.c_int, c.c_int, c.c_int, w.HWND, w.HMENU, w.HINSTANCE, c.c_void_p]
        u.CreateWindowExW.restype = w.HWND
        u.DestroyWindow.argtypes = [w.HWND]
        u.GetPropW.argtypes, u.GetPropW.restype = [w.HWND, w.LPCWSTR], c.c_void_p
        u.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
        u.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
        u.IsWindowVisible.argtypes = [w.HWND]
        u.IsWindowEnabled.argtypes = [w.HWND]
        u.IsWindow.argtypes = [w.HWND]
        u.GetDlgItem.argtypes, u.GetDlgItem.restype = [w.HWND, c.c_int], w.HWND
        u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
        u.SendMessageW.argtypes, u.SendMessageW.restype = [w.HWND, w.UINT, w.WPARAM, w.LPARAM], c.c_ssize_t
        u.GetWindowRect.argtypes = [w.HWND, c.c_void_p]
        u.SetWindowPos.argtypes = [w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT]
        u.GetWindowDisplayAffinity.argtypes = [w.HWND, c.POINTER(w.DWORD)]
        u.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
        u.GetGUIThreadInfo.argtypes = [w.DWORD, c.c_void_p]
        u.GetDlgCtrlID.argtypes = [w.HWND]
        self.callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
        u.EnumWindows.argtypes = [self.callback, w.LPARAM]
        u.EnumChildWindows.argtypes = [w.HWND, self.callback, w.LPARAM]
        u.SetPropW.argtypes = [w.HWND, w.LPCWSTR, c.c_void_p]
        u.GetWindowLongW.argtypes = [w.HWND, c.c_int]
        u.GetScrollPos.argtypes = [w.HWND, c.c_int]
        self.job = ipc.Job()
        self.app = self.probe = self.holder = None
        self.source = None
        self.root = None
        self.oracle = None
        self.settings_file = None
        self.command = []
        self.images = os.environ.get('OKUREAD_UI_IMAGES')
        self.phase = 0
        self.checks = 0
        self.close_method = 0
        self.began = time.monotonic()

    def prop(self, hwnd, name):
        return self.user.GetPropW(hwnd, name) or 0

    def windows(self, pid=None, kind=None):
        found = []
        @self.callback
        def visit(hwnd, _):
            owner = w.DWORD()
            self.user.GetWindowThreadProcessId(hwnd, c.byref(owner))
            if pid is None or owner.value == pid:
                name = c.create_unicode_buffer(128)
                self.user.GetClassNameW(hwnd, name, 128)
                if kind is None or name.value == kind:
                    found.append((hwnd, owner.value, name.value))
            return True
        self.user.EnumWindows(visit, 0)
        return found

    def wait(self, predicate, timeout=8):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            value = predicate()
            if value:
                return value
            if self.app and self.app.poll() is not None:
                raise AssertionError('App exited')
            time.sleep(.015)
        raise AssertionError('Private phase deadline expired')

    def expected(self, fixture, request=1):
        flags = {'protocol': '--protocol-fixture', 'retained': '--retained-protocol-fixture'}
        worker = self.job.start([str(self.directory / 'oku_read_worker.exe'), flags[fixture]], stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0)
        messages = queue.Queue(maxsize=64)
        threading.Thread(target=ipc.read_packets, args=(worker.stdout, messages), daemon=True).start()
        kind, _ = messages.get(timeout=10)
        assert kind == 101
        token = struct.pack('<QQ', 1, request)
        worker.stdin.write(ipc.packet(1, token + struct.pack('<QI', 0, 0)))
        worker.stdin.flush()
        while True:
            item = messages.get(timeout=30)
            assert item is not None
            kind, payload = item
            if kind == 103:
                break
            assert kind == 102
        try:
            worker.stdin.write(ipc.packet(5, token + struct.pack('<QI', 0, 0)))
            worker.stdin.close()
        except OSError:
            pass
        worker.wait(timeout=8)
        assert worker.returncode == 0
        native = os.environ.get('OKUREAD_ISOLATED_NATIVE_ORACLE') == '1'
        helper = 'oku_read_snapshot_decoder.exe' if native else 'oku_read_snapshot_check.exe'
        ipc.event('native_fixture_decoder', independent_oracle=not native)
        decoder = self.job.start([str(self.directory / helper), '--native-app-stdout'], stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE)
        blob, errors = decoder.communicate(payload, timeout=8)
        assert decoder.returncode == 0 and not errors and len(blob) >= 48
        h = struct.unpack_from('<8I2Q', blob)
        assert h[0] == 0x314e414f and h[5] > 0
        text = blob[48 + h[1]:].decode('utf-16-le')
        assert len(text) == h[2]
        if fixture == 'protocol':
            assert text == 'Monitor 1\nGenerated 12345 Dialogue\n\n'
        elif fixture == 'retained':
            assert 'Stable0a' in text and 'Stable7b' in text
        return blob

    def inspect(self, *args, blob=None, negative=False):
        started = time.perf_counter()
        command = [str(self.directory / 'oku_read_native_app_probe.exe'), '--pid', str(self.app.pid), *args]
        self.probe = self.job.start(command, stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE)
        output, errors = self.probe.communicate(blob, timeout=10)
        elapsed_ms = round((time.perf_counter() - started) * 1000.0, 1)
        flags = [str(a) for a in args if str(a).startswith('--')]
        ipc.event('native_runtime_probe_timing', case=self.case, flags=flags, negative=negative, elapsed_ms=elapsed_ms)
        if negative:
            assert self.probe.returncode != 0
        else:
            if self.probe.returncode:
                for line in output.splitlines():
                    try:
                        row = json.loads(line)
                    except ValueError:
                        continue
                    numeric = {k: row[k] for k in ('check_line', 'hresult') if type(row.get(k)) is int}
                    ipc.event('native_runtime_probe_failure', case=self.case, **numeric)
            assert self.probe.returncode == 0
            rows = [json.loads(line) for line in output.splitlines()]
            assert rows and all(row.get('passed') for row in rows)
        assert not errors
        self.checks += 1

    def activate(self):
        self.user.SendMessageW(self.root, 0x0006, 1, self.source)

    def ui_image(self, which, index):
        if self.images:
            self.user.SetPropW(self.root, 'OkuRead.Test.ImageSaved', None)
            self.user.SendMessageW(self.root, 0x8000 + 153, which, index)
            assert self.prop(self.root, 'OkuRead.Test.ImageSaved')

    def ui_menu_image(self, index):
        if self.images:
            self.user.SetPropW(self.root, 'OkuRead.Test.ImageSaved', None)
            self.user.PostMessageW(self.root, 0x8000 + 153, 3, index)
            self.wait(lambda: self.prop(self.root, 'OkuRead.Test.ImageSaved'))

    def ui_rects(self, label, *items):
        if self.images:
            boxes = []
            for item in items:
                box = w.RECT()
                assert self.user.GetWindowRect(item, c.byref(box))
                boxes.append([box.left, box.top, box.right, box.bottom])
            open(os.path.join(self.images, 'rects.txt'), 'a').write('%s %r\n' % (label, boxes))

    def doc_image(self, doc, index, label):
        if self.images:
            self.user.SetPropW(doc[0], 'OkuRead.Test.ImageSaved', None)
            self.user.SendMessageW(doc[0], 0x8000 + 153, 0, index)
            assert self.prop(doc[0], 'OkuRead.Test.ImageSaved')
            title = c.create_unicode_buffer(512)
            self.user.GetWindowTextW(doc[0], title, 512)
            box = w.RECT()
            assert self.user.GetWindowRect(doc[0], c.byref(box))
            open(os.path.join(self.images, 'rects.txt'), 'a', encoding='utf-8').write(
                'document-%d %r %r %r\n' % (index, label, [box.left, box.top, box.right, box.bottom], title.value))

    def ui_cues(self, hwnd):
        if self.images:
            self.user.SendMessageW(hwnd, 0x0127, 0x00020002, 0)

    def ui_status(self, label):
        if self.images:
            open(os.path.join(self.images, 'status.txt'), 'a', encoding='utf-8').write('%s: %s\n' % (label, self.status_text()))

    def focused(self):
        info = GuiThread()
        info.cbSize = c.sizeof(GuiThread)
        assert self.user.GetGUIThreadInfo(self.user.GetWindowThreadProcessId(self.root, None), c.byref(info))
        return info.hwndFocus

    def tab_to(self, control):
        for _ in range(24):
            current = self.focused()
            if current == control:
                break
            assert current and self.user.PostMessageW(current, 0x0100, 9, 0)
            self.wait(lambda: self.focused() != current)
        assert control and self.focused() == control

    def text_of(self, control):
        text = c.create_unicode_buffer(512)
        self.user.SendMessageW(control, 0x000d, 512, c.addressof(text))
        return text.value

    def status_text(self):
        return self.text_of(self.user.GetDlgItem(self.root, 1004))

    def read(self, invoke=True):
        starts = self.prop(self.root, 'OkuRead.App.ReadStarts')
        self.activate()
        if invoke:
            self.inspect('--invoke', '1005')
        else:
            self.user.SendMessageW(self.root, 0x0312, 1, 0)
        self.wait(lambda: self.prop(self.root, 'OkuRead.App.ReadStarts') > starts)

    def ready(self):
        self.wait(lambda: not self.prop(self.root, 'OkuReadLines.Busy') and
                  self.prop(self.root, 'OkuReadLines.Ready') and
                  self.prop(self.root, 'OkuRead.Latency.Generation') == self.prop(self.root, 'OkuReadLines.Generation'))

    def document(self, invoke=True):
        if invoke:
            self.inspect('--invoke', '1006')
        else:
            self.user.SendMessageW(self.root, 0x0111, 1006, 0)
        return self.wait(lambda: [x for x in self.windows(kind='OkuReadNativeDocument-v1')
                                  if self.user.IsWindowVisible(x[0]) and self.prop(x[0], 'OkuRead.Document.Generation')])[0]

    def document_body(self, doc):
        return self.text_of(self.user.GetDlgItem(doc[0], 1001))

    def close_overlay(self, method='close'):
        self.close_method = ('close', 'system', 'button', 'escape').index(method) + 1
        if method == 'close':
            self.user.PostMessageW(self.root, 0x0010, 0, 0)
        elif method == 'system':
            self.user.PostMessageW(self.root, 0x0112, 0xf060, 0)
        elif method == 'button':
            self.inspect('--invoke', '1002')
        else:
            self.user.PostMessageW(self.user.GetDlgItem(self.root, 1003), 0x0100, 0x1b, 0)
        self.wait(lambda: not self.user.IsWindowVisible(self.root) and not self.prop(self.root, 'OkuReadLines.Generation'), timeout=2)
        assert self.app.poll() is None

    def launch(self):
        self.app = self.job.start(self.command, stdout=sp.PIPE, stderr=sp.PIPE)
        self.root = self.wait(lambda: (self.windows(self.app.pid, 'OkuReadSourceLinesControl-v1') or [[None]])[0][0])
        self.wait(lambda: self.prop(self.root, 'OkuRead.App.Native') and self.prop(self.root, 'OkuReadLines.Ready'))


def _case_snapshot(h: Harness):
    h.read()
    h.wait(lambda: h.prop(h.root, 'OkuReadLines.Generation'))
    h.ready()
    h.phase = 3
    h.inspect(blob=h.oracle)
    h.inspect('--wrong-text', blob=h.oracle, negative=True)


def _case_document(h: Harness):
    _case_snapshot(h)
    doc = h.document()
    h.inspect('--document-pid', str(doc[1]), blob=h.oracle)
    h.ui_cues(doc[0])
    h.doc_image(doc, 7201, 'access keys shown')
    h.inspect('--document-pid', str(doc[1]), '--wrong-text', blob=h.oracle, negative=True)
    h.inspect('--document-pid', str(doc[1]), '--document-size', blob=h.oracle)
    def size_line():
        text = c.create_unicode_buffer(64)
        h.user.SendMessageW(h.user.GetDlgItem(doc[0], 1006), 0x000d, 64, c.addressof(text))
        return text.value
    first_size = size_line()
    assert first_size.startswith('Text size ')
    h.user.PostMessageW(h.user.GetDlgItem(doc[0], 1001), 0x0106, ord('l'), 0x20000000)
    h.wait(lambda: size_line() != first_size)
    h.user.PostMessageW(h.user.GetDlgItem(doc[0], 1001), 0x0106, ord('s'), 0x20000000)
    h.wait(lambda: size_line() == first_size)
    badge = h.user.GetDlgItem(doc[0], 1009)
    assert not badge or not h.user.IsWindowVisible(badge)


def _case_close_paths(h: Harness):
    _case_snapshot(h)
    doc = h.document()
    h.inspect('--document-pid', str(doc[1]), blob=h.oracle)
    h.inspect('--document-pid', str(doc[1]), '--wrong-text', blob=h.oracle, negative=True)
    h.phase = 4
    for method in ('close', 'system', 'button', 'escape'):
        h.close_overlay(method)
        h.wait(lambda: not h.windows(kind='OkuReadNativeDocument-v1'), timeout=4)
        second = h.job.start([str(h.directory / 'oku_read.exe'), '--private-app', '--private-worker', 'protocol'])
        second.wait(timeout=2)
        assert second.returncode == 0
        h.wait(lambda: h.user.IsWindowVisible(h.root))
        assert not h.prop(h.root, 'OkuReadLines.Generation')
        h.read()
        h.wait(lambda: h.prop(h.root, 'OkuReadLines.Generation') and not h.prop(h.root, 'OkuReadLines.Busy'))


def _case_hotkey_toggle(h: Harness):
    _case_snapshot(h)
    doc = h.document()
    h.inspect('--document-pid', str(doc[1]), blob=h.oracle)
    h.inspect('--document-pid', str(doc[1]), '--wrong-text', blob=h.oracle, negative=True)
    for _ in range(3):
        starts = h.prop(h.root, 'OkuRead.App.ReadStarts')
        h.user.SendMessageW(h.root, 0x0312, 1, 0)
        h.wait(lambda: not h.user.IsWindowVisible(h.root) and not h.user.IsWindow(doc[0]) and not h.prop(h.root, 'OkuReadLines.Generation'), timeout=4)
        assert not h.prop(h.root, 'OkuReadLines.Generation') and not h.prop(h.root, 'OkuReadLines.Count')
        assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts and h.app.poll() is None
        h.read(invoke=False)
        h.wait(lambda: h.user.IsWindowVisible(h.root) and h.prop(h.root, 'OkuReadLines.Generation') and not h.prop(h.root, 'OkuReadLines.Busy'))
        assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts + 1
        h.inspect(blob=h.oracle)
        doc = h.document()
        h.inspect('--document-pid', str(doc[1]), blob=h.oracle)
    _auto_hide_checks(h)


def _auto_hide_checks(h: Harness):
    """Decision 0027: the strip hides while idle by default; off keeps it shown.
    The private desktop has no keyboard or pointer, so use is stated with test
    properties, and the idle time is shortened (without it the strip never
    hides here, which keeps every other generated UI check unchanged)."""
    u = h.user
    limit = 0.4
    read, controls, hold, toggle, show_text, pause = 2101, 2102, 2104, 2111, 2114, 2115
    def command(action):
        u.SendMessageW(h.root, 0x8000 + 150, action, 0)
    def visible():
        return bool(u.IsWindowVisible(h.root))
    def hidden_by_idle():
        return not visible() and h.prop(h.root, 'OkuRead.App.ControlsAutoHidden')
    def shown_again():
        return visible() and not h.prop(h.root, 'OkuRead.App.ControlsAutoHidden')
    def stays_visible():
        hides = h.prop(h.root, 'OkuRead.App.AutoHides')
        time.sleep(limit * 3)
        assert shown_again() and h.prop(h.root, 'OkuRead.App.AutoHides') == hides
    def read_now():
        starts = h.prop(h.root, 'OkuRead.App.ReadStarts')
        command(read)
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.ReadStarts') > starts)
        h.ready()
    def settings_choice(on):
        u.SendMessageW(h.root, 0x0111, 1007, 0)
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.SettingsOpen'))
        popup = h.wait(lambda: (h.windows(h.app.pid, 'OkuReadSettings-v1') or [[None]])[0][0])
        stays_visible()  # Settings open is use.
        item = u.GetDlgItem(popup, 1150)
        assert u.SendMessageW(item, 0x00f0, 0, 0) == (0 if on else 1)
        u.SendMessageW(item, 0x00f1, 1 if on else 0, 0)
        u.SendMessageW(popup, 0x0111, 1150, item)
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.AutoHide') == (1 if on else 0))
        u.PostMessageW(popup, 0x0111, 1105, 0)
        h.wait(lambda: not h.prop(h.root, 'OkuRead.App.SettingsOpen'))

    assert h.prop(h.root, 'OkuRead.App.AutoHide') == 1 and h.prop(h.root, 'OkuRead.App.CoverLetters') == 1
    assert visible() and not h.prop(h.root, 'OkuRead.App.AutoHides')
    u.SetPropW(h.root, 'OkuRead.Test.AutoHideMs', int(limit * 1000))
    # A manual read shows the strip. Once the text is drawn and nothing uses
    # the strip it hides, saying once how to bring it back.
    spoken = h.prop(h.root, 'OkuRead.App.StatusSpoken')
    read_now()
    h.wait(hidden_by_idle, timeout=4)
    assert h.prop(h.root, 'OkuRead.App.AutoHides') == 1
    line = h.status_text()
    assert line.startswith('Controls hidden \u00b7 ') and line.endswith(' shows them')
    assert h.prop(h.root, 'OkuRead.App.StatusSpoken') > spoken
    # Overlay text, reading targets and Read document stay available.
    assert h.prop(h.root, 'OkuReadLines.Generation') and h.prop(h.root, 'OkuReadLines.Count')
    assert any(u.IsWindowVisible(x[0]) for x in h.windows(h.app.pid, 'OkuReadSourceReadingBlock-v1'))
    h.document(invoke=False)
    assert hidden_by_idle()
    # Show controls brings it back with the keyboard and the current status,
    # and it stays while the keyboard or the pointer is in it.
    for use in ('OkuRead.Test.KeyboardInside', 'OkuRead.Test.PointerInside'):
        command(controls)
        h.wait(shown_again)
        assert not h.status_text().startswith('Controls hidden')
        u.SetPropW(h.root, use, 1)
        stays_visible()
        spoken = h.prop(h.root, 'OkuRead.App.StatusSpoken')
        u.SetPropW(h.root, use, None)
        h.wait(hidden_by_idle, timeout=4)
        # Said once per run: later hides are silent.
        assert h.prop(h.root, 'OkuRead.App.StatusSpoken') == spoken
        assert not h.status_text().startswith('Controls hidden')
    # A Refresh shortcut shows the strip during the read; it hides again after.
    hides = h.prop(h.root, 'OkuRead.App.AutoHides')
    read_now()
    h.wait(lambda: hidden_by_idle() and h.prop(h.root, 'OkuRead.App.AutoHides') > hides, timeout=4)
    # Off: the strip stays visible while the overlay is open, after reads and
    # shortcuts too.
    command(controls)
    h.wait(shown_again)
    settings_choice(False)
    stays_visible()
    read_now()
    stays_visible()
    for action in (hold, hold, show_text, show_text):
        command(action)
    stays_visible()
    command(pause)
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.Paused'))
    stays_visible()
    command(pause)
    h.wait(lambda: not h.prop(h.root, 'OkuRead.App.Paused') and h.prop(h.root, 'OkuReadLines.Generation'))
    stays_visible()
    # Explicit Close and Minimize keep their rules.
    command(toggle)
    h.wait(lambda: not visible() and not h.prop(h.root, 'OkuReadLines.Generation'), timeout=4)
    time.sleep(limit * 3)
    assert not visible()
    starts = h.prop(h.root, 'OkuRead.App.ReadStarts')
    command(toggle)
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.ReadStarts') > starts)
    h.ready()
    stays_visible()
    u.SendMessageW(h.root, 0x0111, 1014, 0)
    h.wait(lambda: not visible() and h.prop(h.root, 'OkuRead.App.ControlsMinimized'))
    assert not h.prop(h.root, 'OkuRead.App.ControlsAutoHidden')
    read_now()
    assert not visible() and h.prop(h.root, 'OkuRead.App.ControlsMinimized')
    command(controls)
    h.wait(shown_again)
    # On again: it hides once more.
    settings_choice(True)
    h.wait(hidden_by_idle, timeout=4)
    ipc.event('native_auto_hide', passed=True, default_on=True, idle_hides=True, show_controls_restores=True,
              keyboard_and_pointer_keep=True, settings_keeps=True, off_keeps_visible=True, explicit_close_kept=True,
              minimize_kept=True, simulated_use=True, private_desktop=True, capture_used=False)


def _case_pause_ready(h: Harness):
    planes, hosts = 'OkuReadSourceLineDrawing-v1', 'OkuReadSourceReadingBlock-v1'
    image_serial = 2000
    def pause_image():
        nonlocal image_serial
        if h.images:
            image_serial += 1
            h.ui_image(0, image_serial)
    def no_text():
        return not h.windows(h.app.pid, planes) and not h.windows(h.app.pid, hosts) and not h.prop(h.root, 'OkuRead.App.DocumentWords')
    def pause():
        h.user.SendMessageW(h.root, 0x0111, 1013, 0)
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.Paused') and no_text())
        assert h.user.IsWindowVisible(h.root) and not h.prop(h.root, 'OkuReadLines.Busy') and not h.prop(h.root, 'OkuRead.App.AutoArmed')
        pause_image()
    def resume():
        h.user.SendMessageW(h.root, 0x0111, 1013, 0)
        h.wait(lambda: not h.prop(h.root, 'OkuRead.App.Paused'))
        pause_image()
    h.read()
    h.ready()
    assert h.focused() == h.user.GetDlgItem(h.root, 1005)
    h.inspect(blob=h.oracle)
    generation = h.prop(h.root, 'OkuReadLines.Generation')
    starts = h.prop(h.root, 'OkuRead.App.ReadStarts')
    h.user.SetPropW(h.root, 'OkuRead.Probe.OverlayHeld', None)
    h.user.SetPropW(h.root, 'OkuRead.Probe.Check', None)
    h.holder = h.job.start([str(h.directory / 'oku_read_native_app_probe.exe'), '--pid', str(h.app.pid), '--hold-overlay', 'retired'], stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE)
    h.holder.stdin.write(h.oracle)
    h.holder.stdin.close()
    h.holder.stdin = None
    h.wait(lambda: h.prop(h.root, 'OkuRead.Probe.OverlayHeld'))
    h.document()
    pause()
    frozen = h.prop(h.root, 'OkuRead.App.ReadStarts')
    h.wait(lambda: not h.windows(kind='OkuReadNativeDocument-v1'), timeout=4)
    h.user.SetPropW(h.root, 'OkuRead.Probe.Check', 1)
    output, errors = h.holder.communicate(timeout=10)
    assert h.holder.returncode == 0 and not errors and b'native_overlay_held_element' in output
    h.inspect('--invoke', '1006')
    assert not h.windows(kind='OkuReadNativeDocument-v1')
    h.ui_image(0, 2101)
    assert h.status_text() == 'Paused · Resume to read' and h.focused() == h.user.GetDlgItem(h.root, 1013)
    time.sleep(.4)
    assert no_text() and h.prop(h.root, 'OkuRead.App.ReadStarts') == frozen
    h.user.PostMessageW(h.user.GetDlgItem(h.root, 1013), 0x0106, ord('p'), 0x20000000)
    h.wait(lambda: not h.prop(h.root, 'OkuRead.App.Paused'))
    assert h.prop(h.root, 'OkuReadLines.Generation') == generation and h.prop(h.root, 'OkuRead.App.ReadStarts') == starts
    pause()
    resume()
    assert h.prop(h.root, 'OkuReadLines.Generation') == generation and h.prop(h.root, 'OkuRead.App.ReadStarts') == starts
    h.inspect(blob=h.oracle)
    restored = h.document()
    h.inspect('--document-pid', str(restored[1]), blob=h.oracle)
    pause()
    h.user.SetPropW(h.root, 'OkuRead.Test.FailCaptureBarrier', 1)
    h.activate()
    h.user.SendMessageW(h.root, 0x8000 + 150, 2101, 0)
    h.wait(lambda: not h.prop(h.root, 'OkuReadLines.Busy') and h.prop(h.root, 'OkuReadLines.RefreshFailed'))
    h.user.SetPropW(h.root, 'OkuRead.Test.FailCaptureBarrier', None)
    assert not h.prop(h.root, 'OkuRead.App.Paused') and h.prop(h.root, 'OkuReadLines.Generation') == generation
    h.inspect(blob=h.oracle)
    ipc.event('native_pause_resume', passed=True, case=h.case, private_desktop=True, capture_used=False)


def _case_auto_retained(h: Harness):
    u = h.user
    u.SetThreadDpiAwarenessContext.argtypes, u.SetThreadDpiAwarenessContext.restype = [c.c_void_p], c.c_void_p
    assert u.SetThreadDpiAwarenessContext(c.c_void_p(-4))
    h.read()
    h.ready()
    h.inspect(blob=h.oracle)
    def text(hwnd):
        buf = c.create_unicode_buffer(8192)
        u.SendMessageW(hwnd, 0x000d, len(buf), c.addressof(buf))
        return buf.value
    def targets_now():
        found = {}
        @h.callback
        def collect(hwnd, _):
            if u.IsWindowVisible(hwnd):
                found[text(hwnd)] = hwnd
            return True
        for hwnd, _, _ in h.windows(h.app.pid, 'OkuReadSourceReadingBlock-v1'):
            u.EnumChildWindows(hwnd, collect, 0)
        return found
    def geometry(hwnd):
        rect = w.RECT()
        assert u.GetWindowRect(hwnd, c.byref(rect))
        return rect.left, rect.top, rect.right, rect.bottom
    baseline = targets_now()
    assert len(baseline) == 8
    assert all(n in baseline for n in ('Stable0a Stable0b', 'Stable1a Stable1b', 'Stable2a Stable2b'))
    visible = [hwnd for hwnd, _, kind in h.windows(h.app.pid) if kind in ('OkuReadSourceReadingBlock-v1', 'OkuReadSourceLineDrawing-v1') and u.IsWindowVisible(hwnd)]
    positions = {hwnd: geometry(hwnd) for hwnd in visible + list(baseline.values())}
    events = []
    hook_type = c.WINFUNCTYPE(None, w.HANDLE, w.DWORD, w.HWND, c.c_long, c.c_long, w.DWORD, w.DWORD)
    @hook_type
    def on_event(hook, event, hwnd, obj, child, thread, stamp):
        if obj == 0 and child == 0:
            events.append((event, hwnd))
    u.SetWinEventHook.argtypes = [w.DWORD, w.DWORD, w.HMODULE, hook_type, w.DWORD, w.DWORD, w.DWORD]
    u.SetWinEventHook.restype = w.HANDLE
    u.UnhookWinEvent.argtypes = [w.HANDLE]
    hook = u.SetWinEventHook(0x8000, 0x8003, None, on_event, h.app.pid, 0, 0)
    assert hook
    u.PeekMessageW.argtypes = [c.POINTER(w.MSG), w.HWND, w.UINT, w.UINT, w.UINT]
    def pump():
        msg = w.MSG()
        while u.PeekMessageW(c.byref(msg), None, 0, 0, 1):
            u.TranslateMessage(c.byref(msg))
            u.DispatchMessageW(c.byref(msg))
        return True
    def auto(enabled):
        if bool(h.prop(h.root, 'OkuRead.App.AutoRefresh')) != enabled:
            u.SendMessageW(u.GetDlgItem(h.root, 1009), 0x00f5, 0, 0)
    def settled():
        h.wait(lambda: pump() and not h.prop(h.root, 'OkuReadLines.Busy') and
               (not h.prop(h.root, 'OkuReadLines.Generation') or
                h.prop(h.root, 'OkuRead.Latency.Generation') == h.prop(h.root, 'OkuReadLines.Generation')))
    sampled = capture_sampled = 0
    held = h.job.start([str(h.directory / 'oku_read_native_app_probe.exe'), '--pid', str(h.app.pid), '--hold-overlay', 'retained'], stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE)
    held.stdin.write(h.oracle)
    held.stdin.close()
    h.wait(lambda: pump() and h.prop(h.root, 'OkuRead.Probe.OverlayHeld'))
    try:
        starts = h.prop(h.root, 'OkuRead.App.ReadStarts')
        auto(True)
        end = time.monotonic() + 12
        while h.prop(h.root, 'OkuRead.App.ReadStarts') < starts + 12:
            assert time.monotonic() < end and h.app.poll() is None
            pump()
            reading = h.prop(h.root, 'OkuRead.App.ReadStarts')
            generation = h.prop(h.root, 'OkuReadLines.Generation')
            capturing = bool(h.prop(h.root, 'OkuReadLines.Busy') and reading > generation and h.prop(h.root, 'OkuRead.Test.WorkerDone') < reading)
            for hwnd in positions:
                assert u.IsWindowVisible(hwnd) and geometry(hwnd) == positions[hwnd]
                if capturing and hwnd in visible:
                    actual = w.DWORD()
                    queried = u.GetWindowDisplayAffinity(hwnd, c.byref(actual))
                    if (h.prop(h.root, 'OkuReadLines.Busy') and h.prop(h.root, 'OkuRead.App.ReadStarts') == reading and
                            h.prop(h.root, 'OkuReadLines.Generation') == generation and h.prop(h.root, 'OkuRead.Test.WorkerDone') < reading):
                        assert queried and actual.value == 0x11
                        capture_sampled += 1
            if h.prop(h.root, 'OkuReadLines.Busy'):
                sampled += 1
                assert h.prop(h.root, 'OkuRead.App.CaptureRetained')
            time.sleep(.01)
        auto(False)
        settled()
        pump()
        assert sampled > 0 and capture_sampled > 0
        assert not [row for row in events if row[0] in (0x8001, 0x8003) and row[1] in positions]
        assert targets_now() == baseline
        assert h.prop(h.root, 'OkuRead.App.ReusedTargets') == 8 and h.prop(h.root, 'OkuRead.App.ReusedVisuals') > 0
        for hwnd in visible:
            actual = w.DWORD()
            assert u.GetWindowDisplayAffinity(hwnd, c.byref(actual)) and actual.value == 0x11
        u.SetPropW(h.root, 'OkuRead.Probe.Check', 1)
        held.wait(timeout=5)
        output, errors = held.stdout.read(), held.stderr.read()
        assert held.returncode == 0 and not errors and all(json.loads(row).get('passed') for row in output.splitlines())
        auto(True)
        h.wait(lambda: pump() and h.prop(h.root, 'OkuReadLines.Busy'))
        u.SendMessageW(h.root, 0x0312, 8, 0)
        assert not h.prop(h.root, 'OkuRead.App.ShowText')
        assert not [hwnd for hwnd, _, _ in h.windows(h.app.pid, 'OkuReadSourceLineDrawing-v1') if u.IsWindowVisible(hwnd)]
        u.SendMessageW(h.root, 0x0312, 8, 0)
        assert h.prop(h.root, 'OkuRead.App.ShowText')
        assert [hwnd for hwnd, _, _ in h.windows(h.app.pid, 'OkuReadSourceLineDrawing-v1') if u.IsWindowVisible(hwnd)]
        auto(False)
        settled()
        u.SendMessageW(h.root, 0x0312, 4, 0)
        h.wait(lambda: pump() and h.prop(h.root, 'OkuRead.App.Paused'))
        assert not targets_now()
        u.SendMessageW(h.root, 0x0312, 4, 0)
        h.wait(lambda: pump() and not h.prop(h.root, 'OkuRead.App.Paused'))
        assert targets_now()
        # The idle strip stays hidden across a successful automatic read.
        u.SetPropW(h.root, 'OkuRead.Test.AutoHideMs', 400)
        u.SendMessageW(h.root, 0x8000 + 150, 2102, 0)
        h.wait(lambda: pump() and h.prop(h.root, 'OkuRead.App.ControlsAutoHidden'))
        generation = h.prop(h.root, 'OkuReadLines.Generation')
        auto(True)
        h.wait(lambda: pump() and h.prop(h.root, 'OkuReadLines.Generation') > generation)
        auto(False)
        settled()
        assert not u.IsWindowVisible(h.root) and h.prop(h.root, 'OkuRead.App.ControlsAutoHidden')
        assert targets_now()
        h.close_overlay()
        pump()
        assert not targets_now()
        ipc.event('native_retained_auto', passed=True, case=h.case, busy_samples=sampled, capture_samples=capture_sampled,
                  unchanged_cycles=12, unchanged_hide_or_destroy_events=0, unchanged_target_identity=True,
                  held_uia_verified=True, capture_exclusion_verified=True, screen_capture_used=False, physical_flicker_measured=False)
    finally:
        u.UnhookWinEvent(hook)
        if held.poll() is None:
            held.kill()
            held.wait()


def _case_auto_stops(h: Harness):
    u = h.user
    for _, stop in (
        ('close', lambda: h.close_overlay()),
        ('hotkey', lambda: u.SendMessageW(h.root, 0x0312, 1, 0)),
        ('display', lambda: u.SendMessageW(h.root, 0x007e, 0, 0)),
        ('suspend', lambda: (u.SendMessageW(h.root, 0x0218, 4, 0), u.SendMessageW(h.root, 0x0218, 7, 0))),
        ('lock', lambda: (u.SendMessageW(h.root, 0x02b1, 7, 0), u.SendMessageW(h.root, 0x02b1, 8, 0))),
    ):
        h.read()
        h.ready()
        h.inspect('--toggle', '1009')
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.AutoTicks') >= 1 and h.prop(h.root, 'OkuRead.App.AutoRefresh'))
        stop()
        assert not h.prop(h.root, 'OkuRead.App.AutoRefresh') and not h.prop(h.root, 'OkuRead.App.AutoArmed') and not h.prop(h.root, 'OkuRead.App.AutoRetention')
        h.wait(lambda: not h.prop(h.root, 'OkuReadLines.Busy'), timeout=3)
        starts, ticks = h.prop(h.root, 'OkuRead.App.ReadStarts'), h.prop(h.root, 'OkuRead.App.AutoTicks')
        time.sleep(.4)
        assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts and h.prop(h.root, 'OkuRead.App.AutoTicks') == ticks and not h.prop(h.root, 'OkuReadLines.Generation')
        u.SendMessageW(h.root, 0x8000 + 150, 2102, 0)
        h.inspect('--toolbar', '0', '1', '1')
    h.read()
    h.ready()
    time.sleep(.4)
    assert not h.prop(h.root, 'OkuRead.App.AutoRefresh') and not h.prop(h.root, 'OkuRead.App.AutoArmed')
    ipc.event('native_auto_stops', passed=True, paths=5, private_desktop=True, capture_used=False)


def _case_refresh_timeout(h: Harness):
    # Hold A before the worker starts, supersede twice, and deliver A's real
    # WM_TIMER before the broker can post its cancellation. Only C may run.
    u = h.user
    refresh = lambda: u.SendMessageW(h.root, 0x0111, 1005, 0)
    timer = lambda: h.prop(h.root, 'OkuRead.Test.DeadlineTimer')
    u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainHold', 1)
    try:
        refresh()
        h.wait(lambda: h.prop(h.root, 'OkuRead.Test.CaptureDrainEntered'))
        first = timer()
        assert first
        refresh()
        refresh()
        u.SendMessageW(h.root, 0x0113, first, 0)
        assert timer() != first and h.prop(h.root, 'OkuReadLines.Busy')
        u.SendMessageW(h.root, 0x0113, first, 0)
        assert h.prop(h.root, 'OkuReadLines.Busy') and not h.prop(h.root, 'OkuReadLines.RefreshFailed')
    finally:
        u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainHold', None)
    h.ready()
    assert h.prop(h.root, 'OkuReadLines.Generation') == 3
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == 1
    assert not h.prop(h.root, 'OkuReadLines.RefreshFailed')
    h.inspect(blob=h.oracle)
    # Also expire a read with nothing queued. The prior snapshot must remain
    # readable. A new request can start while the retired read is draining.
    u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainEntered', None)
    u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainHold', 1)
    try:
        refresh()
        h.wait(lambda: h.prop(h.root, 'OkuRead.Test.CaptureDrainEntered'))
        expired = timer()
        assert expired
        u.SendMessageW(h.root, 0x0113, expired, 0)
        assert not timer() and not h.prop(h.root, 'OkuReadLines.Busy')
        assert h.prop(h.root, 'OkuReadLines.Generation') == 3
        assert h.prop(h.root, 'OkuReadLines.RefreshFailed') and 'earlier text kept' in h.status_text()
        assert u.IsWindowEnabled(u.GetDlgItem(h.root, 1005))
        refresh()
        assert timer() and timer() != expired
        u.SendMessageW(h.root, 0x0113, expired, 0)
        assert h.prop(h.root, 'OkuReadLines.Busy')
    finally:
        u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainHold', None)
    h.ready()
    assert h.prop(h.root, 'OkuReadLines.Generation') == 5
    assert not h.prop(h.root, 'OkuReadLines.RefreshFailed') and not timer()
    h.inspect(blob=h.oracle)


def _case_settings_shortcuts(h: Harness):
    # All messages target our private controls. The private app has a fake
    # registration table and writes only to this case's temporary settings.
    u = h.user
    def settings():
        h.inspect('--invoke', '1007')
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.SettingsOpen'))
        return h.wait(lambda: h.windows(h.app.pid, 'OkuReadSettings-v1'))[0][0]
    def command(control):
        item = u.GetDlgItem(hwnd, control)
        assert item and u.IsWindowVisible(item)
        u.SendMessageW(hwnd, 0x0111, control, item)
    def pick(control, index):
        item = u.GetDlgItem(hwnd, control)
        assert u.SendMessageW(item, 0x014e, index, 0) == index
        u.SendMessageW(hwnd, 0x0111, control | (1 << 16), item)
    def choose(row, modifiers, key):
        pick(1140, row)
        pick(1141, modifiers)
        pick(1142, key)
    def apply(message):
        command(1143)
        text = h.text_of(u.GetDlgItem(hwnd, 1145))
        assert message in text
        if message != 'Saved.':
            assert 'Shortcuts unchanged.' in text
    def restart():
        u.PostMessageW(h.root, 0x0111, 1008, 0)
        assert h.app.wait(timeout=9) == 0
        assert h.app.communicate(timeout=1) == (b'', b'')
        h.launch()

    hwnd = settings()
    h.inspect('--settings-shortcuts')
    command(1113)
    pick(1142, ord('H') - 65)
    # Escaping from the Action list without changing rows keeps the draft.
    u.SendMessageW(hwnd, 0x0111, 1140 | (8 << 16), u.GetDlgItem(hwnd, 1140))  # CBN_CLOSEUP
    assert 'Ctrl+Alt+H' in h.text_of(u.GetDlgItem(hwnd, 1145))
    pick(1142, ord('G') - 65)
    assert h.text_of(u.GetDlgItem(hwnd, 1145)) == h.text_of(u.GetDlgItem(hwnd, 1120))
    assert not h.settings_file.exists()
    choose(0, 0, ord('R') - 65)
    apply('reserved')
    choose(0, 0, ord('O') - 65)
    apply('assigned to Show controls')
    choose(0, 2, ord('K') - 65)
    u.SetPropW(h.root, 'OkuRead.Test.RefuseShortcut', 1)
    try:
        apply('could not register')
    finally:
        u.SetPropW(h.root, 'OkuRead.Test.RefuseShortcut', None)
    blocked = Path(str(h.settings_file) + '.new')
    blocked.mkdir()
    try:
        apply('could not save')
    finally:
        blocked.rmdir()
    h.inspect('--shortcuts')
    assert not h.settings_file.exists()
    apply('Saved.')
    choose(1, 2, 36 + 10)  # Refresh, F11
    apply('Saved.')
    choose(2, 1, 26 + 3)   # Show controls, 3
    apply('Saved.')
    choose(8, 2, ord('J') - 65)
    apply('Saved.')
    keys = ('Ctrl+Shift+K,Ctrl+Alt+Shift+3,Ctrl+Shift+J,Ctrl+Alt+Shift+P,Ctrl+Shift+F11,'
            'Ctrl+Alt+Shift+A,Ctrl+Alt+Shift+C,Ctrl+Alt+Shift+T,Ctrl+Alt+Shift+S')
    assert 'shortcuts=' + keys in h.settings_file.read_text('ascii').splitlines()
    h.inspect('--settings-shortcuts', '--expected-shortcuts', keys)
    h.inspect('--shortcuts', '--expected-shortcuts', keys)
    command(1113)
    h.inspect('--settings', '--expected-shortcuts', keys)
    restart()
    h.inspect('--shortcuts', '--expected-shortcuts', keys)
    h.activate()
    # A queued message for the old chord must be ignored even if its numeric
    # ID has been reused. The new binding must still dispatch the same action.
    u.SendMessageW(h.root, 0x0312, 1, (ord('G') << 16) | 3)
    assert not h.prop(h.root, 'OkuReadLines.Busy') and not h.prop(h.root, 'OkuRead.App.ReadStarts')
    u.SendMessageW(h.root, 0x0312, 1, (ord('K') << 16) | 6)
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.ReadStarts') == 1)
    h.ready()
    hwnd = settings()
    command(1113)
    command(1144)
    assert 'restored' in h.text_of(u.GetDlgItem(hwnd, 1145))
    assert 'shortcuts=' not in h.settings_file.read_text('ascii')
    h.inspect('--settings-shortcuts')
    h.inspect('--shortcuts')
    command(1105)
    h.wait(lambda: not h.prop(h.root, 'OkuRead.App.SettingsOpen'))
    # Simulate a startup collision. Resolve it using only Tab, arrow keys
    # and Enter delivered to this private Settings window.
    u.SendMessageW(h.root, 0x8000 + 168, 0x1fe, 1)
    hwnd = settings()
    def key(control, vk):
        item = u.GetDlgItem(hwnd, control)
        h.tab_to(item)
        assert u.PostMessageW(item, 0x0100, vk, 0)
    key(1113, 13)
    h.wait(lambda: u.IsWindowVisible(u.GetDlgItem(hwnd, 1140)))
    assert 'unavailable' in h.text_of(u.GetDlgItem(hwnd, 1120))
    key(1142, 0x28)  # Next key after G is H.
    h.wait(lambda: u.SendMessageW(u.GetDlgItem(hwnd, 1142), 0x0147, 0, 0) == 7)
    key(1143, 13)
    h.wait(lambda: 'Saved.' in h.text_of(u.GetDlgItem(hwnd, 1145)))
    assert h.prop(h.root, 'OkuRead.App.Shortcuts') == 0x1ff
    assert 'Ctrl+Alt+H' in h.text_of(u.GetDlgItem(hwnd, 1120))
    key(1144, 13)
    h.wait(lambda: 'restored' in h.text_of(u.GetDlgItem(hwnd, 1145)))
    assert 'shortcuts=' not in h.settings_file.read_text('ascii')
    h.inspect('--shortcuts')
    command(1105)
    h.wait(lambda: not h.prop(h.root, 'OkuRead.App.SettingsOpen'))
    # The first unavailable action is selected even when it's the last row.
    # Retry it without changing the key or writing a new preference.
    u.SendMessageW(h.root, 0x8000 + 168, 0x1fb, 1)
    hwnd = settings()
    command(1113)
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1140), 0x0147, 0, 0) == 8
    assert 'Ctrl+Alt+T, unavailable' in h.text_of(u.GetDlgItem(hwnd, 1145))
    apply('Saved.')
    assert h.prop(h.root, 'OkuRead.App.Shortcuts') == 0x1ff
    assert 'shortcuts=' not in h.settings_file.read_text('ascii')
    ipc.event('native_shortcut_changes', passed=True, simulated_registration=True,
              conflict_rollback=True, save_rollback=True, persisted=True, restored=True, keyboard_edit=True)


def _case_settings_persist(h: Harness):
    u = h.user
    import_text = lambda: h.settings_file.read_bytes().decode('ascii')
    def popup():
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.SettingsOpen'))
        return (h.windows(h.app.pid, 'OkuReadSettings-v1') or [[None]])[0][0]
    def pick(hwnd, control, index):
        if control in (1103, 1104, 1152) and not u.IsWindowVisible(u.GetDlgItem(hwnd, control)):
            u.SendMessageW(hwnd, 0x0111, 1109, 0)
        item = u.GetDlgItem(hwnd, control)
        u.SendMessageW(item, 0x014e, index, 0)
        u.SendMessageW(hwnd, 0x0111, control | (1 << 16), item)
    def engine_states(hwnd):
        return [bool(u.IsWindowEnabled(u.GetDlgItem(hwnd, 1152 + i))) for i in range(5)]
    def select_engine(hwnd, index):
        u.SendMessageW(u.GetDlgItem(hwnd, 1152 + index), 0x00f5, 0, 0)  # BM_CLICK
    def checked_engine(hwnd):
        return [i for i in range(5) if u.SendMessageW(u.GetDlgItem(hwnd, 1152 + i), 0x00f0, 0, 0)]
    h.inspect('--invoke', '1007')
    hwnd = popup()
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1101), 0x0147, 0, 0) == 6
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1103), 0x0147, 0, 0) == 2
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1110), 0x00f0, 0, 0) == 1
    # Decision 0027: Cover original letters and Auto-hide controls start on.
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1115), 0x00f0, 0, 0) == 1
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1150), 0x00f0, 0, 0) == 1
    assert h.prop(h.root, 'OkuRead.App.CoverLetters') == 1 and h.prop(h.root, 'OkuRead.App.AutoHide') == 1
    assert h.prop(h.root, 'OkuRead.App.PreferredBackend') == 0
    pick(hwnd, 1101, 7)
    h.wait(lambda: h.settings_file.exists() and b'interval_ms=5000' in h.settings_file.read_bytes())
    text = import_text()
    assert len(text) < 256 and not set(text) - set('abcdefghijklmnopqrstuvwxyz-_=0123456789\n')
    assert sorted(line.split('=')[0] for line in text.splitlines()[1:]) == ['appearance', 'auto_hide', 'cover_letters', 'extra_models', 'gpu_ms', 'interval_ms', 'memory_ms', 'ocr_engine']
    assert {'extra_models=1', 'cover_letters=1', 'auto_hide=1', 'ocr_engine=automatic'} <= set(text.splitlines())
    # All choices stay visible. Availability changes enable only compatible engines.
    u.SendMessageW(hwnd, 0x0111, 1109, 0)
    h.wait(lambda: u.IsWindowVisible(u.GetDlgItem(hwnd, 1152)))
    assert [h.text_of(u.GetDlgItem(hwnd, 1152 + i)).split(' (')[0] for i in range(5)] == [
        'Automatic', 'CUDA/TensorRT', 'DirectML', 'Vulkan', 'CPU']
    assert checked_engine(hwnd) == [0]
    avail_msg = h.prop(h.root, 'OkuRead.Test.BackendAvailabilityMessage')
    assert avail_msg > 0x8000
    u.SetPropW(h.root, 'OkuRead.Test.AvailableBackends', 0b10101)
    u.PostMessageW(h.root, avail_msg, 0, 0)
    h.wait(lambda: engine_states(hwnd) == [True, False, True, False, True])
    assert u.IsWindowVisible(u.GetDlgItem(hwnd, 1153))
    # A disabled CUDA control and a forged selection message both leave Automatic checked.
    u.SendMessageW(hwnd, 0x0111, 1153, u.GetDlgItem(hwnd, 1153))
    assert checked_engine(hwnd) == [0] and 'ocr_engine=automatic' in import_text().splitlines()
    assert 'unavailable' in h.text_of(u.GetDlgItem(hwnd, 1153))
    h.tab_to(u.GetDlgItem(hwnd, 1152))
    # Move from Automatic to DirectML and CPU, skipping both disabled radios.
    for current, expected in [(1152, 2), (1154, 4)]:
        assert u.PostMessageW(u.GetDlgItem(hwnd, current), 0x0100, 0x28, 0)
        h.wait(lambda: checked_engine(hwnd) == [expected] and h.focused() == u.GetDlgItem(hwnd, 1152 + expected))
    h.wait(lambda: b'ocr_engine=cpu\n' in h.settings_file.read_bytes() and h.prop(h.root, 'OkuRead.App.PreferredBackend') == 4)
    cpu_hint = h.text_of(u.GetDlgItem(hwnd, 1157))
    assert 'RAM' in cpu_hint and 'disk' in cpu_hint and 'next read' in cpu_hint
    item = u.GetDlgItem(hwnd, 1110)
    u.SendMessageW(item, 0x00f1, 0, 0)
    u.SendMessageW(hwnd, 0x0111, 1110, item)
    h.wait(lambda: b'extra_models=0' in h.settings_file.read_bytes())
    # Explicit off choices are written and must survive a restart.
    for control in (1115, 1150):
        item = u.GetDlgItem(hwnd, control)
        u.SendMessageW(item, 0x00f1, 0, 0)
        u.SendMessageW(hwnd, 0x0111, control, item)
    h.wait(lambda: b'cover_letters=0\n' in h.settings_file.read_bytes() and b'auto_hide=0\n' in h.settings_file.read_bytes())
    assert h.prop(h.root, 'OkuRead.App.CoverLetters') == 0 and h.prop(h.root, 'OkuRead.App.AutoHide') == 0
    u.PostMessageW(h.root, 0x0111, 1008, 0)
    h.app.wait(timeout=9)
    assert h.app.returncode == 0
    h.launch()
    assert h.prop(h.root, 'OkuRead.App.PreferredBackend') == 4
    avail_msg = h.prop(h.root, 'OkuRead.Test.BackendAvailabilityMessage')
    assert avail_msg > 0x8000
    # Simulate a machine where saved CPU is unavailable before opening Settings.
    u.SetPropW(h.root, 'OkuRead.Test.AvailableBackends', 0b00001)
    u.PostMessageW(h.root, avail_msg, 0, 0)
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.AvailableBackends') == 1)
    h.inspect('--invoke', '1007')
    hwnd = popup()
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1101), 0x0147, 0, 0) == 7
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1110), 0x00f0, 0, 0) == 0
    assert 'extra_models=0' in import_text().splitlines()
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1115), 0x00f0, 0, 0) == 0
    assert u.SendMessageW(u.GetDlgItem(hwnd, 1150), 0x00f0, 0, 0) == 0
    assert h.prop(h.root, 'OkuRead.App.CoverLetters') == 0 and h.prop(h.root, 'OkuRead.App.AutoHide') == 0
    assert {'cover_letters=0', 'auto_hide=0', 'ocr_engine=cpu'} <= set(import_text().splitlines())
    # Role, name, help, keyboard path and announcements of the checkbox. It
    # toggles twice (Space, Enter), so the saved off choice is kept, and an
    # unrelated change must not clobber an unavailable saved OCR engine.
    h.inspect('--settings-option', '1150')
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.AutoHide') == 0 and b'auto_hide=0\n' in h.settings_file.read_bytes())
    assert 'ocr_engine=cpu' in import_text().splitlines()
    u.SendMessageW(hwnd, 0x0111, 1109, 0)
    h.wait(lambda: u.IsWindowVisible(u.GetDlgItem(hwnd, 1152)))
    assert engine_states(hwnd) == [True, False, False, False, False] and checked_engine(hwnd) == [0]
    assert 'CPU is not available' in h.text_of(u.GetDlgItem(hwnd, 1157))
    # Async compatibility update restores the saved CPU selection while open.
    u.SetPropW(h.root, 'OkuRead.Test.AvailableBackends', 0b11111)
    u.PostMessageW(h.root, avail_msg, 0, 0)
    h.wait(lambda: all(engine_states(hwnd)) and checked_engine(hwnd) == [4])
    assert 'RAM' in h.text_of(u.GetDlgItem(hwnd, 1157))
    select_engine(hwnd, 2)
    h.wait(lambda: b'ocr_engine=directml\n' in h.settings_file.read_bytes() and h.prop(h.root, 'OkuRead.App.PreferredBackend') == 2)
    select_engine(hwnd, 0)
    h.wait(lambda: b'ocr_engine=automatic\n' in h.settings_file.read_bytes() and h.prop(h.root, 'OkuRead.App.PreferredBackend') == 0)
    u.SetPropW(h.root, 'OkuRead.Test.AvailableBackends', None)
    u.PostMessageW(hwnd, 0x0111, 1105, 0)
    h.wait(lambda: not h.prop(h.root, 'OkuRead.App.SettingsOpen'))
    h.inspect('--toolbar', '0', '1', '1')
    ipc.event('native_settings', passed=True, case=h.case, private_desktop=True, capture_used=False)


def _case_settings_screenshots(h: Harness):
    u = h.user
    off_line = "Off. Screenshots and screen sharing leave out OkuRead's text and controls."
    on_line = "On until OkuRead quits. Screenshots and screen sharing show OkuRead's text and controls."
    def own_windows():
        return [(hwnd, name) for hwnd, _, name in h.windows(h.app.pid) if name.startswith('OkuRead')]
    def policy(expected):
        seen = own_windows()
        kinds = {name for _, name in seen}
        assert 'OkuReadSourceLinesControl-v1' in kinds and 'OkuReadSourceLineDrawing-v1' in kinds and 'OkuReadSourceReadingBlock-v1' in kinds, kinds
        for hwnd, name in seen:
            actual = w.DWORD()
            assert u.GetWindowDisplayAffinity(hwnd, c.byref(actual)) and actual.value == expected, (name, actual.value, expected)
        return len(seen)
    def title(hwnd):
        text = c.create_unicode_buffer(512)
        u.GetWindowTextW(hwnd, text, 512)
        return text.value
    def no_badge():
        assert not u.IsWindowVisible(u.GetDlgItem(h.root, 1012)) and h.text_of(u.GetDlgItem(h.root, 1012)) == ''
        assert 'screenshot' not in title(h.root).lower()
    def popup():
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.SettingsOpen'))
        return (h.windows(h.app.pid, 'OkuReadSettings-v1') or [[None]])[0][0]
    def frame(hwnd):
        rect = w.RECT()
        assert u.GetWindowRect(hwnd, c.byref(rect))
        return rect
    def open_option():
        h.inspect('--invoke', '1007')
        hwnd = popup()
        assert u.IsWindowVisible(u.GetDlgItem(hwnd, 1117)) and u.IsWindowVisible(u.GetDlgItem(hwnd, 1118))
        assert not u.IsWindowVisible(u.GetDlgItem(hwnd, 1006)) and not u.IsWindowVisible(u.GetDlgItem(hwnd, 1152))
        opened, option, hint = frame(hwnd), frame(u.GetDlgItem(hwnd, 1117)), frame(u.GetDlgItem(hwnd, 1118))
        assert opened.left <= option.left and option.right <= opened.right and option.bottom <= hint.top + 2
        return hwnd
    def close_settings(hwnd):
        u.PostMessageW(hwnd, 0x0111, 1105, 0)
        h.wait(lambda: not h.prop(h.root, 'OkuRead.App.SettingsOpen'))
    def checked(hwnd):
        return u.SendMessageW(u.GetDlgItem(hwnd, 1117), 0x00f0, 0, 0) == 1
    def held_read():
        generation = h.prop(h.root, 'OkuReadLines.Generation')
        u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainEntered', None)
        u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainHold', 1)
        h.activate()
        u.PostMessageW(h.root, 0x0111, 1005, 0)
        try:
            h.wait(lambda: h.prop(h.root, 'OkuRead.Test.CaptureDrainEntered'))
            during = policy(0x11)
            flushed = h.prop(h.root, 'OkuRead.Latency.CaptureBarrierFlushes')
        finally:
            u.SetPropW(h.root, 'OkuRead.Test.CaptureDrainHold', None)
        h.wait(lambda: h.prop(h.root, 'OkuReadLines.Generation') > generation and not h.prop(h.root, 'OkuReadLines.Busy') and
               h.prop(h.root, 'OkuRead.Latency.Generation') == h.prop(h.root, 'OkuReadLines.Generation'))
        assert not h.prop(h.root, 'OkuReadLines.RefreshFailed') and h.prop(h.root, 'OkuRead.App.CaptureRetained')
        return during, flushed
    h.read()
    h.ready()
    h.inspect(blob=h.oracle)
    excluded = policy(0x11)
    no_badge()
    assert not h.prop(h.root, 'OkuRead.App.ScreenshotsShared')
    during_off, _ = held_read()
    assert policy(0x11) == during_off
    hwnd = open_option()
    assert not checked(hwnd) and h.text_of(u.GetDlgItem(hwnd, 1118)) == off_line
    assert h.text_of(u.GetDlgItem(hwnd, 1117)) == 'Include OkuRead text in &screenshots'
    h.ui_image(1, 17001)
    h.inspect('--settings-option', '1117')
    assert not checked(hwnd) and not h.prop(h.root, 'OkuRead.App.ScreenshotsShared') and policy(0x11)
    h.inspect('--toggle', '1117')
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.ScreenshotsShared'))
    assert checked(hwnd) and h.text_of(u.GetDlgItem(hwnd, 1118)) == on_line
    assert policy(0) == excluded + 1
    no_badge()
    assert h.text_of(u.GetDlgItem(hwnd, 1106)) == ''
    h.ui_image(1, 17002)
    h.ui_image(0, 17003)
    close_settings(hwnd)
    assert policy(0) == excluded
    no_badge()
    for _ in range(2):
        during_on, flushed = held_read()
        assert during_on == excluded and flushed == 1 and policy(0) == excluded
        no_badge()
    h.inspect(blob=h.oracle)
    doc = h.document()
    actual = w.DWORD()
    assert u.GetWindowDisplayAffinity(doc[0], c.byref(actual)) and actual.value == 0
    assert not u.GetDlgItem(doc[0], 1009) and 'screenshot' not in title(doc[0]).lower()
    h.doc_image(doc, 17004, 'screenshots shared')
    hwnd = open_option()
    assert checked(hwnd) and h.text_of(u.GetDlgItem(hwnd, 1118)) == on_line
    h.inspect('--toggle', '1117')
    h.wait(lambda: not h.prop(h.root, 'OkuRead.App.ScreenshotsShared'))
    assert not checked(hwnd) and h.text_of(u.GetDlgItem(hwnd, 1118)) == off_line
    def document_excluded():
        found = [x for x in h.windows(kind='OkuReadNativeDocument-v1') if u.IsWindowVisible(x[0]) and h.prop(x[0], 'OkuRead.Document.Generation')]
        if not found:
            return False
        val = w.DWORD()
        return u.GetWindowDisplayAffinity(found[0][0], c.byref(val)) and val.value == 0x11
    h.wait(document_excluded)
    assert policy(0x11) == excluded + 1
    h.inspect('--toggle', '1117')
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.ScreenshotsShared'))
    assert policy(0)
    close_settings(hwnd)
    assert 'screenshot' not in (h.settings_file.read_bytes().decode('ascii') if h.settings_file.exists() else '')
    u.PostMessageW(h.root, 0x0111, 1008, 0)
    h.app.wait(timeout=9)
    assert h.app.returncode == 0
    assert 'screenshot' not in (h.settings_file.read_bytes().decode('ascii') if h.settings_file.exists() else '')
    h.launch()
    assert not h.prop(h.root, 'OkuRead.App.ScreenshotsShared')
    no_badge()
    h.read()
    h.ready()
    assert policy(0x11) == excluded
    hwnd = open_option()
    assert not checked(hwnd) and h.text_of(u.GetDlgItem(hwnd, 1118)) == off_line
    assert policy(0x11) == excluded + 1
    close_settings(hwnd)
    ipc.event('native_settings_screenshots', passed=True, windows_checked=excluded, keyboard_space_and_enter=True,
              announced_state_and_line=True, no_badge=True, excluded_at_every_capture=True, document_follows=True,
              off_after_restart=True, stored_in_settings_file=False, private_desktop=True, capture_used=False, recognized_text_saved=False)


def _case_preparation_lifecycle(h: Harness):
    u = h.user
    assert not h.windows(h.app.pid, 'OkuReadPreparation-v1')
    h.read()
    popup = h.wait(lambda: (h.windows(h.app.pid, 'OkuReadPreparation-v1') or [[None]])[0][0])
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.PreparationOpen'))
    assert h.prop(h.root, 'OkuReadLines.Busy') and not h.prop(h.root, 'OkuReadLines.Generation')
    assert h.prop(h.root, 'OkuRead.App.PreparationComponents') == 2
    def box_of(hwnd):
        box = w.RECT()
        assert u.GetWindowRect(hwnd, c.byref(box))
        return box.left, box.top, box.right, box.bottom
    def setup_image(serial):
        if h.images:
            h.ui_image(2, serial)
            h.ui_rects('setup-%d' % serial, h.root, popup)
    body = u.GetDlgItem(popup, 1206)
    count_row, time_row = u.GetDlgItem(body, 1207), u.GetDlgItem(body, 1208)
    h.inspect('--preparation')
    setup_image(3002)
    h.ui_image(0, 3002)
    assert time_row and not u.IsWindowVisible(time_row) and h.text_of(time_row) == '' and h.text_of(count_row) == '0 of 2 steps complete'
    card, count_box, said = box_of(popup), box_of(count_row), h.prop(h.root, 'OkuRead.App.SetupTimeSaid') or 0
    u.SetPropW(h.root, 'OkuRead.Test.SetupSeconds', 65)
    u.SendMessageW(popup, 0x0113, 2, 0)
    assert u.IsWindowVisible(time_row) and h.text_of(time_row) == '1 minute so far'
    assert h.prop(h.root, 'OkuRead.App.SetupTimeSaid') == said + 1
    u.SendMessageW(popup, 0x0113, 2, 0)
    later = h.text_of(time_row)
    assert later.startswith('1 minute ') and later.endswith(' seconds so far') and h.prop(h.root, 'OkuRead.App.SetupTimeSaid') == said + 1
    assert h.text_of(count_row) == '0 of 2 steps complete' and box_of(count_row) == count_box and box_of(popup) == card
    assert box_of(time_row)[1] >= count_box[3] and box_of(time_row)[0] == count_box[0]
    setup_image(3012)
    assert h.status_text().startswith('One-time setup') and 'Ctrl+Alt+O for Cancel' in h.status_text()
    u.SendMessageW(h.root, 0x8000 + 153, 4, 1014)
    tip = next(hwnd for hwnd, _, _ in h.windows(h.app.pid, 'tooltips_class32') if u.IsWindowVisible(hwnd))
    words = c.create_unicode_buffer(128)
    u.SendMessageW(tip, 0x000d, len(words), c.addressof(words))
    assert words.value == 'Minimize controls (Ctrl+Alt+O focuses Cancel)'
    u.SendMessageW(h.root, 0x8000 + 153, 4, 0)
    assert not u.IsWindowEnabled(u.GetDlgItem(h.root, 1005)) and h.focused() == h.root
    u.PostMessageW(h.root, 0x0100, 0x09, 0)
    h.wait(lambda: h.focused() == u.GetDlgItem(h.root, 1013))
    frame = w.RECT()
    assert u.GetWindowRect(popup, c.byref(frame))
    assert u.SetWindowPos(popup, None, frame.left + 8, frame.top + 8, 0, 0, 0x0015)
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.PreparationComponent') == 2)
    moved = w.RECT()
    assert u.GetWindowRect(popup, c.byref(moved))
    assert (moved.left, moved.top) == (frame.left + 8, frame.top + 8)
    h.ready()
    assert not h.prop(h.root, 'OkuReadLines.RefreshFailed')
    assert h.focused() == u.GetDlgItem(h.root, 1013)
    assert h.prop(h.root, 'OkuReadLines.Generation') and h.prop(h.root, 'OkuRead.App.PreparationShows') == 1
    assert not h.prop(h.root, 'OkuRead.App.PreparationOpen') and not h.windows(h.app.pid, 'OkuReadPreparation-v1')
    h.read()
    h.ready()
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == 2 and h.prop(h.root, 'OkuRead.App.PreparationShows') == 1
    assert not h.prop(h.root, 'OkuRead.App.PreparationOpen') and not h.windows(h.app.pid, 'OkuReadPreparation-v1')
    ipc.event('native_preparation_lifecycle', passed=True, case=h.case, generated_only=True, capture_used=False)


def _case_preparation_cancel(h: Harness):
    u = h.user
    assert not h.windows(h.app.pid, 'OkuReadPreparation-v1')
    def notice_title(doc, line):
        t = c.create_unicode_buffer(512)
        u.GetWindowTextW(doc[0], t, 512)
        assert t.value.startswith('OkuRead — Read document — ' + line.split(' · ')[0] + ', no earlier text'), (t.value, line)
    def notice_line():
        doc = h.document(invoke=False)
        assert h.prop(doc[0], 'OkuRead.Document.NoText')
        t = c.create_unicode_buffer(512)
        u.SendMessageW(u.GetDlgItem(doc[0], 1001), 0x000d, 512, c.addressof(t))
        notice_title(doc, t.value)
        return t.value
    h.inspect('--toggle', '1009')
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.ReadStarts') == 1)
    h.wait(lambda: (h.windows(h.app.pid, 'OkuReadPreparation-v1') or [[None]])[0][0])
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.PreparationOpen'))
    assert h.prop(h.root, 'OkuReadLines.Busy') and not h.prop(h.root, 'OkuReadLines.Generation')
    assert h.prop(h.root, 'OkuRead.App.PreparationComponents') == 2
    spoken = h.prop(h.root, 'OkuRead.App.StatusSpoken')
    h.inspect('--preparation', '--invoke', '1203')
    h.ready()
    assert h.prop(h.root, 'OkuReadLines.RefreshFailed') and not h.prop(h.root, 'OkuReadLines.Generation')
    h.wait(lambda: not h.prop(h.root, 'OkuRead.App.AutoRefresh') and not h.prop(h.root, 'OkuRead.App.AutoArmed'))
    expected_text = 'Setup cancelled · Refresh to continue'
    h.ui_image(0, 5051)
    h.ui_status(h.case)
    doc = h.document(invoke=False)
    h.doc_image(doc, 5051, h.case)
    assert h.prop(doc[0], 'OkuRead.Document.NoText')
    assert h.status_text() == expected_text and h.document_body(doc) == expected_text
    notice_title(doc, expected_text)
    assert h.prop(h.root, 'OkuRead.App.StatusSpoken') == spoken + 1
    h.inspect('--document-pid', str(doc[1]), '--notice-text', expected_text)
    time.sleep(3.2)
    assert not h.prop(h.root, 'OkuReadLines.Generation') and not h.windows(h.app.pid, 'OkuReadPreparation-v1')
    assert h.status_text() == expected_text and notice_line() == expected_text
    assert not h.prop(h.root, 'OkuRead.App.PreparationOpen')
    ipc.event('native_preparation_lifecycle', passed=True, case=h.case, generated_only=True, capture_used=False)


def _case_virtual_desktop_manual(h: Harness):
    u = h.user
    h.read()
    h.ready()
    h.document()
    u.SendMessageW(h.root, 0x8000 + 167, 0, 0)
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.DesktopChanging') and not h.prop(h.root, 'OkuReadLines.Generation'))
    assert not u.IsWindowVisible(h.root) and not h.prop(h.root, 'OkuReadLines.Blocks')
    h.wait(lambda: not any(u.IsWindowVisible(x[0]) for x in h.windows(kind='OkuReadNativeDocument-v1')))
    starts = h.prop(h.root, 'OkuRead.App.ReadStarts')
    time.sleep(.3)
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts and not h.prop(h.root, 'OkuReadLines.Generation')
    u.SendMessageW(h.root, 0x8000 + 167, 1, 0)
    time.sleep(.25)
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts and not h.prop(h.root, 'OkuReadLines.Generation')
    assert u.IsWindowVisible(h.root)
    h.read()
    h.ready()
    ipc.event('native_virtual_desktop_lifecycle', passed=True, case=h.case, real_desktop_switches=0, private_desktop=True, capture_used=False)


def _case_reflow_or_theme(h: Harness):
    u = h.user
    work = ['--forced-contrast'] if h.case == 'theme_contrast' else []
    h.inspect('--geometry', *work)
    h.inspect('--toolbar', '0', '1', '1')
    h.inspect('--main-only')
    if h.case == 'reflow_225':
        assert h.prop(h.root, 'OkuReadLines.ControlScalePercent') == 225, 'Toolbar silently reduced the requested text size'
    ipc.event('native_toolbar_scale', case=h.case, control_scale_percent=h.prop(h.root, 'OkuReadLines.ControlScalePercent'))
    variant = int(h.prop(h.root, 'OkuReadLines.ControlScalePercent')) * 10 + (4 if h.case == 'theme_contrast' else 0)
    h.ui_image(0, 40000 + variant)
    h.read()
    h.ready()
    h.inspect(blob=h.oracle)
    h.inspect('--geometry', *work)
    h.ui_menu_image(60000 + variant)
    # Check the full consent dialog in high contrast and at large text sizes.
    # Only dispatch messages to this fixture's own controls. Never approve export.
    assert u.PostMessageW(h.root, 0x0111, 1015, 0)
    dialog = h.wait(lambda: [x[0] for x in h.windows(h.app.pid, '#32770') if u.IsWindowVisible(x[0])])[0]
    cancel = u.GetDlgItem(dialog, 2)
    h.wait(lambda: h.focused() == cancel)
    frame = w.RECT()
    assert u.GetWindowRect(dialog, c.byref(frame))
    bottom = frame.top
    for control in (1303, 1304, 1301, 1302, 2):
        item = u.GetDlgItem(dialog, control)
        bounds = w.RECT()
        assert u.IsWindowVisible(item) and u.GetWindowRect(item, c.byref(bounds))
        assert frame.left <= bounds.left < bounds.right <= frame.right
        assert bottom <= bounds.top < bounds.bottom <= frame.bottom
        bottom = bounds.bottom
    assert u.PostMessageW(cancel, 0x0100, 0x1b, 0)
    h.wait(lambda: not u.IsWindow(dialog) and h.prop(h.root, 'OkuRead.App.ReportChoice') == 3)
    h.inspect('--invoke', '1007')
    h.wait(lambda: h.prop(h.root, 'OkuRead.App.SettingsOpen'))
    collapsed = 10000 + variant
    h.ui_image(1, collapsed)
    def keyboard_expand(button, first_row):
        h.tab_to(button)
        assert u.PostMessageW(button, 0x0100, 13, 0)
        h.wait(lambda: u.IsWindowVisible(first_row))
        assert h.focused() == button
    flyout = h.windows(h.app.pid, 'OkuReadSettings-v1')[0][0]
    keys = u.GetDlgItem(flyout, 1113)
    keyboard_expand(keys, u.GetDlgItem(flyout, 1120))
    def keys_in_view(control=keys):
        area, button = w.RECT(), w.RECT()
        assert u.GetWindowRect(flyout, c.byref(area)) and u.GetWindowRect(control, c.byref(button))
        return area.top <= button.top < button.bottom <= area.bottom and area.left <= button.left < button.right <= area.right
    h.wait(keys_in_view)
    h.inspect('--settings-shortcuts')
    h.ui_image(1, collapsed + 10000)
    for control in range(1140, 1145):
        item = u.GetDlgItem(flyout, control)
        h.tab_to(item)
        h.wait(lambda: keys_in_view(item))
    h.tab_to(keys)
    h.wait(keys_in_view)
    if u.GetWindowLongW(flyout, -16) & 0x00200000:
        at = u.GetScrollPos(flyout, 1)
        u.SendMessageW(keys, 0x0100, 0x22, 0)
        assert u.GetScrollPos(flyout, 1) > at and h.focused() == keys
        u.SendMessageW(keys, 0x0100, 0x23, 0)
        area, last = w.RECT(), w.RECT()
        assert u.GetWindowRect(flyout, c.byref(area)) and u.GetWindowRect(u.GetDlgItem(flyout, 1133), c.byref(last))
        assert area.top <= last.top < last.bottom <= area.bottom and h.focused() == keys
        h.ui_image(1, collapsed + 20000)
    assert h.focused() == keys and u.PostMessageW(keys, 0x0100, 13, 0)
    h.wait(lambda: not u.IsWindowVisible(u.GetDlgItem(flyout, 1120)))
    assert h.focused() == keys
    large_text = h.case == 'reflow_225'
    if large_text:
        popup = h.windows(h.app.pid, 'OkuReadSettings-v1')[0][0]
        keyboard_expand(u.GetDlgItem(popup, 1109), u.GetDlgItem(popup, 1006))
    h.inspect('--settings', *work)
    h.ui_image(0, variant)
    h.ui_image(1, variant)
    h.ui_cues(h.root)
    h.ui_image(0, 80000 + variant)
    if large_text:
        def rect(hwnd):
            box = w.RECT()
            assert u.GetWindowRect(hwnd, c.byref(box))
            return box
        def revealed(disclosure, row):
            def placed():
                area, button, content = rect(popup), rect(disclosure), rect(row)
                return (area.top <= button.top < button.bottom <= content.top < area.bottom and
                        (content.bottom <= area.bottom or button.top == area.top))
            h.wait(placed)
            assert h.focused() == disclosure
        revealed(u.GetDlgItem(popup, 1109), u.GetDlgItem(popup, 1006))
        help_row = None
        @h.callback
        def find_help(hwnd, _):
            nonlocal help_row
            name = c.create_unicode_buffer(256)
            u.SendMessageW(hwnd, 0x000d, len(name), c.addressof(name))
            if name.value.startswith('Timers start after the last read.'):
                help_row = hwnd
            return True
        u.EnumChildWindows(popup, find_help, 0)
        assert help_row
        keyboard_expand(u.GetDlgItem(popup, 1107), help_row)
        revealed(u.GetDlgItem(popup, 1107), help_row)
    ipc.event('native_toolbar_view', passed=True, case=h.case, private_desktop=True, capture_used=False)


def _case_update_offer(h: Harness):
    """Use a synthetic offer. A private desktop can never invoke WinGet."""
    u = h.user
    button = u.GetDlgItem(h.root, 1016)
    assert button and not u.IsWindowVisible(button)
    starts = h.prop(h.root, 'OkuRead.App.ReadStarts')

    def question():
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.UpdateOpen'))
        dialog = h.wait(lambda: [win for win, *_ in h.windows(h.app.pid, '#32770') if u.IsWindowVisible(win)])[0]
        no = u.GetDlgItem(dialog, 2)
        h.wait(lambda: h.focused() == no)
        assert 'No' in h.text_of(no)
        assert 'Yes' in h.text_of(u.GetDlgItem(dialog, 1301))
        assert not u.GetDlgItem(dialog, 1302)
        assert '1.2.345' in h.text_of(u.GetDlgItem(dialog, 1303))
        assert 'SmartScreen' in h.text_of(u.GetDlgItem(dialog, 1304))
        policy = w.DWORD()
        assert u.GetWindowDisplayAffinity(dialog, c.byref(policy)) and policy.value == 0x11
        return dialog, no

    assert u.PostMessageW(h.root, 0x8000 + 203, 0, 0)
    dialog, no = question()
    assert u.IsWindowVisible(button) and '1.2.345' in h.text_of(button)
    assert u.PostMessageW(h.root, 0x0111, 1005, 0)
    assert u.PostMessageW(no, 0x0100, 0x0d, 0)
    h.wait(lambda: not u.IsWindow(dialog) and h.focused() == button)
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts
    assert u.IsWindowVisible(button) and u.IsWindowEnabled(button)
    # Another notification in this launch must not repeat the question.
    u.SendMessageW(h.root, 0x8000 + 203, 0, 0)
    assert not h.prop(h.root, 'OkuRead.App.UpdateOpen')
    assert u.PostMessageW(button, 0x0100, 0x0d, 0)
    dialog, no = question()
    assert u.PostMessageW(dialog, 0x0111, 1301, 0)
    h.wait(lambda: not u.IsWindow(dialog) and 'Nothing installed' in h.status_text())
    assert u.IsWindowVisible(button) and u.IsWindowEnabled(button)
    h.read()
    h.ready()
    ipc.event('native_update_offer', passed=True, case=h.case, private_desktop=True,
              capture_used=False, winget_started=False)


def _case_report_issue(h: Harness):
    """Report an issue on the private desktop: the question only. The private
    app never captures, copies or opens a browser (decision 0027)."""
    u = h.user
    h.read()
    h.ready()
    starts = h.prop(h.root, 'OkuRead.App.ReadStarts')
    strip_policy = w.DWORD()
    assert u.GetWindowDisplayAffinity(h.root, c.byref(strip_policy))

    def question():
        asked = h.prop(h.root, 'OkuRead.App.ReportAsked')
        assert u.PostMessageW(h.root, 0x0111, 1015, 0)
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.ReportAsked') > asked)
        dialog = h.wait(lambda: [x[0] for x in h.windows(h.app.pid, '#32770') if u.IsWindowVisible(x[0])])[0]
        policy = w.DWORD()
        assert u.GetWindowDisplayAffinity(dialog, c.byref(policy)) and policy.value == 0x11
        cancel = u.GetDlgItem(dialog, 2)
        h.wait(lambda: h.focused() == cancel)
        assert h.prop(h.root, 'OkuRead.App.ReportOpen')
        assert h.text_of(u.GetDlgItem(dialog, 1301)) == 'Open GitHub with &screenshots copied'
        assert h.text_of(u.GetDlgItem(dialog, 1302)) == 'Open &without screenshots'
        assert h.text_of(cancel) == 'Cancel'
        assert not u.IsWindowEnabled(h.root)
        return dialog, cancel

    def answered(dialog, choice):
        h.wait(lambda: not u.IsWindow(dialog) and not h.prop(h.root, 'OkuRead.App.ReportOpen'))
        h.wait(lambda: h.prop(h.root, 'OkuRead.App.ReportChoice') == choice)
        assert u.IsWindowEnabled(h.root)

    # Escape cancels, and no read starts while the question is open.
    dialog, cancel = question()
    u.PostMessageW(h.root, 0x0111, 1005, 0)
    time.sleep(.2)
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts and u.IsWindow(dialog)
    assert u.PostMessageW(cancel, 0x0100, 0x1b, 0)
    answered(dialog, 3)
    assert 'cancelled' in h.status_text()
    # Enter chooses the default, Cancel.
    dialog, cancel = question()
    assert u.PostMessageW(cancel, 0x0100, 0x0d, 0)
    answered(dialog, 3)
    # Without screenshots: refused in a test run, nothing opened.
    dialog, _ = question()
    assert u.PostMessageW(dialog, 0x0111, 1302, 0)
    answered(dialog, 2)
    assert 'test run' in h.status_text()
    # With screenshots: exclusion is verified and restored, never captured.
    dialog, _ = question()
    assert u.PostMessageW(dialog, 0x0111, 1301, 0)
    answered(dialog, 1)
    assert h.prop(h.root, 'OkuRead.App.ReportExcluded') == 1 and not h.prop(h.root, 'OkuRead.App.ReportCaptures')
    assert 'test run' in h.status_text()
    restored = w.DWORD()
    assert u.GetWindowDisplayAffinity(h.root, c.byref(restored)) and restored.value == strip_policy.value
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts
    # Changing desktops revokes an unanswered prompt, even in the modal loop.
    dialog, _ = question()
    u.SendMessageW(h.root, 0x8000 + 167, 0, 0)
    h.wait(lambda: not u.IsWindow(dialog) and not h.prop(h.root, 'OkuRead.App.ReportOpen'))
    assert not h.prop(h.root, 'OkuRead.App.ReportCaptures') and not u.IsWindowVisible(h.root)
    u.SendMessageW(h.root, 0x8000 + 167, 1, 0)
    h.wait(lambda: u.IsWindowVisible(h.root))
    # An unavailable display-affinity service must leave empty controls
    # usable on desktop arrival. Refresh retries without starting capture.
    assert u.SetPropW(h.root, 'OkuRead.Test.RefuseExclusion', 1)
    u.SendMessageW(h.root, 0x8000 + 167, 0, 0)
    u.SendMessageW(h.root, 0x8000 + 167, 1, 0)
    h.wait(lambda: 'Reading is off' in h.status_text())
    assert h.prop(h.root, 'OkuRead.App.CaptureBlocked') and h.prop(h.root, 'OkuRead.App.ExclusionError') == 50
    assert u.IsWindowVisible(h.root)
    u.SendMessageW(h.root, 0x0111, 1005, 0)
    assert h.prop(h.root, 'OkuRead.App.ReadStarts') == starts and 'Reading is off' in h.status_text()
    u.SetPropW(h.root, 'OkuRead.Test.RefuseExclusion', 0)
    # Reads work again once the question is gone.
    h.read()
    h.ready()
    assert not h.prop(h.root, 'OkuRead.App.CaptureBlocked') and not h.prop(h.root, 'OkuRead.App.ExclusionError')
    # A late result must expose the arrow without interrupting this snapshot.
    assert u.PostMessageW(h.root, 0x8000 + 203, 0, 0)
    h.wait(lambda: u.IsWindowVisible(u.GetDlgItem(h.root, 1016)))
    assert not h.prop(h.root, 'OkuRead.App.UpdateOpen') and h.prop(h.root, 'OkuReadLines.Generation')
    ipc.event('native_report_issue', passed=True, case=h.case, private_desktop=True, capture_used=False,
              clipboard_used=False, browser_opened=False)


CASES = {
    'snapshot': _case_snapshot,
    'document': _case_document,
    'close_paths': _case_close_paths,
    'hotkey_toggle': _case_hotkey_toggle,
    'refresh_timeout': _case_refresh_timeout,
    'pause_ready': _case_pause_ready,
    'auto_retained': _case_auto_retained,
    'auto_stops': _case_auto_stops,
    'settings_persist': _case_settings_persist,
    'settings_shortcuts': _case_settings_shortcuts,
    'settings_screenshots': _case_settings_screenshots,
    'preparation_lifecycle': _case_preparation_lifecycle,
    'preparation_cancel': _case_preparation_cancel,
    'virtual_desktop_manual': _case_virtual_desktop_manual,
    'theme_contrast': _case_reflow_or_theme,
    'reflow_225': _case_reflow_or_theme,
    'report_issue': _case_report_issue,
    'update_offer': _case_update_offer,
}


def run(directory: Path, case: str) -> int:
    if not ipc.private_desktop():
        return 77
    h = Harness(directory, case)
    try:
        h.source = h.user.CreateWindowExW(0, 'STATIC', '', 0, 0, 0, 1, 1, None, None, None, None)
        assert h.source
        fixture = ('retained' if case == 'auto_retained'
                   else 'preparation_stall' if case == 'preparation_cancel'
                   else 'preparation' if case.startswith('preparation_')
                   else 'protocol')
        h.oracle = h.expected(fixture) if fixture in ('protocol', 'retained') else None
        h.command = [str(directory / 'oku_read.exe'), '--private-app', '--private-worker', fixture]
        if case in ('reflow_225', 'update_offer'):
            h.command += ['--control-scale', '225']
        if case in ('theme_contrast', 'update_offer'):
            h.command += ['--private-high-contrast']
        if case == 'preparation_cancel':
            h.command += ['--private-auto-interval-ms', '1500']
        if case == 'auto_stops':
            h.command += ['--private-auto-interval-ms', '120']
        if case in ('settings_persist', 'settings_screenshots', 'settings_shortcuts', 'auto_retained'):
            h.settings_file = Path(tempfile.mkdtemp(prefix='okuread-ui-', dir=str(directory))) / 'settings.txt'
            if case == 'auto_retained':
                h.settings_file.write_bytes(b'okuread-ui-settings-v1\ninterval_ms=0\nappearance=dark\ngpu_ms=60000\nmemory_ms=900000\n')
            if case == 'settings_persist':
                h.settings_file.write_bytes(b'corrupt settings')
            h.command += ['--private-settings-file', str(h.settings_file)]
        if h.images:
            h.command += ['--private-image-directory', h.images]
        h.phase = 1
        h.launch()
        assert h.user.IsWindowVisible(h.root) and not h.prop(h.root, 'OkuRead.App.ReadStarts')
        assert not h.prop(h.root, 'OkuRead.App.WorkerPid')
        h.inspect('--main-only')
        time.sleep(.12)
        assert not h.prop(h.root, 'OkuRead.App.ReadStarts')
        h.phase = 2
        CASES[case](h)
        h.phase = 5
        h.user.PostMessageW(h.root, 0x0111, 1008, 0)
        h.app.wait(timeout=9)
        assert h.app.returncode == 0
        stdout, stderr = h.app.communicate(timeout=1)
        assert not stdout and not stderr
        ipc.event('native_runtime_case', passed=True, case=case, checks=h.checks, generated_only=True,
                  capture_used=False, private_desktop=True, images_saved=False, recognized_text_saved=False,
                  product_logs_written=False, elapsed_ms=round((time.monotonic() - h.began) * 1000, 3))
        return 0
    except (AssertionError, OSError, ValueError, sp.TimeoutExpired, queue.Empty):
        trace = sys.exc_info()[2]
        failure_lines = []
        while trace:
            if Path(trace.tb_frame.f_code.co_filename).resolve() == Path(__file__).resolve():
                failure_lines.append(trace.tb_lineno)
            trace = trace.tb_next
        ipc.event('native_runtime_case', passed=False, case=case, phase=h.phase, checks=h.checks,
                  failure_lines=failure_lines, close_method=h.close_method,
                  app_exit=h.app.poll() if h.app else None, probe_exit=h.probe.poll() if h.probe else None,
                  generation=h.prop(h.root, 'OkuReadLines.Generation') if h.app and h.root else 0,
                  busy=h.prop(h.root, 'OkuReadLines.Busy') if h.app and h.root else 0,
                  read_starts=h.prop(h.root, 'OkuRead.App.ReadStarts') if h.app and h.root else 0,
                  refresh_failed=h.prop(h.root, 'OkuReadLines.RefreshFailed') if h.app and h.root else 0,
                  auto_enabled=h.prop(h.root, 'OkuRead.App.AutoRefresh') if h.app and h.root else 0,
                  auto_armed=h.prop(h.root, 'OkuRead.App.AutoArmed') if h.app and h.root else 0,
                  auto_paused=h.prop(h.root, 'OkuRead.App.AutoPaused') if h.app and h.root else 0,
                  paused=h.prop(h.root, 'OkuRead.App.Paused') if h.app and h.root else 0,
                  settings_open=h.prop(h.root, 'OkuRead.App.SettingsOpen') if h.app and h.root else 0,
                  start_with_windows=h.prop(h.root, 'OkuRead.App.StartWithWindows') if h.app and h.root else 0,
                  settings_activation=h.prop(h.root, 'OkuRead.Test.SettingsActivation') if h.app and h.root else 0,
                  broker_stage={k: h.prop(h.root, 'OkuRead.Latency.' + k) for k in ('PreflightUs', 'ReadQueueUs', 'DocumentHideUs', 'CaptureBarrierCalls', 'CaptureBarrierUs', 'CaptureBarrierPassed', 'CaptureBarrierFlushes', 'CaptureExposureSource', 'BeforeReadUs', 'WorkerStartUs')} if h.app and h.root else {},
                  worker_pid=h.prop(h.root, 'OkuRead.App.WorkerPid') if h.app and h.root else 0,
                  win32_error=c.get_last_error(), generated_only=True, capture_used=False, recognized_text_saved=False)
        return 1
    finally:
        ipc.stop(h.holder)
        ipc.stop(h.probe)
        ipc.stop(h.app)
        h.job.close()
        if h.source:
            h.user.DestroyWindow(h.source)


if __name__ == '__main__':
    relaunch_code = ipc.ensure_assigned_desktop([sys.executable, '-B', *sys.argv])
    if relaunch_code is not None:
        raise SystemExit(relaunch_code)
    p = argparse.ArgumentParser()
    p.add_argument('--directory', type=Path, required=True)
    p.add_argument('--case', required=True, choices=tuple(CASES))
    a = p.parse_args()
    raise SystemExit(run(a.directory, a.case))
