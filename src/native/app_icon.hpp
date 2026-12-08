#pragma once
#include <windows.h>
#include "resources/resource.h"

namespace okuread::native_app {
// LR_SHARED keeps these resource-backed handles valid for the process lifetime.
// Each requested size is selected from the multi-resolution application icon.
inline HICON app_icon(int width, int height) noexcept {
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(OKUREAD_APP_ICON), IMAGE_ICON, width, height, LR_SHARED));
}
inline void app_class_icons(WNDCLASSEXW& type) noexcept {
    type.hIcon = app_icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
    type.hIconSm = app_icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
}
inline void app_window_icons(HWND window) noexcept {
    const auto dpi = GetDpiForWindow(window);
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(app_icon(
        GetSystemMetricsForDpi(SM_CXICON, dpi), GetSystemMetricsForDpi(SM_CYICON, dpi))));
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app_icon(
        GetSystemMetricsForDpi(SM_CXSMICON, dpi), GetSystemMetricsForDpi(SM_CYSMICON, dpi))));
}
}
