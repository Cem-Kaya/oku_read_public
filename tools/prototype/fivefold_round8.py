"""Round 8 private fixtures. All native hosts acquire gpu_serial.py via inherited runner."""
import json,secrets,hashlib,gzip,sys,subprocess as sp
from pathlib import Path
import fivefold_round7 as old
h=old.h;PAGES=old.PAGES;PROTECTED=old.PROTECTED;load=old.load;save=old.save
PARENT_E=h.R/'evidence/fivefold-round8-20261112';E=PARENT_E/'final-regions';E.mkdir(exist_ok=True);h.E=E
CONFIG=dict(OKUREAD_TEST_TREE_BOXES='1',OKUREAD_TEST_CASCADE_V2='0',OKUREAD_TEST_CASCADE_V3='0',OKUREAD_TEST_TILE_SKIP='0',OKUREAD_TEST_CASCADE_REGION_GUARD='1',OKUREAD_TEST_CASCADE_THRESHOLD='100',OKUREAD_TEST_CASCADE_DILATION='1',OKUREAD_TEST_CASCADE_HALO='64',OKUREAD_TEST_CASCADE_AREA='600',OKUREAD_TEST_CASCADE_TALL='64',OKUREAD_TEST_CASCADE_HALF='1',OKUREAD_TEST_CASCADE_HALF_PAD='64',OKUREAD_TEST_SIZE_ROUTING='0')
if (PARENT_E/'held4-new-supplement.json').exists():PAGES+=load(PARENT_E/'held4-new-supplement.json')['pages']
if (E/'held5-final.json').exists():PAGES+=load(E/'held5-final.json')['pages']
elif (E/'held5.json').exists():PAGES+=load(E/'held5.json')['pages']
def series(mode,pages,arms):
 out=E/mode;out.mkdir();runs=[];result=dict(config=CONFIG,source=sp.check_output(['git','rev-parse','HEAD'],text=True).strip(),binary_hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in h.B.glob('*.exe')},runs=runs)
 for p in pages:
  key=secrets.token_hex(32)
  for arm,extra in arms:
   env=dict(CONFIG,OKUREAD_TEST_CASCADE=str(int(arm!='control')),OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_QUALITY_ONLY='1',OKUREAD_TEST_WORD_COMPARISON_KEY=key,OKUREAD_TEST_LABEL_TSV=p.get('tsv',str(Path(p['path']).with_suffix('.tsv'))) if p['group']!='LEGACY' or 'tsv' in p else '');env.update(extra)
   r=h.run(out,p,arm,env);runs.append(r);save(out/'results.json',result)
   if r['exit_code']:raise RuntimeError((p['scene'],arm,r['exit_code']))
 return result

def gate(mode,arm):
 import importlib.util
 spec=importlib.util.spec_from_file_location('g','tools/prototype/fivefold_round5a_metrics.py');g=importlib.util.module_from_spec(spec);spec.loader.exec_module(g)
 rr=load(E/mode/'results.json')['runs'];rr=[dict(r,arm='cascade' if r['arm']==arm else 'control') for r in rr if r['arm'] in ['control',arm]]
 out=E/(mode+'-gate-'+arm);out.mkdir(exist_ok=True);source=Path('tools/prototype/fivefold_round5a_metrics.py').read_text();a=source.index(' runs=[]');b=source.index(' sums=',a);source=source[:a]+' runs=PROVIDED\n'+source[b:];exec(compile(source,'inherited-gate','exec'),g.__dict__);g.PROVIDED=rr;g.E=out;g.PAGES=[p for p in PAGES if p['scene'] in {r['scene'] for r in rr}];g.main()
 d=load(out/'gate.json');d['owner_raw_losses']=[x for x in d['differences'] if x['scene'] in PROTECTED and x['lost_raw_indices']];d['pass_gate']=d['pass_gate'] and not d['owner_raw_losses'];save(out/'gate.json',d);original=out/'gate.json';retained=out/'gate-inherited.json';serial=0
 while retained.exists():serial+=1;retained=out/('gate-inherited-'+str(serial)+'.json')
 original.rename(retained);print('GATE',mode,arm,d['pass_gate'],flush=True);return d

