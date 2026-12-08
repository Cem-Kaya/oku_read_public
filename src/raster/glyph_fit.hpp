#pragma once
// Glyph outline measurement, row typography, condensed face fitting, letter
// placement, and weight font sets. Implemented in src/raster/glyph_fit.cpp.
#include "raster_types.hpp"

namespace okuread::reading_fixture::native
{
std::pair<double, double> glyph_scales(double box_width, double box_height,
                                       double natural_width, double natural_height);
XFORM fitted_glyph_transform(SourceBox natural, double width, double height,
                             double raster_scale_x, double raster_scale_y, int x = 0, int y = 0);
RowTypography row_typography(const SourceLine &source, std::span<const SourceBox> outlines,
                             std::span<const int> cap_heights = {});
void align_to_row(XFORM &transform, const SourceWord &word, SourceBox natural, RowTypography row,
                  double width, double height, double top, double raster_x, double raster_y,
                  int x = 0, int y = 0);
XFORM plain_glyph_transform(const SourceWord &word, SourceBox natural, RowTypography row, int x = 0, int y = 0);
SourceBox measure_ink_path(HDC dc, const SourceWord &word, RasterWorkspace &workspace);
int font_cap_height(HDC dc, const LatinOutlines *outlines);
HFONT condensed_display_font(std::uint8_t tier = 0);

struct BarredCapitalI
{
    HFONT font{};
    LONG left{}, top{}, right{}, bottom{};
    BarredCapitalI();
    ~BarredCapitalI();
};

struct PlacedLetter { wchar_t character{}; XFORM transform{}; HFONT font{}; };
using LetterPlacement = std::array<PlacedLetter, LetterBands::capacity>;

bool source_has_i_bars(const SourceWord &word, LetterBand band);
bool place_letters(const SourceWord &word, int width, int height,
                   const LatinOutlines *outlines, LetterPlacement &placement);
HFONT fit_condensed_display(HDC dc, const SourceWord &word, SourceBox &natural, RowTypography &row,
                            RasterWorkspace &workspace, HFONT source_font = nullptr, int previous_cap = 0);

GlyphFontSet create_glyph_font_set(int height = -32) noexcept;
void destroy_glyph_font_set(GlyphFontSet &set) noexcept;
void prepare_glyph_font_set(const GlyphFontSet &set) noexcept;
} // namespace okuread::reading_fixture::native
