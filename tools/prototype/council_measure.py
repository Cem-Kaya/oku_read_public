"""Council optimization program: shared ABBA timing and labelled-quality protocol.

Compares two existing Release build directories (base, cand) on the frozen
file-fixture corpus. Every native host runs on a never-switched private desktop
and holds the shared GPU lease (inherited from release_phase2_measure.run).
No OS capture, visible window or input. Numeric rows and keyed hashes only;
no recognized text or image is written.

  python -B tools/prototype/council_measure.py timing   --base B --cand C --out DIR [--pages a,b]
  python -B tools/prototype/council_measure.py accuracy --base B --cand C --out DIR [--pages a,b] [--groups LEGACY,TUNE]
  python -B tools/prototype/council_measure.py summary  --out DIR

Timing: product defaults, inference reuse off, six reads per host, first read
kept apart, two reversed cohorts (base,cand / cand,base) giving ten warm reads
per arm and page for both the worker OCR interval and complete delivery.
"""
import argparse,collections,gzip,json,secrets,statistics,sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
import release_phase2_measure as m
corpus=m.corpus
TIMING=['full','dense','sparse','game','held-out-06','held3-17','held4-menu-00','held4-menu-01','held5-final-menu-00']
# Round-1 E0 / phase-3 "B" denominators (source e0613d4) for the fivefold target, complete ms.
GROUPS=['LEGACY','TUNE','HELD-OUT','HELD2','HELD3','HELD4','HELD5']
def load(p):return json.loads(gzip.decompress(p.read_bytes()))
def page(name):return next(p for p in m.PAGES if p['scene']==name)

def timing(out,names,reads):
 runs=[]
 for complete in [False,True]:
  for cohort in [0,1]:
   for name in names if cohort==0 else list(reversed(names)):
    for arm in ['base','cand'] if cohort==0 else ['cand','base']:
     r=m.run(out,page(name),f'{arm}{cohort}{int(complete)}',dict(OKUREAD_TEST_VERIFIED_CACHE='0'),reads,complete,arm=='base')
     r.update(arm=arm,cohort=cohort,complete=complete);runs.append(r);m.save(out/'results.json.gz',dict(runs=runs,reads=reads))
 return timing_summary(out)

