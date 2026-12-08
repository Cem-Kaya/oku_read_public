#pragma once
#include "ui_settings.hpp"
#include <algorithm>
#include <cmath>
#include <optional>

namespace okuread::native_ui
{
struct Rgb
{
    unsigned char r{}, g{}, b{};
    bool operator==(const Rgb &) const = default;
};
struct Palette
{
    Rgb window, control, hot, border, text, control_text, muted, disabled, accent, on_accent, focus;
    Rgb selected, edge;
    bool high_contrast{};
    bool operator==(const Palette &) const = default;
};
// Owner-selected Astra 5 surfaces and blue accent. Functional outlines remain
// stronger than the decorative shell edge, including in the light palette.
inline constexpr Palette dark_palette{{0x24, 0x28, 0x31}, {0x30, 0x36, 0x41}, {0x34, 0x46, 0x62}, {0x82, 0x90, 0xa5},
                                      {0xf4, 0xf6, 0xfa}, {0xf4, 0xf6, 0xfa}, {0xba, 0xc3, 0xd2}, {0xba, 0xc3, 0xd2},
                                      {0xa8, 0xc7, 0xff}, {0x11, 0x2a, 0x51}, {0xa8, 0xc7, 0xff},
                                      {0x34, 0x46, 0x62}, {0x48, 0x52, 0x61}, false};
inline constexpr Palette light_palette{{0xff, 0xff, 0xff}, {0xf2, 0xf3, 0xf6}, {0xe4, 0xed, 0xff}, {0x75, 0x81, 0x95},
                                       {0x20, 0x27, 0x33}, {0x20, 0x27, 0x33}, {0x53, 0x5e, 0x70}, {0x53, 0x5e, 0x70},
                                       {0x21, 0x4f, 0xb5}, {0xff, 0xff, 0xff}, {0x21, 0x4f, 0xb5},
                                       {0xe4, 0xed, 0xff}, {0xd5, 0xd9, 0xe1}, false};
// Contrast theme colors, read by the caller from the system.
struct ContrastColors
{
    Rgb window, window_text, button, button_text, highlight, highlight_text, gray_text;
};
// Windows high contrast always wins over the appearance setting.
[[nodiscard]] inline Palette resolve_palette(prototype::Appearance choice, bool system_light,
                                             const std::optional<ContrastColors> &contrast)
{
    if (contrast)
    {
        const auto &c = *contrast;
        return {c.window,      c.button,    c.button,    c.window_text,    c.window_text, c.button_text,
                c.window_text, c.gray_text, c.highlight, c.highlight_text, c.window_text,
                c.button, c.window_text, true};
    }
    const bool light =
        choice == prototype::Appearance::light || (choice == prototype::Appearance::system && system_light);
    return light ? light_palette : dark_palette;
}
[[nodiscard]] inline double luminance(Rgb color)
{
    const auto linear = [](unsigned char value) {
        const auto v = value / 255.0;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b);
}
[[nodiscard]] inline double contrast_ratio(Rgb a, Rgb b)
{
    const auto x = luminance(a), y = luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}
} // namespace okuread::native_ui
