#pragma once
// Pure pixel helpers for the Report an issue comparison image. Nothing here
// touches a window, the screen, a capture API or the clipboard:
// report_capture.cpp hands these functions pixels it already owns. Pixels are
// 32-bit BGRA words as in a top-down GDI DIB (blue in the low byte).
#ifdef _WIN32
#include <windows.h>
#else
#include <string.h> // explicit_bzero
#endif
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace okuread::native_ui::report
{
struct Area
{
    int x{}, y{}, width{}, height{};
    [[nodiscard]] std::int64_t right() const noexcept { return std::int64_t(x) + width; }
    [[nodiscard]] std::int64_t bottom() const noexcept { return std::int64_t(y) + height; }
    [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
    bool operator==(const Area &) const = default;
};
[[nodiscard]] inline Area intersect(Area a, Area b) noexcept
{
    const auto left = std::max<std::int64_t>(a.x, b.x), top = std::max<std::int64_t>(a.y, b.y);
    const auto right = std::min(a.right(), b.right()), bottom = std::min(a.bottom(), b.bottom());
    if (right <= left || bottom <= top)
        return {};
    return {static_cast<int>(left), static_cast<int>(top), static_cast<int>(right - left), static_cast<int>(bottom - top)};
}

// Read-only and writable views over 32-bit pixel rows. pitch is in bytes, so a
// view can wrap a mapped GPU staging texture, a DIB section or an Image.
struct PixelsIn
{
    const std::uint8_t *base{};
    std::ptrdiff_t pitch{};
    int width{}, height{};
    [[nodiscard]] const std::uint32_t *row(int y) const noexcept
    {
        return reinterpret_cast<const std::uint32_t *>(base + pitch * y);
    }
};
struct PixelsOut
{
    std::uint8_t *base{};
    std::ptrdiff_t pitch{};
    int width{}, height{};
    [[nodiscard]] std::uint32_t *row(int y) const noexcept { return reinterpret_cast<std::uint32_t *>(base + pitch * y); }
    [[nodiscard]] PixelsIn in() const noexcept { return {base, pitch, width, height}; }
    // Sub-rectangle in this view's own coordinates; the caller keeps it inside.
    [[nodiscard]] PixelsOut part(Area area) const noexcept
    {
        return {base + pitch * area.y + std::ptrdiff_t(area.x) * 4, pitch, area.width, area.height};
    }
};

// Owned top-down pixels, wiped before release: the image holds screen
// content the person chose to share, and nothing else should find it later.
class Image
{
  public:
    Image() = default;
    Image(int width, int height, std::uint32_t fill)
        : width_(width), height_(height), pixels_(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), fill)
    {
    }
    Image(const Image &) = delete;
    Image &operator=(const Image &) = delete;
    Image(Image &&other) noexcept { take(other); }
    Image &operator=(Image &&other) noexcept
    {
        if (this != &other)
        {
            wipe();
            take(other);
        }
        return *this;
    }
    ~Image() { wipe(); }
    void wipe() noexcept
    {
        if (!pixels_.empty())
#ifdef _WIN32
            SecureZeroMemory(pixels_.data(), pixels_.size() * sizeof(std::uint32_t));
#else
            explicit_bzero(pixels_.data(), pixels_.size() * sizeof(std::uint32_t));
#endif
        pixels_.clear();
        pixels_.shrink_to_fit();
        width_ = height_ = 0;
    }
    [[nodiscard]] int width() const noexcept { return width_; }
    [[nodiscard]] int height() const noexcept { return height_; }
    [[nodiscard]] std::uint32_t at(int x, int y) const noexcept { return pixels_[static_cast<std::size_t>(y) * width_ + x]; }
    [[nodiscard]] PixelsOut out() noexcept
    {
        return {reinterpret_cast<std::uint8_t *>(pixels_.data()), std::ptrdiff_t(width_) * 4, width_, height_};
    }
    [[nodiscard]] PixelsIn in() const noexcept
    {
        return {reinterpret_cast<const std::uint8_t *>(pixels_.data()), std::ptrdiff_t(width_) * 4, width_, height_};
    }

  private:
    void take(Image &other) noexcept
    {
        width_ = other.width_;
        height_ = other.height_;
        pixels_ = std::move(other.pixels_);
        other.pixels_.clear();
        other.width_ = other.height_ = 0;
    }
    int width_{}, height_{};
    std::vector<std::uint32_t> pixels_;
};

// Each panel shows the bounding box of every enabled monitor. Its size is
// capped so that one 3840 x 2160 desktop keeps every pixel while wide spans,
// stacked and mixed-orientation layouts shrink uniformly.
struct PanelLimits
{
    std::int64_t pixels{3840LL * 2160};
    int side{8192};
};
struct PanelPlan
{
    Area desktop;
    int width{}, height{};
    // Where a desktop rectangle lands in the panel. Shared monitor edges map
    // to the same panel column/row, so adjacent displays tile without seams.
    [[nodiscard]] Area place(Area display) const noexcept
    {
        const auto x0 = (std::int64_t(display.x) - desktop.x) * width / desktop.width;
        const auto x1 = (display.right() - desktop.x) * width / desktop.width;
        const auto y0 = (std::int64_t(display.y) - desktop.y) * height / desktop.height;
        const auto y1 = (display.bottom() - desktop.y) * height / desktop.height;
        return {static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(std::max<std::int64_t>(1, x1 - x0)),
                static_cast<int>(std::max<std::int64_t>(1, y1 - y0))};
    }
    [[nodiscard]] double scale() const noexcept { return desktop.width ? double(width) / desktop.width : 0.0; }
};
[[nodiscard]] inline std::optional<PanelPlan> plan_panel(std::span<const Area> displays, PanelLimits limits = {})
{
    if (displays.empty() || limits.pixels < 1 || limits.side < 1)
        return std::nullopt;
    std::int64_t left = INT64_MAX, top = INT64_MAX, right = INT64_MIN, bottom = INT64_MIN;
    for (const auto &display : displays)
    {
        if (display.empty())
            return std::nullopt;
        left = std::min<std::int64_t>(left, display.x);
        top = std::min<std::int64_t>(top, display.y);
        right = std::max(right, display.right());
        bottom = std::max(bottom, display.bottom());
    }
    const auto w = right - left, h = bottom - top;
    if (w < 1 || h < 1 || w > 131072 || h > 131072)
        return std::nullopt;
    const double scale = std::min({1.0, std::sqrt(double(limits.pixels) / (double(w) * double(h))),
                                   double(limits.side) / double(w), double(limits.side) / double(h)});
    PanelPlan plan;
    plan.desktop = {static_cast<int>(left), static_cast<int>(top), static_cast<int>(w), static_cast<int>(h)};
    plan.width = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(double(w) * scale)), 1, w));
    plan.height = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(double(h) * scale)), 1, h));
    while (std::int64_t(plan.width) * plan.height > limits.pixels && (plan.width > 1 || plan.height > 1))
    {
        plan.width = std::max(1, plan.width - 1);
        plan.height = std::max(1, static_cast<int>(std::int64_t(plan.width) * h / w));
    }
    return plan;
}

