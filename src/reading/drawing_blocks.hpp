#pragma once
#include "reading_blocks.hpp"
#include <optional>
#include <queue>
#include <tuple>

namespace okuread::reading_fixture
{
inline text_string drawing_folded_alnum(text_view text)
{
    text_string out;
    out.reserve(text.size());
    for (const text_unit c : text)
        if (text_is_alnum(c))
            out.push_back(static_cast<text_unit>(text_lower(c)));
    return out;
}

inline bool drawing_same_vertical_stem(text_view a, text_view b) noexcept
{
    const auto is_stem = [](text_view s) noexcept {
        return s.size() == 1 && (s[0] == OKUREAD_TEXT('i') || s[0] == OKUREAD_TEXT('l') || s[0] == OKUREAD_TEXT('1'));
    };
    return is_stem(a) && is_stem(b);
}

// Drawing-only duplicate suppression (council round 8). Keeps source.lines,
// reading_blocks(), UIA and Read document completely unchanged while refusing
// to paint displaced or clipped second drawings of already-read ink.
inline bool word_is_drawn(const SourceLines &source, std::size_t line_index, std::size_t word_index)
{
    const auto &line = source.lines[line_index];
    const auto &word = line.words[word_index];
    if (!word.can_draw())
        return false;
    if (!word.is_approximate())
        return true;

    const auto fold = drawing_folded_alnum(word.text);
    const auto text_matches = [&](const text_string &other_fold, std::size_t min_len) {
        if (fold.empty() || other_fold.empty())
            return false;
        if (fold == other_fold)
            return true;
        const std::size_t shorter = std::min(fold.size(), other_fold.size());
        if (shorter >= min_len &&
            (other_fold.find(fold) != text_string::npos || fold.find(other_fold) != text_string::npos))
            return true;
        // Catch 1-character OCR typos on duplicate detections (e.g. a 5+ char
        // word sharing a 4-character contiguous run over the same ink).
        if (shorter >= 4)
            for (std::size_t p = 0; p + 4 <= fold.size(); ++p)
                if (other_fold.find(text_view(fold).substr(p, 4)) != text_string::npos)
                    return true;
        return false;
    };

    // Case A: Displaced fallback (approximate_separate) whose original reading_box
    // repeats an overlapping drawn word's text, or is a single-character fragment
    // buried inside a fitted word. Never suppress distinct multi-character text
    // merely because a large overlapping or tilted word crosses its source box.
    if (has_reading_box(word))
    {
        const auto own = word.reading_box;
        const std::int64_t own_area = std::int64_t(own.width) * own.height;
        const int margin = std::max(2, own.height / 4);
        const SourceBox expanded{own.x - margin, own.y - margin, own.width + 2 * margin, own.height + 2 * margin};
        std::int64_t fitted_cover{};
        for (std::size_t j = 0; j < source.lines.size(); ++j)
        {
            if (!same_monitor(line.monitor, source.lines[j].monitor))
                continue;
            for (std::size_t k = 0; k < source.lines[j].words.size(); ++k)
            {
                if (j == line_index && k == word_index)
                    continue;
                const auto &other = source.lines[j].words[k];
                if (!other.can_draw() || other.drawing == SourceWord::Drawing::approximate_separate)
                    continue;
                const auto o = other.box;
                if (o.x >= expanded.right() || expanded.x >= o.right() || o.y >= expanded.bottom() || expanded.y >= o.bottom())
                    continue;
                const auto other_fold = drawing_folded_alnum(other.text);
                if (detail::beside_tilted_line(own, fold, other, other_fold))
                    continue;
                const auto iw = std::max<std::int64_t>(0, std::min(o.right(), own.right()) - std::max(o.x, own.x));
                const auto ih = std::max<std::int64_t>(0, std::min(o.bottom(), own.bottom()) - std::max(o.y, own.y));
                const std::int64_t inter = iw * ih;
                if (other.has_quad)
                    fitted_cover += inter;
                const std::size_t min_len = fold.size() == 1 ? 1 : 3;
                if (inter * 4 >= own_area && text_matches(other_fold, min_len))
                    return false;
            }
        }
        if (word.text.size() == 1 && own_area > 0 && fitted_cover * 4 >= own_area * 3)
            return false;
    }

    // Case B: Clipped duplicate fallback placed in a non-displaced sliver right
    // against the already-drawn word it collided with.
    const auto b = word.box;
    for (std::size_t j = 0; j < source.lines.size(); ++j)
    {
        if (!same_monitor(line.monitor, source.lines[j].monitor))
            continue;
        for (std::size_t k = 0; k < source.lines[j].words.size(); ++k)
        {
            if (j == line_index && k == word_index)
                continue;
            const auto &other = source.lines[j].words[k];
            if (!other.can_draw() || other.drawing == SourceWord::Drawing::approximate_separate)
                continue;
            if (clipped_suffix_alias(word, other))
                return false;
            const auto o = other.box;
            // B1: Vertically squashed sliver touching a much taller fitted word
            // with >= 50% horizontal overlap and matching folded text.
            if (other.has_quad && b.height * 2 <= o.height)
            {
                const auto ov_x = std::min(b.right(), o.right()) - std::max(b.x, o.x);
                const auto gap_y = std::max<std::int64_t>(0, std::max(b.y - o.bottom(), o.y - b.bottom()));
                if (ov_x > 0 && ov_x * 2 >= b.width && gap_y <= 2)
                {
                    const auto other_fold = drawing_folded_alnum(other.text);
                    if (text_matches(other_fold, 3) && !detail::beside_tilted_line(source_box(word), fold, other, other_fold))
                        return false;
                }
            }
            // B2: Single-character clipped duplicate touching (<= 1 px) an adjacent
            // drawn single-character word with identical glyph/stem on the same row.
            if (word.text.size() == 1 && other.text.size() == 1 && !fold.empty())
            {
                const auto ov_y = std::min(b.bottom(), o.bottom()) - std::max(b.y, o.y);
                const auto min_h = std::min(b.height, o.height);
                const auto gap_x = std::max<std::int64_t>(0, std::max(b.x - o.right(), o.x - b.right()));
                if (ov_y * 2 >= min_h && gap_x <= 1)
                {
                    const auto ofold = drawing_folded_alnum(other.text);
                    if (ofold == fold || (gap_x == 0 && drawing_same_vertical_stem(fold, ofold)))
                    {
                        const std::int64_t b_area = std::int64_t(b.width) * b.height;
                        const std::int64_t o_area = std::int64_t(o.width) * o.height;
                        const bool other_wins =
                            other.has_quad || o_area > b_area ||
                            (o_area == b_area && (j < line_index || (j == line_index && k < word_index)));
                        if (other_wins)
                            return false;
                    }
                }
            }
        }
    }
    return true;
}

// Council round 9 (Neon): a fitted word whose first (or last) letters are the
// neighbouring word's own end (or start) read a second time, as in image 1
// where the word after "...ER" was read with that "R" in front, draws the
// letter again, thin, in the gap between the two words. When the rest of the
// word was also recognized on its own and read once inside it (council round
// 8: a second recognition is not drawn), the drawing leaves the borrowed
// letters out: its quad starts (or ends) between their letter bands and the
// next. Drawing only: text, box, reading and the accessible tree stay.
inline std::optional<SourceWord> drawing_trimmed_word(const SourceLines &source, std::size_t line_index,
                                                      std::size_t word_index)
{
    const auto &line = source.lines[line_index];
    const auto &word = line.words[word_index];
    const auto &bands = word.letters;
    if (!word.has_quad || word.is_approximate() || bands.count < 3 || bands.count != word.text.size())
        return {};
    const auto frame = source_projection(word.quad, word.box.width, word.box.height);
    if (!frame)
        return {};
    const auto fold = drawing_folded_alnum(word.text);
    const auto box_of = [](const SourceWord &w) { return has_source_box(w) ? w.reading_box : w.box; };
    const auto vertical_overlap = [](SourceBox a, SourceBox b) {
        const auto overlap = std::min(a.bottom(), b.bottom()) - std::max<std::int64_t>(a.y, b.y);
        return overlap * 2 >= std::min(a.height, b.height);
    };
    const auto at = [&](double u, double v) { return SourceProjection::map(frame->forward, u, v); };
    for (const bool leading : {true, false})
        for (unsigned k = 1; k <= 2 && k + 2 <= bands.count; ++k)
        {
            const std::size_t first = leading ? 0 : word.text.size() - k;
            if (!std::all_of(word.text.begin() + first, word.text.begin() + first + k, [](text_unit c) { return text_is_alnum(c) != 0; }))
                continue;
            // The dropped letters, folded, and the text drawn without them.
            const auto dropped = drawing_folded_alnum(text_view(word.text).substr(first, k));
            const auto rest = leading ? word.text.substr(k) : word.text.substr(0, word.text.size() - k);
            const auto rest_fold = drawing_folded_alnum(rest);
            if (dropped.size() != k || rest_fold.size() < 2)
                continue;
            // Cut between the last dropped band and the next kept one.
            const auto &inner = bands.values[leading ? k : bands.count - k - 1];
            const auto &outer = bands.values[leading ? k - 1 : bands.count - k];
            const double cut = (leading ? (outer.right + inner.left) : (inner.right + outer.left)) / 510.;
            const auto cut_top = at(cut, 0), cut_bottom = at(cut, 1), mid = at(cut, .5);
            if (!cut_top || !cut_bottom || !mid)
                continue;
            const double cut_x = word.box.x + mid->x, h = word.box.height;
            bool second{}, neighbour{};
            for (std::size_t j = 0; j < source.lines.size() && !(second && neighbour); ++j)
            {
                if (!same_monitor(line.monitor, source.lines[j].monitor))
                    continue;
                for (std::size_t m = 0; m < source.lines[j].words.size(); ++m)
                {
                    if (j == line_index && m == word_index)
                        continue;
                    const auto &other = source.lines[j].words[m];
                    const auto o = box_of(other);
                    if (!vertical_overlap(o, word.box))
                        continue;
                    const auto other_fold = drawing_folded_alnum(other.text);
                    // The rest, recognized on its own over this word's ink and not drawn.
                    if (!second && other_fold == rest_fold)
                    {
                        const auto overlap = std::min(o.right(), word.box.right()) - std::max<std::int64_t>(o.x, word.box.x);
                        const bool beside = leading ? o.x >= cut_x - .25 * h : o.right() <= cut_x + .25 * h;
                        if (overlap * 2 >= o.width && beside && !word_is_drawn(source, j, m))
                            second = true;
                        continue;
                    }
                    // The drawn neighbour whose own end (or start) these letters are.
                    if (!neighbour && other_fold.size() > k && word_is_drawn(source, j, m))
                    {
                        const bool touches = leading ? (o.right() >= word.box.x - .6 * h && o.right() <= cut_x + 2)
                                                     : (o.x <= word.box.right() + .6 * h && o.x >= cut_x - 2);
                        const bool same_letters = leading ? other_fold.ends_with(dropped) : other_fold.starts_with(dropped);
                        neighbour = touches && same_letters;
                    }
                }
            }
            if (!second || !neighbour)
                continue;
            auto trimmed = word;
            auto &q = trimmed.quad;
            const auto set = [&](unsigned corner, ProjectionPoint p) {
                q[2 * corner] = static_cast<float>(p.x);
                q[2 * corner + 1] = static_cast<float>(p.y);
            };
            // Corners: TL, TR, BR, BL.
            set(leading ? 0 : 1, *cut_top);
            set(leading ? 3 : 2, *cut_bottom);
            if (!source_projection(trimmed.quad, word.box.width, word.box.height))
                continue;
            trimmed.text = rest;
            trimmed.letters = {};
            if (simple_letter_run(rest))
            {
                const double low = leading ? cut : 0., span = leading ? 1. - cut : cut;
                LetterBands moved{};
                bool valid = span > .05;
                for (unsigned i = leading ? k : 0; valid && i < (leading ? bands.count : bands.count - k); ++i)
                {
                    auto band = bands.values[i];
                    const auto unit = [&](std::uint8_t v) {
                        return static_cast<std::uint8_t>(std::clamp(std::lround((v / 255. - low) / span * 255.), 0L, 255L));
                    };
                    band.left = unit(band.left);
                    band.right = unit(band.right);
                    valid = band.left < band.right && (!moved.count || moved.values[moved.count - 1].right < band.left);
                    moved.values[moved.count++] = band;
                }
                if (valid && moved.count == rest.size())
                    trimmed.letters = moved;
            }
            return trimmed;
        }
    return {};
}

// Reading paragraphs and drawing allocations are independent. If transparent
// paragraph gaps exceed the glyph budget, split drawing planes only; keep the
// accessible paragraph and all its original text intact.
inline std::vector<ReadingBlock> drawing_blocks(const SourceLines &source, const std::vector<ReadingBlock> &paragraphs)
{
    const auto drawn_bounds = [&](std::size_t line_idx) -> std::optional<SourceBox> {
        std::optional<SourceBox> bounds;
        const auto &line = source.lines[line_idx];
        for (std::size_t w = 0; w < line.words.size(); ++w)
            if (word_is_drawn(source, line_idx, w))
                bounds = bounds ? united(*bounds, line.words[w].box) : line.words[w].box;
        return bounds;
    };
    std::vector<ReadingBlock> result;
    for (const auto &paragraph : paragraphs)
    {
        ReadingBlock drawing;
        for (const auto line : paragraph.lines)
            if (const auto bounds = drawn_bounds(line))
            {
                drawing.bounds = drawing.lines.empty() ? *bounds : united(drawing.bounds, *bounds);
                drawing.lines.push_back(line);
            }
        // No empty/fully transparent drawing HWND or bitmap for reading-only
        // text. Its native paragraph target remains in the independent list.
        if (!drawing.lines.empty())
            result.push_back(std::move(drawing));
    }
    const auto area = [](SourceBox box) { return std::uint64_t(box.width) * box.height; };
    std::uint64_t pixels{};
    for (const auto &block : result)
        pixels += area(block.bounds);
    while (pixels > maximum_source_batch_pixels)
    {
        auto selected = result.size();
        std::uint64_t best{};
        for (std::size_t i = 0; i < result.size(); ++i)
        {
            if (result[i].lines.size() < 2)
                continue;
            std::uint64_t line_pixels{};
            for (const auto line : result[i].lines)
                line_pixels += area(*drawn_bounds(line));
            const auto block_pixels = area(result[i].bounds);
            const auto waste = block_pixels > line_pixels ? block_pixels - line_pixels : 0;
            if (waste > best)
            {
                best = waste;
                selected = i;
            }
        }
        if (selected == result.size())
            throw std::runtime_error("Native drawing allocations exceed their source budget.");
        auto old = std::move(result[selected]);
        result.erase(result.begin() + selected);
        pixels -= area(old.bounds);
        std::vector<ReadingBlock> parts;
        for (const auto line : old.lines)
        {
            auto bounds = *drawn_bounds(line);
            pixels += area(bounds);
            parts.push_back({{line}, bounds, {}});
        }
        result.insert(result.begin() + selected, std::make_move_iterator(parts.begin()),
                      std::make_move_iterator(parts.end()));
    }
    // Drawing HWNDs have no reading provider. Pack their generated pixels
    // independently of the native paragraphs, within the same bitmap budget.
    // SourceLines validation forbids overlapping word boxes, so composing
    // unrelated lines cannot change their ink or z-order at any word pixel.
    struct Node {
        ReadingBlock block;
        std::uint32_t generation{};
        bool active{true};
    };
    struct Pair {
        std::int64_t extra{};
        std::size_t a{}, b{};
        std::uint32_t a_generation{}, b_generation{};
        bool operator>(const Pair &other) const {
            return std::tie(extra, a, b) > std::tie(other.extra, other.a, other.b);
        }
    };
    std::vector<Node> nodes;
    nodes.reserve(result.size());
    for (auto &block : result)
        nodes.push_back({std::move(block)});
    std::priority_queue<Pair, std::vector<Pair>, std::greater<Pair>> pairs;
    std::vector<Pair> pending;
    pending.reserve(nodes.size() * (nodes.size() ? nodes.size() - 1 : 0) / 2);
    bool building = true;
    const auto candidate = [&](std::size_t a, std::size_t b) {
        if (a > b)
            std::swap(a, b);
        const auto &x = nodes[a], &y = nodes[b];
        if (!same_monitor(source.lines[x.block.lines.front()].monitor,
                          source.lines[y.block.lines.front()].monitor))
            return;
        const auto bounds = united(x.block.bounds, y.block.bounds);
        if (bounds.width > 8192 || bounds.height > 8192 || area(bounds) > 1048576)
            return;
        const auto extra = static_cast<std::int64_t>(area(bounds)) -
                           static_cast<std::int64_t>(area(x.block.bounds) + area(y.block.bounds));
        Pair pair{extra, a, b, x.generation, y.generation};
        if (building)
            pending.push_back(pair);
        else
            pairs.push(pair);
    };
    // At most 512 nodes. Build the first heap in linear time; subsequent
    // merges add only pairs involving the changed node.
    for (std::size_t a = 0; a < nodes.size(); ++a)
        for (std::size_t b = a + 1; b < nodes.size(); ++b)
            candidate(a, b);
    pairs = decltype(pairs)(std::greater<Pair>{}, std::move(pending));
    building = false;
    auto active = nodes.size();
    while (!pairs.empty())
    {
        const auto pair = pairs.top();
        pairs.pop();
        auto &x = nodes[pair.a], &y = nodes[pair.b];
        if (!x.active || !y.active || x.generation != pair.a_generation || y.generation != pair.b_generation)
            continue;
        const auto next_pixels = static_cast<std::int64_t>(pixels) + pair.extra;
        if (next_pixels > static_cast<std::int64_t>(maximum_source_batch_pixels))
            break; // All remaining current candidates cost at least as much.
        pixels = static_cast<std::uint64_t>(next_pixels);
        x.block.bounds = united(x.block.bounds, y.block.bounds);
        x.block.lines.insert(x.block.lines.end(), y.block.lines.begin(), y.block.lines.end());
        ++x.generation;
        y.active = false;
        --active;
        for (std::size_t other = 0; other < nodes.size(); ++other)
            if (other != pair.a && nodes[other].active)
                candidate(pair.a, other);
        // Invalid generations can otherwise dominate the heap after most
        // nodes have merged. Rebuild every live candidate, preserving the
        // exact minimum (extra,a,b), including deterministic tie order.
        if (active > 1 && pairs.size() > 2 * active * (active - 1))
        {
            pending.clear();
            pending.reserve(active * (active - 1) / 2);
            building = true;
            for (std::size_t a = 0; a < nodes.size(); ++a)
                if (nodes[a].active)
                    for (std::size_t b = a + 1; b < nodes.size(); ++b)
                        if (nodes[b].active)
                            candidate(a, b);
            pairs = decltype(pairs)(std::greater<Pair>{}, std::move(pending));
            building = false;
        }
    }
    result.clear();
    for (auto &node : nodes)
        if (node.active)
            result.push_back(std::move(node.block));
    // Round 9 (decision 0026): a drawn word's cover rectangle may reach past its
    // box. Only now, so which lines share an allocation (and so the drawing)
    // never depends on covers, each allocation grows to hold its words' cover
    // rectangles while the total stays within the budget; an allocation that
    // cannot grow paints its covers clipped to its bounds.
    for (auto &block : result)
    {
        auto grown = block.bounds;
        for (const auto line : block.lines)
            for (std::size_t w = 0; w < source.lines[line].words.size(); ++w)
            {
                const auto &word = source.lines[line].words[w];
                if (word.ink_cover && word.has_colors && word_is_drawn(source, line, w))
                    grown = united(grown, cover_rectangle(word));
            }
        const auto extra = area(grown) - area(block.bounds);
        if (extra && grown.width <= 8192 && grown.height <= 8192 && pixels + extra <= maximum_source_batch_pixels)
        {
            pixels += extra;
            block.bounds = grown;
        }
    }
    return result;
}
} // namespace okuread::reading_fixture
