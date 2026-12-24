"""Verify tools/test_catalog.json stays in sync with CMake test registrations."""
from __future__ import annotations

import json
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
CATALOG_PATH = ROOT / "tools" / "test_catalog.json"
PROTOTYPE_CMAKE = ROOT / "cmake" / "Prototype.cmake"


def _extract_names_from_text(text: str) -> set[str]:
    names: set[str] = set()
    for match in re.finditer(r"\badd_test\s*\(\s*NAME\s+([^\s)]+)", text):
        name = match.group(1).strip('"')
        if "${" not in name:
            names.add(name)
    for match in re.finditer(r"foreach\s*\(\s*(\w+)\s+([^)]+)\)(.*?)endforeach\s*\(", text, re.S):
        var, items_raw, body = match.group(1), match.group(2), match.group(3)
        items = items_raw.split()
        for tm in re.finditer(r"\badd_test\s*\(\s*NAME\s+([^\s)]+)", body):
            tpl = tm.group(1).strip('"')
            token = f"${{{var}}}"
            if token in tpl:
                for item in items:
                    names.add(tpl.replace(token, item))
    return names


def _extract_platform_names(text: str, platform: str) -> set[str]:
    """Extract add_test names reachable on `platform` ('windows' or 'linux'),
    tracking simple if(WIN32)/if(NOT WIN32 ...)/else()/endif() blocks."""
    # Expand foreach blocks inline first so line-by-line tracking sees concrete names.
    def _expand_foreach(match: re.Match[str]) -> str:
        var, items_raw, body = match.group(1), match.group(2), match.group(3)
        token = f"${{{var}}}"
        return "\n".join(body.replace(token, item) for item in items_raw.split())

    expanded = re.sub(r"foreach\s*\(\s*(\w+)\s+([^)]+)\)(.*?)endforeach\s*\(",
                      _expand_foreach, text, flags=re.S)

    names: set[str] = set()
    # Stack entries: (active_in_branch, kind) where kind is 'win32', 'not_win32', or 'other'.
    stack: list[tuple[bool, str]] = []

    def is_active() -> bool:
        return all(flag for flag, _ in stack)

    for raw_line in expanded.splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line:
            continue
        m_if = re.match(r"^if\s*\((.*)\)\s*$", line)
        if m_if:
            cond = m_if.group(1).strip()
            if re.search(r"\bNOT\s+WIN32\b", cond):
                stack.append((platform == "linux", "not_win32"))
            elif re.search(r"\bWIN32\b", cond) or re.search(r"\bOKUREAD_ENABLE_PROTOTYPE\b", cond):
                stack.append((platform == "windows", "win32"))
            else:
                stack.append((True, "other"))
            continue
        if re.match(r"^else\s*\(\s*\)\s*$", line):
            if stack:
                flag, kind = stack.pop()
                if kind in ("win32", "not_win32"):
                    stack.append((not flag, kind))
                else:
                    stack.append((True, "other"))
            continue
        m_elseif = re.match(r"^elseif\s*\((.*)\)\s*$", line)
        if m_elseif:
            if stack:
                stack.pop()
            cond = m_elseif.group(1).strip()
            if re.search(r"\bNOT\s+WIN32\b", cond):
                stack.append((platform == "linux", "not_win32"))
            elif re.search(r"\bWIN32\b", cond):
                stack.append((platform == "windows", "win32"))
            else:
                stack.append((True, "other"))
            continue
        if re.match(r"^endif\s*\(.*\)\s*$", line):
            if stack:
                stack.pop()
            continue
        if is_active():
            m_test = re.search(r"\badd_test\s*\(\s*NAME\s+([^\s)]+)", line)
            if m_test:
                name = m_test.group(1).strip('"')
                if "${" not in name:
                    names.add(name)
    return names


def registered_test_names_for(platform: str) -> set[str]:
    files = [ROOT / "CMakeLists.txt", ROOT / "cmake" / "Core.cmake", ROOT / "cmake" / "CpuTests.cmake"]
    if platform == "windows":
        files.extend([ROOT / "cmake" / "Native.cmake", ROOT / "cmake" / "Prototype.cmake",
                      ROOT / "cmake" / "DirectML.cmake"])
    if platform == "linux":
        files.append(ROOT / "cmake" / "LinuxTensorRT.cmake")
    files.append(ROOT / "cmake" / "VulkanKernels.cmake")
    names: set[str] = set()
    for path in files:
        if path.is_file():
            names |= _extract_platform_names(path.read_text(encoding="utf-8"), platform)
    return names


class TestCatalogConsistency(unittest.TestCase):
    def test_schema_and_uniqueness(self):
        data = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
        for key in ("windows_window_free", "windows_isolated_ui_scenarios", "linux_window_free"):
            values = data[key]
            self.assertIsInstance(values, list)
            self.assertTrue(values, f"{key} must not be empty")
            for item in values:
                self.assertIsInstance(item, str)
                self.assertTrue(item.strip() == item and len(item) > 0, f"Invalid entry in {key}: {item!r}")
            self.assertEqual(len(values), len(set(values)), f"Duplicate entries in {key}")

    def test_isolated_ui_scenarios_match_prototype_cmake(self):
        data = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
        cmake_text = PROTOTYPE_CMAKE.read_text(encoding="utf-8")
        match = re.search(r"foreach\s*\(\s*scenario\s+([^)]+)\)", cmake_text)
        self.assertIsNotNone(match, "Could not find isolated-UI scenario foreach in cmake/Prototype.cmake")
        cmake_scenarios = match.group(1).split()
        self.assertEqual(cmake_scenarios, data["windows_isolated_ui_scenarios"],
                         "Isolated-UI scenario list in cmake/Prototype.cmake drifted from tools/test_catalog.json")

    def test_no_stale_or_cross_platform_allowlist_entries(self):
        data = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
        win_registered = registered_test_names_for("windows")
        linux_registered = registered_test_names_for("linux")

        stale_win = sorted(set(data["windows_window_free"]) - win_registered)
        self.assertEqual([], stale_win, f"Stale or non-Windows allowlist entries in windows_window_free: {stale_win}")

        stale_linux = sorted(set(data["linux_window_free"]) - linux_registered)
        self.assertEqual([], stale_linux, f"Stale or non-Linux allowlist entries in linux_window_free: {stale_linux}")

        stale_iso = sorted({f"native_runtime_{s}" for s in data["windows_isolated_ui_scenarios"]} - win_registered)
        self.assertEqual([], stale_iso, f"Stale isolated-UI scenarios not registered in Windows CMake: {stale_iso}")

        # Regression assertions proving platform separation is actually enforced.
        for shared in ("vulkan_leaf_hash", "vulkan_ocr_kernels", "vulkan_binary_independence"):
            self.assertIn(shared, win_registered & linux_registered)
        for linux_only in ("gpu_leaf_hash", "linux_process_transport"):
            self.assertNotIn(linux_only, win_registered, f"Linux-only test leaked into Windows set: {linux_only}")
            self.assertIn(linux_only, linux_registered, f"Linux-only test missing from Linux set: {linux_only}")
        for win_only in ("native_process_transport", "prototype_recognition_words", "directml_worker_protocol", "directml_win_capture"):
            self.assertNotIn(win_only, linux_registered, f"Windows-only test leaked into Linux set: {win_only}")
            self.assertIn(win_only, win_registered, f"Windows-only test missing from Windows set: {win_only}")


if __name__ == "__main__":
    unittest.main()
