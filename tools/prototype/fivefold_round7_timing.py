"""Fresh ABBA, first read excluded, ten warm reads per cell. Each host leased."""
import json,hashlib,sys
from fivefold_round7 import E,h,PAGES,CONFIG,load,save
names=['full','dense','sparse','game','held-out-03','held-out-17','held-out-09','held-out-06','held2-03','held2-13','held2-04','held2-11','held3-02','held3-09','held3-03','held3-17']
def main():
 mode=sys.argv[1];out=E/mode;out.mkdir();f=json.loads((E/'freeze.json').read_text());ad=json.loads((E/'admission.json').read_text()) if (E/'admission.json').exists() else dict(detector=True,recognizer=False)
 selected=names+[p['scene'] for p in PAGES if p['group']=='HELD4'][:2]+[p['scene'] for p in PAGES if p['group']=='HELD4' and p.get('menu_title_like')][:2]
 if mode.startswith('route'):selected=['full','dense','held-out-09','held-out-19','tune-14','held3-17',max((p for p in PAGES if p['group']=='HELD4'),key=lambda p:len(p['words']))['scene']]
 if mode=='idle':selected=['full','dense','sparse','game','held-out-06','held3-menu-0']
 # Actual menu scene has a zero-padded suffix.
 selected=['held3-menu-00' if s=='held3-menu-0' else s for s in selected]
 pages=[next(p for p in PAGES if p['scene']==s) for s in selected];runs=[]
 result=dict(binary_hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in h.B.glob('*.exe')},runs=runs)
 for cohort in [0,1]:
  for p in pages if cohort==0 else reversed(pages):
   for arm in ['control','combined'] if cohort==0 else ['combined','control']:
    candidate=arm=='combined';det=mode.startswith('skip') or (not mode.startswith('route') and ad['detector']);rec=mode.startswith('route') or (not mode.startswith('skip') and ad['recognizer'])
    env=dict(f['detector'],**f['recognizer'],OKUREAD_TEST_CASCADE=str(int(candidate and det)),OKUREAD_TEST_SIZE_ROUTING=str(int(candidate and rec)),OKUREAD_TEST_TREE_BOXES='1')
    if mode=='idle':
     hint=candidate;env.update(OKUREAD_TEST_EARLY_WAKE='1',OKUREAD_TEST_WAKE_THROUGH_IMAGE='1',OKUREAD_TEST_CLOCK_EXPERIMENT='1',OKUREAD_TEST_CLOCK_LOAD='1',OKUREAD_TEST_CLOCK_DURATION_MS='1000',OKUREAD_TEST_REQUEST_WARMUP='1',OKUREAD_TEST_REQUEST_WARMUP_CALLS='8',OKUREAD_TEST_WARMUP_SCHEDULE=','.join(['0']+['8' if hint else '0']*5),OKUREAD_TEST_WAKE_LEAD_SCHEDULE=','.join(['0']+['75' if hint else '0']*5),OKUREAD_TEST_REQUEST_GAPS=json.dumps([0]+[20]*5),OKUREAD_TEST_IDLE_SETTINGS=str(h.R/'evidence/fivefold-round1-cbe6c44b6dab4d6582d7d09ad6a8d677/idle-resident-settings.txt'))
    r=h.run(out,p,arm+'-'+str(cohort),env,6,not (mode.endswith('timing') or mode=='timing-retry'));r.update(arm=arm,cohort=cohort);runs.append(r);save(out/'results.json',result)
if __name__=='__main__':main()
