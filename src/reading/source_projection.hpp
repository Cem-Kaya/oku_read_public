#pragma once
// Geometry metadata only. Maps generated glyphs; never reads capture pixels.
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace okuread::reading_fixture
{
struct ProjectionPoint
{
    double x{}, y{};
};
struct SourceProjection
{
    std::array<double, 9> forward{}, inverse{};
    double width{}, height{};
    int raster_width{}, raster_height{};

    static std::optional<ProjectionPoint> map(const std::array<double, 9> &matrix, double x, double y)
    {
        const auto denominator = matrix[6] * x + matrix[7] * y + matrix[8];
        if (!std::isfinite(denominator) || std::abs(denominator) < 1e-12)
            return {};
        ProjectionPoint result{(matrix[0] * x + matrix[1] * y + matrix[2]) / denominator,
                               (matrix[3] * x + matrix[4] * y + matrix[5]) / denominator};
        return std::isfinite(result.x) && std::isfinite(result.y) ? std::optional(result) : std::nullopt;
    }
};

// TL, TR, BR, BL relative to the reading box. The normal half-pixel fringe
// preserves pixel-centre coverage. A single horizontal clipped column may
// retain its original drawing frame; rasterization still writes ONLY the
// reading box. This preserves glyph fitting instead of shrinking the font.
inline std::optional<SourceProjection> source_projection(const std::array<float, 8> &quad, int width, int height)
{
    if (width <= 0 || height <= 0)
        return {};
    std::array<ProjectionPoint, 4> p;
    double twice_area{};
    bool clipped_left{},clipped_right{};
    for (unsigned i = 0; i < 4; ++i)
    {
        p[i] = {quad[2 * i], quad[2 * i + 1]};
        if (!std::isfinite(p[i].x) || !std::isfinite(p[i].y) || p[i].x < -1.5001 || p[i].y < -.5001 ||
            p[i].x > width + 1.5001 || p[i].y > height + .5001)
            return {};
        clipped_left=clipped_left || p[i].x<-.5001;
        clipped_right=clipped_right || p[i].x>width+.5001;
    }
    if(clipped_left || clipped_right) {
        if(clipped_left && clipped_right)return {};
        if(height<8 || width+1LL<2LL*height)return {};
        for(const auto& edge:{std::pair{0U,1U},std::pair{3U,2U}}) {
            const auto dx=p[edge.second].x-p[edge.first].x,dy=p[edge.second].y-p[edge.first].y;
            if(dx<=0 || std::abs(dy)*4>dx)return {};
        }
    }
    for (unsigned i = 0; i < 4; ++i)
    {
        const auto a = p[(i + 1) % 4], b = p[(i + 2) % 4];
        const auto cross = (a.x - p[i].x) * (b.y - a.y) - (a.y - p[i].y) * (b.x - a.x);
        if (!std::isfinite(cross) || cross <= 1e-6)
            return {}; // Refuse folded, reversed or degenerate mappings.
        twice_area += p[i].x * a.y - p[i].y * a.x;
    }
    const auto dx1 = p[1].x - p[2].x, dx2 = p[3].x - p[2].x,
               dy1 = p[1].y - p[2].y, dy2 = p[3].y - p[2].y,
               dx3 = p[0].x - p[1].x + p[2].x - p[3].x,
               dy3 = p[0].y - p[1].y + p[2].y - p[3].y;
    double g{}, h{};
    if (std::abs(dx3) + std::abs(dy3) > 1e-9)
    {
        const auto determinant = dx1 * dy2 - dx2 * dy1;
        if (std::abs(determinant) < 1e-9)
            return {};
        g = (dx3 * dy2 - dx2 * dy3) / determinant;
        h = (dx1 * dy3 - dx3 * dy1) / determinant;
    }
    SourceProjection result;
    auto &m = result.forward;
    m = {p[1].x - p[0].x + g * p[1].x, p[3].x - p[0].x + h * p[3].x, p[0].x,
         p[1].y - p[0].y + g * p[1].y, p[3].y - p[0].y + h * p[3].y, p[0].y, g, h, 1};
    const auto determinant = m[0] * (m[4] * m[8] - m[5] * m[7]) -
                             m[1] * (m[3] * m[8] - m[5] * m[6]) +
                             m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-9)
        return {};
    result.inverse = {m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
                      m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
                      m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
    for (auto &coefficient : result.inverse)
        coefficient /= determinant;
    for (const auto u : {0.0, 1.0})
        for (const auto v : {0.0, 1.0})
            if (g * u + h * v + 1 <= 1e-6)
                return {}; // No projective horizon in the word interior.
    result.width = (std::hypot(p[1].x - p[0].x, p[1].y - p[0].y) +
                    std::hypot(p[2].x - p[3].x, p[2].y - p[3].y)) * .5;
    result.height = twice_area * .5 / result.width;
    if ((clipped_left || clipped_right) && (result.height < 8 || result.width < 2 * result.height))
        return {};
    if (!std::isfinite(result.height) || result.width <= 0 || result.height <= 0 ||
        result.width > 8193 || result.height > 8193)
        return {};
    result.raster_width = std::max(1, static_cast<int>(std::ceil(result.width)));
    result.raster_height = std::max(1, static_cast<int>(std::ceil(result.height)));
    if (static_cast<long long>(result.raster_width) * result.raster_height > 1048576)
        return {};
    return result;
}
} // namespace okuread::reading_fixture
