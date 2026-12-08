#pragma once
// Glyph coverage rasterization, projected column fill, caption spacing, and
// native pixel copy. Preserves all Owner Decision 0024 raster comparison switches.
// Implemented in src/raster/glyph_coverage.cpp.
#include "glyph_fit.hpp"

namespace okuread::reading_fixture::native
{
bool compressed_approximation(const SourceWord &word);
void compressed_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                         std::span<unsigned char> coverage, std::span<unsigned char> paper, RasterWorkspace &workspace);
int projected_column_request(std::span<const unsigned char> alpha, int width, int height, int frame_width);
int projected_column_request(std::span<const unsigned char> alpha, int plane_width, int plane_height,
                             int frame_width, int width, double scale, double shift);
GlyphPlaneInk glyph_plane_ink(std::span<const unsigned char> alpha, int width, int height);
void fill_projected_columns(std::span<unsigned char> coverage, std::span<const unsigned char> paper,
                            int stride, int width, int height, int requested, ProjectedColumnScratch &scratch);
std::vector<SpacedTextRun> space_caption_runs(const SourceWord &word, const LatinOutlines *outlines,
                                              int raster_width, XFORM exact);
GlyphPlane draw_glyph_plane(const SourceWord &word, SourceBox natural, HFONT font, const XFORM &exact,
                            int raster_width, int raster_height, RasterWorkspace &workspace, bool projected,
                            bool below = false);
bool plain_on_grid(const SourceWord &word, const RasterWorkspace &workspace) noexcept;
void plain_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                    std::span<unsigned char> coverage, std::span<unsigned char> paper,
                    RasterWorkspace &workspace, RowTypography typography);
std::optional<NativePixelCopy> native_pixel_copy(const SourceWord &word, const SourceProjection &projection,
                                                 const GlyphPlane &plane, int first, int width, int height);
void project_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                      std::span<unsigned char> coverage, std::span<unsigned char> paper,
                      RasterWorkspace &workspace, RowTypography row = {});
} // namespace okuread::reading_fixture::native
