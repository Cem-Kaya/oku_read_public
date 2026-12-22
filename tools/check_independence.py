"""P1.8 structural guard. Source/data-flow review remains a separate gate."""
from __future__ import annotations
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
POLICY_ROOTS = ("src", "include", "cuda", "tools", "cmake", "installer")
SUFFIXES = {".cpp", ".c", ".h", ".hpp", ".cuh", ".cu", ".comp", ".glsl", ".ps1", ".sh", ".cmake", ".manifest"}
RULES = [
    ("Magnification API", re.compile(r"\bMag[A-Z][A-Za-z0-9_]*\b")),
    ("Magnification dependency", re.compile(r"magnification[.](?:dll|h|lib)", re.I)),
    ("Targeted settings/process", re.compile(r"screen[-_]?magnifier|magnify[.]exe", re.I)),
    ("Targeted window inspection", re.compile(r"magnifier(?:window|class|process|hwnd)|(?:window|process|hwnd)magnifier", re.I)),
    ("Magnifier transform inference", re.compile(r"magnifier(?:zoom|scale|transform|position)|(?:infer|estimate)(?:magnifier|zoom)", re.I)),
    # Linux desktops: Hyprland's cursor zoom (Omarchy), GNOME's magnifier
    # settings and D-Bus service, and KWin's zoom effect.
    ("Compositor zoom setting", re.compile(r"cursor:zoom|zoom[-_]?factor", re.I)),
    ("Desktop magnifier settings/D-Bus", re.compile(r"a11y[./]magnifier|gnome[./]magnifier", re.I)),
    ("Compositor zoom effect", re.compile(r"kwin\W{0,3}(?:effect\W{0,3})?zoom", re.I)),
]
SHIPPING_ONLY = re.compile(r"CreateWindowInBand(?:Ex)?|SetWindowBand|GetWindowBand")
LITERAL_RE = re.compile(r'(?:L|u8|u|U)?"((?:\\.|[^"\\])*)"')
HEX_ESCAPE_RE = re.compile(r"\\x([0-9a-fA-F]{2})")
CHAR_RE = re.compile(r"'([A-Za-z0-9_.])'")
COMPACT_RE = re.compile(r"[\s_\\]+")
ASCII_STRIP = str.maketrans("", "", " \t\r\n\v\f_\\")
TARGETED_API_RE = re.compile(r"FindWindow|EnumWindows|GetWindowText|OpenProcess|Process32|Win32_Process")
DLL_RE = re.compile(r"\b([A-Za-z0-9_.-]+[.]dll)\b", re.I)
NEEDED_RE = re.compile(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]")
# Any match of RULES requires at least one of these normalized substrings in the
# compacted text (or in folded literals / char-array spellings).
# Any match of RULES requires at least one of these needles:
# - case-sensitive "Mag" (for \bMag[A-Z]...)
# - case-insensitive "magnif", "magnify", "zoom", "windowband", "windowinband"
# Avoiding bare case-insensitive "mag" prevents false hits on ubiquitous "image".
FAST_LOWER_NEEDLES = ("magnif", "magnify", "zoom", "windowband", "windowinband")


def _compact(source: str) -> str:
    if source.isascii():
        return source.translate(ASCII_STRIP)
    return COMPACT_RE.sub("", source)


def violations(source: str, *, research: bool = False) -> list[str]:
    # Fold adjacent/assembled literals, escape spellings, identifiers and common
    # character-array spellings. This is intentionally conservative, not a C++
    # data-flow proof or a defense against a malicious compiler input.
    compact = _compact(source)
    chars = "".join(CHAR_RE.findall(source)) if "'" in source else ""
    literals = LITERAL_RE.findall(source) if '"' in source else []
    folded = "".join(literals)
    if "\\x" in folded:
        for match in set(HEX_ESCAPE_RE.findall(folded)):
            folded = folded.replace("\\x" + match, chr(int(match, 16)))
    lower_compact = compact.lower()
    if "Mag" not in compact and "Mag" not in folded and "Mag" not in chars:
        lower_folded = folded.lower()
        lower_chars = chars.lower()
        if not any(
            needle in lower_compact or needle in lower_folded or needle in lower_chars
            for needle in FAST_LOWER_NEEDLES
        ):
            return []
    else:
        lower_folded = folded.lower()
    candidates = (source, folded, chars, compact)
    found = [name for name, pattern in RULES if any(pattern.search(value) for value in candidates)]
    if "magnifier" in lower_folded and TARGETED_API_RE.search(source):
        found.append("Targeted Magnifier inspection")
    if not research and ("windowband" in lower_compact or "windowinband" in lower_compact) and SHIPPING_ONLY.search(source):
        found.append("Undocumented shipping window band")
    return found


