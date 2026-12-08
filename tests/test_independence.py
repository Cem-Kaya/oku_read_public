import importlib.util
import pathlib
import unittest

spec = importlib.util.spec_from_file_location("guard", pathlib.Path(__file__).resolve().parents[1] / "tools/check_independence.py")
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)

class GuardTests(unittest.TestCase):
    def test_forbidden(self):
        for source in [
            '#include <magnification.h>', 'MagGetWindowTransform(hwnd, &value);',
            'LoadLibraryW(L"Magnification.dll");',
            'GetProcAddress(lib, "Mag" "GetWindowTransform");',
            'GetProcAddress(lib, "Ma" "gSetFullscreenTransform");',
            'LoadLibraryW(L"Magni" L"fication.dll");',
            'auto p = "Screen" + "Magnifier";',
            'FindWindowW(L"MagnifierWindow", nullptr);',
            'FindWindowW(L"Ma" L"gnifierWindow", nullptr);',
            'FindWindowW(nullptr, L"Magnifier");',
            'auto name = "Magni" "fier"; EnumWindows(callback, 0);',
            'auto exe = "magnify.exe";', 'double magnifier_zoom = 2;',
            'auto t = infer_zoom(pointer);',
            "char name[] = {'M','a','g','G','e','t','W','i','n','d','o','w','T','r','a','n','s','f','o','r','m'};",
            'auto p = "\\x53creenMagnifier";',
            'CreateWindowInBand(0);',
        ]:
            with self.subTest(source=source):
                self.assertTrue(guard.violations(source))

    def test_generic_coordinates(self):
        self.assertEqual([], guard.violations('GetCursorPos(&point); auto scale = dpi / 96; MapWindowPoints(a, b, &p, 1);'))
        self.assertEqual([], guard.violations('CreateWindowInBand(0);', research=True))

if __name__ == '__main__':
    unittest.main()
