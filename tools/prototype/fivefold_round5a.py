"""Round-five file-only series; each host acquires the shared GPU lease internally.
Do not nest this runner inside that same non-recursive lease.
"""
import collections,gzip,hashlib,json,os,secrets,subprocess as sp,sys
from pathlib import Path
R=Path('Z:/Projects/OkuRead/local-work-data');E=R/'evidence/fivefold-round5a-20261112';OLD=R/'evidence/fivefold-round3-20261112';B=R/'build/fivefold-round5a-20261112'
E.mkdir(exist_ok=True)
LEASE=R/'evidence/fivefold-ce3f283d66204d13b5aabde6640d9e03/gpu_serial.py'
PAGES=json.loads((OLD/'frontier/manifest.json').read_text(encoding='utf-8'))['pages']
if (E/'corpus.json').exists():PAGES+=json.loads((E/'corpus.json').read_text(encoding='utf-8'))['pages']
def run(out,page,arm,envextra={},reads=1,complete=False):
 d=out/(page['scene']+'-'+arm);d.mkdir()
 env=dict(os.environ,OKUREAD_TEST_CASCADE_V2='1',OKUREAD_TEST_CASCADE=str(int(not arm.startswith('control'))),OKUREAD_TEST_DETECTOR_TIER='medium',OKUREAD_TEST_RECOGNIZER_TIER='medium',OKUREAD_TEST_VERIFIED_CACHE='0',OKUREAD_TEST_PREPARE_DETECTOR='1',OKUREAD_TEST_PARALLEL_BOXES='1',OKUREAD_TEST_PARALLEL_RIBBONS='1',OKUREAD_TEST_GRAPH_TRACE='0',OKUREAD_TEST_PIPELINE_TRACE=str(d/'pipeline.jsonl'));env.update(envextra)
 if complete:env['OKUREAD_TEST_PIPELINE_STDERR']='1'
 if complete:cmd=[str(B/'oku_read_desktop_host.exe'),str(d),'600000','file-app-preloaded-latency',page['path'],str(reads),'calibrate']
 else:cmd=[str(B/'oku_read_desktop_host.exe'),str(d),'240000','offline-latency',page['path'],'0','0',str(page['width']),str(page['height']),str(reads)]
 attempts=[]
 while True:
  done=sp.run([sys.executable,str(R/'evidence/fivefold-ce3f283d66204d13b5aabde6640d9e03/gpu_serial.py')]+cmd,env=env,capture_output=True,creationflags=sp.CREATE_NO_WINDOW,timeout=680 if complete else 320)
  attempts.append(done.returncode)
  if done.returncode!=75:break
  (d/'lease-attempts.json').write_text(json.dumps(attempts))
 with gzip.open(d/'stdout.gz','wb') as f:f.write(done.stdout)
 rows=[];malformed=[]
 for line in done.stdout.decode('utf-8-sig').splitlines():
  if not line.startswith('{'):continue
  try:rows.append(json.loads(line))
  except json.JSONDecodeError:malformed.append(line)
 if malformed:(d/'malformed.json').write_text(json.dumps(malformed))
 with gzip.open(d/'stderr.gz','wb') as f:f.write(done.stderr)
 rec=dict(scene=page['scene'],arm=arm,exit_code=done.returncode if not malformed else 98,malformed_rows=len(malformed),command=cmd,env={k:v for k,v in envextra.items() if k!='OKUREAD_TEST_WORD_COMPARISON_KEY'},lease_attempts=attempts,rows=rows)
 print(json.dumps(dict(scene=page['scene'],arm=arm,code=done.returncode,proposals=[x for x in rows if x.get('event')=='cascade_proposals'][:1])),flush=True)
 return rec
