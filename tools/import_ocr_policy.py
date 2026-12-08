"""Import the pinned token-policy function without the camera controller."""
import argparse
import hashlib
import json
import pathlib
import subprocess

PIN="c0e33a22bcdd9e711a114d3c155134b36242534d"
ROOT=pathlib.Path(__file__).resolve().parents[1]
SOURCE="src/common/ultra_clear_text.cpp"

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source",type=pathlib.Path,required=True)
    args=parser.parse_args()
    original=subprocess.check_output(["git","-C",str(args.source),"show",f"{PIN}:{SOURCE}"])
    begin=original.index(b"bool IsHighRiskToken(const QString& text)\n")
    end=original.index(b"\n// --- Scheduler",begin)
    excerpt=original[begin:end].rstrip()+b"\n"
    first=original[:begin].count(b"\n")+1
    entries={"commit":PIN,"source":SOURCE,"source_blob_sha256":hashlib.sha256(original).hexdigest(),
             "first_line":first,"lines":len(excerpt.splitlines()),"excerpt_sha256":hashlib.sha256(excerpt).hexdigest(),
             "dependencies":["QString","QChar"]}
    target=ROOT/"third_party/okuflow/excerpts";target.mkdir(exist_ok=True)
    for name,data in [("high_risk_token.cpp",excerpt),("provenance.json",(json.dumps(entries,indent=2)+"\n").encode())]:
        path=target/name
        if path.exists() and path.read_bytes()!=data:raise RuntimeError("Pristine policy excerpt changed.")
        if not path.exists():path.write_bytes(data)
    derived=(b"// Extracted from OkuFlow "+SOURCE.encode()+b" at "+PIN.encode()+b".\n"
             b"// See third_party/okuflow/excerpts/provenance.json and LICENSE.\n#pragma once\n#include <QString>\nnamespace okuread::prototype {\n"+
             excerpt.replace(b"bool IsHighRiskToken(",b"inline bool high_risk_token(",1)+b"}\n")
    (ROOT/"src/prototype/text_policy.hpp").write_bytes(derived)
    print(json.dumps(entries))

if __name__=="__main__":main()
