#pragma once
#include "reading_blocks.hpp"
#include <array>
#include <cmath>
#include <cwctype>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <unordered_set>

namespace okuread::reading_fixture
{
// Read document text from the SAME reading groups as the native accessibility
// view (reading_blocks over the exported source lines): one paragraph per
// group, its visual rows joined by spaces, so a sentence split over rows reads
// as one sentence in the document and in the stock Text element alike.
// Accepted words without a native position can use their original location
// for document order. Words without a reliable location retain detector-line
// order at the end of the monitor. A silent second recognition is read once,
// through the word whose ink it repeats, exactly as in the accessibility view.
struct DocumentWord
{
    std::uint32_t origin{};
    unsigned line{};
    text_string text;
    std::array<float, 8> quad{}; // monitor-local detection, never used for drawing
};
struct DocumentPage
{
    SourceBox monitor;
    std::vector<DocumentWord> words; // accepted (readable) words, snapshot order
};

// Rows of a group joined into one paragraph. A row that ends in a hyphen
// before a lower-case continuation ("Mash-" + "ups") joins without a space.
inline text_string paragraph_text(text_view block)
{
    text_string text;
    std::size_t start{};
    while (start <= block.size())
    {
        const auto end = block.find(OKUREAD_TEXT('\n'), start);
        const auto row = block.substr(start, end == text_view::npos ? text_view::npos : end - start);
        if (!text.empty() && !row.empty())
        {
            if (!(text.back() == OKUREAD_TEXT('-') && text_is_lower(row.front())))
                text += OKUREAD_TEXT(' ');
        }
        text += row;
        if (end == text_view::npos)
            break;
        start = end + 1;
    }
    return text;
}

namespace detail
{
inline SourceBox document_hint(const DocumentWord &word, SourceBox monitor)
{
    if (monitor.width <= 0 || monitor.height <= 0 ||
        monitor.right() > std::numeric_limits<int>::max() || monitor.bottom() > std::numeric_limits<int>::max())
        return {};
    double left = monitor.width, top = monitor.height, right{}, bottom{};
    for (std::size_t i = 0; i < word.quad.size(); i += 2)
    {
        const double x = word.quad[i], y = word.quad[i + 1];
        if (!(x >= 0 && x <= monitor.width && y >= 0 && y <= monitor.height))
            return {};
        left = std::min(left, x);
        top = std::min(top, y);
        right = std::max(right, x);
        bottom = std::max(bottom, y);
    }
    if (left >= right || top >= bottom)
        return {};
    const auto x = static_cast<int>(left), y = static_cast<int>(top);
    return {monitor.x + x, monitor.y + y, static_cast<int>(std::ceil(right)) - x, static_cast<int>(std::ceil(bottom)) - y};
}

// A group header anchors an insertion. Never reorder native groups, split a
// paragraph, change its targets or consume another display's words.
struct DocumentInsertions
{
    std::vector<std::vector<const DocumentWord *>> before;
    std::vector<const DocumentWord *> unplaced;
};

inline DocumentInsertions document_insertions(const SourceLines &batch, const DocumentPage &page,
                                             const std::vector<const ReadingBlock *> &groups,
                                             const std::unordered_set<std::uint32_t> &placed)
{
    DocumentInsertions result;
    std::vector<ReadingRow> positions;
    std::vector<const DocumentWord *> loose;
    for (const auto &word : page.words)
    {
        if (placed.contains(word.origin))
            continue;
        const auto box = document_hint(word, page.monitor);
        if (!box.width)
        {
            result.unplaced.push_back(&word);
            continue;
        }
        positions.push_back({page.monitor, box, 1});
        loose.push_back(&word);
    }
    if (loose.empty())
        return result;
    for (const auto *group : groups)
    {
        const auto &first = batch.lines[group->lines.front()];
        const auto &word = first.words.front();
        positions.push_back({page.monitor, reading_bounds(first), static_cast<unsigned>(first.words.size()),
                             word.has_colors ? word.background : ReadingRow::unknown});
    }
    std::vector<std::size_t> order(positions.size());
    std::iota(order.begin(), order.end(), std::size_t{});
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
        const auto l = positions[a].box, r = positions[b].box;
        return l.y != r.y ? l.y < r.y : l.x < r.x;
    });
    PageOrder(positions).arrange(order);
    // Walk backwards to find the next visible group in one pass.
    result.before.resize(groups.size() + 1);
    auto slot = groups.size();
    for (auto at = order.rbegin(); at != order.rend(); ++at)
    {
        if (*at < loose.size())
            result.before[slot].push_back(loose[*at]);
        else
            slot = *at - loose.size();
    }
    return result;
}
} // namespace detail

inline text_string block_reading_text(const SourceLines &batch, const std::vector<DocumentPage> &pages)
{
    const auto blocks = batch.lines.empty() ? std::vector<ReadingBlock>{} : reading_blocks(batch);
    std::unordered_set<std::uint32_t> placed;
    for (const auto &line : batch.lines)
        for (const auto &word : line.words)
            placed.insert(word.origin);
    text_string text;
    for (std::size_t i = 0; i < pages.size(); ++i)
    {
        const auto &page = pages[i];
        text += OKUREAD_TEXT("Monitor ") + text_number(i + 1) + OKUREAD_TEXT("\n");
        std::vector<const ReadingBlock *> groups;
        for (const auto &block : blocks)
            if (same_monitor(batch.lines[block.lines.front()].monitor, page.monitor))
                groups.push_back(&block);
        const auto extra = detail::document_insertions(batch, page, groups, placed);
        bool any{};
        std::optional<unsigned> line;
        const auto append = [&](const DocumentWord &word) {
            if (any)
                text += line == word.line ? OKUREAD_TEXT(' ') : OKUREAD_TEXT('\n');
            text += word.text;
            line = word.line;
            any = true;
        };
        for (std::size_t j = 0; j <= groups.size(); ++j)
        {
            if (!extra.before.empty())
                for (auto it = extra.before[j].rbegin(); it != extra.before[j].rend(); ++it)
                    append(**it);
            if (j == groups.size())
                break;
            if (any)
                text += OKUREAD_TEXT('\n');
            text += paragraph_text(groups[j]->text);
            line.reset();
            any = true;
        }
        line.reset();
        for (const auto *word : extra.unplaced)
            append(*word);
        text += OKUREAD_TEXT("\n\n");
    }
    return text;
}
} // namespace okuread::reading_fixture
