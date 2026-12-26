#pragma once
// Packed recognizer rows, detector sheets and proposals: cases that every
// portable backend must answer alike.
#include "ocr_kernels.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

template <class Context, class Check>
void packed_kernel_cases(const Context& ctx, const okuread::gpu_ocr::OcrKernels& kernels, const Check& check,
                         const std::string& tag) {
    using namespace okuread::gpu_ocr;
    using Floats = std::vector<float>;
    const auto refused = [](const auto& call) {
        try {
            call();
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    const auto close = [](float a, float b) { return std::abs(a - b) < 1e-5f; };

    constexpr int w = 160, h = 96;
    std::vector<std::uint32_t> pixels(w * h);
    for (int i = 0; i < w * h; ++i) pixels[i] = 0xff000000u | (static_cast<std::uint32_t>(i) * 2654435761u >> 8);
    // A flat dark plate whose label is normalized. Noise around it is not.
    for (int y = 40; y < 60; ++y)
        for (int x = 4; x < 84; ++x) pixels[y * w + x] = y > 46 && y < 54 && x % 6 < 2 ? 0xfff0f0f0u : 0xff201812u;
    const auto page = ctx.create_storage_buffer(pixels.size() * 4);
    page.upload(pixels.data(), pixels.size() * 4);
    const auto read = [](const auto& buffer, std::size_t count) {
        Floats values(count);
        if constexpr (requires { buffer.download(values.data(), count * sizeof(float)); })
            buffer.download(values.data(), count * sizeof(float));
        else
            std::copy_n(buffer.handle(), count, values.data());
        return values;
    };

    const PrivacyBuffer hidden = kernels.upload_privacy({});

    // Three labels that share the first row and one alone in the second must
    // read like four rows of their own, with neutral grey in between.
    constexpr int row_w = 512, plane = 48 * row_w;
    std::array<DetectQuad, 4> labels{};
    const auto place = [&](int i, float x, float y, float width, float height, float slant, int valid) {
        labels[i].xy = {x, y, x + width, y + slant, x + width, y + height + slant, x, y + height};
        labels[i].valid_width = valid;
    };
    place(0, 5, 6, 60, 18, 0, 160);
    place(1, 6, 42, 72, 14, 0, 246);
    place(2, 80, 10, 40, 20, 4, 58);
    place(3, 30, 66, 90, 24, 0, 480);
    const auto single = ctx.create_storage_buffer(3 * plane * sizeof(float));
    std::array<Floats, 4> alone;
    for (int i = 0; i < 4; ++i) {
        kernels.rectify_batch(page, w, h, hidden, kernels.upload_quads(labels), i, 1, row_w, true, single, nullptr);
        alone[i] = read(single, 3 * plane);
    }
    auto records = labels;
    records[1].column = 176;
    records[2].column = 440;
    records[0].row_slots = 3;
    records[1].row_first = 3;
    records[1].row_slots = 1;
    const auto rows = ctx.create_storage_buffer(2 * 3 * plane * sizeof(float));
    kernels.rectify_batch(page, w, h, hidden, kernels.upload_quads(records), 0, 2, row_w, true, rows, nullptr);
    const auto packed = read(rows, 2 * 3 * plane);
    bool same = true, grey = true;
    for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < 48; ++y) {
            const auto at = [&](const Floats& values, int row, int x) { return values[(row * 3 + c) * plane + y * row_w + x]; };
            for (int i = 0; i < 3; ++i) {
                const int end = i < 2 ? records[i + 1].column : row_w;
                for (int x = records[i].column; x < end; ++x) {
                    const int own = x - records[i].column;
                    same = same && close(at(packed, 0, x), at(alone[i], 0, own));
                    if (own >= labels[i].valid_width) grey = grey && close(at(packed, 0, x), 0.0f);
                }
            }
            for (int x = 0; x < row_w; ++x) same = same && close(at(packed, 1, x), at(alone[3], 0, x));
        }
    }
    check(same, tag + ": labels of a shared row match rows of their own");
    check(grey, tag + ": a shared row is grey between its labels");
    auto wrong = records;
    wrong[2].column = 176;
    check(refused([&] { kernels.rectify_batch(page, w, h, hidden, kernels.upload_quads(wrong), 0, 1, row_w, true, single, nullptr); }),
          tag + ": refuses labels that start at the same column");
    wrong = records;
    wrong[1].row_first = 4;
    check(refused([&] { kernels.rectify_batch(page, w, h, hidden, kernels.upload_quads(wrong), 0, 2, row_w, true, rows, nullptr); }),
          tag + ": refuses a row beyond the labels");

    // Patches of a sheet match tiles of their own. Clear ground is zero, and
    // nothing outside a patch changes.
    constexpr int sheet_w = 128, sheet_h = 96, patch_w = 64, patch_h = 32;
    const auto sheet = ctx.create_storage_buffer(3 * sheet_w * sheet_h * sizeof(float));
    const Floats marks(3 * sheet_w * sheet_h, 7.0f);
    sheet.upload(marks.data(), marks.size() * sizeof(float));
    const auto patch = ctx.create_storage_buffer(3 * patch_w * patch_h * sizeof(float));
    using Outside = DetectInput::Outside;
    std::array<DetectInput, 3> parts{};
    parts[0] = {{0, 0, 96, 96}, 1, 1, 96, 96, &sheet, 0, sheet_w, sheet_h, 0, 0, Outside::clear};
    parts[1] = {{10, 12, 40, 30}, 1, 1, patch_w, patch_h, &sheet, 0, sheet_w, sheet_h, 8, 4, Outside::white};
    parts[2] = {{100, 60, 40, 24}, 2, 1, patch_w, patch_h, &sheet, 0, sheet_w, sheet_h, 40, 56, Outside::edge};
    kernels.normalize_detect_batch(page, w, h, hidden, std::span(parts).first(1));
    kernels.normalize_detect_batch(page, w, h, hidden, std::span(parts).subspan(1));
    const auto whole = read(sheet, marks.size());
    std::array<Floats, 2> own;
    for (int i = 0; i < 2; ++i) {
        std::array<DetectInput, 1> tile{parts[i + 1]};
        tile[0].out_tensor = &patch;
        tile[0].tensor_w = tile[0].tensor_h = tile[0].x = tile[0].y = 0;
        kernels.normalize_detect_batch(page, w, h, hidden, tile);
        own[i] = read(patch, 3 * patch_w * patch_h);
    }
    bool matches = true, untouched = true, repeats = true;
    for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < sheet_h; ++y) {
            for (int x = 0; x < sheet_w; ++x) {
                float expected = x < 96 ? 0.0f : 7.0f;
                for (int i = 0; i < 2; ++i) {
                    const int px = x - parts[i + 1].x, py = y - parts[i + 1].y;
                    if (px >= 0 && py >= 0 && px < patch_w && py < patch_h)
                        expected = own[i][(c * patch_h + py) * patch_w + px];
                }
                const bool okay = close(whole[(c * sheet_h + y) * sheet_w + x], expected);
                (expected == 0.0f || expected == 7.0f ? untouched : matches) &= okay;
            }
        }
        // Beyond the 40x24 region, its last pixels repeat.
        for (int y = 0; y < patch_h; ++y)
            repeats = repeats && close(own[1][(c * patch_h + y) * patch_w + patch_w - 1],
                                       own[1][(c * patch_h + y) * patch_w + 40]);
        for (int x = 0; x < patch_w; ++x)
            repeats = repeats && close(own[1][(c * patch_h + patch_h - 1) * patch_w + x],
                                       own[1][(c * patch_h + 24) * patch_w + x]);
    }
    check(matches, tag + ": patches of a sheet match tiles of their own");
    check(untouched, tag + ": a sheet stays clear between its patches");
    check(repeats, tag + ": a patch repeats the edge of its region");

    // Proposals keep faint and tiny regions, join diagonal neighbours and
    // leave out regions beyond the content.
    constexpr int map_w = 96, map_h = 64;
    Floats map(map_w * map_h, 0.05f);
    const auto fill = [&](Rect r, float value) {
        for (int y = r.y; y < r.y + r.height; ++y)
            for (int x = r.x; x < r.x + r.width; ++x) map[y * map_w + x] = value;
    };
    fill({4, 6, 40, 9}, 0.9f);
    fill({60, 20, 2, 1}, 0.12f);
    fill({10, 30, 5, 5}, 0.3f);
    fill({15, 35, 4, 6}, 0.3f);
    fill({90, 50, 6, 6}, 0.9f); // starts at the edge of the content
    const auto maps = ctx.create_storage_buffer(map.size() * sizeof(float));
    maps.upload(map.data(), map.size() * sizeof(float));
    const std::array<DetectPostJob, 1> jobs{{{&maps, map_w, map_h, 90, map_h}}};
    auto found = kernels.propose_batch(jobs, 0.1f, 16).at(0);
    std::sort(found.boxes.begin(), found.boxes.end(), [](const Rect& a, const Rect& b) { return a.y < b.y; });
    const std::array<Rect, 3> expected{{{4, 6, 40, 9}, {60, 20, 2, 1}, {10, 30, 9, 11}}};
    const auto equal = [](const Rect& a, const Rect& b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    };
    check(!found.overflow && !found.invalid_probability &&
              std::equal(found.boxes.begin(), found.boxes.end(), expected.begin(), expected.end(), equal),
          tag + ": proposals box every region of the content");
    found = kernels.propose_batch(jobs, 0.1f, 2).at(0);
    check(found.overflow && found.boxes.size() == 2, tag + ": proposals report regions that did not fit");
    check(kernels.propose_batch(jobs, 0.2f, 16).at(0).boxes.size() == 2, tag + ": proposals use the caller's threshold");
    map[5 * map_w + 5] = std::numeric_limits<float>::quiet_NaN();
    maps.upload(map.data(), map.size() * sizeof(float));
    check(kernels.propose_batch(jobs, 0.1f, 16).at(0).invalid_probability, tag + ": proposals report an invalid map");
    check(refused([&] { (void)kernels.propose_batch(jobs, 0.0f, 16); }), tag + ": proposals refuse a zero threshold");
}
