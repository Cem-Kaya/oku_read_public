#include "update.hpp"
#include "process.hpp"
#include "isolated_desktop.hpp"
#include "okuread_version.h"
#include <msi.h>
#include <shlobj.h>
#include <utility>
#include <memory>

namespace okuread::native_ui::updates
{
namespace
{
using namespace okuread::native_app;
namespace fs = std::filesystem;

fs::path installer_alias()
{
    // Never search PATH or run an arbitrary winget.exe beside the app.
    // An elevated process must not launch a per-user execution alias.
    Handle token;
    TOKEN_ELEVATION elevation{};
    DWORD length{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value) ||
        !GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &length) ||
        elevation.TokenIsElevated)
        return {};
    PWSTR raw{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &raw)))
        return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> local(raw, CoTaskMemFree);
    const fs::path root(local.get());
    if (!fs::equivalent(module_directory(), root / L"Programs" / L"OkuRead"))
        return {};
    const auto alias = root / L"Microsoft" / L"WindowsApps" / L"winget.exe";
    Handle file(CreateFileW(alias.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    FILE_ATTRIBUTE_TAG_INFO tag{};
    if (!file || !GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &tag, sizeof(tag)) ||
        tag.ReparseTag != IO_REPARSE_TAG_APPEXECLINK)
        return {};

    constexpr wchar_t upgrade_code[] = L"{B59FF586-0C12-470F-9C49-3A16549DDE65}";
    const auto current = parse(OKUREAD_PRODUCT_VERSION_TEXT);
    if (!current)
        return {};
    wchar_t product[39]{};
    for (DWORD i = 0; MsiEnumRelatedProductsW(upgrade_code, 0, i, product) == ERROR_SUCCESS; ++i)
    {
        wchar_t registered[64]{};
        DWORD chars = static_cast<DWORD>(std::size(registered));
        if (MsiGetProductInfoW(product, L"VersionString", registered, &chars) == ERROR_SUCCESS &&
            registered == display(*current) && MsiQueryProductStateW(product) == INSTALLSTATE_DEFAULT)
            return alias;
    }
    return {};
}
} // namespace

void Client::check(HWND owner) noexcept
{
    try
    {
        if (worker_.joinable() || prototype::on_isolated_test_desktop())
            return;
        worker_ = std::jthread([this, owner](std::stop_token stop) {
            try
            {
                const auto alias = installer_alias();
                const auto current = parse(OKUREAD_PRODUCT_VERSION_TEXT);
                if (!current || alias.empty() || stop.stop_requested())
                    return;
                Process search(alias, L"show" + package());
                search.close_input();
                std::vector<std::byte> bytes;
                const auto end = GetTickCount64() + 30000;
                while (search.read_some(bytes, 65536))
                {
                    if (stop.stop_requested() || GetTickCount64() >= end)
                        return;
                    search.wait_output(100);
                }
                if (bytes.empty() || !search.wait(1000) || search.exit_code() != 0 || stop.stop_requested())
                    return;
                const auto newer = offer({reinterpret_cast<const char *>(bytes.data()), bytes.size()}, *current);
                if (!newer)
                    return;
                {
                    std::lock_guard lock(mutex_);
                    pending_ = newer;
                }
                PostMessageW(owner, ready_message, 0, 0);
            }
            catch (...) {} // No catalog, network or WinGet must never prevent reading.
        });
    }
    catch (...) {}
}

std::optional<Version> Client::take_offer()
{
    std::lock_guard lock(mutex_);
    return std::exchange(pending_, {});
}

bool Client::install(HWND owner, Version version) noexcept
{
    try
    {
        if (prototype::on_isolated_test_desktop())
            return false;
        worker_ = std::jthread([this, owner, version](std::stop_token stop) {
            bool success = false;
            try
            {
                const auto alias = installer_alias();
                if (!alias.empty() && !stop.stop_requested())
                {
                    // The MSI asks this instance to quit, waits for it, then relaunches it.
                    // WinGet must survive that exit. Never put the upgrade in the query job
                    // or inherit any of the reader's handles.
                    auto command = L"\"" + alias.wstring() + L"\" " + upgrade(version);
                    STARTUPINFOW startup{sizeof(startup)};
                    PROCESS_INFORMATION child{};
                    if (CreateProcessW(alias.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                       nullptr, alias.parent_path().c_str(), &startup, &child))
                    {
                        Handle process(child.hProcess), thread(child.hThread);
                        while (WaitForSingleObject(process.value, 100) == WAIT_TIMEOUT)
                            if (stop.stop_requested())
                                return;
                        DWORD code{};
                        success = GetExitCodeProcess(process.value, &code) && code == 0;
                    }
                }
            }
            catch (...) {}
            {
                std::lock_guard lock(mutex_);
                installed_ = success;
            }
            PostMessageW(owner, finished_message, 0, 0);
        });
        return true;
    }
    catch (...) { return false; }
}

std::optional<bool> Client::take_result()
{
    std::lock_guard lock(mutex_);
    return std::exchange(installed_, {});
}
} // namespace okuread::native_ui::updates
