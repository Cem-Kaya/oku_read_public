"""Install the pinned local CPU reference SDK for synthetic diagnostics only."""
import argparse
import hashlib
import json
import pathlib
import sys
import zipfile

sys.path.insert(0,str(pathlib.Path(__file__).resolve().parents[1]))
from setup_local import ROOT,DATA,digest,store

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream-data",type=pathlib.Path,required=True)
    args=parser.parse_args()
    pin=json.loads((ROOT/"third_party/okuflow/scripts/uct/pins.json").read_text())["ort"]
    archive=args.upstream_data/"ocr-deps"/pin["archive"]
    if digest(archive)!=pin["sha256"]:
        raise RuntimeError("CPU reference archive does not match its pin.")
    target=DATA/"sdks/onnxruntime-1.31.0";manifest={}
    with zipfile.ZipFile(archive) as package:
        for entry in package.infolist():
            if entry.is_dir():
                continue
            parts=pathlib.PurePosixPath(entry.filename).parts
            if len(parts)<2:
                continue
            path=pathlib.PurePosixPath(*parts[1:])
            if ".." in path.parts or path.is_absolute():
                raise RuntimeError("Unsafe CPU reference archive path.")
            if path.suffix.lower() in (".pdb",".exp"):
                continue
            if path.parts[0] not in ("include","lib") and not any(x in path.name.lower() for x in ("license","notice")):
                continue
            data=package.read(entry);store(target/pathlib.Path(*path.parts),data)
            manifest[str(path)]=hashlib.sha256(data).hexdigest()
    if manifest.get("lib/onnxruntime.dll")!=pin["dllSha256"]:
        raise RuntimeError("CPU reference DLL identity mismatch.")
    store(target/"provenance.json",(json.dumps({"schema":1,"pin":pin,"files":manifest},indent=2)+"\n").encode())
    print(json.dumps({"event":"synthetic_cpu_reference_sdk_prepared","files":len(manifest),"runtime_fallback_added":False}))

if __name__=="__main__":
    main()