// Area-average resampling of the whole source into the whole destination,
// with an opaque result. An equal size is a plain copy. Every source pixel
// contributes to exactly one destination pixel when shrinking, so small text
// stays legible instead of aliasing.
inline void resample(PixelsIn source, PixelsOut target)
{
    if (source.width < 1 || source.height < 1 || target.width < 1 || target.height < 1)
        return;
    if (source.width == target.width && source.height == target.height)
    {
        for (int y = 0; y < target.height; ++y)
        {
            const auto *from = source.row(y);
            auto *to = target.row(y);
            for (int x = 0; x < target.width; ++x)
                to[x] = from[x] | 0xff000000U;
        }
        return;
    }
    const auto span = [](int index, int from, int to) {
        const auto begin = static_cast<int>(std::int64_t(index) * from / to);
        const auto end = static_cast<int>(std::int64_t(index + 1) * from / to);
        return std::pair{begin, std::max(begin + 1, std::min(end, from))};
    };
    std::vector<std::pair<int, int>> columns(static_cast<std::size_t>(target.width));
    for (int x = 0; x < target.width; ++x)
        columns[x] = span(x, source.width, target.width);
    std::vector<std::uint32_t> sums(static_cast<std::size_t>(target.width) * 3);
    for (int y = 0; y < target.height; ++y)
    {
        const auto [first, last] = span(y, source.height, target.height);
        std::fill(sums.begin(), sums.end(), 0U);
        for (int sy = first; sy < last; ++sy)
        {
            const auto *from = source.row(sy);
            for (int x = 0; x < target.width; ++x)
            {
                auto *sum = &sums[static_cast<std::size_t>(x) * 3];
                for (int sx = columns[x].first; sx < columns[x].second; ++sx)
                {
                    const auto p = from[sx];
                    sum[0] += p & 0xffU;
                    sum[1] += (p >> 8) & 0xffU;
                    sum[2] += (p >> 16) & 0xffU;
                }
            }
        }
        auto *to = target.row(y);
        for (int x = 0; x < target.width; ++x)
        {
            const auto count = std::uint32_t(columns[x].second - columns[x].first) * std::uint32_t(last - first);
            const auto *sum = &sums[static_cast<std::size_t>(x) * 3];
            const auto avg = [&](unsigned c) { return (sum[c] + count / 2) / count; };
            to[x] = 0xff000000U | (avg(2) << 16) | (avg(1) << 8) | avg(0);
        }
    }
    std::fill(sums.begin(), sums.end(), 0U);
}

