#pragma once
// Re-render fit score (UI council rounds 7-9). Compares the overlay the
// product actually drew with a frozen reference of the source ink.
//
// Reference: one RGBA image per supplied file, made once from hand-typed
// region labels (tools/prototype/rerender_reference.py) and never from the
// product's own measurements. R = source ink membership 0..255, G = 255 where
// the reference is defined (a labelled text region minus ignored marks),
// B = labelled region number 1..255 (0 outside).
//
// Drawn: the composed overlay alpha (premultiplied ARGB, blocks composed
// "over" in drawing order), as it would be shown over the source.
//
// All sums are over known pixels only. With S = source ink, D = drawn alpha
// (both 0..1): intersection = sum min(S,D), union = sum max(S,D),
// uncovered = sum max(0,S-D) (source strokes left visible), spill =
// sum max(0,D-S) (new ink where the source has none). Hence
// drawn = source - uncovered + spill exactly, and soft IoU =
// intersection / union. Colours are mean straight RGB over pixels where
// S >= 0.75 (source) and D >= 0.75 (drawn). Numbers only leave this code.
//
// Round 8: a cover (decision 0026) is scored as opacity and ink separately.
// D is then the ink plane alone (the overlay drawn without the cover) and O
// the composed alpha with it; the cover's own opacity is F = (O - D) / (1 - D),
// since the letters go "over" the fill. Uncovered becomes max(0, S(1-F) - D):
// source ink a person still sees beside ours. hidden = sum S*F (source ink the
// cover paints over), fill = sum F, fill_paper = sum F*(1-S) (paper repainted),
// and over clearly paper pixels of a solid fill (F >= .95, D <= .05, S <= .05)
// fill_step is the largest channel difference between the fill and the source
// pixel it replaced (fill_visible counts steps above 12 levels); this also
// counts anti-aliased fringe the cover rightly erased. The seam is what a viewer
// sees at the patch edge: for every solid fill pixel with no drawn ink beside a
// 4-neighbour that is not filled, not inked by us and plain paper in the
// reference, the largest channel difference between the fill and that
// neighbour's source pixel (seam_step, seam_edges, seam_visible above 12, by the
// filled pixel's region; whole images only). Without a cover O = D, F = 0, and
// every round 7 number is unchanged.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <vector>

