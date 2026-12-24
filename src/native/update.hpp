#pragma once
#include "update_policy.hpp"
#include <windows.h>
#include <mutex>
#include <thread>

namespace okuread::native_ui::updates
{
inline constexpr UINT_PTR retry_timer = 37;
inline constexpr UINT ready_message = WM_APP + 201;
inline constexpr UINT finished_message = WM_APP + 202;

// Only the UI thread consumes notifications. Messages carry no version,
// arguments, paths or authorization to install.
class Client
{
    std::mutex mutex_;
    std::optional<Version> pending_;
    std::optional<bool> installed_;
    std::jthread worker_;

public:
    void check(HWND owner) noexcept;
    std::optional<Version> take_offer();
    bool install(HWND owner, Version version) noexcept;
    std::optional<bool> take_result();
};
} // namespace okuread::native_ui::updates
