#include "ocr_kernels.hpp"
#include <okuread/prototype/ocr_types.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace okuread::gpu_ocr {
bool can_normalize_label(const DetectQuad& quad) noexcept {
    if (quad.stack_cells < 0 || quad.stack_cells > 255) return false;
    prototype::gpu::Quad shared{};
    std::copy(quad.xy.begin(), quad.xy.end(), shared.xy);
    prototype::gpu::SetStackCells(shared, quad.stack_cells);
    return prototype::gpu::CanNormalizeLabel(shared);
}

void check_rows(std::span<const DetectQuad> quads) {
    const int count = static_cast<int>(quads.size());
    for (const auto& row : quads) {
        if (row.column < 0 || row.column >= prototype::gpu::pack_width || row.row_slots < 0 || row.row_first < 0 ||
            row.row_slots > count || row.row_first > count - row.row_slots)
            throw std::invalid_argument("Invalid recognizer row.");
        for (int s = 0; s < row.row_slots; ++s) {
            const auto& slot = quads[static_cast<std::size_t>(row.row_first + s)];
            // Quads of one row must not overlap. Kernels fill the space between them.
            if (s == 0 ? slot.column != 0 : slot.column <= quads[static_cast<std::size_t>(row.row_first + s) - 1].column)
                throw std::invalid_argument("Invalid recognizer row.");
        }
    }
}

CompactResult OcrKernels::compact_tokens(std::span<const float> row_probs,
                                         int steps, int classes,
                                         std::span<const int> row_ids,
                                         std::span<const float> row_scores,
                                         int valid_width, int crop_width,
                                         bool recover_spaces) {
    if (steps < 1 || classes < 1 ||
        row_probs.size() < static_cast<std::size_t>(steps) * static_cast<std::size_t>(classes)) {
        throw std::invalid_argument("Invalid CTC compaction inputs.");
    }
    std::vector<float> space(static_cast<std::size_t>(steps));
    for (std::size_t t = 0; t < space.size(); ++t) {
        space[t] = row_probs[(t + 1) * static_cast<std::size_t>(classes) - 1];
    }
    return compact_tokens(steps, classes, row_ids, row_scores, space, valid_width, crop_width, recover_spaces);
}

CompactResult OcrKernels::compact_tokens(int steps, int classes,
                                         std::span<const int> row_ids,
                                         std::span<const float> row_scores,
                                         std::span<const float> row_space_scores,
                                         int valid_width, int crop_width,
                                         bool recover_spaces) {
    CompactResult result;
    if (steps < 1 || classes < 1 || crop_width < 1 ||
        row_ids.size() < static_cast<std::size_t>(steps) ||
        row_scores.size() < static_cast<std::size_t>(steps) ||
        row_space_scores.size() < static_cast<std::size_t>(steps)) {
        throw std::invalid_argument("Invalid CTC compaction inputs.");
    }
    for (int t = 0; t < steps; ++t) {
        if (!std::isfinite(row_scores[static_cast<std::size_t>(t)])) {
            result.valid = false;
            return result;
        }
    }
    const int clamped_width = std::clamp(valid_width, 1, crop_width);
    const int limit = std::min(steps, static_cast<int>(std::ceil(steps * clamped_width / static_cast<float>(crop_width))));
    const int space = classes - 1;
    int previous = 0;
    int split = -1;
    float best = 0.0f;

    for (int t = 0; t < limit; ++t) {
        const int id = row_ids[static_cast<std::size_t>(t)];
        if (id == 0) {
            if (recover_spaces && !result.tokens.empty() && result.tokens.back().id != space) {
                const float conf = row_space_scores[static_cast<std::size_t>(t)];
                if (conf > best) {
                    best = conf;
                    split = t;
                }
            }
        } else if (id == previous) {
            result.tokens.back().last = t;
        } else {
            if (id != space && best >= 0.01f) {
                result.tokens.push_back({space, split, split, best});
            }
            result.tokens.push_back({id, t, t, row_scores[static_cast<std::size_t>(t)]});
            best = 0.0f;
        }
        previous = id;
    }

    if (result.tokens.empty() && limit > 0) {
        float weakest = row_scores[0];
        for (int t = 1; t < limit; ++t) {
            weakest = std::min(weakest, row_scores[static_cast<std::size_t>(t)]);
        }
        result.weakest_blank = weakest;
    }
    return result;
}

} // namespace okuread::gpu_ocr
