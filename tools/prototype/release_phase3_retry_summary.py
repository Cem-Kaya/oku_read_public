"""Audit compact I6 receipts; refuse incomplete corpora and dirty teardown."""
import collections,gzip,json,statistics
from pathlib import Path
import release_phase3_retries as q
m=q.m;E=q.E

def load(p):return json.loads(gzip.decompress(p.read_bytes()))
def clean(r):
 hosts=[x for x in r['rows'] if x.get('event')=='host_result']
 created=[x for x in r['rows'] if x.get('event')=='desktop_created']
 assert len(created)==1 and created[0]['isolated'] and created[0]['private_receives_input'] is False and created[0]['switch_access_requested'] is False
 assert len(hosts)==1 and hosts[0]['passed'] and hosts[0]['desktop_destroyed']
 assert not any(hosts[0][k] for k in ['host_desktop_leaks','residual_processes','private_windows_after_exit'])
def words(r):return collections.Counter(x['text_sha256'] for x in r['rows'] if x.get('event')=='latency_word_audit')
def accuracy():
 runs=load(E/'accuracy/results.json.gz')['runs'];assert len(runs)==len(m.PAGES)*4
 cells={};bins=collections.defaultdict(collections.Counter);raw=[];calls=[]
 for p in m.PAGES:
  arms={r['arm']:r for r in runs if r['scene']==p['scene']};assert set(arms)==set(q.ARMS)
  for arm,r in arms.items():
   clean(r)
   for x in r['rows']:
    if x.get('event')=='label_metric':
     label=p['words'][x['index']];cap=label.get('cap_height');cap='unknown' if cap is None else next(name for high,name in [(10,'<=10'),(14,'11-14'),(22,'15-22'),(40,'23-40'),(100000,'>40')] if cap<=high)
     for name in ['overall','cap:'+cap]:bins[p['group'],name,arm].update(n=1,exact=int(x['matched']),characters=x['characters'],errors=x['errors'])
    if x.get('event')=='label_false_words':bins[p['group'],'overall',arm].update(false=x['count'])
   events=r['rows'];retry=sum(x.get('rerun') is True for x in events if x.get('event')=='recognizer_doubt')
   medium=sum(x.get('small') is False for x in events if x.get('event')=='routed_call')+sum(x.get('event') in ['retry_batch_call','doubt_retry'] for x in events)
   if arm=='B':medium=next(x['recognizer_calls'] for x in events if x.get('event')=='latency_iteration')
   calls.append(dict(scene=p['scene'],arm=arm,retries=retry,medium_calls=medium,partial_retry_groups=[x['samples'] for x in events if x.get('event')=='retry_batch_call' and x['samples']<int(arm[1:])]))
  reference=words(arms['R1'])
  for arm in ['R4','R8']:
   candidate=words(arms[arm]);raw.append(dict(scene=p['scene'],group=p['group'],arm=arm,protected=p['scene'] in m.corpus.PROTECTED,total=reference.total(),lost=(reference-candidate).total(),gained=(candidate-reference).total()))
 groups=[];gates=[]
 for group in ['LEGACY','TUNE','HELD-OUT','HELD2','HELD3','HELD4','HELD5']:
  for arm in q.ARMS:
   a=dict(bins[group,'overall',arm]);a.update(group=group,arm=arm);a['recall']=100*a['exact']/a['n'];a['cer']=100*a['errors']/a['characters'];groups.append(a)
  ref=next(x for x in groups if x['group']==group and x['arm']=='R1')
  for arm in ['R4','R8']:
   c=next(x for x in groups if x['group']==group and x['arm']==arm)
   gates.append(dict(group=group,arm=arm,exact_delta=c['exact']-ref['exact'],recall_delta=c['recall']-ref['recall'],cer_delta=c['cer']-ref['cer'],false_delta=c['false']-ref['false'],passed=c['n']==ref['n'] and c['recall']>=ref['recall']-.1-1e-9 and c['cer']<=ref['cer']+.05+1e-9 and c['false']<=ref['false']*1.02))
 overall={}
 for arm in ['R4','R8']:
  exact=sum(x['exact'] for x in groups if x['arm']==arm);ref_exact=sum(x['exact'] for x in groups if x['arm']=='R1')
  protected=[x for x in raw if x['arm']==arm and x['protected']]
  assert len(protected)==20
  overall[arm]=dict(exact=exact,reference_exact=ref_exact,protected_files=20,protected_lost=sum(x['lost'] for x in protected),passed=exact>=ref_exact and not any(x['lost'] for x in protected) and all(x['passed'] for x in gates if x['arm']==arm))
 result=dict(groups=groups,gates=gates,overall=overall,bins=[dict(group=g,bin=b,arm=a,**v,recall=100*v['exact']/v['n']) for (g,b,a),v in bins.items() if v['n']],raw=raw,calls=calls)
 m.save(E/'accuracy-summary.json.gz',result);print(json.dumps(overall),flush=True)
 return result



def labels(p):
 path=Path(p.get('tsv',str(Path(p['path']).with_suffix('.tsv'))))
 if not path.exists():return []
 result=[]
 for line in path.read_text(encoding='utf-8').splitlines():
  fields=line.split('\t',4);assert len(fields)==5;result.append(dict(box=list(map(float,fields[:4])),text=fields[4]))
 return result

