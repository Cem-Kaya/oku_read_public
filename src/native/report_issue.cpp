// Collects the allowlisted details for Report an issue. Formatting, encoding
// and the length limit live in report_issue.hpp. Read-only: no settings,
// files, network or windows are changed, and no text is read from the screen.
#include "report_issue.hpp"
#include "overlay_view.hpp"
#include <dxgi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>
#if __has_include("okuread_version.h")
#include "okuread_version.h"
#endif

namespace okuread::native_ui
{
namespace
{
using issue_report::DisplayInfo;
using issue_report::GpuInfo;

std::uint64_t adapter_key(LUID luid) noexcept
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(luid.HighPart)) << 32) | luid.LowPart;
}
// System DLLs stay loaded: DXGI may keep driver state after the factory is released.
FARPROC system_procedure(const wchar_t *library, const char *name) noexcept
{
    HMODULE module = GetModuleHandleW(library);
    if (!module)
        module = LoadLibraryExW(library, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module ? GetProcAddress(module, name) : nullptr;
}

std::wstring app_version()
{
#ifdef OKUREAD_PRODUCT_VERSION_TEXT
    std::wstring version;
    for (const char *c = OKUREAD_PRODUCT_VERSION_TEXT; *c; ++c)
        version += static_cast<wchar_t>(static_cast<unsigned char>(*c));
    return version;
#else
    return {};
#endif
}

void windows_version(issue_report::Diagnostics &d)
{
    // RtlGetVersion reports the real version; GetVersionEx follows the manifest.
    using GetVersion = LONG(WINAPI *)(RTL_OSVERSIONINFOW *);
    if (const auto get = reinterpret_cast<GetVersion>(system_procedure(L"ntdll.dll", "RtlGetVersion")))
    {
        RTL_OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize = sizeof(info);
        if (get(&info) == 0)
        {
            d.windows_major = info.dwMajorVersion;
            d.windows_minor = info.dwMinorVersion;
            d.windows_build = info.dwBuildNumber;
        }
    }
    // Only these two values are read from this key.
    constexpr wchar_t key[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    DWORD revision{}, size = sizeof(revision);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"UBR", RRF_RT_REG_DWORD, nullptr, &revision, &size) == ERROR_SUCCESS)
        d.windows_revision = revision;
    wchar_t release[16]{};
    DWORD bytes = sizeof(release);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DisplayVersion", RRF_RT_REG_SZ, nullptr, release, &bytes) == ERROR_SUCCESS)
    {
        const std::wstring_view value(release, wcsnlen(release, std::size(release)));
        // A release name such as 24H2; anything else is left out.
        if (!value.empty() && std::all_of(value.begin(), value.end(), [](wchar_t c) {
                return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
            }))
            d.windows_release = value;
    }
    SYSTEM_INFO machine{};
    GetNativeSystemInfo(&machine);
    switch (machine.wProcessorArchitecture)
    {
    case PROCESSOR_ARCHITECTURE_AMD64:
        d.architecture = L"x64";
        break;
    case PROCESSOR_ARCHITECTURE_ARM64:
        d.architecture = L"ARM64";
        break;
    case PROCESSOR_ARCHITECTURE_INTEL:
        d.architecture = L"x86";
        break;
    default:
        d.architecture = L"other architecture";
        break;
    }
}

// Hardware adapters in DXGI order, the order the reader probes them in.
std::vector<GpuInfo> graphics_adapters()
{
    std::vector<GpuInfo> result;
    using Create = HRESULT(WINAPI *)(REFIID, void **);
    const auto create = reinterpret_cast<Create>(system_procedure(L"dxgi.dll", "CreateDXGIFactory1"));
    if (!create)
        return result;
    winrt::com_ptr<IDXGIFactory1> factory;
    if (FAILED(create(__uuidof(IDXGIFactory1), factory.put_void())))
        return result;
    for (UINT i = 0; result.size() < issue_report::maximum_gpus; ++i)
    {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, adapter.put())))
            break; // DXGI_ERROR_NOT_FOUND ends the list.
        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            continue;
        GpuInfo gpu;
        gpu.adapter = adapter_key(description.AdapterLuid);
        gpu.vendor = description.VendorId;
        gpu.name.assign(description.Description, wcsnlen(description.Description, std::size(description.Description)));
        gpu.dedicated_bytes = description.DedicatedVideoMemory;
        // The user-mode driver version; the documented route for IDXGIDevice.
        LARGE_INTEGER version{};
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version)))
        {
            const auto value = static_cast<std::uint64_t>(version.QuadPart);
            gpu.driver = std::array<std::uint16_t, 4>{static_cast<std::uint16_t>(value >> 48), static_cast<std::uint16_t>(value >> 32),
                                                      static_cast<std::uint16_t>(value >> 16), static_cast<std::uint16_t>(value)};
        }
        result.push_back(std::move(gpu));
    }
    return result;
}

