#pragma once
#include <okuread/prototype/letter_bands.hpp>
// Qt-free mirror of the qualified snapshot decoder pipeline:
//   src/prototype/snapshot.hpp        (decode_snapshot, reading_text)
//   tools/prototype/minimal_reading/source_export.hpp
//                                     (export_source_lines, retain_readable
//                                      and strict paths, without target tracing)
//   tools/prototype/snapshot_check_main.cpp
//                                     (source_candidates/source_line diagnostic,
//                                      OAN1 packet assembly for --native-app-stdout)
// Implemented in src/prototype/snapshot_native.cpp.
#include "protocol.hpp"
#include "reading_confidence.hpp"
#include "source_lines.hpp"
#include "text_policy_native.hpp"
#include <okuread/prototype/ink_cover.hpp>
#include <okuread/prototype/native_snapshot_wire.hpp>
#include <okuread/display/geometry.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::native_decode {

unsigned snapshot_error_code(std::string_view message) noexcept;

struct Word {
    text_string text; // UTF-16 units (okuread/prototype/text_unit.hpp)
    std::array<float, 8> quad{};
    float confidence{}, curve_error{};
    bool verification{}, from_curve{}, geometry_valid{true}, ink_fitted{}, has_colors{};
    bool flat_paper{}; // Decision 0026: the paper around the word is flat.
    unsigned line{};
    std::uint32_t foreground{}, background{}; // 0xRRGGBB, as on the wire
    std::uint8_t weight_tier{};
    bool has_outline{};
    std::uint8_t outline_width{};
    std::uint32_t outline{};

    LetterBands letters;
    bool seeded_bands{};
    SharedInkCover ink_cover; // Round 8, decision 0026 amended.
    // Replicates QRectF bounds: float min/max, float width/height, then
    // right = (double)x + (double)width (not (double)max).
    struct Bounds { double left, top, right, bottom; bool empty; };
    Bounds bounds() const {
        float x = quad[0], y = quad[1], r = x, b = y;
        for (int i = 1; i < 4; ++i) {
            x = std::min(x, quad[i * 2]); y = std::min(y, quad[i * 2 + 1]);
            r = std::max(r, quad[i * 2]); b = std::max(b, quad[i * 2 + 1]);
        }
        const float w = r - x, h = b - y;
        return {(double)x, (double)y, (double)x + (double)w, (double)y + (double)h, w <= 0 || h <= 0};
    }
    bool can_read(bool include_uncertain = false) const {
        return include_uncertain || verified_reading(confidence, verification);
    }
    bool can_draw() const { return can_read() && geometry_valid && ink_fitted; }
};
struct Page { Rect desktop; std::vector<Word> words; };
struct Snapshot {
    RequestToken token;
    std::vector<Page> pages;
    double elapsed_ms{}, gpu_copy_ms{}, copy_receipt_ms{};
    std::uint64_t copy_bytes{};
    unsigned masked_monitors{};
    bool copy_timestamps{};
};

Snapshot decode_snapshot(prototype::ipc::Reader& r);
text_string reading_text(const Snapshot& snapshot, bool uncertain);

struct Coverage {
    unsigned monitors{}, recognized_words{}, displayed_words{}, displayed_lines{};
    unsigned uncertain_words{}, geometry_words{}, ink_words{}, curved_words{}, rotated_words{};
    unsigned unsupported_token_words{}, invalid_box_words{}, overlap_words{}, budget_words{};
    unsigned reading_only_words{}, reading_only_ink_words{}, reading_only_curved_words{}, reading_only_rotated_words{};
    unsigned omitted_words() const {
        return uncertain_words + geometry_words + ink_words + curved_words + rotated_words + unsupported_token_words +
               invalid_box_words + overlap_words + budget_words;
    }
    void validate() const {
        if (!monitors || monitors > snapshot_limits::monitors || recognized_words > native_snapshot_wire::maximum_recognized_words ||
            displayed_words + omitted_words() != recognized_words ||
            displayed_words > reading_fixture::maximum_source_batch_words ||
            displayed_lines > reading_fixture::maximum_source_lines || reading_only_words > displayed_words ||
            reading_only_words != reading_only_ink_words + reading_only_curved_words + reading_only_rotated_words)
            throw std::runtime_error("Invalid native coverage accounting.");
    }
};
struct Export {
    reading_fixture::SourceLines batch;
    Coverage coverage;
};

Export export_source_lines(const Snapshot& snapshot, bool retain_readable,
                           bool best_effort = false, bool preserve_unfitted_quad = false);
std::vector<reading_fixture::SourceLine> source_candidates(const Snapshot& snapshot);
std::vector<std::byte> source_line(const Snapshot& snapshot);

// OAN1 packet assembly identical to snapshot_check --native-app-stdout,
// using the authoritative wire contract in native_snapshot_wire.hpp.
inline constexpr std::uint32_t oan1_magic = native_snapshot_wire::snapshot_magic;
inline constexpr std::size_t maximum_document_characters = native_snapshot_wire::maximum_document_characters;
inline constexpr std::uint32_t maximum_recognized_words = native_snapshot_wire::maximum_recognized_words;
using Oan1Header = native_snapshot_wire::Header;
static_assert(sizeof(Oan1Header) == native_snapshot_wire::header_bytes);
static_assert(sizeof(text_unit) == native_snapshot_wire::document_character_bytes);

struct EncodedAppStdout {
    int code{}; // 0 ok, 2 document exceeds bound (mirrors oracle exit 2)
    std::vector<std::byte> bytes;
};
EncodedAppStdout encode_app_stdout(const Snapshot& value, bool best_effort = true);

} // namespace okuread::native_decode
