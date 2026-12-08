#pragma once
// Line-level glyph rasterization driver. Implemented in src/raster/line_raster.cpp.
#include "glyph_coverage.hpp"

namespace okuread::reading_fixture::native
{
unsigned rasterize_line(const SourceLine &source, Appearance appearance, bool text_only, RasterPalette colors,
                        HFONT font, Bitmap &canvas, RasterWorkspace &workspace,
                        const std::atomic<bool> *revoked = nullptr,
                        const GlyphFontSet *weight_fonts = nullptr, PaperCover cover = PaperCover::none,
                        std::atomic<unsigned> *covered_words = nullptr,
                        std::span<const SourceLine> context = {});
} // namespace okuread::reading_fixture::native
