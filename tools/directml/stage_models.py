"""Stage or verify the offline DirectML payload beside an OkuRead executable."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile


def expected_assets(arch: str = "x64") -> dict[str, tuple[int, str]]:
    manifest = json.loads(Path(__file__).with_name("payload.json").read_text(encoding="utf-8"))
    if arch == "arm64":
        manifest.update(json.loads(Path(__file__).with_name("arm64.json").read_text(encoding="utf-8")))
    elif arch != "x64":
        raise ValueError("Unsupported target architecture")
    return {name: (size, digest) for name, (size, digest) in manifest.items()}


def ordinary(path: Path, *, destination: bool = False) -> bool:
    for component in (*reversed(path.absolute().parents), path.absolute()):
        try:
            info = component.lstat()
        except FileNotFoundError:
            if destination:
                return False
            raise
        if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError(f"Redirected DirectML path: {component}")
    if not stat.S_ISREG(info.st_mode):
        raise ValueError(f"Model asset must be a regular file: {path}")
    return True


def matches(path: Path, expected: tuple[int, str]) -> bool:
    size, sha = expected
    if path.stat().st_size != size:
        return False
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest() == sha


def verify(path: Path, expected: tuple[int, str]) -> None:
    ordinary(path)
    if not matches(path, expected):
        raise ValueError(f"Model asset size or SHA-256 mismatch: {path}")


def verify_staged(output: Path, arch: str = "x64") -> dict[str, tuple[int, str]]:
    assets = expected_assets(arch)
    for relative, expected in assets.items():
        verify(output / relative, expected)
    return assets


def stage(sdk: Path, models: Path, output: Path, arch: str = "x64") -> None:
    assets = expected_assets(arch)
    inputs = {name: models / name.removeprefix("models/") if name.startswith("models/") else sdk / name
              for name in assets}
    # Reject an incomplete or tampered conversion before changing any output.
    for name, expected in assets.items():
        verify(inputs[name], expected)
        ordinary(output / name, destination=True)
    for name, expected in assets.items():
        target = output / name
        if ordinary(target, destination=True) and matches(target, expected):
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as stream:
            temporary = Path(stream.name)
        try:
            shutil.copyfile(inputs[name], temporary)
            verify(temporary, expected)
            os.replace(temporary, target)
        finally:
            temporary.unlink(missing_ok=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path)
    parser.add_argument("--models", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--verify-only", action="store_true")
    parser.add_argument("--arch", choices=("x64", "arm64"), default="x64")
    args = parser.parse_args()
    if args.verify_only:
        verify_staged(args.output, args.arch)
    elif args.sdk and args.models:
        stage(args.sdk, args.models, args.output, args.arch)
    else:
        parser.error("Provide --sdk and --models, or --verify-only.")
    print("Verified DirectML payload", args.output)


if __name__ == "__main__":
    main()
