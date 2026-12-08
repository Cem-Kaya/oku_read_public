"""Exercise the real worker request path with GPU-generated pixels only.

Must run on the never-switched private test desktop. No screen capture,
foreign UIA query, input, image dump or recognized-text log is permitted.
"""
import argparse
import ast
import ctypes as c
from ctypes import wintypes as w
import json
import math
import os
from pathlib import Path
import queue
import struct
import subprocess as sp
import sys
import threading
import traceback
import time

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools/prototype'))
sys.path.insert(0,str(ROOT/'tools/prototype/minimal_reading'))
import diagnose_worker as diagnostic
import ocr_test as ipc


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--directory',required=True,type=Path)
    args=parser.parse_args()
    if not ipc.private_desktop():
        return 77
    # The UIA test probe is deliberately absent from shipping payloads.
    package=ast.parse((ROOT/'installer/build_msi.py').read_text(encoding='utf-8'))
    programs=next(ast.literal_eval(node.value) for node in package.body
                  if isinstance(node,ast.Assign) and any(isinstance(target,ast.Name) and target.id=='PROGRAMS' for target in node.targets))
    assert not any('privacy' in name or 'accessibility_probe' in name for name in programs)
    assert not (args.directory/'oku_read_privacy.exe').exists()
    job=ipc.Job()
    process=None
    packets=queue.Queue(maxsize=64)
    reader=None
    passed=False
    completed=0
    total_processes=0

    def read_packets(pipe):
        def exact(size):
            data=bytearray()
            while len(data)<size:
                part=pipe.read(size-len(data))
                if not part:
                    raise EOFError()
                data.extend(part)
            return bytes(data)
        try:
            for _ in range(2048):
                magic,size,kind=struct.unpack('<III',exact(12))
                if magic!=diagnostic.MAGIC or size>diagnostic.LIMIT:
                    raise ValueError()
                packets.put((kind,exact(size)))
        except Exception:
            packets.put(None)

    def receive(deadline):
        value=packets.get(timeout=max(.001,deadline-time.monotonic()))
        if value is None:
            raise RuntimeError('Generated worker closed its output.')
        return value

    def send(kind,request,foreground=0,parameter=0):
        body=struct.pack('<QQQI',1,request,foreground,parameter)
        process.stdin.write(struct.pack('<III',diagnostic.MAGIC,len(body),kind)+body)
        process.stdin.flush()

    try:
        process=job.start([str(args.directory/'oku_read_worker.exe'),'--private-generated-capture'],
                          stdin=sp.PIPE,stdout=sp.PIPE,bufsize=0)
        reader=threading.Thread(target=read_packets,args=(process.stdout,),daemon=True)
        reader.start()
        deadline=time.monotonic()+90
        kind,_=receive(deadline)
        assert kind==101
        # Neither a missing nor a deliberately invalid legacy source HWND may
        # block a whole-screen read or authorize a password-provider request.
        for request,foreground in enumerate((0,0xffffffffffffffff),1):
            send(1,request,foreground,1)
            timing=None
            while True:
                kind,payload=receive(deadline)
                if kind==102:
                    continue
                if kind==107:
                    value=diagnostic.Reader(payload)
                    assert value.value('QQ')==(1,request)
                    # WorkerTiming includes the capture/inventory spans and two capture sub-spans.
                    timing=value.value('19d')
                    assert all(math.isfinite(n) and 0 <= n <= 900000 for n in timing)
                    monitors,_,_=value.value('III')
                    value.end()
                    assert monitors>0 and timing[2]==timing[4]==0
                    continue
                assert kind==103
                result=diagnostic.snapshot(payload)
                assert (result['session'],result['request'])==(1,request)
                # The current private generated texture contains three labelled words.
                assert result['masked_monitors']==0 and result['words']==3*result['monitors']
                assert result['gpu_copy_bytes']==640*160*4*result['monitors']
                assert timing is not None
                completed+=1
                break
        # Capture-target release (0xf101) is a silent session-end notice: it
        # gets no reply, cancels nothing, and a hinted read still completes
        # after it, both before the hint and while idle afterwards.
        for request in (3,4):
            send(6,request,0,0xf101)
            send(6,request,0,0xf100)
            send(1,request,0,1)
            deadline=time.monotonic()+60;statuses=[]
            while True:
                kind,payload=receive(deadline)
                assert kind in (102,107,103),kind
                if kind==102:
                    value=diagnostic.Reader(payload);token=value.value('QQ');statuses.append(token)
                    continue
                if kind==103:
                    result=diagnostic.snapshot(payload)
                    assert (result['session'],result['request'])==(1,request) and result['words']==3*result['monitors']
                    break
            assert all(token in ((0,0),(1,request)) for token in statuses)
            completed+=1
        send(6,5,0,0xf101)
        class Accounting(c.Structure):
            _fields_=[('user',c.c_int64),('kernel',c.c_int64),('period_user',c.c_int64),('period_kernel',c.c_int64),
                      ('faults',w.DWORD),('total',w.DWORD),('active',w.DWORD),('terminated',w.DWORD)]
        job.kernel.QueryInformationJobObject.argtypes=[w.HANDLE,c.c_int,c.c_void_p,w.DWORD,c.POINTER(w.DWORD)]
        accounting=Accounting()
        assert job.kernel.QueryInformationJobObject(job.handle,1,c.byref(accounting),c.sizeof(accounting),None)
        total_processes=accounting.total
        class Members(c.Structure):
            _fields_=[('assigned',w.DWORD),('count',w.DWORD),('ids',c.c_size_t*128)]
        members=Members()
        assert job.kernel.QueryInformationJobObject(job.handle,3,c.byref(members),c.sizeof(members),None)
        job.kernel.OpenProcess.argtypes=[w.DWORD,w.BOOL,w.DWORD]
        job.kernel.OpenProcess.restype=w.HANDLE
        job.kernel.QueryFullProcessImageNameW.argtypes=[w.HANDLE,w.DWORD,w.LPWSTR,c.POINTER(w.DWORD)]
        own_names=[]
        own_paths=[]
        for process_id in list(members.ids)[:members.count]:
            handle=job.kernel.OpenProcess(0x1000,False,process_id)
            assert handle
            try:
                text=c.create_unicode_buffer(32768)
                count=w.DWORD(len(text))
                assert job.kernel.QueryFullProcessImageNameW(handle,0,text,c.byref(count))
                own_names.append(Path(text.value).name)
                own_paths.append(Path(text.value).resolve())
            finally:
                job.kernel.CloseHandle(handle)
        print(json.dumps(dict(event='capture_worker_job',total=accounting.total,active=accounting.active,
                              terminated=accounting.terminated,own_job_names=own_names)))
        # Windows creates a private console host for this console-subsystem
        # worker even with CREATE_NO_WINDOW. Permit that measured OS process,
        # while rejecting any additional or already-retired password helper.
        worker=(args.directory/'oku_read_worker.exe').resolve()
        console=(Path(os.environ['SystemRoot'])/'System32/conhost.exe').resolve()
        assert own_paths.count(worker)==1 and own_paths.count(console)<=1
        assert all(path in (worker,console) for path in own_paths)
        assert total_processes==accounting.active==len(own_paths)
        send(5,3)
        process.stdin.close()
        process.wait(timeout=5)
        assert process.returncode==0
        passed=True
    except Exception as failure:
        print(json.dumps(dict(event='capture_without_foreground_failure',error_type=type(failure).__name__,error_line=traceback.extract_tb(failure.__traceback__)[-1].lineno)))
    finally:
        job.close()
        if process is not None:
            process.wait(timeout=5)
        if reader is not None:
            reader.join(timeout=2)
        print(json.dumps(dict(event='capture_without_foreground',passed=passed,completed_reads=completed,
                              total_worker_job_processes=total_processes,private_desktop=True,
                              generated_gpu_textures=True,capture_used=False,input_sent=False,
                              images_saved=False,recognized_text_saved=False)))
    return 0 if passed else 1


if __name__=='__main__':
    raise SystemExit(main())
