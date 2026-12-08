"""Readability-to-actual-pixels contract, including overlapping occurrences."""
from pathlib import Path
import argparse,importlib.util,json,os,subprocess,sys,uuid

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('augments',ROOT/'tools/prototype/manual_image_augmentation.py')
aug=importlib.util.module_from_spec(spec);spec.loader.exec_module(aug)

def main():
 p=argparse.ArgumentParser();p.add_argument('--build',type=Path,required=True);p.add_argument('--evidence',type=Path,required=True);a=p.parse_args()
 if not aug.ipc.private_desktop():return 77
 directory=a.evidence/('best-effort-render-'+uuid.uuid4().hex);directory.mkdir()
 attachment=Path('C:/Users/cemka/.t3/userdata/attachments')
 jobs=[
 ('64d0e0a4-2922-4869-bbbd-2b1ef0b96e71',v)for v in ('original','phase','zoom_2','tile_placement')]
 jobs += [('86eeb74e-79eb-4fd9-bf05-b05c7c180300',v)for v in ('zoom_in','zoom_2','tilt_right')]
 jobs += [('3d4ce998-3cfa-4d7f-aacf-1c9cf23911ad','zoom_in'),('c0fab0ff-fd50-49e1-9f63-bc2a2903397d','zoom_2'),
          ('c0fab0ff-fd50-49e1-9f63-bc2a2903397d','zoom_display'),('b46b5dec-3709-4caf-bbfc-bd6661a838a3','zoom_out'),
          ('383f5547-66f2-4d27-9fbe-a766b3ff2fd6','zoom_display'),('45c17530-1ca5-4152-a23a-2b1b4ea2560d','zoom_2')]
 results=[];failed=[]
 for case,(suffix,variant)in enumerate(jobs):
  family,expected=aug.ANNOTATED[suffix];image=attachment/(aug.PREFIX+suffix+'.png')
  with aug.Image.open(image)as im:w,h=im.size
  _,scale,transform=next(v for v in aug.variants(w,h)if v[0]==variant)
  env=dict(os.environ,OKUREAD_TEST_VERIFIED_CACHE='0',OKUREAD_TEST_CAPTION_SCALE=str(scale));env.pop('OKUREAD_TEST_STRICT_EXPORT',None);env.pop('OKUREAD_TEST_FILE_AUGMENT',None)
  if transform:env['OKUREAD_TEST_FILE_AUGMENT']=transform
  done=subprocess.run([str(a.build/'oku_read_image_diagnostic.exe'),'--private-render',str(image),'0','0',str(w),str(h),*expected],env=env,capture_output=True,timeout=90,creationflags=0x08000000)
  (directory/f'{case:02}-stdout.log').write_bytes(done.stdout);(directory/f'{case:02}-stderr.log').write_bytes(done.stderr)
  assert done.returncode==0 and not done.stderr,(case,done.returncode)
  rows=[json.loads(s)for s in done.stdout.decode('utf-8-sig').splitlines()if s.startswith('{')]
  for curved in (True,False):
   selected=[r for r in rows if r.get('curved_enabled')==curved]
   members = [r for r in selected if r['event'] == 'offline_reading_member']
   retained = {r['raw_index'] for r in members if not r['silent'] or r['planned_draw']}
   hidden_aliases = {r['raw_index'] for r in members if r['silent'] and not r['planned_draw']} - retained
   instances = [r for r in selected if r['event'] == 'offline_expected_instance'
                and r['readable'] and r['raw_index'] not in hidden_aliases]
   assert instances, 'The fixture did not exercise paintable or omitted target instances.'
   painted={r['raw_index']:r for r in selected if r['event']=='offline_expected_ink_style' and r['raster_bounds'][2]>=2 and r['raster_bounds'][3]>=2}
   missing=[dict(index=r['index'],raw_index=r['raw_index'])for r in instances if r['raw_index']not in painted]
   record=dict(case=case,family=family,variant=variant,curved=curved,readable_instances=len(instances),painted_instances=len(instances)-len(missing),missing=missing,
               hidden_aliases=len(hidden_aliases))
   results.append(record)
   if missing:failed.append(record)
 result=dict(passed=not failed,cases=results,failures=failed,capture_used=False,images_saved=False,recognized_text_saved=False)
 (directory/'result.json').write_text(json.dumps(result,indent=2))
 print(json.dumps(dict(event='best_effort_render',passed=result['passed'],cases=len(results),failures=len(failed),evidence=str(directory))),flush=True)
 return 0 if result['passed']else 1

if __name__=='__main__':raise SystemExit(main())
