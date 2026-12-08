"""Offline I6 retries: existing profiles, GPU lease, compact receipts, no images."""
import collections, datetime, gzip, hashlib, json, secrets, shutil, sys, uuid, time
from pathlib import Path
import release_phase2_measure as m
R=m.R
E=R/'evidence/release-phase3-20261113/i6'
m.RELEASE=R/'build/phase3-prototype'
ARMS=['B','R1','R4','R8']
NAMES=['dense','full','game','held3-17','held4-02','held4-menu-00','held4-menu-01','held5-final-menu-00','held5-final-menu-01']

def load(p):return json.loads(gzip.decompress(p.read_bytes()))
def save(p,value):
 temporary=p.with_name(p.name+'.'+uuid.uuid4().hex+'.tmp')
 with temporary.open('xb') as stream:stream.write(gzip.compress(json.dumps(value,separators=(',',':')).encode(),compresslevel=1))
 for attempt in range(20):
  try:temporary.replace(p);return
  except PermissionError:
   if attempt==19:raise
   time.sleep(.05)
m.save=save
def text_receipt(p,value):
 temporary=p.with_name(p.name+'.'+uuid.uuid4().hex+'.tmp')
 with temporary.open('x',encoding='utf-8') as stream:stream.write(value)
 temporary.replace(p)
def space(label):
 free=shutil.disk_usage(R).free
 with (E.parent/'resume-space.log').open('a') as f:f.write(f'{datetime.datetime.now().isoformat()} pre {label} free_bytes={free}\n')
 if free<8*1024**3:raise RuntimeError('Z: below 8 GiB; do not start new work')
def flags(arm):
 return {'OKUREAD_TEST_RETRY_BATCH'+arm[1:]:'1'} if arm in ['R1','R4','R8'] else {}
def run(out,p,arm,suffix='',extra=None,reads=1,complete=False):
 target=out/(p['scene']+'-'+arm+suffix)/'receipt.json.gz'
 if target.exists():return load(target)
 space(p['scene']+' '+arm+suffix)
 f=dict(OKUREAD_TEST_VERIFIED_CACHE='0');f.update(flags(arm));f.update(extra or {})
 label=arm+suffix;attempt=0
 while (out/(p['scene']+'-'+label)).exists():
  attempt+=1;label=arm+suffix+'-retry'+str(attempt)
 r=m.run(out,p,label,f,reads,complete,arm=='B');r.update(arm=arm,group=p['group'],attempt=attempt)
 m.save(target,r);return r

def fixtures():
 rows=[]
 for p in m.PAGES:
  path=Path(p['path'])
  with path.open('rb') as stream:digest=hashlib.file_digest(stream,'sha256').hexdigest()
  if p.get('image_sha256'):assert digest==p['image_sha256'],(p['scene'],'frozen fixture changed')
  rows.append(dict(scene=p['scene'],path=str(path),bytes=path.stat().st_size,sha256=digest))
 target=E/'fixture-seal.json.gz'
 if target.exists():assert load(target)==rows,'Fixture files changed between cohorts'
 else:m.save(target,rows)
 return rows

def identity(out):
 fixtures()
 value=dict(baseline='e0613d4 plus retained numeric instrumentation',source=__import__('subprocess').check_output(['git','rev-parse','HEAD'],text=True).strip(),driver_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),binaries={str(b):{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in b.glob('*.exe')} for b in [m.BASE,m.RELEASE]},hardware='RTX 4090, driver 621.14, Ryzen 5900X, MSVC 19.44, CUDA 12.9.86, TensorRT 11.4.0.106')
 target=out/'identity.json.gz'
 if target.exists():
  assert load(target)['binaries']==value['binaries'],'Runtime changed: use a fresh cohort; preserve prior evidence'
 else:m.save(target,value)

