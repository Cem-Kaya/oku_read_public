#pragma once
#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace okuread::prototype
{
// The order is the persisted action order and the bit order of the registration
// mask. The tray and Settings have a separate display order (shortcut_rows).
enum class ShortcutModifiers : unsigned { control_alt, control_alt_shift, control_shift };
inline constexpr std::array<std::wstring_view, 3> modifier_names{L"Ctrl+Alt", L"Ctrl+Alt+Shift", L"Ctrl+Shift"};
inline constexpr unsigned first_function_key = 0x70; // VK_F1. Windows reserves F12.
inline constexpr auto shortcut_keys = [] {
    std::array<unsigned, 47> keys{};
    unsigned i{};
    for (unsigned key = 'A'; key <= 'Z'; ++key) keys[i++] = key;
    for (unsigned key = '0'; key <= '9'; ++key) keys[i++] = key;
    for (unsigned key = first_function_key; key < first_function_key + 11; ++key) keys[i++] = key;
    return keys;
}();

[[nodiscard]] inline std::wstring key_name(unsigned key)
{
    return key >= first_function_key ? L"F" + std::to_wstring(key - first_function_key + 1)
                                     : std::wstring(1, static_cast<wchar_t>(key));
}

struct Shortcut
{
    unsigned key;
    ShortcutModifiers modifiers{ShortcutModifiers::control_alt};
    bool operator==(const Shortcut &) const = default;

    [[nodiscard]] constexpr bool allowed() const noexcept
    {
        // Keep the two reading-workflow chords in decision 0008 free.
        return static_cast<unsigned>(modifiers) < modifier_names.size() &&
               !(modifiers == ShortcutModifiers::control_alt && (key == 'P' || key == 'R')) &&
               std::find(shortcut_keys.begin(), shortcut_keys.end(), key) != shortcut_keys.end();
    }
    [[nodiscard]] std::wstring chord() const
    {
        return std::wstring(modifier_names.at(static_cast<unsigned>(modifiers))) + L"+" + key_name(key);
    }
};
inline constexpr auto default_shortcuts = [] {
    using enum ShortcutModifiers;
    return std::array{Shortcut{'G'}, Shortcut{'O'}, Shortcut{'T'}, Shortcut{'P', control_alt_shift},
                      Shortcut{'R', control_alt_shift}, Shortcut{'A', control_alt_shift}, Shortcut{'C', control_alt_shift},
                      Shortcut{'T', control_alt_shift}, Shortcut{'S', control_alt_shift}};
}();
using ShortcutSet = std::array<Shortcut, default_shortcuts.size()>;
inline constexpr unsigned shortcut_count = static_cast<unsigned>(default_shortcuts.size());
inline constexpr unsigned all_shortcuts_mask = (1U << shortcut_count) - 1;
[[nodiscard]] constexpr bool valid_shortcuts(const ShortcutSet &keys) noexcept
{
    for (auto it = keys.begin(); it != keys.end(); ++it)
        if (!it->allowed() || std::find(keys.begin(), it, *it) != it)
            return false;
    return true;
}
static_assert(valid_shortcuts(default_shortcuts));

// Keep the v1 file ASCII and bounded. Only recognized, complete chords are
// accepted. A missing field in an older file means the original defaults.
[[nodiscard]] inline std::string serialize_shortcuts(const ShortcutSet &keys)
{
    std::string result;
    for (const auto &key : keys)
    {
        if (!result.empty()) result += ',';
        for (const auto c : key.chord()) result += static_cast<char>(c);
    }
    return result;
}
[[nodiscard]] inline std::optional<ShortcutSet> parse_shortcuts(std::string_view text)
{
    ShortcutSet keys{};
    for (unsigned i = 0; i < keys.size(); ++i)
    {
        const auto end = text.find(',');
        if ((end == text.npos) != (i + 1 == keys.size())) return {};
        const auto part = text.substr(0, end);
        const std::wstring chord(part.begin(), part.end());
        const auto split = chord.rfind(L'+');
        if (split == chord.npos) return {};
        const auto mods = std::find(modifier_names.begin(), modifier_names.end(), chord.substr(0, split));
        const auto name = chord.substr(split + 1);
        const auto key = std::find_if(shortcut_keys.begin(), shortcut_keys.end(), [&](unsigned k) { return key_name(k) == name; });
        if (mods == modifier_names.end() || key == shortcut_keys.end()) return {};
        keys[i] = {*key, static_cast<ShortcutModifiers>(mods - modifier_names.begin())};
        if (end != text.npos) text.remove_prefix(end + 1);
    }
    if (!valid_shortcuts(keys)) return {};
    return keys;
}
} // namespace okuread::prototype
