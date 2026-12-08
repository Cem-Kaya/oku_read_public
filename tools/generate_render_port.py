"""Generate selected pinned geometry and color-policy ports; no camera code."""
import hashlib
import json
import pathlib
import re

ROOT=pathlib.Path(__file__).resolve().parents[1]
PIN="c0e33a22bcdd9e711a114d3c155134b36242534d"

def source(path):
    data=(ROOT/"third_party/okuflow"/path).read_bytes()
    inventories=[json.loads((ROOT/"third_party/okuflow"/name).read_text())["files"] for name in ("provenance.json","provenance-rendering.json")]
    expected=next((i[path]["sha256"] for i in inventories if path in i),None)
    if hashlib.sha256(data).hexdigest()!=expected:raise RuntimeError("Pristine rendering source changed: "+path)
    return data.decode()

def function(text,name):
    start=re.search(r"^[^\n]*\b"+name+r"\([^;]*?\)\s*\{",text,re.M).start()
    at=text.index("{",start);depth=1;end=at+1
    while depth:
        depth+=(text[end]=="{")-(text[end]=="}");end+=1
    return text[start:end]

def main():
    outputs={}
    for path,target,namespace,macro in [
        ("include/okuflow/common/uct_ribbon.hpp","include/okuread/prototype/ribbon.hpp","ribbon","RIBBON"),
        ("src/common/uct_color_policy.hpp","include/okuread/prototype/color_policy.hpp","color_policy","UCT_COLOR")]:
        text=source(path).replace("okuflow::uct::"+namespace,"okuread::prototype::"+namespace).replace("OKUFLOW_"+macro,"OKUREAD_"+macro)
        text=f"// Derived without scalar-math changes from OkuFlow {path} at {PIN}.\n// See third_party/okuflow/LICENSE and provenance inventories.\n"+text
        outputs[target]=text
    overlay=source("src/ui/ultra_clear_text_overlay.cpp")
    stable=function(source("src/common/ultra_clear_text.cpp"),"StableLineColors")
    readable=function(overlay,"ReadableColors")
    # OkuRead's approved design requires 7:1 for every replacement. Retain the
    # minimal-paper-change algorithm but remove the saturated-paper 3:1 branch.
    readable=re.sub(r"    const int paperSpread =.*?;\n", "",readable,flags=re.S)
    readable=readable.replace("sourceContrast >= 7.0 || (paperSpread >= 64 && sourceContrast >= 3.0)","sourceContrast >= 7.0")
    body="\n\n".join((function(overlay,"RelativeLuminance"),readable,stable)).replace("uct::LineColors","LineColors")
    body=re.sub(r"^(qreal|LineColors) ",r"inline \1 ",body,flags=re.M)
    outputs["src/prototype/render_colors.hpp"]=(f"// Derived from pinned OkuFlow renderer/StableLineColors at {PIN}.\n"
        "// See third_party/okuflow/LICENSE. Deliberate change: 7:1 for saturated paper too.\n#pragma once\n#include <QColor>\n#include <algorithm>\n#include <cmath>\nnamespace okuread::prototype {\nstruct LineColors { QColor foreground,background; };\n"+body+"\n}\n")
    for target,text in outputs.items():
        path=ROOT/target;path.parent.mkdir(parents=True,exist_ok=True);path.write_text(text,encoding="utf-8",newline="\n")
    print(json.dumps({"event":"pinned_rendering_ports_generated","outputs":{p:hashlib.sha256((ROOT/p).read_bytes()).hexdigest() for p in outputs}}))

if __name__=="__main__":main()
