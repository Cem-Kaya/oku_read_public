"""Audit a Linux CTest catalogue before tools/linux/build.sh runs it.

The Linux counterpart of tools/test_catalog.ps1. Reads the audited Linux
allowlist from tools/test_catalog.json. Only tests audited as console/file-only
on Linux may run in the background selection; every other fixture must be
disabled. Adding the window-free label alone is not enough.
"""
from __future__ import annotations

import json
import pathlib
import sys

CATALOG_SPEC = pathlib.Path(__file__).resolve().parents[1] / "test_catalog.json"


def load_allowed() -> set[str]:
    spec = json.loads(CATALOG_SPEC.read_text(encoding="utf-8"))
    values = spec["linux_window_free"]
    if not isinstance(values, list) or not values:
        raise SystemExit(f"Invalid linux_window_free list in {CATALOG_SPEC}")
    return set(values)


ALLOWED = load_allowed()


def audit(catalog: dict) -> list[str]:
    selected: list[str] = []
    seen: set[str] = set()
    for test in catalog.get("tests", []):
        properties = {item["name"]: item["value"] for item in test.get("properties", [])}
        labels = properties.get("LABELS", [])
        labels = [labels] if isinstance(labels, str) else labels
        disabled = bool(properties.get("DISABLED", False))
        name = test["name"]
        if "window-free" in labels:
            if name in seen or name not in ALLOWED or disabled or "window-test" in labels or "isolated-ui" in labels:
                raise SystemExit(f"Unaudited, duplicate, or conflicting window-free test on Linux: {name}")
            seen.add(name)
            selected.append(name)
        elif not disabled:
            raise SystemExit(f"Window-creating fixture is enabled without a reservation: {name}")
    if not selected:
        raise SystemExit("The catalogue has no audited window-free tests.")
    return selected


def main() -> int:
    if len(sys.argv) != 2:
        print("Usage: test_catalog.py <ctest --show-only=json-v1 output>", file=sys.stderr)
        return 2
    catalog = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
    selected = audit(catalog)
    print(json.dumps({"window_free_tests": selected}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
