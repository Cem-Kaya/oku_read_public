#pragma once
#include "source_lines.hpp"
#include <limits>

namespace okuread::reading_fixture
{
inline unsigned covered_source_words(const SourceLines &source, SourceBox controls)
{
    unsigned count{};
    for (const auto &line : source.lines)
        for (const auto &word : line.words)
            count += controls.x < word.box.right() && word.box.x < controls.right() && controls.y < word.box.bottom() &&
                     word.box.y < controls.bottom();
    return count;
}
// Prefer fewer covered words, then less covered area. Drawing and hit regions
// separately subtract the chosen control rectangle; no source data is erased.
inline SourceBox place_source_controls(const SourceLines &source, SourceBox work, int width, int height, int gap)
{
    if (width <= 0 || height <= 0 || width > work.width || height > work.height || gap < 0)
        throw std::runtime_error("Native controls do not fit their work area.");
    SourceBox best{work.x, work.y, width, height};
    unsigned best_count = std::numeric_limits<unsigned>::max();
    std::int64_t best_area = std::numeric_limits<std::int64_t>::max();
    const auto consider = [&](std::int64_t x, std::int64_t y) {
        if (x < work.x || y < work.y || x + width > work.right() || y + height > work.bottom())
            return;
        const SourceBox candidate{static_cast<int>(x), static_cast<int>(y), width, height};
        unsigned count{};
        std::int64_t area{};
        for (const auto &line : source.lines)
            for (const auto &word : line.words)
            {
                const auto w = std::max<std::int64_t>(0, std::min(candidate.right(), word.box.right()) -
                                                             std::max(candidate.x, word.box.x));
                const auto h = std::max<std::int64_t>(0, std::min(candidate.bottom(), word.box.bottom()) -
                                                             std::max(candidate.y, word.box.y));
                count += w > 0 && h > 0;
                area += w * h;
            }
        if (count < best_count || (count == best_count && area < best_area))
        {
            best = candidate;
            best_count = count;
            best_area = area;
        }
    };
    consider(work.x, work.y);
    consider(work.right() - width, work.y);
    consider(work.x, work.bottom() - height);
    consider(work.right() - width, work.bottom() - height);
    for (const auto &line : source.lines)
    {
        const auto b = line.bounds();
        const auto x = std::clamp<std::int64_t>(b.x, work.x, work.right() - width);
        consider(x, b.bottom() + gap);
        consider(x, std::int64_t(b.y) - height - gap);
    }
    return best;
}
} // namespace okuread::reading_fixture