def accuracy(smoke=False):
 out=E/('smoke-02' if smoke else 'accuracy');out.mkdir(parents=True,exist_ok=True);identity(out)
 pages=[p for p in m.PAGES if p['scene'] in ['dense','held4-menu-01','held5-final-menu-01']] if smoke else sorted(m.PAGES,key=lambda p:p['scene'] not in m.corpus.PROTECTED)
 runs=[]
 for p in pages:
  keyfile=out/(p['scene']+'-key.json.gz')
  if keyfile.exists():key=load(keyfile)
  else:key=secrets.token_hex(32);m.save(keyfile,key)
  f=dict(OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_QUALITY_ONLY='1',OKUREAD_TEST_WORD_COMPARISON_KEY=key,OKUREAD_TEST_PIPELINE_DIAGNOSTICS='1')
  tsv=p.get('tsv',str(Path(p['path']).with_suffix('.tsv')))
  if Path(tsv).exists():f['OKUREAD_TEST_LABEL_TSV']=tsv
  for arm in ARMS:
   r=run(out,p,arm,extra=f);runs.append(r)
   m.save(out/'results.json.gz',dict(runs=runs))
 print(json.dumps(dict(accuracy_hosts=len(runs),complete=True)),flush=True)

def parity():
 out=E/'differences';out.mkdir(parents=True,exist_ok=True);identity(out);runs=[]
 for p in m.PAGES:
  for arm in ['R4','R8']:
   r=run(out,p,arm,extra=dict(OKUREAD_TEST_RETRY_PARITY='1',OKUREAD_TEST_QUALITY_ONLY='1'))
   runs.append(r);m.save(out/'results.json.gz',dict(runs=runs))

def timing(idle=False):
 out=E/('idle' if idle else 'warm');out.mkdir(parents=True,exist_ok=True);identity(out);runs=[]
 settings=E/'idle-settings.txt'
 if not settings.exists():settings.write_bytes((R/'evidence/release-phase2-20261112/default-retention-settings.txt').read_bytes())
 for name in NAMES:
  p=next(p for p in m.PAGES if p['scene']==name)
  for index,arm in enumerate(ARMS+list(reversed(ARMS))):
   extra={}
   if idle:extra=dict(OKUREAD_TEST_REQUEST_GAPS=json.dumps([0]+[20]*5),OKUREAD_TEST_IDLE_SETTINGS=str(settings))
   r=run(out,p,arm,str(index),extra=extra,reads=6,complete=True);r['sequence']=index;runs.append(r)
   m.save(out/'results.json.gz',dict(runs=runs))

def diagnosis():
 out=E/'diagnosis';out.mkdir(parents=True,exist_ok=True);identity(out);runs=[];measured=[]
 candidates=load(E/'differences/results.json.gz')['runs']
 candidates=[r for r in candidates if r['arm']=='R8' and any(x.get('event')=='retry_parity_difference' and (not x['text_equal'] or x['word_confidence_delta']>1e-3) for x in r['rows'])]
 candidates.sort(key=lambda r:(not any(x.get('event')=='retry_parity_difference' and not x['text_equal'] for x in r['rows']),r['scene']))
 for source in candidates:
  p=next(p for p in m.PAGES if p['scene']==source['scene'])
  r=run(out,p,'R8',extra=dict(OKUREAD_TEST_RETRY_PARITY='1',OKUREAD_TEST_RETRY_DIAGNOSE='1',OKUREAD_TEST_RETRY_DIAG_LIMIT=str(20-len(measured)),OKUREAD_TEST_QUALITY_ONLY='1'))
  import release_phase3_retry_summary as audit
  audit.clean(r)
  runs.append(r);measured.extend(dict(scene=r['scene'],**x) for x in r['rows'] if x.get('event')=='retry_tensor_diagnosis')
  m.save(out/'results.json.gz',dict(runs=runs,diagnoses=measured))
  if len(measured)>=20:break
 assert len(measured)==20,len(measured)
 m.save(E/'diagnosis-summary.json.gz',dict(cases=measured,inspectors=[dict(scene=r['scene'],**x) for r in runs for x in r['rows'] if x.get('event')=='retry_engine_inspector']))
 print(json.dumps(dict(diagnoses=len(measured),complete=True)),flush=True)

if __name__=='__main__':
 E.mkdir(exist_ok=True)
 mode=sys.argv[1]
 if mode in ['smoke','accuracy']:accuracy(mode=='smoke')
 elif mode=='parity':parity()
 elif mode=='diagnosis':diagnosis()
 elif mode in ['warm','idle']:timing(mode=='idle')
 else:raise ValueError(mode)
