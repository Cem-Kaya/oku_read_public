#pragma once
#include "reading_blocks.hpp"
#include <cwctype>
#include <optional>
#include <string>
#include <unordered_set>

namespace okuread::reading_fixture
{
// Read document text from the SAME reading groups as the native accessibility
// view (reading_blocks over the exported source lines): one paragraph per
// group, its visual rows joined by spaces, so a sentence split over rows reads
// as one sentence in the document and in the stock Text element alike.
// Accepted words that have no native position (budget, invalid box) keep
// today's detector-line form after the groups of their monitor, so the
// document still holds every accepted word exactly once. A silent second
// recognition (ReadingBlock::silent) is read once, through the word whose
// ink it repeats, exactly as in the accessibility view.
struct DocumentWord
{
    std::uint32_t origin{};
    unsigned line{};
    std::wstring text;
};
struct DocumentPage
{
    SourceBox monitor;
    std::vector<DocumentWord> words; // accepted (readable) words, snapshot order
};

// Rows of a group joined into one paragraph. A row that ends in a hyphen
// before a lower-case continuation ("Mash-" + "ups") joins without a space.
inline std::wstring paragraph_text(std::wstring_view block)
{
    std::wstring text;
    std::size_t start{};
    while (start <= block.size())
    {
        const auto end = block.find(L'\n', start);
        const auto row = block.substr(start, end == std::wstring_view::npos ? std::wstring_view::npos : end - start);
        if (!text.empty() && !row.empty())
        {
            if (!(text.back() == L'-' && std::iswlower(row.front())))
                text += L' ';
        }
        text += row;
        if (end == std::wstring_view::npos)
            break;
        start = end + 1;
    }
    return text;
}

inline std::wstring block_reading_text(const SourceLines &batch, const std::vector<DocumentPage> &pages)
{
    const auto blocks = batch.lines.empty() ? std::vector<ReadingBlock>{} : reading_blocks(batch);
    std::unordered_set<std::uint32_t> placed;
    for (const auto &line : batch.lines)
        for (const auto &word : line.words)
            placed.insert(word.origin);
    std::wstring text;
    for (std::size_t i = 0; i < pages.size(); ++i)
    {
        const auto &page = pages[i];
        text += L"Monitor " + std::to_wstring(i + 1) + L"\n";
        bool any{};
        for (const auto &block : blocks)
        {
            if (!same_monitor(batch.lines[block.lines.front()].monitor, page.monitor))
                continue;
            if (any)
                text += L'\n';
            text += paragraph_text(block.text);
            any = true;
        }
        std::optional<unsigned> line;
        for (const auto &word : page.words)
        {
            if (placed.contains(word.origin))
                continue;
            if (line && *line != word.line)
                text += L'\n';
            else if (line)
                text += L' ';
            else if (any)
                text += L'\n';
            text += word.text;
            line = word.line;
        }
        text += L"\n\n";
    }
    return text;
}
} // namespace okuread::reading_fixture
