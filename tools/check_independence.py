"""P1.8 structural guard. Source/data-flow review remains a separate gate."""
from __future__ import annotations
import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
# Historical as-run probes are research artifacts, never shipping input.
HISTORICAL = {"tools/probes/gamebar", "tools/probes/band_magnify"}
SUFFIXES = {".cpp", ".c", ".h", ".hpp", ".cuh", ".cu", ".ps1", ".cmake", ".manifest"}
RULES = [
    ("Magnification API", re.compile(r"\bMag[A-Z][A-Za-z0-9_]*\b")),
    ("Magnification dependency", re.compile(r"magnification[.](?:dll|h|lib)", re.I)),
    ("Targeted settings/process", re.compile(r"screenmagnifier|magnify[.]exe", re.I)),
    ("Targeted window inspection", re.compile(r"magnifier(?:window|class|process|hwnd)|(?:window|process|hwnd)magnifier", re.I)),
    ("Magnifier transform inference", re.compile(r"magnifier(?:zoom|scale|transform|position)|(?:infer|estimate)(?:magnifier|zoom)", re.I)),
]
SHIPPING_ONLY = re.compile(r"CreateWindowInBand(?:Ex)?|SetWindowBand|GetWindowBand")

def violations(source: str, *, research: bool = False) -> list[str]:
    # Fold adjacent/assembled literals, escape spellings, identifiers and common
    # character-array spellings. This is intentionally conservative, not a C++
    # data-flow proof or a defense against a malicious compiler input.
    literals = re.findall(r'(?:L|u8|u|U)?"((?:\\.|[^"\\])*)"', source)
    folded = "".join(literals)
    for match in set(re.findall(r"\\x([0-9a-fA-F]{2})", folded)):
        folded = folded.replace("\\x" + match, chr(int(match, 16)))
    chars = "".join(re.findall(r"'([A-Za-z0-9_.])'", source))
    compact = re.sub(r"[\s_\\]+", "", source)
    candidates = (source, folded, chars, compact)
    found = [name for name, pattern in RULES if any(pattern.search(value) for value in candidates)]
    if re.search(r"magnifier", folded, re.I) and re.search(r"FindWindow|EnumWindows|GetWindowText|OpenProcess|Process32|Win32_Process", source):
        found.append("Targeted Magnifier inspection")
    if not research and SHIPPING_ONLY.search(source):
        found.append("Undocumented shipping window band")
    return found

def scan(root: pathlib.Path) -> list[str]:
    failures = []
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in SUFFIXES:
            continue
        relative = path.relative_to(root).as_posix()
        if any(relative.startswith(prefix + "/") for prefix in HISTORICAL):
            continue
        if not relative.startswith(("src/", "include/", "cuda/", "tools/", "cmake/")):
            continue
        for reason in violations(path.read_text(encoding="utf-8-sig"), research=relative.startswith("tools/probes/")):
            failures.append(f"{relative}: {reason}")
    return failures

def scan_binary(path: pathlib.Path, dumpbin: str) -> list[str]:
    # Both regular and delay imports appear in /imports. Follow every bundled
    # dependency reachable from the supplied shipping root, once each.
    pending, seen, failures = [path.resolve()], set(), []
    while pending:
        binary = pending.pop()
        if binary in seen:
            continue
        seen.add(binary)
        result = subprocess.run([dumpbin, "/nologo", "/imports", str(binary)], capture_output=True, text=True)
        if result.returncode:
            failures.append(f"Cannot inspect imports: {binary}")
            continue
        for reason in violations(result.stdout):
            failures.append(f"{binary.name}: {reason}")
        for name in re.findall(r"\b([A-Za-z0-9_.-]+[.]dll)\b", result.stdout, re.I):
            candidate = binary.parent / name
            if candidate.is_file():
                pending.append(candidate.resolve())
    return failures

def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=pathlib.Path, default=ROOT)
    parser.add_argument("--binary", action="append", type=pathlib.Path, default=[])
    parser.add_argument("--dumpbin", default="dumpbin")
    args = parser.parse_args()
    failures = scan(args.root)
    for path in args.binary:
        failures.extend(scan_binary(path, args.dumpbin))
    if failures:
        print("\n".join(failures), file=sys.stderr)
        return 1
    print("Independence structural guard passed; manual source/data-flow review is still required.")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
