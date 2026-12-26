#pragma once
#include "source_line.hpp"
#include <algorithm>
#include <cmath>

namespace okuread::reading_fixture
{
// Test-only bounded batch. Every line retains its own monitor and physical
// boxes; widely separated displays never allocate a virtual-desktop bitmap.
constexpr std::uint32_t source_lines_magic = 0x32534c4f;        // OLS2
constexpr std::uint32_t styled_source_lines_magic = 0x33534c4f; // OLS3: original per-word palette
constexpr std::uint32_t readable_source_lines_magic = 0x34534c4f; // OLS4: independent drawing eligibility
constexpr std::uint32_t projected_source_lines_magic = 0x35534c4f; // OLS5: independent fractional drawing quad
constexpr std::uint32_t styled_projected_source_lines_magic = 0x36534c4f; // OLS6: stroke weight & matched outline
constexpr std::size_t maximum_source_lines = 512, maximum_source_batch_bytes = 1048576;
constexpr std::size_t maximum_source_batch_words = 2048, maximum_source_batch_characters = 65536;
constexpr std::uint64_t maximum_source_batch_pixels = 4194304;
// Round 8: the ink-cover trailer has its own budget after the lines.
constexpr std::size_t maximum_source_batch_wire_bytes = maximum_source_batch_bytes + maximum_ink_cover_trailer;
struct SourceLines
{
    std::vector<SourceLine> lines;
    void validate() const
    {
        if (lines.empty() || lines.size() > maximum_source_lines)
            throw std::runtime_error("Invalid native line batch count.");
        std::vector<SourceBox> bounds;
        bounds.reserve(lines.size());
        std::uint64_t pixels{}, characters{}, words{};
        for (std::size_t i = 0; i < lines.size(); ++i)
        {
            const auto &line = lines[i];
            line.validate();
            const auto b = line.bounds();
            pixels += std::uint64_t(b.width) * b.height;
            characters += line.text().size();
            words += line.words.size();
            for (std::size_t j = 0; j < i; ++j)
            {
                // Disjoint lines cannot have overlapping words. Intersecting
                // lines still need the exact check, including interior gaps.
                const auto &other_line = bounds[j];
                if (b.y >= other_line.bottom() || other_line.y >= b.bottom() ||
                    b.x >= other_line.right() || other_line.x >= b.right())
                    continue;
                for (const auto &a : line.words)
                    for (const auto &other : lines[j].words)
                    {
                        const auto &c = other.box;
                        if (a.box.x < c.right() && c.x < a.box.right() && a.box.y < c.bottom() && c.y < a.box.bottom())
                            throw std::runtime_error("Overlapping native source words.");
                    }
            }
            bounds.push_back(b);
        }
        if (pixels > maximum_source_batch_pixels || characters > maximum_source_batch_characters ||
            words > maximum_source_batch_words)
            throw std::runtime_error("Native line batch exceeds its resource budget.");
    }
};
inline std::vector<std::byte> encode_source_lines(const SourceLines &batch)
{
    batch.validate();
    std::vector<std::byte> bytes;
    bytes.reserve(8 + 128 * batch.lines.size());
    const auto append = [&](const auto &value) {
        const auto *p = reinterpret_cast<const std::byte *>(&value);
        bytes.insert(bytes.end(), p, p + sizeof(value));
    };
    const bool independent = std::any_of(batch.lines.begin(), batch.lines.end(), [](const auto &line) {
        return std::any_of(line.words.begin(), line.words.end(), [](const auto &word) { return !word.can_draw() || word.is_approximate(); });
    });
    // A displaced or clipped best-effort drawing's source box travels in the
    // otherwise unused quad slots of a quad-less approximate word (projected
    // format only).
    const auto carries_reading_box = [](const SourceWord &word) {
        return word.is_approximate() && !word.has_quad && word.reading_box.width > 0 && word.reading_box.height > 0;
    };
    // So does the detector's direction for a word that no pass measured.
    const auto carries_reading_axis = [](const SourceWord &word) { return !word.has_quad && word.reading_axis[2] > 0; };
    const bool projected = std::any_of(batch.lines.begin(), batch.lines.end(), [&](const auto &line) {
        return std::any_of(line.words.begin(), line.words.end(),
                           [&](const auto &word) { return word.has_quad || word.letters.count || carries_reading_box(word) || carries_reading_axis(word); });
    });
    const bool styled = std::any_of(batch.lines.begin(), batch.lines.end(), [](const auto &line) {
        return std::any_of(line.words.begin(), line.words.end(), [](const auto &word) { return word.has_style(); });
    });
    append(styled ? styled_projected_source_lines_magic : projected ? projected_source_lines_magic : independent ? readable_source_lines_magic : styled_source_lines_magic);
    append(static_cast<std::uint32_t>(batch.lines.size()));
    for (const auto &line : batch.lines)
    {
        const auto offset = bytes.size();
        append(std::uint32_t{});
        detail::append_valid_source_line(bytes, line);
        const auto length = static_cast<std::uint32_t>(bytes.size() - offset - sizeof(std::uint32_t));
        std::memcpy(bytes.data() + offset, &length, sizeof(length));
        for (const auto &word : line.words)
        {
            append((word.has_colors ? 1U : 0U) | (word.flat_paper ? 2U : 0U));
            append(word.foreground);
            append(word.background);
            if (independent || projected || styled)
                append(static_cast<std::uint32_t>(word.drawing));
            if (projected || styled)
            {
                // Bit 0: a quad. Bit 1: letter bands. Bit 2: the bands come from a grown core.
                append((word.has_quad ? 1U : 0U) | (word.letters.count ? 2U : 0U) |
                       (word.letters.count && word.seeded_bands ? 4U : 0U));
                auto quad = word.quad;
                if (carries_reading_box(word))
                    quad = {static_cast<float>(word.reading_box.x), static_cast<float>(word.reading_box.y),
                            static_cast<float>(word.reading_box.width), static_cast<float>(word.reading_box.height), 0, 0, 0, 0};
                if (carries_reading_axis(word))
                    std::copy(word.reading_axis.begin(), word.reading_axis.end(), quad.begin() + 4);
                for (const auto value : quad)
                    append(value);
                for(unsigned i=0;i<word.letters.count;++i)append(word.letters.values[i]);
            }
            if (styled)
            {
                const std::uint32_t packed = static_cast<std::uint32_t>(word.weight_tier & 3U) |
                                             (word.has_outline ? 4U : 0U) |
                                             (static_cast<std::uint32_t>(word.outline_width & 7U) << 3) |
                                             ((word.outline & 0xffffffU) << 8);
                append(packed);
            }
        }
    }
    if (bytes.size() > maximum_source_batch_bytes)
        throw std::runtime_error("Native source batch packet exceeds its bound.");
    // Round 8 (decision 0026 amended): InkCover::magic, then one entry per word
    // in batch order, while the trailer budget lasts. Round 9: OIC2 records
    // carry their rectangle's offset from the word box and an optional fill.
    const bool covers = std::any_of(batch.lines.begin(), batch.lines.end(), [](const auto &line) {
        return std::any_of(line.words.begin(), line.words.end(), [](const auto &word) { return bool(word.ink_cover); });
    });
    if (covers)
    {
        std::size_t total{};
        for (const auto &line : batch.lines)
            total += line.words.size();
        std::size_t budget = maximum_ink_cover_trailer - 4 - 4 * total;
        append(InkCover::magic);
        for (const auto &line : batch.lines)
            for (const auto &word : line.words)
            {
                const bool fits = word.ink_cover && word.ink_cover->encoded_bytes() <= budget;
                if (fits)
                    budget -= word.ink_cover->encoded_bytes();
                append_ink_cover_entry(bytes, fits ? word.ink_cover.get() : nullptr);
            }
    }
    return bytes;
}
inline SourceLines decode_source_lines(std::span<const std::byte> bytes)
{
    if (bytes.size() > maximum_source_batch_wire_bytes)
        throw std::runtime_error("Native source batch packet exceeds its bound.");
    const auto read = [&]() {
        if (bytes.size() < 4)
            throw std::runtime_error("Truncated native source batch.");
        std::uint32_t value;
        std::memcpy(&value, bytes.data(), 4);
        bytes = bytes.subspan(4);
        return value;
    };
    const auto magic = read();
    if (magic != source_lines_magic && magic != styled_source_lines_magic && magic != readable_source_lines_magic &&
        magic != projected_source_lines_magic && magic != styled_projected_source_lines_magic)
        throw std::runtime_error("Invalid native source batch header.");
    SourceLines batch;
    const auto count = read();
    if (!count || count > maximum_source_lines)
        throw std::runtime_error("Invalid native source batch count.");
    for (unsigned i = 0; i < count; ++i)
    {
        const auto length = read();
        if (length > 16384 || length > bytes.size())
            throw std::runtime_error("Invalid native source batch line.");
        batch.lines.push_back(decode_source_line(bytes.first(length)));
        bytes = bytes.subspan(length);
        if (magic != source_lines_magic)
            for (auto &word : batch.lines.back().words)
            {
                const auto flags = read();
                word.foreground = read();
                word.background = read();
                if (flags > 3 || word.foreground > 0xffffff || word.background > 0xffffff)
                    throw std::runtime_error("Invalid native source palette.");
                word.has_colors = (flags & 1U) != 0;
                word.flat_paper = (flags & 2U) != 0;
                if (magic == readable_source_lines_magic || magic == projected_source_lines_magic ||
                    magic == styled_projected_source_lines_magic)
                {
                    const auto drawing = read();
                    if (drawing > 5)
                        throw std::runtime_error("Invalid native drawing eligibility.");
                    word.drawing = static_cast<SourceWord::Drawing>(drawing);
                }
                if (magic == projected_source_lines_magic || magic == styled_projected_source_lines_magic)
                {
                    const auto present = read();
                    if (present > 7 || ((present & 4U) && !(present & 2U)) ||
                        ((present & 3U)==2 && word.drawing!=SourceWord::Drawing::approximate))
                        throw std::runtime_error("Invalid native drawing geometry flags.");
                    word.has_quad = (present & 1U)!=0;
                    for (auto &value : word.quad)
                    {
                        const auto bits = read();
                        std::memcpy(&value, &bits, sizeof(value));
                    }
                    if (!word.has_quad && word.quad[6] != 0)
                    {
                        const auto bounded = [](float v) { return std::isfinite(v) && std::abs(v) <= 65536.F; };
                        std::copy_n(word.quad.begin() + 4, 3, word.reading_axis.begin());
                        if (!std::all_of(word.reading_axis.begin(), word.reading_axis.end(), bounded) || word.reading_axis[2] < 0 ||
                            (word.reading_axis[0] == 0 && word.reading_axis[1] == 0) || word.can_draw() != word.is_approximate())
                            throw std::runtime_error("Invalid native reading direction.");
                        word.quad[4] = word.quad[5] = word.quad[6] = 0;
                    }
                    if (!word.has_quad && word.is_approximate() && (word.quad[2] != 0 || word.quad[3] != 0))
                    {
                        const auto whole = [](float v) {
                            return std::isfinite(v) && v == std::floor(v) && std::abs(v) <= 1048576.F;
                        };
                        if (!std::all_of(word.quad.begin(), word.quad.begin() + 4, whole) ||
                            !std::all_of(word.quad.begin() + 4, word.quad.end(), [](float v) { return v == 0; }) ||
                            word.quad[2] < 1 || word.quad[3] < 1 || word.quad[2] > 30720 || word.quad[3] > 30720)
                            throw std::runtime_error("Invalid native reading position.");
                        word.reading_box = {static_cast<int>(word.quad[0]), static_cast<int>(word.quad[1]),
                                            static_cast<int>(word.quad[2]), static_cast<int>(word.quad[3])};
                        word.quad = {};
                    }
                    if (present & 2U) {
                        if (!simple_letter_run(word.text)) throw std::runtime_error("Invalid native letter run.");
                        word.seeded_bands=(present & 4U)!=0;
                        word.letters=read_letter_bands(static_cast<unsigned>(word.text.size()),[&] {
                            const auto bits=read(); LetterBand band; std::memcpy(&band,&bits,sizeof band); return band;
                        });
                    }
                }
                if (magic == styled_projected_source_lines_magic)
                {
                    const auto packed = read();
                    if ((packed & 0xc0U) != 0)
                        throw std::runtime_error("Invalid native source style.");
                    word.weight_tier = static_cast<std::uint8_t>(packed & 3U);
                    word.has_outline = (packed & 4U) != 0;
                    word.outline_width = static_cast<std::uint8_t>((packed >> 3) & 7U);
                    word.outline = (packed >> 8) & 0xffffffU;
                    if (word.has_outline ? (word.outline_width < 1 || word.outline_width > 4)
                                         : (word.outline_width != 0 || word.outline != 0))
                        throw std::runtime_error("Invalid native source style.");
                }
            }
    }
    if (bytes.size() >= 4)
    {
        std::uint32_t tag{};
        std::memcpy(&tag, bytes.data(), 4);
        if (tag == InkCover::magic)
        {
            std::size_t offset = 4;
            if (bytes.size() > maximum_ink_cover_trailer)
                throw std::runtime_error("Invalid native ink cover.");
            for (auto &line : batch.lines)
                for (auto &word : line.words)
                {
                    word.ink_cover = read_ink_cover_entry(bytes, offset);
                    if (word.ink_cover && !cover_within_reach(word, line.monitor))
                        throw std::runtime_error("Invalid native ink cover.");
                }
            bytes = bytes.subspan(offset);
        }
    }
    if (!bytes.empty())
        throw std::runtime_error("Unexpected native source batch bytes.");
    batch.validate();
    return batch;
}
} // namespace okuread::reading_fixture
