"""Round 7 file fixtures only. Each run acquires the inherited GPU lease."""
import json,secrets,sys,hashlib,gzip,time
from pathlib import Path
import fivefold_round6 as prior
h=prior.h;PAGES=prior.PAGES;E=h.R/'evidence/fivefold-round7-20261112';h.E=E
if (E/'held4.json').exists():PAGES+=json.loads((E/'held4.json').read_text())['pages']
def load(p):
 p=Path(p);return json.loads(p.read_text()) if p.exists() else json.loads(gzip.decompress(p.with_name(p.name+'.gz').read_bytes()))
def save(p,obj):
 p=Path(p).with_name(Path(p).name+'.gz');tmp=p.with_name(p.name+'.tmp');tmp.write_bytes(gzip.compress(json.dumps(obj,separators=(',',':')).encode()))
 for attempt in range(20):
  try:tmp.replace(p);return
  except PermissionError:
   if attempt==19:raise
   time.sleep(.05)
base_run=h.run
def compact_run(*args,**kwargs):
 r=base_run(*args,**kwargs)
 out,page,arm=args[:3]
 for p in (out/(page['scene']+'-'+arm)).glob('*.jsonl'):
  b=p.read_bytes();q=p.with_name(p.name+'.gz');q.write_bytes(gzip.compress(b));assert gzip.decompress(q.read_bytes())==b;p.unlink()
 return r
h.run=compact_run
PROTECTED={p['scene'] for p in PAGES if p['group']=='LEGACY' and (p['scene'] in ['sourcecaption','full','caption','known','h_live5120'] or any(k in p['scene'] for k in ['title','menu','frame-','continuation-','slanted_','orange_heading']))}
CONFIG=dict(OKUREAD_TEST_TREE_BOXES='1',OKUREAD_TEST_CASCADE_V3='0',OKUREAD_TEST_TILE_SKIP='1',OKUREAD_TEST_CASCADE_THRESHOLD='100',OKUREAD_TEST_CASCADE_DILATION='5',OKUREAD_TEST_TILE_MARGIN='64',OKUREAD_TEST_PYRAMID_GRADIENT='1')
def main():
 mode=sys.argv[1];out=E/mode;out.mkdir();runs=[]
 result=dict(source=__import__('subprocess').check_output(['git','rev-parse','HEAD'],text=True).strip(),binary_hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in h.B.glob('*.exe')},runs=runs)
 pages=[p for p in PAGES if p['group']=='TUNE' or p['group']=='LEGACY' and (any(k in p['scene'] for k in ['menu','title']) or p['scene'] in ['full','h_live5120'])]
 arms=['control','p50','p100','p200'] if mode in ['coverage','gradient'] else ['control','cascade']
 if mode.startswith('route'):arms=['control','route950','route980','route995']
 if mode=='route-frozen':pages=[p for p in PAGES if p['group']!='TUNE'];arms=['control','route500']
 if mode in ['route-low','route-low-retry']:pages=[p for p in PAGES if p['group']=='TUNE'];arms=['control','route500','route700','route800']
 if mode=='route-low-retry':pages=[p for p in pages if int(p['scene'][-2:])>=17]
 if mode=='route-tune':pages=[p for p in PAGES if p['group']=='TUNE']
 if mode=='gradient':arms=['control','p100']
 if mode=='tune6':pages=[p for p in PAGES if p['scene']=='tune-05']
 if mode=='protected-supplement':pages=[p for p in PAGES if p['scene'] in PROTECTED and not (any(k in p['scene'] for k in ['menu','title']) or p['scene'] in ['full','h_live5120'])]
 if mode=='smoke':pages=[next(p for p in PAGES if p['scene']=='sparse')]
 if mode in ['frozen','frozen-retry']:pages=[p for p in PAGES if p['group']!='TUNE']
 if mode=='frozen-retry':
  complete={r['scene'] for r in load(E/'frozen/results.json')['runs'] if r['arm']=='cascade'}
  pages=[p for p in pages if p['scene'] not in complete]
 for p in pages:
  key=secrets.token_hex(32)
  for arm in arms:
   env=dict(CONFIG,OKUREAD_TEST_CASCADE=str(int(arm!='control')),OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_QUALITY_ONLY='1',OKUREAD_TEST_CASCADE_EVIDENCE='1',OKUREAD_TEST_WORD_COMPARISON_KEY=key,OKUREAD_TEST_LABEL_TSV=p.get('tsv',str(Path(p['path']).with_suffix('.tsv'))) if p['group']!='LEGACY' or 'tsv' in p else '')
   if mode=='tune6':env['OKUREAD_TEST_CASCADE_DILATION']='6'
   if arm.startswith('p'):env['OKUREAD_TEST_CASCADE_THRESHOLD']=arm[1:]
   if mode=='gradient':env['OKUREAD_TEST_PYRAMID_GRADIENT']='1'
   if mode.startswith('route'):env.update(OKUREAD_TEST_CASCADE='0',OKUREAD_TEST_SIZE_ROUTING=str(int(arm!='control')),OKUREAD_TEST_RECOGNIZER_DOUBT='1',OKUREAD_TEST_ROUTE_HEIGHT='48',OKUREAD_TEST_DOUBT_MIN=arm[5:] if arm!='control' else '980',OKUREAD_TEST_DOUBT_MEAN=arm[5:] if arm!='control' else '980')
   if mode.startswith('route-low') or mode=='route-frozen':env['OKUREAD_TEST_DOUBT_MEAN']='950'
   runs.append(h.run(out,p,arm,env));save(out/'results.json',result)
if __name__=='__main__':main()
