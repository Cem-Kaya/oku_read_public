"""Private file-only memory evidence; no image/text output or settings changes."""
import argparse,ctypes as c,gzip,hashlib,json,os,statistics,struct,sys,threading,time
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'tests'))
import graph_replay_worker as api
import release_phase2_measure as measure

MODELS=['medium_detector','medium_recognizer','tiny_detector','small_recognizer']
FLAGS=['OKUREAD_TEST_ATLAS_OFF','OKUREAD_TEST_RECOGNIZER_OFF']
def emit(**row):print(json.dumps(row),flush=True)

class Memory:
 def __init__(self):
  self.nv=c.WinDLL('nvml.dll');assert self.nv.nvmlInit_v2()==0;self.device=c.c_void_p();assert self.nv.nvmlDeviceGetHandleByIndex_v2(0,c.byref(self.device))==0
  self.samples=[];self.stop=threading.Event();self.thread=threading.Thread(target=self.sample);self.thread.start()
 def used(self):
  class Info(c.Structure):_fields_=[('total',c.c_ulonglong),('free',c.c_ulonglong),('used',c.c_ulonglong)]
  value=Info();assert self.nv.nvmlDeviceGetMemoryInfo(self.device,c.byref(value))==0;return value.used
 def sample(self):
  while not self.stop.is_set():self.samples.append((time.perf_counter_ns(),self.used()));time.sleep(.001)
 def close(self):self.stop.set();self.thread.join();assert self.nv.nvmlShutdown()==0
 def peak(self,start,end):return max(v for t,v in self.samples if start<=t<=end)

def private_bytes(pid):
 class Counters(c.Structure):
  _fields_=[('cb',c.c_ulong),('PageFaultCount',c.c_ulong)]+[(n,c.c_size_t) for n in ['PeakWorkingSetSize','WorkingSetSize','QuotaPeakPagedPoolUsage','QuotaPagedPoolUsage','QuotaPeakNonPagedPoolUsage','QuotaNonPagedPoolUsage','PagefileUsage','PeakPagefileUsage','PrivateUsage']]
 kernel=c.WinDLL('kernel32',use_last_error=True);kernel.OpenProcess.restype=c.c_void_p;kernel.CloseHandle.argtypes=[c.c_void_p]
 psapi=c.WinDLL('psapi',use_last_error=True);psapi.GetProcessMemoryInfo.argtypes=[c.c_void_p,c.POINTER(Counters),c.c_ulong]
 handle=kernel.OpenProcess(0x410,False,pid);assert handle
 try:
  value=Counters();value.cb=c.sizeof(value);assert psapi.GetProcessMemoryInfo(handle,c.byref(value),value.cb);return value.PrivateUsage
 finally:kernel.CloseHandle(handle)

def configure(build,image,flags=()):
 for flag in FLAGS:os.environ.pop(flag,None)
 for flag in flags:os.environ[flag]='1'
 os.environ['OKUREAD_TEST_MODEL_MEMORY']='1';api.B=build;api.IMAGE=image

def state(worker,budget=1536,keep=True,extra=True):
 worker.request+=1;token=struct.pack('<QQ',0,worker.request)
 worker.p.stdin.write(api.ipc.packet(4,token+struct.pack('<QI',0,(budget<<8)|int(keep)|2|(0 if extra else 4))));worker.p.stdin.flush()
 kind,payload=worker.receive();assert kind==108 and payload[:16]==token
 memory,devices,enabled=struct.unpack_from('<QII',payload,16);assert enabled==1
 return dict(system_retained_bytes=memory,gpu_devices=devices)

def preload(worker):
 worker.command(6);value=worker.receive();assert value and value[0]==106

def read(worker):
 token=worker.command(1);value=worker.receive();assert value and value[0]==103 and value[1][:16]==token
 assert struct.unpack_from('<I',value[1],36)[0]>0
 return hashlib.sha256(value[1][16:-40]).hexdigest()

def study(build):
 dense=next(p for p in measure.PAGES if p['scene']=='dense');image=Path(dense['path'])
 configs={'main':(measure.BASE,(),True),'setting_off':(build,(),False),'atlas_only':(build,('OKUREAD_TEST_RECOGNIZER_OFF',),True),'recognizer_only':(build,('OKUREAD_TEST_ATLAS_OFF',),True),'both':(build,(),True)}
 expected={};rows=[]
 for name in ['main','setting_off','atlas_only','recognizer_only','both','both','recognizer_only','atlas_only','setting_off','main']:
  directory,flags,extra=configs[name];configure(directory,image,flags);telemetry=Memory();worker=None
  try:
   baseline=telemetry.used();began=time.perf_counter_ns();worker=api.Worker(cache=True);state(worker,extra=extra);preload(worker);time.sleep(.05)
   prepared=time.perf_counter_ns();launch_private=private_bytes(worker.p.pid);launch_state=state(worker,extra=extra)
   read_baseline=telemetry.used();read_start=time.perf_counter_ns();digest=read(worker);time.sleep(.05)
   read_end=time.perf_counter_ns();read_private=private_bytes(worker.p.pid);read_state=state(worker,extra=extra)
   expected.setdefault(name,digest);assert expected[name]==digest
   worker.close();model=[x for x in worker.rows if x.get('event')=='model_memory' and x.get('action')=='loaded']
   spacing=[(b[0]-a[0])/1e6 for a,b in zip(telemetry.samples,telemetry.samples[1:])]
   row=dict(event='memory_launch',configuration=name,launch=len([r for r in rows if r['configuration']==name])+1,nvml_device_global=True,baseline_used=baseline,launch_peak_delta=telemetry.peak(began,prepared)-baseline,dense_peak_delta=telemetry.peak(read_start,read_end)-baseline,dense_increment_peak=telemetry.peak(read_start,read_end)-read_baseline,launch_private_bytes=launch_private,dense_private_bytes=read_private,launch_state=launch_state,dense_state=read_state,model=model,read_digest=digest,read_correct=True,sample_spacing_median_ms=statistics.median(spacing),sample_spacing_max_ms=max(spacing))
   rows.append(row);emit(**row)
  finally:
   if worker:worker.close()
   telemetry.close()
 return rows

