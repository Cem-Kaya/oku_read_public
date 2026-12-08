"""Fresh-process offline engine creation; generated tensors, no capture or text."""
import argparse, hashlib, json, os, shutil
from pathlib import Path
import subprocess, sys, uuid
sys.path.insert(0,str(Path(__file__).parents[1]/'tools/prototype/minimal_reading'))
import ocr_test as ipc

def digest(path):
    with path.open('rb') as stream:return hashlib.file_digest(stream,'sha256').hexdigest()

def main():
    p=argparse.ArgumentParser();p.add_argument('--helper',type=Path,required=True);args=p.parse_args()
    if not ipc.private_desktop():return 77
    storage=Path(r'Z:\Projects\OkuRead\local-work-data')
    data=storage/'evidence'/('deferred-engines-'+uuid.uuid4().hex);data.mkdir()
    identities=[]
    for relative in ('models/det/medium/inference.onnx','models/det/medium/inference.yml','models/rec/medium/inference.onnx','models/rec/medium/inference.yml','models/rec/medium/dictionary.bin',
                     'sdks/tensorrt-11.4.0.106/bin/nvinfer_11.dll','sdks/tensorrt-11.4.0.106/bin/nvonnxparser_11.dll','sdks/tensorrt-11.4.0.106/bin/nvinfer_builder_resource_sm89_11.dll','sdks/tensorrt-11.4.0.106/bin/nvinfer_builder_resource_ptx_11.dll'):
        source=storage/relative;target=data/relative;target.parent.mkdir(parents=True,exist_ok=True)
        try:
            os.link(source,target)
        except OSError as error:
            # Earlier fixtures can exhaust the NTFS hard links for this asset.
            if getattr(error,'winerror',None)!=1142:
                raise
            shutil.copyfile(source,target)
            os.chmod(target,0o444)
        identities.append((relative,digest(source)))
    (data/'sdks/cuda-12.9/bin').mkdir(parents=True)
    results={};job=ipc.Job()
    try:
        for mode in ('missing','missing-prefetch','build','reload','reload-prefetch'):
            child=job.start([str(args.helper),str(data),mode],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
            output,errors=child.communicate(timeout=240)
            assert child.returncode==0 and not errors
            results[mode]=[json.loads(row) for row in output.splitlines()]
        built={r['detector']:r['digest'] for r in results['build'] if r['event']=='deferred_engine'}
        loaded={r['detector']:r['digest'] for r in results['reload'] if r['event']=='deferred_engine'}
        prefetched={r['detector']:r['digest'] for r in results['reload-prefetch'] if r['event']=='deferred_engine' and r['prefetch']}
        assert len(built)==2 and built==loaded==prefetched
        plans=sorted((data/'engines').glob('*.plan'));assert len(plans)==2
        # These plans belong only to this fresh fixture. Corruption must be
        # refused without normal reading quarantining or replacing anything.
        for plan in plans:
            b=plan.read_bytes();plan.write_bytes(b[:-1]+bytes([b[-1]^1]))
        damaged={str(x):digest(x) for x in plans}
        for mode in ('damaged','damaged-prefetch'):
            child=job.start([str(args.helper),str(data),mode],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
            output,errors=child.communicate(timeout=30);assert child.returncode==0 and not errors
            assert {str(x):digest(x) for x in plans}==damaged and not (data/'engines/quarantine').exists()
        assert all(digest(storage/relative)==sha and digest(data/relative)==sha for relative,sha in identities)
        (data/'receipt.json').write_text(json.dumps(dict(passed=True,results=results,damaged_refused=True,source_assets_unchanged=True,capture_used=False,network_used=False),indent=2)+'\n')
        ipc.event('deferred_engines',passed=True,fresh_processes=8,build_reload_identical=True,prefetch_identical=True,damaged_refused=True,source_assets_unchanged=True,capture_used=False,network_used=False)
        return 0
    finally:job.close()

if __name__=='__main__':raise SystemExit(main())
