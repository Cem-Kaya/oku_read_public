"""Actual worker admission and matching-route reads at the minimum configured cap."""
import argparse,hashlib,json,os,sys
from pathlib import Path
import graph_replay_worker as api
p=argparse.ArgumentParser();p.add_argument('--directory',required=True);p.add_argument('--image',required=True);args=p.parse_args()
if not api.ipc.private_desktop():raise SystemExit(77)
api.B=Path(args.directory);api.IMAGE=Path(args.image)
def read(worker):
 token=worker.command(1);value=worker.receive();assert value and value[0]==103 and value[1][:16]==token
 return hashlib.sha256(api.comparable_snapshot_payload(value[1])).hexdigest()
prior={key:os.environ.pop(key,None) for key in ['OKUREAD_TEST_ATLAS_OFF','OKUREAD_TEST_RECOGNIZER_OFF']}
for budget_mib in (1536,1024):
 resident=api.Worker(cache=True)
 try:
  if budget_mib!=1536:resident.command(4,(budget_mib<<8)|1)
  resident.command(6);value=resident.receive();assert value and value[0]==106
  resident.close()
  allocation=next(row for row in resident.rows if row.get('event')=='model_replay_admission')
  assert not any(row.get('event')=='graph_replay_stats' for row in resident.rows)
  assert allocation['requested_reservation_bytes']==allocation['reservation_bytes']==256*1024*1024
  assert allocation['observed_bytes']+allocation['reservation_bytes']<=budget_mib*1024*1024
  print(json.dumps(dict(event='four_engine_residency',budget_mib=budget_mib,passed=True,inference_reuse=True,preload_no_inference=True,admission=allocation)),flush=True)
 finally:resident.close()
try:
 os.environ['OKUREAD_TEST_RECOGNIZER_OFF']='1'
 control=api.Worker('disabled')
 try:expected=read(control)
 finally:control.close()
 del os.environ['OKUREAD_TEST_RECOGNIZER_OFF']
 for budget_mib in (512,640):
  worker=api.Worker()
  try:
   worker.command(4,(budget_mib<<8)|1);worker.command(6);value=worker.receive();assert value and value[0]==106
   assert not any(row.get('event')=='graph_replay_stats' for row in worker.rows)
   assert read(worker)==expected
  finally:worker.close()
  row=next(row for row in worker.rows if row.get('event')=='model_replay_admission')
  assert row['observed_bytes']<=budget_mib*1024*1024 and row['requested_reservation_bytes']==3*64*1024*1024
  assert row['reservation_bytes']==(0 if budget_mib==512 else 192*1024*1024)
  print(json.dumps(dict(event='optional_worker_budget',passed=True,budget_mib=budget_mib,engines=3,matching_read_exact=True,preload_no_inference=True,admission=row)),flush=True)
finally:
 for key,value in prior.items():
  if value is None:os.environ.pop(key,None)
  else:os.environ[key]=value