def budgets(build):
 image=measure.R/'evidence/fivefold-ce3f283d66204d13b5aabde6640d9e03/astra-tactics/known.png';rows=[]
 # Tight caps retain the Medium recognizer route. Replay reservations are
 # evaluated separately from model selection and physical model memory.
 medium_only_recognizer=('OKUREAD_TEST_RECOGNIZER_OFF',)
 cases=[(512,2,(),False,True),(512,3,medium_only_recognizer,True,False),
        (544,3,medium_only_recognizer,True,False),(608,3,medium_only_recognizer,True,True),
        (640,3,medium_only_recognizer,True,True),(672,4,(),True,True),
        (900,4,(),True,True),(1024,4,(),True,True),
        (1536,4,(),True,True),(1536,2,(),False,True)]
 for budget,count,flags,extra,replay_enabled in cases:
  configure(build,image,flags);control=api.Worker('' if replay_enabled else 'disabled',cache=True)
  try:state(control,extra=extra);expected=read(control)
  finally:control.close()
  configure(build,image);worker=api.Worker(cache=True)
  try:
   state(worker,budget,extra=extra);preload(worker);before=state(worker,budget,extra=extra);assert before['gpu_devices']==1
   digest=read(worker);assert digest==expected;worker.close()
   admitted=next(x for x in worker.rows if x.get('event')=='model_memory' and x.get('action')=='loaded')
   assert sum(bool(admitted[x]) for x in MODELS)==count and admitted['admission_bytes']<=budget*1024*1024
   replay=next(x for x in worker.rows if x.get('event')=='model_replay_admission')
   assert replay['requested_reservation_bytes']==count*64*1024*1024
   assert replay['reservation_bytes']==(replay['requested_reservation_bytes'] if replay_enabled else 0)
   assert replay['observed_bytes']+replay['reservation_bytes']==admitted['admission_bytes']
   row=dict(event='budget_path',extra_models=extra,budget_mib=budget,expected_engines=count,model=admitted,replay=replay,read_exact_to_matching_path=True,read_failed=False);rows.append(row);emit(**row)
  finally:worker.close()
 return rows

def expiry(build,evidence,extra=True):
 import benchmark_file_app as bench
 image=measure.R/'evidence/fivefold-ce3f283d66204d13b5aabde6640d9e03/astra-tactics/known.png'
 settings=evidence/'retention-settings.txt';settings.write_bytes(b'okuread-ui-settings-v1\ninterval_ms=3000\nappearance=system\ngpu_ms=15000\nmemory_ms=900000\nextra_models='+ (b'1\n' if extra else b'0\n'))
 log=evidence/'model-events.jsonl';assert not log.exists()
 configure(build,image);os.environ.update(OKUREAD_TEST_MODEL_MEMORY_LOG=str(log),OKUREAD_TEST_REQUEST_GAPS='[0,20]',OKUREAD_TEST_IDLE_SETTINGS=str(settings),OKUREAD_TEST_EXPECT_FOUR_ENGINE_EXPIRY='1',OKUREAD_TEST_VERIFIED_CACHE='0')
 assert bench.run(build,image,2,'calibrate',preload=True)==0
 rows=[json.loads(x) for x in log.read_text().splitlines()]
 by_pid={pid:[x for x in rows if x['pid']==pid] for pid in {x['pid'] for x in rows}}
 matching=[rr for rr in by_pid.values() if any(x['action']=='released' and sum(bool(x[k]) for k in MODELS)==(4 if extra else 2) for x in rr) and sum(x['action']=='loaded' and sum(bool(x[k]) for k in MODELS)==(4 if extra else 2) for x in rr)>=2]
 assert len(matching)==1
 emit(event='four_engine_retention',passed=True,same_worker=True,extra_models=extra,engine_count=4 if extra else 2,gpu_expiry_released_expected=True,next_read_restored_expected=True,events=matching[0]);return matching[0]

if __name__=='__main__':
 p=argparse.ArgumentParser();p.add_argument('--directory',required=True);p.add_argument('--case',choices=['study','budgets','expiry','expiry-off'],required=True);p.add_argument('--evidence',required=True);args=p.parse_args()
 if not api.ipc.private_desktop():raise SystemExit(77)
 evidence=Path(args.evidence);build=Path(args.directory)
 result=study(build) if args.case=='study' else budgets(build) if args.case=='budgets' else expiry(build,evidence,extra=args.case!='expiry-off')
 (evidence/'results.json.gz').write_bytes(gzip.compress(json.dumps(result).encode()))