struct SourcePath
{
    std::wstring device; // GDI source name, only to match monitors.
    std::uint64_t adapter{};
    std::optional<bool> hdr;
};
std::vector<SourcePath> active_sources()
{
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG status = ERROR_INSUFFICIENT_BUFFER;
    for (int attempt = 0; attempt < 4 && status == ERROR_INSUFFICIENT_BUFFER; ++attempt)
    {
        UINT32 path_count{}, mode_count{};
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS)
            return {};
        paths.resize(path_count);
        modes.resize(mode_count);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr);
        paths.resize(path_count);
    }
    if (status != ERROR_SUCCESS)
        return {};
    std::vector<SourcePath> result;
    for (const auto &path : paths)
    {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS)
            continue;
        SourcePath entry;
        entry.device.assign(source.viewGdiDeviceName, wcsnlen(source.viewGdiDeviceName, std::size(source.viewGdiDeviceName)));
        entry.adapter = adapter_key(path.sourceInfo.adapterId);
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color{};
        color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(color), path.targetInfo.adapterId, path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS)
            entry.hdr = color.advancedColorEnabled != 0;
        result.push_back(std::move(entry));
    }
    return result;
}

BOOL CALLBACK collect_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) noexcept
{
    auto &list = *reinterpret_cast<std::vector<HMONITOR> *>(data);
    try
    {
        list.push_back(monitor);
    }
    catch (...)
    {
        return FALSE;
    }
    return TRUE;
}
// Windows display scaling for the monitor; 0 when unavailable.
unsigned monitor_dpi(HMONITOR monitor) noexcept
{
    using GetDpi = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
    const auto get = reinterpret_cast<GetDpi>(system_procedure(L"shcore.dll", "GetDpiForMonitor"));
    UINT x{}, y{};
    constexpr int effective_dpi = 0; // MDT_EFFECTIVE_DPI
    return get && SUCCEEDED(get(monitor, effective_dpi, &x, &y)) ? x : 0;
}
void displays(issue_report::Diagnostics &d)
{
    std::vector<HMONITOR> handles;
    if (!EnumDisplayMonitors(nullptr, nullptr, collect_monitor, reinterpret_cast<LPARAM>(&handles)))
        handles.clear();
    if (handles.size() > issue_report::maximum_displays)
    {
        d.displays_not_collected = static_cast<unsigned>(handles.size() - issue_report::maximum_displays);
        handles.resize(issue_report::maximum_displays);
    }
    const auto sources = active_sources();
    for (const auto handle : handles)
    {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(handle, &info))
        {
            ++d.displays_not_collected;
            continue;
        }
        DisplayInfo display;
        display.x = info.rcMonitor.left;
        display.y = info.rcMonitor.top;
        display.width = static_cast<unsigned>(std::max(0L, info.rcMonitor.right - info.rcMonitor.left));
        display.height = static_cast<unsigned>(std::max(0L, info.rcMonitor.bottom - info.rcMonitor.top));
        display.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        display.dpi = monitor_dpi(handle);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsExW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode, 0))
        {
            if (mode.dmDisplayFrequency > 1) // 0 and 1 mean the hardware default.
                display.refresh_hz = mode.dmDisplayFrequency;
            if ((mode.dmFields & DM_DISPLAYORIENTATION) && mode.dmDisplayOrientation <= DMDO_270)
                display.rotation = static_cast<unsigned>(mode.dmDisplayOrientation) * 90U;
        }
        const std::wstring_view device(info.szDevice, wcsnlen(info.szDevice, std::size(info.szDevice)));
        for (const auto &source : sources)
            if (source.device == device)
            {
                if (std::find(display.source_adapters.begin(), display.source_adapters.end(), source.adapter) ==
                    display.source_adapters.end())
                    display.source_adapters.push_back(source.adapter);
                if (source.hdr)
                    display.hdr = display.hdr.value_or(false) || *source.hdr;
            }
        d.displays.push_back(std::move(display));
    }
    // Our own numbering: primary first, then top to bottom, left to right.
    std::stable_sort(d.displays.begin(), d.displays.end(), [](const DisplayInfo &a, const DisplayInfo &b) {
        if (a.primary != b.primary)
            return a.primary;
        return a.y != b.y ? a.y < b.y : a.x < b.x;
    });
}

