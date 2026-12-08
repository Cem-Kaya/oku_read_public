// Window-free checks of the round 8 seeded ink-mask record (decision 0026
// amended): validation, the background interpolation the painter uses, the
// trailer entries and the native source-line batch trailer with its budget.
// Round 9: the rectangle's offset from its word box, re-anchoring when the box
// moves, the reach rule, the per-pixel fill and the thinned kind.
#include "../include/okuread/prototype/ink_cover.hpp"
#include "source_lines.hpp"
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
using okuread::InkCover;
int failures{};
void expect(bool condition, const char *what)
{
    if (!condition)
    {
        ++failures;
        std::printf("{\"event\":\"ink_cover_check\",\"failed\":\"%s\"}\n", what);
    }
}
template <class F> bool throws(F f)
{
    try
    {
        f();
    }
    catch (const std::exception &)
    {
        return true;
    }
    return false;
}
InkCover band(int width, int height, std::uint8_t cell, unsigned first_row, unsigned rows)
{
    InkCover cover;
    cover.width = static_cast<std::uint16_t>(width);
    cover.height = static_cast<std::uint16_t>(height);
    cover.cell = cell;
    cover.kind = InkCover::grown;
    cover.box_width = cover.width;
    cover.box_height = cover.height;
    cover.bits.assign(static_cast<std::size_t>(cover.stride()) * cover.height, 0);
    for (unsigned y = first_row; y < first_row + rows; ++y)
        for (unsigned x = 0; x < cover.width; ++x)
            cover.bits[y * cover.stride() + (x >> 3)] |= static_cast<std::uint8_t>(1U << (x & 7U));
    cover.grid.assign(static_cast<std::size_t>(cover.columns()) * cover.rows() * 3, 0);
    for (std::size_t i = 0; i < cover.grid.size(); ++i)
        cover.grid[i] = static_cast<std::uint8_t>(40 + 7 * i);
    return cover;
}
} // namespace

