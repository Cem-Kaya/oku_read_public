// Build: pwsh -NoProfile -File build.ps1 (VS2022 + Windows SDK C++/WinRT).
// Run on Z: gamebar_probe.exe snapshot | capture PREFIX | session PREFIX
//           gamebar_probe.exe marker PREFIX [X Y]
// Magnifier-agnostic: per the owner's 2026-10-28 decision this probe makes no Magnification API
// calls and reads no Magnifier settings. The as-run version (which did) is archived under
// Z:\Projects\OkuRead\local-work-data\probes\gamebar\source-as-run\.
// snapshot reads foreign state and creates only own hidden band-test windows.
// capture saves PRIVATE raw BMPs on Z:; delete after analysis. session ONLY
// with explicit Win+G authorization, initially closed: opens, shows an own nonactivating 160x80 corner
// marker, inspects/captures, then closes Game Bar. marker ONLY on an authorized free desktop: own
// nonactivating corner window, ~3 sec. Never changes Magnifier, registry, affinity, foreign
// windows/processes, or settings.
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <appmodel.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <tlhelp32.h>
#include <vector>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
using BandFn = BOOL(WINAPI *)(HWND, PDWORD);
BandFn getBand;
std::set<DWORD> relevant, gamebars;
bool gameBarPackage(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;
    UINT32 size = 0;
    bool matches = false;
    if (GetPackageFullName(process, &size, nullptr) == ERROR_INSUFFICIENT_BUFFER) {
        std::vector<wchar_t> name(size);
        if (GetPackageFullName(process, &size, name.data()) == ERROR_SUCCESS)
            matches = std::wstring(name.data()).starts_with(L"Microsoft.XboxGamingOverlay_");
    }
    CloseHandle(process);
    return matches;
}
std::wstring processName(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    wchar_t b[32768];
    DWORD n = 32768;
    std::wstring s;
    if (p) {
        if (QueryFullProcessImageNameW(p, 0, b, &n))
            s = b;
        CloseHandle(p);
    }
    return std::filesystem::path(s).filename().wstring();
}
void rect(const RECT &r) {
    std::wcout << r.left << L"," << r.top << L"," << r.right << L"," << r.bottom;
}
void token(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), t = nullptr;
    if (!p) {
        std::wcout << L" process_query_error=" << GetLastError() << L"\n";
        return;
    }
    wchar_t path[32768];
    DWORD n = 32768;
    if (QueryFullProcessImageNameW(p, 0, path, &n))
        std::wcout << L" image=" << path;
    if (OpenProcessToken(p, TOKEN_QUERY, &t)) {
        DWORD z = 0, ui = 0, app = 0;
        GetTokenInformation(t, TokenUIAccess, &ui, sizeof(ui), &z);
        GetTokenInformation(t, TokenIsAppContainer, &app, sizeof(app), &z);
        GetTokenInformation(t, TokenIntegrityLevel, nullptr, 0, &z);
        std::vector<BYTE> b(z);
        if (GetTokenInformation(t, TokenIntegrityLevel, b.data(), z, &z)) {
            auto s = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(b.data())->Label.Sid;
            std::wcout << L" integrity_rid=" << *GetSidSubAuthority(s, *GetSidSubAuthorityCount(s) - 1);
        }
        std::wcout << L" UIAccess=" << ui << L" AppContainer=" << app;
        CloseHandle(t);
    } else
        std::wcout << L" token_error=" << GetLastError();
    UINT32 c = 0;
    LONG e = GetPackageFullName(p, &c, nullptr);
    if (e == ERROR_INSUFFICIENT_BUFFER) {
        std::vector<wchar_t> b(c);
        e = GetPackageFullName(p, &c, b.data());
        if (!e)
            std::wcout << L" package=" << b.data();
    } else
        std::wcout << L" package_status=" << e;
    CloseHandle(p);
    std::wcout << L"\n";
}
void processes() {
    relevant.clear();
    gamebars.clear();
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{sizeof(e)};
    if (Process32FirstW(s, &e))
        do {
            std::wstring n = e.szExeFile, l = n;
            std::transform(l.begin(), l.end(), l.begin(), towlower);
            bool gb = e.th32ProcessID != GetCurrentProcessId() &&
                      (l.find(L"gamebar") != std::wstring::npos || l == L"xboxgamebarwidgets.exe" ||
                       gameBarPackage(e.th32ProcessID));
            bool rel = gb || l == L"taskmgr.exe" || l == L"narrator.exe" ||
                       l == L"osk.exe" || l == L"startmenuexperiencehost.exe" ||
                       l == L"shellexperiencehost.exe" || l == L"applicationframehost.exe" ||
                       e.th32ProcessID == GetCurrentProcessId();
            if (rel || l == L"explorer.exe") {
                if (rel)
                    relevant.insert(e.th32ProcessID);
                std::wcout << L"PROCESS pid=" << e.th32ProcessID << L" name=" << n;
                token(e.th32ProcessID);
            }
            if (gb) {
                gamebars.insert(e.th32ProcessID);
                HANDLE m = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, e.th32ProcessID);
                if (m == INVALID_HANDLE_VALUE) {
                    std::wcout << L" MODULE_ERROR " << GetLastError() << L"\n";
                    continue;
                }
                MODULEENTRY32W me{sizeof(me)};
                std::set<std::wstring> names;
                if (Module32FirstW(m, &me))
                    do {
                        names.insert(me.szModule);
                    } while (Module32NextW(m, &me));
                std::wcout << L" MODULES pid=" << e.th32ProcessID;
                for (auto &x : names)
                    std::wcout << L" " << x;
                std::wcout << L"\n";
                CloseHandle(m);
            }
        } while (Process32NextW(s, &e));
    CloseHandle(s);
}
void window(HWND h, const wchar_t *kind) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    wchar_t c[256]{}, t[512]{};
    GetClassNameW(h, c, 256);
    GetWindowTextW(h, t, 512);
    auto st = static_cast<DWORD>(GetWindowLongPtrW(h, GWL_STYLE)),
         ex = static_cast<DWORD>(GetWindowLongPtrW(h, GWL_EXSTYLE));
    RECT r{};
    GetWindowRect(h, &r);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
    DWORD b = 0, a = 0, cl = 0;
    SetLastError(0);
    BOOL br = getBand ? getBand(h, &b) : FALSE;
    DWORD be = GetLastError();
    SetLastError(0);
    BOOL ar = GetWindowDisplayAffinity(h, &a);
    DWORD ae = GetLastError();
    HRESULT cr = DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cl, sizeof(cl));
    RECT fr{};
    HRESULT fe = DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr));
    std::wcout << kind << L" hwnd=" << h << L" pid=" << pid << L" exe=" << processName(pid) << L" class=" << c
               << L" title=" << t << L" visible=" << IsWindowVisible(h) << L" rect=";
    rect(r);
    std::wcout << L" monitor=";
    rect(mi.rcMonitor);
    std::wcout << L" owner=" << GetWindow(h, GW_OWNER) << L" parent=" << GetParent(h) << L" style=0x"
               << std::hex << st << L" ex=0x" << ex << std::dec;
    std::wcout << L" band=" << b << L" band_ok=" << br << L" band_error=" << be << L" affinity=" << a
               << L" affinity_ok=" << ar << L" affinity_error=" << ae << L" cloaked=" << cl << L" cloak_hr="
               << std::hex << cr << L" frame_hr=" << fe << std::dec << L" frame=";
    rect(fr);
    std::wcout << L"\n";
}
BOOL CALLBACK child(HWND h, LPARAM) {
    window(h, L"CHILD");
    return TRUE;
}
BOOL CALLBACK threadWindow(HWND h, LPARAM data) {
    auto &seen = *reinterpret_cast<std::set<HWND> *>(data);
    DWORD sourcePid = 0;
    GetWindowThreadProcessId(h, &sourcePid);
    if (seen.insert(h).second) {
        window(h, L"THREAD_WINDOW");
        DWORD p;
        GetWindowThreadProcessId(h, &p);
        if (gamebars.contains(p))
            EnumChildWindows(h, child, 0);
    }
    // Immersive CoreWindows may be omitted by enumeration while their IME windows remain enumerable.
    for (HWND n :
         {GetParent(h), GetWindow(h, GW_OWNER), GetAncestor(h, GA_ROOT), GetAncestor(h, GA_ROOTOWNER)}) {
        DWORD p = 0;
        GetWindowThreadProcessId(n, &p);
        if (n && n != GetDesktopWindow() && (relevant.contains(p) || gamebars.contains(sourcePid)) &&
            seen.insert(n).second) {
            window(n, L"RELATED_WINDOW");
            if (gamebars.contains(p) || gamebars.contains(sourcePid))
                EnumChildWindows(n, child, 0);
        }
    }
    return TRUE;
}
void windows() {
    std::set<HWND> seen, walked;
    for (HWND h = GetTopWindow(nullptr); h && walked.insert(h).second; h = GetWindow(h, GW_HWNDNEXT)) {
        DWORD p;
        GetWindowThreadProcessId(h, &p);
        wchar_t c[256]{};
        GetClassNameW(h, c, 256);
        bool shell = wcscmp(c, L"Shell_TrayWnd") == 0 || wcscmp(c, L"Shell_SecondaryTrayWnd") == 0 ||
                     wcscmp(c, L"Progman") == 0;
        if (relevant.contains(p) || shell) {
            seen.insert(h);
            window(h, L"WINDOW");
            if (gamebars.contains(p))
                EnumChildWindows(h, child, 0);
        }
    }
    // Cross-band/immersive windows need not appear in the ordinary desktop z-order walk.
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 t{sizeof(t)};
    if (Thread32First(s, &t))
        do {
            if (relevant.contains(t.th32OwnerProcessID))
                EnumThreadWindows(t.th32ThreadID, threadWindow, reinterpret_cast<LPARAM>(&seen));
        } while (Thread32Next(s, &t));
    CloseHandle(s);
    HWND after = nullptr;
    while ((after = FindWindowExW(nullptr, after, nullptr, nullptr)) != nullptr) {
        DWORD p;
        GetWindowThreadProcessId(after, &p);
        if (relevant.contains(p))
            threadWindow(after, reinterpret_cast<LPARAM>(&seen));
    }
}
void display() {
    UINT32 pc = 0, mc = 0;
    LONG e = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pc, &mc);
    std::vector<DISPLAYCONFIG_PATH_INFO> p(pc);
    std::vector<DISPLAYCONFIG_MODE_INFO> m(mc);
    if (!e)
        e = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pc, p.data(), &mc, m.data(), nullptr);
    std::wcout << L"DISPLAYCONFIG status=" << e << L" paths=" << pc << L"\n";
    if (!e)
        for (UINT32 i = 0; i < pc; i++) {
            auto &t = p[i].targetInfo;
            DISPLAYCONFIG_TARGET_DEVICE_NAME n{};
            n.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(n), t.adapterId, t.id};
            DisplayConfigGetDeviceInfo(&n.header);
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac{};
            ac.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(ac), t.adapterId, t.id};
            LONG ae = DisplayConfigGetDeviceInfo(&ac.header);
            std::wcout << L"DISPLAY name=" << n.monitorFriendlyDeviceName << L" refresh="
                       << t.refreshRate.Numerator << L"/" << t.refreshRate.Denominator
                       << L" advanced_color_status=" << ae << L" supported=" << ac.advancedColorSupported
                       << L" enabled=" << ac.advancedColorEnabled << L" bits=" << ac.bitsPerColorChannel;
            if (p[i].sourceInfo.modeInfoIdx < mc) {
                auto &s = m[p[i].sourceInfo.modeInfoIdx].sourceMode;
                std::wcout << L" source=" << s.width << L"x" << s.height << L" origin=" << s.position.x
                           << L"," << s.position.y;
            }
            std::wcout << L"\n";
        }
    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT ai = 0;; ai++) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND)
                break;
            DXGI_ADAPTER_DESC1 ad{};
            adapter->GetDesc1(&ad);
            for (UINT oi = 0;; oi++) {
                ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND)
                    break;
                ComPtr<IDXGIOutput6> six;
                if (FAILED(output.As(&six)))
                    continue;
                DXGI_OUTPUT_DESC1 d{};
                if (FAILED(six->GetDesc1(&d)) || !d.AttachedToDesktop)
                    continue;
                std::wcout << L"DXGI_OUTPUT adapter=" << ad.Description << L" device=" << d.DeviceName
                           << L" rect=";
                rect(d.DesktopCoordinates);
                std::wcout << L" colorspace=" << d.ColorSpace << L" bits=" << d.BitsPerColor
                           << L" min_luminance=" << d.MinLuminance << L" max_luminance=" << d.MaxLuminance
                           << L"\n";
            }
        }
    }
}
void bandCreate() {
    using F = HWND(WINAPI *)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE,
                             LPVOID, DWORD);
    auto f = reinterpret_cast<F>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "CreateWindowInBand"));
    std::wcout << L"CreateWindowInBand exported=" << (f != nullptr) << L"\n";
    if (!f)
        return;
    WNDCLASSW c{};
    c.lpfnWndProc = DefWindowProcW;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"OkuReadBandProbe";
    RegisterClassW(&c);
    HWND standard = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, c.lpszClassName,
                                    L"OkuRead ordinary topmost (hidden)", WS_POPUP, 0, 0, 16, 16, nullptr,
                                    nullptr, c.hInstance, nullptr);
    if (standard) {
        window(standard, L"OWN_TOPMOST");
        DestroyWindow(standard);
    }
    for (DWORD b : {1u, 2u, 4u, 6u, 14u, 16u}) {
        SetLastError(0);
        HWND h = f(WS_EX_NOACTIVATE, c.lpszClassName, L"OkuRead hidden band probe", WS_POPUP, 0, 0, 16, 16,
                   nullptr, nullptr, c.hInstance, nullptr, b);
        DWORD er = GetLastError();
        std::wcout << L"BAND_CREATE requested=" << b << L" hwnd=" << h << L" error=" << er << L"\n";
        if (h) {
            window(h, L"OWN_HIDDEN");
            DestroyWindow(h);
        }
    }
}
void snapshot() {
    display();
    processes();
    windows();
}
void check(HRESULT h) {
    if (FAILED(h))
        throw winrt::hresult_error(h);
}
struct Device {
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> c;
    Device() {
        D3D_FEATURE_LEVEL fl;
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                nullptr, 0, D3D11_SDK_VERSION, &d, &fl, &c));
    }
};
void bmp(const std::wstring &path, UINT w, UINT h, const BYTE *b, UINT pitch) {
    BITMAPFILEHEADER f{};
    BITMAPINFOHEADER i{};
    f.bfType = 0x4d42;
    f.bfOffBits = sizeof(f) + sizeof(i);
    f.bfSize = f.bfOffBits + w * h * 4;
    i.biSize = sizeof(i);
    i.biWidth = w;
    i.biHeight = -static_cast<LONG>(h);
    i.biPlanes = 1;
    i.biBitCount = 32;
    i.biCompression = BI_RGB;
    std::ofstream out(std::filesystem::path(path), std::ios::binary);
    out.write(reinterpret_cast<char *>(&f), sizeof(f));
    out.write(reinterpret_cast<char *>(&i), sizeof(i));
    for (UINT y = 0; y < h; y++)
        out.write(reinterpret_cast<const char *>(b + y * pitch), w * 4);
    if (!out)
        throw std::runtime_error("BMP write failed");
    std::wcout << L"CAPTURE file=" << path << L" size=" << w << L"x" << h << L"\n";
}
void texture(Device &v, ID3D11Texture2D *t, const std::wstring &path) {
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    std::wcout << L" texture_format=" << d.Format << L"\n";
    d.BindFlags = 0;
    d.MiscFlags = 0;
    d.Usage = D3D11_USAGE_STAGING;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> s;
    check(v.d->CreateTexture2D(&d, nullptr, &s));
    v.c->CopyResource(s.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m{};
    check(v.c->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m));
    bmp(path, d.Width, d.Height, static_cast<BYTE *>(m.pData), m.RowPitch);
    v.c->Unmap(s.Get(), 0);
}
HMONITOR primary() {
    POINT p{0, 0};
    return MonitorFromPoint(p, MONITOR_DEFAULTTOPRIMARY);
}
void duplication(Device &v, const std::wstring &prefix) {
    ComPtr<IDXGIDevice> dx;
    check(v.d.As(&dx));
    ComPtr<IDXGIAdapter> a;
    check(dx->GetAdapter(&a));
    ComPtr<IDXGIOutput> o;
    ComPtr<IDXGIOutput1> one;
    for (UINT n = 0; a->EnumOutputs(n, &o) != DXGI_ERROR_NOT_FOUND; n++, o.Reset()) {
        DXGI_OUTPUT_DESC d{};
        o->GetDesc(&d);
        if (d.Monitor == primary()) {
            check(o.As(&one));
            break;
        }
    }
    if (!one)
        throw std::runtime_error("Primary monitor not on default adapter");
    ComPtr<IDXGIOutputDuplication> du;
    check(one->DuplicateOutput(v.d.Get(), &du));
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> r;
    check(du->AcquireNextFrame(2500, &info, &r));
    ComPtr<ID3D11Texture2D> t;
    check(r.As(&t));
    texture(v, t.Get(), prefix + L"-dd.bmp");
    du->ReleaseFrame();
}
void wgc(Device &v, const std::wstring &prefix) {
    namespace C = winrt::Windows::Graphics::Capture;
    namespace X = winrt::Windows::Graphics::DirectX;
    auto factory = winrt::get_activation_factory<C::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    C::GraphicsCaptureItem item{nullptr};
    check(
        factory->CreateForMonitor(primary(), winrt::guid_of<C::GraphicsCaptureItem>(), winrt::put_abi(item)));
    ComPtr<IDXGIDevice> dx;
    check(v.d.As(&dx));
    winrt::com_ptr<IInspectable> inspect;
    check(CreateDirect3D11DeviceFromDXGIDevice(dx.Get(), inspect.put()));
    auto dev = inspect.as<X::Direct3D11::IDirect3DDevice>();
    auto pool = C::Direct3D11CaptureFramePool::CreateFreeThreaded(
        dev, X::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, item.Size());
    auto session = pool.CreateCaptureSession(item);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    auto tok = pool.FrameArrived([ready](auto const &, auto const &) { SetEvent(ready); });
    session.StartCapture();
    DWORD wait = WaitForSingleObject(ready, 3500);
    C::Direct3D11CaptureFrame frame{nullptr};
    if (wait == WAIT_OBJECT_0)
        frame = pool.TryGetNextFrame();
    if (frame) {
        auto access =
            frame.Surface().as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        ComPtr<ID3D11Texture2D> t;
        check(access->GetInterface(IID_PPV_ARGS(&t)));
        texture(v, t.Get(), prefix + L"-wgc.bmp");
        frame.Close();
    }
    session.Close();
    pool.FrameArrived(tok);
    pool.Close();
    CloseHandle(ready);
    if (!frame)
        throw std::runtime_error("WGC frame timeout");
}
void gdi(const std::wstring &prefix) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(primary(), &mi);
    int w = mi.rcMonitor.right - mi.rcMonitor.left, h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    HDC s = GetDC(nullptr), m = CreateCompatibleDC(s);
    BITMAPINFO i{};
    i.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    i.bmiHeader.biWidth = w;
    i.bmiHeader.biHeight = -h;
    i.bmiHeader.biPlanes = 1;
    i.bmiHeader.biBitCount = 32;
    void *p = nullptr;
    HBITMAP b = CreateDIBSection(s, &i, DIB_RGB_COLORS, &p, nullptr, 0);
    auto old = SelectObject(m, b);
    SetLastError(0);
    BOOL ok = BitBlt(m, 0, 0, w, h, s, mi.rcMonitor.left, mi.rcMonitor.top, SRCCOPY | CAPTUREBLT);
    std::wcout << L"GDI bitblt=" << ok << L" error=" << GetLastError() << L"\n";
    if (ok)
        bmp(prefix + L"-gdi.bmp", w, h, static_cast<BYTE *>(p), w * 4);
    SelectObject(m, old);
    DeleteObject(b);
    DeleteDC(m);
    ReleaseDC(nullptr, s);
}
void captures(const std::wstring &p) {
    if (!std::filesystem::path(p).is_absolute() || std::filesystem::path(p).root_name() != L"Z:")
        throw std::runtime_error("Capture prefix must be absolute on Z:");
    Device d;
    for (int n = 0; n < 3; n++)
        try {
            std::wcout << L"BACKEND " << n << L"\n";
            if (n == 0)
                duplication(d, p);
            if (n == 1)
                wgc(d, p);
            if (n == 2)
                gdi(p);
        } catch (winrt::hresult_error const &e) {
            std::wcout << L"CAPTURE_ERROR backend=" << n << L" hr=0x" << std::hex
                       << static_cast<unsigned>(e.code().value) << std::dec << L" " << e.message().c_str()
                       << L"\n";
        } catch (std::exception const &e) {
            std::cout << "CAPTURE_ERROR backend=" << n << " " << e.what() << "\n";
        }
}
LRESULT CALLBACK markerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT p;
        auto d = BeginPaint(h, &p);
        RECT r{};
        GetClientRect(h, &r);
        int mid = r.right / 2;
        RECT left = r;
        left.right = mid;
        r.left = mid;
        HBRUSH a = CreateSolidBrush(RGB(255, 0, 255)), b = CreateSolidBrush(RGB(0, 255, 0));
        FillRect(d, &left, a);
        FillRect(d, &r, b);
        DeleteObject(a);
        DeleteObject(b);
        EndPaint(h, &p);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
