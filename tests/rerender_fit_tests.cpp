// Window-free checks of the council re-render fit sums (rerender_fit.hpp).
#include "rerender_fit.hpp"
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
using namespace okuread::rerender_fit;
int failures{};
void expect(bool condition, const char *what)
{
    if (!condition)
    {
        ++failures;
        std::printf("{\"event\":\"rerender_fit_check\",\"failed\":\"%s\"}\n", what);
    }
}
bool near(double a, double b) { return std::abs(a - b) < 1e-6; }
} // namespace

int main()
{
    // 4x2 reference: left half ink (255), right half paper; all known,
    // region 1 for the top row and 2 for the bottom row.
    Reference reference{4, 2, std::vector<std::uint8_t>(4 * 4 * 2)};
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 4; ++x)
        {
            auto *p = &reference.bgra[4 * (y * 4 + x)];
            p[0] = static_cast<std::uint8_t>(y + 1);
            p[1] = 255;
            p[2] = x < 2 ? 255 : 0;
            p[3] = 255;
        }
    std::vector<std::uint8_t> source(4 * 4 * 2, 0);
    for (int i = 0; i < 8; ++i)
        source[4 * i + 2] = 200; // red source ink, BGRA

    // Nothing drawn: everything uncovered, IoU 0, mass 0.
    std::vector<std::uint32_t> plane(8, 0);
    auto empty = rectangle_sums(reference, source.data(), plane, 0, 0, 4, 2);
    expect(near(empty.source, 4) && near(empty.drawn, 0) && near(empty.uncovered, 4) && near(empty.iou(), 0), "empty");

    // Exact cover in opaque blue: IoU 1, nothing uncovered or spilled.
    std::vector<unsigned> block(8, 0);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            block[y * 4 + x] = 0xff0000ffU;
    compose_over(plane, 4, 2, block.data(), 0, 0, 4, 2);
    auto exact = rectangle_sums(reference, source.data(), plane, 0, 0, 4, 2);
    expect(near(exact.iou(), 1) && near(exact.uncovered, 0) && near(exact.spill, 0), "exact");
    expect(exact.source_pixels == 4 && near(exact.source_rgb[0] / 4, 200) && near(exact.drawn_rgb[2] / 4, 255), "colours");

    // Shift right by one column: drawn = source - uncovered + spill.
    std::vector<std::uint32_t> shifted(8, 0);
    std::vector<unsigned> narrow{0xff000000U, 0xff000000U, 0xff000000U, 0xff000000U};
    compose_over(shifted, 4, 2, narrow.data(), 1, 0, 2, 2);
    auto moved = rectangle_sums(reference, source.data(), shifted, 0, 0, 4, 2);
    expect(near(moved.drawn, moved.source - moved.uncovered + moved.spill), "mass decomposition");
    expect(near(moved.iou(), 2. / 6.), "shifted iou");

    // Half alpha over half alpha composes to 0.75 coverage.
    std::vector<std::uint32_t> layered(8, 0);
    std::vector<unsigned> half(8, 0x80000000U);
    compose_over(layered, 4, 2, half.data(), 0, 0, 4, 2);
    compose_over(layered, 4, 2, half.data(), 0, 0, 4, 2);
    expect((layered[0] >> 24) >= 191 && (layered[0] >> 24) <= 193, "over");

    // Clipping: a block hanging off every edge stays inside the plane.
    std::vector<std::uint32_t> clipped(8, 0);
    std::vector<unsigned> big(36, 0xff000000U);
    compose_over(clipped, 4, 2, big.data(), -1, -2, 6, 6);
    expect((clipped[0] >> 24) == 255 && (clipped[7] >> 24) == 255, "clip");

    // Unknown pixels are skipped and drawn ink there is counted outside.
    reference.bgra[4 * 3 + 1] = 0;
    auto image = image_sums(reference, source.data(), clipped);
    expect(image.regions[1].known == 3 && image.regions[2].known == 4 && near(image.drawn_outside, 1), "regions");
    reference.bgra[4 * 3 + 1] = 255;

    // Round 8: a cover scored as opacity and ink apart. The composed plane is an
    // opaque grey fill over the whole top row with half-alpha ink on the first
    // column; the ink plane holds the ink alone.
    std::vector<std::uint32_t> composed(8, 0), ink(8, 0);
    for (int x = 0; x < 4; ++x)
        composed[x] = 0xff808080U;
    composed[0] = 0xff404040U;
    ink[0] = 0x80000000U;
    auto covered = rectangle_sums(reference, source.data(), composed, 0, 0, 4, 1, &ink);
    // Source ink: x 0..1. F = 1 everywhere (fill under the ink too), D = .5 on x 0.
    expect(near(covered.source, 2) && near(covered.drawn, 128. / 255.), "cover ink only");
    expect(near(covered.uncovered, 0) && near(covered.hidden, 2) && near(covered.fill, 4) && near(covered.fill_paper, 2), "cover opacity");
    // Paper pixels x 2..3: fill 0x80 against source red 200 / green 0: step max(|128-200|, 128) = 128.
    expect(covered.fill_step_pixels == 2 && near(covered.fill_step, 256) && covered.fill_visible == 2, "fill step");
    // Without the ink plane the same plane is all ink (round 7 meaning).
    auto legacy = rectangle_sums(reference, source.data(), composed, 0, 0, 4, 1);
    expect(near(legacy.hidden, 0) && near(legacy.fill, 0) && near(legacy.drawn, 4) && near(legacy.uncovered, 0), "legacy plane");
    // A see-through cover leaves part of the source visible: F = .5, D = 0.
    std::vector<std::uint32_t> faint(8, 0), none(8, 0);
    faint[1] = 0x80404040U;
    auto partial = rectangle_sums(reference, source.data(), faint, 1, 0, 1, 1, &none);
    expect(near(partial.uncovered, 1 - 128. / 255.) && near(partial.hidden, 128. / 255.), "partial cover");
    auto image_cover = image_sums(reference, source.data(), composed, &ink);
    expect(near(image_cover.regions[1].hidden, 2) && near(image_cover.fill_outside, 0), "image cover");
    // Seam: the bottom row is untouched paper (red 200, green 0) below the grey fill of
    // x 2..3 (paper in the reference): two edges of step 128. Ink pixels make none.
    expect(image_cover.regions[1].seam_edges == 2 && near(image_cover.regions[1].seam_step, 256) &&
               image_cover.regions[1].seam_visible == 2,
           "seam");
    const auto source_letters=[](int x,int){return x<4 || x>=9 ? 255:0;};
    expect(word_gap(14,6,0,4,source_letters)==5,"true gap inside one recognized token");
    expect(word_gap(14,6,0,4,[](int,int){return 128;})==0,"drawn letters close the source separator");
    expect(word_gap(14,6,0,4,[](int x,int){return x<4 ? 255:0;})==-1,"missing right word");
    std::printf("{\"event\":\"rerender_fit_tests\",\"passed\":%s,\"failures\":%d}\n", failures ? "false" : "true", failures);
    return failures ? 1 : 0;
}
