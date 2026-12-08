"""Private fixture assets are hard-linked read-only; no original asset is modified."""
import argparse,os,shutil,subprocess as sp,sys,uuid,json
from pathlib import Path
sys.path.insert(0,str(Path(__file__).parents[1]/'tools/prototype/minimal_reading'))
import ocr_test as ipc
p=argparse.ArgumentParser();p.add_argument('--helper',required=True);a=p.parse_args()
if not ipc.private_desktop():raise SystemExit(77)
r=Path('Z:/Projects/OkuRead/local-work-data');out=r/'evidence'/('optional-accelerators-'+uuid.uuid4().hex);out.mkdir();job=ipc.Job()
try:
 for mode,absent,count in [('tiny',['models/det/tiny'],1),('small',['models/rec/small'],1),('both',['models/det/tiny','models/rec/small'],0),('budget',[],0),('budget-fit',[],1),('cancel',[],0),('wake',[],2),('wake-load',[],2),('wake-defer',[],2),('corrupt-tiny',[],1),('corrupt-small',[],1)]:
  data=out/mode;data.mkdir()
  files=list((r/'models').rglob('*'))+list((r/'engines').glob('*'))+list((r/'sdks/tensorrt-11.4.0.106/bin').glob('*.dll'))
  for src in files:
   rel=src.relative_to(r)
   if not src.is_file() or any(rel.as_posix().startswith(x+'/') for x in absent):continue
   dst=data/rel
   if (mode=='corrupt-tiny' and rel.as_posix()=='models/det/tiny/inference.onnx') or (mode=='corrupt-small' and rel.as_posix()=='models/rec/small/inference.onnx'):
    dst.parent.mkdir(parents=True,exist_ok=True);dst.write_bytes(b'corrupt optional fixture');continue
   dst.parent.mkdir(parents=True,exist_ok=True)
   try:os.link(src,dst)
   except OSError as error:
    # ERROR_TOO_MANY_LINKS: earlier private fixtures hold the file's 1023 hard links. A read-only copy is equivalent.
    if getattr(error,'winerror',None)!=1142:raise
    shutil.copyfile(src,dst);os.chmod(dst,0o444)
  (data/'sdks/cuda-12.9/bin').mkdir(parents=True)
  child=job.start([a.helper,str(data),str(count),mode],stdout=sp.PIPE,stderr=sp.PIPE);stdout,stderr=child.communicate(timeout=90)
  (data/'stdout.log').write_bytes(stdout);(data/'stderr.log').write_bytes(stderr)
  assert child.returncode==0,(mode,child.returncode)
  print(json.dumps(dict(event='optional_fallback_case',case=mode,passed=True)),flush=True)
finally:job.close()