int main()
{
    using namespace okuread;
    using namespace okuread::reading_fixture;
    // Record round trip and its exact size.
    const auto cover = band(13, 5, 0, 1, 2);
    expect(cover.stride() == 2 && cover.columns() == 1 && cover.rows() == 1 && cover.masked_pixels() == 26, "geometry");
    std::vector<std::byte> bytes;
    append_ink_cover(bytes, cover);
    expect(bytes.size() == cover.encoded_bytes() && bytes.size() == 20 + 10 + 3, "encoded size");
    expect(decode_ink_cover(bytes) == cover, "round trip");
    // Rejections: spare bits past the width, an empty mask, a wrong grid, oversize.
    auto spare = cover;
    spare.bits[1] |= 0x80;
    expect(throws([&] { spare.validate(); }), "spare bits");
    auto empty = cover;
    std::fill(empty.bits.begin(), empty.bits.end(), std::uint8_t{});
    expect(throws([&] { empty.validate(); }), "empty mask");
    auto grid = cover;
    grid.cell = 4;
    expect(throws([&] { grid.validate(); }), "grid size");
    auto kind = cover;
    kind.kind = 0;
    expect(throws([&] { kind.validate(); }), "kind");
    auto truncated = bytes;
    truncated.pop_back();
    expect(throws([&] { (void)decode_ink_cover(truncated); }), "truncated");
    auto reserved = bytes;
    reserved[7] = std::byte{1};
    expect(throws([&] { (void)decode_ink_cover(reserved); }), "reserved header");
    auto inset=cover;
    inset.paper_insets=0x21;
    std::vector<std::byte> with_insets;
    append_ink_cover(with_insets,inset);
    expect(with_insets.size()==bytes.size() && decode_ink_cover(with_insets)==inset,"bounded word bearings");
    auto invalid_insets=with_insets;
    invalid_insets[7]=std::byte{0xdd};
    expect(throws([&] { (void)decode_ink_cover(invalid_insets); }),"bearings consume the word");
    expect(rebase_ink_cover(std::make_shared<InkCover>(inset),1,0,12,5)->paper_insets==0,"trim clears measured bearings");
    auto unfilled = bytes;
    unfilled[6] = std::byte{1};
    expect(throws([&] { (void)decode_ink_cover(unfilled); }), "fill flag without its pixels");
    expect(throws([&] { (void)band(600, 600, 32, 0, 1).validate(); }), "area");
    // Background: one colour, and bilinear between cell centres with clamping.
    expect(cover.background(0, 0) == 0x282f36U && cover.background(12, 4) == 0x282f36U, "one colour");
    InkCover two = band(8, 4, 4, 0, 1);
    two.grid = {0, 0, 0, 255, 255, 255};
    expect(two.columns() == 2 && two.rows() == 1, "two cells");
    expect(two.background(0, 0) == 0 && two.background(1, 3) == 0, "left clamp");
    expect(two.background(6, 0) == 0xffffffU && two.background(7, 2) == 0xffffffU, "right clamp");
    expect((two.background(5, 0) & 255U) >= 222 && (two.background(5, 0) & 255U) <= 224, "towards the right centre");
    const auto middle = two.background(3, 1) & 255U;
    expect(middle >= 95 && middle <= 97, "bilinear");
    // Round 9: re-anchoring keeps the rectangle where it was measured.
    const auto shared_two = std::make_shared<const InkCover>(two);
    const auto moved = rebase_ink_cover(shared_two, 2, -1, 6, 3);
    expect(moved && moved->dx == -2 && moved->dy == 1 && moved->box_width == 6 && moved->box_height == 3 &&
               moved->bits == two.bits && moved->grid == two.grid,
           "rebase keeps the pixels");
    expect(rebase_ink_cover(shared_two, 0, 0, 8, 4) == shared_two && !rebase_ink_cover(shared_two, 9000, 0, 8, 4) &&
               !rebase_ink_cover(shared_two, 0, 0, 0, 4) && !rebase_ink_cover({}, 1, 1, 8, 4),
           "rebase identity and range");
    // Round 9: the per-pixel fill, one colour per masked pixel in raster order.
    auto filled = band(10, 8, 0, 1, 1);
    filled.dx = -3;
    filled.dy = -2;
    filled.box_width = 4;
    filled.box_height = 4;
    filled.kind = InkCover::thinned;
    for (unsigned i = 0; i < filled.masked_pixels(); ++i)
        filled.fill.insert(filled.fill.end(), {static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(100 + i), 7});
    std::vector<std::byte> filled_bytes;
    append_ink_cover(filled_bytes, filled);
    const auto filled_back = decode_ink_cover(filled_bytes);
    expect(filled_bytes.size() == 20 + 2 * 8 + 3 + 30 && filled_back == filled, "fill round trip");
    unsigned visited{};
    bool ordered = true;
    filled.each_masked([&](unsigned x, unsigned y, std::uint32_t rgb) {
        ordered = ordered && y == 1 && x == visited && rgb == ((visited << 16) | ((100 + visited) << 8) | 7U);
        ++visited;
    });
    expect(visited == 10 && ordered, "fill order");
    visited = 0;
    ordered = true;
    filled.each_masked_if([](unsigned x, unsigned) { return x % 3 == 2; },
                          [&](unsigned x, unsigned y, std::uint32_t rgb) {
                              ordered = ordered && y == 1 && x == 3 * visited + 2 &&
                                        rgb == ((x << 16) | ((100 + x) << 8) | 7U);
                              ++visited;
                          });
    expect(visited == 3 && ordered, "clipping preserves packed fill order");
    unsigned grid_visits{};
    two.each_masked([&](unsigned x, unsigned y, std::uint32_t rgb) {
        grid_visits += rgb == two.background(x, y);
    });
    expect(grid_visits == two.masked_pixels(), "grid when no fill");
    auto short_fill = filled;
    short_fill.fill.pop_back();
    expect(throws([&] { short_fill.validate(); }), "fill size");
    auto count_bytes = filled_bytes;
    count_bytes[16] = std::byte{9};
    expect(throws([&] { (void)decode_ink_cover(count_bytes); }), "fill count");
    // Trailer entries: none, then a record.
    std::vector<std::byte> entries;
    append_ink_cover_entry(entries, nullptr);
    append_ink_cover_entry(entries, &cover);
    std::size_t offset{};
    const auto first = read_ink_cover_entry(entries, offset);
    const auto second = read_ink_cover_entry(entries, offset);
    expect(!first && second && *second == cover && offset == entries.size(), "entries");
    std::size_t past = entries.size() - 2;
    expect(throws([&] { (void)read_ink_cover_entry(entries, past); }), "entry bounds");

    // Native source-line batch: the trailer follows the lines and survives decoding.
    SourceLines batch;
    SourceLine line{{0, 0, 1920, 1080}, {}};
    SourceWord a{{10, 10, 13, 5}, L"Ab", 0x101010, 0xf0f0f0, true};
    a.ink_cover = std::make_shared<const InkCover>(cover);
    SourceWord b{{40, 10, 30, 5}, L"Cd", 0x101010, 0xf0f0f0, true};
    SourceWord c{{80, 10, 8, 4}, L"Ef", 0x101010, 0xf0f0f0, true};
    c.ink_cover = std::make_shared<const InkCover>(two);
    line.words = {a, b, c};
    batch.lines = {line};
    const auto encoded = encode_source_lines(batch);
    const auto decoded = decode_source_lines(encoded);
    const auto &words = decoded.lines[0].words;
    expect(words[0].ink_cover && *words[0].ink_cover == cover && !words[1].ink_cover && words[2].ink_cover &&
               *words[2].ink_cover == two,
           "batch trailer");
    batch.lines[0].words[0].ink_cover.reset();
    batch.lines[0].words[2].ink_cover.reset();
    const auto plain = encode_source_lines(batch);
    expect(encoded.size() == plain.size() + 4 + 3 * 4 + cover.encoded_bytes() + two.encoded_bytes(), "trailer size");
    // A record attached to a box of another size is refused.
    auto wrong = line;
    auto other = cover;
    other.box_width = 12;
    wrong.words[0].ink_cover = std::make_shared<const InkCover>(other);
    expect(throws([&] { wrong.validate(); }), "box size");
    // Round 9: a padded rectangle is fine; one past the monitor, or far from
    // both the box and the place the word was recognized at, is not.
    auto padded = line;
    padded.words[1].ink_cover = std::make_shared<const InkCover>(filled);
    auto moved_word = padded.words[1];
    moved_word.box = {40, 10, 4, 4};
    padded.words[1] = moved_word;
    expect(!throws([&] { padded.validate(); }) && cover_rectangle(padded.words[1]).x == 37 &&
               cover_rectangle(padded.words[1]).y == 8,
           "padded rectangle");
    const auto padded_back = decode_source_lines(encode_source_lines(SourceLines{{padded}}));
    expect(padded_back.lines[0].words[1].ink_cover && *padded_back.lines[0].words[1].ink_cover == filled, "padded on the wire");
    auto edge = padded;
    edge.words[0].box = {1, 10, 4, 4};
    edge.words[0].ink_cover = std::make_shared<const InkCover>(filled);
    expect(throws([&] { edge.validate(); }), "past the monitor");
    auto distant_cover = filled;
    distant_cover.dx = -200;
    auto distant = padded;
    distant.words[1].ink_cover = std::make_shared<const InkCover>(distant_cover);
    expect(throws([&] { distant.validate(); }) && !cover_near_word(distant.words[1]), "far from the word");
    distant.words[1].reading_box = {-150, 0, 120, 20};
    expect(cover_near_word(distant.words[1]), "near the place it was recognized at");
    auto tampered = encoded;
    tampered.resize(plain.size() + 4 + 4 + 2); // cut inside the first record
    expect(throws([&] { (void)decode_source_lines(tampered); }), "batch truncation");
    // Budget: records past maximum_ink_cover_trailer travel as "none".
    SourceLines heavy;
    const auto fine = std::make_shared<const InkCover>(band(96, 64, 3, 10, 40));
    for (int row = 0; row < 20; ++row)
    {
        SourceLine wide{{0, 0, 8192, 8192}, {}};
        for (int column = 0; column < 20; ++column)
        {
            SourceWord word{{column * 100, row * 70, 96, 64}, L"Wide", 0x101010, 0xf0f0f0, true};
            word.ink_cover = fine;
            wide.words.push_back(word);
        }
        heavy.lines.push_back(wide);
    }
    const auto bounded = encode_source_lines(heavy);
    const auto back = decode_source_lines(bounded);
    unsigned kept{};
    for (const auto &kept_line : back.lines)
        for (const auto &word : kept_line.words)
            kept += word.ink_cover != nullptr;
    expect(fine->encoded_bytes() * 400 > maximum_ink_cover_trailer, "budget fixture");
    expect(kept > 300 && kept < 400 && bounded.size() <= maximum_source_batch_wire_bytes, "budget");
    std::printf("{\"event\":\"ink_cover_tests\",\"passed\":%s,\"failures\":%d,\"kept_under_budget\":%u}\n",
                failures ? "false" : "true", failures, kept);
    return failures ? 1 : 0;
}
