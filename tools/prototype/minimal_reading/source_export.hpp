#pragma once
// Test broker export only. Keep full readable text independent of visual
// eligibility; every missing source token has one numeric omission reason.
#include "source_lines.hpp"
#include "source_overlap.hpp"
#include "best_effort_source.hpp"
#include "snapshot.hpp"
#include <cmath>
#include <unordered_map>
#include <QStringView>

namespace okuread::reading_fixture
{
struct SourceCoverage
{
    unsigned monitors{}, recognized_words{}, displayed_words{}, displayed_lines{};
    unsigned uncertain_words{}, geometry_words{}, ink_words{}, curved_words{}, rotated_words{};
    unsigned unsupported_token_words{}, invalid_box_words{}, overlap_words{}, budget_words{};
    unsigned reading_only_words{}, reading_only_ink_words{}, reading_only_curved_words{}, reading_only_rotated_words{};
    unsigned omitted_words() const
    {
        return uncertain_words + geometry_words + ink_words + curved_words + rotated_words + unsupported_token_words +
               invalid_box_words + overlap_words + budget_words;
    }
    void validate() const
    {
        if (!monitors || monitors > 32 || recognized_words > 65536 ||
            displayed_words + omitted_words() != recognized_words || displayed_words > maximum_source_batch_words ||
            displayed_lines > maximum_source_lines || reading_only_words > displayed_words ||
            reading_only_words != reading_only_ink_words + reading_only_curved_words + reading_only_rotated_words)
            throw std::runtime_error("Invalid native coverage accounting.");
    }
};
struct SourceExport
{
    SourceLines batch;
    SourceCoverage coverage;
};
inline SourceExport export_source_lines(const prototype::Snapshot &snapshot, SourceCoverage *target_counts = nullptr,
                                       const QString &target = {}, bool retain_readable = false, bool best_effort = false)
{
    SourceExport result;
    auto &counts = result.coverage;
    counts.monitors = static_cast<unsigned>(snapshot.pages.size());
    if (target_counts)
    {
        if (target.isEmpty())
            throw std::runtime_error("Native target tracing requires an explicit token.");
        *target_counts = {};
        target_counts->monitors = counts.monitors;
    }
    const auto note = [&](const QString &text, unsigned SourceCoverage::*field, int delta = 1) {
        if (!target_counts)
            return;
        qsizetype first{}, last = text.size();
        while (first < last && text[first].isPunct())
            ++first;
        while (last > first && text[last - 1].isPunct())
            --last;
        if (QStringView(text).mid(first, last - first).compare(QStringView(target), Qt::CaseInsensitive) == 0)
        {
            const auto next=std::int64_t(target_counts->*field)+delta;
            if(next<0)throw std::runtime_error("Invalid native target coverage adjustment.");
            target_counts->*field=static_cast<unsigned>(next);
        }
    };
    const auto note_native = [&](const SourceWord &word, unsigned SourceCoverage::*field, int delta = 1) {
        if (target_counts)
            note(QString::fromStdWString(word.text), field, delta);
    };
    std::vector<std::vector<SourceLine>> pages(snapshot.pages.size());
    std::vector<ApproximateCandidate> approximations;
    std::unordered_set<std::uint32_t> redundant_fragments;
    std::size_t candidates{};
    for (std::size_t page_index = 0; page_index < snapshot.pages.size(); ++page_index)
    {
        const auto &page = snapshot.pages[page_index];
        const SourceBox monitor{page.desktop.x, page.desktop.y, page.desktop.width, page.desktop.height};
        std::vector<std::pair<unsigned, std::vector<SourceWord>>> grouped;
        std::unordered_map<unsigned, std::size_t> group_indices;
        group_indices.reserve(std::min<std::size_t>(page.words.size(), 32769));
        for (const auto &word : page.words)
        {
            ++counts.recognized_words;
            note(word.text, &SourceCoverage::recognized_words);
            if (!word.can_read())
            {
                ++counts.uncertain_words;
                note(word.text, &SourceCoverage::uncertain_words);
                continue;
            }
            if (!word.geometry_valid && !retain_readable)
            {
                ++counts.geometry_words;
                note(word.text, &SourceCoverage::geometry_words);
                continue;
            }
            SourceWord::Drawing drawing{SourceWord::Drawing::replace};
            if (!word.geometry_valid || !word.ink_fitted)
            {
                if (!retain_readable)
                {
                    ++counts.ink_words;
                    note(word.text, &SourceCoverage::ink_words);
                    continue;
                }
                drawing = SourceWord::Drawing::unfitted_ink;
            }
            else if (word.from_curve)
            {
                if (!retain_readable)
                {
                    ++counts.curved_words;
                    note(word.text, &SourceCoverage::curved_words);
                    continue;
                }
                drawing = SourceWord::Drawing::curved;
            }
            else if (std::abs(word.quad[3] - word.quad[1]) > 2 || std::abs(word.quad[7] - word.quad[5]) > 2)
            {
                if (!retain_readable)
                {
                    ++counts.rotated_words;
                    note(word.text, &SourceCoverage::rotated_words);
                    continue;
                }
                drawing = SourceWord::Drawing::tilted;
            }
            if (std::any_of(word.text.begin(), word.text.end(), [](QChar c) { return c.isSpace(); }))
            {
                ++counts.unsupported_token_words;
                note(word.text, &SourceCoverage::unsupported_token_words);
                continue;
            }
            const auto bounds = word.bounds();
            // Match renderer.cpp's pinned half-open pixel-centre coverage.
            // floor(left)/ceil(right) unnecessarily enlarges fractional boxes
            // and then stretches small glyphs into the invented extra pixels.
            const auto x = static_cast<int>(std::ceil(bounds.left() - .5)),
                       y = static_cast<int>(std::ceil(bounds.top() - .5));
            SourceWord native{{monitor.x + x, monitor.y + y, static_cast<int>(std::ceil(bounds.right() - .5)) - x,
                               static_cast<int>(std::ceil(bounds.bottom() - .5)) - y},
                              word.text.toStdWString()};
            native.has_colors = word.has_colors;
            native.flat_paper = word.flat_paper;
            // Round 8: the mask was measured on this very box (pipeline.cpp);
            // round 9: its rectangle is that box padded, inside the monitor.
            if (word.ink_cover && word.has_colors && word.ink_cover->box_width == native.box.width && word.ink_cover->box_height == native.box.height)
            {
                native.ink_cover = word.ink_cover;
                if (!cover_within_reach(native, monitor))
                    native.ink_cover.reset();
            }
            native.drawing = drawing;
            native.origin = counts.recognized_words-1;
            if (retain_readable && word.geometry_valid && word.ink_fitted)
            {
                for (unsigned i = 0; i < 4; ++i)
                {
                    native.quad[2*i] = word.quad[2*i] - static_cast<float>(x);
                    native.quad[2*i+1] = word.quad[2*i+1] - static_cast<float>(y);
                }
                native.has_quad = source_projection(native.quad, native.box.width, native.box.height).has_value();
                if (native.has_quad) { native.letters=word.letters; native.seeded_bands=word.seeded_bands; }
                if (!native.has_quad)
                {
                    // Keep positioned reading even if the four-corner ink
                    // mapping cannot be rendered safely.
                    native.quad = {};
                    native.drawing = SourceWord::Drawing::unfitted_ink;
                }
            }
            native.foreground = word.colors.foreground.rgb() & 0xffffffU;
            native.background = word.colors.background.rgb() & 0xffffffU;
            native.weight_tier = word.weight_tier;
            if (native.has_colors && word.has_outline && word.outline_width >= 1 && word.outline_width <= 4)
            {
                native.has_outline = true;
                native.outline_width = word.outline_width;
                native.outline = word.outline & 0xffffffU;
            }
            auto approximate=retain_readable && best_effort && approximations.size()<maximum_approximate_candidates ? approximate_candidate(native,monitor,word.line,word.from_curve,word.confidence) : std::nullopt;
            try
            {
                SourceLine{monitor, {native}}.validate();
            }
            catch (const std::exception &)
            {
                if(approximate){approximate->invalid_original=true;approximations.push_back(std::move(*approximate));}
                ++counts.invalid_box_words;
                note(word.text, &SourceCoverage::invalid_box_words);
                continue;
            }
            if(approximate)approximations.push_back(std::move(*approximate));
            const auto [found, inserted] = group_indices.emplace(word.line, grouped.size());
            if (inserted)
                grouped.push_back({word.line, {}});
            grouped[found->second].second.push_back(std::move(native));
        }
        for (auto &entry : grouped)
        {
            auto &words = entry.second;
            std::stable_sort(words.begin(), words.end(),
                             [](const auto &a, const auto &b) { return a.box.x < b.box.x; });
            SourceLine current{monitor, {}};
            const auto commit = [&]() {
                if (!current.words.empty())
                {
                    pages[page_index].push_back(std::move(current));
                    ++candidates;
                }
                current = {monitor, {}};
            };
            for (auto &word : words)
            {
                auto next = current;
                next.words.push_back(word);
                try
                {
                    next.validate();
                }
                catch (const std::exception &)
                {
                    // A long, tall or conflicting line must not discard all
                    // its other valid tokens. Retain bounded smaller groups.
                    commit();
                    next = {monitor, {word}};
                }
                current = std::move(next);
            }
            commit();
        }
    }
    std::vector<SourceBox> accepted_boxes;
    std::vector<const SourceWord*> neighbour_words;
    std::vector<SourceBox> neighbour_boxes;bool rescue_bounded=true;
    bool any_styled{};
    for(const auto &page:pages)for(const auto &line:page)for(const auto &word:line.words)any_styled=any_styled || word.has_style();
    const std::uint64_t word_overhead=any_styled?76:72;
    std::uint64_t candidate_pixels{},candidate_characters{},candidate_words{},candidate_bytes=8;
    for(const auto &page:pages)for(const auto &line:page) {
        const auto b=line.bounds();candidate_pixels+=std::uint64_t(b.width)*b.height;
        candidate_characters+=line.text().size();candidate_words+=line.words.size();candidate_bytes+=28;
        for(const auto &word:line.words) {
            candidate_bytes+=word_overhead+2*word.text.size()+4*word.letters.count;
            if(neighbour_boxes.size()<maximum_source_batch_words*2){neighbour_boxes.push_back(word.box);neighbour_words.push_back(&word);}
            else rescue_bounded=false;
        }
    }
    const bool all_candidates_fit=candidates<=maximum_source_lines && candidate_words<=maximum_source_batch_words &&
        candidate_pixels<=maximum_source_batch_pixels && candidate_characters<=maximum_source_batch_characters && candidate_bytes<=maximum_source_batch_bytes;
    std::uint64_t pixels{}, characters{}, packet_bytes{8};
    for (std::size_t row = 0; row < candidates; ++row)
    {
        bool any{};
        for (const auto &page : pages)
        {
            if (row >= page.size())
                continue;
            any = true;
            const auto &candidate = page[row];
            if (result.batch.lines.size() == maximum_source_lines ||
                counts.displayed_words == maximum_source_batch_words || pixels == maximum_source_batch_pixels ||
                characters == maximum_source_batch_characters)
            {
                counts.budget_words += static_cast<unsigned>(candidate.words.size());
                for (const auto &word : candidate.words)
                    note_native(word, &SourceCoverage::budget_words);
                continue;
            }
            SourceLine selected{candidate.monitor, {}};
            std::int64_t common_top=candidate.monitor.y,common_bottom=candidate.monitor.bottom();
            for (const auto &word : candidate.words)
            {
                common_top=std::max(common_top,std::int64_t(word.box.y));
                common_bottom=std::min(common_bottom,word.box.bottom());
            }
            for (const auto &word : candidate.words)
            {
                if(retain_readable && rescue_bounded && all_candidates_fit && !word.can_draw() && word.text.size()<=2 &&
                    isolated_fitted_word_covers_reading_fragment(word,neighbour_words)) {
                    redundant_fragments.insert(word.origin);
                    ++counts.overlap_words;note_native(word,&SourceCoverage::overlap_words);continue;
                }
                if(retain_readable && rescue_bounded && all_candidates_fit && fitted_partial_reading(word,neighbour_words)) {
                    redundant_fragments.insert(word.origin);
                    ++counts.overlap_words;note_native(word,&SourceCoverage::overlap_words);continue;
                }
                const auto &box = word.box;
                const bool overlap = std::any_of(accepted_boxes.begin(), accepted_boxes.end(), [&](const auto &other) {
                    return box.x < other.right() && other.x < box.right() && box.y < other.bottom() &&
                           other.y < box.bottom();
                });
                if (overlap)
                {
                    if (const auto reading = retain_readable && rescue_bounded ? reading_overlap_fallback(word, accepted_boxes,common_top,common_bottom,neighbour_boxes) : std::nullopt)
                    {
                        selected.words.push_back(*reading);
                        common_top=std::max(common_top,std::int64_t(reading->box.y));
                        common_bottom=std::min(common_bottom,reading->box.bottom());
                    }
                    else
                    {
                        ++counts.overlap_words;
                        note_native(word, &SourceCoverage::overlap_words);
                    }
                }
                else
                    selected.words.push_back(word);
            }
            if (selected.words.empty())
                continue;
            const auto b = selected.bounds();
            const auto next_pixels = pixels + std::uint64_t(b.width) * b.height;
            const auto next_characters = characters + selected.text().size();
            std::uint64_t line_bytes{28};
            for (const auto &word : selected.words)
                // OLS5/OLS6 carry policy, presence, eight source coordinates and optional style.
                line_bytes += word_overhead + 2 * word.text.size() + 4 * word.letters.count;
            if (next_pixels > maximum_source_batch_pixels || next_characters > maximum_source_batch_characters ||
                counts.displayed_words + selected.words.size() > maximum_source_batch_words ||
                packet_bytes + line_bytes > maximum_source_batch_bytes)
            {
                counts.budget_words += static_cast<unsigned>(selected.words.size());
                for (const auto &word : selected.words)
                    note_native(word, &SourceCoverage::budget_words);
                continue;
            }
            for (const auto &word : selected.words)
                accepted_boxes.push_back(word.box);
            pixels = next_pixels;
            characters = next_characters;
            packet_bytes += line_bytes;
            counts.displayed_words += static_cast<unsigned>(selected.words.size());
            for (const auto &word : selected.words)
                if (!word.can_draw())
                {
                    ++counts.reading_only_words;
                    note_native(word, &SourceCoverage::reading_only_words);
                    auto reason = word.drawing == SourceWord::Drawing::unfitted_ink
                                      ? &SourceCoverage::reading_only_ink_words
                                      : word.drawing == SourceWord::Drawing::curved
                                            ? &SourceCoverage::reading_only_curved_words
                                            : &SourceCoverage::reading_only_rotated_words;
                    ++(counts.*reason);
                    note_native(word, reason);
                }
            if (target_counts)
            {
                const auto before = target_counts->displayed_words;
                for (const auto &word : selected.words)
                    note_native(word, &SourceCoverage::displayed_words);
                target_counts->displayed_lines += target_counts->displayed_words != before;
            }
            result.batch.lines.push_back(std::move(selected));
        }
        if (!any)
            break;
    }
    if(retain_readable && best_effort) {
        std::erase_if(approximations,[&](const auto& item){return redundant_fragments.contains(item.word.origin);});
        const auto completed=complete_approximate_drawing(result.batch,approximations,counts.budget_words==0);
        for(const auto& word:completed.promoted){
            auto reason=word.drawing==SourceWord::Drawing::unfitted_ink?&SourceCoverage::reading_only_ink_words:
                word.drawing==SourceWord::Drawing::curved?&SourceCoverage::reading_only_curved_words:&SourceCoverage::reading_only_rotated_words;
            --counts.reading_only_words;--(counts.*reason);
            note_native(word,&SourceCoverage::reading_only_words,-1);note_native(word,reason,-1);
        }
        for(const auto index:completed.added){
            const auto& item=approximations[index];auto reason=item.invalid_original?&SourceCoverage::invalid_box_words:&SourceCoverage::overlap_words;
            if(!(counts.*reason))throw std::runtime_error("Invalid approximate native coverage adjustment.");
            --(counts.*reason);++counts.displayed_words;note_native(item.word,reason,-1);
            const auto before=target_counts?target_counts->displayed_words:0;
            note_native(item.word,&SourceCoverage::displayed_words);
            if(target_counts && target_counts->displayed_words!=before)++target_counts->displayed_lines;
        }
    }
    counts.displayed_lines = static_cast<unsigned>(result.batch.lines.size());
    counts.validate();
    if (target_counts)
        target_counts->validate();
    if (!result.batch.lines.empty())
        result.batch.validate();
    return result;
}
} // namespace okuread::reading_fixture
