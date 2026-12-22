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
            'run("hyprctl getoption cursor:zoom_factor");',
            'auto factor = read_option("cursor", "zoom" "_factor");',
            'g_settings_new("org.gnome.desktop.a11y.magnifier");',
            'auto service = "org.gnome.Magnifier";',
            'call("org.kde.KWin", "/org/kde/KWin/Effect/Zoom1");',
            'gsettings get org.gnome.desktop.a11y.applications screen-magnifier-enabled',
        ]:
            with self.subTest(source=source):
                self.assertTrue(guard.violations(source))

    def test_generic_coordinates(self):
        self.assertEqual([], guard.violations('GetCursorPos(&point); auto scale = dpi / 96; MapWindowPoints(a, b, &p, 1);'))
        self.assertEqual([], guard.violations('CreateWindowInBand(0);', research=True))
        self.assertEqual([], guard.violations('wl_surface_set_buffer_scale(surface, 2); auto zoom = 1.0; UnhookWinEvent(hook);'))

    def test_readelf_dependencies(self):
        line = ' 0x0000000000000001 (NEEDED)             Shared library: [libcrypto.so.3]'
        self.assertEqual(['libcrypto.so.3'], guard.NEEDED_RE.findall(line))

    def test_shader_suffixes_scanned(self):
        self.assertIn('.comp', guard.SUFFIXES)
        self.assertIn('.glsl', guard.SUFFIXES)

if __name__ == '__main__':
    unittest.main()