def main():
 mode=sys.argv[1];out=E/(mode+'-'+next(x[6:] for x in sys.argv if x.startswith('--tag=')) if any(x.startswith('--tag=') for x in sys.argv) else mode+'-retry' if '--retry' in sys.argv else mode);out.mkdir();state=[]
 result=dict(binary_hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in B.glob('*.exe')},runs=state)
 def save(): (out/'results.json').write_text(json.dumps(result,separators=(',',':')))
 if mode=='diagnosis':
  for scene in ['held-out-06','held-out-16']:
   page=next(p for p in PAGES if p['scene']==scene)
   key=secrets.token_hex(32)
   for arm in ['control','cascade']:
    env=dict(OKUREAD_TEST_CASCADE_V2='0',OKUREAD_TEST_CASCADE_THRESHOLD='100',OKUREAD_TEST_CASCADE_DILATION='1',OKUREAD_TEST_CASCADE_HALO='64',OKUREAD_TEST_CASCADE_AREA='600',OKUREAD_TEST_CASCADE_EVIDENCE='1',OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_WORD_COMPARISON_KEY=key,OKUREAD_TEST_LABEL_TSV=str(Path(page['path']).with_suffix('.tsv')))
    state.append(run(out,page,arm,env));save()
 elif mode=='smoke':
  page=next(p for p in PAGES if p['scene']=='sparse')
  for arm in ['control','cascade']:
   state.append(run(out,page,arm,dict(OKUREAD_TEST_CASCADE_THRESHOLD='100',OKUREAD_TEST_CASCADE_DILATION='1',OKUREAD_TEST_CASCADE_HALO='64',OKUREAD_TEST_CASCADE_AREA='850'),2));save()
 elif mode=='feasibility':
  for page in [p for p in PAGES if p['group']=='TUNE']:
   for t in [100,200,300]:
    state.append(run(out,page,str(t),dict(OKUREAD_TEST_CASCADE_THRESHOLD=str(t),OKUREAD_TEST_CASCADE_DILATION='0',OKUREAD_TEST_CASCADE_HALO='48',OKUREAD_TEST_CASCADE_AREA='0',OKUREAD_TEST_CASCADE_EVIDENCE='1',OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_WORD_COMPARISON_KEY=secrets.token_hex(32))));save()
 elif mode in ['tune','frozen']:
  config=json.loads((E/'operating-point.json').read_text());result['frozen']=config
  for page in [p for p in PAGES if (p['group']=='TUNE')==(mode=='tune')]:
   key=secrets.token_hex(32)
   for arm in ['control','cascade']:
    env=dict(config,OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_WORD_COMPARISON_KEY=key,OKUREAD_TEST_LABEL_TSV=page.get('tsv',str(Path(page['path']).with_suffix('.tsv'))) if page['group']!='LEGACY' or 'tsv' in page else '')
    state.append(run(out,page,arm,env));save()
 elif mode in ['timing','complete','components','tree-timing','tree-complete','tree-components']:
  config=json.loads((E/'operating-point.json').read_text());result['frozen']=config
  names=['full','dense','sparse','game','held-out-03','held-out-17','held-out-09','held-out-06']
  held=[p for p in PAGES if p['group']=='HELD2'];names += [p['scene'] for p in sorted((p for p in held if p['background']!='thumbnail_grid'),key=lambda p:-len(p['words'])/(p['width']*p['height']))[:2]]+[p['scene'] for p in held if p['background']=='thumbnail_grid'][:2]
  if mode.endswith('components'):names=['game','held-out-03','held-out-17']+[p['scene'] for p in held if p['background']=='game_texture']
  names=list(dict.fromkeys(names));pages=[next(p for p in PAGES if p['scene']==s) for s in names]
  for cohort in [0,1]:
   for page in pages if cohort==0 else reversed(pages):
    for arm in ['control','cascade'] if cohort==0 else ['cascade','control']:
     env=dict(config)
     if mode.startswith('tree-'):
      env.update(OKUREAD_TEST_CASCADE=str(int(json.loads((E/'gate.json').read_text())['pass_gate'])),OKUREAD_TEST_TREE_BOXES=str(int(arm=='cascade')))
     r=run(out,page,arm+'-r'+str(cohort),env,6,mode.endswith('complete'));r['arm']=arm;r['cohort']=cohort;state.append(r);save()
 elif mode=='idle':
  config=json.loads((E/'operating-point.json').read_text());result['frozen']=config
  for scene in ['full','sparse','game','held-out-06']:
   page=next(p for p in PAGES if p['scene']==scene)
   for i,arm in enumerate(['control','cascade','cascade','control']):
    hint=arm=='cascade'
    env=dict(config,OKUREAD_TEST_EARLY_WAKE='1',OKUREAD_TEST_WAKE_THROUGH_IMAGE='1',OKUREAD_TEST_CLOCK_EXPERIMENT='1',OKUREAD_TEST_CLOCK_LOAD='1',OKUREAD_TEST_CLOCK_DURATION_MS='1000',OKUREAD_TEST_REQUEST_WARMUP='1',OKUREAD_TEST_REQUEST_WARMUP_CALLS='8',OKUREAD_TEST_WARMUP_SCHEDULE=','.join(['0']+['8' if hint else '0']*5),OKUREAD_TEST_WAKE_LEAD_SCHEDULE=','.join(['0']+['75' if hint else '0']*5),OKUREAD_TEST_REQUEST_GAPS=json.dumps([0]+[20]*5),OKUREAD_TEST_IDLE_SETTINGS=str(R/'evidence/fivefold-round1-cbe6c44b6dab4d6582d7d09ad6a8d677/idle-resident-settings.txt'))
    r=run(out,page,arm+'-r'+str(i),env,6,True);r['arm']=arm;r['cohort']=i;state.append(r);save()
 else:raise ValueError(mode)
if __name__=='__main__':main()
