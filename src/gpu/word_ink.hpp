#pragma once
// Color and ink height of recognized words, measured in each word's own frame.
// The detector's box is about twice as tall as its letters. Reading order
// compares heights and gaps, so it needs the ink. A measured word keeps its
// place in the reading only. It gets no replacement or flat-paper authority.
// ocr_word_palette.comp and src/cpu/kernels.cpp produce the same WordInk.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace okuread::gpu_ocr {

// The origin, top edge and left edge of a word, sampled on a grid of pixels.
struct WordFrame {
    static constexpr int max_columns = 4096, max_rows = 512;
    float x{}, y{}, along_x{}, along_y{}, down_x{}, down_y{};
    int columns{}, rows{};
    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(along_x) && std::isfinite(along_y) &&
               std::isfinite(down_x) && std::isfinite(down_y) &&
               columns >= 2 && columns <= max_columns && rows >= 4 && rows <= max_rows;
    }
};

struct WordInk {
    std::uint32_t ink{}, paper{};
    std::array<std::uint32_t, WordFrame::max_rows / 32> rows{}; // a bit for every row with ink
    [[nodiscard]] bool valid() const noexcept { return ink != paper; }
};

[[nodiscard]] inline WordFrame word_frame(const std::array<float, 8>& q) noexcept {
    WordFrame f{q[0], q[1], q[2] - q[0], q[3] - q[1], q[6] - q[0], q[7] - q[1], 0, 0};
    const auto pixels = [](float a, float b, int limit) {
        const float length = std::hypot(a, b);
        return std::isfinite(length) ? static_cast<int>(std::lround(std::min(length, static_cast<float>(limit)))) : 0;
    };
    f.columns = pixels(f.along_x, f.along_y, WordFrame::max_columns);
    f.rows = pixels(f.down_x, f.down_y, WordFrame::max_rows);
    return f;
}

// The rows [first, last) of the word's own ink. Starts in the middle half of
// the frame and stops at blank rows taller than the gap below a dot or an
// accent, so ink of the lines above and below stays out. Empty without ink.
[[nodiscard]] inline std::array<int, 2> ink_rows(const WordInk& word, int rows) noexcept {
    const auto inked = [&](int row) { return (word.rows[row / 32] >> (row % 32) & 1u) != 0; };
    int first = rows / 4, last = rows - rows / 4;
    while (first < last && !inked(first)) ++first;
    while (last > first && !inked(last - 1)) --last;
    if (first == last) return {};
    const int gap = std::max(1, rows / 6);
    for (int y = first - 1; y >= 0 && y >= first - gap; --y) if (inked(y)) first = y;
    for (int y = last; y < rows && y < last + gap; ++y) if (inked(y)) last = y + 1;
    return {first, last};
}

// Moves the top and bottom edges of a word to its ink.
inline void fit_height(std::array<float, 8>& quad, std::array<int, 2> ink, int rows) noexcept {
    if (ink[0] >= ink[1] || ink[0] < 0 || ink[1] > rows) return;
    const float top = static_cast<float>(ink[0]) / static_cast<float>(rows);
    const float bottom = static_cast<float>(ink[1]) / static_cast<float>(rows);
    for (int i = 0; i < 4; ++i) {
        auto& upper = quad[i];
        auto& lower = quad[i < 2 ? i + 6 : i + 2];
        const float from = upper, side = lower - upper;
        upper = from + side * top;
        lower = from + side * bottom;
    }
}

} // namespace okuread::gpu_ocr
