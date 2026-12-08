"""Numeric-only sampling of a known own test HWND. No UIA, capture or input."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--hwnd", type=int, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    private = Path("Z:/Projects/OkuRead/local-work-data")
    binary = args.binary.resolve()
    output = args.output.resolve()
    if not binary.is_relative_to(private / "build") or binary.name != "oku_read_reading_overlay.exe" or not output.is_relative_to(private / "evidence"):
        raise RuntimeError("Only the private reading-test binary and evidence paths are allowed")
    if output.exists():
        raise RuntimeError("Retain existing evidence unchanged")
    kernel, user = c.WinDLL("kernel32", use_last_error=True), c.WinDLL("user32", use_last_error=True)
    kernel.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
    kernel.OpenProcess.restype = w.HANDLE
    kernel.QueryFullProcessImageNameW.argtypes = [w.HANDLE, w.DWORD, w.LPWSTR, c.POINTER(w.DWORD)]
    kernel.CloseHandle.argtypes = [w.HANDLE]
    user.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
    user.GetPropW.argtypes, user.GetPropW.restype = [w.HWND, w.LPCWSTR], w.HANDLE
    user.GetWindowRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
    process = kernel.OpenProcess(0x1000, False, args.pid)
    if not process:
        raise c.WinError(c.get_last_error())
    try:
        path, size = c.create_unicode_buffer(32768), w.DWORD(32768)
        if not kernel.QueryFullProcessImageNameW(process, 0, path, c.byref(size)) or Path(path.value).resolve() != binary:
            raise RuntimeError("The target PID is not the expected own test binary")
        samples = []
        for index in range(6):
            owner = w.DWORD()
            user.GetWindowThreadProcessId(args.hwnd, c.byref(owner))
            if owner.value != args.pid:
                raise RuntimeError("The known test window disappeared or changed owner")
            get = lambda name: int(user.GetPropW(args.hwnd, "OkuReadSingle." + name) or 0)
            rect = w.RECT()
            if not user.GetWindowRect(args.hwnd, c.byref(rect)):
                raise c.WinError(c.get_last_error())
            samples.append({"sample": index, "monotonic_ns": time.monotonic_ns(),
                            **{key: get(key) for key in ("Transparent", "ClearPixels", "HitPixels", "OpaqueTextPixels", "Presents", "PresentFailures", "PresentUs")},
                            "surface_bytes": (rect.right - rect.left) * (rect.bottom - rect.top) * 4})
            if index < 5:
                time.sleep(0.2)
        result = {"schema": 1, "pid": args.pid, "samples": samples, "physical_input_sent": False,
                  "images_saved": False, "text_read": False, "owner_may_interact_during_sampling": True}
        output.write_text(json.dumps(result, indent=2), encoding="utf-8")
        print(json.dumps({"samples": len(samples), "presents_delta": samples[-1]["Presents"] - samples[0]["Presents"],
                          "last_present_us": samples[-1]["PresentUs"], "surface_bytes": samples[-1]["surface_bytes"],
                          "present_failures": samples[-1]["PresentFailures"]}))
    finally:
        kernel.CloseHandle(process)


if __name__ == "__main__":
    main()