def main():
 mode=sys.argv[1]
 if mode=='diagnosis':series(mode,[p for p in PAGES if p['scene'] in ['held-out-06','held-out-16']],[('control',{}),('cascade',{})]);gate(mode,'cascade')
 elif mode=='tune':
  arms=[('control',{})]+[(f'tall{t}',dict(OKUREAD_TEST_CASCADE_TALL=str(t))) for t in [32,40,48,64]]
  series(mode,[p for p in PAGES if p['group']=='TUNE'],arms)
  for a,_ in arms[1:]:gate(mode,a)
 elif mode=='protected':series(mode,[p for p in PAGES if p['scene'] in PROTECTED],[('control',{}),('cascade',{})]);gate(mode,'cascade')
 elif mode=='half':
  series(mode,[p for p in PAGES if p['scene'] in ['sparse','game','full','held-out-06']]+[p for p in PAGES if p['group']=='TUNE'],[('control',{}),('off',dict(OKUREAD_TEST_CASCADE_HALF='0')),('half48',dict(OKUREAD_TEST_CASCADE_HALF='1',OKUREAD_TEST_CASCADE_HALF_PAD='48')),('half64',dict(OKUREAD_TEST_CASCADE_HALF='1',OKUREAD_TEST_CASCADE_HALF_PAD='64'))])
 elif mode in ['qualified-tune','qualified-owned','frozen-owned','frozen-final','frozen']:
  if mode in ['frozen-final','frozen-owned']:
   q=json.loads(gzip.decompress((E/('qualified-owned-gate-cascade/gate.json.gz' if mode=='frozen-owned' else 'qualified-tune-gate-cascade/gate.json.gz')).read_bytes()));assert q['pass_gate'],'Corrected selected TUNE/protected point failed; no HELD5 evaluation authorized.'
  CONFIG.update(load(E/'freeze.json')['config']);series(mode,[p for p in PAGES if (p['group']=='TUNE' or p['scene'] in PROTECTED) if mode in ['qualified-tune','qualified-owned']] if mode in ['qualified-tune','qualified-owned'] else sorted([p for p in PAGES if p['group']!='TUNE'],key=lambda p:p['group']!='HELD5'),[('control',{}),('cascade',{})]);gate(mode,'cascade')
 elif mode in ['timing','complete','idle']:
  if mode=='timing' and not (E/'confirmation-complete.json').exists():
   sp.run([sys.executable,'-B','tools/prototype/fivefold_round8_confirm.py'],check=True)
   PAGES[:]=[p for p in PAGES if p['group']!='HELD5']+load(E/'held5-final.json')['pages']
  from fivefold_round7_timing import names
  CONFIG.update(load(E/'freeze.json')['config']);selected=names+['held4-00','held4-01','held4-menu-00','held4-menu-01']+[p['scene'] for p in PAGES if p['group']=='HELD5' and not p.get('menu_title_like')][:2]+[p['scene'] for p in PAGES if p['group']=='HELD5' and p.get('menu_title_like')][:2]
  if mode=='idle':selected=['sparse','game','held-out-06',next(p['scene'] for p in PAGES if p['group']=='HELD5' and p.get('menu_title_like'))]
  out=E/mode;out.mkdir();runs=[];result=dict(config=CONFIG,binary_hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in h.B.glob('*.exe')},runs=runs)
  for cohort in [0,1]:
   for name in selected if cohort==0 else reversed(selected):
    p=next(p for p in PAGES if p['scene']==name)
    for arm in ['control','cascade'] if cohort==0 else ['cascade','control']:
     env=dict(CONFIG,OKUREAD_TEST_CASCADE=str(int(arm=='cascade')))
     if mode=='idle':
      hint=arm=='cascade';env.update(OKUREAD_TEST_EARLY_WAKE='1',OKUREAD_TEST_WAKE_THROUGH_IMAGE='1',OKUREAD_TEST_CLOCK_EXPERIMENT='1',OKUREAD_TEST_CLOCK_LOAD='1',OKUREAD_TEST_CLOCK_DURATION_MS='1000',OKUREAD_TEST_REQUEST_WARMUP='1',OKUREAD_TEST_REQUEST_WARMUP_CALLS='8',OKUREAD_TEST_WARMUP_SCHEDULE=','.join(['0']+['8' if hint else '0']*5),OKUREAD_TEST_WAKE_LEAD_SCHEDULE=','.join(['0']+['75' if hint else '0']*5),OKUREAD_TEST_REQUEST_GAPS=json.dumps([0]+[20]*5),OKUREAD_TEST_IDLE_SETTINGS=str(h.R/'evidence/fivefold-round1-cbe6c44b6dab4d6582d7d09ad6a8d677/idle-resident-settings.txt'))
     r=h.run(out,p,arm+str(cohort),env,6,mode!='timing');r.update(arm=arm,cohort=cohort);runs.append(r);save(out/'results.json',result)
     if r['exit_code']:raise RuntimeError((name,arm,r['exit_code']))
 else:raise ValueError(mode)
if __name__=='__main__':main()
