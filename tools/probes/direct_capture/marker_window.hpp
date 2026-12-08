#pragma once
#include <windows.h>
#include <cstdint>
#include <vector>
#include <atomic>
#include <future>
#include <mutex>
#include <thread>
#include <winrt/base.h>

enum class MarkerVisibility { desktop,offscreen };

// Research source fixture; construction shows a window and requires a distinct
// owner desktop reservation. No screen readback or synthetic input.
class MarkerWindow {
public:
    MarkerWindow(const RECT& desktop,unsigned generation,MarkerVisibility visibility=MarkerVisibility::desktop,std::atomic<bool>* owner_abort=nullptr);
    ~MarkerWindow();
    MarkerWindow(const MarkerWindow&) = delete;
    MarkerWindow& operator=(const MarkerWindow&) = delete;
    void pump() const noexcept {} // UI dispatch has its own thread.
    void set_generation(unsigned generation);
    void close() noexcept;
    void request_owner_close() noexcept; // Own-window command; useful to offscreen fixtures.
    [[nodiscard]] bool open() const noexcept { return window_.load()!=nullptr; }
private:
    static LRESULT CALLBACK procedure(HWND,UINT,WPARAM,LPARAM);
    void fill(unsigned generation);
    void run(RECT,unsigned,MarkerVisibility,std::promise<void>) noexcept;
    std::atomic<HWND> window_{};
    std::atomic<bool>* owner_abort_{};
    HFONT font_{};
    int width_{},height_{};
    std::vector<std::uint32_t> pixels_;
    std::mutex command_mutex_;
    bool command_faulted_{};
    std::atomic<bool> update_ok_{};
    winrt::handle updated_;
    std::jthread thread_;
};
