// Derived from OkuFlow src/common/uct_color_policy.hpp at c0e33a22bcdd9e711a114d3c155134b36242534d.
// See third_party/okuflow/LICENSE and provenance inventories.
// Private, first-party integer decisions shared by worker and CUDA color sampling.
#pragma once

#if defined(__CUDACC__)
#define OKUREAD_UCT_COLOR_HD __host__ __device__
#else
#define OKUREAD_UCT_COLOR_HD
#endif

namespace okuread::prototype::color_policy {

struct Rgb { int channel[3]; };

OKUREAD_UCT_COLOR_HD inline int BodySampleStep(int width, int height)
{
    // Small glyph cores can be only one source pixel wide. Visit every pixel
    // within this fixed dense-sampling budget so a 2px lattice cannot miss a
    // stem and promote its blur halo to representative ink. Larger bodies
    // retain their existing stride and all perimeter/endpoint decisions.
    if (width > 0 && height > 0 && width <= 4096 / height) return 1;
    // Preserve the existing 2px grid within its old body-sampling budget.
    // Larger source words use a bounded grid instead of losing their colors
    // solely because their pixel area crossed 262144.
    int step = 2;
    while (width > 0 && height > 0 &&
           ((static_cast<long long>(width) + step - 1) / step) *
           ((static_cast<long long>(height) + step - 1) / step) > 65536)
        step *= 2;
    return step;
}

OKUREAD_UCT_COLOR_HD inline int Median(const unsigned* histogram, unsigned count)
{
    unsigned total = 0;
    for (int value = 0; value < 256; ++value) {
        total += histogram[value];
        if (total > count / 2) return value;
    }
    return 0;
}

OKUREAD_UCT_COLOR_HD inline bool Compatible(const unsigned char* bgra, const Rgb& color)
{
    for (int channel = 0; channel < 3; ++channel) {
        const int delta = int(bgra[2 - channel]) - color.channel[channel];
        if (delta < -24 || delta > 24) return false;
    }
    return true;
}

OKUREAD_UCT_COLOR_HD inline bool CompatibleRgb(const int rgb[3], const Rgb& color)
{
    for (int channel = 0; channel < 3; ++channel) {
        const int delta = rgb[channel] - color.channel[channel];
        if (delta < -24 || delta > 24) return false;
    }
    return true;
}

// Twelve 30-degree hue sectors from integer RGB, by comparison only, so host
// and device agree exactly on every boundary. The angle is that of
// (2R-G-B, sqrt(3)(G-B)): red 0, yellow 60 (bin 2), green 120, cyan 180,
// blue 240, magenta 300. Each sector includes its lower boundary. Grey has
// no hue (-1).
OKUREAD_UCT_COLOR_HD inline int HueBin12(int red, int green, int blue)
{
    int x = 2 * red - green - blue, y = green - blue;
    if (!x && !y) return -1;
    int half = 0;
    if (y < 0 || (y == 0 && x < 0)) { x = -x; y = -y; half = 6; }
    // Now 0 <= angle < 180. Boundaries: 30 deg at 3y == x, 60 at y == x,
    // 90 at x == 0, 120 at y == -x, 150 at 3y == -x.
    if (x > 0) return half + (3 * y < x ? 0 : y < x ? 1 : 2);
    return half + (y > -x ? 3 : 3 * y > -x ? 4 : 5);
}

OKUREAD_UCT_COLOR_HD inline bool InHuePair(int bin, int first)
{
    return first >= 0 && bin >= 0 && (bin == first || bin == (first + 1) % 12);
}

// The adjacent pair of hue sectors holding the most hits; the lowest first
// sector wins a tie. Returns -1 when no sector has a hit.
OKUREAD_UCT_COLOR_HD inline int BestHuePair(const unsigned* bins, unsigned& pairHits)
{
    int best = -1;
    pairHits = 0;
    for (int bin = 0; bin < 12; ++bin) {
        const unsigned hits = bins[bin] + bins[(bin + 1) % 12];
        if (hits > pairHits) { pairHits = hits; best = bin; }
    }
    return best;
}

OKUREAD_UCT_COLOR_HD inline int Endpoint(const unsigned* lumaHistogram, unsigned count, int side)
{
    // Opaque ink occupies the darker/lighter tail; AA blends cannot drag an
    // arithmetic mean toward paper. Include all ties at the quartile boundary.
    const unsigned rank = (count + 3) / 4;
    unsigned total = 0;
    for (int i = 0; i < 256; ++i) {
        const int value = side == 0 ? i : 255 - i;
        total += lumaHistogram[value];
        if (total >= rank) return value;
    }
    return side == 0 ? 0 : 255;
}

OKUREAD_UCT_COLOR_HD inline int AdjacentBackground(
    const unsigned sideCounts[4][2], const unsigned* sideTotals)
{
    // The immediately touching surface outranks a distant expanded ring.
    // Four independent sides are required: missing/clipped or mixed edges
    // keep the conservative body/corner/expanded-strip policy below.
    for (int color = 0; color < 2; ++color) {
        bool all = true;
        for (int side = 0; side < 4; ++side)
            all = all && sideTotals[side] >= 3 &&
                  sideCounts[side][color] * 4 >= sideTotals[side] * 3;
        if (all) return color;
    }
    return -1;
}

OKUREAD_UCT_COLOR_HD inline int Background(const unsigned* bodyCounts,
    const unsigned sideCounts[4][2], const unsigned* sideTotals,
    const unsigned* cornerVotes, bool& useRing)
{
    int support[2]{};
    for (int side = 0; side < 4; ++side)
        for (int color = 0; color < 2; ++color)
            if (sideTotals[side] >= 3 && sideCounts[side][color] * 4 >= sideTotals[side] * 3)
                ++support[color];
    for (int color = 0; color < 2; ++color)
        if (support[color] >= 3 && cornerVotes[color] >= 2) {
            useRing = true;
            return color;
        }
    useRing = false;
    // A neighboring surface cannot win by ring area alone. In-box corners
    // resolve button edges; a genuinely ambiguous tight box keeps the old
    // minority-ink fallback rather than inventing a spatial segmentation.
    if (cornerVotes[0] != cornerVotes[1] &&
        (cornerVotes[0] >= 2 || cornerVotes[1] >= 2))
        return cornerVotes[0] > cornerVotes[1] ? 0 : 1;
    return bodyCounts[0] <= bodyCounts[1] ? 1 : 0;
}

} // namespace okuread::prototype::color_policy

#undef OKUREAD_UCT_COLOR_HD
