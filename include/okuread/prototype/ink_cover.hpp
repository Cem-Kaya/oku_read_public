#pragma once
// Decision 0026, round 8 and round 9 amendments: the seeded ink mask behind
// "Cover original letters". For one recognized word:
//   - the cover rectangle: the box the word was measured in, padded by a few
//     pixels (round 9), placed by its offset from the word's box. The offset
//     is kept when the drawn box is later trimmed or moved, so the cover stays
//     on the original letters;
//   - one bit per rectangle pixel: 1 where the GPU grew the original letter
//     ink (its seeded region plus a one- or two-pixel anti-aliasing fringe);
//   - a coarse grid of the background colour measured around those pixels,
//     which the painter interpolates under each masked pixel;
//   - on paper that is not flat (round 9), optionally one fill colour per
//     masked pixel, grown inward from the pixels around the letters, so the
//     patch meets the picture without a seam.
// Nothing else about the pixels leaves the GPU for it, nothing is written to
// disk, and the recognized text is not part of it. No CUDA, Qt or Win32 here.
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace okuread {
struct InkCover {
    // Trailer tag of the worker message and of the native source-line batch.
    static constexpr std::uint32_t magic = 0x3243494fU; // OIC2 (round 9; OIC1 had no offset or fill)
    static constexpr unsigned maximum_side = 8192;
    static constexpr std::size_t maximum_area = 262144;  // pixels of one cover rectangle
    static constexpr unsigned maximum_cells = 1024;      // background grid cells
    static constexpr unsigned maximum_cell = 64;
    // How far a cover rectangle may start from its word's box when measured
    // (padding plus outline); a moved drawing re-anchors it (rebase_ink_cover).
    static constexpr int maximum_padding = 24;
    static constexpr std::size_t header_bytes = 20;
    enum Kind : std::uint8_t { none = 0, grown = 1, two_class = 2, thinned = 3 };

    std::uint16_t width{}, height{};  // the cover rectangle, whole pixels
    std::uint8_t cell{};              // grid cell side in pixels; 0: one colour for the whole rectangle
    std::uint8_t kind{};              // grown, two_class (fallback after a leak) or thinned (solid areas removed)
    std::int16_t dx{}, dy{};          // rectangle origin relative to the word box it is attached to
    std::uint16_t box_width{}, box_height{}; // that word box
    std::uint8_t paper_insets{}; // clear columns inside box at left (low nibble) and right (high)
    std::vector<std::uint8_t> bits;   // height rows of stride() bytes; bit (x & 7) of byte x >> 3
    std::vector<std::uint8_t> grid;   // columns() * rows() RGB triples, row-major
    std::vector<std::uint8_t> fill;   // empty, or 3 bytes RGB per masked pixel in raster order

    [[nodiscard]] unsigned stride() const noexcept { return (width + 7U) / 8U; }
    [[nodiscard]] unsigned columns() const noexcept { return cell ? (width + cell - 1U) / cell : 1U; }
    [[nodiscard]] unsigned rows() const noexcept { return cell ? (height + cell - 1U) / cell : 1U; }
    [[nodiscard]] bool masked(unsigned x, unsigned y) const noexcept {
        return (bits[static_cast<std::size_t>(y) * stride() + (x >> 3)] >> (x & 7U)) & 1U;
    }
    [[nodiscard]] std::size_t encoded_bytes() const noexcept { return header_bytes + bits.size() + grid.size() + fill.size(); }
    [[nodiscard]] unsigned masked_pixels() const noexcept {
        unsigned n{};
        for (const auto byte : bits) n += static_cast<unsigned>(std::popcount(static_cast<unsigned>(byte)));
        return n;
    }
    void validate() const {
        const auto fail = [] { throw std::runtime_error("Invalid ink cover."); };
        if (!width || !height || width > maximum_side || height > maximum_side ||
            static_cast<std::size_t>(width) * height > maximum_area ||
            (kind != grown && kind != two_class && kind != thinned) ||
            !box_width || !box_height || box_width > maximum_side || box_height > maximum_side ||
            (paper_insets & 15U) + (paper_insets >> 4) >= box_width ||
            std::abs(static_cast<int>(dx)) > static_cast<int>(maximum_side) || std::abs(static_cast<int>(dy)) > static_cast<int>(maximum_side) ||
            (cell && (cell < 2 || cell > maximum_cell)) || columns() * rows() > maximum_cells ||
            bits.size() != static_cast<std::size_t>(stride()) * height ||
            grid.size() != static_cast<std::size_t>(columns()) * rows() * 3)
            fail();
        const unsigned spare = stride() * 8U - width;
        bool any{};
        for (unsigned y = 0; y < height; ++y) {
            const auto* row = bits.data() + static_cast<std::size_t>(y) * stride();
            if (spare && (row[stride() - 1] >> (8U - spare))) fail();
            any = any || std::any_of(row, row + stride(), [](std::uint8_t v) { return v != 0; });
        }
        if (!any) fail();
        if (!fill.empty() && fill.size() != static_cast<std::size_t>(masked_pixels()) * 3) fail();
    }
    // Background under (x, y): bilinear between the centres of the grid cells,
    // 0xRRGGBB. Cell centres sit at (i + 1/2) * cell; outside them it clamps.
    [[nodiscard]] std::uint32_t background(unsigned x, unsigned y) const noexcept {
        const auto at = [&](unsigned c, unsigned r, unsigned channel) {
            return static_cast<int>(grid[(static_cast<std::size_t>(r) * columns() + c) * 3 + channel]);
        };
        if (!cell) return (static_cast<std::uint32_t>(grid[0]) << 16) | (static_cast<std::uint32_t>(grid[1]) << 8) | grid[2];
        // Fixed point, 1/256 pixel: position relative to the first cell centre.
        const auto axis = [&](unsigned p, unsigned count, unsigned& first, unsigned& weight) {
            const int scaled = static_cast<int>((2 * p + 1) * 128U) - static_cast<int>(cell * 128U);
            const int span = static_cast<int>(cell) * 256;
            if (scaled <= 0 || count < 2) { first = 0; weight = 0; return; }
            const auto index = static_cast<unsigned>(scaled / span);
            if (index + 1 >= count) { first = count - 1; weight = 0; return; }
            first = index;
            weight = static_cast<unsigned>((scaled - static_cast<int>(index) * span) * 256 / span);
        };
        unsigned cx{}, wx{}, cy{}, wy{};
        axis(x, columns(), cx, wx);
        axis(y, rows(), cy, wy);
        const unsigned cx1 = std::min(cx + 1, columns() - 1), cy1 = std::min(cy + 1, rows() - 1);
        std::uint32_t rgb{};
        for (unsigned channel = 0; channel < 3; ++channel) {
            const int top = at(cx, cy, channel) * static_cast<int>(256 - wx) + at(cx1, cy, channel) * static_cast<int>(wx);
            const int bottom = at(cx, cy1, channel) * static_cast<int>(256 - wx) + at(cx1, cy1, channel) * static_cast<int>(wx);
            const int value = (top * static_cast<int>(256 - wy) + bottom * static_cast<int>(wy) + 32768) >> 16;
            rgb |= static_cast<std::uint32_t>(std::clamp(value, 0, 255)) << (16 - 8 * channel);
        }
        return rgb;
    }
    // Every masked pixel in raster order: f(x, y, 0xRRGGBB fill), x and y
    // relative to the rectangle. The per-pixel fill when present, else the grid.
    template <class Include, class Paint> void each_masked_if(Include&& include, Paint&& paint) const {
        std::size_t next{};
        for (unsigned y = 0; y < height; ++y) {
            const auto* row = bits.data() + static_cast<std::size_t>(y) * stride();
            for (unsigned byte = 0; byte < stride(); ++byte) {
                unsigned value = row[byte];
                while (value) {
                    const auto x = byte * 8U + static_cast<unsigned>(std::countr_zero(value));
                    value &= value - 1U;
                    // Packed colours still advance for pixels clipped by the painter.
                    const auto index = next++;
                    if (!include(x, y)) continue;
                    std::uint32_t rgb;
                    if (fill.empty()) rgb = background(x, y);
                    else {
                        const auto* p = fill.data() + 3 * index;
                        rgb = (static_cast<std::uint32_t>(p[0]) << 16) | (static_cast<std::uint32_t>(p[1]) << 8) | p[2];
                    }
                    paint(x, y, rgb);
                }
            }
        }
    }
    template <class Paint> void each_masked(Paint&& paint) const {
        each_masked_if([](unsigned, unsigned) { return true; }, std::forward<Paint>(paint));
    }
    [[nodiscard]] bool operator==(const InkCover&) const = default;
};
using SharedInkCover = std::shared_ptr<const InkCover>;

[[nodiscard]] inline bool same_ink_cover(const SharedInkCover& a, const SharedInkCover& b) noexcept {
    return a == b || (a && b && *a == *b);
}
// Header (20 bytes): u16 width, u16 height, u8 cell, u8 kind, u8 flags (bit 0:
// per-pixel fill follows, bit 1: paper insets), u8 insets, i16 dx, i16 dy, u16 box width, u16 box
// height, u32 fill pixels (the masked pixels when bit 0, else 0); then bits,
// grid and fill.
inline void append_ink_cover(std::vector<std::byte>& out, const InkCover& cover) {
    cover.validate();
    const auto filled = static_cast<std::uint32_t>(cover.fill.size() / 3);
    const auto dx = static_cast<std::uint16_t>(cover.dx), dy = static_cast<std::uint16_t>(cover.dy);
    const std::uint8_t header[InkCover::header_bytes]{
        static_cast<std::uint8_t>(cover.width & 255U), static_cast<std::uint8_t>(cover.width >> 8),
        static_cast<std::uint8_t>(cover.height & 255U), static_cast<std::uint8_t>(cover.height >> 8),
        cover.cell, cover.kind, static_cast<std::uint8_t>((cover.fill.empty() ? 0 : 1) | (cover.paper_insets ? 2 : 0)), cover.paper_insets,
        static_cast<std::uint8_t>(dx & 255U), static_cast<std::uint8_t>(dx >> 8),
        static_cast<std::uint8_t>(dy & 255U), static_cast<std::uint8_t>(dy >> 8),
        static_cast<std::uint8_t>(cover.box_width & 255U), static_cast<std::uint8_t>(cover.box_width >> 8),
        static_cast<std::uint8_t>(cover.box_height & 255U), static_cast<std::uint8_t>(cover.box_height >> 8),
        static_cast<std::uint8_t>(filled & 255U), static_cast<std::uint8_t>((filled >> 8) & 255U),
        static_cast<std::uint8_t>((filled >> 16) & 255U), static_cast<std::uint8_t>(filled >> 24)};
    const auto put = [&](const std::uint8_t* p, std::size_t n) {
        const auto* b = reinterpret_cast<const std::byte*>(p);
        out.insert(out.end(), b, b + n);
    };
    put(header, sizeof header);
    put(cover.bits.data(), cover.bits.size());
    put(cover.grid.data(), cover.grid.size());
    put(cover.fill.data(), cover.fill.size());
}
[[nodiscard]] inline InkCover decode_ink_cover(std::span<const std::byte> bytes) {
    if (bytes.size() < InkCover::header_bytes) throw std::runtime_error("Invalid ink cover.");
    const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data());
    const auto u16 = [&](std::size_t at) { return static_cast<std::uint16_t>(p[at] | (p[at + 1] << 8)); };
    InkCover cover;
    cover.width = u16(0);
    cover.height = u16(2);
    cover.cell = p[4];
    cover.kind = p[5];
    const auto flags = p[6];
    cover.paper_insets = p[7];
    cover.dx = static_cast<std::int16_t>(u16(8));
    cover.dy = static_cast<std::int16_t>(u16(10));
    cover.box_width = u16(12);
    cover.box_height = u16(14);
    const std::uint32_t filled = static_cast<std::uint32_t>(p[16]) | (static_cast<std::uint32_t>(p[17]) << 8) |
                                 (static_cast<std::uint32_t>(p[18]) << 16) | (static_cast<std::uint32_t>(p[19]) << 24);
    if (flags > 3 || ((flags & 2) != 0) != (cover.paper_insets != 0) || (!(flags & 1) && filled) || !cover.width || !cover.height || cover.width > InkCover::maximum_side ||
        cover.height > InkCover::maximum_side || static_cast<std::size_t>(cover.width) * cover.height > InkCover::maximum_area ||
        filled > InkCover::maximum_area ||
        (cover.cell && (cover.cell < 2 || cover.cell > InkCover::maximum_cell)) || cover.columns() * cover.rows() > InkCover::maximum_cells)
        throw std::runtime_error("Invalid ink cover.");
    const std::size_t bit_bytes = static_cast<std::size_t>(cover.stride()) * cover.height,
                      grid_bytes = static_cast<std::size_t>(cover.columns()) * cover.rows() * 3,
                      fill_bytes = static_cast<std::size_t>(filled) * 3;
    if (bytes.size() != InkCover::header_bytes + bit_bytes + grid_bytes + fill_bytes) throw std::runtime_error("Invalid ink cover.");
    const auto* q = p + InkCover::header_bytes;
    cover.bits.assign(q, q + bit_bytes);
    cover.grid.assign(q + bit_bytes, q + bit_bytes + grid_bytes);
    cover.fill.assign(q + bit_bytes + grid_bytes, q + bit_bytes + grid_bytes + fill_bytes);
    if ((flags & 1) && filled != cover.masked_pixels()) throw std::runtime_error("Invalid ink cover.");
    cover.validate();
    return cover;
}
// The same cover attached to another box of the same word: the box moved by
// (from_x - to_x, from_y - to_y) and has a new size, the rectangle stays on the
// pixels it was measured on (round 9: a trimmed, shrunk or moved drawing still
// covers its original letters). None when the offset leaves its range.
[[nodiscard]] inline SharedInkCover rebase_ink_cover(const SharedInkCover& cover, int moved_x, int moved_y, int box_width, int box_height) {
    if (!cover) return {};
    if (!moved_x && !moved_y && box_width == cover->box_width && box_height == cover->box_height) return cover;
    const long long dx = static_cast<long long>(cover->dx) - moved_x, dy = static_cast<long long>(cover->dy) - moved_y;
    if (box_width < 1 || box_height < 1 || box_width > static_cast<int>(InkCover::maximum_side) || box_height > static_cast<int>(InkCover::maximum_side) ||
        std::llabs(dx) > InkCover::maximum_side || std::llabs(dy) > InkCover::maximum_side)
        return {};
    auto moved = *cover;
    moved.paper_insets = 0; // the bearings were measured on the original drawing box
    moved.dx = static_cast<std::int16_t>(dx);
    moved.dy = static_cast<std::int16_t>(dy);
    moved.box_width = static_cast<std::uint16_t>(box_width);
    moved.box_height = static_cast<std::uint16_t>(box_height);
    return std::make_shared<const InkCover>(std::move(moved));
}
// Per-batch byte budget of the cover trailer (both wires). A word whose cover
// would pass it is sent without one; it then falls back to the round 7 fill.
inline constexpr std::size_t maximum_ink_cover_trailer = 1048576;
// One trailer entry: u32 byte count (0: this word has no cover), then the record.
inline void append_ink_cover_entry(std::vector<std::byte>& out, const InkCover* cover) {
    const auto count = static_cast<std::uint32_t>(cover ? cover->encoded_bytes() : 0);
    const auto* p = reinterpret_cast<const std::byte*>(&count);
    out.insert(out.end(), p, p + sizeof count);
    if (cover) append_ink_cover(out, *cover);
}
[[nodiscard]] inline SharedInkCover read_ink_cover_entry(std::span<const std::byte> bytes, std::size_t& offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4) throw std::runtime_error("Invalid ink cover.");
    std::uint32_t count{};
    std::memcpy(&count, bytes.data() + offset, 4);
    offset += 4;
    if (!count) return {};
    if (count > maximum_ink_cover_trailer || count > bytes.size() - offset) throw std::runtime_error("Invalid ink cover.");
    auto cover = std::make_shared<const InkCover>(decode_ink_cover(bytes.subspan(offset, count)));
    offset += count;
    return cover;
}
}