// Premultiplied source over an opaque destination, the blend Windows applies
// to an UpdateLayeredWindow(ULW_ALPHA, AC_SRC_ALPHA) window at full constant alpha.
[[nodiscard]] constexpr std::uint32_t over(std::uint32_t below, std::uint32_t above) noexcept
{
    const std::uint32_t keep = 255U - (above >> 24);
    std::uint32_t result = 0xff000000U;
    for (unsigned shift = 0; shift < 24; shift += 8)
    {
        const std::uint32_t value = ((above >> shift) & 0xffU) + (((below >> shift) & 0xffU) * keep + 127U) / 255U;
        result |= std::min(value, 255U) << shift;
    }
    return result;
}
// Blends `layer` (whose top-left pixel sits at desktop point layer_at) onto
// `target` (top-left at target_at), only inside `clip`, a desktop rectangle.
// Returns the number of pixels blended.
inline std::uint64_t blend_over(PixelsOut target, Area target_at, PixelsIn layer, Area layer_at, Area clip) noexcept
{
    const Area target_area{target_at.x, target_at.y, target.width, target.height};
    const Area layer_area{layer_at.x, layer_at.y, layer.width, layer.height};
    const auto area = intersect(intersect(target_area, layer_area), clip);
    if (area.empty())
        return 0;
    for (int y = 0; y < area.height; ++y)
    {
        const auto *from = layer.row(area.y - layer_at.y + y) + (area.x - layer_at.x);
        auto *to = target.row(area.y - target_at.y + y) + (area.x - target_at.x);
        for (int x = 0; x < area.width; ++x)
            if (from[x])
                to[x] = over(to[x], from[x]);
    }
    return std::uint64_t(area.width) * area.height;
}

// The final picture: a label band above each panel, original first.
struct Layout
{
    int width{}, height{};
    Area original_label, original, rendered_label, rendered;
};
[[nodiscard]] inline Layout stack(int panel_width, int panel_height, int label_height) noexcept
{
    Layout layout;
    layout.width = panel_width;
    layout.original_label = {0, 0, panel_width, label_height};
    layout.original = {0, label_height, panel_width, panel_height};
    layout.rendered_label = {0, label_height + panel_height, panel_width, label_height};
    layout.rendered = {0, 2 * label_height + panel_height, panel_width, panel_height};
    layout.height = 2 * (label_height + panel_height);
    return layout;
}

// GitHub accepts images up to 10 MB. After an encoding came out larger than
// `budget`, returns the next, smaller panel factor, or nothing when the image
// would shrink below `minimum` of the planned panel size.
[[nodiscard]] inline std::optional<double> shrink(double factor, std::uint64_t encoded, std::uint64_t budget,
                                                  double minimum = 0.25) noexcept
{
    if (encoded <= budget || budget == 0)
        return factor;
    // PNG size falls roughly with the pixel count, so scale the side by the root.
    const double next = std::min(factor * 0.9, factor * std::sqrt(double(budget) / double(encoded)) * 0.92);
    if (!(next >= minimum))
        return std::nullopt;
    return next;
}
} // namespace okuread::native_ui::report