std::uint64_t property(HWND window, const wchar_t *name) noexcept
{
    return window ? static_cast<std::uint64_t>(reinterpret_cast<UINT_PTR>(GetPropW(window, name))) : 0;
}
// The reader's numeric telemetry from the last read that reported it
// (broker.cpp). Monitors is never zero once set.
std::optional<issue_report::LastRead> last_read(HWND root, std::uint64_t request)
{
    constexpr auto stamp = L"OkuRead.Latency.WorkerMetricsGeneration";
    if (!request || property(root, stamp) != request)
        return std::nullopt;
    const auto monitors = property(root, L"OkuRead.Latency.Monitors");
    if (!monitors || monitors > issue_report::maximum_displays)
        return std::nullopt;
    issue_report::LastRead timing;
    timing.monitors = static_cast<unsigned>(monitors);
    timing.hybrid_monitors =
        static_cast<unsigned>(std::min<std::uint64_t>(property(root, L"OkuRead.Latency.HybridMonitors"), timing.monitors));
    timing.capture_failure_stage =
        static_cast<unsigned>(std::min<std::uint64_t>(property(root, L"OkuRead.Latency.CaptureFailureStage"), 255));
    timing.capture_hresult = static_cast<std::uint32_t>(property(root, L"OkuRead.Latency.CaptureHresult"));
    timing.ocr_us = property(root, L"OkuRead.Latency.OcrUs");
    timing.total_us = property(root, L"OkuRead.Latency.TotalUs");
    const auto count = property(root, L"OkuRead.Latency.OcrAdapterCount");
    if (count <= monitors)
        for (std::uint64_t i = 0; i < count; ++i)
        {
            const auto key = L"OkuRead.Latency.OcrAdapter" + std::to_wstring(i);
            const auto adapter = property(root, key.c_str());
            if (!adapter)
            {
                timing.adapters.clear();
                break;
            }
            timing.adapters.push_back(adapter);
        }
    if (property(root, stamp) != request)
        return std::nullopt;
    return timing;
}

issue_report::Diagnostics collect(const Application &app)
{
    issue_report::Diagnostics d;
    d.app_version = app_version();
    d.backend = static_cast<prototype::accelerator::Backend>(reinterpret_cast<UINT_PTR>(GetPropW(app.root, L"OkuRead.App.Accelerator")));
#ifdef OKUREAD_INSTALLED_LAYOUT
    d.installed_build = true;
#endif
    windows_version(d);
    d.gpus = graphics_adapters();
    displays(d);
    d.text_scale_percent = static_cast<unsigned>(std::lround(app.control_text_scale() * 100));
    HIGHCONTRASTW contrast{sizeof(contrast)};
    d.high_contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                      (contrast.dwFlags & HCF_HIGHCONTRASTON);
    d.settings = app.preferences;
    d.models_place = app.models_place;
    d.auto_refresh = app.auto_refresh.enabled();
    d.click_through = !app.workflow.hold_clicks();
    d.show_text = app.show_drawings;
    d.screenshots_shared = app.screenshots;
    d.paused = app.workflow.paused();
    d.overlay_open = app.workflow.overlay_open();
    d.controls_minimized = app.controls_minimized;
    d.tray_available = app.tray_available;
    d.diagnostic_mode = app.diagnostics_enabled;
    d.shortcuts_unavailable = prototype::refused_shortcuts(app.shortcut_mask);
    d.state = app.workflow.state();
    d.failure = app.workflow.failure();
    if (const auto *shown = app.workflow.snapshot())
    {
        d.text_found = true;
        d.drawing_failed = !shown->visual_available;
    }
    d.reader_lost = app.channel_failed;
    d.last_read = last_read(app.root, app.last_read_request);
    switch (app.appearance())
    {
    case native::Appearance::high_contrast:
        d.drawing = issue_report::DrawingStyle::high_contrast;
        break;
    case native::Appearance::diagnostic_outline:
        d.drawing = issue_report::DrawingStyle::outline;
        break;
    default:
        d.drawing = issue_report::DrawingStyle::source_colors;
        break;
    }
    d.raster_workers = OKUREAD_RASTER_WORKERS;
    return d;
}
} // namespace

std::wstring report_issue_url(const Application &app, bool screenshots_copied)
{
    try
    {
        return issue_report::draft_url(collect(app), screenshots_copied);
    }
    catch (...)
    {
        return {};
    }
}
} // namespace okuread::native_ui
