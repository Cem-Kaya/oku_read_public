"""Private-desktop Refresh/replacement/lifetime test, generated data only."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import io
import queue
import struct
import subprocess as sp
import threading
import time
from pathlib import Path
import ocr_test as ipc
import refresh_broker as refresh


def batch(first='Alpha', second='Bravo', shift=0):
    result = bytearray(struct.pack('<II', 0x33534C4F, 2))
    for index, text in enumerate((first, second)):
        raw = text.encode('utf-16-le')
        line = struct.pack('<IiiiiIiiiiI', 0x31534C4F, 0, 0, 1200, 900, 1,
                           420+shift, 360+index*110, 100, 32, len(raw)//2) + raw
        result += struct.pack('<I', len(line)) + line + struct.pack('<III', 1, 0, 0xffffff)
    return bytes(result)


def run(binary, large=False, close_busy=False, publication_failure=False):
    if not ipc.private_desktop():
        return 77
    user=c.WinDLL('user32',use_last_error=True)
    user.GetPropW.argtypes,user.GetPropW.restype=[w.HWND,w.LPCWSTR],c.c_void_p
    user.GetDlgItem.argtypes,user.GetDlgItem.restype=[w.HWND,c.c_int],w.HWND
    user.GetWindowDisplayAffinity.argtypes=[w.HWND,c.POINTER(w.DWORD)]
    user.GetWindowRect.argtypes=[w.HWND,c.c_void_p]
    user.SendMessageW.argtypes,user.SendMessageW.restype=[w.HWND,w.UINT,w.WPARAM,w.LPARAM],c.c_ssize_t
    user.PostMessageW.argtypes=[w.HWND,w.UINT,w.WPARAM,w.LPARAM]
    user.IsWindowVisible.argtypes=[w.HWND]
    user.GetWindowTextW.argtypes=[w.HWND,w.LPWSTR,c.c_int]
    user.CreateWindowExW.argtypes=[w.DWORD,w.LPCWSTR,w.LPCWSTR,w.DWORD,c.c_int,c.c_int,c.c_int,c.c_int,
                                 w.HWND,w.HMENU,w.HINSTANCE,c.c_void_p]
    user.CreateWindowExW.restype=w.HWND
    user.DestroyWindow.argtypes=[w.HWND]
    messages=queue.Queue(maxsize=8)
    job,window=ipc.Job(),None
    source=expired_source=None
    checks=0
    try:
        command=[str(binary),'--private-fixture','--source-lines-stdin','--reading-blocks','--text-only','--refresh-session']
        if large:
            command+=['--control-scale','225']
        if publication_failure:
            command+=['--private-fail-replacement']
        window=job.start(command,stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
        failures=ipc.NumericFailures(window.stderr)
        threading.Thread(target=refresh.read_events,args=(window.stdout,messages),daemon=True).start()
        token=struct.pack('<QQ',1,1)
        current=batch()
        window.stdin.write(refresh.update(1,token,current,2,0));window.stdin.flush()
        refresh.await_event(messages,window,103,token)
        def prop(root,name):
            return user.GetPropW(root,name) or 0
        def inventory():
            callback=c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
            user.EnumWindows.argtypes=[callback,w.LPARAM]
            user.GetWindowThreadProcessId.argtypes=[w.HWND,c.POINTER(w.DWORD)]
            user.GetClassNameW.argtypes=[w.HWND,w.LPWSTR,c.c_int]
            roots=[]
            @callback
            def visit(hwnd,_):
                pid=w.DWORD();user.GetWindowThreadProcessId(hwnd,c.byref(pid))
                if pid.value==window.pid and user.IsWindowVisible(hwnd):
                    name=c.create_unicode_buffer(128);user.GetClassNameW(hwnd,name,128)
                    roots.append((hwnd,name.value))
                return True
            user.EnumWindows(visit,0)
            return roots
        roots=inventory()
        controls=[hwnd for hwnd,name in roots if name=='OkuReadSourceLinesControl-v1']
        assert len(controls)==1
        root=controls[0]
        button=user.GetDlgItem(root,1005)
        assert button and prop(root,'OkuReadLines.Generation')==1
        source=user.CreateWindowExW(0,'STATIC','',0,0,0,1,1,None,None,None,None)
        expired_source=user.CreateWindowExW(0,'STATIC','',0,0,0,1,1,None,None,None,None)
        assert source and expired_source
        user.DestroyWindow(expired_source)
        # Privacy handoff is independently observable without a screen capture.
        command,payload=refresh.screen_request(binary.parent,window.pid,source,token)
        assert command[-2:]==['--parent-pid',str(window.pid)]
        assert struct.unpack('<QI',payload[16:])==(source,0)
        for invalid in (0,root,expired_source):
            try:
                refresh.screen_request(binary.parent,window.pid,invalid,token)
            except ValueError:
                pass
            else:
                raise AssertionError('Invalid privacy source accepted')
        # Do not accept the former zero-payload request or unbounded metadata.
        good=refresh.HEADER.pack(refresh.MAGIC,101,8,0,1,2)+struct.pack('<Q',source)
        events=queue.Queue(maxsize=8)
        refresh.read_events(io.BytesIO(good),events)
        assert events.get_nowait()==(101,struct.pack('<QQ',1,2),source) and events.get_nowait() is None
        for data in (refresh.HEADER.pack(refresh.MAGIC,101,0,0,1,2),
                     refresh.HEADER.pack(refresh.MAGIC,101,9,0,1,2),
                     refresh.HEADER.pack(refresh.MAGIC,103,8,0,1,2),
                     refresh.HEADER.pack(refresh.MAGIC,101,8,0,1,2)+bytes(8),good[:-1]):
            events=queue.Queue(maxsize=8);refresh.read_events(io.BytesIO(data),events)
            assert events.get_nowait() is None and events.empty()
        # Missing, own-process and destroyed source windows refuse before a
        # request, retain the snapshot and leave its generation unchanged.
        for invalid in (0,root,expired_source):
            user.SendMessageW(root,0x0006,1,0)
            user.SendMessageW(root,0x0006,1,invalid)
            user.SendMessageW(root,0x0111,1005,0)
            assert not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.Generation')==1
            assert prop(root,'OkuReadLines.RefreshFailed')==1 and messages.empty()
        checks+=1
        def inspect(blob):
            inspector=job.start([str(binary),'--inspect-pid',str(window.pid),'--source-lines-stdin',
                                 '--reading-blocks','--text-only'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
            out,err=inspector.communicate(blob,timeout=20)
            assert inspector.returncode==0
            events=[json.loads(line) for line in out.splitlines()]
            assert any(row.get('event')=='source_lines_contract' and row.get('passed') for row in events)
            assert not err
        inspect(current);checks+=1
        toggle=user.GetDlgItem(root,1003)
        user.SendMessageW(toggle,0x00f5,0,0)  # BM_CLICK on our private checkbox only.
        assert prop(root,'OkuReadLines.ReadingTargets')==1
        def request(number):
            user.PostMessageW(root,0x0006,1,source)
            user.PostMessageW(root,0x0111,1005,0)
            ticket=struct.pack('<QQ',1,number)
            assert messages.get(timeout=8)==(101,ticket,source)
            affinity=w.DWORD()
            assert user.GetWindowDisplayAffinity(root,c.byref(affinity)) and affinity.value==0x11
            assert prop(root,'OkuReadLines.Busy')==1 and not prop(root,'OkuReadLines.Ready')
            own=[name for _,name in inventory() if name.startswith('OkuRead')]
            assert own==['OkuReadSourceLinesControl-v1']
            return ticket
        token=request(2);checks+=1
        if close_busy:
            user.PostMessageW(root,0x0010,0,0)
            window.wait(timeout=3)
            assert window.returncode==0
            ipc.event('native_refresh_close_busy',passed=True,checks=checks,generated_only=True,
                      capture_used=False,owner_windows_created=False)
            return 0
        replacement=batch('Fresh','Snapshot',160)
        window.stdin.write(refresh.update(1,token,replacement,2,0));window.stdin.flush()
        refresh.await_event(messages,window,104,token)
        accepted=1 if publication_failure else 2
        current=current if publication_failure else replacement
        assert prop(root,'OkuReadLines.Generation')==accepted and prop(root,'OkuReadLines.ReadingTargets')==1
        assert user.GetWindowDisplayAffinity(root,c.byref(affinity:=w.DWORD())) and affinity.value==0
        inspect(current);checks+=1
        token=request(3)
        window.stdin.write(refresh.update(2,token));window.stdin.flush()
        refresh.await_event(messages,window,104,token)
        assert prop(root,'OkuReadLines.Generation')==accepted and prop(root,'OkuReadLines.RefreshFailed')==1
        status=c.create_unicode_buffer(512);user.GetWindowTextW(user.GetDlgItem(root,1004),status,512)
        assert 'previous snapshot is still available' in status.value
        inspect(current);checks+=1
        # Old results cannot replace the retained generation, even with valid text.
        window.stdin.write(refresh.update(1,struct.pack('<QQ',1,2),batch('Stale','Rejected'),2,0));window.stdin.flush()
        time.sleep(.1)
        assert prop(root,'OkuReadLines.Generation')==accepted
        inspect(current);checks+=1
        token=request(4)
        window.stdin.write(refresh.update(1,token,b'',0,0));window.stdin.flush()
        refresh.await_event(messages,window,104,token)
        assert prop(root,'OkuReadLines.Count')==prop(root,'OkuReadLines.Blocks')==0
        assert prop(root,'OkuReadLines.Generation')==0
        assert [name for _,name in inventory() if name.startswith('OkuRead')]==['OkuReadSourceLinesControl-v1']
        checks+=1
        for number in range(5,13):
            token=request(number)
            current=batch('Again','Readable',20*(number%3))
            window.stdin.write(refresh.update(1,token,current,2,0));window.stdin.flush()
            refresh.await_event(messages,window,104,token)
            assert prop(root,'OkuReadLines.Generation')==number
            inspect(current);checks+=1
        # Malformed transport must restore retained text and leave Close working.
        token=request(13)
        window.stdin.write(struct.pack('<IIIIQQ',refresh.MAGIC,1,1048585,0,1,13));window.stdin.flush()
        deadline=time.monotonic()+3
        while prop(root,'OkuReadLines.Busy') and time.monotonic()<deadline:
            time.sleep(.02)
        assert not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.Generation')==12
        inspect(current);checks+=1
        user.PostMessageW(root,0x0010,0,0);window.wait(timeout=3)
        failures.emit('refresh-window',finished=True)
        assert window.returncode==0
        ipc.event('native_refresh_lifecycle',passed=True,checks=checks,large_controls=large,
                  publication_failure_retained=publication_failure,
                  replacements=9,failure_retains_previous=True,empty_clears=True,stale_rejected=True,
                  capture_exclusion_verified=True,old_surfaces_hidden=True,close_works=True,
                  source_privacy_handoff=True,invalid_source_refused=True,request_framing_negatives=True,
                  generated_only=True,capture_used=False,images_saved=False,recognized_text_saved=False)
        return 0
    finally:
        ipc.stop(window);job.close()
        if source:
            user.DestroyWindow(source)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--window',type=Path,required=True)
    parser.add_argument('--large-controls',action='store_true')
    parser.add_argument('--close-busy',action='store_true')
    parser.add_argument('--publication-failure',action='store_true')
    args=parser.parse_args()
    try:
        raise SystemExit(run(args.window,args.large_controls,args.close_busy,args.publication_failure))
    except (AssertionError,ValueError,OSError,sp.TimeoutExpired):
        ipc.event('native_refresh_lifecycle',passed=False,generated_only=True,recognized_text_saved=False)
        raise SystemExit(1)
