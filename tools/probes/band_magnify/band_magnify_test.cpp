// Owner-requested visual test (2026-10-28): does Windows Magnifier enlarge a window that lives in
// z-order band 16 (community name ZBID_SYSTEM_TOOLS, created with the undocumented
// user32!CreateWindowInBand) the same way it enlarges ordinary windows?
//
// Research probe only: undocumented APIs never ship (AGENTS.md, decision D5). Magnifier-agnostic:
// no Magnification API calls, no Magnifier settings reads. The owner zooms and pans by hand.
//
// Shows three large labelled boxes side by side near the centre of the primary monitor:
//   1 NORMAL      ordinary always-on-top window (band 1)
//   2 BAND 16     window created in band 16 with CreateWindowInBand
//   3 NO CAPTURE  ordinary always-on-top window with SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)
// Click any box to close all three; they also close by themselves after the timeout.
//
// Build: pwsh -NoProfile -File build.ps1   (outputs stay on Z:)
// Run:   band_magnify_test.exe [seconds]   (default 600)
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>

using CreateWindowInBandFn = HWND(WINAPI *)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND,
                                            HMENU, HINSTANCE, LPVOID, DWORD);
using GetWindowBandFn = BOOL(WINAPI *)(HWND, PDWORD);

namespace
{
struct Box
{
    const wchar_t *label;
    COLORREF ink, paper;
    wchar_t detail[96];
};
Box boxes[3] = {
    {L"1 NORMAL", RGB(255, 255, 0), RGB(0, 0, 0), L""},
    {L"2 BAND 16", RGB(255, 255, 255), RGB(0, 0, 170), L""},
    {L"3 NO CAPTURE", RGB(0, 0, 0), RGB(255, 255, 255), L""},
};

LRESULT CALLBACK BoxProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m)
    {
    case WM_PAINT: {
        const auto i = static_cast<int>(GetWindowLongPtrW(h, GWLP_USERDATA));
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        HBRUSH frame = CreateSolidBrush(boxes[i].ink);
        FillRect(dc, &r, frame);
        DeleteObject(frame);
        RECT inner{r.left + 14, r.top + 14, r.right - 14, r.bottom - 14};
        HBRUSH paper = CreateSolidBrush(boxes[i].paper);
        FillRect(dc, &inner, paper);
        DeleteObject(paper);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, boxes[i].ink);
        const int height = r.bottom - r.top;
        HFONT labelFont = CreateFontW(-(height * 42 / 100), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HFONT detailFont = CreateFontW(-(height * 12 / 100), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        RECT top{inner.left, inner.top, inner.right, inner.top + (inner.bottom - inner.top) * 68 / 100};
        RECT bottom{inner.left, top.bottom, inner.right, inner.bottom};
        auto old = SelectObject(dc, labelFont);
        DrawTextW(dc, boxes[i].label, -1, &top, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, detailFont);
        DrawTextW(dc, boxes[i].detail, -1, &bottom, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old);
        DeleteObject(labelFont);
        DeleteObject(detailFont);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        PostQuitMessage(0);
        return 0;
    case WM_TIMER:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
} // namespace

int wmain(int argc, wchar_t **argv)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const UINT seconds = argc > 1 ? static_cast<UINT>(std::max(10, _wtoi(argv[1]))) : 600u;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    auto createInBand =
        reinterpret_cast<CreateWindowInBandFn>(GetProcAddress(user32, "CreateWindowInBand"));
    auto getBand = reinterpret_cast<GetWindowBandFn>(GetProcAddress(user32, "GetWindowBand"));

    WNDCLASSW c{};
    c.lpfnWndProc = BoxProc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.hCursor = LoadCursorW(nullptr, IDC_HAND);
    c.lpszClassName = L"OkuReadBandMagnifyTest";
    RegisterClassW(&c);

    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
    const int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    const int gap = std::max(40, mw / 60);
    const int bw = std::min(1100, (mw - 4 * gap) / 3), bh = std::min(420, mh / 3);
    const int x0 = mi.rcMonitor.left + (mw - (3 * bw + 2 * gap)) / 2;
    const int y0 = mi.rcMonitor.top + (mh - bh) / 2;
    const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

    HWND windows[3]{};
    for (int i = 0; i < 3; ++i)
    {
        const int x = x0 + i * (bw + gap);
        if (i == 1)
        {
            SetLastError(0);
            windows[i] = createInBand ? createInBand(ex, c.lpszClassName, L"OkuRead band test 2", WS_POPUP, x,
                                                     y0, bw, bh, nullptr, nullptr, c.hInstance, nullptr, 16)
                                      : nullptr;
            const DWORD error = GetLastError();
            if (!windows[i])
            {
                std::wprintf(L"BOX 2: CreateWindowInBand(16) failed, error=%lu; showing a normal window instead\n",
                             error);
                boxes[i].label = L"2 BAND 16 REFUSED";
            }
        }
        if (!windows[i])
            windows[i] = CreateWindowExW(ex, c.lpszClassName, L"OkuRead band test", WS_POPUP, x, y0, bw, bh,
                                         nullptr, nullptr, c.hInstance, nullptr);
        if (!windows[i])
        {
            std::wprintf(L"BOX %d: window creation failed, error=%lu\n", i + 1, GetLastError());
            return 1;
        }
        SetWindowLongPtrW(windows[i], GWLP_USERDATA, i);
        if (i == 2)
        {
            const BOOL ok = SetWindowDisplayAffinity(windows[i], WDA_EXCLUDEFROMCAPTURE);
            DWORD affinity = 0;
            GetWindowDisplayAffinity(windows[i], &affinity);
            std::wprintf(L"BOX 3: SetWindowDisplayAffinity ok=%d affinity=0x%lx\n", ok, affinity);
        }
        DWORD band = 0;
        const BOOL banded = getBand && getBand(windows[i], &band);
        std::swprintf(boxes[i].detail, 96, L"measured band %lu", banded ? band : 0ul);
        std::wprintf(L"BOX %d: hwnd=%p band=%lu rect=%d,%d %dx%d\n", i + 1, static_cast<void *>(windows[i]),
                     banded ? band : 0ul, x, y0, bw, bh);
        ShowWindow(windows[i], SW_SHOWNOACTIVATE);
        UpdateWindow(windows[i]);
    }
    std::fflush(stdout);
    SetTimer(windows[0], 1, seconds * 1000, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    for (HWND h : windows)
        if (h)
            DestroyWindow(h);
    std::wprintf(L"Closed.\n");
    return 0;
}
