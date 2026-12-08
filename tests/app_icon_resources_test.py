"""Read PE icon resources as data only; never launch the inspected program."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import hashlib
from pathlib import Path
import struct
import re
import xml.etree.ElementTree as ET

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--icon', type=Path, required=True)
p.add_argument('binaries', nargs='+', type=Path)
a = p.parse_args()
source = a.icon.read_bytes()
assert struct.unpack_from('<HH', source) == (0, 1)
count = struct.unpack_from('<H', source, 4)[0]
frames = {}
for i in range(count):
    width, height, _, _, _, bits, length, offset = struct.unpack_from('<BBBBHHII', source, 6 + 16*i)
    size = (width or 256, height or 256)
    assert bits == 32 and size not in frames
    frames[size] = source[offset:offset+length]
assert set(frames) == {(n, n) for n in (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)}
kernel = c.WinDLL('kernel32', use_last_error=True)
kernel.LoadLibraryExW.argtypes = [w.LPCWSTR, w.HANDLE, w.DWORD]
kernel.LoadLibraryExW.restype = w.HMODULE
kernel.FindResourceW.argtypes = [w.HMODULE, c.c_void_p, c.c_void_p]
kernel.FindResourceW.restype = w.HRSRC
kernel.LoadResource.argtypes = [w.HMODULE, w.HRSRC]
kernel.LoadResource.restype = w.HGLOBAL
kernel.SizeofResource.argtypes = [w.HMODULE, w.HRSRC]
kernel.SizeofResource.restype = w.DWORD
kernel.LockResource.argtypes = [w.HGLOBAL]
kernel.LockResource.restype = c.c_void_p
kernel.FreeLibrary.argtypes = [w.HMODULE]

def resource(module, identifier, kind):
    found = kernel.FindResourceW(module, identifier, kind)
    assert found, (identifier, kind, c.get_last_error())
    data = kernel.LoadResource(module, found)
    pointer = kernel.LockResource(data)
    assert pointer
    return c.string_at(pointer, kernel.SizeofResource(module, found))

# Compare each shipping PE VERSIONINFO to the release carrier without execution.
repo = Path(__file__).resolve().parents[1]
version = re.search(r'project\(OkuRead VERSION (\d+)\.(\d+)\.(\d+)', (repo/'CMakeLists.txt').read_text(encoding='utf-8')).groups()
assert 'version="'+'.'.join(version)+'.0"' in (repo/'tools/prototype/runtime.manifest').read_text(encoding='utf-8')
package_default = re.search(r'p\.add_argument\("--version",\s*default="([^"]+)"\)', (repo/'installer/build_msi.py').read_text(encoding='utf-8')).group(1)
assert package_default == '.'.join(version), 'MSI default version differs from CMake'
fixed = struct.pack('<IIII', 0xFEEF04BD, 0x10000, (int(version[0])<<16)|int(version[1]), int(version[2])<<16)
for binary in a.binaries:
    module = kernel.LoadLibraryExW(str(binary.resolve()), None, 0x2 | 0x20)
    assert module, (binary.name, c.get_last_error())
    try:
        version_resource = resource(module, 1, 16)
        assert fixed in version_resource, binary.name
        for value in ('.'.join(version), '.'.join(version)+'.0', 'OkuRead'):
            assert (value+'\0').encode('utf-16-le') in version_resource, (binary.name,value)
        manifest = ET.fromstring(resource(module, 1, 24))
        identity = manifest.find('{urn:schemas-microsoft-com:asm.v1}assemblyIdentity')
        assert identity is not None and identity.get('version') == '.'.join(version)+'.0', binary.name
        group = resource(module, 101, 14)
        assert struct.unpack_from('<HHH', group) == (0, 1, count)
        seen = set()
        for i in range(count):
            width, height, _, _, _, bits, length, identifier = struct.unpack_from('<BBBBHHIH', group, 6 + 14*i)
            size = (width or 256, height or 256)
            data = resource(module, identifier, 3)
            assert bits == 32 and len(data) == length and data == frames[size]
            seen.add(size)
        assert seen == set(frames)
    finally:
        assert kernel.FreeLibrary(module)
    print(f'{binary.name}: version {".".join(version)}.0; {count} exact icon frames; sha256 {hashlib.sha256(source).hexdigest()}')