namespace okuread::rerender_fit
{
struct Sums
{
    double source{}, drawn{}, intersection{}, union_{}, uncovered{}, spill{};
    double hidden{}, fill{}, fill_paper{}, fill_step{}, seam_step{};
    std::array<double, 3> source_rgb{}, drawn_rgb{};
    std::uint64_t source_pixels{}, drawn_pixels{}, known{}, pixels{}, fill_step_pixels{}, fill_visible{}, seam_edges{}, seam_visible{};
    // o: composed opacity with the cover; negative when there is no separate ink plane.
    void add(double s, double d, const std::uint8_t *source_bgra, std::uint32_t drawn_argb, double o = -1)
    {
        ++pixels;
        ++known;
        const double f = o < 0 || d >= 1 ? 0. : std::clamp((o - d) / (1 - d), 0., 1.);
        source += s;
        drawn += d;
        intersection += std::min(s, d);
        union_ += std::max(s, d);
        uncovered += std::max(0., s * (1 - f) - d);
        spill += std::max(0., d - s);
        hidden += s * f;
        fill += f;
        fill_paper += f * (1 - s);
        if (f >= .95 && d <= .05 && s <= .05 && (drawn_argb >> 24))
        {
            int step{};
            for (int c = 0; c < 3; ++c)
                step = std::max(step, std::abs(static_cast<int>(std::min(255U, ((drawn_argb >> (16 - 8 * c)) & 255U) * 255U / (drawn_argb >> 24))) -
                                               static_cast<int>(source_bgra[2 - c])));
            fill_step += step;
            ++fill_step_pixels;
            fill_visible += step > 12;
        }
        if (s >= .75)
        {
            ++source_pixels;
            for (int c = 0; c < 3; ++c)
                source_rgb[c] += source_bgra[2 - c];
        }
        const auto alpha = drawn_argb >> 24;
        if (d >= .75 && alpha)
        {
            ++drawn_pixels;
            for (int c = 0; c < 3; ++c)
                drawn_rgb[c] += std::min(255.,
                    static_cast<double>((drawn_argb >> (16 - 8 * c)) & 255U) * 255. / alpha);
        }
    }
    double iou() const { return union_ > 0 ? intersection / union_ : 0.; }
};

// Premultiplied ARGB "over": plane = block + plane * (1 - block alpha).
inline void compose_over(std::vector<std::uint32_t> &plane, int width, int height, const unsigned *block,
                         int x, int y, int block_width, int block_height)
{
    for (int row = std::max(0, -y); row < block_height && y + row < height; ++row)
        for (int column = std::max(0, -x); column < block_width && x + column < width; ++column)
        {
            const auto top = block[static_cast<std::size_t>(row) * block_width + column];
            const auto alpha = top >> 24;
            if (!alpha)
                continue;
            auto &under = plane[static_cast<std::size_t>(y + row) * width + x + column];
            std::uint32_t out{};
            for (int shift = 0; shift <= 24; shift += 8)
            {
                const auto a = (top >> shift) & 255U, b = (under >> shift) & 255U;
                out |= std::min(255U, a + (b * (255U - alpha) + 127U) / 255U) << shift;
            }
            under = out;
        }
}

struct Reference
{
    int width{}, height{};
    std::vector<std::uint8_t> bgra; // B = region, G = known, R = ink
    std::uint8_t ink(std::size_t i) const { return bgra[4 * i + 2]; }
    bool known(std::size_t i) const { return bgra[4 * i + 1] >= 128; }
    std::uint8_t region(std::size_t i) const { return bgra[4 * i]; }
};

// Width of the clear interval through a labelled word separator. Ink at
// its middle closes the gap. -1 means no flanking ink within two row heights.
template<class InkAt>
int word_gap(int width, int middle, int top, int bottom, InkAt ink_at)
{
    const auto occupied = [&](int x) {
        int hits=0;
        for (int y=top; y<bottom; ++y) hits += ink_at(x,y)>=128;
        return hits>=std::max(1,(bottom-top)/16);
    };
    if (occupied(middle)) return 0;
    const int reach=std::max(8,2*(bottom-top));
    int left=middle-1, right=middle+1;
    while (left>=0 && middle-left<=reach && !occupied(left)) --left;
    while (right<width && right-middle<=reach && !occupied(right)) ++right;
    if (left<0 || right>=width || middle-left>reach || right-middle>reach) return -1;
    return right-left-1;
}

// Sums over the known pixels of a rectangle (clipped to the image). ink: the
// overlay drawn without its cover (round 8), or null when plane is all ink.
inline Sums rectangle_sums(const Reference &reference, const std::uint8_t *source_bgra,
                           const std::vector<std::uint32_t> &plane, int x, int y, int width, int height,
                           const std::vector<std::uint32_t> *ink = nullptr)
{
    Sums sums;
    const int left = std::max(0, x), top = std::max(0, y);
    const int right = std::min(reference.width, x + width), bottom = std::min(reference.height, y + height);
    for (int row = top; row < bottom; ++row)
        for (int column = left; column < right; ++column)
        {
            const auto i = static_cast<std::size_t>(row) * reference.width + column;
            if (!reference.known(i))
            {
                ++sums.pixels;
                continue;
            }
            const double o = (plane[i] >> 24) / 255.;
            sums.add(reference.ink(i) / 255., ink ? ((*ink)[i] >> 24) / 255. : o, source_bgra + 4 * i, plane[i], ink ? o : -1.);
        }
    return sums;
}

struct ImageSums
{
    std::array<Sums, 256> regions{};             // index 0 unused
    double drawn_outside{};                      // ink alpha mass outside every labelled region
    std::uint64_t strong_outside{};              // drawn pixels >= 0.5 outside labels
    double fill_outside{};                       // cover opacity outside labels (round 8)
};
inline ImageSums image_sums(const Reference &reference, const std::uint8_t *source_bgra,
                            const std::vector<std::uint32_t> &plane, const std::vector<std::uint32_t> *ink = nullptr)
{
    ImageSums result;
    const auto n = static_cast<std::size_t>(reference.width) * reference.height;
    for (std::size_t i = 0; i < n; ++i)
    {
        const double o = (plane[i] >> 24) / 255., d = ink ? ((*ink)[i] >> 24) / 255. : o;
        if (!reference.known(i))
        {
            result.drawn_outside += d;
            result.strong_outside += d >= .5;
            result.fill_outside += d < 1 ? std::clamp((o - d) / (1 - d), 0., 1.) : 0.;
            continue;
        }
        result.regions[reference.region(i)].add(reference.ink(i) / 255., d, source_bgra + 4 * i, plane[i], ink ? o : -1.);
        if (!ink || d > .05 || o < .95 || !(plane[i] >> 24))
            continue;
        const auto x = static_cast<int>(i % static_cast<std::size_t>(reference.width)), y = static_cast<int>(i / static_cast<std::size_t>(reference.width));
        const int dx[4]{1, -1, 0, 0}, dy[4]{0, 0, 1, -1};
        for (int k = 0; k < 4; ++k)
        {
            const int nx = x + dx[k], ny = y + dy[k];
            if (nx < 0 || ny < 0 || nx >= reference.width || ny >= reference.height)
                continue;
            const auto j = static_cast<std::size_t>(ny) * reference.width + nx;
            const double oj = (plane[j] >> 24) / 255., dj = ((*ink)[j] >> 24) / 255.;
            if (!reference.known(j) || reference.ink(j) > 12 || oj > .05 || dj > .05)
                continue;
            int step{};
            for (int c = 0; c < 3; ++c)
                step = std::max(step, std::abs(static_cast<int>(std::min(255U, ((plane[i] >> (16 - 8 * c)) & 255U) * 255U / (plane[i] >> 24))) -
                                               static_cast<int>(source_bgra[4 * j + 2 - c])));
            auto &region = result.regions[reference.region(i)];
            region.seam_step += step;
            ++region.seam_edges;
            region.seam_visible += step > 12;
        }
    }
    return result;
}
} // namespace okuread::rerender_fit
