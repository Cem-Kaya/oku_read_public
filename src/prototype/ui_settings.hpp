#pragma once
#include "model_residency.hpp"
#include "shortcut_keys.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace okuread::prototype
{
// Application preferences only. This type has no field for text, images or logs.
enum class Appearance : unsigned
{
    system,
    light,
    dark
};
struct UiChoice
{
    std::int64_t milliseconds;
    const wchar_t *label;
};
// Zero means no configured pause. FPS periods round up to whole milliseconds
// so timer rounding cannot request more than the selected rate.
inline constexpr std::array<UiChoice, 11> interval_choices{{{0, L"As fast as possible"},
                                                           {67, L"15 FPS"},
                                                           {200, L"5 FPS"},
                                                           {500, L"2 FPS"},
                                                           {1000, L"1 second"},
                                                           {2000, L"2 seconds"},
                                                           {3000, L"3 seconds"},
                                                           {5000, L"5 seconds"},
                                                           {10000, L"10 seconds"},
                                                           {30000, L"30 seconds"},
                                                           {60000, L"60 seconds"}}};
inline constexpr std::array<UiChoice, 6> gpu_choices{{{15000, L"15 seconds"},
                                                      {30000, L"30 seconds"},
                                                      {60000, L"60 seconds"},
                                                      {120000, L"2 minutes"},
                                                      {300000, L"5 minutes"},
                                                      {900000, L"15 minutes"}}};
inline constexpr std::array<UiChoice, 7> memory_choices{{{60000, L"1 minute"},
                                                         {300000, L"5 minutes"},
                                                         {900000, L"15 minutes"},
                                                         {1800000, L"30 minutes"},
                                                         {3600000, L"1 hour"},
                                                         {14400000, L"4 hours"},
                                                         {86400000, L"24 hours"}}};
inline constexpr std::array<const wchar_t *, 3> appearance_labels{L"System", L"Light", L"Dark"};
// IDs match Broker::prefer_backend and Broker::available_backends bit positions (1u << id).
enum class OcrEngine : unsigned
{
    automatic = 0,
    cuda = 1,
    directml = 2,
    vulkan = 3,
    cpu = 4
};
inline constexpr unsigned ocr_engine_count = 5;
inline constexpr unsigned default_ocr_engines_mask = 1U << static_cast<unsigned>(OcrEngine::automatic);
inline constexpr unsigned all_ocr_engines_mask = (1U << ocr_engine_count) - 1U;
// A zero probe result is pending. A finished probe always includes Automatic.
constexpr unsigned engine_availability(unsigned mask) noexcept {
    return mask ? (mask & all_ocr_engines_mask) | default_ocr_engines_mask : 0U;
}
inline constexpr std::array<const wchar_t *, ocr_engine_count> ocr_engine_labels{
    L"Automatic", L"CUDA/TensorRT", L"DirectML", L"Vulkan", L"CPU"};
inline constexpr std::array<std::string_view, ocr_engine_count> ocr_engine_names{
    "automatic", "cuda", "directml", "vulkan", "cpu"};
struct UiSettings
{
    std::int64_t interval_ms{3000}, gpu_ms{60000}, memory_ms{900000};
    Appearance appearance{Appearance::system};
    bool extra_models{true};
    // Decision 0026: paint the paper colour behind drawn text where the paper is flat.
    // Decision 0027: on by default.
    bool cover_letters{true};
    // Decision 0027: the control strip hides itself while idle. Off keeps it visible.
    bool auto_hide_controls{true};
    OcrEngine ocr_engine{OcrEngine::automatic};
    ShortcutSet shortcuts{default_shortcuts};
    bool operator==(const UiSettings &) const = default;
    [[nodiscard]] ModelRetention retention() const
    {
        return {std::chrono::milliseconds(gpu_ms), std::chrono::milliseconds(memory_ms)};
    }
};
template <std::size_t N> [[nodiscard]] constexpr bool listed(const std::array<UiChoice, N> &choices, std::int64_t value)
{
    return std::any_of(choices.begin(), choices.end(), [&](const UiChoice &c) { return c.milliseconds == value; });
}
struct NormalizedSettings
{
    UiSettings value;
    bool memory_raised{};
};
// RAM never drops below GPU: the first choice at or above GPU is taken.
[[nodiscard]] inline NormalizedSettings normalize(UiSettings value)
{
    if (static_cast<unsigned>(value.ocr_engine) >= ocr_engine_count)
        value.ocr_engine = OcrEngine::automatic;
    if (value.memory_ms >= value.gpu_ms)
        return {value, false};
    for (const auto &choice : memory_choices)
        if (choice.milliseconds >= value.gpu_ms)
        {
            value.memory_ms = choice.milliseconds;
            break;
        }
    return {value, true};
}
inline constexpr std::string_view settings_header = "okuread-ui-settings-v1";
inline constexpr std::size_t maximum_settings_bytes = 512;
[[nodiscard]] inline std::string serialize(const UiSettings &value)
{
    constexpr std::array<std::string_view, 3> names{"system", "light", "dark"};
    const auto engine_index = static_cast<unsigned>(value.ocr_engine) < ocr_engine_count
                                  ? static_cast<unsigned>(value.ocr_engine)
                                  : 0U;
    return std::string(settings_header) + "\ninterval_ms=" + std::to_string(value.interval_ms) +
           "\nappearance=" + std::string(names[static_cast<unsigned>(value.appearance)]) +
           "\ngpu_ms=" + std::to_string(value.gpu_ms) + "\nmemory_ms=" + std::to_string(value.memory_ms) + "\nextra_models=" + (value.extra_models?"1\n":"0\n") +
           // Both are always written (decision 0027): older builds omitted cover_letters when
           // off, so only an explicit line records a choice. A missing line means the default.
           (value.cover_letters ? "cover_letters=1\n" : "cover_letters=0\n") +
           (value.auto_hide_controls ? "auto_hide=1\n" : "auto_hide=0\n") +
           "ocr_engine=" + std::string(ocr_engine_names[engine_index]) + "\n" +
           (value.shortcuts == default_shortcuts ? "" : "shortcuts=" + serialize_shortcuts(value.shortcuts) + "\n");
}
// All or nothing: one damaged, repeated, unknown or missing entry returns nullopt.
[[nodiscard]] inline std::optional<UiSettings> parse_settings(std::string_view text)
{
    if (text.size() > maximum_settings_bytes)
        return {};
    const auto line = [&]() -> std::optional<std::string_view> {
        const auto end = text.find('\n');
        if (end == text.npos)
            return {};
        const auto value = text.substr(0, end);
        text.remove_prefix(end + 1);
        return value;
    };
    if (line() != settings_header)
        return {};
    const auto number = [&](std::string_view key) -> std::optional<std::int64_t> {
        const auto entry = line();
        if (!entry || !entry->starts_with(key) || entry->size() <= key.size() || (*entry)[key.size()] != '=')
            return {};
        const auto digits = entry->substr(key.size() + 1);
        std::int64_t value{};
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (error != std::errc{} || end != digits.data() + digits.size())
            return {};
        return value;
    };
    UiSettings result;
    const auto interval = number("interval_ms");
    const auto appearance = line();
    const auto gpu = number("gpu_ms");
    const auto memory = number("memory_ms");
    if (!text.empty()) {const auto extra=number("extra_models");if(!extra || *extra>1 || *extra<0)return {};result.extra_models=*extra!=0;}
    if (text.starts_with("cover_letters=")) {const auto cover=number("cover_letters");if(!cover || *cover>1 || *cover<0)return {};result.cover_letters=*cover!=0;}
    if (text.starts_with("auto_hide="))
    {
        const auto hide = number("auto_hide");
        if (!hide || *hide > 1 || *hide < 0)
            return {};
        result.auto_hide_controls = *hide != 0;
    }
    if (text.starts_with("ocr_engine="))
    {
        constexpr std::string_view prefix = "ocr_engine=";
        const auto entry = line();
        if (!entry || !entry->starts_with(prefix))
            return {};
        const auto name = entry->substr(prefix.size());
        const auto match = std::find(ocr_engine_names.begin(), ocr_engine_names.end(), name);
        if (match == ocr_engine_names.end())
            return {};
        result.ocr_engine = static_cast<OcrEngine>(match - ocr_engine_names.begin());
    }
    if (!text.empty())
    {
        constexpr std::string_view prefix = "shortcuts=";
        const auto entry = line();
        if (!entry || !entry->starts_with(prefix)) return {};
        const auto keys = parse_shortcuts(entry->substr(prefix.size()));
        if (!keys) return {};
        result.shortcuts = *keys;
    }
    if (!interval || !appearance || !gpu || !memory || !text.empty() || !listed(interval_choices, *interval) ||
        !listed(gpu_choices, *gpu) || !listed(memory_choices, *memory) || *memory < *gpu)
        return {};
    if (*appearance == "appearance=system")
        result.appearance = Appearance::system;
    else if (*appearance == "appearance=light")
        result.appearance = Appearance::light;
    else if (*appearance == "appearance=dark")
        result.appearance = Appearance::dark;
    else
        return {};
    result.interval_ms = *interval;
    result.gpu_ms = *gpu;
    result.memory_ms = *memory;
    return result;
}
} // namespace okuread::prototype