void marker(const std::wstring &p, int x = INT_MIN, int y = INT_MIN, int width = 160, int height = 80) {
    WNDCLASSW c{};
    c.lpfnWndProc = markerProc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"OkuReadCornerMarker";
    RegisterClassW(&c);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(primary(), &mi);
    if (x == INT_MIN)
        x = mi.rcMonitor.right - 184;
    if (y == INT_MIN)
        y = mi.rcMonitor.bottom - 104;
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, c.lpszClassName,
                             L"OkuRead synthetic marker", WS_POPUP, x, y, width, height, nullptr, nullptr,
                             c.hInstance, nullptr);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    UpdateWindow(h);
    window(h, L"OWN_MARKER");
    Sleep(250);
    try {
        captures(p);
    } catch (...) {
        DestroyWindow(h);
        throw;
    }
    DestroyWindow(h);
}
void toggle() {
    INPUT i[4]{};
    for (auto &x : i)
        x.type = INPUT_KEYBOARD;
    i[0].ki.wVk = VK_LWIN;
    i[1].ki.wVk = 'G';
    i[2].ki.wVk = 'G';
    i[2].ki.dwFlags = KEYEVENTF_KEYUP;
    i[3].ki.wVk = VK_LWIN;
    i[3].ki.dwFlags = KEYEVENTF_KEYUP;
    if (SendInput(4, i, sizeof(INPUT)) != 4)
        throw std::runtime_error("Win+G SendInput failed");
}
int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    getBand = reinterpret_cast<BandFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetWindowBand"));
    std::wcout << L"GetWindowBand exported=" << (getBand != nullptr) << L" pid=" << GetCurrentProcessId()
               << L"\n";
    try {
        std::wstring mode = argc > 1 ? argv[1] : L"snapshot";
        if (mode == L"snapshot") {
            snapshot();
            bandCreate();
        } else if (argc > 2 && mode == L"capture")
            captures(argv[2]);
        else if (argc > 2 && mode == L"marker") {
            // Only on an owner-reserved desktop. Any Magnifier condition is set by the owner by hand.
            marker(argv[2], argc > 4 ? _wtoi(argv[3]) : INT_MIN, argc > 4 ? _wtoi(argv[4]) : INT_MIN);
        } else if (argc > 2 && mode == L"session") {
            std::wcout << L"=== OPENING AUTHORIZED WIN+G ===\n";
            toggle();
            Sleep(3000);
            try {
                snapshot();
                marker(argv[2]);
            } catch (...) {
                toggle();
                throw;
            }
            std::wcout << L"=== CLOSING WIN+G ===\n";
            toggle();
            Sleep(600);
            processes();
            windows();
        } else {
            std::wcerr << L"Unknown mode or missing prefix\n";
            return 2;
        }
    } catch (winrt::hresult_error const &e) {
        std::wcerr << L"ERROR hr=" << std::hex << e.code().value << L" " << e.message().c_str() << L"\n";
        return 1;
    } catch (std::exception const &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
    return 0;
}