def _scan_one(item: tuple[str, pathlib.Path]) -> list[str]:
    relative, path = item
    return [f"{relative}: {reason}"
            for reason in violations(path.read_text(encoding="utf-8-sig"), research=relative.startswith("tools/probes/"))]


def scan(root: pathlib.Path) -> list[str]:
    files: list[tuple[str, pathlib.Path]] = []
    for top in POLICY_ROOTS:
        base = root / top
        if not base.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            rel_dir = pathlib.Path(dirpath).relative_to(root).as_posix()
            dirnames.sort()
            for name in sorted(filenames):
                ext = os.path.splitext(name)[1].lower()
                if ext in SUFFIXES:
                    files.append((f"{rel_dir}/{name}", pathlib.Path(dirpath) / name))
    failures: list[str] = []
    with ThreadPoolExecutor(max_workers=min(16, max(1, len(files)))) as pool:
        for file_failures in pool.map(_scan_one, files):
            failures.extend(file_failures)
    return failures


def _dump_imports(binary: pathlib.Path, dumpbin: str, readelf: str | None = None) -> tuple[pathlib.Path, int, str]:
    # Linux: dynamic symbols plus the dynamic section's NEEDED libraries.
    command = ([readelf, "-W", "--dyn-syms", "--dynamic", str(binary)] if readelf
               else [dumpbin, "/nologo", "/imports", str(binary)])
    # NEEDED_RE matches readelf's English headings; a translated locale would
    # hide every dependency.
    result = subprocess.run(command, capture_output=True, text=True, env={**os.environ, "LC_ALL": "C"})
    return binary, result.returncode, result.stdout


def scan_binaries(paths: list[pathlib.Path], dumpbin: str, readelf: str | None = None) -> list[str]:
    # Both regular and delay imports appear in /imports. Follow every bundled
    # dependency reachable from the supplied shipping roots, once each. On
    # Linux, readelf's NEEDED entries name the libraries to follow.
    dependency_re = NEEDED_RE if readelf else DLL_RE
    seen: set[pathlib.Path] = set()
    frontier: list[pathlib.Path] = []
    for path in paths:
        resolved = path.resolve()
        if resolved not in seen:
            seen.add(resolved)
            frontier.append(resolved)
    failures: list[str] = []
    with ThreadPoolExecutor(max_workers=min(8, max(1, len(frontier)))) as pool:
        while frontier:
            results = list(pool.map(lambda b: _dump_imports(b, dumpbin, readelf), frontier))
            frontier = []
            for binary, rc, stdout in results:
                if rc:
                    failures.append(f"Cannot inspect imports: {binary}")
                    continue
                for reason in violations(stdout):
                    failures.append(f"{binary.name}: {reason}")
                for name in dependency_re.findall(stdout):
                    candidate = binary.parent / name
                    if candidate.is_file():
                        resolved = candidate.resolve()
                        if resolved not in seen:
                            seen.add(resolved)
                            frontier.append(resolved)
    return failures


def scan_binary(path: pathlib.Path, dumpbin: str, readelf: str | None = None) -> list[str]:
    return scan_binaries([path], dumpbin, readelf)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=pathlib.Path, default=ROOT)
    parser.add_argument("--binary", action="append", type=pathlib.Path, default=[])
    parser.add_argument("--dumpbin", default="dumpbin")
    parser.add_argument("--readelf", help="inspect ELF binaries (Linux) with this readelf instead of dumpbin")
    args = parser.parse_args()
    failures = scan(args.root)
    if args.binary:
        failures.extend(scan_binaries(args.binary, args.dumpbin, args.readelf))
    if failures:
        print("\n".join(failures), file=sys.stderr)
        return 1
    print("Independence structural guard passed; manual source/data-flow review is still required.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
