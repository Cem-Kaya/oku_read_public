// Window-free checks of the Report an issue picture helpers. Generated pixels
// only: no screen capture, window or clipboard access.
#include "report_image.hpp"
#include <cstdio>
#include <vector>

namespace
{
using namespace okuread::native_ui::report;
unsigned checks{}, failures{};
void check(bool ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        std::fprintf(stderr, "native_report_image: %s\n", what);
    }
}
std::uint32_t channel(std::uint32_t p, unsigned shift) { return (p >> shift) & 0xffU; }

void panels()
{
    check(!plan_panel({}).has_value(), "no display has no plan");
    const Area hd[]{{0, 0, 1920, 1080}};
    auto plan = plan_panel(hd);
    check(plan && plan->width == 1920 && plan->height == 1080 && plan->scale() == 1.0, "1080p keeps every pixel");
    const Area uhd[]{{0, 0, 3840, 2160}};
    plan = plan_panel(uhd);
    check(plan && plan->width == 3840 && plan->height == 2160, "one 4K display keeps every pixel");
    const Area pair[]{{0, 0, 3840, 2160}, {3840, 0, 3840, 2160}};
    plan = plan_panel(pair);
    check(plan && std::int64_t(plan->width) * plan->height <= PanelLimits{}.pixels, "two 4K displays fit the cap");
    check(plan && std::abs(double(plan->width) / plan->height - 7680.0 / 2160.0) < 0.01, "span keeps its aspect ratio");
    // Mixed orientation, negative coordinates, a 32:9 panel and a gap.
    const Area mixed[]{{-1080, -400, 1080, 1920}, {0, 0, 5120, 1440}};
    plan = plan_panel(mixed);
    check(plan && plan->desktop == Area{-1080, -400, 6200, 1920}, "bounding box covers every display");
    check(plan && plan->width <= 6200 && plan->height <= 1920 && plan->width > plan->height, "mixed layout plans");
    if (plan)
    {
        const auto portrait = plan->place(mixed[0]), wide = plan->place(mixed[1]);
        check(portrait.x == 0 && portrait.y == 0 && portrait.height > portrait.width, "portrait stays portrait");
        check(portrait.x + portrait.width == wide.x, "adjacent displays tile without a seam");
        check(wide.right() <= plan->width && wide.bottom() <= plan->height, "placement stays inside the panel");
    }
    const Area tall[]{{0, 0, 1080, 1920}, {0, 1920, 1080, 1920}, {0, 3840, 1080, 1920}, {0, 5760, 1080, 1920},
                      {0, 7680, 1080, 1920}};
    plan = plan_panel(tall);
    check(plan && plan->height <= 8192 && std::int64_t(plan->width) * plan->height <= PanelLimits{}.pixels,
          "a tall stack respects both caps");
    const Area empty[]{{0, 0, 0, 1080}};
    check(!plan_panel(empty).has_value(), "an empty display is refused");
}

void resampling()
{
    Image source(4, 2, 0x00102030U), same(4, 2, 0);
    resample(source.in(), same.out());
    check(same.at(3, 1) == 0xff102030U, "equal size copies and makes opaque");
    // Black/white checkerboard halves to mid grey.
    Image board(4, 4, 0);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            board.out().row(y)[x] = (x + y) % 2 ? 0xffffffffU : 0xff000000U;
    Image half(2, 2, 0);
    resample(board.in(), half.out());
    check(half.at(0, 0) == 0xff808080U && half.at(1, 1) == 0xff808080U, "2:1 averages each block");
    // Uneven ratio: a uniform colour stays uniform and every pixel is written.
    Image flat(7, 5, 0xff336699U), small(3, 2, 0);
    resample(flat.in(), small.out());
    bool uniform = true;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            uniform = uniform && small.at(x, y) == 0xff336699U;
    check(uniform, "uneven ratio keeps a uniform colour");
    // Writing into a sub-rectangle leaves the rest alone.
    Image panel(6, 6, 0xff000000U);
    resample(flat.in(), panel.out().part({2, 1, 3, 2}));
    check(panel.at(1, 1) == 0xff000000U && panel.at(2, 1) == 0xff336699U && panel.at(4, 2) == 0xff336699U &&
              panel.at(5, 2) == 0xff000000U && panel.at(2, 3) == 0xff000000U,
          "sub-rectangle resampling stays inside");
}

void blending()
{
    check(over(0xff123456U, 0xffabcdefU) == 0xffabcdefU, "opaque source replaces");
    check(over(0xff123456U, 0) == 0xff123456U, "transparent source keeps");
    const auto red = over(0xffffffffU, 0x80800000U); // premultiplied half red over white
    check(channel(red, 16) == 255 && channel(red, 8) == 127 && channel(red, 0) == 127 && (red >> 24) == 255,
          "premultiplied half alpha blends like a layered window");
    // A 4x4 layer at desktop (-2,-2) over a 4x4 target at (0,0), clipped to one pixel column.
    Image target(4, 4, 0xff000000U), layer(4, 4, 0xffffffffU);
    const auto blended = blend_over(target.out(), {0, 0, 4, 4}, layer.in(), {-2, -2, 4, 4}, {1, -10, 1, 100});
    check(blended == 2, "clip, layer and target intersect");
    check(target.at(1, 0) == 0xffffffffU && target.at(1, 1) == 0xffffffffU && target.at(1, 2) == 0xff000000U &&
              target.at(0, 0) == 0xff000000U,
          "only the clipped part changes");
    check(blend_over(target.out(), {0, 0, 4, 4}, layer.in(), {10, 10, 4, 4}, {0, 0, 100, 100}) == 0,
          "a layer elsewhere blends nothing");
}

void layout_and_budget()
{
    const auto layout = stack(800, 450, 40);
    check(layout.width == 800 && layout.height == 980, "two bands and two panels");
    check(layout.original_label.y == 0 && layout.original.y == 40 && layout.rendered_label.y == 490 &&
              layout.rendered.y == 530 && layout.rendered.bottom() == layout.height,
          "original above, rendered below");
    check(shrink(1.0, 5, 10) == 1.0, "within budget keeps the factor");
    const auto next = shrink(1.0, 16'000'000, 8'000'000);
    check(next && *next < 0.71 && *next > 0.5, "over budget shrinks by about the square root");
    check(!shrink(0.3, 40'000'000, 8'000'000).has_value(), "too small gives up");
    Image owned(3, 3, 0xffffffffU);
    Image moved = std::move(owned);
    check(owned.width() == 0 && moved.width() == 3 && moved.at(2, 2) == 0xffffffffU, "move transfers pixels");
    moved.wipe();
    check(moved.width() == 0 && moved.height() == 0, "wipe releases");
}
} // namespace

int main()
{
    panels();
    resampling();
    blending();
    layout_and_budget();
    std::printf("{\"event\":\"native_report_image\",\"checks\":%u,\"failures\":%u}\n", checks, failures);
    return failures ? 1 : 0;
}
