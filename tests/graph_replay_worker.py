"""Private-desktop graph refusal, fatal, reuse and configured-budget contracts.
Only numeric diagnostics and digests leave these tests; supplied pixels stay local.
"""
from pathlib import Path
import argparse,hashlib,json,os,queue,struct,subprocess as sp,sys,threading,time,traceback
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools/prototype/minimal_reading'))
import ocr_test as ipc
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools/prototype'))
from diagnose_worker import comparable_snapshot_payload
FLAGS={'disabled':'OKUREAD_TEST_GRAPH_DISABLED','begin':'OKUREAD_TEST_GRAPH_BEGIN_REFUSE','instantiate':'OKUREAD_TEST_GRAPH_INSTANTIATE_REFUSE',
       'upload':'OKUREAD_TEST_GRAPH_UPLOAD_REFUSE','unwarmed':'OKUREAD_TEST_GRAPH_UNWARMED',
       'device':'OKUREAD_TEST_GRAPH_DEVICE_ERROR','launch':'OKUREAD_TEST_GRAPH_LAUNCH_FAULT'}

def emit(event,**values):print(json.dumps(dict(event=event,**values)),flush=True)
class Worker:
 def __init__(self,mode='',cache=False):
  self.job=ipc.Job();self.packets=queue.Queue();self.rows=[];self.request=0
  env=os.environ.copy()
  for key in list(env):
   if key.startswith('OKUREAD_TEST_GRAPH_'):del env[key]
  env.update(OKUREAD_TEST_GRAPH_TRACE='1',OKUREAD_TEST_VERIFIED_CACHE='1' if cache else '0')
  if mode in FLAGS:env[FLAGS[mode]]='1'
  self.p=self.job.start([str(B/'oku_read_worker.exe'),'--private-image-file',str(IMAGE)],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE,bufsize=0,env=env)
  def output():
   def exact(n):
    result=b''
    while len(result)<n:
     v=self.p.stdout.read(n-len(result))
     if not v:return None
     result+=v
    return result
   try:
    while True:
     raw=exact(12)
     if raw is None:break
     magic,n,kind=struct.unpack('<III',raw);assert magic==0x3350524f and n<=4*1024*1024 and 101<=kind<=109
     body=exact(n)
     if body is None:raise RuntimeError('torn worker frame')
     self.packets.put((kind,body))
   except BaseException as error:self.packets.put(error)
   self.packets.put(None)
  def errors():
   for raw in self.p.stderr:
    if raw.startswith(b'{'):self.rows.append(json.loads(raw))
  self.threads=[threading.Thread(target=output),threading.Thread(target=errors)]
  for t in self.threads:t.start()
  assert self.receive()[0]==101
 def command(self,kind,parameter=0):
  self.request+=1;token=struct.pack('<QQ',1,self.request)
  self.p.stdin.write(ipc.packet(kind,token+struct.pack('<QI',0,parameter)));self.p.stdin.flush();return token
 def receive(self,timeout=60):
  end=time.monotonic()+timeout
  while True:
   value=self.packets.get(timeout=max(.001,end-time.monotonic()))
   if isinstance(value,BaseException):raise value
   if value is None:return None
   if value[0] not in (102,107):return value
 def ready_rows(self):
  # A result can precede its stderr reader by one scheduler turn.
  end=time.monotonic()+3
  while time.monotonic()<end:
   if any(r.get('event')=='graph_replay_stats' for r in self.rows):return
   time.sleep(.001)
 def close(self):
  ipc.stop(self.p);self.job.close()
  for t in self.threads:t.join(timeout=3)
  assert not any(t.is_alive() for t in self.threads)

def fault(mode):
 w=Worker(mode)
 try:
  w.command(1);value=w.receive()
  if mode in ('device','launch'):
   assert value is None;w.p.wait(timeout=10);assert w.p.returncode==3
   for t in w.threads:t.join(timeout=2)
   faults=[r for r in w.rows if r.get('event')=='worker_gpu_fault']
   expected=('graph_begin',700) if mode=='device' else ('graph_launch_completion_uncertain',999)
   assert len(faults)==1 and (faults[0]['operation'],faults[0]['error'])==expected
   emit('graph_fatal_contract',case=mode,passed=True,worker_exit=3,partial_result=False,injected_not_hardware_fault=True,operation=faults[0]['operation'],status=faults[0]['error'])
  else:
   assert value and value[0]==103 and hashlib.sha256(comparable_snapshot_payload(value[1])).hexdigest()==EXPECTED
   w.close()
   refusals=[r for r in w.rows if r.get('event')=='graph_optional_refusal']
   stage,status={'begin':(1,900),'instantiate':(3,2),'upload':(4,1),'unwarmed':(2,901)}[mode]
   assert any(r['stage']==stage and r['status']==status and r['drained'] for r in refusals),refusals
   emit('graph_optional_contract',case=mode,passed=True,raw_packet_equal=True,observed_refusals=refusals)
 finally:w.close()

