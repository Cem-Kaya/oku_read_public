"""Generated-data tests of the normal native application on a private desktop."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import queue
import struct
import os
import subprocess as sp
import sys
import tempfile
import threading
import time

sys.path.insert(0,str(Path(__file__).parent/'minimal_reading'))
import ocr_test as ipc


def run(directory,case):
    if not ipc.private_desktop():
        return 77
    user=c.WinDLL('user32',use_last_error=True)
    user.CreateWindowExW.argtypes=[w.DWORD,w.LPCWSTR,w.LPCWSTR,w.DWORD,c.c_int,c.c_int,c.c_int,c.c_int,w.HWND,w.HMENU,w.HINSTANCE,c.c_void_p]
    user.CreateWindowExW.restype=w.HWND
    user.DestroyWindow.argtypes=[w.HWND]
    user.GetPropW.argtypes,user.GetPropW.restype=[w.HWND,w.LPCWSTR],c.c_void_p
    user.GetWindowThreadProcessId.argtypes=[w.HWND,c.POINTER(w.DWORD)]
    user.GetClassNameW.argtypes=[w.HWND,w.LPWSTR,c.c_int]
    user.IsWindowVisible.argtypes=[w.HWND]
    user.IsWindowEnabled.argtypes=[w.HWND]
    user.IsWindow.argtypes=[w.HWND]
    user.GetDlgItem.argtypes,user.GetDlgItem.restype=[w.HWND,c.c_int],w.HWND
    user.PostMessageW.argtypes=[w.HWND,w.UINT,w.WPARAM,w.LPARAM]
    user.SendMessageW.argtypes,user.SendMessageW.restype=[w.HWND,w.UINT,w.WPARAM,w.LPARAM],c.c_ssize_t
    user.SendMessageTimeoutW.argtypes,user.SendMessageTimeoutW.restype=[w.HWND,w.UINT,w.WPARAM,w.LPARAM,w.UINT,w.UINT,c.POINTER(c.c_size_t)],c.c_ssize_t
    user.GetWindowRect.argtypes=[w.HWND,c.c_void_p]
    user.SetWindowPos.argtypes=[w.HWND,w.HWND,c.c_int,c.c_int,c.c_int,c.c_int,w.UINT]
    user.GetWindowDisplayAffinity.argtypes=[w.HWND,c.POINTER(w.DWORD)]
    user.GetWindowTextW.argtypes=[w.HWND,w.LPWSTR,c.c_int]
    user.GetGUIThreadInfo.argtypes=[w.DWORD,c.c_void_p];user.GetDlgCtrlID.argtypes=[w.HWND]
    callback=c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
    user.EnumWindows.argtypes=[callback,w.LPARAM]
    user.EnumChildWindows.argtypes=[w.HWND,callback,w.LPARAM]
    user.SetPropW.argtypes=[w.HWND,w.LPCWSTR,c.c_void_p]
    user.GetGuiResources.argtypes,user.GetGuiResources.restype=[w.HANDLE,w.DWORD],w.DWORD
    job=ipc.Job();app=probe=holder=None;source=None;phase=0;began=time.monotonic();checks=0;close_method=0;resource_sample=0
    def prop(hwnd,name):return user.GetPropW(hwnd,name) or 0
    def windows(pid=None,kind=None):
        found=[]
        @callback
        def visit(hwnd,_):
            owner=w.DWORD();user.GetWindowThreadProcessId(hwnd,c.byref(owner))
            if pid is None or owner.value==pid:
                name=c.create_unicode_buffer(128);user.GetClassNameW(hwnd,name,128)
                if kind is None or name.value==kind:found.append((hwnd,owner.value,name.value))
            return True
        user.EnumWindows(visit,0);return found
    def wait(predicate,timeout=8):
        end=time.monotonic()+timeout
        while time.monotonic()<end:
            value=predicate()
            if value:return value
            if app and app.poll() is not None:raise AssertionError('App exited')
            time.sleep(.015)
        raise AssertionError('Private phase deadline expired')
    def expected(fixture,request=1):
        flags={'caption':'--caption-protocol-fixture','retained':'--retained-protocol-fixture','protocol':'--protocol-fixture','horizontal':'--horizontal-protocol-fixture','silent':'--silent-cancel-protocol-fixture','dense':'--dense-protocol-fixture','generated':'--generated-ocr-once','fragmented128':'--fragmented128-protocol-fixture','fragmented512':'--fragmented512-protocol-fixture','changing':'--changing-protocol-fixture','monitors':'--monitors-protocol-fixture'}
        worker=job.start([str(directory/'oku_read_worker.exe'),flags[fixture]],stdin=sp.PIPE,stdout=sp.PIPE,bufsize=0)
        messages=queue.Queue(maxsize=64);threading.Thread(target=ipc.read_packets,args=(worker.stdout,messages),daemon=True).start()
        kind,_=messages.get(timeout=10);assert kind==101
        token=struct.pack('<QQ',1,request);worker.stdin.write(ipc.packet(1,token+struct.pack('<QI',0,0)));worker.stdin.flush()
        while True:
            item=messages.get(timeout=30);assert item is not None
            kind,payload=item
            if kind==103:break
            assert kind==102
        try:worker.stdin.write(ipc.packet(5,token+struct.pack('<QI',0,0)));worker.stdin.close()
        except OSError:pass
        worker.wait(timeout=8);assert worker.returncode==0
        decoder=job.start([str(directory/'oku_read_snapshot_check.exe'),'--native-app-stdout'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
        blob,errors=decoder.communicate(payload,timeout=8);assert decoder.returncode==0 and not errors and len(blob)>=48
        h=struct.unpack_from('<8I2Q',blob);assert h[0]==0x314e414f and h[5]>0
        text=blob[48+h[1]:].decode('utf-16-le');assert len(text)==h[2]
        if fixture in ('protocol','silent'):assert text=='Monitor 1\nGenerated 12345 Dialogue\n\n' # one reading group (round 7: document from groups)
        elif fixture=='dense':assert h[5]==512 and h[6]==512 and all('Token'+str(n) in text for n in range(512))
        elif fixture=='caption':assert h[5]==15 and all(word in text for word in ('Realizing','searching','family'))
        elif fixture=='horizontal':assert h[5]==8 and h[6]==8 and all(word in text for word in ('First','continues','right','NextLine','Separate','paragraph','Other','Column'))
        elif fixture in fragments:
            paragraphs=fragments[fixture];assert h[5]==2*paragraphs and h[6]==paragraphs
            assert all('p%da'%n in text and 'p%db'%n in text for n in range(fragments[fixture]//(2 if fixture=='monitors' else 1)))
            if fixture=='changing':assert 'R%dp0a'%request in text
        elif fixture=='retained':assert 'Stable0a' in text and 'Stable7b' in text
        else:assert all(word in text.lower() for word in ('please','river','transparent','finish'))
        return blob
    fragments={'fragmented128':128,'fragmented512':512,'changing':32,'monitors':80}
    latency_fields=('TotalUs','ReadyUs','HideUs','PreflightUs','UIFlushUs','ReadQueueUs','DocumentHideUs','CaptureBarrierUs','BrokerFinishUs','ResultQueueUs',
                    'PublishPrepareUs','PublishCommitUs','PublishMetadataUs','ReclipUs','GroupUs','VisualUs','TargetUs','ModeUs','ControlsUs','ClipUs','RevealUs','AnnounceUs','RetireUs','BeforeReadUs','WorkerStartUs','WorkerUs','DecodeUs','DecoderStartUs',
                    'VisualCreateUs','VisualPolicyUs','VisualRegionUs','VisualRasterUs','TargetCreateUs','TargetChildUs','TargetNamesUs','TargetPolicyUs','TargetRegionUs','TargetModeUs','RetireNamesUs')
    def resources():
        nonlocal resource_sample
        top=windows(app.pid);children=[]
        @callback
        def visit(hwnd,_):children.append(hwnd);return True
        for hwnd,_,name in top:
            if name=='OkuReadSourceReadingBlock-v1':user.EnumChildWindows(hwnd,visit,0)
        memory=(c.c_size_t*10)();memory[0]=c.sizeof(memory)
        psapi=c.WinDLL('psapi');psapi.GetProcessMemoryInfo.argtypes=[w.HANDLE,c.c_void_p,w.DWORD]
        assert psapi.GetProcessMemoryInfo(int(app._handle),memory,c.sizeof(memory))
        observed_user=user.GetGuiResources(int(app._handle),1)
        observed_gdi=user.GetGuiResources(int(app._handle),0)
        sample_user,sample_gdi=observed_user,observed_gdi
        if case in ('resources','auto_retained_partial'):
            # GetGuiResources from another process can interrupt a paint and
            # count four live temporary objects. Sample at an app UI callback
            # boundary, keeping the unsynchronized observation as evidence.
            resource_sample+=1
            assert user.PostMessageW(root,0x8000+156,resource_sample,0)
            wait(lambda:prop(root,'OkuRead.Test.ResourceSample')==resource_sample)
            sample_user=prop(root,'OkuRead.Test.ResourceUser')
            sample_gdi=prop(root,'OkuRead.Test.ResourceGdi')
        return dict(top_level=len(top),reading_roots=len([x for x in top if x[2]=='OkuReadSourceReadingBlock-v1']),reading_children=len(children),
                    drawing_planes=len([x for x in top if x[2]=='OkuReadSourceLineDrawing-v1']),user_objects=sample_user,
                    gdi_objects=sample_gdi,observed_user_objects=observed_user,observed_gdi_objects=observed_gdi,private_bytes=memory[9])
    def inspect(root,*args,blob=None,negative=False):
        nonlocal probe,checks
        command=[str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),*args]
        if case=='horizontal' and blob is not None:command.append('--horizontal')
        probe=job.start(command,stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
        output,errors=probe.communicate(blob,timeout=60 if case.startswith('latency_fragmented') or case=='document_narrow' else 25 if case in ('dense','publication') else 10)
        if negative:assert probe.returncode!=0
        else:
            if probe.returncode:
                for line in output.splitlines():
                    try:row=json.loads(line)
                    except ValueError:continue
                    if row.get('event')=='native_publication_hit':
                        ipc.event('native_publication_hit',case=case,**{k:v for k,v in row.items() if type(v) is int})
                    numeric={k:row[k] for k in ('check_line','hresult') if type(row.get(k)) is int}
                    ipc.event('native_runtime_probe_failure',case=case,**numeric)
            assert probe.returncode==0
            rows=[json.loads(line) for line in output.splitlines()];assert rows and all(row.get('passed') for row in rows)
        assert not errors;checks+=1
    try:
        source=user.CreateWindowExW(0,'STATIC','',0,0,0,1,1,None,None,None,None);assert source
        fixture='dense' if case in ('dense','latency_dense','publication','document_place') else 'fragmented128' if case in ('latency_fragmented128','close_targets','fail_target','resources') else 'fragmented512' if case in ('latency_fragmented512','surface_memory') else 'changing' if case.startswith('held_') else 'monitors' if case=='monitor_geometry' else 'silent' if case=='cancel_residency' else 'generated' if case=='generated' else 'stall' if case in ('stall_close','deadline','toggle_busy','refresh_no_selection_cancel') else 'invalid' if case=='invalid' else 'protocol'
        if case.startswith('auto_retained'):fixture='retained'
        preload=case.startswith('preload_')
        if case=='preload_failure':fixture='preload_failure'
        elif case in ('preload_deadline','preload_cancel','preload_quit'):fixture='preload_stall'
        elif case in ('preload_preference','preload_read'):fixture='preload_delay'
        if case=='horizontal':fixture='horizontal'
        if case=='reading_caption':fixture='caption'
        if case.startswith('preparation_'):
            fixture='preparation_stall' if case in ('preparation_deadline','preparation_f6') else case if case in (
                'preparation_failure','preparation_read_failure','preparation_invalid','preparation_authority','preparation_multi'
            ) else 'preparation'
        oracle=expected(fixture) if fixture in ('generated','protocol','horizontal','caption','dense','silent','fragmented128','fragmented512','monitors','retained') else None
        if preload:oracle=expected('protocol')
        command=[str(directory/'oku_read.exe'),'--private-app','--private-worker',fixture]
        if preload:command+=['--private-preload']
        if case=='preload_deadline':command+=['--request-budget-ms','800']
        if case=='preparation_deadline':command+=['--request-budget-ms','800']
        if case=='preload_disabled':command+=['--release-models']
        if case in ('deadline','stall_close','toggle_busy','refresh_no_selection_cancel'):command+=['--request-budget-ms','800' if case=='deadline' else '20000']
        if case in ('large_controls','read_problems_large'):command+=['--control-scale','225']
        if case.startswith('failure_layout_'):
            scale='225' if case=='failure_layout_narrow' else case.rsplit('_',1)[1]
            work=('390','640') if case=='failure_layout_narrow' else ('1280','900')
            command+=['--control-scale',scale,'--private-work-area',*work]
        if case=='document_narrow':command+=['--control-scale','225','--allow-screenshots']
        scales={'reflow_100':100,'reflow_150':150,'reflow_225':225,'reflow_narrow':225}
        if case in scales:command+=['--control-scale',str(scales[case])]
        if case=='reflow_100':
            # Tall enough for the initial flyout, short enough to scroll with shortcuts open.
            user.SetThreadDpiAwarenessContext.argtypes=[c.c_void_p]
            user.SetThreadDpiAwarenessContext.restype=c.c_void_p
            previous=user.SetThreadDpiAwarenessContext(c.c_void_p(-4))
            assert previous
            dpi=user.GetDpiForSystem()
            assert user.SetThreadDpiAwarenessContext(previous)
            settings_work=['1280',str(675*dpi//96)]
            command+=['--private-work-area',*settings_work]
        if case=='reflow_narrow':command+=['--private-work-area','640','1024']
        if case=='theme_dark':command+=['--private-appearance','dark']
        if case=='theme_light':command+=['--private-appearance','light']
        if case in ('theme_contrast','settings_options_contrast'):command+=['--private-high-contrast']
        if case in ('settings_options_225','settings_options_narrow'):command+=['--control-scale','225']
        if case=='settings_options_narrow':command+=['--private-work-area','390','640']
        if case=='preparation_light':command+=['--private-appearance','light']
        if case=='preparation_contrast':command+=['--private-high-contrast']
        if case=='preparation_narrow':command+=['--control-scale','225','--private-work-area','390','640']
        if case in ('preparation_settings','auto_retained_screenshots'):command+=['--allow-screenshots']
        if case in ('preparation_auto','preparation_cancel'):command+=['--private-auto-interval-ms','1500']
        if case in ('auto_settings_drain','auto_schedule','auto_failure','auto_stops','auto_close_publication','auto_no_selection','pause_auto','pause_settings','main_shortcuts','main_shortcuts_busy','minimize_auto','slow_read'):command+=['--private-auto-interval-ms','120']
        settings_file=None
        if case.startswith('settings_') or case=='auto_rates' or case.startswith('auto_retained'):
            settings_file=Path(tempfile.mkdtemp(prefix='okuread-ui-',dir=str(directory)))/'settings.txt'
            if case.startswith('auto_retained'):settings_file.write_bytes(b'okuread-ui-settings-v1\ninterval_ms=0\nappearance=dark\ngpu_ms=60000\nmemory_ms=900000\n')
            if case=='settings_persist':settings_file.write_bytes(b'corrupt settings')
            command+=['--private-settings-file',str(settings_file)]
        images=os.environ.get('OKUREAD_UI_IMAGES')
        if images:command+=['--private-image-directory',images]
        if case in ('close_publication','auto_close_publication'):command+=['--private-close-publication']
        if case=='pause_publication':command+=['--private-pause-publication']
        if case=='startup_disk':command+=['--startup','--private-preload']
        if case=='visual_failure':command+=['--private-fail-visual']
        if case=='close_targets':command+=['--private-close-targets']
        if case=='fail_target':command+=['--private-fail-target']
        app=job.start(command,stdout=sp.PIPE,stderr=sp.PIPE)
        phase=1
        root=wait(lambda:(windows(app.pid,'OkuReadSourceLinesControl-v1') or [[None]])[0][0])
        wait(lambda:prop(root,'OkuRead.App.Native') and prop(root,'OkuReadLines.Ready'))
        assert bool(user.IsWindowVisible(root))==(case!='startup_disk') and not prop(root,'OkuRead.App.ReadStarts')
        if not preload:assert not prop(root,'OkuRead.App.WorkerPid')
        if case!='startup_disk':inspect(root,'--main-only')
        time.sleep(.12);assert not prop(root,'OkuRead.App.ReadStarts')
        def activate():user.SendMessageW(root,0x0006,1,source)
        # Design evidence only (OKUREAD_UI_IMAGES): the app prints its own windows.
        def ui_image(which,index):
            if images:
                user.SetPropW(root,'OkuRead.Test.ImageSaved',None);user.SendMessageW(root,0x8000+153,which,index);assert prop(root,'OkuRead.Test.ImageSaved')
        def ui_menu_image(index):
            if images:
                user.SetPropW(root,'OkuRead.Test.ImageSaved',None);user.PostMessageW(root,0x8000+153,3,index);wait(lambda:prop(root,'OkuRead.Test.ImageSaved'))
        def ui_rects(label,*items):
            if images:
                boxes=[]
                for item in items:
                    box=w.RECT();assert user.GetWindowRect(item,c.byref(box));boxes.append([box.left,box.top,box.right,box.bottom])
                open(os.path.join(images,'rects.txt'),'a').write('%s %r\n'%(label,boxes))
        # Design evidence only: the reading document prints itself; its title and
        # window rectangle go to rects.txt.
        def doc_image(doc,index,label):
            if images:
                user.SetPropW(doc[0],'OkuRead.Test.ImageSaved',None);user.SendMessageW(doc[0],0x8000+153,0,index);assert prop(doc[0],'OkuRead.Test.ImageSaved')
                title=c.create_unicode_buffer(512);user.GetWindowTextW(doc[0],title,512)
                box=w.RECT();assert user.GetWindowRect(doc[0],c.byref(box))
                open(os.path.join(images,'rects.txt'),'a',encoding='utf-8').write('document-%d %r %r %r\n'%(index,label,[box.left,box.top,box.right,box.bottom],title.value))
        # Design evidence only: show the access-key underlines, as after an Alt press
        # (WM_CHANGEUISTATE to our own window; no input is sent), and keep the status
        # line of a step in status.txt.
        def ui_cues(hwnd):
            if images:user.SendMessageW(hwnd,0x0127,0x00020002,0)
        def ui_status(label):
            if images:open(os.path.join(images,'status.txt'),'a',encoding='utf-8').write('%s: %s\n'%(label,status_text()))
        # The strip thread's keyboard focus, as Windows reports it (no input is sent).
        class GuiThread(c.Structure):_fields_=[('cbSize',w.DWORD),('flags',w.DWORD),('hwndActive',w.HWND),('hwndFocus',w.HWND),('hwndCapture',w.HWND),('hwndMenuOwner',w.HWND),('hwndMoveSize',w.HWND),('hwndCaret',w.HWND),('rcCaret',w.RECT)]
        def focused():
            info=GuiThread();info.cbSize=c.sizeof(GuiThread);assert user.GetGUIThreadInfo(user.GetWindowThreadProcessId(root,None),c.byref(info))
            return info.hwndFocus
        def text_of(control):
            text=c.create_unicode_buffer(512);user.SendMessageW(control,0x000d,512,c.addressof(text));return text.value
        def status_text():return text_of(user.GetDlgItem(root,1004))
        def read(invoke=True):
            starts=prop(root,'OkuRead.App.ReadStarts')
            activate()
            if invoke:inspect(root,'--invoke','1005')
            else:user.SendMessageW(root,0x0312,1,0) # Our hotkey handler; no delivery claim.
            # Stock UIA Invoke may return after queuing WM_COMMAND, before
            # the application handles it. Idle Ready from the preceding
            # request must not be mistaken for this request's completion.
            wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts)
        def ready():wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.Ready') and
                        prop(root,'OkuRead.Latency.Generation')==prop(root,'OkuReadLines.Generation'))
        def document(invoke=True):
            if invoke:inspect(root,'--invoke','1006')
            else:user.SendMessageW(root,0x0111,1006,0)
            return wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')])[0]
        def document_body(doc):
            return text_of(user.GetDlgItem(doc[0],1001))
        def close_overlay(method='close'):
            nonlocal close_method
            close_method=('close','system','button','escape').index(method)+1
            if method=='close':user.PostMessageW(root,0x0010,0,0)
            elif method=='system':user.PostMessageW(root,0x0112,0xf060,0)
            elif method=='button':inspect(root,'--invoke','1002')
            else:user.PostMessageW(user.GetDlgItem(root,1003),0x0100,0x1b,0)
            # Close hides first, then retires providers and publishes its
            # cleared metadata. Observe both within the original deadline;
            # seeing the early hide alone does not acknowledge completion.
            wait(lambda:not user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Generation'),timeout=2)
            assert app.poll() is None
        phase=2
        if case=='slow_read':
            # One-shot slow-read waiting line for manual reads (Neon, UI round 5/6).
            user.SetPropW(root,'OkuRead.Test.SlowReadMs',120)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainEntered',None)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
            try:
                read()
                wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                wait(lambda:prop(root,'OkuRead.App.SlowReadSaid')==1 and status_text()=='Still reading · Pause to stop')
                ui_image(0,5106);ui_status('slow read')
                time.sleep(.25)
                assert prop(root,'OkuRead.App.SlowReadSaid')==1 # One-shot per manual read.
            finally:
                user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
            ready();assert status_text().startswith('Ready · ') and prop(root,'OkuReadLines.Generation')
            # Fast manual read does not trigger the slow-read line.
            user.SetPropW(root,'OkuRead.Test.SlowReadMs',2000)
            read();ready()
            assert prop(root,'OkuRead.App.SlowReadSaid')==1
            # Pause before the timer expires cancels it (start without probe spawn delay).
            user.SetPropW(root,'OkuRead.Test.SlowReadMs',600)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainEntered',None)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
            try:
                activate();user.PostMessageW(root,0x0111,1005,0)
                wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                user.SendMessageW(root,0x0111,1013,0)
                wait(lambda:prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy'))
            finally:
                user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
            time.sleep(.75)
            assert prop(root,'OkuRead.App.SlowReadSaid')==1
            # Slow read stopped by Pause after the line is spoken.
            user.SetPropW(root,'OkuRead.Test.SlowReadMs',120)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainEntered',None)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
            try:
                activate();user.PostMessageW(root,0x0111,1005,0)
                wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                wait(lambda:prop(root,'OkuRead.App.SlowReadSaid')==2 and status_text()=='Still reading · Pause to stop')
                user.SendMessageW(root,0x0111,1013,0)
                wait(lambda:prop(root,'OkuRead.App.Paused') and status_text()=='Paused')
            finally:
                user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
            user.SendMessageW(root,0x0111,1013,0) # Resume
            wait(lambda:not prop(root,'OkuRead.App.Paused'))
            # Let the cancelled read finish draining before holding the next barrier.
            user.SetPropW(root,'OkuRead.Test.SlowReadMs',2000)
            read();ready()
            assert prop(root,'OkuRead.App.SlowReadSaid')==2
            # Close before timer expires cancels it.
            user.SetPropW(root,'OkuRead.Test.SlowReadMs',600)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainEntered',None)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
            try:
                activate();user.PostMessageW(root,0x0111,1005,0)
                wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                close_overlay()
            finally:
                user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
            time.sleep(.75)
            assert prop(root,'OkuRead.App.SlowReadSaid')==2
            # Auto refresh never fires the slow-read line.
            user.SendMessageW(root,0x8000+150,2102,0)
            user.SetPropW(root,'OkuRead.Test.SlowReadMs',100)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainEntered',None)
            user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
            try:
                inspect(root,'--toggle','1009')
                wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                time.sleep(.28)
                assert prop(root,'OkuRead.App.SlowReadSaid')==2
            finally:
                user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
            inspect(root,'--toggle','1009')
            wait(lambda:not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuReadLines.Busy'))
            assert prop(root,'OkuRead.App.SlowReadSaid')==2
            ipc.event('native_slow_read',passed=True,said=2,private_desktop=True,capture_used=False)
        elif case=='reading_caption':
            for _ in range(3):
                read();ready();inspect(root,'--reading-caption',blob=oracle);inspect(root,'--overlay-order')
                assert prop(root,'OkuReadLines.Blocks')==1
            assert not prop(root,'OkuRead.App.AutoRefresh')
            ipc.event('native_manual_caption_grouping',passed=True,manual_reads=3,words=15,targets=1,source_geometry_fixture=True)
        elif case.startswith('preparation_'):
            assert not windows(app.pid,'OkuReadPreparation-v1')
            def notice_title(doc,line):
                # The notice's title names the cause in the strip's words (Opus, UI round 6).
                t=c.create_unicode_buffer(512);user.GetWindowTextW(doc[0],t,512)
                assert t.value.startswith('OkuRead — Read document — '+line.split(' · ')[0]+', no earlier text'),(t.value,line)
            def notice_line():
                # Read document after a read with no text: its body is the strip's line.
                doc=document(invoke=False);assert prop(doc[0],'OkuRead.Document.NoText')
                t=c.create_unicode_buffer(512);user.SendMessageW(user.GetDlgItem(doc[0],1001),0x000d,512,c.addressof(t))
                notice_title(doc,t.value);return t.value
            def check_outcome(serial,expected_text,announcements=None):
                ui_image(0,serial);ui_status(case)
                doc=document(invoke=False)
                doc_image(doc,serial,case)
                assert prop(doc[0],'OkuRead.Document.NoText')
                assert status_text()==expected_text and document_body(doc)==expected_text
                notice_title(doc,expected_text)
                if announcements is not None:
                    assert prop(root,'OkuRead.App.StatusSpoken')==announcements
                inspect(root,'--document-pid',str(doc[1]),'--notice-text',expected_text)
            if case=='preparation_f6':
                # Ctrl+Alt+O refused by Windows: strip names F6, and slow-read never fires during setup.
                user.SendMessageW(root,0x8000+168,0x1fd,1)
                user.SetPropW(root,'OkuRead.Test.SlowReadMs',100)
            if case in ('preparation_auto','preparation_cancel'):inspect(root,'--toggle','1009')
            if case in ('preparation_auto','preparation_cancel'):
                wait(lambda:prop(root,'OkuRead.App.ReadStarts')==1)
            elif case=='preparation_no_selection':
                user.SendMessageW(root,0x0006,1,0);inspect(root,'--invoke','1005')
                wait(lambda:prop(root,'OkuRead.App.ReadStarts')==1)
            else:read()
            if case in ('preparation_invalid','preparation_authority'):
                ready();assert prop(root,'OkuReadLines.RefreshFailed') and not prop(root,'OkuRead.App.PreparationShows')
                assert not windows(app.pid,'OkuReadPreparation-v1')
            else:
                popup=wait(lambda:(windows(app.pid,'OkuReadPreparation-v1') or [[None]])[0][0])
                wait(lambda:prop(root,'OkuRead.App.PreparationOpen'))
                assert prop(root,'OkuReadLines.Busy') and not prop(root,'OkuReadLines.Generation')
                if case=='preparation_no_selection':assert user.IsWindowVisible(root) and user.IsWindowVisible(popup)
                assert prop(root,'OkuRead.App.PreparationComponents')==(4 if case=='preparation_multi' else 2)
                if case=='preparation_deadline':
                    ready();assert prop(root,'OkuReadLines.RefreshFailed')
                elif case=='preparation_f6':
                    assert status_text()=='One-time setup · F6 for Cancel'
                    ui_image(0,3006);ui_status('setup F6 fallback')
                    cancel=user.GetDlgItem(popup,1203);assert cancel
                    pause_btn=user.GetDlgItem(root,1013);assert pause_btn
                    # Strip -> setup card Cancel via F6 (both from parked root and from a strip button).
                    assert focused()==root
                    assert user.PostMessageW(root,0x0100,0x75,0) # VK_F6
                    wait(lambda:focused()==cancel)
                    assert prop(root,'OkuRead.App.PreparationOpen')
                    # Setup card Cancel -> strip via F6.
                    assert user.PostMessageW(cancel,0x0100,0x75,0)
                    wait(lambda:focused()==root)
                    assert prop(root,'OkuRead.App.PreparationOpen')
                    assert user.PostMessageW(root,0x0100,0x09,0) # Tab to Pause
                    wait(lambda:focused()==pause_btn)
                    assert user.PostMessageW(pause_btn,0x0100,0x75,0)
                    wait(lambda:focused()==cancel)
                    # Minimize strip while setup is open: F6 on setup card clears minimized and reshows strip.
                    user.SendMessageW(root,0x0111,1014,0)
                    wait(lambda:prop(root,'OkuRead.App.ControlsMinimized') and not user.IsWindowVisible(root))
                    assert user.IsWindowVisible(popup)
                    assert user.PostMessageW(cancel,0x0100,0x75,0)
                    wait(lambda:not prop(root,'OkuRead.App.ControlsMinimized') and user.IsWindowVisible(root) and focused()==root)
                    # Back to Cancel via F6, confirm slow-read stayed silent during setup, then Escape cancels.
                    time.sleep(.2)
                    assert not prop(root,'OkuRead.App.SlowReadSaid')
                    assert user.PostMessageW(root,0x0100,0x75,0)
                    wait(lambda:focused()==cancel)
                    assert user.PostMessageW(cancel,0x0100,0x1b,0) # VK_ESCAPE
                    ready();assert prop(root,'OkuReadLines.RefreshFailed') and status_text()=='Setup cancelled · Refresh to continue'
                elif case in ('preparation_cancel','preparation_keys'):
                    spoken=prop(root,'OkuRead.App.StatusSpoken')
                    inspect(root,'--preparation-keys' if case=='preparation_keys' else '--preparation',*(() if case=='preparation_keys' else ('--invoke','1203')))
                    ready();assert prop(root,'OkuReadLines.RefreshFailed') and not prop(root,'OkuReadLines.Generation')
                    wait(lambda:not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed'))
                    if case=='preparation_cancel':
                        check_outcome(5051,'Setup cancelled · Refresh to continue',spoken+1)
                    time.sleep(3.2)
                    assert not prop(root,'OkuReadLines.Generation') and not windows(app.pid,'OkuReadPreparation-v1')
                    # The strip, and Read document's notice, say the same setup line (Opus, UI round 5).
                    assert status_text()=='Setup cancelled · Refresh to continue'
                    assert notice_line()=='Setup cancelled · Refresh to continue'
                elif case in ('preparation_close','preparation_pause'):
                    if case=='preparation_close':close_overlay()
                    else:
                        user.SendMessageW(root,0x0111,1013,0)
                        assert prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy')
                    time.sleep(3.2)
                    assert not prop(root,'OkuReadLines.Generation') and not windows(app.pid,'OkuReadPreparation-v1')
                    assert not prop(root,'OkuRead.App.PreparationOpen')
                elif case=='preparation_restart':
                    user.SendMessageW(root,0x8000+150,2101,0)
                    assert not prop(root,'OkuRead.App.PreparationOpen') and not windows(app.pid,'OkuReadPreparation-v1')
                    wait(lambda:prop(root,'OkuRead.App.ReadStarts')==2);ready()
                    assert prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.RefreshFailed')
                    assert prop(root,'OkuRead.App.PreparationShows')==1
                else:
                    # UI council round 6: a row under the step count shows the time since
                    # setup opened. It is an ordinary line: not shown at first, then counting,
                    # and said once at each full minute. Its room is kept from the start, so
                    # neither the card nor the count moves. The clock is moved forward through
                    # a private property and our own timer message; nothing waits.
                    clock=case in ('preparation_lifecycle','preparation_light','preparation_contrast','preparation_narrow','preparation_multi')
                    setup_serial={'preparation_light':3003,'preparation_contrast':3004,'preparation_narrow':3251,'preparation_multi':3005}.get(case,3002)
                    def box_of(hwnd):box=w.RECT();assert user.GetWindowRect(hwnd,c.byref(box));return (box.left,box.top,box.right,box.bottom)
                    def setup_image(serial):
                        if images:
                            # Design evidence only: the app prints its own setup card.
                            user.SetPropW(root,'OkuRead.Test.ImageSaved',None);user.SendMessageW(root,0x8000+153,2,serial);assert prop(root,'OkuRead.Test.ImageSaved')
                            ui_rects('setup-%d'%serial,root,popup)
                    body=user.GetDlgItem(popup,1206);count_row=user.GetDlgItem(body,1207);time_row=user.GetDlgItem(body,1208)
                    steps='0 of %d steps complete'%(4 if case=='preparation_multi' else 2)
                    def minute_passes():
                        assert time_row and not user.IsWindowVisible(time_row) and text_of(time_row)=='' and text_of(count_row)==steps
                        card,count_box,said=box_of(popup),box_of(count_row),prop(root,'OkuRead.App.SetupTimeSaid') or 0
                        user.SetPropW(root,'OkuRead.Test.SetupSeconds',65);user.SendMessageW(popup,0x0113,2,0)
                        assert user.IsWindowVisible(time_row) and text_of(time_row)=='1 minute so far'
                        assert prop(root,'OkuRead.App.SetupTimeSaid')==said+1
                        ui_status('setup, a minute after it opened: '+text_of(count_row)+' | '+text_of(time_row))
                        user.SendMessageW(popup,0x0113,2,0)
                        later=text_of(time_row)
                        assert later.startswith('1 minute ') and later.endswith(' seconds so far') and prop(root,'OkuRead.App.SetupTimeSaid')==said+1
                        # The count keeps its words and its place; the card keeps its size.
                        assert text_of(count_row)==steps and box_of(count_row)==count_box and box_of(popup)==card
                        assert box_of(time_row)[1]>=count_box[3] and box_of(time_row)[0]==count_box[0]
                    if clock and case=='preparation_light':
                        # Here the accessibility check runs with the row showing.
                        setup_image(setup_serial);minute_passes()
                    inspect(root,'--preparation',*('--work','390','640') if case=='preparation_narrow' else ())
                    if not (clock and case=='preparation_light'):setup_image(setup_serial)
                    ui_image(0,setup_serial)
                    if clock:
                        if case!='preparation_light':minute_passes()
                        setup_image(setup_serial+10)
                    if case=='preparation_narrow':
                        # 225 % text in a 390 by 640 work area: the card scrolls, and the lines
                        # down to the count fill what shows above Cancel. The time row took no
                        # room from them (checked above); one Page Down brings it whole into view.
                        cancel=user.GetDlgItem(popup,1203)
                        def row_in_view():return box_of(time_row)[1]>=box_of(body)[1] and box_of(time_row)[3]<=min(box_of(body)[3],box_of(cancel)[1])
                        user.SendMessageW(cancel,0x0100,0x22,0);assert user.GetScrollPos(popup,1)>0
                        # On the compact layout a page can pass the row: line-up scrolling (the Up key) brings it back whole.
                        for _ in range(12):
                            if row_in_view():break
                            user.SendMessageW(popup,0x0115,0,0)
                        assert row_in_view()
                        ui_status('setup at 225 % in 390 by 640, time row scrolled into view')
                        setup_image(setup_serial+20)
                        user.SendMessageW(cancel,0x0100,0x24,0);assert user.GetScrollPos(popup,1)==0
                    if case=='preparation_multi':
                        # The fourth component begins after the first optional step completes.
                        count=user.GetDlgItem(user.GetDlgItem(popup,1206),1207)
                        def optional_step_complete():
                            text=c.create_unicode_buffer(64)
                            user.SendMessageW(count,0x000d,len(text),c.addressof(text))
                            return text.value=='3 of 4 steps complete'
                        wait(optional_step_complete)
                        ui_image(2,8541)
                    if case=='preparation_settings':
                        inspect(root,'--busy','--invoke','1007')
                        settings=wait(lambda:(windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0])
                        actual=w.DWORD();assert user.GetWindowDisplayAffinity(settings,c.byref(actual)) and actual.value==0x11
                    if case=='preparation_lifecycle':
                        # Refresh held the focus and is disabled for the read: focus is parked
                        # on the strip, not dropped, and Tab still moves it (our own key message).
                        assert status_text().startswith('One-time setup') and 'Ctrl+Alt+O for Cancel' in status_text()
                        user.SendMessageW(root,0x8000+153,4,1014)
                        tip=next(h for h,_,_ in windows(app.pid,'tooltips_class32') if user.IsWindowVisible(h))
                        words=c.create_unicode_buffer(128)
                        user.SendMessageW(tip,0x000d,len(words),c.addressof(words))
                        assert words.value=='Minimize controls (Ctrl+Alt+O focuses Cancel)'
                        user.SendMessageW(root,0x8000+153,4,0)
                        assert not user.IsWindowEnabled(user.GetDlgItem(root,1005)) and focused()==root
                        user.PostMessageW(root,0x0100,0x09,0);wait(lambda:focused()==user.GetDlgItem(root,1013))
                        frame=w.RECT();assert user.GetWindowRect(popup,c.byref(frame))
                        assert user.SetWindowPos(popup,None,frame.left+8,frame.top+8,0,0,0x0015)
                        wait(lambda:prop(root,'OkuRead.App.PreparationComponent')==2)
                        moved=w.RECT();assert user.GetWindowRect(popup,c.byref(moved))
                        assert (moved.left,moved.top)==(frame.left+8,frame.top+8)
                    failed=case in ('preparation_failure','preparation_read_failure')
                    ready();assert bool(prop(root,'OkuReadLines.RefreshFailed'))==failed
                    if case=='preparation_narrow':ui_image(0,3252) # The narrow strip at 225 % text, after setup.
                    # Focus the person moved during setup stays put; untouched focus returns to Refresh.
                    if case in ('preparation_lifecycle','preparation_failure'):assert focused()==user.GetDlgItem(root,1013 if case=='preparation_lifecycle' else 1005)
                    if case=='preparation_failure':
                        ui_image(0,5003)
                        # The strip, and Read document's notice, say the same setup line (Opus, UI round 5).
                        assert status_text()=='Setup did not finish · Refresh to continue'
                        assert notice_line()=='Setup did not finish · Refresh to continue'
                    if case=='preparation_read_failure':
                        assert prop(root,'OkuRead.App.PreparationComponent')==prop(root,'OkuRead.App.PreparationComponents')
                        check_outcome(5052,'Read failed · Refresh to try again')
                    if case=='preparation_settings':
                        user.PostMessageW(settings,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                    if not failed:
                        assert prop(root,'OkuReadLines.Generation') and prop(root,'OkuRead.App.PreparationShows')==1
                        assert not prop(root,'OkuRead.App.PreparationOpen') and not windows(app.pid,'OkuReadPreparation-v1')
                        # Cached reads never reopen first-time preparation UI.
                        if case=='preparation_auto':
                            # Busy/Ready are published before finish_refresh
                            # arms the next timer. Observe that completion
                            # boundary instead of racing its final callback.
                            wait(lambda:prop(root,'OkuRead.App.AutoRefresh') and prop(root,'OkuRead.App.AutoArmed'),timeout=1)
                            assert prop(root,'OkuRead.App.ReadStarts')==1
                            wait(lambda:prop(root,'OkuRead.App.ReadStarts')==2);ready()
                        else:read();ready()
                        assert prop(root,'OkuRead.App.ReadStarts')==2 and prop(root,'OkuRead.App.PreparationShows')==1
                        if case=='preparation_auto':close_overlay();assert not prop(root,'OkuRead.App.AutoArmed')
            assert not prop(root,'OkuRead.App.PreparationOpen') and not windows(app.pid,'OkuReadPreparation-v1')
            ipc.event('native_preparation_lifecycle',passed=True,case=case,generated_only=True,capture_used=False)
        elif preload:
            if case=='preload_disabled':
                time.sleep(.15)
                assert not prop(root,'OkuRead.App.WorkerPid') and not prop(root,'OkuRead.App.PreloadStarts')
                user.SendMessageW(root,0x8000+150,2105,0)
                assert prop(root,'OkuRead.App.KeepModels')
            if case in ('preload_cancel','preload_quit','preload_preference','preload_read'):
                wait(lambda:prop(root,'OkuRead.App.PreloadState')==1 and prop(root,'OkuRead.App.WorkerPid'))
                assert not prop(root,'OkuRead.App.ReadStarts') and not prop(root,'OkuReadLines.Generation')
                if case=='preload_cancel':
                    began_close=time.monotonic();close_overlay()
                    wait(lambda:prop(root,'OkuRead.App.PreloadState')==4 and not prop(root,'OkuRead.App.WorkerPid'),timeout=2)
                    assert time.monotonic()-began_close<2
                    user.SendMessageW(root,0x8000+150,2102,0);read();ready();inspect(root,blob=oracle)
                elif case=='preload_preference':
                    user.SendMessageW(root,0x8000+150,2105,0)
                    wait(lambda:prop(root,'OkuRead.App.PreloadState')==4 and not prop(root,'OkuRead.App.WorkerPid'),timeout=2)
                    assert not prop(root,'OkuRead.App.KeepModels')
                    user.SendMessageW(root,0x8000+150,2105,0)
                    wait(lambda:prop(root,'OkuRead.App.PreloadState')==2 and prop(root,'OkuRead.App.ModelsPreloaded'))
                    assert prop(root,'OkuRead.App.PreloadStarts')==2 and not prop(root,'OkuRead.App.ReadStarts')
                    read();ready();inspect(root,blob=oracle)
                elif case=='preload_read':
                    pid=prop(root,'OkuRead.App.WorkerPid');read();ready();inspect(root,blob=oracle)
                    assert prop(root,'OkuRead.App.WorkerPid')==pid and prop(root,'OkuRead.App.PreloadStarts')==1
                    assert prop(root,'OkuRead.App.ReadStarts')==1
                # preload_quit reaches the common Quit below while loading.
            else:
                wanted=3 if case in ('preload_failure','preload_deadline') else 2
                wait(lambda:prop(root,'OkuRead.App.PreloadState')==wanted and prop(root,'OkuRead.App.PreloadAnnounced')==wanted)
                assert not prop(root,'OkuRead.App.ReadStarts') and not prop(root,'OkuReadLines.Generation')
                assert not prop(root,'OkuReadLines.Busy') and prop(root,'OkuRead.App.PreloadStarts')==1
                pid=prop(root,'OkuRead.App.WorkerPid')
                assert bool(pid)==(case!='preload_deadline')
                time.sleep(.08);assert prop(root,'OkuRead.App.PreloadStarts')==1
                read();ready();inspect(root,blob=oracle)
                if pid:assert prop(root,'OkuRead.App.WorkerPid')==pid
                if wanted==2:assert prop(root,'OkuRead.App.ModelsPreloaded')
                if case=='preload_success':
                    close_overlay();assert prop(root,'OkuRead.App.WorkerPid')==pid
                    user.SendMessageW(root,0x8000+150,2102,0);read();ready();inspect(root,blob=oracle)
            ipc.event('native_preload_lifecycle',passed=True,case=case,private_desktop=True,capture_used=False)
        elif case=='startup':
            assert len([x for x in windows(app.pid) if user.IsWindowVisible(x[0]) and x[2].startswith('OkuRead')])==1
            assert not user.IsWindowVisible(user.GetDlgItem(root,1012))
            affinity=w.DWORD()
            assert user.GetWindowDisplayAffinity(root,c.byref(affinity)) and affinity.value==0x11
        elif case=='startup_disk':
            time.sleep(.3)
            assert prop(root,'OkuRead.App.StartedAtSignIn') and not prop(root,'OkuRead.App.WorkerPid')
            assert not prop(root,'OkuRead.App.PreloadStarts') and not prop(root,'OkuRead.App.ModelMemoryBytes')
            assert not prop(root,'OkuRead.App.AutoRefresh') and not user.IsWindowVisible(root)
            duplicate=job.start(command,stdout=sp.PIPE,stderr=sp.PIPE)
            duplicate.wait(timeout=5);assert duplicate.returncode==0
            time.sleep(.1);assert not user.IsWindowVisible(root) and not prop(root,'OkuRead.App.WorkerPid')
            manual=job.start([arg for arg in command if arg!='--startup'],stdout=sp.PIPE,stderr=sp.PIPE)
            manual.wait(timeout=5);assert manual.returncode==0
            wait(lambda:user.IsWindowVisible(root))
            assert not prop(root,'OkuRead.App.WorkerPid') and not prop(root,'OkuRead.App.ReadStarts')
            inspect(root,'--main-only');read();ready();inspect(root,blob=oracle)
            assert prop(root,'OkuRead.App.WorkerPid') and prop(root,'OkuRead.App.ReadStarts')==1
            ipc.event('native_startup_disk',passed=True,no_preload=True,quiet_duplicate=True,worker_starts_on_read_only=True,real_startup_key_modified=False)
        elif case=='settings_startup':
            read();ready();generation=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
            inspect(root,'--invoke','1007');wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
            popup=(windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0]
            inspect(root,'--settings');option=user.GetDlgItem(popup,1108)
            def startup_feedback(expected):
                hint=user.GetDlgItem(popup,1111)
                assert hint and user.IsWindowVisible(hint)
                user.GetWindowTextW.argtypes=[w.HWND,w.LPWSTR,c.c_int]
                value=c.create_unicode_buffer(160)
                def read_feedback():
                    user.GetWindowTextW(hint,value,len(value))
                    return value.value==expected
                wait(read_feedback)
                option_box,hint_box=w.RECT(),w.RECT()
                assert user.GetWindowRect(user.GetDlgItem(popup,1108),c.byref(option_box))
                assert user.GetWindowRect(hint,c.byref(hint_box))
                # The setting row reaches past its text so the focus ring clears it;
                # the hint lines up with the row's text, directly below the row.
                assert option_box.left<=hint_box.left<=option_box.left+(option_box.right-option_box.left)//4 and hint_box.top>=option_box.bottom
            startup_feedback('When on, OkuRead starts in the tray at sign-in. Models load on the first read.')
            assert user.SendMessageW(option,0x00f0,0,0)==0
            inspect(root,'--toggle','1108');wait(lambda:prop(root,'OkuRead.App.StartWithWindows'))
            startup_feedback('Start with Windows is on. OkuRead starts in the tray at your next sign-in.')
            assert prop(root,'OkuRead.App.SettingsOpen');ui_image(1,16101)
            user.SetPropW(root,'OkuRead.Test.FailStartup',1)
            inspect(root,'--toggle','1108')
            startup_feedback('Could not change Start with Windows. It is still on.');ui_image(1,16102)
            assert prop(root,'OkuRead.App.StartWithWindows') and user.SendMessageW(option,0x00f0,0,0)==1
            user.SetPropW(root,'OkuRead.Test.FailStartup',None)
            user.SendMessageW(popup,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
            inspect(root,'--invoke','1007');wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
            popup=(windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0]
            assert user.SendMessageW(user.GetDlgItem(popup,1108),0x00f0,0,0)==1
            inspect(root,'--toggle','1108');wait(lambda:not prop(root,'OkuRead.App.StartWithWindows'))
            startup_feedback('Start with Windows is off.');ui_image(1,16103)
            inspect(root,'--settings-keys');assert not prop(root,'OkuRead.App.StartWithWindows')
            assert prop(root,'OkuReadLines.Generation')==generation and prop(root,'OkuRead.App.ReadStarts')==starts
            ipc.event('native_startup_setting',passed=True,failed_write_reverts=True,snapshot_retained=True,real_startup_key_modified=False)
        elif case=='composition_barrier':
            flush_log=[]
            def completed_after(previous,flushes):
                wait(lambda:prop(root,'OkuReadLines.Generation')>previous and not prop(root,'OkuReadLines.Busy') and
                     prop(root,'OkuRead.Latency.Generation')==prop(root,'OkuReadLines.Generation'))
                assert not prop(root,'OkuRead.Latency.UIFlushCalls')
                assert prop(root,'OkuRead.Latency.CaptureBarrierCalls')==1 and prop(root,'OkuRead.Latency.CaptureBarrierPassed')==1
                assert prop(root,'OkuRead.Latency.BeforeReadUs')>=prop(root,'OkuRead.Latency.DocumentHideUs')+prop(root,'OkuRead.Latency.CaptureBarrierUs')
                assert prop(root,'OkuRead.Latency.PreflightUs')>=prop(root,'OkuRead.Latency.HideUs')
                actual=prop(root,'OkuRead.Latency.CaptureBarrierFlushes');flush_log.append(actual)
                if actual!=flushes:ipc.event('composition_barrier_mismatch',read=len(flush_log),flushes=actual,expected=flushes,last_exposure_source=prop(root,'OkuRead.Latency.CaptureExposureSource'))
                assert actual==flushes
            def generation_now():return prop(root,'OkuReadLines.Generation')
            # The normal barrier is after document teardown, and successful
            # generation publication includes its broker result handoff. The
            # first read of a process always flushes composition; a later read
            # flushes only after an own window may have been composed without
            # capture exclusion.
            read();completed_after(0,1);inspect(root,blob=oracle)
            read();completed_after(generation_now(),0);inspect(root,blob=oracle)
            # Settings drop-downs are not excluded windows: one flush follows.
            inspect(root,'--invoke','1007');wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
            popup=(windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0];assert popup
            user.SendMessageW(popup,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
            read();completed_after(generation_now(),1)
            read();completed_after(generation_now(),0)
            # Alt+F4 (posted to the focused combo box, as the keyboard delivers it),
            # SC_CLOSE and WM_CLOSE take the one close path that Escape takes:
            # Settings is destroyed, focus returns to More, reads are accepted,
            # and the next read flushes once.
            for close_kind,close in (('alt_f4',None),('sc_close',(0x0112,0xF060)),('wm_close',(0x0010,0))):
                inspect(root,'--invoke','1007');wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
                popup=(windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0];assert popup
                if close is None:user.PostMessageW(user.GetDlgItem(popup,1101),0x0104,0x73,0x203E0001) # WM_SYSKEYDOWN VK_F4, Alt down
                else:user.PostMessageW(popup,close[0],close[1],0)
                wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                assert not windows(app.pid,'OkuReadSettings-v1') and not user.IsWindow(popup),close_kind
                assert prop(root,'OkuRead.App.SettingsFocus')==1007 and user.IsWindowVisible(root),close_kind
                read();completed_after(generation_now(),1)
                read();completed_after(generation_now(),0)
            # Screenshot testing leaves our windows capturable between reads:
            # every read flushes, and so does the first read after it ends.
            user.SendMessageW(root,0x8000+150,2106,0)
            for _ in range(2):read();completed_after(generation_now(),1)
            user.SendMessageW(root,0x8000+150,2106,0)
            read();completed_after(generation_now(),1)
            read();completed_after(generation_now(),0);inspect(root,blob=oracle)
            # From here on the reading document stays open.
            generation=prop(root,'OkuReadLines.Generation');doc=document()
            starts=prop(root,'OkuRead.App.ReadStarts')
            user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1)
            activate();user.SendMessageW(root,0x8000+150,2101,0)
            wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
            assert prop(root,'OkuRead.App.ReadStarts')==starts
            assert prop(root,'OkuReadLines.Generation')==generation
            assert not user.IsWindow(doc[0])
            assert prop(root,'OkuRead.Latency.CaptureBarrierCalls')==1 and not prop(root,'OkuRead.Latency.CaptureBarrierPassed')
            inspect(root,blob=oracle)
            restored=document();inspect(root,'--document-pid',str(restored[1]),blob=oracle)
            user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
            # Read document is reached through Settings, so this read flushes;
            # a failed barrier itself records no new composition.
            read();completed_after(generation,1);inspect(root,blob=oracle)
            # Every reading-document teardown is recorded (its system menu is not
            # excluded and is reported asynchronously), so a read with it open flushes.
            read();completed_after(generation_now(),1)
            # The reading document's own system menu is reported to the owner.
            document();read();completed_after(generation_now(),1)
            shown=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')==generation_now()])[0]
            # Every reading-document teardown is recorded (its system menu is not
            # excluded and is reported asynchronously), so a read with it open flushes.
            read();completed_after(generation_now(),1)
            shown=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')==generation_now()])[0]
            user.SendMessageW(shown[0],0x0211,0,0);user.SendMessageW(shown[0],0x0212,0,0) # WM_ENTERMENULOOP / WM_EXITMENULOOP
            read();completed_after(generation_now(),1)
            ipc.event('native_capture_barrier',passed=True,ui_flushes=0,broker_barriers=1,flush_sequence=flush_log,
                      failed_barrier_dispatches=0,document_destroyed_before_failure=True,
                      previous_snapshot_retained=True,recovery_exact=True,private_desktop=True,capture_used=False)
        elif case=='composition_close':
            # Deliberately hold the broker boundary. Close must never wait on
            # it, submit capture, or resurrect a generation after it returns.
            user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',400)
            activate();user.SendMessageW(root,0x8000+150,2101,0)
            wait(lambda:prop(root,'OkuRead.Test.CaptureBarrierEntered'))
            close_started=time.perf_counter_ns();close_overlay()
            close_ms=(time.perf_counter_ns()-close_started)/1e6
            assert close_ms<250
            time.sleep(.55)
            assert not prop(root,'OkuRead.App.ReadStarts') and not prop(root,'OkuReadLines.Generation')
            assert not user.IsWindowVisible(root)
            user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',None)
            user.SendMessageW(root,0x8000+150,2102,0);read();ready();inspect(root,blob=oracle)
            ipc.event('native_capture_barrier_close',passed=True,close_ms=round(close_ms,3),
                      barrier_delay_ms=400,late_capture_dispatches=0,reopened_exact=True,
                      private_desktop=True,capture_used=False)
        elif case=='cancel_residency':
            activate();user.SendMessageW(root,0x8000+150,2101,0)
            before=wait(lambda:prop(root,'OkuRead.Test.BeforeSend'));pid=prop(root,'OkuRead.App.WorkerPid');assert pid
            user.SendMessageW(root,0x0312,1,0)
            wait(lambda:not prop(root,'OkuReadLines.Busy'),timeout=2)
            assert not user.IsWindowVisible(root) and prop(root,'OkuRead.App.WorkerPid')==pid and not prop(root,'OkuRead.App.ReadStarts')
            user.SendMessageW(root,0x8000+150,2102,0);read(invoke=False)
            wait(lambda:prop(root,'OkuRead.Test.WorkerDone')>before)
            user.SendMessageW(root,0x0312,1,0)
            wait(lambda:not prop(root,'OkuReadLines.Busy'),timeout=2)
            assert not user.IsWindowVisible(root) and prop(root,'OkuRead.App.WorkerPid')==pid
            user.SendMessageW(root,0x8000+150,2102,0);read(invoke=False);ready()
            assert prop(root,'OkuRead.App.WorkerPid')==pid and not prop(root,'OkuReadLines.RefreshFailed')
            inspect(root,blob=oracle)
            ipc.event('native_cancel_residency',passed=True,cancel_before_send=True,cancel_during_decode=True,same_worker=True,private_desktop=True,capture_used=False)
        elif case.startswith('pause_'):
            planes='OkuReadSourceLineDrawing-v1';hosts='OkuReadSourceReadingBlock-v1'
            image_serial=2000
            def pause_image():
                nonlocal image_serial
                if images and case=='pause_ready':
                    image_serial+=1
                    user.SetPropW(root,'OkuRead.Test.ImageSaved',None);user.SendMessageW(root,0x8000+153,0,image_serial);assert prop(root,'OkuRead.Test.ImageSaved')
            def no_text():
                return not windows(app.pid,planes) and not windows(app.pid,hosts) and not prop(root,'OkuRead.App.DocumentWords')
            def pause():
                user.SendMessageW(root,0x0111,1013,0)
                wait(lambda:prop(root,'OkuRead.App.Paused') and no_text())
                assert user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Busy') and not prop(root,'OkuRead.App.AutoArmed')
                pause_image()
            def resume():
                user.SendMessageW(root,0x0111,1013,0)
                wait(lambda:not prop(root,'OkuRead.App.Paused'))
                pause_image()
            if case=='pause_busy':
                user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',400)
                read();wait(lambda:prop(root,'OkuRead.Test.CaptureBarrierEntered'))
                pause();starts=prop(root,'OkuRead.App.ReadStarts')
                time.sleep(.55)
                assert no_text() and not prop(root,'OkuReadLines.Generation') and prop(root,'OkuRead.App.ReadStarts')==starts
                user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',None)
                resume();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                inspect(root,blob=oracle)
            elif case in ('pause_empty','pause_publication'):
                if case=='pause_publication':read();wait(lambda:prop(root,'OkuRead.App.Paused') and no_text())
                else:pause()
                starts=prop(root,'OkuRead.App.ReadStarts');time.sleep(.2)
                assert prop(root,'OkuRead.App.ReadStarts')==starts and not prop(root,'OkuReadLines.Generation')
                activate();resume();ready();assert prop(root,'OkuReadLines.Generation')
                assert prop(root,'OkuRead.App.ReadStarts')==starts+1
                inspect(root,blob=oracle)
            else:
                read();ready()
                # The read was started from the focused Refresh: focus is back on it.
                if case=='pause_ready':assert focused()==user.GetDlgItem(root,1005)
                inspect(root,blob=oracle)
                generation=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
                if case=='pause_ready':
                    # Keep a real stock provider across Pause; a hidden provider
                    # would still expose its annotation, so it must be retired.
                    user.SetPropW(root,'OkuRead.Probe.OverlayHeld',None);user.SetPropW(root,'OkuRead.Probe.Check',None)
                    holder=job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--hold-overlay','retired'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
                    holder.stdin.write(oracle);holder.stdin.close();holder.stdin=None
                    wait(lambda:prop(root,'OkuRead.Probe.OverlayHeld'))
                    doc=document()
                elif case=='pause_text_off':inspect(root,'--toggle','1010')
                elif case in ('pause_auto','pause_settings'):inspect(root,'--toggle','1009')
                pause();frozen=prop(root,'OkuRead.App.ReadStarts')
                wait(lambda:not windows(kind='OkuReadNativeDocument-v1'),timeout=4)
                if case=='pause_ready':
                    user.SetPropW(root,'OkuRead.Probe.Check',1);output,errors=holder.communicate(timeout=10)
                    assert holder.returncode==0 and not errors and b'native_overlay_held_element' in output
                    inspect(root,'--invoke','1006');assert not windows(kind='OkuReadNativeDocument-v1')
                    ui_image(0,2101) # Paused, after Read document was asked for: where focus is.
                    assert status_text()=='Paused · Resume to read' and focused()==user.GetDlgItem(root,1013)
                if case=='pause_settings':
                    inspect(root,'--invoke','1007');wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
                    user.SendMessageW(root,0x8000+150,2112,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                time.sleep(.4)
                assert no_text() and prop(root,'OkuRead.App.ReadStarts')==frozen
                if case in ('pause_auto','pause_settings'):
                    assert prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoRetention')
                if case=='pause_auto':
                    ticks=prop(root,'OkuRead.App.AutoTicks');resume();wait(lambda:prop(root,'OkuRead.App.AutoTicks')>ticks and not prop(root,'OkuReadLines.Busy'))
                    pause();assert prop(root,'OkuRead.App.AutoRefresh')
                    inspect(root,'--toggle','1009');assert not prop(root,'OkuRead.App.AutoRefresh')
                    frozen=prop(root,'OkuRead.App.ReadStarts');resume();time.sleep(.4)
                    assert prop(root,'OkuRead.App.ReadStarts')==frozen and not prop(root,'OkuRead.App.AutoArmed')
                elif case=='pause_settings':
                    close_overlay();user.SendMessageW(root,0x8000+150,2102,0)
                    assert not prop(root,'OkuRead.App.Paused') and not prop(root,'OkuRead.App.AutoRefresh')
                    read();ready();inspect(root,blob=oracle)
                else:
                    if case=='pause_ready':
                        # Alt+P is the way back as well (our own key message; no input is sent).
                        user.PostMessageW(user.GetDlgItem(root,1013),0x0106,ord('p'),0x20000000);wait(lambda:not prop(root,'OkuRead.App.Paused'))
                        assert prop(root,'OkuReadLines.Generation')==generation and prop(root,'OkuRead.App.ReadStarts')==starts
                        pause()
                    resume();assert prop(root,'OkuReadLines.Generation')==generation and prop(root,'OkuRead.App.ReadStarts')==starts
                    inspect(root,blob=oracle)
                    if case=='pause_text_off':
                        assert not prop(root,'OkuRead.App.ShowText') and not [x for x in windows(app.pid,planes) if user.IsWindowVisible(x[0])]
                        assert [x for x in windows(app.pid,hosts) if user.IsWindowVisible(x[0])]
                        for _ in range(12):
                            pause();resume()
                            assert prop(root,'OkuReadLines.Generation')==generation and prop(root,'OkuRead.App.ReadStarts')==starts
                            assert not [x for x in windows(app.pid,planes) if user.IsWindowVisible(x[0])]
                        inspect(root,blob=oracle)
                    else:
                        restored=document();inspect(root,'--document-pid',str(restored[1]),blob=oracle)
                        # Explicit Refresh from Pause resumes and keeps the old
                        # snapshot if capture exclusion fails.
                        pause();user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1)
                        activate();user.SendMessageW(root,0x8000+150,2101,0)
                        wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
                        user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
                        assert not prop(root,'OkuRead.App.Paused') and prop(root,'OkuReadLines.Generation')==generation
                        inspect(root,blob=oracle)
            ipc.event('native_pause_resume',passed=True,case=case,private_desktop=True,capture_used=False)
        elif case.startswith('failure_layout_'):
            assert prop(root,'OkuReadLines.ControlScalePercent')==int(scale)
            layout=[]
            for cause in range(14):
                for kept in (False,True):
                    user.SendMessageW(root,0x8000+169,cause,kept)
                    rows=prop(root,'OkuRead.Test.FailureRows') or 0
                    layout.append((cause,kept,rows))
                    if cause==5 and kept and case=='failure_layout_200':
                        ui_image(0,9620)
            ipc.event('native_failure_layout',scale=int(scale),work_width=int(work[0]),rows=layout)
            assert all(rows>0 for _,_,rows in layout), layout
            if case!='failure_layout_narrow':
                assert all(rows<=2 for _,_,rows in layout), layout
            assert not prop(root,'OkuRead.App.ReadStarts')
        elif case in ('document_place','document_empty','read_problems','read_problems_large'):
            # Read document keeps the reader's place for the same snapshot, and a
            # read that ends with no text keeps the window open (Opus, round 4).
            # Caret, scroll and clicks are our own messages to OkuRead's windows.
            EM_GETSEL,EM_SETSEL,EM_FIRSTVISIBLE,EM_LINESCROLL,EM_LINEINDEX=0x00b0,0x00b1,0x00ce,0x00b6,0x00bb
            def doc_windows():return [x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')]
            def edit_of(doc):return user.GetDlgItem(doc[0],1001)
            def place(doc):
                e=edit_of(doc);return user.SendMessageW(e,EM_GETSEL,0,0)&0xffff,user.SendMessageW(e,EM_FIRSTVISIBLE,0,0)
            def title(doc):t=c.create_unicode_buffer(512);user.GetWindowTextW(doc[0],t,512);return t.value
            # The document's own Refresh button, posted at once: the owner takes a document's
            # requests from before its window shows (UI round 4), so no wait is needed.
            def doc_refresh(doc):user.PostMessageW(doc[0],0x0111,1005,0)
            def replaced(old):return wait(lambda:[x for x in doc_windows() if x[1]!=old[1]])[0]
            def failed_read():wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
            def starts():return prop(root,'OkuRead.Test.DocumentStarts')
            def pause():user.SendMessageW(root,0x0111,1013,0);wait(lambda:prop(root,'OkuRead.App.Paused') and not doc_windows())
            def settled():wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.Ready'))
            def resume():user.SendMessageW(root,0x0111,1013,0);wait(lambda:not prop(root,'OkuRead.App.Paused'))
            if case=='document_place':
                read();ready();doc=document();generation=prop(root,'OkuReadLines.Generation')
                # RichEdit lays out long text in the background. The document holds one
                # paragraph per reading group (round 7), so the dense grid is 16 wrapped
                # column paragraphs; take places at three and two fifths of its laid-out lines.
                e=edit_of(doc)
                def laid_out():
                    a=user.SendMessageW(e,0x00ba,0,0);time.sleep(.25);b=user.SendMessageW(e,0x00ba,0,0)
                    return b if a==b and b>=60 else 0
                lines=wait(laid_out);far,near=lines*3//5,lines*2//5
                caret=wait(lambda:max(0,user.SendMessageW(e,EM_LINEINDEX,far,0)))
                user.SendMessageW(e,EM_SETSEL,caret,caret);user.SendMessageW(e,EM_LINESCROLL,0,far-20-user.SendMessageW(e,EM_FIRSTVISIBLE,0,0))
                assert place(doc)==(caret,far-20)
                doc_image(doc,7301,'caret and scroll moved')
                # A place left alone is reported by the document's settle timer.
                wait(lambda:prop(root,'OkuRead.Test.PlaceCaret')==caret+1)
                # Move again and press Refresh in the document at once, well inside the
                # settle timer: the document reports the new place itself, once, before
                # the refresh request, so the failed read reopens it where the person was.
                caret=user.SendMessageW(e,EM_LINEINDEX,near,0);assert caret>0
                reports=prop(root,'OkuRead.Test.PlaceReports');read_starts=prop(root,'OkuRead.App.ReadStarts')
                user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1)
                user.SendMessageW(e,EM_SETSEL,caret,caret);user.SendMessageW(e,EM_LINESCROLL,0,near-20-user.SendMessageW(e,EM_FIRSTVISIBLE,0,0))
                kept=place(doc);assert kept==(caret,near-20);doc_refresh(doc);failed_read()
                user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
                again=replaced(doc);assert prop(again[0],'OkuRead.Document.Stale') and prop(root,'OkuReadLines.Generation')==generation
                assert prop(root,'OkuRead.Test.PlaceCaret')==caret+1 and prop(root,'OkuRead.Test.PlaceReadStarts')==read_starts+1
                wait(lambda:place(again)==kept);doc_image(again,7302,'after a failed refresh')
                # Closing the old window sent nothing more: its place was already reported.
                assert prop(root,'OkuRead.Test.PlaceReports')==reports+1
                # Pause hides it; Resume brings it back at the same place.
                pause();resume();back=replaced(again);wait(lambda:place(back)==kept)
                doc_image(back,7303,'after Resume')
                # Close while paused forgets it: a later Pause and Resume opens nothing.
                pause();close_overlay();user.SendMessageW(root,0x8000+150,2102,0);read();ready()
                time.sleep(.3);assert not doc_windows()
                pause();resume();time.sleep(.6);assert not doc_windows()
                # Read document asked for while paused opens on Resume.
                pause();user.SendMessageW(root,0x0111,1006,0);time.sleep(.3)
                assert not doc_windows() and status_text()=='Paused · Resume to read'
                resume();doc=wait(lambda:doc_windows())[0];inspect(root,'--document-pid',str(doc[1]),blob=oracle)
                # Refresh while paused: no document process starts in front of the
                # read; the document opens once, with the result, at the top.
                pause();before=starts()
                user.SetPropW(root,'OkuRead.Test.CaptureBarrierEntered',None);user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',300)
                old_generation=prop(root,'OkuReadLines.Generation')
                activate();user.SendMessageW(root,0x8000+150,2101,0)
                wait(lambda:prop(root,'OkuRead.Test.CaptureBarrierEntered'))
                assert starts()==before and not doc_windows()
                user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',None)
                wait(lambda:prop(root,'OkuReadLines.Generation')!=old_generation and not prop(root,'OkuReadLines.Busy'))
                fresh=wait(lambda:doc_windows())[0];assert starts()==before+1 and place(fresh)==(0,0)
                inspect(root,'--document-pid',str(fresh[1]),blob=oracle)
                ipc.event('native_document_place',passed=True,caret=caret,first_line=kept[1],failed_refresh_kept=True,resume_kept=True,
                          close_while_paused_forgot=True,paused_refresh_document_starts=1,private_desktop=True,capture_used=False)
            elif case in ('read_problems','read_problems_large'):
                # A failed read names its cause and the step that helps, the same in
                # the strip, its speech and Read document (Opus, UI round 5). The
                # generated worker fails with the real worker's own messages (1-4)
                # or exits as a worker without the NVIDIA driver does (5).
                lines={1:'Not read: no working NVIDIA GPU · install or update the NVIDIA driver, then Refresh',
                       2:'Not read: a monitor is not on the NVIDIA GPU · connect it to the NVIDIA GPU, then Refresh',
                       3:'Not read: not enough free GPU memory · close a GPU-heavy app, then Refresh',
                       4:'Not read: the display changed · Refresh to read again'}
                lines[5]=lines[1]
                def kept(line):cause,step=line.split(' · ',1);return cause+' · earlier text kept · '+step
                def summary_of(doc):t=c.create_unicode_buffer(512);user.GetWindowTextW(user.GetDlgItem(doc[0],1007),t,512);return t.value
                base=9500 if case=='read_problems' else 9550
                # No earlier text: the strip says why, and Read document's notice repeats it.
                for reason in (1,2,3,4,5):
                    user.SetPropW(root,'OkuRead.Test.FailReason',reason);read();failed_read()
                    assert not prop(root,'OkuReadLines.Generation') and status_text()==lines[reason],(reason,status_text())
                    assert user.IsWindowEnabled(user.GetDlgItem(root,1005)) # Refresh stays available.
                    ui_status('read problem %d, no earlier text'%reason);ui_image(0,base+reason)
                notice=document();assert prop(notice[0],'OkuRead.Document.NoText') and document_body(notice)==lines[5]
                # The title names the cause too (Opus, UI round 6).
                assert title(notice).startswith('OkuRead — Read document — Not read: no working NVIDIA GPU, no earlier text') and ' — Failed at ' in title(notice),title(notice)
                doc_image(notice,base+6,'no NVIDIA driver, no earlier text')
                # A read that works replaces the notice with text.
                user.SetPropW(root,'OkuRead.Test.FailReason',None);doc_refresh(notice)
                doc=wait(lambda:[x for x in doc_windows() if not prop(x[0],'OkuRead.Document.NoText') and prop(x[0],'OkuRead.Document.Generation')==prop(root,'OkuReadLines.Generation')])[0]
                inspect(root,'--document-pid',str(doc[1]),blob=oracle);generation=prop(root,'OkuReadLines.Generation')
                # Later failures keep the earlier text. The document's summary line is
                # the strip's line word for word, and a new cause replaces the old one.
                for reason in (3,2):
                    # RefreshFailed is still set from the previous failure: wait for this one's line.
                    user.SetPropW(root,'OkuRead.Test.FailReason',reason);doc_refresh(doc)
                    wait(lambda:status_text()==kept(lines[reason]));failed_read()
                    assert prop(root,'OkuReadLines.Generation')==generation
                    doc=replaced(doc);assert prop(doc[0],'OkuRead.Document.Stale')
                    wait(lambda:summary_of(doc).split('\r\n')[0]==kept(lines[reason]))
                    ui_status('read problem %d, earlier text kept'%reason);ui_image(0,base+10+reason)
                    doc_image(doc,base+20+reason,'read problem %d, earlier text kept'%reason)
                # A failure with no named cause keeps the plain line everywhere.
                plain='Read failed · earlier text kept · Refresh to try again'
                user.SetPropW(root,'OkuRead.Test.FailReason',None);user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1);doc_refresh(doc)
                wait(lambda:status_text()==plain);failed_read()
                user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
                doc=replaced(doc);wait(lambda:summary_of(doc).split('\r\n')[0]==plain)
                # Refresh after the cause is gone reads normally.
                doc_refresh(doc);wait(lambda:prop(root,'OkuReadLines.Generation')>generation and not prop(root,'OkuReadLines.Busy'))
                assert status_text().startswith('Ready · ');inspect(root,blob=oracle)
                ipc.event('native_read_problems',passed=True,causes=5,document_repeats_strip=True,refresh_enabled=True,
                          control_scale=225 if case=='read_problems_large' else 100,private_desktop=True,capture_used=False)
            else:
                read();ready();doc=document()
                # A read that finds nothing keeps Read document open, in the strip's words.
                user.SetPropW(root,'OkuRead.Test.EmptyRead',1);doc_refresh(doc)
                notice=wait(lambda:[x for x in doc_windows() if prop(x[0],'OkuRead.Document.NoText')])[0]
                assert not prop(root,'OkuReadLines.Generation') and status_text()=='No text found · Refresh to try again'
                assert document_body(notice)=='No text found · Refresh to try again' and 'no text found' in title(notice)
                inspect(root,'--document-pid',str(notice[1]),'--notice-text',status_text())
                doc_image(notice,7501,'a read that found no text')
                # Refresh from the notice reads again; text replaces the notice.
                user.SetPropW(root,'OkuRead.Test.EmptyRead',None);doc_refresh(notice)
                doc=wait(lambda:[x for x in doc_windows() if not prop(x[0],'OkuRead.Document.NoText') and prop(x[0],'OkuRead.Document.Generation')==prop(root,'OkuReadLines.Generation')])[0]
                inspect(root,'--document-pid',str(doc[1]),blob=oracle)
                # Read document after a read that found nothing opens the notice,
                # rather than saying that nothing was read.
                close_overlay();user.SendMessageW(root,0x8000+150,2102,0)
                user.SetPropW(root,'OkuRead.Test.EmptyRead',1);read();settled();time.sleep(.3);assert not doc_windows()
                notice=document(invoke=False);assert prop(notice[0],'OkuRead.Document.NoText')
                assert status_text()=='No text found · Refresh to try again'
                # A failed read with no earlier text says so in the same window.
                user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1);doc_refresh(notice);failed_read()
                user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
                failed=replaced(notice);assert prop(failed[0],'OkuRead.Document.NoText')
                assert document_body(failed)==status_text() and status_text().endswith('Refresh to try again')
                # The title names the cause in the strip's words.
                assert status_text().split(' · ')[0]+', no earlier text' in title(failed),(title(failed),status_text())
                doc_image(failed,7502,'a failed read with no earlier text')
                # Read document while the first read runs opens with its result.
                user.SetPropW(root,'OkuRead.Test.EmptyRead',None);close_overlay();user.SendMessageW(root,0x8000+150,2102,0)
                user.SetPropW(root,'OkuRead.Test.CaptureBarrierEntered',None);user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',300)
                activate();user.SendMessageW(root,0x8000+150,2101,0);wait(lambda:prop(root,'OkuRead.Test.CaptureBarrierEntered'))
                user.SendMessageW(root,0x0111,1006,0)
                assert status_text()=='Reading the screen · Read document opens when done' and not doc_windows()
                user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',None);ready()
                doc=wait(lambda:doc_windows())[0];assert prop(doc[0],'OkuRead.Document.Generation')==prop(root,'OkuReadLines.Generation')
                inspect(root,'--document-pid',str(doc[1]),blob=oracle)
                ipc.event('native_document_empty',passed=True,notice_kept_open=True,notice_on_request=True,failed_without_text=True,
                          opens_after_first_read=True,private_desktop=True,capture_used=False)
        elif case=='toolbar_states':
            def check_cursor(target,expected,hit=1): # HTCLIENT by default.
                user.SetPropW(root,'OkuRead.Test.HandCursor',None)
                user.SendMessageW(root,0x8000+184,target,hit | (0x0200<<16))
                assert prop(root,'OkuRead.Test.HandCursor')==(1 if expected else 2)
            inspect(root,'--toolbar','0','1','1');inspect(root,'--geometry')
            inspect(root,'--strip-keys')
            read();ready();inspect(root,blob=oracle)
            assert not prop(root,'OkuReadLines.ReadingTargets') and prop(root,'OkuRead.App.ShowText')
            host=windows(app.pid,'OkuReadSourceReadingBlock-v1')[0][0]
            word=user.GetDlgItem(host,0x10000);assert word
            check_cursor(host,False);check_cursor(word,False)
            inspect(root,'--toggle','1003');wait(lambda:prop(root,'OkuReadLines.ReadingTargets')==1)
            inspect(root,'--toolbar','0','0','1');inspect(root,blob=oracle)
            check_cursor(host,True);check_cursor(word,True);check_cursor(host,False,hit=2) # HTCAPTION
            inspect(root,'--toggle','1003');wait(lambda:not prop(root,'OkuReadLines.ReadingTargets'))
            check_cursor(word,False)
            inspect(root,'--toggle','1010');wait(lambda:not prop(root,'OkuRead.App.ShowText'))
            inspect(root,'--toolbar','0','1','0')
            inspect(root,'--toggle','1003');wait(lambda:prop(root,'OkuReadLines.ReadingTargets')==1)
            check_cursor(word,True)
            close_overlay()
            # Close restores defaults; the app stays available in the tray.
            user.SendMessageW(root,0x8000+150,2102,0);inspect(root,'--toolbar','0','1','1')
            assert not prop(root,'OkuReadLines.ReadingTargets') and prop(root,'OkuRead.App.ShowText')
            ipc.event('native_toolbar_states',passed=True,word_hand_cursor=True,private_desktop=True,capture_used=False)
        elif case=='show_text_off':
            def visible(kind):return [x[0] for x in windows(app.pid,kind) if user.IsWindowVisible(x[0])]
            planes='OkuReadSourceLineDrawing-v1';hosts='OkuReadSourceReadingBlock-v1'
            read();ready();inspect(root,blob=oracle)
            generation=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
            drawn=visible(planes);held=visible(hosts);assert drawn and held
            inspect(root,'--toggle','1010');wait(lambda:not visible(planes))
            ui_image(0,8101);ui_status('show text off')
            # Said so that "off" is not heard as "reading is off".
            assert status_text()=='Show text off · reading stays available'
            # Same windows, same text, no read: only the drawing planes changed.
            assert visible(hosts)==held and prop(root,'OkuRead.App.ReadStarts')==starts and prop(root,'OkuReadLines.Generation')==generation
            assert len(windows(app.pid,planes))==len(drawn) and prop(root,'OkuRead.App.Native')
            inspect(root,blob=oracle);inspect(root,'--wrong-text',blob=oracle,negative=True)
            doc=document();inspect(root,'--document-pid',str(doc[1]),blob=oracle)
            # Pass-through stays governed by Click through, with drawings off.
            inspect(root,'--toggle','1003');wait(lambda:prop(root,'OkuReadLines.ReadingTargets')==1);inspect(root,blob=oracle)
            inspect(root,'--toggle','1003');wait(lambda:not prop(root,'OkuReadLines.ReadingTargets'))
            # A failed capture hides everything, then restores by Show text.
            user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1)
            activate();user.SendMessageW(root,0x8000+150,2101,0)
            wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
            user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
            assert prop(root,'OkuReadLines.Generation')==generation and not visible(planes) and visible(hosts)
            inspect(root,blob=oracle)
            # A successful replacement keeps drawings off and the text exact.
            read();wait(lambda:prop(root,'OkuReadLines.Generation')>generation and not prop(root,'OkuReadLines.Busy'))
            assert not visible(planes) and visible(hosts);inspect(root,blob=oracle)
            inspect(root,'--toggle','1010');wait(lambda:len(visible(planes))==len(drawn))
            ui_status('show text on');assert status_text()=='Show text on'
            inspect(root,blob=oracle)
            ipc.event('native_show_text',passed=True,planes=len(drawn),hosts=len(held),private_desktop=True,capture_used=False)
        elif case in ('source_selection','source_deactivation'):
            # WM_ACTIVATE may have a null lParam when our strip gains focus.
            # Neither that nor a transition to another own window may erase
            # the external app selected on activation or deactivation.
            user.SendMessageW(root,0x0006,1 if case=='source_selection' else 0,source)
            user.SendMessageW(root,0x0006,1,0)
            user.SendMessageW(root,0x0006,1,root)
            inspect(root,'--invoke','1005')
            wait(lambda:prop(root,'OkuRead.App.ReadStarts')==1)
            ready();inspect(root,blob=oracle)
            assert not prop(root,'OkuReadLines.RefreshFailed')
            ipc.event('native_source_selection',passed=True,case=case,requests=1,
                      null_activation=True,private_desktop=True,capture_used=False)
        elif case=='refresh_no_selection':
            # Activate only OkuRead, as a click on its strip would. No other
            # app HWND is supplied: none is required for repeated Refresh.
            for request in (1,2,3):
                if request==3:
                    activate();assert user.DestroyWindow(source);source=None
                user.SendMessageW(root,0x0006,1,0)
                inspect(root,'--invoke','1005')
                wait(lambda:prop(root,'OkuRead.App.ReadStarts')==request);ready()
                assert user.IsWindowVisible(root) and not prop(root,'OkuReadLines.RefreshFailed')
                assert not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed')
                inspect(root,blob=oracle)
            time.sleep(3.2);assert prop(root,'OkuRead.App.ReadStarts')==3
            ipc.event('native_refresh_no_selection',passed=True,requests=3,automatic=False,
                      no_activation_hint=True,dead_hint_ignored=True,private_desktop=True,capture_used=False)
        elif case=='auto_no_selection':
            # Auto starts whole-screen reads even with no external app hint.
            inspect(root,'--toggle','1009');wait(lambda:prop(root,'OkuRead.App.AutoRefresh'))
            wait(lambda:prop(root,'OkuRead.App.ReadStarts')>=3)
            before=prop(root,'OkuRead.App.ReadStarts')
            user.SendMessageW(root,0x0111,1005,0)
            wait(lambda:prop(root,'OkuRead.App.ReadStarts')>=before+2)
            assert prop(root,'OkuRead.App.AutoRefresh')
            user.SendMessageW(root,0x8000+150,2113,0);ready()
            starts=prop(root,'OkuRead.App.ReadStarts');inspect(root,blob=oracle)
            time.sleep(.5);assert prop(root,'OkuRead.App.ReadStarts')==starts
            assert not prop(root,'OkuReadLines.RefreshFailed') and user.IsWindowVisible(root)
            ipc.event('native_auto_no_selection',passed=True,requests=starts,
                      manual_refresh_preserves_auto=True,private_desktop=True,capture_used=False)
        elif case=='refresh_no_selection_cancel':
            # The strip is temporarily hidden for capture without a hint.
            # Pause must bring it back, and Resume still needs no selection.
            inspect(root,'--invoke','1005');wait(lambda:prop(root,'OkuRead.App.ReadStarts')==1)
            assert prop(root,'OkuReadLines.Busy')
            user.SendMessageW(root,0x0111,1013,0)
            wait(lambda:prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy'))
            assert user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Generation')
            user.SendMessageW(root,0x0111,1013,0)
            wait(lambda:prop(root,'OkuRead.App.ReadStarts')==2)
            assert not prop(root,'OkuRead.App.Paused') and prop(root,'OkuReadLines.Busy')
            close_overlay();starts=prop(root,'OkuRead.App.ReadStarts')
            time.sleep(.4);assert prop(root,'OkuRead.App.ReadStarts')==starts and not prop(root,'OkuReadLines.Generation')
            ipc.event('native_refresh_no_selection_cancel',passed=True,requests=starts,
                      pause_restores_controls=True,late_results=0,private_desktop=True,capture_used=False)
        elif case=='auto_settings_drain':
            hotkey=lambda n:user.SendMessageW(root,0x0312,n,0)
            iterations=int(os.environ.get('OKUREAD_SETTINGS_STRESS_ITERATIONS','1'))
            assert 1<=iterations<=1000
            failures=0
            for iteration in range(iterations):
                hotkey(5);ready()
                user.SetPropW(root,'OkuRead.Test.CaptureDrainEntered',None)
                user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
                hotkey(6);wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                hotkey(4);wait(lambda:prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy'))
                hotkey(4)
                time.sleep(.14+(iteration%10)*.005)
                user.SendMessageW(root,0x0113,2,0) # Dispatch a due Auto tick while cancellation still drains.
                hotkey(9);wait(lambda:prop(root,'OkuRead.App.SettingsOpen') and not prop(root,'OkuReadLines.Busy'))
                frozen=prop(root,'OkuRead.App.ReadStarts')
                user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
                time.sleep(.3)
                failed=not prop(root,'OkuRead.App.SettingsOpen') or prop(root,'OkuRead.App.ReadStarts')!=frozen
                failures+=failed
                ipc.event('auto_settings_drain_iteration',iteration=iteration,failed=failed,starts=frozen,after=prop(root,'OkuRead.App.ReadStarts'),settings_open=prop(root,'OkuRead.App.SettingsOpen'))
                if prop(root,'OkuRead.App.AutoRefresh'):hotkey(6)
                hotkey(1)
            ipc.event('auto_settings_drain_summary',iterations=iterations,failures=failures)
            assert failures==0
        elif case in ('main_shortcuts','main_shortcuts_busy'):
            # Exercise the product WM_HOTKEY route, without registering global
            # chords or sending physical input on the owner's desktop.
            def hotkey(identifier):user.SendMessageW(root,0x0312,identifier,0)
            def visible(kind):return [x[0] for x in windows(app.pid,kind) if user.IsWindowVisible(x[0])]
            planes='OkuReadSourceLineDrawing-v1';hosts='OkuReadSourceReadingBlock-v1'
            inspect(root,'--shortcuts');inspect(root,'--toolbar','0','1','1')
            # A shortcut Windows refused is named nowhere: not in help, description, accelerator or title.
            for mask in (0,0x1fe,0x0aa,0x155):
                user.SendMessageW(root,0x8000+168,mask,1);inspect(root,'--shortcuts')
            user.SendMessageW(root,0x8000+168,0x1ff,1);inspect(root,'--shortcuts')
            hotkey(99);assert not prop(root,'OkuRead.App.ReadStarts') # Unknown ids do nothing.
            if case=='main_shortcuts_busy':
                activate();user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',400)
                hotkey(6) # Auto on; one read stops at the real preflight barrier.
                wait(lambda:prop(root,'OkuRead.Test.CaptureBarrierEntered'))
                assert prop(root,'OkuReadLines.Busy') and user.IsWindowEnabled(user.GetDlgItem(root,1005))
                hotkey(7);hotkey(8)
                assert user.SendMessageW(user.GetDlgItem(root,1003),0x00f0,0,0)==0
                assert user.SendMessageW(user.GetDlgItem(root,1010),0x00f0,0,0)==0
                hotkey(5) # Explicit Refresh supersedes automatic work, preserving Auto.
                assert prop(root,'OkuRead.App.AutoRefresh')
                hotkey(4) # Pause must revoke both requests before either can publish.
                wait(lambda:prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy'))
                assert not visible(hosts) and not visible(planes) and not prop(root,'OkuReadLines.Generation')
                inspect(root,'--shortcuts');inspect(root,'--toolbar','1','0','0')
                time.sleep(.6)
                assert not prop(root,'OkuReadLines.Generation') and not prop(root,'OkuRead.App.AutoArmed')
                user.SetPropW(root,'OkuRead.Test.CaptureBarrierDelay',None)
                hotkey(6);assert not prop(root,'OkuRead.App.AutoRefresh')
                hotkey(4);wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                assert not prop(root,'OkuRead.App.Paused')
                inspect(root,'--toolbar','0','0','0');inspect(root,blob=oracle)
                hotkey(1);wait(lambda:not user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Generation'))
                hotkey(2);inspect(root,'--toolbar','0','1','1')
            else:
                hotkey(5);wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                generation=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
                hotkey(4);wait(lambda:prop(root,'OkuRead.App.Paused') and not visible(hosts) and not visible(planes))
                inspect(root,'--shortcuts') # Resume name, same shortcut, no exposed OCR.
                hotkey(4);wait(lambda:visible(hosts) and not prop(root,'OkuRead.App.Paused'))
                assert prop(root,'OkuReadLines.Generation')==generation and prop(root,'OkuRead.App.ReadStarts')==starts
                spoken=prop(root,'OkuRead.App.StatusSpoken');changes=prop(root,'OkuRead.Test.ButtonChanges')
                hotkey(7);assert status_text()=='Click through off · Clicks on words'
                hotkey(8);assert status_text()=='Show text off · reading stays available'
                assert prop(root,'OkuReadLines.ReadingTargets') and not prop(root,'OkuRead.App.ShowText')
                assert not visible(planes) and visible(hosts)
                assert prop(root,'OkuRead.App.StatusSpoken')>=spoken+2 and prop(root,'OkuRead.Test.ButtonChanges')>=changes+2
                inspect(root,'--toolbar','0','0','0');inspect(root,blob=oracle)
                hotkey(5);wait(lambda:prop(root,'OkuReadLines.Generation')>generation and not prop(root,'OkuReadLines.Busy'))
                assert not prop(root,'OkuRead.App.AutoRefresh') and prop(root,'OkuReadLines.ReadingTargets') and not prop(root,'OkuRead.App.ShowText')
                hotkey(6);wait(lambda:prop(root,'OkuRead.App.AutoTicks')>=2)
                hotkey(4);wait(lambda:prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy'))
                assert prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed')
                inspect(root,'--toolbar','1','0','0');inspect(root,'--shortcuts')
                hotkey(4);ticks=prop(root,'OkuRead.App.AutoTicks');wait(lambda:prop(root,'OkuRead.App.AutoTicks')>ticks)
                hotkey(9);wait(lambda:prop(root,'OkuRead.App.SettingsOpen') and not prop(root,'OkuReadLines.Busy'))
                frozen=prop(root,'OkuRead.App.ReadStarts');time.sleep(.3);assert prop(root,'OkuRead.App.ReadStarts')==frozen
                inspect(root,'--settings')
                hotkey(6);assert not prop(root,'OkuRead.App.AutoRefresh')
                hotkey(9);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                inspect(root,'--toolbar','0','0','0')
                hotkey(7);hotkey(8);inspect(root,'--toolbar','0','1','1')
                hotkey(3);doc=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0])])[0]
                inspect(root,'--document-pid',str(doc[1]),blob=oracle)
                hotkey(1);wait(lambda:not user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Generation'))
                frozen=prop(root,'OkuRead.App.ReadStarts');hotkey(2)
                assert user.IsWindowVisible(root) and prop(root,'OkuRead.App.ReadStarts')==frozen
                inspect(root,'--shortcuts');inspect(root,'--toolbar','0','1','1')
            ipc.event('native_main_shortcuts',passed=True,case=case,bindings=9,physical_delivery_checked=False,private_desktop=True,capture_used=False)
        elif case.startswith('auto_retained'):
            user.SetThreadDpiAwarenessContext.argtypes,user.SetThreadDpiAwarenessContext.restype=[c.c_void_p],c.c_void_p
            assert user.SetThreadDpiAwarenessContext(c.c_void_p(-4)) # Own harness thread: compare physical source pixels.
            read();ready();inspect(root,blob=oracle)
            def text(hwnd):
                buffer=c.create_unicode_buffer(8192)
                user.SendMessageW(hwnd,0x000d,len(buffer),c.addressof(buffer));return buffer.value
            def targets_now():
                found={}
                @callback
                def collect(hwnd,_):
                    if user.IsWindowVisible(hwnd):found[text(hwnd)]=hwnd
                    return True
                for hwnd,_,_ in windows(app.pid,'OkuReadSourceReadingBlock-v1'):user.EnumChildWindows(hwnd,collect,0)
                return found
            def geometry(hwnd):
                rect=w.RECT();assert user.GetWindowRect(hwnd,c.byref(rect))
                return rect.left,rect.top,rect.right,rect.bottom
            baseline=targets_now();assert len(baseline)==8
            stable_name='Stable0a Stable0b';edited_name='Stable1a Stable1b';missing_name='Stable2a Stable2b'
            assert all(n in baseline for n in (stable_name,edited_name,missing_name))
            visible=[h for h,_,kind in windows(app.pid) if kind in ('OkuReadSourceReadingBlock-v1','OkuReadSourceLineDrawing-v1') and user.IsWindowVisible(h)]
            positions={h:geometry(h) for h in visible+list(baseline.values())}
            events=[]
            hook_type=c.WINFUNCTYPE(None,w.HANDLE,w.DWORD,w.HWND,c.c_long,c.c_long,w.DWORD,w.DWORD)
            @hook_type
            def on_event(hook,event,hwnd,obj,child,thread,stamp):
                if obj==0 and child==0:events.append((event,hwnd))
            user.SetWinEventHook.argtypes=[w.DWORD,w.DWORD,w.HMODULE,hook_type,w.DWORD,w.DWORD,w.DWORD]
            user.SetWinEventHook.restype=w.HANDLE
            user.UnhookWinEvent.argtypes=[w.HANDLE]
            hook=user.SetWinEventHook(0x8000,0x8003,None,on_event,app.pid,0,0);assert hook
            user.PeekMessageW.argtypes=[c.POINTER(w.MSG),w.HWND,w.UINT,w.UINT,w.UINT]
            def pump():
                msg=w.MSG()
                while user.PeekMessageW(c.byref(msg),None,0,0,1):
                    user.TranslateMessage(c.byref(msg));user.DispatchMessageW(c.byref(msg))
                return True
            def auto(enabled):
                if bool(prop(root,'OkuRead.App.AutoRefresh'))!=enabled:user.SendMessageW(user.GetDlgItem(root,1009),0x00f5,0,0)
            def settled():
                # The app clears Busy before it reveals a publication's reading windows
                # (finish_refresh: Busy, then show_text). targets_now() lists the host windows
                # first and looks at their children afterwards, so a sample taken in that
                # moment can find the new host still hidden and then the old host already
                # hidden: no target, although the app never had none. This made
                # auto_retained_reentrant fail once (council round 8: 6 of 70 probe runs
                # sampled it). Wait until the publication itself has finished.
                wait(lambda:pump() and not prop(root,'OkuReadLines.Busy') and
                     (not prop(root,'OkuReadLines.Generation') or
                      prop(root,'OkuRead.Latency.Generation')==prop(root,'OkuReadLines.Generation')))
            sampled=0;capture_sampled=0
            held=job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--hold-overlay','retained'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
            held.stdin.write(oracle);held.stdin.close()
            wait(lambda:pump() and prop(root,'OkuRead.Probe.OverlayHeld'))
            try:
                starts=prop(root,'OkuRead.App.ReadStarts');auto(True)
                # Real HWND visibility, geometry, display affinity and native
                # WinEvent messages across repeated fastest-rate publications.
                end=time.monotonic()+12
                while prop(root,'OkuRead.App.ReadStarts')<starts+12:
                    assert time.monotonic()<end;assert app.poll() is None;pump()
                    reading=prop(root,'OkuRead.App.ReadStarts');generation=prop(root,'OkuReadLines.Generation')
                    capturing=bool(prop(root,'OkuReadLines.Busy') and reading>generation and
                                   prop(root,'OkuRead.Test.WorkerDone')<reading)
                    for hwnd in positions:
                        assert user.IsWindowVisible(hwnd) and geometry(hwnd)==positions[hwnd]
                        if capturing and hwnd in visible:
                            actual=w.DWORD();queried=user.GetWindowDisplayAffinity(hwnd,c.byref(actual))
                            # Busy also covers preflight and can change while
                            # these cross-process calls run. Only judge one
                            # stable dispatched-read epoch; idle screenshot
                            # policy is intentionally WDA_NONE.
                            if (prop(root,'OkuReadLines.Busy') and prop(root,'OkuRead.App.ReadStarts')==reading and
                                    prop(root,'OkuReadLines.Generation')==generation and
                                    prop(root,'OkuRead.Test.WorkerDone')<reading):
                                assert queried and actual.value==0x11;capture_sampled+=1
                    if prop(root,'OkuReadLines.Busy'):
                        sampled+=1;assert prop(root,'OkuRead.App.CaptureRetained')
                    time.sleep(.01)
                auto(False);settled()
                pump();assert sampled>0 and capture_sampled>0
                assert not [row for row in events if row[0] in (0x8001,0x8003) and row[1] in positions]
                assert targets_now()==baseline
                assert prop(root,'OkuRead.App.ReusedTargets')==8 and prop(root,'OkuRead.App.ReusedVisuals')>0
                expected_affinity=0 if case=='auto_retained_screenshots' else 0x11
                for hwnd in visible:
                    actual=w.DWORD();assert user.GetWindowDisplayAffinity(hwnd,c.byref(actual)) and actual.value==expected_affinity
                before_partial=resources()
                def cycle(phase):
                    user.SetPropW(root,'OkuRead.Test.RetainedPhase',phase)
                    before=prop(root,'OkuRead.App.ReadStarts');auto(True)
                    wait(lambda:pump() and (prop(root,'OkuRead.App.ReadStarts')>=before+2 and not prop(root,'OkuReadLines.Generation')
                                           if phase==4 else prop(root,'OkuReadLines.Generation')>=before+2))
                    auto(False);settled();pump()
                if case=='auto_retained_partial':
                    generation=prop(root,'OkuReadLines.Generation')
                    user.SetPropW(root,'OkuRead.Test.RetainedPhase',1)
                    user.SendMessageW(root,0x8000+161,1,0);auto(True)
                    wait(lambda:pump() and not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
                    assert prop(root,'OkuReadLines.Generation')==generation and targets_now()==baseline
                    assert all(user.IsWindowVisible(h) for h in visible) # Rollback restored the accepted planes and providers.
                    cycle(1);now=targets_now()
                    assert edited_name not in now and 'Updated1a Updated1b' in now
                    assert now[stable_name]==baseline[stable_name] and not user.IsWindow(baseline[edited_name])
                    assert prop(root,'OkuRead.App.ReusedTargets')>=7
                    assert all(user.IsWindowVisible(h) for h in visible) # Packed drawing plane stayed in place.
                    cycle(2);now=targets_now()
                    assert len(now)==7 and missing_name not in now and not user.IsWindow(baseline[missing_name])
                    assert now[stable_name]==baseline[stable_name]
                    # A failed capture barrier must keep the SAME accepted
                    # provider; Auto stops without clearing or retrying.
                    generation=prop(root,'OkuReadLines.Generation')
                    user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1);auto(True)
                    wait(lambda:pump() and not prop(root,'OkuRead.App.AutoRefresh') and prop(root,'OkuReadLines.RefreshFailed'))
                    user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
                    assert prop(root,'OkuReadLines.Generation')==generation and targets_now()[stable_name]==baseline[stable_name]
                user.SetPropW(root,'OkuRead.Probe.Check',1)
                held.wait(timeout=5);output=held.stdout.read();errors=held.stderr.read()
                assert held.returncode==0 and not errors and all(json.loads(row).get('passed') for row in output.splitlines())
                # Explicit shortcuts affect retained ink even while the next
                # read is in flight; an automatic update must not undo them.
                auto(True);wait(lambda:pump() and prop(root,'OkuReadLines.Busy'))
                user.SendMessageW(root,0x0312,8,0)
                assert not prop(root,'OkuRead.App.ShowText')
                assert not [h for h,_,kind in windows(app.pid,'OkuReadSourceLineDrawing-v1') if user.IsWindowVisible(h)]
                user.SendMessageW(root,0x0312,8,0)
                assert prop(root,'OkuRead.App.ShowText')
                assert [h for h,_,kind in windows(app.pid,'OkuReadSourceLineDrawing-v1') if user.IsWindowVisible(h)]
                auto(False);settled()
                if case=='auto_retained_jitter':
                    # Real fractional drawing quads, rounded-box jitter and a
                    # counter that changes on EVERY read in the same OCR row.
                    # Stable spatial words/providers must keep their anchors.
                    # The explicit Text Off/On just above intentionally hid
                    # drawing planes. Judge only the subsequent Auto segment.
                    pump();events.clear()
                    user.SetPropW(root,'OkuRead.Test.RetainedPhase',5)
                    before=prop(root,'OkuRead.App.ReadStarts');auto(True)
                    jitter_publications=0;seen_generation=0
                    end=time.monotonic()+12
                    while prop(root,'OkuReadLines.Generation')<before+12:
                        assert time.monotonic()<end and app.poll() is None;pump()
                        generation=prop(root,'OkuReadLines.Generation')
                        settled=not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.Ready')
                        now=targets_now()
                        assert now[stable_name]==baseline[stable_name] and geometry(now[stable_name])==positions[baseline[stable_name]]
                        # Names may publish between two cross-process reads.
                        # Correlate counter text only inside one complete Ready
                        # epoch; the continuous identity check above needs none.
                        if (settled and generation>before and generation!=seen_generation and
                                not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.Ready') and
                                prop(root,'OkuReadLines.Generation')==generation):
                            assert prop(root,'OkuRead.App.StabilizedWords')>=15
                            assert prop(root,'OkuRead.App.StabilizedProjectedWords')>=15
                            assert prop(root,'OkuRead.App.ReusedTargets')>=7
                            assert any(name=='Stable1a Changed'+str(generation)+'1b' for name in now)
                            jitter_publications+=1;seen_generation=generation
                        time.sleep(.001)
                    auto(False);wait(lambda:pump() and not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.Ready'));pump()
                    assert prop(root,'OkuRead.App.StabilizedProjectedWords')>=15
                    final_targets=targets_now();final_generation=prop(root,'OkuReadLines.Generation')
                    assert final_targets[stable_name]==baseline[stable_name]
                    assert 'Stable1a Changed'+str(final_generation)+'1b' in final_targets
                    unchanged_positions=set(positions)-{baseline[edited_name]}
                    unexpected=[row for row in events if row[0] in (0x8001,0x8003) and row[1] in unchanged_positions]
                    if unexpected:ipc.event('native_retained_jitter_events',count=len(unexpected),events=[row[0] for row in unexpected])
                    assert not unexpected
                    ipc.event('native_retained_word_jitter',passed=True,cycles=12,unchanged_anchor=True,fractional_corners=True,
                              changing_neighbour=True,stable_targets_kept=True,observed_idle_publications=jitter_publications)
                if case=='auto_retained_partial':
                    old=targets_now();old_x=geometry(old[stable_name])[0];cycle(3);now=targets_now()
                    assert now[stable_name]==old[stable_name] and user.IsWindow(old[stable_name])
                    assert geometry(now[stable_name])[0]==old_x+20
                    cycle(4);assert not targets_now()
                    assert not [h for h,_,kind in windows(app.pid) if kind in ('OkuReadSourceReadingBlock-v1','OkuReadSourceLineDrawing-v1') and user.IsWindowVisible(h)]
                    cycle(0);assert len(targets_now())==8 # Missing text is not held or resurrected from history.
                    user.SendMessageW(root,0x8000+161,4,0);cycle(1)
                    assert prop(root,'OkuRead.Test.PaletteDeferred')
                    cycle(0)
                    # A new lower line and a growing rightmost word keep the
                    # host and all unchanged provider identities. Genuine
                    # geometry changes update a same-Name provider in place.
                    layout_base=targets_now();reading_hosts_before={h for h,_,_ in windows(app.pid,'OkuReadSourceReadingBlock-v1')}
                    pump();events.clear();cycle(7);with_line=targets_now()
                    assert len(with_line)==9 and all(with_line[name]==hwnd for name,hwnd in layout_base.items())
                    assert {h for h,_,_ in windows(app.pid,'OkuReadSourceReadingBlock-v1')}==reading_hosts_before
                    assert not [row for row in events if row[0] in (0x8001,0x8003) and row[1] in set(layout_base.values())|reading_hosts_before]
                    inspect(root,'--overlay-order');cycle(0)
                    edge_name='Stable7a Stable7b';edge_before=geometry(layout_base[edge_name]);cycle(8)
                    edge_after=geometry(targets_now()[edge_name])
                    ipc.event('retained_edge_geometry',same_provider=targets_now()[edge_name]==layout_base[edge_name],before_right=edge_before[2],after_right=edge_after[2])
                    # The fresh edge is exact. An earlier retained +1px origin
                    # must not turn a genuine 10px width edit into a test-only
                    # demand to keep the old right edge plus ten.
                    assert targets_now()[edge_name]==layout_base[edge_name] and edge_after[2]==17+40+(7%3)*350+90+90
                    inspect(root,'--overlay-order');cycle(0)
                    # A first-position counter really grows, pushing a stable
                    # neighbour. It must not abandon anchoring everywhere.
                    cycle(6);after_counter=targets_now()
                    assert after_counter[stable_name]==layout_base[stable_name]
                    assert not prop(root,'OkuRead.App.StabilizationAbandoned')
                    assert prop(root,'OkuRead.App.ReusedTargets')>=7
                    inspect(root,'--overlay-order');cycle(0)
                    # Insert an identical paragraph earlier in reading order.
                    # Enumerate occurrences, not a dict keyed by their Name:
                    # the original provider must remain on the original row.
                    original_target=targets_now()[stable_name];original_geometry=geometry(original_target)
                    cycle(9);same_name=[]
                    @callback
                    def duplicate_occurrences(hwnd,_):
                        if user.IsWindowVisible(hwnd) and text(hwnd)==stable_name:same_name.append(hwnd)
                        return True
                    for hwnd,_,_ in windows(app.pid,'OkuReadSourceReadingBlock-v1'):user.EnumChildWindows(hwnd,duplicate_occurrences,0)
                    assert len(same_name)==2 and original_target in same_name
                    assert geometry(original_target)==original_geometry
                    inserted=next(hwnd for hwnd in same_name if hwnd!=original_target)
                    assert geometry(inserted)[1]<geometry(original_target)[1]
                    inspect(root,'--overlay-order');cycle(0)
                    assert targets_now()[stable_name]==original_target and not user.IsWindow(inserted)
                    # Re-segment every row without changing its literal words
                    # or geometry. Auto must keep the same stock providers,
                    # not just manufacture equivalent Names after each read.
                    before_segments=targets_now()
                    cycle(10);assert targets_now()==before_segments
                    inspect(root,'--overlay-order')
                    cycle(0);assert targets_now()==before_segments
                    ipc.event('retained_reading_segmentation',passed=True,providers_kept=8,literal_names_unchanged=True)
                    for _ in range(8):cycle(1);cycle(0)
                    inspect(root,'--overlay-order')
                    after_partial=resources()
                    assert after_partial['reading_children']==8 and after_partial['reading_roots']==before_partial['reading_roots']
                    assert after_partial['user_objects']<=before_partial['user_objects']+4
                if case=='auto_retained_reentrant':
                    for action in (3,2):
                        user.SetPropW(root,'OkuRead.Test.RetainedPhase',1)
                        user.SendMessageW(root,0x8000+161,action,0);auto(True)
                        if action==3:
                            wait(lambda:pump() and prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy') and
                                 user.IsWindowEnabled(user.GetDlgItem(root,1013)))
                            assert not targets_now() and prop(root,'OkuRead.App.AutoRefresh')
                            before_resume=prop(root,'OkuRead.App.ReadStarts')
                            user.SetPropW(root,'OkuRead.Test.RetainedPhase',0);user.SendMessageW(root,0x0312,4,0)
                            wait(lambda:pump() and prop(root,'OkuRead.App.ReadStarts')>before_resume)
                            auto(False);settled()
                            assert targets_now()
                        else:
                            wait(lambda:pump() and prop(root,'OkuRead.Test.CloseSettled'))
                            assert not prop(root,'OkuReadLines.Generation') and not prop(root,'OkuRead.App.AutoRefresh')
                            assert not targets_now() and not user.IsWindowVisible(root)
                else:
                    user.SendMessageW(root,0x0312,4,0)
                    wait(lambda:pump() and prop(root,'OkuRead.App.Paused'))
                    assert not targets_now()
                    user.SendMessageW(root,0x0312,4,0);wait(lambda:pump() and not prop(root,'OkuRead.App.Paused'))
                    assert targets_now()
                    close_overlay();pump();assert not targets_now()
                ipc.event('native_retained_auto',passed=True,case=case,busy_samples=sampled,capture_samples=capture_sampled,unchanged_cycles=12,
                          unchanged_hide_or_destroy_events=0,unchanged_target_identity=True,held_uia_verified=True,
                          capture_exclusion_verified=True,screen_capture_used=False,physical_flicker_measured=False)
            finally:
                user.UnhookWinEvent(hook)
                if held.poll() is None:held.kill();held.wait()
        elif case=='auto_rates':
            def settings():
                user.SendMessageW(root,0x0111,1007,0)
                wait(lambda:prop(root,'OkuRead.App.SettingsOpen') and not prop(root,'OkuReadLines.Busy'))
                return windows(app.pid,'OkuReadSettings-v1')[0][0]
            def choose(hwnd,label):
                combo=user.GetDlgItem(hwnd,1101);text=c.create_unicode_buffer(label)
                index=user.SendMessageW(combo,0x0158,-1,c.addressof(text)) # CB_FINDSTRINGEXACT.
                assert index>=0
                user.SendMessageW(combo,0x014e,index,0)
                user.SendMessageW(hwnd,0x0111,1101|(1<<16),combo)
            def dismiss(hwnd):
                user.SendMessageW(hwnd,0x0111,1105,0)
                wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
            rows=[]
            activate()
            # Real Settings selection and persistence, without the private
            # interval override. No GPU, capture or actual FPS claim is made.
            for label,period in (('2 FPS',500),('5 FPS',200),('15 FPS',67),('As fast as possible',0)):
                hwnd=settings();choose(hwnd,label)
                wait(lambda:settings_file.exists() and ('interval_ms=%d\n'%period).encode() in settings_file.read_bytes())
                inspect(root,'--settings','--refresh-choice',label)
                before=prop(root,'OkuRead.App.ReadStarts');dismiss(hwnd)
                user.SendMessageW(user.GetDlgItem(root,1009),0x00f5,0,0) # Stock BM_CLICK.
                wait(lambda:prop(root,'OkuRead.App.AutoRefresh') and prop(root,'OkuRead.App.ReadStarts')>=before+4)
                # Observe the real Win32 button/status mutations, not paint
                # snapshots or counters embedded in the scheduling policy.
                buttons=prop(root,'OkuRead.Test.ButtonChanges')
                status=prop(root,'OkuRead.Test.StatusChanges')
                stable=prop(root,'OkuRead.App.ReadStarts')
                wait(lambda:prop(root,'OkuRead.App.ReadStarts')>=stable+4)
                assert prop(root,'OkuRead.Test.ButtonChanges')==buttons
                assert prop(root,'OkuRead.Test.StatusChanges')==status
                assert user.IsWindowEnabled(user.GetDlgItem(root,1005))
                user.SendMessageW(root,0x0312,4,0) # Pause through the product shortcut handler.
                wait(lambda:prop(root,'OkuRead.App.Paused') and not prop(root,'OkuReadLines.Busy'))
                assert prop(root,'OkuRead.Test.ButtonChanges')>buttons # Real action still updates.
                assert prop(root,'OkuRead.Test.StatusChanges')>status
                frozen=prop(root,'OkuRead.App.ReadStarts')
                assert prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed')
                inspect(root,'--shortcuts')
                user.SendMessageW(root,0x0312,7,0);user.SendMessageW(root,0x0312,8,0)
                inspect(root,'--toolbar','1','0','0')
                status_text=c.create_unicode_buffer(256)
                user.SendMessageW(user.GetDlgItem(root,1004),0x000d,256,c.addressof(status_text))
                assert status_text.value.startswith('Paused') # An option change cannot conceal Pause.
                user.SendMessageW(root,0x0312,7,0);user.SendMessageW(root,0x0312,8,0)
                inspect(root,'--toolbar','1','1','1')
                user.SendMessageW(user.GetDlgItem(root,1004),0x000d,256,c.addressof(status_text))
                assert status_text.value.startswith('Paused')
                time.sleep(.65);assert prop(root,'OkuRead.App.ReadStarts')==frozen
                user.SendMessageW(root,0x0312,4,0) # Resume keeps the selected fast rate.
                wait(lambda:prop(root,'OkuRead.App.ReadStarts')>=frozen+2)
                hwnd=settings();frozen=prop(root,'OkuRead.App.ReadStarts')
                time.sleep(.65);assert prop(root,'OkuRead.App.ReadStarts')==frozen
                dismiss(hwnd);wait(lambda:prop(root,'OkuRead.App.ReadStarts')>frozen)
                close_overlay();wait(lambda:not prop(root,'OkuReadLines.Busy'))
                frozen=prop(root,'OkuRead.App.ReadStarts')
                time.sleep(.25)
                assert prop(root,'OkuRead.App.ReadStarts')==frozen
                assert not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed')
                rows.append(dict(period_ms=period,requests=frozen-before,unchanged_button_updates=0,
                                 unchanged_status_updates=0,pause_stopped=True,settings_stopped=True,close_stopped=True))
                user.SendMessageW(root,0x8000+150,2102,0)
            # Zero must survive parsing/restart, without enabling Auto or OCR.
            user.PostMessageW(root,0x0111,1008,0);app.wait(timeout=9);assert app.returncode==0
            app=job.start(command,stdout=sp.PIPE,stderr=sp.PIPE)
            root=wait(lambda:(windows(app.pid,'OkuReadSourceLinesControl-v1') or [[None]])[0][0])
            wait(lambda:prop(root,'OkuRead.App.Native') and prop(root,'OkuReadLines.Ready'))
            assert not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.ReadStarts')
            hwnd=settings();inspect(root,'--settings','--refresh-choice','As fast as possible');dismiss(hwnd)
            ipc.event('native_auto_rates',passed=True,rates=rows,fastest_persisted=True,startup_idle=True,
                      private_desktop=True,capture_used=False)
        elif case=='auto_schedule':
            read();ready()
            spoken=lambda:prop(root,'OkuRead.App.StatusSpoken')
            starts=prop(root,'OkuRead.App.ReadStarts');generation=prop(root,'OkuReadLines.Generation')
            time.sleep(.3);assert prop(root,'OkuRead.App.ReadStarts')==starts # Off by default.
            inspect(root,'--toggle','1009');wait(lambda:prop(root,'OkuRead.App.AutoRefresh'))
            assert prop(root,'OkuRead.App.AutoRetention')==1
            wait(lambda:prop(root,'OkuRead.App.AutoTicks')>=1 and not prop(root,'OkuReadLines.Busy'))
            quiet=spoken()
            wait(lambda:prop(root,'OkuRead.App.AutoTicks')>=5 and not prop(root,'OkuReadLines.Busy'))
            assert spoken()==quiet                                  # No speech per tick.
            ticks=prop(root,'OkuRead.App.AutoTicks')
            assert prop(root,'OkuRead.App.ReadStarts')>=starts+4 and prop(root,'OkuRead.App.ReadStarts')<=starts+ticks
            assert prop(root,'OkuReadLines.Generation')>generation
            # Settings pause: nothing starts, and focus returns to Settings.
            user.SendMessageW(root,0x8000+150,2112,0);wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
            wait(lambda:not prop(root,'OkuReadLines.Busy'));frozen=prop(root,'OkuRead.App.ReadStarts');assert prop(root,'OkuRead.App.AutoPaused')==1
            # The probe checks tab order and an immutable snapshot. At a
            # 120-ms test interval, a new read can disable Refresh while the
            # separate probe starts. Exercise the real Settings pause first.
            inspect(root,'--toolbar','1','1','1')
            inspect(root,blob=oracle)
            time.sleep(.5);assert prop(root,'OkuRead.App.ReadStarts')==frozen
            user.SendMessageW(root,0x8000+150,2112,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
            wait(lambda:prop(root,'OkuRead.App.ReadStarts')>frozen)
            # Read document pause: the immutable document stays.
            # Dispatch while Auto is active instead of racing the probe's
            # idle-only tab-order check against another automatic read.
            # UIA Invoke is checked by the dedicated document cases; this
            # case still verifies the resulting live UIA document below.
            doc=document(invoke=False);wait(lambda:prop(root,'OkuRead.App.AutoPaused')==1 and not prop(root,'OkuReadLines.Busy'))
            frozen=prop(root,'OkuRead.App.ReadStarts');generation=prop(doc[0],'OkuRead.Document.Generation')
            time.sleep(.5);assert prop(root,'OkuRead.App.ReadStarts')==frozen and user.IsWindow(doc[0]) and prop(doc[0],'OkuRead.Document.Generation')==generation
            inspect(root,'--document-pid',str(doc[1]),blob=oracle)
            # Turning it off returns to the idle policy; no read follows.
            inspect(root,'--toggle','1009');wait(lambda:not prop(root,'OkuRead.App.AutoRefresh'))
            assert not prop(root,'OkuRead.App.AutoRetention') and not prop(root,'OkuRead.App.AutoArmed')
            ipc.event('native_auto_schedule',passed=True,ticks=ticks,private_desktop=True,capture_used=False)
        elif case=='auto_failure':
            read();ready();generation=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
            user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',1)
            inspect(root,'--toggle','1009')
            wait(lambda:not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
            user.SetPropW(root,'OkuRead.Test.FailCaptureBarrier',None)
            assert prop(root,'OkuRead.App.AutoTicks')==1 and not prop(root,'OkuRead.App.AutoArmed')
            assert prop(root,'OkuReadLines.Generation')==generation and prop(root,'OkuRead.App.ReadStarts')==starts
            inspect(root,blob=oracle);inspect(root,'--toolbar','0','1','1')
            time.sleep(.5);assert prop(root,'OkuRead.App.AutoTicks')==1 # No silent retry.
            ipc.event('native_auto_failure',passed=True,retries=0,previous_snapshot_retained=True,private_desktop=True,capture_used=False)
        elif case=='auto_close_publication':
            activate();inspect(root,'--toggle','1009')
            wait(lambda:prop(root,'OkuRead.Test.CloseSettled'))
            assert prop(root,'OkuRead.Test.CloseDuringPublication') and prop(root,'OkuRead.App.AutoTicks')==1
            assert not user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Count')
            assert not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed') and not prop(root,'OkuRead.App.AutoRetention')
            starts=prop(root,'OkuRead.App.ReadStarts');time.sleep(.5)
            assert prop(root,'OkuRead.App.ReadStarts')==starts and not prop(root,'OkuReadLines.Generation')
            assert not [x for x in windows(app.pid) if x[2].startswith('OkuRead') and user.IsWindowVisible(x[0])]
            user.SendMessageW(root,0x8000+150,2102,0);read();ready();inspect(root,blob=oracle)
            assert not prop(root,'OkuRead.App.AutoRefresh')
            ipc.event('native_auto_close_publication',passed=True,late_results=0,rearmed=False,private_desktop=True,capture_used=False)
        elif case=='auto_stops':
            for name,stop in (('close',lambda:close_overlay()),
                              ('hotkey',lambda:user.SendMessageW(root,0x0312,1,0)),
                              ('display',lambda:user.SendMessageW(root,0x007e,0,0)),
                              ('suspend',lambda:(user.SendMessageW(root,0x0218,4,0),user.SendMessageW(root,0x0218,7,0))),
                              ('lock',lambda:(user.SendMessageW(root,0x02b1,7,0),user.SendMessageW(root,0x02b1,8,0)))):
                read();ready();inspect(root,'--toggle','1009')
                wait(lambda:prop(root,'OkuRead.App.AutoTicks')>=1 and prop(root,'OkuRead.App.AutoRefresh'))
                stop()
                assert not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed') and not prop(root,'OkuRead.App.AutoRetention')
                wait(lambda:not prop(root,'OkuReadLines.Busy'),timeout=3)
                starts=prop(root,'OkuRead.App.ReadStarts');ticks=prop(root,'OkuRead.App.AutoTicks')
                time.sleep(.4)
                assert prop(root,'OkuRead.App.ReadStarts')==starts and prop(root,'OkuRead.App.AutoTicks')==ticks and not prop(root,'OkuReadLines.Generation')
                user.SendMessageW(root,0x8000+150,2102,0);inspect(root,'--toolbar','0','1','1')
                # Reopening is one snapshot; Auto refresh stays off.
            read();ready();time.sleep(.4);assert not prop(root,'OkuRead.App.AutoRefresh') and not prop(root,'OkuRead.App.AutoArmed')
            ipc.event('native_auto_stops',passed=True,paths=5,private_desktop=True,capture_used=False)
        elif case in ('minimize_controls','minimize_auto'):
            read();ready()
            if case=='minimize_controls':
                host=windows(app.pid,'OkuReadSourceReadingBlock-v1')[0][0]
                box=w.RECT();assert user.GetWindowRect(host,c.byref(box))
                assert user.SetWindowPos(root,None,box.left,box.top,0,0,0x15)
                wait(lambda:prop(root,'OkuReadLines.CoveredWords')>0)
            if case=='minimize_auto':
                inspect(root,'--toggle','1009');wait(lambda:prop(root,'OkuRead.App.AutoRefresh'))
            generation=prop(root,'OkuReadLines.Generation');spoken=prop(root,'OkuRead.App.StatusSpoken')
            inspect(root,'--invoke','1014')
            wait(lambda:prop(root,'OkuRead.App.ControlsMinimized') and not user.IsWindowVisible(root))
            ui_status('controls minimized')
            # Minimizing announces its line once. With Auto on, reading goes on behind the
            # minimized controls, and a finished automatic read writes its own line without
            # speaking it: the announced line is then shown only until that read ends
            # (UI council round 9: this check failed once in rounds 8 and 9 on exactly that).
            assert prop(root,'OkuRead.App.StatusSpoken')>spoken
            shown=status_text()
            assert shown=='Controls minimized · Ctrl+Alt+O to restore' or (case=='minimize_auto' and prop(root,'OkuReadLines.Generation')>generation),shown
            assert not prop(root,'OkuReadLines.CoveredWords')
            assert prop(root,'OkuReadLines.Generation') and prop(root,'OkuReadLines.Blocks')
            if case=='minimize_controls':assert prop(root,'OkuReadLines.Generation')==generation
            assert any(user.IsWindowVisible(x[0]) for x in windows(app.pid,'OkuReadSourceReadingBlock-v1'))
            assert any(user.IsWindowVisible(x[0]) for x in windows(app.pid,'OkuReadSourceLineDrawing-v1'))
            if case=='minimize_auto':
                starts=prop(root,'OkuRead.App.ReadStarts');wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts);ready()
                assert not user.IsWindowVisible(root) and prop(root,'OkuRead.App.ControlsMinimized')
                inspect(root,'--toggle','1009');wait(lambda:not prop(root,'OkuRead.App.AutoRefresh'))
            inspect(root,blob=oracle)
            user.SendMessageW(root,0x0312,2,0)
            wait(lambda:user.IsWindowVisible(root) and not prop(root,'OkuRead.App.ControlsMinimized'))
            inspect(root,'--geometry')
            if case=='minimize_controls':
                # Minimize names only a way back that works. The private mask stands for what
                # Windows registered (nothing is registered here); Alt+M is our own key message.
                for mask,tray,way in ((0x1fd,1,'OkuRead tray icon to restore'),(0x1fd,0,'start OkuRead again to restore'),(0x1ff,0,'Ctrl+Alt+O to restore')):
                    user.SendMessageW(root,0x8000+168,mask,tray);inspect(root,'--shortcuts')
                    user.PostMessageW(user.GetDlgItem(root,1005),0x0106,ord('m'),0x20000000)
                    wait(lambda:prop(root,'OkuRead.App.ControlsMinimized') and not user.IsWindowVisible(root))
                    ui_status('controls minimized, mask %x, tray %d'%(mask,tray))
                    assert status_text()=='Controls minimized · '+way
                    user.SendMessageW(root,0x0312,2,0);wait(lambda:user.IsWindowVisible(root) and not prop(root,'OkuRead.App.ControlsMinimized'))
                user.SendMessageW(root,0x8000+168,0x1ff,1)
            user.SendMessageW(root,0x0112,0xf020,0) # Our window's system Minimize, no physical input.
            wait(lambda:not user.IsWindowVisible(root) and prop(root,'OkuRead.App.ControlsMinimized'))
            close_overlay();assert not prop(root,'OkuRead.App.ControlsMinimized')
            read();ready();assert user.IsWindowVisible(root)
            ipc.event('native_minimize_controls',passed=True,case=case,private_desktop=True,capture_used=False)
        elif case.startswith('virtual_desktop_'):
            read();ready()
            if case=='virtual_desktop_manual':
                document() # Advanced opens the same complete document.
            if case in ('virtual_desktop_auto','virtual_desktop_paused','virtual_desktop_close'):
                inspect(root,'--toggle','1009')
                wait(lambda:prop(root,'OkuRead.App.AutoRefresh'))
            if case=='virtual_desktop_paused':
                inspect(root,'--invoke','1013');wait(lambda:prop(root,'OkuRead.App.Paused'))
            if case=='virtual_desktop_busy':
                starts=prop(root,'OkuRead.App.ReadStarts');activate();user.SendMessageW(root,0x0111,1005,0)
                wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts)
            user.SendMessageW(root,0x8000+167,0,0)
            wait(lambda:prop(root,'OkuRead.App.DesktopChanging') and not prop(root,'OkuReadLines.Generation'))
            assert not user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Blocks')
            wait(lambda:not any(user.IsWindowVisible(x[0]) for x in windows(kind='OkuReadNativeDocument-v1')))
            starts=prop(root,'OkuRead.App.ReadStarts')
            time.sleep(.3);assert prop(root,'OkuRead.App.ReadStarts')==starts and not prop(root,'OkuReadLines.Generation')
            if case=='virtual_desktop_close':
                user.SendMessageW(root,0x0010,0,0)
                assert not prop(root,'OkuRead.App.AutoRefresh')
            user.SendMessageW(root,0x8000+167,1,0)
            if case=='virtual_desktop_auto':
                wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts);ready()
                assert prop(root,'OkuRead.App.AutoRefresh')
            else:
                time.sleep(.25);assert prop(root,'OkuRead.App.ReadStarts')==starts and not prop(root,'OkuReadLines.Generation')
                assert bool(user.IsWindowVisible(root))==(case!='virtual_desktop_close')
                if case=='virtual_desktop_paused':
                    assert prop(root,'OkuRead.App.Paused') and prop(root,'OkuRead.App.AutoRefresh')
                    inspect(root,'--invoke','1013');wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts);ready()
                elif case!='virtual_desktop_close':
                    read();ready()
            ipc.event('native_virtual_desktop_lifecycle',passed=True,case=case,real_desktop_switches=0,private_desktop=True,capture_used=False)
        elif case=='settings_cover':
            # UI council round 7, decision 0026: Settings, "Cover original letters". Off by
            # default; on, a drawn word whose paper was measured flat gets an opaque fill in
            # the paper colour. The generated page has one such word ("Generated") and one
            # whose paper was not measured ("12345"). The text given to screen readers is
            # the same in both states. The pixels themselves are checked window-free
            # (native_paper_cover in the projection identity test).
            off_line="Off. The original letters stay visible under OkuRead's text."
            on_line='On. The original letters are painted over with the colours around them.'
            def covered():
                planes=[hwnd for hwnd,_,_ in windows(app.pid,'OkuReadSourceLineDrawing-v1') if user.IsWindowVisible(hwnd)]
                assert planes;return sum(prop(hwnd,'OkuReadLines.CoveredWords') for hwnd in planes)
            def stored():return settings_file.read_bytes().decode('ascii') if settings_file.exists() else ''
            def popup():
                wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
                return (windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0]
            def checked(hwnd):return user.SendMessageW(user.GetDlgItem(hwnd,1115),0x00f0,0,0)==1
            def close_settings(hwnd):
                user.PostMessageW(hwnd,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
            assert not prop(root,'OkuRead.App.CoverLetters') and not stored()
            read();ready();inspect(root,blob=oracle)
            assert covered()==0
            inspect(root,'--invoke','1007');hwnd=popup()
            assert user.IsWindowVisible(user.GetDlgItem(hwnd,1115)) and not checked(hwnd)
            assert text_of(user.GetDlgItem(hwnd,1115))=='&Cover original letters' and text_of(user.GetDlgItem(hwnd,1116))==off_line
            ui_image(1,17101)
            starts=prop(root,'OkuRead.App.ReadStarts');generation=prop(root,'OkuReadLines.Generation')
            # Role, name, help, Tab path, Space and Enter, and the two announcements.
            inspect(root,'--settings-option','1115')
            wait(lambda:not prop(root,'OkuRead.App.CoverLetters'));assert not checked(hwnd) and covered()==0
            assert 'cover_letters' not in stored() # Off is the absence of the line.
            # On: the text already on screen is repainted at once; no read is started.
            inspect(root,'--toggle','1115');wait(lambda:prop(root,'OkuRead.App.CoverLetters'))
            assert checked(hwnd) and text_of(user.GetDlgItem(hwnd,1116))==on_line
            wait(lambda:covered()==1)
            assert prop(root,'OkuRead.App.ReadStarts')==starts and prop(root,'OkuReadLines.Generation')==generation
            wait(lambda:stored().endswith('extra_models=1\ncover_letters=1\n'))
            ui_image(1,17102)
            close_settings(hwnd)
            # The reading text is unchanged, and a new read keeps the fill.
            inspect(root,blob=oracle)
            read();ready();inspect(root,blob=oracle);assert covered()==1
            # A stored preference: it is on after a restart.
            user.PostMessageW(root,0x0111,1008,0);app.wait(timeout=9);assert app.returncode==0
            app=job.start(command,stdout=sp.PIPE,stderr=sp.PIPE)
            root=wait(lambda:(windows(app.pid,'OkuReadSourceLinesControl-v1') or [[None]])[0][0])
            wait(lambda:prop(root,'OkuRead.App.Native') and prop(root,'OkuReadLines.Ready'))
            assert prop(root,'OkuRead.App.CoverLetters')
            read();ready();inspect(root,blob=oracle);assert covered()==1
            inspect(root,'--invoke','1007');hwnd=popup()
            assert checked(hwnd) and text_of(user.GetDlgItem(hwnd,1116))==on_line
            # Off again: the fill leaves the screen at once and the line leaves the file.
            inspect(root,'--toggle','1115');wait(lambda:not prop(root,'OkuRead.App.CoverLetters'))
            assert not checked(hwnd) and text_of(user.GetDlgItem(hwnd,1116))==off_line
            wait(lambda:covered()==0);wait(lambda:'cover_letters' not in stored() and 'extra_models=1' in stored())
            close_settings(hwnd);inspect(root,blob=oracle)
            ipc.event('native_settings_cover',passed=True,off_by_default=True,keyboard_space_and_enter=True,announced_state_and_line=True,
                      repainted_without_a_read=True,reading_text_unchanged=True,stored_and_on_after_restart=True,
                      private_desktop=True,capture_used=False,recognized_text_saved=False)
        elif case=='settings_screenshots':
            # UI council round 7, decision 0025: Settings, Advanced, "Include OkuRead text in
            # screenshots". It changes the capture policy of every OkuRead window between
            # reads, shows no badge, is excluded again for every read, and is off at the
            # next start. A private desktop is not composed, so the policy of each window
            # is read back (GetWindowDisplayAffinity); no screen is captured.
            off_line="Off. Screenshots and screen sharing leave out OkuRead's text and controls."
            on_line="On until OkuRead quits. Screenshots and screen sharing show OkuRead's text and controls."
            def own_windows():return [(hwnd,name) for hwnd,_,name in windows(app.pid) if name.startswith('OkuRead')]
            def policy(expected):
                seen=own_windows();kinds={name for _,name in seen}
                assert 'OkuReadSourceLinesControl-v1' in kinds and 'OkuReadSourceLineDrawing-v1' in kinds and 'OkuReadSourceReadingBlock-v1' in kinds,kinds
                for hwnd,name in seen:
                    actual=w.DWORD();assert user.GetWindowDisplayAffinity(hwnd,c.byref(actual)) and actual.value==expected,(name,actual.value,expected)
                return len(seen)
            def title(hwnd):
                text=c.create_unicode_buffer(512);user.GetWindowTextW(hwnd,text,512);return text.value
            def no_badge():
                assert not user.IsWindowVisible(user.GetDlgItem(root,1012)) and text_of(user.GetDlgItem(root,1012))==''
                assert 'screenshot' not in title(root).lower()
            def popup():
                wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
                return (windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0]
            def frame(hwnd):
                rect=w.RECT();assert user.GetWindowRect(hwnd,c.byref(rect));return rect
            def shown_texts(hwnd):
                found=[]
                @callback
                def visit(child,_):
                    if user.IsWindowVisible(child):found.append(text_of(child))
                    return True
                user.EnumChildWindows(hwnd,visit,0);return found
            def open_option():
                inspect(root,'--invoke','1007');hwnd=popup()
                closed=frame(hwnd);was_closed=not user.IsWindowVisible(user.GetDlgItem(hwnd,1117))
                if was_closed:
                    assert 'Screenshots' not in shown_texts(hwnd)
                    user.SendMessageW(hwnd,0x0111,1109,0)
                assert user.IsWindowVisible(user.GetDlgItem(hwnd,1117)) and user.IsWindowVisible(user.GetDlgItem(hwnd,1118))
                # Round 8: the option has its own group name, and its long label wraps in
                # the label column, so opening Advanced does not make Settings wider.
                assert 'Screenshots' in shown_texts(hwnd)
                opened=frame(hwnd);option=frame(user.GetDlgItem(hwnd,1117));hint=frame(user.GetDlgItem(hwnd,1118))
                if was_closed:assert abs((opened.right-opened.left)-(closed.right-closed.left))<=(closed.right-closed.left)//20,(closed.right-closed.left,opened.right-opened.left)
                assert opened.left<=option.left and option.right<=opened.right and option.bottom<=hint.top+2
                return hwnd
            def close_settings(hwnd):
                user.PostMessageW(hwnd,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
            def checked(hwnd):return user.SendMessageW(user.GetDlgItem(hwnd,1117),0x00f0,0,0)==1
            def held_read():
                # Stop the read on the capture side of the broker barrier and look at the policy there.
                generation=prop(root,'OkuReadLines.Generation')
                user.SetPropW(root,'OkuRead.Test.CaptureDrainEntered',None);user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
                activate();user.PostMessageW(root,0x0111,1005,0)
                try:
                    wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                    during=policy(0x11);flushed=prop(root,'OkuRead.Latency.CaptureBarrierFlushes')
                finally:user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
                wait(lambda:prop(root,'OkuReadLines.Generation')>generation and not prop(root,'OkuReadLines.Busy') and
                     prop(root,'OkuRead.Latency.Generation')==prop(root,'OkuReadLines.Generation'))
                assert not prop(root,'OkuReadLines.RefreshFailed') and prop(root,'OkuRead.App.CaptureRetained')
                return during,flushed
            read();ready();inspect(root,blob=oracle)
            excluded=policy(0x11);no_badge();assert not prop(root,'OkuRead.App.ScreenshotsShared')
            # A read with the option off: every window excluded at capture.
            during_off,_=held_read();assert policy(0x11)==during_off
            hwnd=open_option()
            assert not checked(hwnd) and text_of(user.GetDlgItem(hwnd,1118))==off_line
            assert text_of(user.GetDlgItem(hwnd,1117))=='Include OkuRead text in &screenshots'
            ui_image(1,17001)
            # Role, name, help, Tab path, Space and Enter, and the two announcements.
            inspect(root,'--settings-option','1117')
            assert not checked(hwnd) and not prop(root,'OkuRead.App.ScreenshotsShared') and policy(0x11)
            # On: every OkuRead window, Settings included, becomes capturable. No badge anywhere.
            inspect(root,'--toggle','1117');wait(lambda:prop(root,'OkuRead.App.ScreenshotsShared'))
            assert checked(hwnd) and text_of(user.GetDlgItem(hwnd,1118))==on_line
            shared=policy(0);assert shared==excluded+1 # The same windows, and Settings.
            no_badge();assert text_of(user.GetDlgItem(hwnd,1106))=='' # No "Screenshot testing is on" notice.
            ui_image(1,17002);ui_image(0,17003)
            close_settings(hwnd);assert policy(0)==excluded;no_badge()
            # A read while it is on: excluded at capture, one composition flush, capturable again after.
            for _ in range(2):
                during_on,flushed=held_read();assert during_on==excluded and flushed==1
                assert policy(0)==excluded;no_badge()
            inspect(root,blob=oracle)
            # Read document follows it, also without a badge or a title note.
            doc=document();actual=w.DWORD()
            assert user.GetWindowDisplayAffinity(doc[0],c.byref(actual)) and actual.value==0
            assert not user.GetDlgItem(doc[0],1009) and 'screenshot' not in title(doc[0]).lower()
            doc_image(doc,17004,'screenshots shared')
            # Off again from Settings while Read document is open: both are excluded again.
            hwnd=open_option();assert checked(hwnd) and text_of(user.GetDlgItem(hwnd,1118))==on_line
            inspect(root,'--toggle','1117');wait(lambda:not prop(root,'OkuRead.App.ScreenshotsShared'))
            assert not checked(hwnd) and text_of(user.GetDlgItem(hwnd,1118))==off_line
            def document_excluded():
                found=[x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')]
                if not found:return False
                value=w.DWORD();return user.GetWindowDisplayAffinity(found[0][0],c.byref(value)) and value.value==0x11
            wait(document_excluded);assert policy(0x11)==excluded+1
            # On once more, then quit: nothing is stored, and the next start is excluded.
            inspect(root,'--toggle','1117');wait(lambda:prop(root,'OkuRead.App.ScreenshotsShared'));assert policy(0)
            close_settings(hwnd)
            stored=settings_file.read_bytes().decode('ascii') if settings_file.exists() else ''
            assert 'screenshot' not in stored
            user.PostMessageW(root,0x0111,1008,0);app.wait(timeout=9);assert app.returncode==0
            assert 'screenshot' not in (settings_file.read_bytes().decode('ascii') if settings_file.exists() else '')
            app=job.start(command,stdout=sp.PIPE,stderr=sp.PIPE)
            root=wait(lambda:(windows(app.pid,'OkuReadSourceLinesControl-v1') or [[None]])[0][0])
            wait(lambda:prop(root,'OkuRead.App.Native') and prop(root,'OkuReadLines.Ready'))
            assert not prop(root,'OkuRead.App.ScreenshotsShared');no_badge()
            read();ready();assert policy(0x11)==excluded
            hwnd=open_option();assert not checked(hwnd) and text_of(user.GetDlgItem(hwnd,1118))==off_line
            assert policy(0x11)==excluded+1
            close_settings(hwnd)
            ipc.event('native_settings_screenshots',passed=True,windows_checked=excluded,keyboard_space_and_enter=True,announced_state_and_line=True,
                      no_badge=True,excluded_at_every_capture=True,document_follows=True,off_after_restart=True,stored_in_settings_file=False,
                      private_desktop=True,capture_used=False,recognized_text_saved=False)
        elif case.startswith('settings_options_'):
            # UI council round 9: the two owner-requested options ("Cover original
            # letters", decision 0026; "Include OkuRead text in screenshots", decision
            # 0025) in Windows high contrast, at 225 % text, and at 225 % in a 390 by 640
            # work area. Each is reached with Tab alone, is in view when focused, is
            # changed with Space and Enter, and its announced line is in view under it.
            contrast=case=='settings_options_contrast'
            work=['--work','390','640'] if case=='settings_options_narrow' else []
            forced=['--forced-contrast'] if contrast else []
            number=19100 if contrast else 19300 if work else 19200
            cover_off,cover_on=(("Off. In Windows high contrast OkuRead's text already has its own background.",
                                 "On. No change in Windows high contrast: OkuRead's text already has its own background.") if contrast else
                                ("Off. The original letters stay visible under OkuRead's text.",
                                 'On. The original letters are painted over with the colours around them.'))
            shots_off="Off. Screenshots and screen sharing leave out OkuRead's text and controls."
            shots_on="On until OkuRead quits. Screenshots and screen sharing show OkuRead's text and controls."
            def rect(hwnd):
                box=w.RECT();assert user.GetWindowRect(hwnd,c.byref(box));return box
            def stored():return settings_file.read_bytes().decode('ascii') if settings_file.exists() else ''
            def covered():
                planes=[hwnd for hwnd,_,_ in windows(app.pid,'OkuReadSourceLineDrawing-v1') if user.IsWindowVisible(hwnd)]
                assert planes;return sum(prop(hwnd,'OkuReadLines.CoveredWords') for hwnd in planes)
            assert prop(root,'OkuReadLines.ControlScalePercent')==(100 if contrast else 225),'Controls silently reduced the requested text size'
            read();ready();inspect(root,blob=oracle);assert covered()==0
            inspect(root,'--invoke','1007');wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
            flyout=windows(app.pid,'OkuReadSettings-v1')[0][0]
            cover,cover_hint=user.GetDlgItem(flyout,1115),user.GetDlgItem(flyout,1116)
            shots,shots_hint=user.GetDlgItem(flyout,1117),user.GetDlgItem(flyout,1118)
            def scrolls():return bool(user.GetWindowLongW(flyout,-16)&0x00200000)
            def in_view(control,hint):
                # The option and the line under it inside Settings, clear of its scroll bar.
                # Where the two are taller than the page (225 % in a small work area), the
                # option is at the top of the page and the line starts under it.
                def placed():
                    area=rect(flyout);right=area.right-(user.GetSystemMetrics(2) if scrolls() else 0);box=rect(control);line=rect(hint)
                    return (all(area.left<=item.left<item.right<=right for item in (box,line)) and
                            area.top<=box.top<box.bottom<=line.top+2 and line.top<area.bottom and
                            (line.bottom<=area.bottom or box.top<=area.top+1))
                wait(placed)
            def tab_to(target,limit=12):
                # The popup's own dialog-key routing: Tab moves focus one control at a time.
                path=[]
                for _ in range(limit):
                    current=focused()
                    if current==target:break
                    assert user.PostMessageW(current,0x0100,9,0);wait(lambda:focused()!=current)
                    path.append(user.GetDlgCtrlID(focused()))
                assert focused()==target,path
                return path
            starts=prop(root,'OkuRead.App.ReadStarts')
            # Tab from where Settings opens: interval, appearance, then the cover option.
            assert user.GetDlgCtrlID(focused())==1101 and tab_to(cover)==[1102,1115]
            in_view(cover,cover_hint)
            assert text_of(cover)=='&Cover original letters' and text_of(cover_hint)==cover_off
            assert user.SendMessageW(cover,0x00f0,0,0)==0 and not prop(root,'OkuRead.App.CoverLetters')
            ui_image(1,number+1)
            # Role, name, help, Space and Enter, the two announcements, the line in view.
            inspect(root,'--settings-option','1115',*forced)
            assert focused()==cover and not prop(root,'OkuRead.App.CoverLetters') and 'cover_letters' not in stored()
            # Space turns it on (the same key path a person uses).
            assert user.PostMessageW(cover,0x0100,0x20,0) and user.PostMessageW(cover,0x0101,0x20,0)
            wait(lambda:prop(root,'OkuRead.App.CoverLetters') and text_of(cover_hint)==cover_on)
            in_view(cover,cover_hint);wait(lambda:'cover_letters=1' in stored())
            # High contrast already draws its own background behind every word: the
            # option is stored but paints nothing there. Elsewhere it repaints at once.
            if contrast:
                time.sleep(.25);assert covered()==0
            else:wait(lambda:covered()==1)
            assert prop(root,'OkuRead.App.ReadStarts')==starts
            ui_image(1,number+2)
            # On to Advanced, opened with Enter; focus stays on its button.
            advanced=user.GetDlgItem(flyout,1109)
            assert tab_to(advanced)==[1110,1108,1113,1109] and not user.IsWindowVisible(shots)
            closed=rect(flyout)
            assert user.PostMessageW(advanced,0x0100,13,0);wait(lambda:user.IsWindowVisible(shots) and user.IsWindowVisible(shots_hint))
            assert focused()==advanced
            opened=rect(flyout)
            scrolled=scrolls()
            # Opening Advanced does not make Settings wider (round 8), at any text size.
            assert abs((opened.right-opened.left)-(closed.right-closed.left))<=(closed.right-closed.left)//20,(closed.right-closed.left,opened.right-opened.left)
            # Tab through Advanced reaches the screenshot option, the last one in it.
            assert tab_to(shots)==[1006,1103,1104,1107,1117]
            in_view(shots,shots_hint)
            assert text_of(shots)=='Include OkuRead text in &screenshots' and text_of(shots_hint)==shots_off
            assert user.SendMessageW(shots,0x00f0,0,0)==0 and not prop(root,'OkuRead.App.ScreenshotsShared')
            inspect(root,'--settings-option','1117')
            assert focused()==shots and not prop(root,'OkuRead.App.ScreenshotsShared')
            assert user.PostMessageW(shots,0x0100,0x20,0) and user.PostMessageW(shots,0x0101,0x20,0)
            wait(lambda:prop(root,'OkuRead.App.ScreenshotsShared') and text_of(shots_hint)==shots_on)
            in_view(shots,shots_hint)
            actual=w.DWORD();assert user.GetWindowDisplayAffinity(flyout,c.byref(actual)) and actual.value==0
            # No badge and no notice with the Settings option (decision 0025).
            assert not user.IsWindowVisible(user.GetDlgItem(root,1012)) and text_of(user.GetDlgItem(flyout,1106))==''
            assert 'screenshot' not in stored()
            ui_image(1,number+3)
            # Names, values, no overlap, inside the work area, with both options showing.
            inspect(root,'--settings',*work,*forced)
            # Tab leaves Advanced for Close settings and Quit, then wraps to the top.
            assert tab_to(user.GetDlgItem(flyout,1101))==[1105,1008,1101]
            # Both off again with Enter; each line follows and stays in view.
            for control,hint,line,name in ((cover,cover_hint,cover_off,'OkuRead.App.CoverLetters'),(shots,shots_hint,shots_off,'OkuRead.App.ScreenshotsShared')):
                tab_to(control,limit=16);in_view(control,hint)
                assert user.PostMessageW(control,0x0100,13,0)
                wait(lambda:not prop(root,name) and text_of(hint)==line);in_view(control,hint)
            wait(lambda:'cover_letters' not in stored() and covered()==0)
            assert prop(root,'OkuRead.App.ReadStarts')==starts
            user.PostMessageW(flyout,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
            # The text given to screen readers never changed.
            inspect(root,blob=oracle)
            ipc.event('native_settings_options',passed=True,case=case,high_contrast=contrast,control_scale_percent=prop(root,'OkuReadLines.ControlScalePercent'),
                      scrolled=scrolled,tab_reaches_both=True,space_and_enter=True,announced_lines_in_view=True,
                      private_desktop=True,capture_used=False,recognized_text_saved=False)
        elif case in ('settings_popup','settings_persist'):
            import_text=lambda:settings_file.read_bytes().decode('ascii')
            def popup():
                # The window exists before its choices do; open is complete at this property.
                wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
                return (windows(app.pid,'OkuReadSettings-v1') or [[None]])[0][0]
            def pick(hwnd,control,index):
                if control in (1103,1104) and not user.IsWindowVisible(user.GetDlgItem(hwnd,control)):
                    user.SendMessageW(hwnd,0x0111,1109,0)
                item=user.GetDlgItem(hwnd,control);user.SendMessageW(item,0x014e,index,0)
                user.SendMessageW(hwnd,0x0111,control|(1<<16),item)
            if case=='settings_persist':
                inspect(root,'--invoke','1007');hwnd=popup()
                # A corrupt file loads the defaults without touching the combos' meaning.
                assert user.SendMessageW(user.GetDlgItem(hwnd,1101),0x0147,0,0)==6
                assert user.SendMessageW(user.GetDlgItem(hwnd,1103),0x0147,0,0)==2
                assert user.SendMessageW(user.GetDlgItem(hwnd,1110),0x00f0,0,0)==1
                pick(hwnd,1101,7)
                wait(lambda:settings_file.exists() and b'interval_ms=5000' in settings_file.read_bytes())
                text=import_text();assert len(text)<256 and not set(text)-set('abcdefghijklmnopqrstuvwxyz-_=0123456789\n')
                assert sorted(line.split('=')[0] for line in text.splitlines()[1:])==['appearance','extra_models','gpu_ms','interval_ms','memory_ms']
                assert 'extra_models=1' in text.splitlines()
                item=user.GetDlgItem(hwnd,1110);user.SendMessageW(item,0x00f1,0,0)
                user.SendMessageW(hwnd,0x0111,1110,item)
                wait(lambda:b'extra_models=0' in settings_file.read_bytes())
                user.PostMessageW(root,0x0111,1008,0);app.wait(timeout=9);assert app.returncode==0
                app=job.start(command,stdout=sp.PIPE,stderr=sp.PIPE)
                root=wait(lambda:(windows(app.pid,'OkuReadSourceLinesControl-v1') or [[None]])[0][0])
                wait(lambda:prop(root,'OkuRead.App.Native') and prop(root,'OkuReadLines.Ready'))
                inspect(root,'--invoke','1007');hwnd=popup()
                assert user.SendMessageW(user.GetDlgItem(hwnd,1101),0x0147,0,0)==7
                assert user.SendMessageW(user.GetDlgItem(hwnd,1110),0x00f0,0,0)==0
                assert 'extra_models=0' in import_text().splitlines()
                user.PostMessageW(hwnd,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                inspect(root,'--toolbar','0','1','1') # Switches are session state, never preferences.
            else:
                read();ready()
                inspect(root,'--invoke','1007');hwnd=popup()
                inspect(root,'--settings')
                # UI council round 6: Settings lists every shortcut in one place. The list
                # is closed when Settings opens; opening it starts no read.
                generation=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
                inspect(root,'--settings-shortcuts')
                lines=lambda:[text_of(user.GetDlgItem(hwnd,1120+i)) for i in range(9)]
                # Round 10: Read document's own keys have rows of their own (1129 the
                # note above them, 1130..1133 one per key).
                document_lines=lambda:[text_of(user.GetDlgItem(hwnd,1130+i)) for i in range(4)]
                list_items=[1114]+[1120+i for i in range(9)]+[1129]+[1130+i for i in range(4)]
                listed=lambda:[bool(user.IsWindowVisible(user.GetDlgItem(hwnd,item))) for item in list_items]
                assert not any(listed()) and text_of(user.GetDlgItem(hwnd,1113))=='&Keyboard shortcuts'
                # A notification that is not a click (BN_SETFOCUS, code 6) opens nothing.
                user.SendMessageW(hwnd,0x0111,1113|(6<<16),0);assert not any(listed())
                user.SendMessageW(hwnd,0x0111,1113,0)
                assert all(listed()) and text_of(user.GetDlgItem(hwnd,1113))=='Hide &keyboard shortcuts'
                # The tray menu's order from top to bottom; Read document is under its Advanced.
                assert lines()==['Turn overlay on or off: Ctrl+Alt+G','Refresh: Ctrl+Alt+Shift+R','Show controls: Ctrl+Alt+O','Pause or resume: Ctrl+Alt+Shift+P',
                    'Auto refresh: Ctrl+Alt+Shift+A','Click through: Ctrl+Alt+Shift+C','Show text: Ctrl+Alt+Shift+T','Settings: Ctrl+Alt+Shift+S','Read document: Ctrl+Alt+T']
                assert text_of(user.GetDlgItem(hwnd,1114))=='These work from any app.'
                assert text_of(user.GetDlgItem(hwnd,1129))=='These work only inside Read document.'
                assert document_lines()==['Refresh in Read document: F5','Larger text in Read document: Ctrl+Plus',
                    'Smaller text in Read document: Ctrl+Minus','Default text size in Read document: Ctrl+0']
                inspect(root,'--settings-shortcuts');ui_image(1,16001)
                user.SendMessageW(hwnd,0x0111,1113,0);assert not any(listed())
                assert prop(root,'OkuReadLines.Generation')==generation and prop(root,'OkuRead.App.ReadStarts')==starts
                # Windows refused two shortcuts (a private mask, no key is registered): both
                # keep their lines and say so, and the note explains the word.
                user.PostMessageW(hwnd,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                user.SendMessageW(root,0x8000+168,0x1ff&~((1<<2)|(1<<4)),1)
                inspect(root,'--invoke','1007');hwnd=popup()
                inspect(root,'--settings-shortcuts')
                user.SendMessageW(hwnd,0x0111,1113,0)
                refused=lines()
                assert refused[8]=='Read document: Ctrl+Alt+T, unavailable' and refused[1]=='Refresh: Ctrl+Alt+Shift+R, unavailable'
                assert [i for i,line in enumerate(refused) if 'unavailable' in line]==[1,8]
                assert text_of(user.GetDlgItem(hwnd,1114))=='These work from any app. Unavailable means OkuRead could not get that key, usually because another app uses it. The buttons and the tray menu still work.'
                # Read document's own keys are not registered with Windows: their rows never change.
                assert not any('unavailable' in line for line in document_lines())
                inspect(root,'--settings-shortcuts');ui_image(1,16002)
                user.PostMessageW(hwnd,0x0111,1105,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                user.SendMessageW(root,0x8000+168,0x1ff,1)
                inspect(root,'--invoke','1007');hwnd=popup()
                # The selected compact flyout reveals help without replacing
                # the retained reading document or starting another OCR read.
                generation=prop(root,'OkuReadLines.Generation')
                user.SendMessageW(hwnd,0x0111,1107,0)
                help_label=c.create_unicode_buffer(80)
                user.GetWindowTextW.argtypes=[w.HWND,w.LPWSTR,c.c_int]
                user.GetWindowTextW(user.GetDlgItem(hwnd,1107),help_label,80)
                assert 'Hide' in help_label.value
                inspect(root,'--settings')
                user.SendMessageW(hwnd,0x0111,1107,0)
                user.GetWindowTextW(user.GetDlgItem(hwnd,1107),help_label,80)
                assert 'About' in help_label.value and prop(root,'OkuReadLines.Generation')==generation
                # Replacing toolbar fonts must first retire every flyout child
                # that shares the old font; no persistent Windows setting changes.
                user.SendMessageW(root,0x001a,0,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                assert not windows(app.pid,'OkuReadSettings-v1') and prop(root,'OkuRead.App.SettingsFocus')==1007
                # A posted action from that retired popup cannot reopen a document.
                user.SendMessageW(root,0x0111,1006,hwnd)
                assert not windows(kind='OkuReadNativeDocument-v1')
                inspect(root,'--invoke','1007');hwnd=popup();inspect(root,'--settings')
                # Focus enters; the first Escape closes only Settings, not the overlay.
                combo=user.GetDlgItem(hwnd,1101);generation=prop(root,'OkuReadLines.Generation')
                user.PostMessageW(combo,0x0100,0x1b,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                assert not windows(app.pid,'OkuReadSettings-v1') and user.IsWindowVisible(root) and prop(root,'OkuReadLines.Generation')==generation
                assert prop(root,'OkuRead.App.SettingsFocus')==1007
                # RAM below GPU is raised and explained.
                inspect(root,'--invoke','1007');hwnd=popup()
                pick(hwnd,1103,5);item=user.GetDlgItem(hwnd,1104);assert user.SendMessageW(item,0x0147,0,0)==2 # 15 minutes equals GPU.
                pick(hwnd,1104,0);assert user.SendMessageW(item,0x0147,0,0)==2
                notice=c.create_unicode_buffer(256);user.GetWindowTextW.argtypes=[w.HWND,w.LPWSTR,c.c_int];user.GetWindowTextW(user.GetDlgItem(hwnd,1106),notice,256)
                assert 'RAM' in notice.value and 'GPU' in notice.value
                wait(lambda:b'memory_ms=900000' in settings_file.read_bytes() and b'gpu_ms=900000' in settings_file.read_bytes())
                # Deactivation dismisses without capture or input injection.
                user.SendMessageW(hwnd,0x0006,0,0);wait(lambda:not prop(root,'OkuRead.App.SettingsOpen'))
                # Own surface is gone before a capture barrier.
                inspect(root,'--invoke','1007');hwnd=popup()
                activate();starts=prop(root,'OkuRead.App.ReadStarts');user.SendMessageW(root,0x8000+150,2101,0)
                assert not windows(app.pid,'OkuReadSettings-v1');wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts);ready()
                inspect(root,blob=oracle)
                # Quit from the popup leaves through the common path below.
                inspect(root,'--invoke','1007');hwnd=popup()
            ipc.event('native_settings',passed=True,case=case,private_desktop=True,capture_used=False)
        elif case.startswith('reflow_') or case.startswith('theme_'):
            def image(which,index):
                if images:
                    user.SetPropW(root,'OkuRead.Test.ImageSaved',None);user.SendMessageW(root,0x8000+153,which,index);assert prop(root,'OkuRead.Test.ImageSaved')
            work=['--work','640','1024'] if case=='reflow_narrow' else []
            if case=='reflow_100':work=['--work',*settings_work]
            if case=='theme_contrast':work+=['--forced-contrast']
            inspect(root,'--geometry',*work);inspect(root,'--toolbar','0','1','1');inspect(root,'--main-only')
            if case in scales:
                assert prop(root,'OkuReadLines.ControlScalePercent')==scales[case], 'Toolbar silently reduced the requested text size'
            # The compact layout may fit without a scrollbar. Geometry and
            # focus checks still prove every action reachable at full text size.
            ipc.event('native_toolbar_scale',case=case,control_scale_percent=prop(root,'OkuReadLines.ControlScalePercent'))
            variant=int(prop(root,'OkuReadLines.ControlScalePercent'))*10+(1 if case=='reflow_narrow' else 2 if case=='theme_dark' else 3 if case=='theme_light' else 4 if case=='theme_contrast' else 0)
            ui_image(0,40000+variant) # The strip before anything has been read.
            read();ready();inspect(root,blob=oracle);inspect(root,'--geometry',*work)
            ui_menu_image(60000+variant) # The tray menu with a snapshot ready.
            inspect(root,'--invoke','1007');wait(lambda:prop(root,'OkuRead.App.SettingsOpen'))
            collapsed=10000+int(prop(root,'OkuReadLines.ControlScalePercent'))*10+(1 if case=='reflow_narrow' else 2 if case=='theme_dark' else 3 if case=='theme_light' else 4 if case=='theme_contrast' else 0)
            image(1,collapsed) # Settings as it opens, before Advanced is expanded.
            def keyboard_expand(button,first_row):
                # Drive the popup's normal dialog-key routing on its private desktop.
                for _ in range(12):
                    current=focused()
                    if current==button:break
                    assert user.PostMessageW(current,0x0100,9,0) # Tab
                    wait(lambda:focused()!=current)
                assert focused()==button
                assert user.PostMessageW(button,0x0100,13,0) # Enter
                wait(lambda:user.IsWindowVisible(first_row))
                assert focused()==button
            # UI council round 6: the shortcuts list is opened with the keyboard at every
            # text size and appearance, checked, pictured and closed again with Enter.
            flyout=windows(app.pid,'OkuReadSettings-v1')[0][0]
            keys=user.GetDlgItem(flyout,1113)
            def interval_layout():
                label=None
                @callback
                def find_interval(hwnd,_):
                    nonlocal label
                    if text_of(hwnd)=='Auto refresh &interval':label=hwnd
                    return True
                user.EnumChildWindows(flyout,find_interval,0)
                a,b,popup=w.RECT(),w.RECT(),w.RECT()
                assert label and user.GetWindowRect(label,c.byref(a))
                assert user.GetWindowRect(user.GetDlgItem(flyout,1101),c.byref(b))
                assert user.GetWindowRect(flyout,c.byref(popup))
                return dict(scrolling=bool(user.GetWindowLongW(flyout,-16)&0x00200000),
                            label_to_value_y=b.top-a.top, flyout_width=popup.right-popup.left,
                            side_by_side=a.right<=b.left and a.top<b.bottom and b.top<a.bottom)
            if case=='reflow_100':
                before=interval_layout()
                assert not before['scrolling'] and before['side_by_side'],before
            keyboard_expand(keys,user.GetDlgItem(flyout,1120))
            def keys_in_view():
                area=w.RECT();button=w.RECT();assert user.GetWindowRect(flyout,c.byref(area)) and user.GetWindowRect(keys,c.byref(button))
                return area.top<=button.top<button.bottom<=area.bottom
            wait(keys_in_view)
            inspect(root,'--settings-shortcuts');image(1,collapsed+10000)
            if case=='reflow_100':
                wait(lambda:interval_layout()['scrolling'])
                after=interval_layout()
                ipc.event('native_settings_scroll_layout',before=before,after=after)
                assert after['side_by_side'] and after['flyout_width']==before['flyout_width'],after
                # The label stays beside its value. One pixel of centring may differ once the
                # scroll bar narrows the rows (seen with the longer shortcut list: -6 against -7).
                assert abs(after['label_to_value_y']-before['label_to_value_y'])<=1,(before,after)
                user.SendMessageW(keys,0x0100,0x24,0) # Home
                image(1,collapsed+30000)
            if user.GetWindowLongW(flyout,-16)&0x00200000:
                # Settings scrolls at this size. The lines take no keyboard focus, so Page
                # Down and End on the list's own button are the keyboard way to the rest.
                at=user.GetScrollPos(flyout,1)
                user.SendMessageW(keys,0x0100,0x22,0);assert user.GetScrollPos(flyout,1)>at and focused()==keys
                user.SendMessageW(keys,0x0100,0x23,0)
                area=w.RECT();last=w.RECT();assert user.GetWindowRect(flyout,c.byref(area)) and user.GetWindowRect(user.GetDlgItem(flyout,1133),c.byref(last))
                assert area.top<=last.top<last.bottom<=area.bottom and focused()==keys
                image(1,collapsed+20000)
            assert focused()==keys and user.PostMessageW(keys,0x0100,13,0)
            wait(lambda:not user.IsWindowVisible(user.GetDlgItem(flyout,1120)));assert focused()==keys
            large_text=case in ('reflow_narrow','reflow_225')
            if large_text:
                popup=windows(app.pid,'OkuReadSettings-v1')[0][0]
                keyboard_expand(user.GetDlgItem(popup,1109),user.GetDlgItem(popup,1006))
            inspect(root,'--settings',*work)
            number=int(prop(root,'OkuReadLines.ControlScalePercent'))*10+(1 if case=='reflow_narrow' else 2 if case=='theme_dark' else 3 if case=='theme_light' else 4 if case=='theme_contrast' else 0)
            image(0,number);image(1,number)
            ui_cues(root);ui_image(0,80000+number) # The strip with its access-key underlines shown.
            if large_text:
                def rect(hwnd):
                    box=w.RECT();assert user.GetWindowRect(hwnd,c.byref(box));return box
                def revealed(disclosure,row):
                    # The posted Enter handler lays out and then shows the content, and
                    # scrolls it into view after that. Wait for both the disclosure and
                    # the content to reach their bounds.
                    def placed():
                        area=rect(popup);button=rect(disclosure);content=rect(row)
                        return (area.top<=button.top<button.bottom<=content.top<area.bottom and
                                (content.bottom<=area.bottom or button.top==area.top))
                    wait(placed)
                    assert focused()==disclosure
                revealed(user.GetDlgItem(popup,1109),user.GetDlgItem(popup,1006))
                help_row=None
                @callback
                def find_help(hwnd,_):
                    nonlocal help_row
                    name=c.create_unicode_buffer(256)
                    user.SendMessageW(hwnd,0x000d,len(name),c.addressof(name))
                    if name.value.startswith('Models move from GPU'):help_row=hwnd
                    return True
                user.EnumChildWindows(popup,find_help,0)
                assert help_row
                keyboard_expand(user.GetDlgItem(popup,1107),help_row)
                revealed(user.GetDlgItem(popup,1107),help_row)

            ipc.event('native_toolbar_view',passed=True,case=case,private_desktop=True,capture_used=False)
        elif case in ('latency_dense','latency_fragmented128','latency_fragmented512'):
            paragraphs=512 if case!='latency_fragmented128' else 128
            words=512 if case=='latency_dense' else 2*paragraphs
            for iteration in range(6 if case=='latency_dense' else 16):
                activate();before=prop(root,'OkuReadLines.Generation');started=time.perf_counter_ns()
                user.SendMessageW(root,0x8000+150,2101,0)
                end=time.monotonic()+15
                while not (prop(root,'OkuReadLines.Generation')>before and not prop(root,'OkuReadLines.Busy') and
                           prop(root,'OkuRead.Latency.Generation')==prop(root,'OkuReadLines.Generation')):
                    assert time.monotonic()<end and app.poll() is None
                    time.sleep(.001)
                flushed=c.c_size_t()
                assert user.SendMessageTimeoutW(root,0,0,0,2,2000,c.byref(flushed))
                wall_ms=(time.perf_counter_ns()-started)/1e6
                assert prop(root,'OkuReadLines.Count')==paragraphs and prop(root,'OkuRead.App.DocumentWords')==words
                fields={name:prop(root,'OkuRead.Latency.'+name)/1000 for name in latency_fields}
                if iteration:
                    assert prop(root,'OkuRead.App.CaptureRetained') and not prop(root,'OkuRead.Latency.HideBatch')
                ipc.event('native_latency_iteration',iteration=iteration,total_ms=round(wall_ms,4),**fields,
                          raster_allocations=prop(root,'OkuRead.Latency.RasterAllocations'),
                          raster_peak_bytes=prop(root,'OkuRead.Latency.RasterPeakBytes'),
                          raster_workspace_peak_bytes=prop(root,'OkuRead.Latency.RasterWorkspacePeakBytes'),
                          raster_workers=prop(root,'OkuRead.Latency.RasterWorkers'),
                          visuals=prop(root,'OkuRead.Latency.Visuals'),targets=prop(root,'OkuRead.Latency.Targets'),
                          words=words,private_desktop=True,capture_used=False,physical_input_sent=False,**resources())
            inspect(root,blob=oracle)
        elif case in ('held_refresh','held_close','held_failed'):
            def settled(previous=0):
                # Generation is published before the old view retires; the
                # latency generation is written after retirement completes.
                wait(lambda:prop(root,'OkuReadLines.Generation')>previous and not prop(root,'OkuReadLines.Busy') and prop(root,'OkuRead.Latency.Generation')==prop(root,'OkuReadLines.Generation'))
                return prop(root,'OkuReadLines.Generation')
            def hold(mode,blob):
                nonlocal holder
                user.SetPropW(root,'OkuRead.Probe.OverlayHeld',None);user.SetPropW(root,'OkuRead.Probe.Check',None)
                holder=job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--hold-overlay',mode],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
                holder.stdin.write(blob);holder.stdin.close();holder.stdin=None
                wait(lambda:prop(root,'OkuRead.Probe.OverlayHeld'))
            def judged():
                user.SetPropW(root,'OkuRead.Probe.Check',1);output,errors=holder.communicate(timeout=10)
                assert not errors
                for line in output.splitlines():
                    row=json.loads(line)
                    if not row.get('passed'):ipc.event('native_held_probe',case=case,**{k:row[k] for k in ('check_line','hresult') if type(row.get(k)) is int})
                return holder.returncode,output
            read();generation=settled();blob=expected('changing',generation);inspect(root,blob=blob);phase=3
            if case=='held_refresh':
                hold('retired',blob);read();generation=settled(generation)
                code,output=judged();assert code==0 and b'native_overlay_held_element' in output
                blob=expected('changing',generation);inspect(root,blob=blob)
                # Negative control: the oracle must notice retired text is gone.
                hold('retained',blob);read();generation=settled(generation)
                code,_=judged();assert code!=0
                inspect(root,blob=expected('changing',generation));checks+=1
            elif case=='held_close':
                hold('retired',blob);close_overlay()
                code,output=judged();assert code==0 and b'native_overlay_held_element' in output
            else:
                kernel=c.WinDLL('kernel32',use_last_error=True)
                kernel.OpenProcess.argtypes,kernel.OpenProcess.restype=[w.DWORD,w.BOOL,w.DWORD],w.HANDLE
                kernel.TerminateProcess.argtypes=[w.HANDLE,w.UINT];kernel.CloseHandle.argtypes=[w.HANDLE]
                hold('retained',blob)
                worker=kernel.OpenProcess(0x100000|1,False,prop(root,'OkuRead.App.WorkerPid'));assert worker
                try:
                    starts=prop(root,'OkuRead.App.ReadStarts');activate();user.SendMessageW(root,0x8000+150,2101,0)
                    wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts);assert kernel.TerminateProcess(worker,9)
                finally:kernel.CloseHandle(worker)
                wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
                assert prop(root,'OkuReadLines.Generation')==generation
                code,output=judged();assert code==0 and b'native_overlay_held_element' in output
                inspect(root,blob=blob)
            ipc.event('native_held_overlay',passed=True,case=case,private_desktop=True,capture_used=False)
        elif case=='resources':
            idle=resources();read();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'));first=resources();rows=[]
            for _ in range(60):
                before=prop(root,'OkuReadLines.Generation');activate();user.SendMessageW(root,0x8000+150,2101,0)
                wait(lambda:prop(root,'OkuReadLines.Generation')>before and not prop(root,'OkuReadLines.Busy') and prop(root,'OkuRead.Latency.Generation')==prop(root,'OkuReadLines.Generation'))
                rows.append(resources())
            ipc.event('native_resource_samples',first=first,rows=rows,private_desktop=True,capture_used=False)
            for key in ('top_level','reading_roots','reading_children','drawing_planes'):assert all(row[key]==first[key] for row in rows)
            assert first['reading_roots'] in (1,128) and first['reading_children']==128
            def upward_excursion(values):
                low=values[0];growth=0
                for value in values:
                    low=min(low,value);growth=max(growth,value-low)
                return growth
            # Asynchronous OS/provider cache releases may lower the count.
            # A falling count is not a leak; retain the same two-object bound
            # on every later rise, including rises after an earlier release.
            assert upward_excursion([10,9,8,7,6])==0
            assert upward_excursion([10,8,7,8,9,10])==3
            user_growth=upward_excursion([first['user_objects']]+[r['user_objects'] for r in rows])
            gdi_growth=upward_excursion([first['gdi_objects']]+[r['gdi_objects'] for r in rows])
            ipc.event('native_resource_growth',user_objects=user_growth,gdi_objects=gdi_growth,limit=2,private_desktop=True,capture_used=False)
            assert user_growth<=2 and gdi_growth<=2
            close_overlay();cleared=resources()
            assert not cleared['reading_roots'] and not cleared['reading_children'] and not cleared['drawing_planes'] and cleared['top_level']==idle['top_level']
            ipc.event('native_resources',passed=True,idle=idle,first=first,last=rows[-1],cleared=cleared,private_bytes_growth=rows[-1]['private_bytes']-rows[0]['private_bytes'],private_bytes_series=[r['private_bytes'] for r in rows[::10]]+[rows[-1]['private_bytes']],private_desktop=True,capture_used=False)
        elif case=='surface_memory':
            # Read-only OS counters; this neither loads nor measures GPU work.
            def gpu():
                query="(Get-Counter -ErrorAction Stop '\\GPU Process Memory(pid_%d_*)\\*').CounterSamples | Group-Object {$_.Path.Split('\\')[-1]} | ForEach-Object { $_.Name+'='+[long](($_.Group | Measure-Object CookedValue -Sum).Sum) }"%app.pid
                done=sp.run(['powershell','-NoProfile','-NonInteractive','-Command',query],capture_output=True,text=True,timeout=20,creationflags=0x08000000)
                return dict(line.split('=') for line in done.stdout.split() if '=' in line)
            idle=gpu();read();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
            user.SetThreadDpiAwarenessContext.argtypes,user.SetThreadDpiAwarenessContext.restype=[c.c_void_p],c.c_void_p
            assert user.SetThreadDpiAwarenessContext(c.c_void_p(-4))
            hosts=windows(app.pid,'OkuReadSourceReadingBlock-v1');pixels=0
            for hwnd,_,_ in hosts:
                area=w.RECT();assert user.GetWindowRect(hwnd,c.byref(area))
                width,height=area.right-area.left,area.bottom-area.top
                assert 0<width<=8192 and 0<height<=8192 and width*height<=4194304
                pixels+=width*height
            assert hosts and pixels<=8388608
            ipc.event('native_surface_memory',idle=idle,published=gpu(),hosts=len(hosts),host_pixels=pixels,extent_bound_verified=True,actual_gpu_memory_verified=False,private_desktop=True,capture_used=False)
        elif case=='monitor_geometry':
            read();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
            assert prop(root,'OkuReadLines.Count')==80
            monitors=((-1200,-800,1024,768),(1000,600,640,1024));rectangles=[]
            # The harness is otherwise DPI-unaware; compare physical source coordinates.
            user.SetThreadDpiAwarenessContext.argtypes,user.SetThreadDpiAwarenessContext.restype=[c.c_void_p],c.c_void_p
            assert user.SetThreadDpiAwarenessContext(c.c_void_p(-4))
            for hwnd,_,_ in windows(app.pid,'OkuReadSourceReadingBlock-v1'):
                area=w.RECT();assert user.GetWindowRect(hwnd,c.byref(area));rectangles.append((area.left,area.top,area.right,area.bottom))
                for dpi in (144,192,96):
                    user.SendMessageW(hwnd,0x02e0,dpi|(dpi<<16),0)
                    after=w.RECT();assert user.GetWindowRect(hwnd,c.byref(after))
                    assert (after.left,after.top,after.right,after.bottom)==rectangles[-1]
            ipc.event('native_monitor_rectangles',rectangles=rectangles[:8],count=len(rectangles))
            assert len(rectangles)==2
            for left,top,right,bottom in rectangles:
                assert any(left>=x and top>=y and right<=x+width and bottom<=y+height for x,y,width,height in monitors)
            inspect(root,blob=oracle)
            ipc.event('native_monitor_geometry',passed=True,reading_roots=len(rectangles),private_desktop=True,capture_used=False)
        else:
            read()
            if case in ('close_publication','close_targets'):
                # Hide/revocation precedes retirement when Close reenters a
                # publication checkpoint. Wait for the outer stack to unwind,
                # rather than racing its intermediate source-count property.
                wait(lambda:prop(root,'OkuRead.Test.CloseSettled'))
                assert not user.IsWindowVisible(root) and prop(root,'OkuRead.App.ReadStarts')
                assert prop(root,'OkuRead.Test.CloseDuringPublication')
                assert not prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Count')
                assert not [x for x in windows(app.pid) if x[2].startswith('OkuRead') and user.IsWindowVisible(x[0])]
                if case=='close_targets':
                    wait(lambda:not resources()['reading_roots'],timeout=2);left=resources();assert not left['reading_children'] and not left['drawing_planes']
                user.SendMessageW(root,0x8000+150,2102,0);read();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                inspect(root,blob=oracle)
            elif case in ('deadline','invalid'):
                ready();assert prop(root,'OkuReadLines.RefreshFailed') and not prop(root,'OkuReadLines.Generation')
                if case=='invalid':ui_image(0,5001)
                inspect(root,'--main-only');inspect(root,'--invoke','1006');assert not windows(kind='OkuReadNativeDocument-v1')
            elif case in ('stall_close','toggle_busy'):
                wait(lambda:prop(root,'OkuReadLines.Busy') and prop(root,'OkuRead.App.WorkerPid') and prop(root,'OkuRead.App.ReadStarts'));inspect(root,'--main-only','--busy')
                if case=='toggle_busy':
                    starts=prop(root,'OkuRead.App.ReadStarts')
                    user.SendMessageW(root,0x0312,1,0)
                    wait(lambda:not user.IsWindowVisible(root),timeout=2)
                    assert not prop(root,'OkuReadLines.Generation') and prop(root,'OkuRead.App.ReadStarts')==starts
                else:close_overlay()
                assert app.poll() is None
                wait(lambda:not prop(root,'OkuRead.App.WorkerPid'),timeout=7)
            else:
                wait(lambda:prop(root,'OkuReadLines.Generation'));ready()
                phase=3
                if case=='visual_failure':
                    assert not prop(root,'OkuReadLines.Count') and prop(root,'OkuRead.App.DocumentWords')==3
                    # The announcement carries a problem code; its last number is a three-digit
                    # FNV-1a code of the failure's fixed message (stored plus one).
                    code=2166136261
                    for byte in b'Generated visual failure.':code=((code^byte)*16777619)&0xffffffff
                    assert prop(root,'OkuRead.App.PlacementFailureReason')==code%1000+1 and prop(root,'OkuRead.App.PlacementFailureStage')
                    inspect(root,'--main-only');ui_image(0,5002)
                elif case=='fail_target':
                    assert not prop(root,'OkuReadLines.Count') and prop(root,'OkuRead.App.DocumentWords')==256
                    left=resources();assert not left['reading_roots'] and not left['reading_children'] and not left['drawing_planes']
                    inspect(root,'--main-only')
                else:
                    inspect(root,blob=oracle);inspect(root,'--wrong-text',blob=oracle,negative=True)
                if case=='dense':assert prop(root,'OkuReadLines.Count')==512 and prop(root,'OkuRead.App.DocumentWords')==512
                if case=='publication':
                    assert prop(root,'OkuRead.Latency.VisibilityBatch')
                    inspect(root,'--move-controls',blob=oracle)
                if case in ('document','document_reopen','refresh_document','close_paths','document_close_paths','dense','generated','large_controls','visual_failure','doc_stall','cached_range','worker_failure','hotkey_toggle','document_narrow'):
                    doc= document();inspect(root,'--document-pid',str(doc[1]),blob=oracle)
                    if case in ('worker_failure','refresh_document'):doc_image(doc,7001 if case=='worker_failure' else 7101,'open')
                    if case=='document':ui_cues(doc[0]);doc_image(doc,7201,'access keys shown')
                    inspect(root,'--document-pid',str(doc[1]),'--wrong-text',blob=oracle,negative=True)
                    if case in ('document','large_controls'):
                        inspect(root,'--document-pid',str(doc[1]),'--document-size',blob=oracle)
                    if case=='document':
                        # Alt+L and Alt+S reach Larger and Smaller from the text (our own key messages).
                        def size_line():
                            text=c.create_unicode_buffer(64);user.SendMessageW(user.GetDlgItem(doc[0],1006),0x000d,64,c.addressof(text));return text.value
                        first_size=size_line();assert first_size.startswith('Text size ')
                        user.PostMessageW(user.GetDlgItem(doc[0],1001),0x0106,ord('l'),0x20000000);wait(lambda:size_line()!=first_size)
                        user.PostMessageW(user.GetDlgItem(doc[0],1001),0x0106,ord('s'),0x20000000);wait(lambda:size_line()==first_size)
                    if case=='document':
                        # Without screenshot testing there is no testing badge.
                        badge=user.GetDlgItem(doc[0],1009);assert not badge or not user.IsWindowVisible(badge)
                    if case=='document_narrow':
                        # 225 % text in a narrow window: images first (design evidence), then the checks.
                        # This script is not DPI aware: sizes below are 96-DPI logical units.
                        doc_image(doc,7401,'225 percent, default size')
                        assert user.SetWindowPos(doc[0],None,0,0,420,680,0x0016);doc_image(doc,7402,'225 percent, 420 by 680')
                        assert user.SetWindowPos(doc[0],None,0,0,300,680,0x0016);doc_image(doc,7405,'225 percent, 300 by 680 asked')
                        inspect(root,'--document-pid',str(doc[1]),'--document-narrow',blob=oracle)
                        doc_image(doc,7403,'225 percent, narrowest, largest text')
                        # F5 in the document refreshes, like Refresh (our own posted key; no input is sent).
                        old_generation=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
                        # The window may have been replaced since it was found: find it again and check the post.
                        doc=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')])[0];pane=user.GetDlgItem(doc[0],1001);assert pane
                        assert user.PostMessageW(pane,0x0100,0x74,0)
                        wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts)
                        wait(lambda:prop(root,'OkuReadLines.Generation')!=old_generation and not prop(root,'OkuReadLines.Busy'))
                        new_doc=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if x[1]!=doc[1] and user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')])[0]
                        doc_image(new_doc,7404,'after F5')
                        inspect(root,'--document-pid',str(new_doc[1]),blob=oracle)
                if case=='document_reopen':
                    generation=prop(doc[0],'OkuRead.Document.Generation');old=doc
                    holder=job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--document-pid',str(doc[1]),'--hold-live-range'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
                    holder.stdin.write(oracle);holder.stdin.close();holder.stdin=None
                    wait(lambda:prop(doc[0],'OkuRead.Probe.RangeHeld'))
                    for _ in range(8):
                        before=prop(old[0],'OkuRead.Test.Refocused')
                        user.SendMessageW(root,0x0312,3,0) # Our own Read document handler, not physical delivery.
                        wait(lambda:not user.IsWindow(old[0]) or prop(old[0],'OkuRead.Test.Refocused')>before)
                        assert user.IsWindow(old[0]) and prop(old[0],'OkuRead.Document.Generation')==generation
                        assert [x for x in windows(kind='OkuReadNativeDocument-v1') if user.IsWindowVisible(x[0])]==[old]
                        inspect(root,'--document-pid',str(old[1]),blob=oracle)
                    user.SetPropW(old[0],'OkuRead.Probe.RangeCheck',1);output,errors=holder.communicate(timeout=5)
                    assert holder.returncode==0 and not errors and b'native_app_document' in output
                    kernel=c.WinDLL('kernel32',use_last_error=True)
                    kernel.OpenProcess.argtypes,kernel.OpenProcess.restype=[w.DWORD,w.BOOL,w.DWORD],w.HANDLE
                    kernel.TerminateProcess.argtypes=[w.HANDLE,w.UINT];kernel.CloseHandle.argtypes=[w.HANDLE]
                    process=kernel.OpenProcess(0x100000|1,False,old[1]);assert process
                    try:assert kernel.TerminateProcess(process,9)
                    finally:kernel.CloseHandle(process)
                    wait(lambda:not user.IsWindow(old[0]))
                    user.SendMessageW(root,0x0312,3,0)
                    fresh=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if x[1]!=old[1] and user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')])[0]
                    assert prop(fresh[0],'OkuRead.Document.Generation')==generation
                    inspect(root,'--document-pid',str(fresh[1]),blob=oracle)
                    ipc.event('native_document_refocus',passed=True,same_window=True,same_process=True,generation=generation,requests=8)
                elif case=='refresh_document':
                    def text_size(window):
                        text=c.create_unicode_buffer(64)
                        user.SendMessageW(user.GetDlgItem(window,1006),0x000d,64,c.addressof(text))
                        words=text.value.split()
                        return int(words[2]) if len(words)==4 else None
                    old_generation=prop(root,'OkuReadLines.Generation');old_hwnd=root;before=w.RECT();user.GetWindowRect(root,c.byref(before))
                    user.SendMessageW(user.GetDlgItem(root,1003),0x00f5,0,0);assert prop(root,'OkuReadLines.ReadingTargets')==1
                    # The person moves and narrows the document (our own end-of-move
                    # notification; no input is sent), then refreshes.
                    assert user.SetWindowPos(doc[0],None,48,64,560,620,0x0014);user.SendMessageW(doc[0],0x0232,0,0)
                    placed=w.RECT();assert user.GetWindowRect(doc[0],c.byref(placed))
                    initial=text_size(doc[0])
                    inspect(root,'--document-pid',str(doc[1]),'--invoke','1004')
                    wait(lambda:text_size(doc[0])==initial+2)
                    doc_image(doc,7102,'after Larger text')
                    read();wait(lambda:prop(root,'OkuReadLines.Generation')!=old_generation and not prop(root,'OkuReadLines.Busy'))
                    new_doc=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1') if x[1]!=doc[1] and user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')])[0]
                    doc_image(new_doc,7103,'after Refresh')
                    # The new document opens where the person left the old one, and is not stale.
                    reopened=w.RECT();assert user.GetWindowRect(new_doc[0],c.byref(reopened))
                    assert (reopened.left,reopened.top,reopened.right,reopened.bottom)==(placed.left,placed.top,placed.right,placed.bottom)
                    assert not prop(new_doc[0],'OkuRead.Document.Stale')
                    after=w.RECT();user.GetWindowRect(root,c.byref(after));assert (before.left,before.top,before.right,before.bottom)==(after.left,after.top,after.right,after.bottom) and root==old_hwnd
                    assert prop(root,'OkuReadLines.ReadingTargets')==1 and not user.IsWindow(doc[0])
                    inspect(root,'--document-pid',str(new_doc[1]),blob=oracle)
                    refreshed=text_size(new_doc[0])
                    starts=prop(root,'OkuRead.App.ReadStarts')
                    user.SendMessageW(root,0x8000+150,2108,0) # Tray Advanced: Larger reading text.
                    def resized_document():
                        return [x for x in windows(kind='OkuReadNativeDocument-v1')
                                if user.IsWindowVisible(x[0]) and prop(x[0],'OkuRead.Document.Generation')
                                and (size:=text_size(x[0])) is not None and size!=refreshed]
                    resized=wait(resized_document)[0]
                    doc_image(resized,7104,'after tray Larger reading text')
                    assert refreshed==initial+2 and resized==new_doc and text_size(resized[0])==initial+4
                    assert prop(root,'OkuRead.App.ReadStarts')==starts
                    # Two quick size commands followed by Refresh from the
                    # document must keep both steps, even before its reply arrives.
                    generation=prop(resized[0],'OkuRead.Document.Generation')
                    for command_id in (1004,1004,1005):
                        assert user.PostMessageW(resized[0],0x0111,command_id,0)
                    wait(lambda:prop(root,'OkuReadLines.Generation')>generation and not prop(root,'OkuReadLines.Busy'))
                    latest=wait(lambda:[x for x in windows(kind='OkuReadNativeDocument-v1')
                                       if x[1]!=resized[1] and user.IsWindowVisible(x[0])
                                       and prop(x[0],'OkuRead.Document.Generation')>generation])[0]
                    assert text_size(latest[0])==initial+8
                    # The old process cannot undo a new document's size. A
                    # reset from the current generation restores startup scale.
                    reset=0x8000+182
                    assert user.PostMessageW(root,reset,resized[1],generation)
                    assert user.PostMessageW(latest[0],0x0111,1003,0)
                    wait(lambda:text_size(latest[0])==initial+6)
                    assert user.PostMessageW(root,reset,latest[1],prop(latest[0],'OkuRead.Document.Generation'))
                    wait(lambda:text_size(latest[0])==initial)
                    ipc.event('native_document_size_sync',passed=True,initial=initial,refreshed=refreshed,
                              tray_size=initial+4,same_window=True,same_process=True,queued_steps=True,reset=True)
                elif case=='document_close_paths':
                    for method in ('close','system','button','escape'):
                        if method=='close':user.PostMessageW(doc[0],0x0010,0,0)
                        elif method=='system':user.PostMessageW(doc[0],0x0112,0xf060,0)
                        elif method=='button':inspect(root,'--document-pid',str(doc[1]),'--invoke','1002')
                        else:user.PostMessageW(user.GetDlgItem(doc[0],1001),0x0100,0x1b,0)
                        wait(lambda:not user.IsWindowVisible(root) and not user.IsWindow(doc[0]) and not prop(root,'OkuReadLines.Generation'),timeout=4)
                        assert app.poll() is None and not prop(root,'OkuReadLines.Generation')
                        user.SendMessageW(root,0x8000+150,2102,0);read();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                        doc=document();inspect(root,'--document-pid',str(doc[1]),blob=oracle)
                elif case=='close_paths':
                    phase=4
                    for method in ('close','system','button','escape'):
                        close_overlay(method)
                        wait(lambda:not windows(kind='OkuReadNativeDocument-v1'),timeout=4)
                        second=job.start([str(directory/'oku_read.exe'),'--private-app','--private-worker','protocol'])
                        second.wait(timeout=2);assert second.returncode==0
                        wait(lambda:user.IsWindowVisible(root));assert not prop(root,'OkuReadLines.Generation')
                        read();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                elif case=='coalesce':
                    activate();old_generation=prop(root,'OkuReadLines.Generation')
                    for _ in range(3):user.SendMessageW(root,0x8000+150,2101,0) # Explicit Refresh, not the toggle chord.
                    wait(lambda:prop(root,'OkuReadLines.Generation')>old_generation+1 and not prop(root,'OkuReadLines.Busy'))
                    inspect(root,blob=oracle)
                elif case=='hotkey_reopen':
                    close_overlay();read(invoke=False)
                    wait(lambda:user.IsWindowVisible(root) and prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                    inspect(root,blob=oracle)
                elif case=='hotkey_toggle':
                    for _ in range(3):
                        starts=prop(root,'OkuRead.App.ReadStarts')
                        user.SendMessageW(root,0x0312,1,0)
                        wait(lambda:not user.IsWindowVisible(root) and not user.IsWindow(doc[0]) and not prop(root,'OkuReadLines.Generation'),timeout=4)
                        assert not prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Count')
                        assert prop(root,'OkuRead.App.ReadStarts')==starts and app.poll() is None
                        read(invoke=False)
                        wait(lambda:user.IsWindowVisible(root) and prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                        assert prop(root,'OkuRead.App.ReadStarts')==starts+1
                        inspect(root,blob=oracle)
                        doc=document();inspect(root,'--document-pid',str(doc[1]),blob=oracle)
                elif case in ('doc_stall','cached_range'):
                    probe=job.start([str(directory/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),'--document-pid',str(doc[1]),'--hold-range'],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE)
                    probe.stdin.write(oracle);probe.stdin.close();probe.stdin=None
                    wait(lambda:prop(doc[0],'OkuRead.Probe.RangeHeld'))
                    if case=='doc_stall':user.PostMessageW(doc[0],0x8000+200,0,0);time.sleep(.05)
                    close_overlay();wait(lambda:not user.IsWindow(doc[0]),timeout=4)
                    out,err=probe.communicate(timeout=5);assert probe.returncode==0 and not err
                    assert any(json.loads(row).get('cached_range_retired') for row in out.splitlines())
                    user.SendMessageW(root,0x8000+150,2102,0);inspect(root,'--main-only')
                elif case=='worker_failure':
                    kernel=c.WinDLL('kernel32',use_last_error=True)
                    kernel.OpenProcess.argtypes,kernel.OpenProcess.restype=[w.DWORD,w.BOOL,w.DWORD],w.HANDLE
                    kernel.QueryFullProcessImageNameW.argtypes=[w.HANDLE,w.DWORD,w.LPWSTR,c.POINTER(w.DWORD)]
                    kernel.TerminateProcess.argtypes=[w.HANDLE,w.UINT];kernel.CloseHandle.argtypes=[w.HANDLE]
                    worker=kernel.OpenProcess(0x100000|0x1000|1,False,prop(root,'OkuRead.App.WorkerPid'));assert worker
                    try:
                        path=c.create_unicode_buffer(32768);size=w.DWORD(len(path));assert kernel.QueryFullProcessImageNameW(worker,0,path,c.byref(size))
                        assert Path(path.value).resolve()==(directory/'oku_read_worker.exe').resolve()
                        previous=prop(root,'OkuReadLines.Generation');starts=prop(root,'OkuRead.App.ReadStarts')
                        user.SetPropW(root,'OkuRead.Test.StallWorker',1)
                        activate();user.SendMessageW(root,0x8000+150,2101,0)
                        wait(lambda:prop(root,'OkuRead.App.ReadStarts')>starts);assert kernel.TerminateProcess(worker,9)
                    finally:kernel.CloseHandle(worker)
                    wait(lambda:not prop(root,'OkuReadLines.Busy') and prop(root,'OkuReadLines.RefreshFailed'))
                    user.SetPropW(root,'OkuRead.Test.StallWorker',None)
                    assert prop(root,'OkuReadLines.Generation')==previous;inspect(root,blob=oracle)
                    restored=document();inspect(root,'--document-pid',str(restored[1]),blob=oracle)
                    doc_image(restored,7002,'after a failed refresh')
                    # The reopened document says that the read failed, in its title and above the text.
                    name=c.create_unicode_buffer(512);user.GetWindowTextW(restored[0],name,512)
                    assert prop(restored[0],'OkuRead.Document.Stale') and name.value.startswith('OkuRead — Read document — '+status_text().split(' · ')[0]+', earlier text kept'),(name.value,status_text())
                    assert not prop(doc[0],'OkuRead.Document.Stale') or not user.IsWindow(doc[0])
                    read();wait(lambda:prop(root,'OkuReadLines.Generation')>previous and not prop(root,'OkuReadLines.Busy'))
                    inspect(root,blob=oracle)
                elif case=='policy':
                    user.GetWindow.argtypes,user.GetWindow.restype=[w.HWND,w.UINT],w.HWND
                    tips=[h for h,_,_ in windows(app.pid,'tooltips_class32') if user.GetWindow(h,4)==root]
                    assert len(tips)==1, 'The strip must own a stock tooltip'
                    tip=tips[0]
                    assert user.SendMessageW(tip,0x400+13,0,0)==8 # TTM_GETTOOLCOUNT
                    assert user.SendMessageW(tip,0x400+21,2,0)>=30000 # TTM_GETDELAYTIME, TTDT_AUTOPOP
                    def hint(button,expected):
                        focus=focused()
                        user.SendMessageW(root,0x8000+153,4,button)
                        assert prop(root,'OkuRead.Test.HintShown') and user.IsWindowVisible(tip)
                        words=c.create_unicode_buffer(256)
                        user.SendMessageW(tip,0x000d,len(words),c.addressof(words))
                        assert words.value==expected,(button,words.value,expected)
                        assert focused()==focus,'Hover changed keyboard focus'
                    for button,label,chord in [(1013,'Pause','Ctrl+Alt+Shift+P'),(1005,'Refresh','Ctrl+Alt+Shift+R'),
                        (1009,'Auto refresh','Ctrl+Alt+Shift+A'),(1003,'Click through','Ctrl+Alt+Shift+C'),
                        (1010,'Show text','Ctrl+Alt+Shift+T'),(1007,'Settings','Ctrl+Alt+Shift+S'),
                        (1014,'Minimize controls','Ctrl+Alt+O shows them again'),(1002,'Close overlay','Ctrl+Alt+G')]:
                        hint(button,f'{label} ({chord})')
                    user.SendMessageW(root,0x0312,4,0)
                    hint(1013,'Resume (Ctrl+Alt+Shift+P)')
                    user.SendMessageW(root,0x0312,4,0)
                    user.SendMessageW(root,0x8000+168,0,0)
                    hint(1014,'Minimize controls')
                    hint(1007,'Settings')
                    def affinity(expected):
                        for hwnd,_,name in windows(app.pid):
                            if name.startswith('OkuRead') or hwnd==tip:
                                actual=w.DWORD()
                                assert user.GetWindowDisplayAffinity(hwnd,c.byref(actual)) and actual.value==expected,(name,actual.value)
                    affinity(0x11);user.SendMessageW(root,0x8000+150,2106,0);affinity(0)
                    old=prop(root,'OkuRead.App.ReadStarts');user.SendMessageW(root,0x8000+150,2105,0)
                    assert not prop(root,'OkuRead.App.KeepModels');time.sleep(.1);assert prop(root,'OkuRead.App.ReadStarts')==old
                    user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',1)
                    user.PostMessageW(root,0x0111,1005,0)
                    try:
                        wait(lambda:prop(root,'OkuRead.Test.CaptureDrainEntered'))
                        affinity(0x11) # Verify the hint on the pre-capture side of the broker barrier.
                    finally:user.SetPropW(root,'OkuRead.Test.CaptureDrainHold',None)
                    wait(lambda:prop(root,'OkuRead.App.ReadStarts')>old and not prop(root,'OkuReadLines.Busy'))
                    affinity(0)
                elif case=='invalidation':
                    generation=prop(root,'OkuReadLines.Generation');user.SendMessageW(root,0x0218,0x000a,0)
                    assert prop(root,'OkuReadLines.Generation')==generation
                    user.SendMessageW(root,0x007e,0,0);assert not user.IsWindowVisible(root) and not prop(root,'OkuReadLines.Generation')
                    user.SendMessageW(root,0x8000+150,2102,0);read();wait(lambda:prop(root,'OkuReadLines.Generation') and not prop(root,'OkuReadLines.Busy'))
                    user.SendMessageW(root,0x02b1,7,0);assert not prop(root,'OkuReadLines.Generation')
                    old=prop(root,'OkuRead.App.ReadStarts');activate();user.SendMessageW(root,0x0312,1,0);time.sleep(.1);assert prop(root,'OkuRead.App.ReadStarts')==old
                    user.SendMessageW(root,0x02b1,8,0);time.sleep(.1);assert prop(root,'OkuRead.App.ReadStarts')==old
        phase=5
        # Quit is distinct from Close; it must stop the app and every owned child.
        user.PostMessageW(root,0x0111,1008,0);app.wait(timeout=9);assert app.returncode==0
        stdout,stderr=app.communicate(timeout=1);assert not stdout and not stderr
        ipc.event('native_runtime_case',passed=True,case=case,checks=checks,generated_only=True,capture_used=False,
                  private_desktop=True,images_saved=False,recognized_text_saved=False,product_logs_written=False,
                  elapsed_ms=round((time.monotonic()-began)*1000,3))
        return 0
    except (AssertionError,OSError,ValueError,sp.TimeoutExpired,queue.Empty):
        trace=sys.exc_info()[2];failure_lines=[]
        while trace:
            if Path(trace.tb_frame.f_code.co_filename).resolve()==Path(__file__).resolve():failure_lines.append(trace.tb_lineno)
            trace=trace.tb_next
        ipc.event('native_runtime_case',passed=False,case=case,phase=phase,checks=checks,
                  failure_lines=failure_lines,close_method=close_method,
                  app_exit=app.poll() if app else None,probe_exit=probe.poll() if probe else None,
                  generation=prop(root,'OkuReadLines.Generation') if app and 'root' in locals() else 0,
                  busy=prop(root,'OkuReadLines.Busy') if app and 'root' in locals() else 0,
                  read_starts=prop(root,'OkuRead.App.ReadStarts') if app and 'root' in locals() else 0,
                  refresh_failed=prop(root,'OkuReadLines.RefreshFailed') if app and 'root' in locals() else 0,
                  auto_enabled=prop(root,'OkuRead.App.AutoRefresh') if app and 'root' in locals() else 0,
                  auto_armed=prop(root,'OkuRead.App.AutoArmed') if app and 'root' in locals() else 0,
                  auto_paused=prop(root,'OkuRead.App.AutoPaused') if app and 'root' in locals() else 0,
                  paused=prop(root,'OkuRead.App.Paused') if app and 'root' in locals() else 0,
                  settings_open=prop(root,'OkuRead.App.SettingsOpen') if app and 'root' in locals() else 0,
                  start_with_windows=prop(root,'OkuRead.App.StartWithWindows') if app and 'root' in locals() else 0,
                  settings_activation=prop(root,'OkuRead.Test.SettingsActivation') if app and 'root' in locals() else 0,
                  broker_stage={k:prop(root,'OkuRead.Latency.'+k) for k in ('PreflightUs','ReadQueueUs','DocumentHideUs','CaptureBarrierCalls','CaptureBarrierUs','CaptureBarrierPassed','CaptureBarrierFlushes','CaptureExposureSource','BeforeReadUs','WorkerStartUs')} if app and 'root' in locals() else {},
                  worker_pid=prop(root,'OkuRead.App.WorkerPid') if app and 'root' in locals() else 0,
                  win32_error=c.get_last_error(),generated_only=True,capture_used=False,recognized_text_saved=False)
        return 1
    finally:
        ipc.stop(holder);ipc.stop(probe);ipc.stop(app);job.close()
        if source:user.DestroyWindow(source)


if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--directory',type=Path,required=True)
    p.add_argument('--case',required=True,choices=('settings_screenshots','settings_cover','settings_options_contrast','settings_options_225','settings_options_narrow','auto_settings_drain','reading_caption','minimize_controls','minimize_auto','virtual_desktop_manual','virtual_desktop_auto','virtual_desktop_paused','virtual_desktop_busy','virtual_desktop_close','preparation_settings','preparation_restart','preparation_no_selection','preparation_auto','preparation_lifecycle','preparation_cancel','preparation_keys','preparation_close','preparation_pause','preparation_failure','preparation_read_failure','preparation_deadline','preparation_invalid','preparation_authority','preparation_multi','preparation_light','preparation_contrast','preparation_narrow','source_selection','source_deactivation','refresh_no_selection','refresh_no_selection_cancel','auto_no_selection','auto_rates','auto_retained','auto_retained_screenshots','auto_retained_partial','auto_retained_reentrant','auto_retained_jitter','main_shortcuts','main_shortcuts_busy','pause_ready','pause_auto','pause_busy','pause_publication','pause_empty','pause_settings','pause_text_off','startup','startup_disk','settings_startup','snapshot','horizontal','document','document_reopen','refresh_document','document_place','document_empty','close_paths','document_close_paths','dense','coalesce','policy','invalidation','deadline','invalid','stall_close','large_controls','generated','close_publication','visual_failure','hotkey_reopen','hotkey_toggle','toggle_busy','doc_stall','cached_range','worker_failure','latency_dense','cancel_residency','publication','latency_fragmented128','latency_fragmented512','held_refresh','held_close','held_failed','close_targets','fail_target','resources','monitor_geometry','surface_memory','preload_success','preload_failure','preload_deadline','preload_cancel','preload_disabled','preload_quit','preload_preference','preload_read','composition_barrier','composition_close','toolbar_states','show_text_off','auto_schedule','auto_failure','auto_stops','auto_close_publication','settings_popup','settings_persist','reflow_100','reflow_150','reflow_225','reflow_narrow','theme_dark','theme_light','theme_contrast','preparation_f6','slow_read','document_narrow','read_problems','read_problems_large','failure_layout_100','failure_layout_125','failure_layout_150','failure_layout_175','failure_layout_200','failure_layout_225','failure_layout_narrow'))
    a=p.parse_args();raise SystemExit(run(a.directory,a.case))