def differences():
 runs=load(E/'differences/results.json.gz')['runs'];assert len(runs)==len(m.PAGES)*2
 normal=load(E/'accuracy/results.json.gz')['runs']
 digests={(r['scene'],r['arm']):next(x['content_sha256'] for x in r['rows'] if x.get('event')=='latency_iteration') for r in normal}
 for r in runs:assert digests[r['scene'],r['arm']]==next(x['content_sha256'] for x in r['rows'] if x.get('event')=='latency_iteration'),(r['scene'],r['arm'],'parity probe changed normal output')
 rows=[]
 for r in runs:
  clean(r);p=next(p for p in m.PAGES if p['scene']==r['scene']);truth=labels(p)
  for x in r['rows']:
   if x.get('event')!='retry_parity_difference' or x['text_equal']:continue
   box=x['box'];x0=min(box[::2]);x1=max(box[::2]);y0=min(box[1::2]);y1=max(box[1::2]);covered=[]
   for label in truth:
    a,b,c,d=label['box'];area=max(0,min(x1,c)-max(x0,a))*max(0,min(y1,d)-max(y0,b))
    if area>=.5*(c-a)*(d-b):covered.append(label['text'])
   expected=' '.join(covered) if covered else None
   one=x['batch_one_text'];batch=x.get('batched_text',x.get('batch_eight_text'))
   rows.append(dict(scene=r['scene'],file=p['path'],arm=r['arm'],crop=x['crop'],fallback=x['fallback'],box=box,R1=one,batched=batch,change_kind='segmentation' if one==batch else 'literal',label_phrase=expected,R1_matches_label=one==expected if expected is not None else None,batched_matches_label=batch==expected if expected is not None else None,label_rule='ordered TSV labels with at least half their area covered; formal corpus gate uses the independent IoU scorer'))
 target=E/'text-differences.jsonl';q.text_receipt(target,''.join(json.dumps(x,ensure_ascii=False)+'\n' for x in rows))
 m.save(E/'differences-summary.json.gz',dict(crops=rows,total=len(rows),by_arm={a:sum(x['arm']==a for x in rows) for a in ['R4','R8']}))
 print(json.dumps(dict(text_differences=len(rows))),flush=True);return rows

def timing(mode):
 runs=load(E/mode/'results.json.gz')['runs'];assert len(runs)==len(q.NAMES)*8
 normal=load(E/'accuracy/results.json.gz')['runs']
 counts={(r['scene'],r['arm']):next(x for x in r['rows'] if x.get('event')=='latency_iteration') for r in normal}
 samples=collections.defaultdict(list);first=[]
 for r in runs:
  clean(r);events=[x for x in r['rows'] if x.get('event')=='file_app_iteration'];assert len(events)==6
  expected=counts[r['scene'],r['arm']]
  for event in events:
   assert event['RecognizerCalls']==expected['recognizer_calls'] and event['DetectorCalls']==expected['detector_calls'],(r['scene'],r['arm'],'timed route differs from accuracy arm')
  first.append(dict(scene=r['scene'],arm=r['arm'],sequence=r['sequence'],sample=events[0]))
  for x in events[1:]:
   if mode=='idle':assert x['caller_gap_ms']>=20000
   samples[r['scene'],r['arm']].append(dict(ocr_ms=x['OcrUs'],complete_ms=x['request_to_handler_ms'],barrier_ms=x['CaptureBarrierUs'],recognizer_calls=x['RecognizerCalls'],gap_ms=x['caller_gap_ms']))
 rows=[]
 for (scene,arm),values in samples.items():
  assert len(values)==10
  rows.append(dict(scene=scene,arm=arm,n=10,ocr_ms=statistics.median(x['ocr_ms'] for x in values),complete_ms=statistics.median(x['complete_ms'] for x in values),recognizer_calls=sorted(set(x['recognizer_calls'] for x in values)),minimum_gap_ms=min(x['gap_ms'] for x in values),samples=values))
 gates={}
 for arm in ['R4','R8']:
  compared=[]
  for scene in sorted({r['scene'] for r in rows}):
   a=next(r for r in rows if r['scene']==scene and r['arm']=='R1');b=next(r for r in rows if r['scene']==scene and r['arm']==arm)
   compared.append(dict(scene=scene,ocr_delta_percent=100*(b['ocr_ms']/a['ocr_ms']-1)))
  gates[arm]=dict(pages=compared,passed=all(x['ocr_delta_percent']<=2 for x in compared) and all(next(x for x in compared if x['scene']==scene)['ocr_delta_percent']<=-5 for scene in ['held4-menu-01','held5-final-menu-01']))
 result=dict(rows=rows,first=first,gates=gates);m.save(E/(mode+'-summary.json.gz'),result);print(json.dumps(dict(mode=mode,gates=gates)),flush=True);return result

if __name__=='__main__':
 import sys
 mode=sys.argv[1] if len(sys.argv)>1 else 'accuracy'
 if mode=='accuracy':accuracy()
 elif mode=='differences':differences()
 else:timing(mode)
