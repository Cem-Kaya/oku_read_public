"""Shared worker/app IPC and private-desktop job helpers for qualification scripts."""
from __future__ import annotations
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import struct
import subprocess as sp

MAGIC = 0x3350524F
LIMIT = 4 * 1024 * 1024
ROOT = Path(os.environ.get("OKUREAD_WORK_DIR") or (Path(__file__).resolve().parents[3] / ".work"))
NO_WINDOW = 0x08000000


class Rejected(Exception):
    pass


def event(name, **fields):
    print(json.dumps({"event": name, **fields}), flush=True)


def private_desktop():
    user = c.WinDLL("user32", use_last_error=True)
    user.GetThreadDesktop.argtypes, user.GetThreadDesktop.restype = [w.DWORD], w.HANDLE
    user.GetUserObjectInformationW.argtypes = [w.HANDLE, c.c_int, c.c_void_p, w.DWORD, c.POINTER(w.DWORD)]
    kernel = c.WinDLL("kernel32", use_last_error=True)
    desktop = user.GetThreadDesktop(kernel.GetCurrentThreadId())
    name, size, receives = c.create_unicode_buffer(256), w.DWORD(), w.BOOL(True)
    return bool(user.GetUserObjectInformationW(desktop, 2, name, c.sizeof(name), c.byref(size))
                and name.value.startswith("OkuReadTest-")
                and user.GetUserObjectInformationW(desktop, 6, c.byref(receives), c.sizeof(receives), c.byref(size))
                and not receives.value)


class Job:
    def __init__(self):
        class Basic(c.Structure):
            _fields_ = [("process_time", c.c_int64), ("job_time", c.c_int64), ("flags", w.DWORD),
                        ("min_working", c.c_size_t), ("max_working", c.c_size_t), ("active", w.DWORD),
                        ("affinity", c.c_size_t), ("priority", w.DWORD), ("scheduling", w.DWORD)]
        class Extended(c.Structure):
            _fields_ = [("basic", Basic), ("io", c.c_uint64 * 6), ("process_limit", c.c_size_t),
                        ("job_limit", c.c_size_t), ("process_peak", c.c_size_t), ("job_peak", c.c_size_t)]
        self.kernel = c.WinDLL("kernel32", use_last_error=True)
        self.kernel.CreateJobObjectW.argtypes, self.kernel.CreateJobObjectW.restype = [c.c_void_p, w.LPCWSTR], w.HANDLE
        self.kernel.SetInformationJobObject.argtypes = [w.HANDLE, c.c_int, c.c_void_p, w.DWORD]
        self.kernel.AssignProcessToJobObject.argtypes = [w.HANDLE, w.HANDLE]
        self.kernel.CloseHandle.argtypes = [w.HANDLE]
        self.handle = self.kernel.CreateJobObjectW(None, None)
        limits = Extended()
        limits.basic.flags = 0x2000  # KILL_ON_JOB_CLOSE, independent of any UI loop.
        if not self.handle or not self.kernel.SetInformationJobObject(self.handle, 9, c.byref(limits), c.sizeof(limits)):
            self.close()
            raise Rejected()

    def start(self, command, **kwargs):
        kwargs.setdefault("stderr", sp.DEVNULL)
        process = sp.Popen(command, creationflags=NO_WINDOW, **kwargs)
        if not self.kernel.AssignProcessToJobObject(self.handle, int(process._handle)):
            process.kill()
            process.wait(timeout=3)
            raise Rejected()
        return process

    def close(self):
        if getattr(self, "handle", None):
            self.kernel.CloseHandle(self.handle)
            self.handle = None


def packet(kind, payload):
    return struct.pack("<III", MAGIC, len(payload), kind) + payload


def read_packets(pipe, messages):
    def exact(size):
        result = bytearray()
        while len(result) < size:
            chunk = pipe.read(size - len(result))
            if not chunk:
                raise Rejected()
            result.extend(chunk)
        return bytes(result)
    try:
        for _ in range(2048):
            magic, size, kind = struct.unpack("<III", exact(12))
            if magic != MAGIC or size > LIMIT or kind not in (101, 102, 103, 104, 105, 106):
                raise Rejected()
            messages.put((kind, exact(size)))
        messages.put(None)
    except (OSError, Rejected):
        messages.put(None)


def stop(process):
    if process and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except sp.TimeoutExpired:
            process.kill()
            process.wait(timeout=3)
