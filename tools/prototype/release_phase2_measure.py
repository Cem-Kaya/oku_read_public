"""Phase-2 file-only measurements. Every native host uses the shared GPU lease."""
import collections,gzip,hashlib,json,os,secrets,subprocess as sp,sys,time
from pathlib import Path
import fivefold_round8 as corpus
R=Path('Z:/Projects/OkuRead/local-work-data');E=R/'evidence/release-phase2-20261112';PAGES=list({p['scene']:p for p in corpus.PAGES}.values());BASE=R/'build/phase2-main-e0613d4';RELEASE=R/'build/fivefold-round5a-20261112'
LEASE=R/'evidence/fivefold-ce3f283d66204d13b5aabde6640d9e03/gpu_serial.py'
def save(p,v):
 temporary=p.with_name(p.name+'.tmp');temporary.write_bytes(gzip.compress(json.dumps(v,separators=(',',':')).encode(),compresslevel=1))
 for attempt in range(20):
  try:temporary.replace(p);return
  except PermissionError:
   if attempt==19:raise
   time.sleep(.05)
def run(out,p,arm,flags=None,reads=1,complete=False,baseline=False):
 d=out/(p['scene']+'-'+arm);d.mkdir();build=BASE if baseline else RELEASE
 env={k:v for k,v in os.environ.items() if not k.startswith('OKUREAD_TEST_')};env.update(flags or {})
 env['PATH']='C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin;Z:/Projects/OkuRead/local-work-data/sdks/cuda-12.9/bin;'+env['PATH']
 cmd=[str(build/'oku_read_desktop_host.exe'),str(d),'600000','file-app-preloaded-latency',p['path'],str(reads),'calibrate'] if complete else [str(build/'oku_read_desktop_host.exe'),str(d),'240000','offline-latency',p['path'],'0','0',str(p['width']),str(p['height']),str(reads)]
 attempts=[]
 while True:
  done=sp.run([sys.executable,str(LEASE)]+cmd,env=env,capture_output=True,creationflags=sp.CREATE_NO_WINDOW,timeout=680)
  attempts.append(done.returncode)
  if done.returncode!=75:break
  save(d/'lease-attempts.json.gz',attempts)

 save(d/'output.json.gz',dict(stdout=done.stdout.decode('utf-8-sig',errors='replace'),stderr=done.stderr.decode('utf-8-sig',errors='replace')))
 rows=[]
 for line in (done.stdout+done.stderr).decode('utf-8-sig',errors='replace').splitlines():
  if line.startswith('{'):
   try:rows.append(json.loads(line))
   except ValueError:pass
 r=dict(scene=p['scene'],arm=arm,exit_code=done.returncode,rows=rows,command=cmd)
 print(json.dumps(dict(scene=p['scene'],arm=arm,code=done.returncode)),flush=True)
 if done.returncode:raise RuntimeError((p['scene'],arm,done.returncode))
 return r

def main():
 mode=sys.argv[1]
 if mode=='warm' and not (E/'accuracy-repeat/results.json.gz').exists():
  sp.run([sys.executable,'-B',__file__,'accuracy-repeat'],check=True)
 out=E/mode;out.mkdir();runs=[]
 save(out/'identity.json.gz',dict(source=sp.check_output(['git','rev-parse','HEAD'],text=True).strip(),baseline='e0613d4 plus numeric diagnostic instrumentation',binaries={str(b):{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in b.glob('*.exe')} for b in [BASE,RELEASE]}))
 if mode=='accuracy':
  sp.run([sys.executable,'-B',__file__,'accuracy-repeat'],check=True)
  repeated=json.loads(gzip.decompress((E/'accuracy-repeat/results.json.gz').read_bytes()))['runs']
  for r in repeated:
   if r['sequence']>=3:continue
   # The scorer emits one label table per process. Keep one raw word cycle
   # too; all twelve outputs per arm are independently checked for identity.
   audit=[]
   for row in r['rows']:
    if row.get('event')!='latency_word_audit':continue
    if audit and row['index']==0:break
    audit.append(row)
   r=dict(r,rows=[x for x in r['rows'] if x.get('event')!='latency_word_audit']+audit)
   runs.append(r)
  save(out/'results.json.gz',dict(runs=runs,derived_from='accuracy-repeat',warm_reads_per_arm=10,first_reads_per_arm=2))
 elif mode=='accuracy-repeat':
  # A/B/C/C/B/A gives ABBA for each baseline/candidate pairing.
  for p in sorted(PAGES,key=lambda p:p['scene'] not in corpus.PROTECTED):
   key=secrets.token_hex(32);flags=dict(OKUREAD_TEST_VERIFIED_CACHE='0',OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_QUALITY_ONLY='1',OKUREAD_TEST_WORD_COMPARISON_KEY=key)
   tsv=p.get('tsv',str(Path(p['path']).with_suffix('.tsv')))
   if Path(tsv).exists():flags['OKUREAD_TEST_LABEL_TSV']=tsv
   for index,arm in enumerate(['baseline','detector','release','release','detector','baseline']):
    f=dict(flags)
    if arm=='detector':f['OKUREAD_TEST_RECOGNIZER_OFF']='1'
    r=run(out,p,arm+str(index),f,6,baseline=arm=='baseline');r.update(arm=arm,sequence=index)
    compact=[];audit_started=False;audit_finished=False
    for row in r['rows']:
     event=row.get('event')
     if event=='latency_word_audit':
      if audit_started and row['index']==0:audit_finished=True
      if audit_finished:continue
      audit_started=True;compact.append(dict(event=event,index=row['index'],text_sha256=row['text_sha256']))
     elif event in ['label_metric','label_false_words','latency_iteration','host_result','desktop_created','gpu_benchmark_lease']:compact.append(row)
    r['rows']=compact;runs.append(r);save(out/'results.json.gz',dict(runs=runs))
 elif mode in ['warm','idle','reuse']:
  names=['full','dense','sparse','game','held-out-03','held-out-17','held-out-09','held-out-06','held2-03','held2-13','held2-04','held2-11','held3-02','held3-09','held3-03','held3-17','held4-00','held4-01','held4-menu-00','held4-menu-01']
  names += [p['scene'] for p in PAGES if p['group']=='HELD5' and not p.get('menu_title_like')][:2]+[p['scene'] for p in PAGES if p['group']=='HELD5' and p.get('menu_title_like')][:2]
  if mode=='reuse':names=['full','dense']
  for complete in ([True] if mode in ['reuse','idle'] else [False,True]):
   for cohort in [0,1]:
    for name in names if cohort==0 else reversed(names):
     p=next(p for p in PAGES if p['scene']==name)
     for arm in ['baseline','release'] if cohort==0 else ['release','baseline']:
      f=dict(OKUREAD_TEST_VERIFIED_CACHE='1' if mode=='reuse' else '0')
      if mode=='idle':f.update(OKUREAD_TEST_REQUEST_GAPS=json.dumps([0]+[20]*5),OKUREAD_TEST_IDLE_SETTINGS=str(E/'default-retention-settings.txt'))
      r=run(out,p,arm+str(cohort)+str(int(complete)),f,6,complete,arm=='baseline');r.update(arm=arm,cohort=cohort,complete=complete);runs.append(r);save(out/'results.json.gz',dict(runs=runs))
 else:raise ValueError(mode)
if __name__=='__main__':main()
