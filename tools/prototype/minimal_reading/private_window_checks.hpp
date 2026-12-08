#pragma once
// Test infrastructure only. Never classify or dismiss Windows helpers on the
// owner's input desktop. Match the target PID, exact class/title contract and
// the class's module against the system InputSwitch.dll, not just a name.
#include "isolated_desktop.hpp"
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <array>
#include <cwchar>
#include <iterator>
#include <string_view>

namespace okuread::reading_fixture
{
inline HMODULE private_input_module(DWORD pid) noexcept
{
    if (!prototype::on_isolated_test_desktop())
        return nullptr;
    std::array<wchar_t, MAX_PATH> path{};
    constexpr wchar_t suffix[] = L"\\InputSwitch.dll";
    const auto length = GetSystemDirectoryW(path.data(), static_cast<UINT>(path.size()));
    if (!length || length + std::size(suffix) > path.size())
        return nullptr;
    std::copy(std::begin(suffix), std::end(suffix), path.begin() + length);
    // The DLL may load while an inventory is taken. Windows documents
    // ERROR_BAD_LENGTH for this race; use a bounded, fail-closed retry.
    for (unsigned attempt = 0; attempt < 8; ++attempt)
    {
        const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
        if (snapshot == INVALID_HANDLE_VALUE)
        {
            if (GetLastError() != ERROR_BAD_LENGTH)
                return nullptr;
            Sleep(1);
            continue;
        }
        HMODULE result{};
        MODULEENTRY32W entry{sizeof(entry)};
        for (BOOL more = Module32FirstW(snapshot, &entry); more; more = Module32NextW(snapshot, &entry))
            if (_wcsicmp(entry.szExePath, path.data()) == 0)
            {
                result = entry.hModule;
                break;
            }
        CloseHandle(snapshot);
        return result;
    }
    return nullptr;
}
inline bool private_input_helper(HWND window, DWORD expected_pid) noexcept
{
    if (!prototype::on_isolated_test_desktop())
        return false;
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    if (pid != expected_pid)
        return false;
    wchar_t name[128]{};
    GetClassNameW(window, name, 128);
    const std::wstring_view type{name};
    const auto length = GetWindowTextLengthW(window);
    bool matches = (type == L"UAC Input Indicator" || type == L"UAC_InputIndicatorOverlayWnd") && length == 0;
    if (type == L"Shell_InputSwitchTopLevelWindow" && length < 32)
    {
        wchar_t title[32]{};
        GetWindowTextW(window, title, 32);
        matches = std::wstring_view(title) == L"Input Flyout";
    }
    if (!matches)
        return false;
    // Query after observing the window. A module snapshot taken before
    // EnumWindows can miss a DLL loaded between the two operations.
    const auto module = private_input_module(pid);
    return module && reinterpret_cast<HMODULE>(GetClassLongPtrW(window, GCLP_HMODULE)) == module;
}
} // namespace okuread::reading_fixture
