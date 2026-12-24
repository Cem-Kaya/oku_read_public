#pragma once
// Report an issue (decision 0027): a public GitHub issue draft with a fixed
// template and an allowlisted technical summary. Everything below this
// declaration is window-free formatting; report_issue.cpp collects the values.
// OkuRead only builds the link. The person edits the draft and decides whether
// to submit it; nothing here opens, sends or submits anything.
//
// Allowlist: version, Windows version and build, GPU model names, dedicated
// memory and driver versions, display sizes, aspect ratios, rotation, Windows
// display scaling and refresh rates, Windows text size and contrast, OkuRead
// settings, fixed status and failure categories and numeric read timing.
// There is no field for recognized text, window titles, logs, file paths,
// account names or hardware identifiers. Adapter LUIDs match displays and
// worker selections to GPU models locally. The person fills in zoom by hand.
#include "native_workflow.hpp"
#include "accelerator.hpp"
#include "ui_settings.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::native_ui
{
struct Application;

// Collects the allowlisted details and returns the draft link, or an empty
// string when it cannot be formed. screenshots_copied: the comparison image is
// on the clipboard, so the draft explains how to paste it. Opens nothing.
[[nodiscard]] std::wstring report_issue_url(const Application &app, bool screenshots_copied);

namespace issue_report
{
inline constexpr std::wstring_view new_issue_url = L"https://github.com/Cem-Kaya/oku_read_public/issues/new";
// GitHub refuses much longer request lines. Whole display and GPU lines are
// left out to fit; a value is never cut short.
inline constexpr std::size_t maximum_url_length = 8000;
inline constexpr std::size_t maximum_gpus = 16, maximum_displays = 32;
inline constexpr std::uint32_t nvidia_vendor = 0x10de;

struct GpuInfo
{
    std::uint64_t adapter{}; // LUID: matches displays to GPUs; never written.
    std::uint32_t vendor{};  // PCI vendor.
    std::wstring name;       // Model name reported by the driver.
    std::uint64_t dedicated_bytes{};
    std::optional<std::array<std::uint16_t, 4>> driver;
};
struct DisplayInfo
{
    long x{}, y{};               // Desktop pixels, for the layout of several displays.
    unsigned width{}, height{};  // Desktop pixels.
    unsigned dpi{};              // Windows effective DPI; 0 when unknown.
    unsigned refresh_hz{};       // 0 when unknown.
    std::optional<unsigned> rotation; // Degrees.
    std::optional<bool> hdr;     // Windows advanced colour.
    bool primary{};
    std::vector<std::uint64_t> source_adapters; // LUIDs of the GPUs that show it; empty when unknown.
};
// Numeric telemetry the reader already reports for the last read.
struct LastRead
{
    unsigned monitors{}, hybrid_monitors{}, capture_failure_stage{};
    std::uint32_t capture_hresult{};
    std::uint64_t ocr_us{}, total_us{};
    std::vector<std::uint64_t> adapters;
};
enum class DrawingStyle : std::uint8_t
{
    source_colors,
    high_contrast,
    outline
};
struct Diagnostics
{
    std::wstring app_version;
    bool installed_build{};
    prototype::accelerator::Backend backend{};
    unsigned windows_major{}, windows_minor{}, windows_build{}, windows_revision{};
    std::wstring windows_release; // For example 24H2.
    std::wstring architecture;
    std::vector<GpuInfo> gpus;
    std::vector<DisplayInfo> displays;
    unsigned displays_not_collected{};
    unsigned text_scale_percent{};
    bool high_contrast{};
    prototype::UiSettings settings;
    unsigned models_place{}; // 0 unloaded, 1 RAM, 2 GPU.
    bool auto_refresh{}, click_through{true}, show_text{true}, screenshots_shared{}, paused{}, overlay_open{},
        controls_minimized{}, tray_available{true}, diagnostic_mode{};
    unsigned shortcuts_unavailable{};
    prototype::WorkflowState state{prototype::WorkflowState::closed};
    std::optional<prototype::WorkflowFailure> failure;
    bool text_found{}, drawing_failed{}, reader_lost{};
    std::optional<LastRead> last_read;
    DrawingStyle drawing{DrawingStyle::source_colors};
    unsigned raster_workers{};
};

// Characters that change how text is shown without being visible: controls,
// bidirectional overrides, zero-width and tag characters.
[[nodiscard]] constexpr bool hidden_character(char32_t c) noexcept
{
    return c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0xAD || c == 0x061C || (c >= 0x200B && c <= 0x200F) ||
           (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF ||
           (c >= 0xFFF9 && c <= 0xFFFB) || (c >= 0xE0000 && c <= 0xE007F);
}
[[nodiscard]] constexpr bool space_character(char32_t c) noexcept
{
    return c == U' ' || c == U'\t' || c == U'\n' || c == U'\r' || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000;
}
// Reads one code point. An unpaired surrogate yields U+FFFD.
[[nodiscard]] inline char32_t next_code_point(std::wstring_view text, std::size_t &i) noexcept
{
    const char32_t c = text[i++];
    if (c >= 0xD800 && c <= 0xDBFF && i < text.size() && text[i] >= 0xDC00 && text[i] <= 0xDFFF)
        return 0x10000 + ((c - 0xD800) << 10) + (static_cast<char32_t>(text[i++]) - 0xDC00);
    return c >= 0xD800 && c <= 0xDFFF ? char32_t{0xFFFD} : c;
}
inline void append_code_point(std::wstring &out, char32_t c)
{
    if (c < 0x10000)
        out += static_cast<wchar_t>(c);
    else
    {
        out += static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10));
        out += static_cast<wchar_t>(0xDC00 + ((c - 0x10000) & 0x3FF));
    }
}
// A driver or registry string on one line, safe inside the ```text block:
// no hidden characters, no backticks, single spaces. Nothing is cut short.
[[nodiscard]] inline std::wstring clean_value(std::wstring_view text)
{
    std::wstring out;
    bool space = false;
    for (std::size_t i = 0; i < text.size();)
    {
        const auto c = next_code_point(text, i);
        if (space_character(c))
        {
            space = !out.empty();
            continue;
        }
        if (hidden_character(c) || c == 0xFFFD)
            continue;
        if (space)
            out += L' ';
        space = false;
        append_code_point(out, c == U'`' ? U'\'' : c);
    }
    return out.empty() ? std::wstring(L"unknown") : out;
}
// RFC 3986 percent-encoding of UTF-8; only unreserved characters stay literal.
[[nodiscard]] inline std::wstring percent_encode(std::wstring_view text)
{
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring out;
    out.reserve(text.size() * 3);
    const auto byte = [&](char32_t value) {
        out += L'%';
        out += hex[(value >> 4) & 0xF];
        out += hex[value & 0xF];
    };
    for (std::size_t i = 0; i < text.size();)
    {
        const auto c = next_code_point(text, i);
        if ((c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z') || (c >= U'0' && c <= U'9') || c == U'-' ||
            c == U'.' || c == U'_' || c == U'~')
            out += static_cast<wchar_t>(c);
        else if (c < 0x80)
            byte(c);
        else if (c < 0x800)
        {
            byte(0xC0 | (c >> 6));
            byte(0x80 | (c & 0x3F));
        }
        else if (c < 0x10000)
        {
            byte(0xE0 | (c >> 12));
            byte(0x80 | ((c >> 6) & 0x3F));
            byte(0x80 | (c & 0x3F));
        }
        else
        {
            byte(0xF0 | (c >> 18));
            byte(0x80 | ((c >> 12) & 0x3F));
            byte(0x80 | ((c >> 6) & 0x3F));
            byte(0x80 | (c & 0x3F));
        }
    }
    return out;
}

[[nodiscard]] inline std::wstring number(std::uint64_t value) { return std::to_wstring(value); }
// value / 100 with two decimals.
[[nodiscard]] inline std::wstring hundredths(std::uint64_t value)
{
    const auto part = value % 100;
    return number(value / 100) + (part < 10 ? L".0" : L".") + number(part);
}
// Reduced exact ratio and its decimal form: "16:9 (1.78:1)", "9:16 (0.56:1)".
[[nodiscard]] inline std::wstring aspect_ratio(unsigned width, unsigned height)
{
    if (!width || !height)
        return L"ratio unknown";
    const auto divisor = std::gcd(width, height);
    const auto ratio = (static_cast<std::uint64_t>(width) * 100 + height / 2) / height;
    return number(width / divisor) + L":" + number(height / divisor) + L" (" + hundredths(ratio) + L":1)";
}
[[nodiscard]] inline std::wstring memory_size(std::uint64_t bytes)
{
    constexpr std::uint64_t mib = 1024ULL * 1024, gib = mib * 1024;
    if (bytes >= gib)
    {
        const auto tenths = (bytes * 10 + gib / 2) / gib;
        return number(tenths / 10) + (tenths % 10 ? L"." + number(tenths % 10) : L"") + L" GB";
    }
    return number((bytes + mib / 2) / mib) + L" MB";
}
// Windows driver version; NVIDIA's own number is its last five digits.
[[nodiscard]] inline std::wstring driver_version(const GpuInfo &gpu)
{
    if (!gpu.driver)
        return L"driver unknown";
    const auto &v = *gpu.driver;
    auto text = L"driver " + number(v[0]) + L"." + number(v[1]) + L"." + number(v[2]) + L"." + number(v[3]);
    if (gpu.vendor == nvidia_vendor && v[3] < 10000)
        text += L" (NVIDIA " + hundredths((v[2] % 10) * 10000ULL + v[3]) + L")";
    return text;
}
[[nodiscard]] inline std::wstring hresult_text(std::uint32_t value)
{
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring text = L"0x";
    for (int shift = 28; shift >= 0; shift -= 4)
        text += hex[(value >> shift) & 0xF];
    return text;
}

// LUIDs are local join keys only. A hybrid machine may have several discrete
// GPUs. Match the worker's actual selection and never infer it from vendor or order.
[[nodiscard]] inline std::wstring reader_gpus(const Diagnostics &d)
{
    if (!d.last_read || d.last_read->adapters.empty())
        return L"unknown";
    std::wstring result;
    for (const auto id : d.last_read->adapters)
    {
        if (!result.empty())
            result += L", ";
        const auto match = std::find_if(d.gpus.begin(), d.gpus.end(), [id](const auto &gpu) {
            return id && gpu.adapter == id;
        });
        if (match == d.gpus.end())
            result += L"unknown";
        else
            result += L"GPU " + number(static_cast<std::size_t>(match - d.gpus.begin()) + 1) +
                      L" (" + clean_value(match->name) + L")";
    }
    return result;
}

[[nodiscard]] inline std::wstring_view state_name(prototype::WorkflowState state) noexcept
{
    using prototype::WorkflowState;
    switch (state)
    {
    case WorkflowState::closed:
        return L"overlay closed";
    case WorkflowState::busy:
        return L"reading";
    case WorkflowState::ready:
        return L"text shown";
    case WorkflowState::empty:
        return L"no text found";
    case WorkflowState::error:
        return L"error";
    case WorkflowState::paused:
        return L"paused";
    case WorkflowState::quitting:
        return L"quitting";
    }
    return L"unknown";
}
// Stable category names, in WorkflowFailure order.
inline constexpr std::array<std::wstring_view, prototype::workflow_failure_count> failure_codes{
    L"ocr_worker", L"invalid_result", L"capture_exclusion", L"incomplete_capture", L"nvidia_gpu",
    L"monitor_gpu", L"gpu_memory", L"display_changed", L"timed_out", L"setup",
    L"setup_cancelled", L"files", L"gpu_fault", L"reader_lost", L"hybrid_capture"};
static_assert(static_cast<unsigned>(prototype::WorkflowFailure::hybrid_capture) + 1 == failure_codes.size());
// One-based WorkerTiming capture stages, capture_item to capture_close.
inline constexpr std::array<std::wstring_view, 6> capture_stages{L"item", L"pool", L"session", L"first frame", L"copy",
                                                                 L"close"};

template <std::size_t N>
[[nodiscard]] std::wstring choice_label(const std::array<prototype::UiChoice, N> &choices, std::int64_t milliseconds)
{
    for (const auto &choice : choices)
        if (choice.milliseconds == milliseconds)
            return choice.label;
    return number(static_cast<std::uint64_t>(std::max<std::int64_t>(milliseconds, 0))) + L" ms";
}
[[nodiscard]] inline std::wstring_view on_off(bool value) noexcept { return value ? L"on" : L"off"; }
[[nodiscard]] inline std::wstring_view yes_no(bool value) noexcept { return value ? L"yes" : L"no"; }

[[nodiscard]] inline std::wstring windows_line(const Diagnostics &d)
{
    std::wstring text = L"Windows ";
    if (!d.windows_major)
        return text + L"version unknown, " + clean_value(d.architecture);
    if (d.windows_major == 10 && d.windows_minor == 0)
        text += d.windows_build >= 22000 ? L"11" : L"10";
    else
        text += number(d.windows_major) + L"." + number(d.windows_minor);
    if (!d.windows_release.empty())
        text += L" " + clean_value(d.windows_release);
    text += L", build " + number(d.windows_build);
    if (d.windows_revision)
        text += L"." + number(d.windows_revision);
    return text + L", " + clean_value(d.architecture);
}
[[nodiscard]] inline std::wstring gpu_line(const Diagnostics &d, std::size_t index)
{
    const auto &gpu = d.gpus[index];
    return L"GPU " + number(index + 1) + L": " + clean_value(gpu.name) + L", " + memory_size(gpu.dedicated_bytes) +
           L" dedicated, " + driver_version(gpu);
}
[[nodiscard]] inline std::wstring display_line(const Diagnostics &d, std::size_t index)
{
    const auto &display = d.displays[index];
    std::wstring text = L"Display " + number(index + 1) + (display.primary ? L", primary: " : L": ");
    text += number(display.width) + L"x" + number(display.height) + L", " + aspect_ratio(display.width, display.height);
    text += display.width == display.height ? L", square" : display.width > display.height ? L", landscape" : L", portrait";
    if (display.rotation && *display.rotation)
        text += L", rotated " + number(*display.rotation);
    text += display.dpi ? L", scale " + number((display.dpi * 100ULL + 48) / 96) + L"%" : std::wstring(L", scale unknown");
    text += display.refresh_hz ? L", " + number(display.refresh_hz) + L" Hz" : std::wstring(L", refresh unknown");
    text += display.hdr ? std::wstring(L", HDR ") + std::wstring(on_off(*display.hdr)) : std::wstring(L", HDR unknown");
    text += L", at " + std::to_wstring(display.x) + L"," + std::to_wstring(display.y);
    // Every GPU that shows the display: more than one only for a clone group.
    std::wstring shown;
    for (const auto adapter : display.source_adapters)
        for (std::size_t g = 0; g < d.gpus.size(); ++g)
            if (d.gpus[g].adapter == adapter)
                shown += (shown.empty() ? L"" : L" and ") + (L"GPU " + number(g + 1));
    text += L"; shown by " + (shown.empty() ? std::wstring(L"unknown GPU") : shown);
    return text;
}
[[nodiscard]] inline std::wstring status_lines(const Diagnostics &d)
{
    std::wstring text = L"Status: " + std::wstring(state_name(d.state));
    if (d.failure)
    {
        const auto index = static_cast<std::size_t>(*d.failure);
        text += L"; last problem: " + clean_value(prototype::failure_brief(*d.failure)) + L" (" +
                std::wstring(index < failure_codes.size() ? failure_codes[index] : L"unknown") + L")";
    }
    if (d.text_found)
        text += L"; text kept";
    if (d.drawing_failed)
        text += L"; drawing on screen failed";
    if (d.reader_lost)
        text += L"; link to the reader lost";
    text += L"\n";
    if (d.last_read)
    {
        const auto &timing = *d.last_read;
        text += L"Last read with timing: " + number(timing.monitors) + L" monitors, " + number(timing.hybrid_monitors) +
                L" read across GPUs, OCR " + number((timing.ocr_us + 500) / 1000) + L" ms";
        if (timing.total_us)
            text += L", total " + number((timing.total_us + 500) / 1000) + L" ms";
        if (timing.capture_failure_stage)
        {
            const auto stage = timing.capture_failure_stage - 1;
            text += L"; capture failed at " +
                    std::wstring(stage < capture_stages.size() ? capture_stages[stage] : L"unknown stage") + L", " +
                    hresult_text(timing.capture_hresult);
        }
        text += L"\n";
    }
    return text;
}
[[nodiscard]] inline std::wstring settings_lines(const Diagnostics &d)
{
    const auto &s = d.settings;
    constexpr std::array<std::wstring_view, 3> places{L"not loaded", L"RAM", L"GPU"};
    std::wstring text = L"OCR models: extra models ";
    text += s.extra_models ? L"on (Tiny detector and Small recognizer if installed, otherwise Medium)"
                           : L"off (Medium detector and recognizer)";
    text += L"\nModels now in " + std::wstring(d.models_place < places.size() ? places[d.models_place] : L"unknown") +
            L"; unused models leave the GPU after " + choice_label(prototype::gpu_choices, s.gpu_ms) +
            L" and RAM after " + choice_label(prototype::memory_choices, s.memory_ms) + L"\n";
    const auto appearance = static_cast<std::size_t>(s.appearance);
    text += L"Windows text size " + (d.text_scale_percent ? number(d.text_scale_percent) + L"%" : std::wstring(L"unknown")) +
            L"; high contrast " + std::wstring(on_off(d.high_contrast)) + L"\n";
    text += L"Settings: appearance " +
            std::wstring(appearance < prototype::appearance_labels.size() ? prototype::appearance_labels[appearance] : L"unknown") +
            L"; show text " + std::wstring(on_off(d.show_text)) + L"; click through " + std::wstring(on_off(d.click_through)) +
            L"; auto refresh " + std::wstring(on_off(d.auto_refresh)) + L", every " +
            choice_label(prototype::interval_choices, s.interval_ms) + L"; cover original letters " +
            std::wstring(on_off(s.cover_letters)) + L"; hide idle controls " + std::wstring(on_off(s.auto_hide_controls)) +
            L"; screenshots include OkuRead text " + std::wstring(on_off(d.screenshots_shared)) + L"; shortcuts " +
            (s.shortcuts == prototype::default_shortcuts ? L"default" : L"changed") + L", " +
            (d.shortcuts_unavailable ? number(d.shortcuts_unavailable) + L" unavailable" : std::wstring(L"all available")) + L"\n";
    text += L"Overlay open " + std::wstring(yes_no(d.overlay_open)) + L"; paused " + std::wstring(yes_no(d.paused)) +
            L"; controls minimized " + std::wstring(yes_no(d.controls_minimized)) + L"; tray icon " +
            std::wstring(yes_no(d.tray_available)) + (d.diagnostic_mode ? L"; diagnostic mode on" : L"") + L"\n";
    constexpr std::array<std::wstring_view, 3> styles{L"source colours", L"high contrast", L"outline"};
    const auto style = static_cast<std::size_t>(d.drawing);
    text += L"Drawing: Win32 layered windows, CPU raster, " + number(d.raster_workers) + L" raster workers, " +
            std::wstring(style < styles.size() ? styles[style] : L"unknown") + L"\n";
    return text;
}
[[nodiscard]] inline std::wstring diagnostics_text(const Diagnostics &d, std::size_t gpus_listed, std::size_t displays_listed)
{
    gpus_listed = std::min(gpus_listed, d.gpus.size());
    displays_listed = std::min(displays_listed, d.displays.size());
    std::wstring text = L"OkuRead " + (d.app_version.empty() ? std::wstring(L"version unknown") : clean_value(d.app_version)) +
                        (d.installed_build ? L", installed build\n" : L", development build\n");
    text += windows_line(d) + L"\n";
    text += status_lines(d);
    text += settings_lines(d);
    for (std::size_t i = 0; i < gpus_listed; ++i)
        text += gpu_line(d, i) + L"\n";
    if (d.gpus.empty())
        text += L"GPUs: none reported by Windows\n";
    else if (gpus_listed < d.gpus.size())
        text += L"GPUs not listed to fit the link: " + number(d.gpus.size() - gpus_listed) + L"\n";
    for (std::size_t i = 0; i < displays_listed; ++i)
        text += display_line(d, i) + L"\n";
    if (const auto missing = d.displays.size() - displays_listed + d.displays_not_collected)
        text += L"Displays not listed to fit the link: " + number(missing) + L"\n";
    if (!d.displays.empty())
    {
        long left = d.displays.front().x, top = d.displays.front().y;
        long right = left + static_cast<long>(d.displays.front().width), bottom = top + static_cast<long>(d.displays.front().height);
        for (const auto &display : d.displays)
        {
            left = std::min(left, display.x);
            top = std::min(top, display.y);
            right = std::max(right, display.x + static_cast<long>(display.width));
            bottom = std::max(bottom, display.y + static_cast<long>(display.height));
        }
        const auto width = static_cast<unsigned>(right - left), height = static_cast<unsigned>(bottom - top);
        text += L"Desktop span: " + number(width) + L"x" + number(height) + L", " + aspect_ratio(width, height) + L"\n";
    }
    const auto backend = prototype::accelerator::diagnostic(d.backend);
    if (backend.empty()) text += L"OCR path: no backend selected\n";
    else text += L"OCR path: Windows Graphics Capture, D3D11, " + std::wstring(backend) + L"\n";
    text += L"OCR GPU selection: " + reader_gpus(d);
    return text;
}

[[nodiscard]] inline std::wstring title(const Diagnostics &d)
{
    const auto version = d.app_version.empty() ? std::wstring(L"OkuRead") : L"OkuRead " + clean_value(d.app_version);
    if (d.failure)
        return version + L": " + clean_value(prototype::failure_brief(*d.failure));
    return version + L": describe the problem in a few words";
}
[[nodiscard]] inline std::wstring body(const Diagnostics &d, bool screenshots_copied, std::size_t gpus_listed,
                                       std::size_t displays_listed)
{
    std::wstring text =
        L"**Delete this line while editing to show you have reviewed this draft. Everything you submit is public, "
        L"including the details below and any image you paste.**\n\n"
        L"GitHub creates the issue only when you submit it.\n\n"
        L"### What happened?\n\n\n"
        L"### What did you expect to happen?\n\n\n"
        L"### Steps to reproduce\n1. \n2. \n3. \n\n"
        L"### How often does it happen?\nEvery time, sometimes or once?\n\n"
        L"### What were you reading? (optional)\nName the app, game or website if you can share it.\n\n"
        L"### Zoom level (optional)\nEnter any extra zoom you use. OkuRead does not detect it.\n\n";
    if (screenshots_copied)
        text += L"### Screenshot\n"
                L"OkuRead copied one image of all your monitors to the clipboard. The original screen is at the top. "
                L"The same screen with OkuRead's text, which can come from an earlier read, is below it. Check every "
                L"monitor in it for private information first. To add it, put the cursor on the empty line below and "
                L"press Ctrl+V. GitHub uploads a pasted image immediately, and anyone with its link can see it, even "
                L"if you never submit this issue.\n\n\n";
    text += L"### Technical details\n"
            L"Remove anything you prefer not to share.\n\n```text\n";
    text += diagnostics_text(d, gpus_listed, displays_listed);
    text += L"\n```\n";
    return text;
}
// The whole draft link, or empty if even the shortest form exceeds the limit.
// Whole display lines are left out first, then whole GPU lines.
[[nodiscard]] inline std::wstring draft_url(const Diagnostics &d, bool screenshots_copied,
                                            std::size_t limit = maximum_url_length)
{
    const auto head = std::wstring(new_issue_url) + L"?title=" + percent_encode(title(d)) + L"&body=";
    if (head.size() >= limit)
        return {};
    const auto gpus = std::min(d.gpus.size(), maximum_gpus), displays = std::min(d.displays.size(), maximum_displays);
    for (std::size_t g = gpus + 1; g-- > 0;)
        for (std::size_t s = displays + 1; s-- > 0;)
        {
            auto link = head + percent_encode(body(d, screenshots_copied, g, s));
            if (link.size() <= limit)
                return link;
        }
    return {};
}
} // namespace issue_report
} // namespace okuread::native_ui
