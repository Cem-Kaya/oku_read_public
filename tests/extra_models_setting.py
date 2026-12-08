"""Private real-worker policy, cache isolation, persisted UI checkbox and UIA."""
import argparse,ctypes as c,json,os,queue,struct,subprocess as sp,sys,time,uuid
from ctypes import wintypes as w
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools/prototype'))
import graph_replay_worker as api
import release_phase2_memory as memory

def wait(test,timeout=30):
 end=time.monotonic()+timeout
 while time.monotonic()<end:
  # The app replaces its settings file; a read during the swap is retried.
  try:value=test()
  except PermissionError:value=None
  if value:return value
  time.sleep(.005)
 raise AssertionError('Extra-model fixture deadline expired')

def worker_read(worker):
 token=worker.command(1,3);metrics=None
 while True:
  value=worker.packets.get(timeout=90);assert value is not None and not isinstance(value,BaseException)
  kind,payload=value
  if kind in (102,109):continue
  assert payload[:16]==token
  if kind==107:
   assert len(payload)==16+19*8+12;metrics=struct.unpack_from("<III",payload,16+19*8)
  else:
   assert kind==103 and metrics is not None
   import hashlib
   return hashlib.sha256(api.comparable_snapshot_payload(payload)).hexdigest(),metrics[1:]

def contracts(build,image):
 memory.configure(build,image);control=api.Worker(cache=True)
 try:
  memory.state(control,extra=False);expected,_=worker_read(control);ram=memory.state(control,extra=False)['system_retained_bytes']
  control.close();loaded=[x for x in control.rows if x.get('event')=='model_memory' and x['action']=='loaded'];assert len(loaded)==1 and sum(bool(loaded[0][k]) for k in memory.MODELS)==2
 finally:control.close()
 worker=api.Worker(cache=True);first_on=None;rows=[]
 try:
  pid=worker.p.pid
  for index,extra in enumerate([True,False,True]):
   memory.state(worker,extra=extra);digest,cold=worker_read(worker);cached,hot=worker_read(worker)
   assert digest==cached and cold[0]>0 and hot==(0,0)
   if extra:
    if first_on is None:first_on=digest
    else:assert digest==first_on
   else:assert digest==expected
   state=memory.state(worker,extra=extra)
   if not extra:assert state['system_retained_bytes']==ram
   loaded=wait(lambda:[x for x in worker.rows if x.get('event')=='model_memory' and x['action']=='loaded'] if len([x for x in worker.rows if x.get('event')=='model_memory' and x['action']=='loaded'])>=index+1 else None)
   assert sum(bool(loaded[-1][k]) for k in memory.MODELS)==(4 if extra else 2)
   rows.append(dict(extra_models=extra,engines=4 if extra else 2,cold_calls=cold,repeated_calls=hot,ram_tier_bytes=state['system_retained_bytes']))
  assert worker.p.pid==pid
  print(json.dumps(dict(event='extra_models_worker_setting',passed=True,same_worker=True,cache_not_shared=True,off_ram_exact_medium_control=True,stages=rows)),flush=True)
 finally:worker.close()