def timing_summary(out):
 data=load(out/'results.json.gz');cells=collections.defaultdict(list);first=[]
 for r in data['runs']:
  events=[x for x in r['rows'] if x.get('event')==('file_app_iteration' if r['complete'] else 'latency_iteration')]
  assert len(events)==data['reads'],(r['scene'],r['arm'],len(events))
  first.append(dict(scene=r['scene'],arm=r['arm'],complete=r['complete'],cohort=r['cohort'],row=events[0]))
  for x in events[1:]:
   if r['complete']:
    v=dict(complete=x['request_to_handler_ms'],barrier=x['CaptureBarrierUs'],adjusted=x['request_to_handler_ms']-x['CaptureBarrierUs'],app_ocr=x['OcrUs'],build_surfaces=x.get('BuildSurfacesUs',0),detector_calls=x['DetectorCalls'],recognizer_calls=x['RecognizerCalls'])
    # Additional columns (round r1-b): complete minus in-app OCR, fixture acquisition, and whether the barrier flushed.
    v.update(minus_ocr=x['request_to_handler_ms']-x['OcrUs'],capture=x.get('CaptureUs',0))
    if x.get('CaptureBarrierFlushes') is not None:v['flushes']=x['CaptureBarrierFlushes']
   else:v=dict(ocr=x['ocr_ms'])
   cells[r['scene'],r['arm']].append(v)
 rows=[]
 for scene in dict.fromkeys(s for s,_ in cells):
  row=dict(scene=scene)
  for arm in ['base','cand']:
   v=cells[scene,arm];keys=sorted({k for x in v for k in x})
   row[arm]={k:statistics.median(x[k] for x in v if k in x) for k in keys};row[arm]['n']=min(sum(k in x for x in v) for k in keys)
  for k in ['ocr','complete','adjusted']:
   if k in row['base'] and k in row['cand']:row[k+'_speedup']=row['base'][k]/row['cand'][k]
  rows.append(row)
 geo={k:statistics.geometric_mean(r[k+'_speedup'] for r in rows) for k in ['ocr','complete','adjusted'] if all(k+'_speedup' in r for r in rows)}
 result=dict(rows=rows,geometric_mean_speedup=geo,first=first,hosts=len(data['runs']));(out/'timing-summary.json').write_text(json.dumps(result,indent=1))
 lines=['| Page | n | OCR base/cand ms | x | Complete base/cand ms | x | Minus own barrier base/cand ms | x | Barrier base/cand ms |','|---|---|---|---|---|---|---|---|---|']
 for r in rows:
  b,c=r['base'],r['cand'];f=lambda k:f"{b.get(k,float('nan')):.1f}/{c.get(k,float('nan')):.1f}";s=lambda k:f"{r.get(k+'_speedup',float('nan')):.3f}"
  lines.append(f"| {r['scene']} | {b['n']}/{c['n']} | {f('ocr')} | {s('ocr')} | {f('complete')} | {s('complete')} | {f('adjusted')} | {s('adjusted')} | {f('barrier')} |")
 lines.append('| geometric mean | | | '+f"{geo.get('ocr',float('nan')):.3f}"+' | | '+f"{geo.get('complete',float('nan')):.3f}"+' | | '+f"{geo.get('adjusted',float('nan')):.3f}"+' | |')
 # Supplementary table: complete minus in-app OCR, fixture acquisition, flushing reads.
 extra=[r for r in rows if 'minus_ocr' in r['base'] and 'minus_ocr' in r['cand']]
 if extra:
  for r in extra:r['minus_ocr_speedup']=r['base']['minus_ocr']/r['cand']['minus_ocr']
  result['geometric_mean_minus_ocr_speedup']=statistics.geometric_mean(r['minus_ocr_speedup'] for r in extra)
  fraction=lambda scene,arm:(lambda v:sum(v)/len(v) if v else float('nan'))([x['flushes'] for x in cells[scene,arm] if 'flushes' in x])
  lines+=['','| Page | Complete minus in-app OCR base/cand ms | x | Fixture acquisition (CaptureUs) base/cand ms | BuildSurfaces base/cand ms | Flushing warm reads cand |','|---|---|---|---|---|---|']
  for r in extra:
   b,c=r['base'],r['cand']
   lines.append(f"| {r['scene']} | {b['minus_ocr']:.1f}/{c['minus_ocr']:.1f} | {r['minus_ocr_speedup']:.3f} | {b['capture']:.1f}/{c['capture']:.1f} | {b['build_surfaces']:.1f}/{c['build_surfaces']:.1f} | {fraction(r['scene'],'cand'):.2f} |")
  lines.append(f"| geometric mean | | {result['geometric_mean_minus_ocr_speedup']:.3f} | | | |")
  (out/'timing-summary.json').write_text(json.dumps(result,indent=1))
 (out/'timing-table.md').write_text('\n'.join(lines)+'\n');print('\n'.join(lines));return result

def accuracy(out,pages,reads):
 runs=[]
 for p in sorted(pages,key=lambda p:p['scene'] not in corpus.PROTECTED):
  flags=dict(OKUREAD_TEST_VERIFIED_CACHE='0',OKUREAD_TEST_WORD_AUDIT='1',OKUREAD_TEST_QUALITY_ONLY='1',OKUREAD_TEST_WORD_COMPARISON_KEY=secrets.token_hex(32))
  tsv=p.get('tsv',str(Path(p['path']).with_suffix('.tsv')))
  if Path(tsv).exists():flags['OKUREAD_TEST_LABEL_TSV']=tsv
  for arm in ['base','cand']:
   r=m.run(out,p,arm,flags,reads,baseline=arm=='base');compact=[];started=finished=False
   for row in r['rows']:
    event=row.get('event')
    if event=='latency_word_audit':
     if started and row['index']==0:finished=True
     if finished:continue
     started=True;compact.append(dict(event=event,index=row['index'],text_sha256=row['text_sha256']))
    elif event in ['label_metric','label_false_words','host_result']:compact.append(row)
   r.update(arm=arm,rows=compact);runs.append(r);m.save(out/'results.json.gz',dict(runs=runs,reads=reads))
 return accuracy_summary(out)

