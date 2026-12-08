"""Revised non-inferiority gate and numeric index differences."""
import collections,json
from fivefold_round5a import E,PAGES

def cap(c):return 'unknown' if c is None else next(n for k,n in [(10,'<=10'),(14,'11-14'),(22,'15-22'),(40,'23-40'),(10000,'>40')] if c<=k)
def main():
 runs=[]
 for mode in ['tune','frozen']:
  path=E/mode/'results.json'
  if path.exists():runs+=json.loads(path.read_text())['runs']
 sums=collections.defaultdict(lambda:dict(labels=0,exact=0,characters=0,errors=0,false=0));differences=[];failures=[]
 for r in runs:
  p=next(p for p in PAGES if p['scene']==r['scene']);group=p['group'];arm=r['arm']
  if r['exit_code']:failures.append([r['scene'],arm,r['exit_code']]);continue
  for x in r['rows']:
   if x.get('event')=='label_metric':
    label=p['words'][x['index']]
    for b in ['overall','cap:'+cap(label.get('cap_height')),'bg:'+p['background']]:
     a=sums[group,b,arm];a['labels']+=1;a['exact']+=x['matched'];a['characters']+=x['characters'];a['errors']+=x['errors']
   if x.get('event')=='label_false_words':
    for b in ['overall','bg:'+p['background']]:sums[group,b,arm]['false']+=x['count']
 rows=[]
 for group,b,arm in list(sums):
  if arm!='control':continue
  a=sums[group,b,'control'];c=sums[group,b,'cascade'];n=a['labels']
  if not n:continue
  def metrics(v):return dict(**v,recall=100*v['exact']/v['labels'] if v['labels'] else None,cer=100*v['errors']/v['characters'] if v['characters'] else None)
  a=metrics(a);c=metrics(c)
  delta=dict(recall=c['recall']-a['recall'],cer=c['cer']-a['cer'],false=c['false']-a['false']) if c['recall'] is not None else {}
  passed=c['labels']==n and (delta['recall']>=(-.3 if b=='overall' else -1) if group!='LEGACY' else delta['recall']>=0)
  if b=='overall':passed=passed and delta['cer']<=.3 and c['false']<=a['false']*1.1
  if b!='overall' and n<100:passed=None
  rows.append(dict(group=group,bin=b,baseline=a,candidate=c,delta=delta,pass_gate=passed))
 total_raw=total_lost=0
 for p in PAGES:
  a=next((r for r in runs if r['scene']==p['scene'] and r['arm']=='control'),None);c=next((r for r in runs if r['scene']==p['scene'] and r['arm']=='cascade'),None)
  if not a or not c:continue
  aa=[x for x in a['rows'] if x.get('event')=='latency_word_audit'];cc=[x for x in c['rows'] if x.get('event')=='latency_word_audit'];remaining=collections.Counter(x['text_sha256'] for x in cc);lost=[]
  for x in aa:
   if remaining[x['text_sha256']]:remaining[x['text_sha256']]-=1
   else:lost.append(x['index'])
  la={x['index']:x for x in a['rows'] if x.get('event')=='label_metric'};lc={x['index']:x for x in c['rows'] if x.get('event')=='label_metric'}
  changes=[i for i in la if i not in lc or (la[i]['matched'],la[i]['errors'])!=(lc[i]['matched'],lc[i]['errors'])]
  differences.append(dict(scene=p['scene'],group=p['group'],baseline_raw=len(aa),candidate_raw=len(cc),lost_raw_indices=lost,changed_label_indices=changes))
  if p['group']=='LEGACY':total_raw+=len(aa);total_lost+=len(lost)
 expected=len(PAGES)*2;coverage=len(runs)==expected
 result=dict(complete_corpus=coverage,rows=rows,differences=differences,failures=failures,legacy_raw=dict(baseline=total_raw,lost=total_lost,allowed=total_raw*.002,pass_gate=total_lost<=total_raw*.002),pass_gate=coverage and all(r['pass_gate'] is not False for r in rows) and not failures and total_lost<=total_raw*.002)
 (E/'gate.json').write_text(json.dumps(result,separators=(',',':')))
 print(json.dumps({k:v for k,v in result.items() if k not in ['rows','differences']}));print(json.dumps([r for r in rows if r['bin']=='overall']))
if __name__=='__main__':main()