def cache():
 w=Worker(cache=True)
 try:
  for i in range(2):
   w.command(1);value=w.receive();assert value and value[0]==103
   assert hashlib.sha256(comparable_snapshot_payload(value[1])).hexdigest()==EXPECTED
  w.close();stats=[r for r in w.rows if r.get('event')=='graph_replay_stats']
  assert len(stats)==2 and stats[0]['plain']+stats[0]['replays']>0
  assert stats[0]['plain']==stats[1]['plain'] and stats[0]['replays']==stats[1]['replays'],stats
  emit('graph_exact_reuse_contract',passed=True,requests=2,second_read_inference_calls=0,raw_packet_equal=True)
 finally:w.close()

def budget():
 w=Worker()
 try:
  budget_mib=1536;observed=[];accepted=False
  for _ in range(6):
   if observed:
    # Release acknowledgement with keep=false, without doing any inference.
    w.command(4,(1536<<8));w.command(6);ack=w.receive();assert ack and ack[0]==104
    budget_mib=max(512,min(8192,(observed[-1]['observed_bytes']+1024*1024-1)//(1024*1024)))
   w.command(4,(budget_mib<<8)|1);w.command(6);value=w.receive();assert value and value[0] in (104,106)
   deadline=time.monotonic()+3
   while len([r for r in w.rows if r.get('event')=='model_replay_admission'])<=len(observed) and time.monotonic()<deadline:time.sleep(.001)
   admissions=[r for r in w.rows if r.get('event')=='model_replay_admission'];assert len(admissions)==len(observed)+1
   row=admissions[-1];observed.append(row)
   if value[0]==106 and row['reservation_bytes']==0:
    assert row['observed_bytes']<=row['budget_bytes']<row['observed_bytes']+row['requested_reservation_bytes']
    accepted=True;break
  assert accepted,observed
  w.command(1);value=w.receive();assert value and value[0]==103 and hashlib.sha256(comparable_snapshot_payload(value[1])).hexdigest()==EXPECTED
  w.close();stats=[r for r in w.rows if r.get('event')=='graph_replay_stats']
  assert len(stats)==1 and stats[0]['reservation_bytes']==0 and stats[0]['captures']==stats[0]['replays']==0 and stats[0]['plain']>0
  emit('configured_graph_budget',passed=True,ordinary_models_retained=True,preload_no_inference=True,admissions=observed,raw_packet_equal=True)
 finally:w.close()


def configure(directory,image):
 global B,IMAGE,EXPECTED
 if not ipc.private_desktop():raise SystemExit(77)
 B=Path(directory);IMAGE=Path(image)
 if not IMAGE.is_file():raise SystemExit(77)
 # Use the same binary and model route with ordinary enqueue as the oracle.
 control=Worker('disabled')
 try:
  token=control.command(1);value=control.receive()
  assert value and value[0]==103 and value[1][:16]==token
  EXPECTED=hashlib.sha256(comparable_snapshot_payload(value[1])).hexdigest()
  control.command(5);control.p.wait(timeout=15)
  for t in control.threads:t.join(timeout=3)
  assert control.p.returncode==0 and not any(t.is_alive() for t in control.threads)
  observed=[r for r in control.rows if r.get('event')=='graph_replay_stats']
  assert len(observed)==1 and observed[0]['captures']==observed[0]['replays']==observed[0]['reservation_bytes']==0
 finally:control.close()

if __name__=='__main__':
 parser=argparse.ArgumentParser()
 parser.add_argument('--directory',required=True);parser.add_argument('--image',required=True)
 parser.add_argument('--case',required=True,choices=('begin','instantiate','upload','unwarmed','device','launch','budget','cache'))
 args=parser.parse_args()
 try:
  if args.case=='budget':
   # Medium alone fits with replay even at the minimum worker cap. Include Tiny
   # so the models fit but their combined replay reservation can be refused.
   os.environ.pop('OKUREAD_TEST_ATLAS_OFF',None)
   os.environ['OKUREAD_TEST_RECOGNIZER_OFF']='1'
  configure(args.directory,args.image)
  if args.case=='budget':budget()
  elif args.case=='cache':cache()
  else:fault(args.case)
 except Exception as error:
  frames=traceback.extract_tb(error.__traceback__)
  emit('graph_contract_failure',passed=False,case=args.case,error_type=type(error).__name__,check_line=frames[-1].lineno,numeric_details=str(error))
  raise SystemExit(1)