def accuracy_summary(out):
 runs=load(out/'results.json.gz')['runs'];by=collections.defaultdict(dict)
 for r in runs:by[r['scene']][r['arm']]=r
 bins=collections.defaultdict(collections.Counter);raw=[]
 for scene,arms in by.items():
  if set(arms)!={'base','cand'}:continue
  p=page(scene);words={a:collections.Counter(x['text_sha256'] for x in arms[a]['rows'] if x.get('event')=='latency_word_audit') for a in arms}
  raw.append(dict(scene=scene,group=p['group'],protected=scene in corpus.PROTECTED,base=words['base'].total(),cand=words['cand'].total(),lost=(words['base']-words['cand']).total(),gained=(words['cand']-words['base']).total()))
  for a,r in arms.items():
   seen=set()
   for x in r['rows']:
    if x.get('event')=='label_metric' and x['index'] not in seen:
     seen.add(x['index']);cap=p['words'][x['index']].get('cap_height');cap='unknown' if cap is None else next(n for high,n in [(10,'<=10'),(14,'11-14'),(22,'15-22'),(40,'23-40'),(10**9,'>40')] if cap<=high)
     for name in ['overall','cap:'+cap,'bg:'+p['background']]:bins[p['group'],name,a].update(dict(n=1,exact=int(x['matched']),characters=x['characters'],errors=x['errors']))
   false=[x['count'] for x in r['rows'] if x.get('event')=='label_false_words']
   if false:
    for name in ['overall','bg:'+p['background']]:bins[p['group'],name,a].update(false=false[0])
 gates=[]
 for (group,name,arm) in sorted(bins):
  if arm!='base' or not bins[group,name,'base']['n']:continue
  a=bins[group,name,'base'];b=bins[group,name,'cand'];n=a['n']
  if not b['n']:continue
  delta=100*b['exact']/b['n']-100*a['exact']/n;cer=100*b['errors']/b['characters']-100*a['errors']/a['characters']
  passed=b['n']==n and delta>=(0 if group=='LEGACY' else -.3 if name=='overall' else -1)
  if name=='overall':passed=passed and cer<=.3 and b['false']<=a['false']*1.1
  if name!='overall' and n<100:passed=None
  gates.append(dict(group=group,bin=name,n=n,base_exact=a['exact'],cand_exact=b['exact'],recall_delta_pp=delta,cer_delta_pp=cer,base_false=a['false'],cand_false=b['false'],pass_gate=passed))
 legacy=[x for x in raw if x['group']=='LEGACY'];lost=sum(x['lost'] for x in legacy);total=sum(x['base'] for x in legacy);protected=[x for x in raw if x['protected'] and x['lost']]
 ok=all(g['pass_gate'] is not False for g in gates) and lost<=total*.002 and not protected
 result=dict(pass_gate=ok,pages=len(raw),bins=gates,raw=raw,legacy_raw_lost=lost,legacy_raw_total=total,protected_raw_losses=protected,changed_pages=[x for x in raw if x['lost'] or x['gained']])
 (out/'accuracy-summary.json').write_text(json.dumps(result,indent=1))
 print('| Group | Labels | Exact base/cand | Recall delta pp | CER delta pp | False base/cand | Gate |\n|---|---|---|---|---|---|---|')
 for g in gates:
  if g['bin']=='overall':print(f"| {g['group']} | {g['n']} | {g['base_exact']}/{g['cand_exact']} | {g['recall_delta_pp']:+.3f} | {g['cer_delta_pp']:+.3f} | {g['base_false']}/{g['cand_false']} | {'PASS' if g['pass_gate'] else 'FAIL'} |")
 print('failed bins:',[(g['group'],g['bin']) for g in gates if g['pass_gate'] is False]);print(f'LEGACY raw lost {lost}/{total}; protected pages with raw losses: {[x["scene"] for x in protected]}; pages changed: {len(result["changed_pages"])}/{len(raw)}');print('QUALITY GATE','PASS' if ok else 'FAIL');return result

def main():
 a=argparse.ArgumentParser();a.add_argument('mode',choices=['timing','accuracy','summary']);a.add_argument('--base');a.add_argument('--cand');a.add_argument('--out',required=True);a.add_argument('--pages');a.add_argument('--groups');a.add_argument('--reads',type=int)
 o=a.parse_args();out=Path(o.out)
 if o.mode=='summary':
  if (out/'results.json.gz').exists():
   (timing_summary if 'complete' in load(out/'results.json.gz')['runs'][0] else accuracy_summary)(out)
  return
 m.BASE=Path(o.base);m.RELEASE=Path(o.cand)
 for b in [m.BASE,m.RELEASE]:assert (b/'oku_read_desktop_host.exe').exists(),b
 out.mkdir(parents=True);names=o.pages.split(',') if o.pages else None
 (out/'identity.json').write_text(json.dumps(dict(mode=o.mode,base=str(m.BASE),cand=str(m.RELEASE),binaries={str(b):{p.name:m.hashlib.sha256(p.read_bytes()).hexdigest() for p in b.glob('*.exe')} for b in [m.BASE,m.RELEASE]}),indent=1))
 if o.mode=='timing':timing(out,names or TIMING,o.reads or 6)
 else:
  pages=[p for p in m.PAGES if (not names or p['scene'] in names) and (not o.groups or p['group'] in o.groups.split(','))];accuracy(out,pages,o.reads or 1)
if __name__=='__main__':main()
