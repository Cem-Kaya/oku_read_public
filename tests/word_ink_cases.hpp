#pragma once
// Word measurement cases that every portable backend must answer alike.
#include "word_ink.hpp"
#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

// measure(pixels, width, height, frames) runs OcrKernels::measure_words.
template <class Measure, class Check>
void word_ink_cases(const Measure& measure, const Check& check, const std::string& tag) {
    using namespace okuread::gpu_ocr;
    constexpr int width = 96, height = 64;
    constexpr std::uint32_t paper = 0xffe0efffu, ink = 0xff301409u;
    std::vector<std::uint32_t> image(width * height, paper);
    const auto at = [&](int x, int y) -> std::uint32_t& { return image[y * width + x]; };

    // A 40x20 box with letters in rows 6 to 11, a dot in row 4 and ink of the
    // line above in row 0. The same word also runs down the page.
    const auto word = [&](const auto& pixel) {
        for (int column = 2; column < 38; ++column)
            for (int row = 6; row < 12; ++row)
                if (column % 4 < 2) pixel(column, row) = ink;
        pixel(10, 4) = pixel(20, 0) = ink;
    };
    word([&](int column, int row) -> std::uint32_t& { return at(8 + column, 8 + row); });
    word([&](int column, int row) -> std::uint32_t& { return at(89 - row, 12 + column); });

    // A small caption below a dark icon. Antialiased letters fill its box.
    for (int column = 0; column < 24; ++column) at(8 + column, 40) = 0xff203040u;
    for (int column = 1; column < 23; ++column)
        for (int row = 3; row < 9; ++row) at(8 + column, 40 + row) = column % 2 ? 0xff908a84u : ink;

    // Too little contrast for text.
    for (int column = 44; column < 60; column += 4) at(column, 50) = 0xffd0dfefu;

    const std::array<WordFrame, 6> frames{{
        {8, 8, 40, 0, 0, 20, 40, 20},
        {90, 12, 0, 40, -20, 0, 40, 20},
        {8, 40, 24, 0, 0, 12, 24, 12},
        {-4, 8, 40, 0, 0, 20, 40, 20}, // starts beyond the left edge
        {40, 44, 24, 0, 0, 12, 24, 12},
        {50, 30, 16, 0, 0, 8, 16, 8},
    }};
    const auto found = measure(image, width, height, frames);
    check(found.size() == frames.size(), tag + ": every word has a result");
    if (found.size() != frames.size()) return;
    const auto colored = [&](std::size_t i) { return found[i].ink == (ink & 0xffffffu) && found[i].paper == (paper & 0xffffffu); };
    for (const std::size_t i : {0, 1, 3})
        check(colored(i) && found[i].rows[0] == 0xfd1u && ink_rows(found[i], 20) == std::array{4, 12},
              tag + ": a word keeps its colors and its own rows in any direction, word " + std::to_string(i));
    check(colored(2) && found[2].rows[0] == 0x1f9u && ink_rows(found[2], 12) == std::array{3, 9},
          tag + ": a caption that touches an icon keeps its colors");
    for (const std::size_t i : {4, 5})
        check(!found[i].valid() && ink_rows(found[i], frames[i].rows) == std::array{0, 0},
              tag + ": a flat field has no ink, word " + std::to_string(i));

    // Every row has its own bit, past the 128 lanes of one shader group.
    constexpr int tall = 300;
    std::vector<std::uint32_t> column(64 * tall, paper);
    for (int row = 100; row < 200; ++row)
        for (int x = 8; x < 56; x += 8) column[row * 64 + x] = column[row * 64 + x + 1] = column[row * 64 + x + 2] = ink;
    const std::array<WordFrame, 1> large{{{0, 0, 64, 0, 0, tall, 64, tall}}};
    const auto letters = measure(column, 64, tall, large);
    check(letters.size() == 1 && letters[0].valid() && ink_rows(letters[0], tall) == std::array{100, 200},
          tag + ": a tall word is measured in full");

    check(measure(image, width, height, {}).empty(), tag + ": a page without words needs no pass");
    for (const auto& broken : std::array<WordFrame, 3>{{
             {0, 0, 40, 0, 0, 3, 40, 3}, {0, 0, 40, 0, 0, 20, 40, WordFrame::max_rows + 1},
             {std::numeric_limits<float>::quiet_NaN(), 0, 40, 0, 0, 20, 40, 20}}}) {
        bool refused = false;
        try {
            (void)measure(image, width, height, std::span(&broken, 1));
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        check(refused, tag + ": an unusable frame is refused");
    }

    // The box moves to its ink along its own sides.
    std::array<float, 8> quad{90, 12, 90, 52, 70, 52, 70, 12};
    const auto frame = word_frame(quad);
    check(frame.valid() && frame.columns == 40 && frame.rows == 20, tag + ": a frame follows the word");
    fit_height(quad, {4, 12}, 20);
    check(quad == std::array<float, 8>{86, 12, 86, 52, 78, 52, 78, 12}, tag + ": the box fits the ink height");
    const auto fitted = quad;
    fit_height(quad, {}, 20);
    check(quad == fitted, tag + ": a word without ink keeps its box");
}
