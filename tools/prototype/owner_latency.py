"""Reserved owner timing launcher. No source-app input, saved pixels or OCR text."""
import argparse,hashlib,json,os,platform,subprocess as sp,sys,uuid
from pathlib import Path
import measure_native_latency as m
ROOT=m.ROOT

def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 ap=argparse.ArgumentParser();ap.add_argument('--build-directory',type=Path,required=True);ap.add_argument('--evidence-directory',type=Path,required=True);ap.add_argument('--warm-reads',type=int,default=10);ap.add_argument('--desktop-reserved',action='store_true');ap.add_argument('--private-generated-check',action='store_true');ap.add_argument('--through-powershell',action='store_true');a=ap.parse_args()
 build=a.build_directory.resolve();evidence=a.evidence_directory.resolve();private=a.private_generated_check or a.through_powershell
 if not build.is_relative_to((ROOT/'build').resolve()) or not evidence.is_relative_to((ROOT/'evidence').resolve()):ap.error('Use local OkuRead build/evidence directories')
 if a.through_powershell:
  if not m.ipc.private_desktop():return 77
  shell=Path(os.environ['SystemRoot'])/'System32/WindowsPowerShell/v1.0/powershell.exe'
  cmd=[str(shell),'-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',str(Path(__file__).with_name('run_owner_latency.ps1')),'-DesktopReserved','-PrivateGeneratedCheck','-N','2','-BuildDirectory',str(build),'-EvidenceDirectory',str(evidence),'-PythonExecutable',sys.executable]
  return sp.run(cmd,creationflags=sp.CREATE_NO_WINDOW).returncode
 if not a.desktop_reserved:ap.error('Requires explicit desktop reservation')
 if private!=bool(m.ipc.private_desktop()):return 77
 if a.warm_reads<2 or a.warm_reads>20 or a.warm_reads%2:ap.error('Warm reads must be even, from 2 to 20')
 if not private:m.qualification(build,evidence,True)
 run=evidence/('owner-kit-proof' if private else 'owner-session-'+uuid.uuid4().hex);run.mkdir();cases=[]
 env_base={k:v for k,v in os.environ.items() if not k.startswith('OKUREAD_')}
 for gap in [0,20]:
  for cohort,arm in enumerate([0,1,1,0] if gap==0 else [1,0,0,1]):
   hold=60 if gap==20 and cohort==3 else 0
   env=dict(env_base,OKUREAD_OWNER_LATENCY_RUN='1',OKUREAD_TEST_VERIFIED_CACHE='0',OKUREAD_TEST_PARALLEL_BOXES='1',OKUREAD_TEST_PARALLEL_RIBBONS='1',OKUREAD_TEST_TREE_BOXES=str(arm),OKUREAD_TEST_CASCADE=str(arm),OKUREAD_TEST_CASCADE_V2='1',OKUREAD_TEST_CASCADE_V3='1',OKUREAD_TEST_CASCADE_THRESHOLD='100',OKUREAD_TEST_CASCADE_DILATION='1',OKUREAD_TEST_CASCADE_HALO='64',OKUREAD_TEST_CASCADE_AREA='850',OKUREAD_TEST_CASCADE_TALL='96',OKUREAD_TEST_PIPELINE_STDERR='1')
   cmd=[sys.executable,'-B',str(Path(m.__file__)), '--build-directory',str(build),'--reads',str(a.warm_reads//2+1),'--gap-seconds',str(gap),'--reading-hold',str(hold),'--numeric-root',str(run),'--owner-kit']
   cmd+=['--private-check','--generated-capture'] if private else ['--desktop-reserved','--qualified-evidence',str(evidence)]
   print(json.dumps(dict(event='owner_latency_case',arm=arm,gap_seconds=gap,cohort=cohort,generated_capture_only=private)),flush=True)
   done=sp.run(cmd,env=env,capture_output=True,creationflags=sp.CREATE_NO_WINDOW)
   d=run/f'case-{gap}-{cohort}-{arm}';d.mkdir();(d/'stdout.log').write_bytes(done.stdout);(d/'stderr.log').write_bytes(done.stderr)
   manifests=sorted(run.glob('native-latency-*/manifest.json'),key=lambda p:p.stat().st_mtime_ns)
   manifest=manifests[-1] if manifests else None
   case=dict(arm=arm,gap_seconds=gap,cohort=cohort,exit_code=done.returncode,manifest=str(manifest) if manifest else None,command=cmd);cases.append(case)
   (run/'cases.json').write_text(json.dumps(cases,separators=(',',':')))
   print(json.dumps(dict(event='owner_latency_case_finished',arm=arm,gap_seconds=gap,exit_code=done.returncode)),flush=True)
   if done.returncode:return done.returncode
   receipt=json.loads(manifest.read_text(encoding='utf-8'));assert receipt['exit_code']==0 and receipt['capture_used']==(not private) and receipt['reads']==a.warm_reads//2+1
   rows=[json.loads(x) for x in manifest.with_name('metrics.jsonl').read_text().splitlines()]
   snapshots=[x for x in rows if x.get('event')=='native_latency_snapshot'];assert len(snapshots)==a.warm_reads//2+1 and all(x['OwnerMode']==1 for x in snapshots)
   if hold:assert any(x.get('event')=='native_latency_reading_hold_finished' and x['seconds']==60 and x['generation_unchanged'] for x in rows)
 if private:
  repo=Path(__file__).resolve().parents[2];source=[]
  for base in ['src','include','cuda']:
   source += [p for p in (repo/base).rglob('*') if p.is_file() and p.suffix in ['.cpp','.hpp','.cu','.cuh']]
  source += [p for p in (repo/'tools/prototype').rglob('*') if p.is_file() and p.suffix in ['.cpp','.hpp']]
  source += [repo/p for p in ['tools/prototype/owner_latency.py','tools/prototype/measure_native_latency.py','tools/prototype/run_owner_latency.ps1','tools/prototype/minimal_reading/ocr_test.py','tools/generate_ocr_port.py','CMakeLists.txt','cmake/Native.cmake','cmake/Prototype.cmake','CMakePresets.json']]
  gpu=sp.run(['nvidia-smi','--query-gpu=name,driver_version,memory.total','--format=csv,noheader'],capture_output=True,creationflags=sp.CREATE_NO_WINDOW)
  proof=dict(schema=1,exit_code=0,complete=True,owner_kit_qualified=True,scope='generated-capture owner-latency plumbing only',generated_capture_only=True,case_count=8,reading_hold_seconds=60,build_directory=str(build),source_directory=str(repo),private_host=str(evidence/'host.jsonl'),gpu=gpu.stdout.decode(errors='replace').splitlines(),cpu=platform.processor(),sources=[dict(path=str(p.relative_to(repo)),sha256=sha(p)) for p in sorted(set(source))],binaries=[dict(path=p.name,sha256=sha(p)) for p in build.iterdir() if p.suffix in ['.exe','.dll']])
  (run/'manifest.json').write_text(json.dumps(proof,separators=(',',':')))
 print(json.dumps(dict(event='owner_latency_finished',private_generated=private,cases=len(cases),capture_used=not private,images_saved=False,recognized_text_saved=False)),flush=True)
 return 0
if __name__=='__main__':raise SystemExit(main())