def application(build,image,evidence):
 user=c.WinDLL('user32',use_last_error=True);user.GetPropW.argtypes=[w.HWND,w.LPCWSTR];user.GetPropW.restype=c.c_void_p
 user.GetWindowThreadProcessId.argtypes=[w.HWND,c.POINTER(w.DWORD)];user.GetClassNameW.argtypes=[w.HWND,w.LPWSTR,c.c_int]
 callback=c.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM);user.EnumWindows.argtypes=[callback,w.LPARAM]
 user.SendMessageTimeoutW.argtypes=[w.HWND,w.UINT,w.WPARAM,w.LPARAM,w.UINT,w.UINT,c.POINTER(c.c_size_t)]
 def prop(root,name):return user.GetPropW(root,'OkuRead.'+name) or 0
 def window(pid,kind):
  found=[]
  @callback
  def visit(hwnd,_):
   owner=w.DWORD();user.GetWindowThreadProcessId(hwnd,c.byref(owner));name=c.create_unicode_buffer(128);user.GetClassNameW(hwnd,name,128)
   if owner.value==pid and name.value==kind:found.append(hwnd)
   return True
  user.EnumWindows(visit,0);assert len(found)<=1;return found[0] if found else None
 def send(root,command):
  result=c.c_size_t();assert user.SendMessageTimeoutW(root,0x111,command,0,2,3000,c.byref(result))
 settings=evidence/'settings.txt';settings.write_bytes(b'okuread-ui-settings-v1\ninterval_ms=3000\nappearance=system\ngpu_ms=60000\nmemory_ms=900000\n')
 log=evidence/'model-events.jsonl';os.environ['OKUREAD_TEST_MODEL_MEMORY_LOG']=str(log);os.environ['OKUREAD_TEST_VERIFIED_CACHE']='1'
 job=api.ipc.Job();app=None
 def start():
  nonlocal app
  app=job.start([str(build/'oku_read.exe'),'--private-app','--private-image-file',str(image),'--private-settings-file',str(settings),'--private-preload'],stdin=sp.DEVNULL,stdout=sp.DEVNULL,stderr=sp.DEVNULL)
  root=wait(lambda:window(app.pid,'OkuReadSourceLinesControl-v1'));wait(lambda:prop(root,'App.ModelsPreloaded'));return root
 def probe(*args):
  child=job.start([str(build/'oku_read_native_app_probe.exe'),'--pid',str(app.pid),*args],stdin=sp.DEVNULL,stdout=sp.PIPE,stderr=sp.PIPE)
  output,error=child.communicate(timeout=20);assert child.returncode==0 and not error
  assert any(json.loads(x).get('passed') for x in output.splitlines() if x.startswith(b'{'))
 def toggle(root,extra):
  send(root,1007);wait(lambda:window(app.pid,'OkuReadSettings-v1'));probe('--settings');probe('--toggle','1110')
  wait(lambda:(b'extra_models=1\n' if extra else b'extra_models=0\n') in settings.read_bytes())
  popup=window(app.pid,'OkuReadSettings-v1');send(popup,1105);wait(lambda:not window(app.pid,'OkuReadSettings-v1'))
 def read(root,extra):
  generation=user.GetPropW(root,'OkuReadLines.Generation') or 0;send(root,1005)
  wait(lambda:(user.GetPropW(root,'OkuReadLines.Generation') or 0)>generation and not user.GetPropW(root,'OkuReadLines.Busy'))
  assert not user.GetPropW(root,'OkuReadLines.RefreshFailed') and prop(root,'App.DocumentWords')==66
  assert prop(root,'Latency.DetectorCalls')>0
  pid=prop(root,'App.WorkerPid');rows=[json.loads(x) for x in log.read_text().splitlines()];loaded=[x for x in rows if x['pid']==pid and x['action']=='loaded'];assert loaded and sum(bool(loaded[-1][k]) for k in memory.MODELS)==(4 if extra else 2)
  return pid
 try:
  root=start();pid=read(root,True)
  toggle(root,False);assert read(root,False)==pid
  toggle(root,True);assert read(root,True)==pid
  # Persist OFF through an application restart after proving one-worker toggles.
  toggle(root,False);assert read(root,False)==pid
  api.ipc.stop(app);app=None
  root=start();assert b'extra_models=0\n' in settings.read_bytes();read(root,False)
  print(json.dumps(dict(event='extra_models_ui_setting',passed=True,legacy_default_on=True,persisted_off_after_restart=True,same_worker_on_off_on=True,stock_uia_checkbox=True,name_description_toggle_state=True,keyboard_tab_order=True)),flush=True)
 finally:
  if app:api.ipc.stop(app)
  job.close()

if __name__=='__main__':
 p=argparse.ArgumentParser();p.add_argument('--directory',required=True);args=p.parse_args()
 if not api.ipc.private_desktop():raise SystemExit(77)
 build=Path(args.directory);image=Path('Z:/Projects/OkuRead/local-work-data/evidence/fivefold-ce3f283d66204d13b5aabde6640d9e03/astra-tactics/known.png')
 evidence=Path('Z:/Projects/OkuRead/local-work-data/evidence')/('extra-model-setting-'+uuid.uuid4().hex);evidence.mkdir()
 contracts(build,image);application(build,image,evidence)
