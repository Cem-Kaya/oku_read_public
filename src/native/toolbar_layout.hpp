#pragma once
#include <algorithm>
#include <functional>
#include <stdexcept>
#include <vector>

namespace okuread::native_ui
{
struct LayoutRect
{
    int x{}, y{}, width{}, height{};
    [[nodiscard]] int right() const noexcept { return x + width; }
    [[nodiscard]] int bottom() const noexcept { return y + height; }
    [[nodiscard]] bool overlaps(const LayoutRect &o) const noexcept
    {
        return x < o.right() && o.x < right() && y < o.bottom() && o.y < bottom();
    }
    [[nodiscard]] bool contains(const LayoutRect &o) const noexcept
    {
        return o.x >= x && o.y >= y && o.right() <= right() && o.bottom() <= bottom();
    }
};
// Height of an item at its final width. More than one line makes room for a
// wrapped label on a very narrow display.
using ItemHeight = std::function<int(std::size_t, int)>;
struct FlowInput
{
    std::vector<int> widths;
    ItemHeight height;
};
struct ToolbarInput
{
    FlowInput commands, switches;
    std::function<int(int)> status_height, models_height;
    int status_width{}, models_width{};
    int available_width{}, padding{}, gap{};
};
struct ToolbarLayout
{
    std::vector<LayoutRect> commands, switches;
    LayoutRect status, models, brand, pause, minimize;
    LayoutRect update, report; // Header button left of Minimize; empty when the strip has none.
    int width{}, height{};
    bool brand_alone{}; // The strip is too narrow for the name beside its header buttons.
};
// Largest per-row count that fits, avoiding a single orphan on the last row.
[[nodiscard]] inline std::size_t row_capacity(const std::vector<int> &widths, int space, int gap)
{
    const auto fits = [&](std::size_t count) {
        for (std::size_t i = 0; i < widths.size(); i += count)
        {
            int used = -gap;
            for (std::size_t j = i; j < std::min(i + count, widths.size()); ++j)
                used += widths[j] + gap;
            if (used > space)
                return false;
        }
        return true;
    };
    for (auto count = widths.size(); count > 1; --count)
    {
        if (!fits(count))
            continue;
        if (count < widths.size() && widths.size() % count == 1)
            continue;
        return count;
    }
    return 1;
}
inline std::vector<LayoutRect> flow(const FlowInput &input, int x, int &y, int space, int gap)
{
    std::vector<LayoutRect> result(input.widths.size());
    const auto per_row = row_capacity(input.widths, space, gap);
    for (std::size_t start = 0; start < input.widths.size(); start += per_row)
    {
        const auto count = std::min(per_row, input.widths.size() - start);
        // Share the free space, so every label keeps its measured width.
        int used = gap * static_cast<int>(count - 1);
        for (std::size_t i = 0; i < count; ++i)
            used += std::min(input.widths[start + i], space);
        const auto spare = std::max(0, space - used);
        int left = x, row_height = 0;
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto share = spare * static_cast<int>(i + 1) / static_cast<int>(count) -
                               spare * static_cast<int>(i) / static_cast<int>(count);
            const auto width = std::min(input.widths[start + i], space) + share;
            result[start + i] = {left, y, width, 0};
            row_height = std::max(row_height, input.height(start + i, width));
            left += width + gap;
        }
        for (std::size_t i = 0; i < count; ++i)
            result[start + i].height = row_height;
        y += row_height + gap;
    }
    return result;
}
[[nodiscard]] inline ToolbarLayout toolbar_layout(const ToolbarInput &in)
{
    if (in.available_width <= 2 * in.padding)
        throw std::runtime_error("Toolbar has no usable width.");
    const auto total = [&](const std::vector<int> &widths) {
        int sum = -in.gap;
        for (const auto width : widths)
            sum += width + in.gap;
        return sum;
    };
    const auto widest =
        std::max({total(in.commands.widths), total(in.switches.widths), in.status_width + in.gap + in.models_width});
    const auto content = std::min(widest, in.available_width - 2 * in.padding);
    ToolbarLayout out;
    int y = in.padding;
    if (in.status_width + in.gap + in.models_width <= content)
    {
        const auto left = content - in.models_width - in.gap;
        const auto height = std::max(in.status_height(left), in.models_height(in.models_width));
        out.status = {in.padding, y, left, height};
        out.models = {in.padding + content - in.models_width, y, in.models_width, height};
        y += height + in.gap;
    }
    else
    {
        out.status = {in.padding, y, content, in.status_height(content)};
        y += out.status.height + in.gap / 2;
        out.models = {in.padding, y, content, in.models_height(content)};
        y += out.models.height + in.gap;
    }
    out.commands = flow(in.commands, in.padding, y, content, in.gap);
    out.switches = flow(in.switches, in.padding, y, content, in.gap);
    out.width = content + 2 * in.padding;
    out.height = y - in.gap + in.padding;
    return out;
}
struct StripInput
{
    FlowInput tiles; // Pause, Refresh, Auto, Click through, Show text, Settings.
    std::function<int(int)> status_height;
    int brand_width{}, brand_height{}, close_size{}, status_width{};
    int status_row_height{}; // Zero leaves the beside-brand status height unrestricted.
    int available_width{}, padding{}, gap{};
    // The smallest header button that is still a fair target. The header
    // buttons give up size down to this before the brand loses a letter.
    int close_floor{};
    // Report an issue (decision 0027) is a third header button, left of Minimize.
    bool report{}, update{};
};
// The compact Opus 1 strip: close lives in the draggable header; all six
// labelled actions share a row when they fit and reflow in reading order.
[[nodiscard]] inline ToolbarLayout strip_layout(const StripInput &in)
{
    if (in.tiles.widths.size() != 6 || in.available_width <= 2 * in.padding)
        throw std::runtime_error("Strip has no usable width.");
    const int buttons = 2 + int(in.report) + int(in.update);
    int natural = 5 * in.gap;
    for (const auto width : in.tiles.widths) natural += width;
    const int content = std::min(std::max(natural, in.brand_width + buttons*in.close_size + buttons*in.gap),
                                 in.available_width - 2 * in.padding);
    ToolbarLayout out;
    out.commands.resize(3);
    out.switches.resize(3);
    int close = std::min(in.close_size, (content-(buttons-1)*in.gap)/buttons);
    // The brand is never cut ("OkuRea"). First the header buttons shrink, down
    // to their floor; if the name still does not fit beside them it takes the
    // first row alone, and the buttons start the row below it.
    const int floor = std::max(1, std::min(in.close_floor > 0 ? in.close_floor : close, close));
    if (in.brand_width > content - buttons*close - buttons*in.gap)
        close = std::max(floor, (content - in.brand_width - buttons*in.gap) / buttons);
    const bool brand_alone = in.brand_width > content - buttons*close - buttons*in.gap;
    const int brand = std::max(1, std::min(in.brand_width, brand_alone ? content : content - buttons*close - buttons*in.gap));
    const int left = brand_alone ? 0 : content - brand - buttons*close - (buttons + 1) * in.gap;
    const int beside = left >= in.status_width ? in.status_height(left) : 0;
    const int header = brand_alone ? in.brand_height : std::max(in.brand_height, close);
    int y = in.padding;
    out.brand = {in.padding, y, brand, header};
    if (brand_alone)
        y += header + in.gap;
    // Smaller buttons stay centred on the name's row.
    const int button_y = brand_alone ? y : y + (header - close) / 2;
    out.commands[2] = {in.padding + content - close, button_y, close, close};
    out.minimize = {out.commands[2].x-in.gap-close,button_y,close,close};
    if (in.report)
        out.report = {out.minimize.x-in.gap-close,button_y,close,close};
    if (in.update)
        out.update = {(in.report ? out.report.x : out.minimize.x)-in.gap-close,button_y,close,close};
    if (brand_alone)
    {
        y += close + in.gap;
        const int height = in.status_height(content);
        out.status = {in.padding, y, content, height};
        y += height + in.gap;
    }
    else if (beside > 0 && (in.status_row_height <= 0 || beside <= 2 * in.status_row_height))
    {
        const int height = std::max(header, beside);
        out.status = {in.padding + brand + in.gap, y, left, height};
        y += height + in.gap;
    }
    else
    {
        y += header + in.gap;
        const int height = in.status_height(content);
        out.status = {in.padding, y, content, height};
        y += height + in.gap;
    }
    out.brand_alone = brand_alone;
    const auto tiles = flow(in.tiles, in.padding, y, content, in.gap);
    out.pause = tiles[0]; out.commands[0] = tiles[1]; out.commands[1] = tiles[5];
    for (std::size_t i = 0; i < 3; ++i) out.switches[i] = tiles[i + 2];
    out.width = content + 2 * in.padding;
    out.height = y - in.gap + in.padding;
    return out;
}
struct FlyoutPlacement
{
    LayoutRect bounds;
    bool scrolls{}, covers_toolbar{};
};
// Below, above, then beside the toolbar. Otherwise stay fully inside the work
// area. Only content taller than the work area scrolls.
[[nodiscard]] inline FlyoutPlacement place_flyout(LayoutRect toolbar, LayoutRect anchor, int width, int height,
                                                  LayoutRect work, int gap)
{
    FlyoutPlacement out;
    width = std::min(width, work.width);
    out.scrolls = height > work.height;
    height = std::min(height, work.height);
    const auto clamp_x = [&](int x) { return std::clamp(x, work.x, work.right() - width); };
    const auto clamp_y = [&](int y) { return std::clamp(y, work.y, work.bottom() - height); };
    const auto x = clamp_x(anchor.right() - width);
    if (toolbar.bottom() + gap + height <= work.bottom())
        out.bounds = {x, toolbar.bottom() + gap, width, height};
    else if (toolbar.y - gap - height >= work.y)
        out.bounds = {x, toolbar.y - gap - height, width, height};
    else if (toolbar.right() + gap + width <= work.right())
        out.bounds = {toolbar.right() + gap, clamp_y(toolbar.y), width, height};
    else if (toolbar.x - gap - width >= work.x)
        out.bounds = {toolbar.x - gap - width, clamp_y(toolbar.y), width, height};
    else
    {
        out.bounds = {x, clamp_y(toolbar.bottom() + gap), width, height};
        out.covers_toolbar = true;
    }
    return out;
}
} // namespace okuread::native_ui
