"""Confirm on 20 pixel-distinct pages, then combine with unchanged regression reads."""
from fivefold_round8 import *
import time
started=time.monotonic()
while not (E/'held5-final.json').exists():
 if time.monotonic()-started>900:raise RuntimeError('Novel HELD5 manifest unavailable; inspect generation/finalization logs.')
 time.sleep(2)
novel=load(E/'held5-final.json');assert novel['pixel_overlaps']==0 and novel['large_labels']>=400
assert novel['parameter_freeze_sha256']==hashlib.sha256((E/'freeze.json').read_bytes()).hexdigest(),'Operating point changed after holdout generation.'
PAGES[:]=[p for p in PAGES if p['group']!='HELD5']+novel['pages'];CONFIG.update(load(E/'freeze.json')['config'])
new=series('held5-confirmation',novel['pages'],[('control',{}),('cascade',{})]);gate('held5-confirmation','cascade')
old=load(E/'frozen-owned/results.json');old_ids={p['scene'] for p in load(E/'held5.json')['pages']};keep=[r for r in old['runs'] if r['scene'] not in old_ids];assert len(keep)==260 and len(new['runs'])==40
assert old['binary_hashes']==new['binary_hashes'],'Native build changed between regression and confirmation cohorts.'
result=dict(binary_hashes=old['binary_hashes'],config=CONFIG,source_series=['frozen-owned (non-HELD5 only)','held5-confirmation'],runs=keep+new['runs']);out=E/'frozen-final';out.mkdir();save(out/'results.json',result);d=gate('frozen-final','cascade')
# Preserve the earlier seed-family gate; the parent driver reads this admission alias.
p=E/'frozen-owned-gate-cascade/gate.json.gz';saved=p.with_name('gate-initial-seed-family.json.gz');assert not saved.exists();p.rename(saved)
alias=dict(d,admission_gate_source=str(E/'frozen-final-gate-cascade/gate.json.gz'),initial_gate_retained=str(saved));save(p.with_name('gate.json'),alias)
(E/'confirmation-complete.json').write_text(json.dumps(dict(pass_gate=d['pass_gate'],pixel_distinct_pages=20,large_labels=novel['large_labels'],fixed_parameter_sha256=novel['parameter_freeze_sha256'],regression_hosts=260,confirmation_hosts=40),separators=(',',':')))
print('FINAL CONFIRMATION',d['pass_gate'],flush=True)
