#include "glyph_fit.hpp"

namespace okuread::reading_fixture::native
{
bool LatinOutlines::bounds(std::wstring_view text, LONG &left, LONG &top, LONG &right, LONG &bottom, bool &any,
            unsigned *unmeasured) const noexcept
{
    unsigned seen = 0;
    for (const auto c : text)
    {
        const auto block = block_of(c);
        if (!block)
            return false;
        seen |= 1U << (block - 1);
    }
    // Acquire the state of every needed block before reading its glyphs.
    bool ready = true;
    for (unsigned i = 0; i < blocks; ++i)
        if (seen & (1U << i))
        {
            const auto state = states[i].load(std::memory_order_acquire);
            ready = ready && state == usable;
            if (state == unmeasured_block && unmeasured)
                *unmeasured |= 1U << i;
        }
    if (!ready)
        return false;

    LONG pen = 0, l = 0, t = 0, r = 0, b = 0;
    bool found = false;
    for (const auto c : text)
    {
        const auto &glyph = glyphs[static_cast<std::size_t>(c - first)];
        if (glyph.ink)
        {
            if (!found)
                l = pen + glyph.left, r = pen + glyph.right, t = glyph.top, b = glyph.bottom;
            else
            {
                l = std::min(l, pen + glyph.left);
                r = std::max(r, pen + glyph.right);
                t = std::min(t, glyph.top);
                b = std::max(b, glyph.bottom);
            }
            found = true;
        }
        pen += glyph.advance;
    }

    left = l, top = t, right = r, bottom = b, any = found;
    return true;
}
// Measures the blocks of `wanted` that were not tried yet. `dc` has the
// table's font selected, in the state rasterize_line measures in.
void LatinOutlines::extend(unsigned wanted, HDC dc) const noexcept
try
{
    const std::lock_guard lock(guard());
    for (unsigned i = 0; i < blocks; ++i)
        if ((wanted & (1U << i)) && states[i].load(std::memory_order_relaxed) == unmeasured_block)
            states[i].store(measure(i, dc) ? usable : unusable, std::memory_order_release);
}
catch (...)
{
}

bool LatinOutlines::enabled() noexcept
{
    wchar_t value[2]{};
    return (GetEnvironmentVariableW(L"OKUREAD_TEST_OUTLINE_TABLE", value, 2) != 1 || value[0] != L'0') &&
           (GetEnvironmentVariableW(L"OKUREAD_TEST_TRANSFORMED_GLYPHS", value, 2) != 1 || value[0] != L'1');
}

void LatinOutlines::prepare(HFONT font) noexcept
try
{
    if (!font || !enabled())
        return;
    Bitmap canvas({0, 0, 8, 8});
    if (!canvas.dc)
        return;
    // The state rasterize_line measures in.
    const auto previous = SelectObject(canvas.dc, font);
    const auto alignment = SetTextAlign(canvas.dc, TA_LEFT | TA_BASELINE);
    SetBkMode(canvas.dc, TRANSPARENT);
    if (const auto *table = of(font, canvas.dc))
        table->extend((1U << blocks) - 1, canvas.dc);
    if (alignment != GDI_ERROR)
        SetTextAlign(canvas.dc, alignment);
    SelectObject(canvas.dc, previous);
}
catch (...)
{
}

const LatinOutlines *LatinOutlines::of(HFONT font, HDC dc) noexcept
try
{
    LOGFONTW face{};
    if (GetObjectW(font, sizeof face, &face) != sizeof face)
        return nullptr;
    static std::vector<std::unique_ptr<LatinOutlines>> known;
    const LatinOutlines *table{};
    {
        const std::lock_guard lock(guard());
        for (const auto &entry : known)
            if (std::memcmp(&entry->face, &face, sizeof face) == 0)
                table = entry.get();
        if (!table)
        {
            if (known.size() >= 16)
                return nullptr;
            known.push_back(std::make_unique<LatinOutlines>());
            known.back()->face = face;
            table = known.back().get();
        }
    }
    if (table->states[0].load(std::memory_order_acquire) == unmeasured_block)
        table->extend(1, dc);
    return table->states[0].load(std::memory_order_acquire) == usable ? table : nullptr;
}
catch (...)
{
    return nullptr;
}

std::mutex &LatinOutlines::guard() noexcept
{
    static std::mutex value;
    return value;
}

bool LatinOutlines::path(HDC dc, std::wstring_view text, const INT *advances, std::vector<POINT> &points)
{
    points.clear();
    if (!BeginPath(dc))
        return false;
    const bool drawn = ExtTextOutW(dc, 0, 0, 0, nullptr, text.data(), static_cast<UINT>(text.size()), advances) && EndPath(dc);
    const auto size = drawn ? GetPath(dc, nullptr, nullptr, 0) : -1;
    bool read = size == 0;
    if (size > 0 && size <= 262144)
    {
        points.resize(static_cast<std::size_t>(size));
        std::vector<BYTE> kinds(points.size());
        read = GetPath(dc, points.data(), kinds.data(), size) == size;
    }
    AbortPath(dc);
    return read;
}

bool LatinOutlines::same_as_path(HDC dc, std::wstring_view text, std::vector<POINT> &points) const
{
    if (!path(dc, text, nullptr, points) || points.empty())
        return false;
    LONG pen = 0, left = 0, top = 0, right = 0, bottom = 0;
    bool found = false;
    for (const auto c : text)
    {
        const auto &glyph = glyphs[static_cast<std::size_t>(c - first)];
        if (glyph.ink)
        {
            left = found ? std::min(left, pen + glyph.left) : pen + glyph.left;
            right = found ? std::max(right, pen + glyph.right) : pen + glyph.right;
            top = found ? std::min(top, glyph.top) : glyph.top;
            bottom = found ? std::max(bottom, glyph.bottom) : glyph.bottom;
            found = true;
        }
        pen += glyph.advance;
    }
    LONG l = points[0].x, r = l, t = points[0].y, b = t;
    for (const auto point : points)
    {
        l = std::min(l, point.x);
        r = std::max(r, point.x);
        t = std::min(t, point.y);
        b = std::max(b, point.y);

    }
    return found && l == left && r == right && t == top && b == bottom;
}
// Measures one block into `glyphs`. Called with the guard held.
bool LatinOutlines::measure(unsigned block, HDC dc) const
{
    const auto saved = SaveDC(dc);
    if (!saved)
        return false;
    struct Restore { HDC dc; int saved; ~Restore() { AbortPath(dc); RestoreDC(dc, saved); } } restore{dc, saved};
    std::wstring set;
    if (block == 0)
    {
        // Letters first: where digits take the form of the text before
        // them, they are measured as they appear inside Latin words.
        for (wchar_t c = L'A'; c <= L'Z'; ++c) set.push_back(c);
        for (wchar_t c = L'a'; c <= L'z'; ++c) set.push_back(c);
        for (wchar_t c = L'0'; c <= L'9'; ++c) set.push_back(c);
    }
    for (wchar_t c = first; c <= last; ++c)
        if (block_of(c) == block + 1 && set.find(c) == std::wstring::npos)
            set.push_back(c);
    const wchar_t low = *std::min_element(set.begin(), set.end()), high = *std::max_element(set.begin(), set.end());
    std::vector<INT> widths(static_cast<std::size_t>(high - low) + 1);
    TEXTMETRICW metrics{};
    if (!GetCharWidth32W(dc, low, high, widths.data()) || !GetTextMetricsW(dc, &metrics) || metrics.tmHeight <= 0 ||
        metrics.tmHeight > 4096)
        return false;
    // Once with every glyph far from its neighbours, so that each point
    // belongs to one glyph, and once as TextOutW lays the string out.
    const LONG spacing = 8 * metrics.tmHeight;
    const std::vector<INT> apart(set.size(), static_cast<INT>(spacing));
    std::vector<POINT> spread, natural;
    if (!path(dc, set, apart.data(), spread) || !path(dc, set, nullptr, natural) || spread.empty() ||
        spread.size() != natural.size())
        return false;
    std::vector<LONG> pens(set.size());
    std::vector<Glyph> measured(set.size());
    LONG pen = 0;
    for (std::size_t k = 0; k < set.size(); ++k)
    {
        pens[k] = pen;
        const auto advance = widths[static_cast<std::size_t>(set[k] - low)];
        if (advance < 0 || advance > spacing / 4)
            return false;
        measured[k].advance = advance;
        pen += advance;
    }
    for (std::size_t i = 0; i < spread.size(); ++i)
    {
        const LONG shifted = spread[i].x + spacing / 2;
        if (shifted < 0)
            return false;
        const auto k = static_cast<std::size_t>(shifted / spacing);
        const LONG x = spread[i].x - static_cast<LONG>(k) * spacing, y = spread[i].y;
        if (k >= set.size() || x <= -spacing / 4 || x >= spacing / 4 || natural[i].x != pens[k] + x || natural[i].y != y)
            return false;
        auto &glyph = measured[k];
        if (!glyph.ink)
            glyph.left = glyph.right = x, glyph.top = glyph.bottom = y;
        else
        {
            glyph.left = std::min(glyph.left, x);
            glyph.right = std::max(glyph.right, x);
            glyph.top = std::min(glyph.top, y);
            glyph.bottom = std::max(glyph.bottom, y);
        }
        glyph.ink = true;
    }
    for (std::size_t k = 0; k < set.size(); ++k)
        glyphs[static_cast<std::size_t>(set[k] - first)] = measured[k];
    return block != 0 || (same_as_path(dc, L"0123456789", natural) && same_as_path(dc, L"AVATo.Wy,f1LT", natural));
}

// Fit natural ink uniformly, then stretch the axis with room.
std::pair<double, double> glyph_scales(double box_width, double box_height,
                                              double natural_width, double natural_height)
{
    const double sx = box_width / natural_width, sy = box_height / natural_height;
    const double uniform = std::min(sx, sy);
    // Cap horizontal stretch at 33%. Above 25%, allow at most another
    // 30% of the local ink height in width, even for long words.
    const double stretch_x = std::min(uniform * 1.33, uniform * 1.25 + .30 * box_height / natural_width);
    return {std::min(sx, stretch_x), std::min(sy, uniform * 1.10)};
}

XFORM fitted_glyph_transform(SourceBox natural, double width, double height,
                                    double raster_scale_x, double raster_scale_y, int x, int y)
{
    const auto [scale_x, scale_y] = glyph_scales(width, height, natural.width, natural.height);
    const double margin_x = (width - natural.width * scale_x) * .5;
    const double margin_y = (height - natural.height * scale_y) * .5;
    // GDI can leave a gap at the lower edge. Bias the origin down by up to
    // half a raster pixel where slack permits, keeping one pixel of the
    // existing bottom margin and preserving the vertical stroke scale.
    const double downward = std::clamp(margin_y - 1 / raster_scale_y, 0.0, .5 / raster_scale_y);

    XFORM transform{};
    transform.eM11 = static_cast<FLOAT>(scale_x * raster_scale_x);
    transform.eM22 = static_cast<FLOAT>(scale_y * raster_scale_y);
    transform.eDx = static_cast<FLOAT>(x + (margin_x - natural.x * scale_x) * raster_scale_x);
    transform.eDy = static_cast<FLOAT>(y + (margin_y + downward - natural.y * scale_y) * raster_scale_y);
    return transform;
}

RowTypography row_typography(const SourceLine &source, std::span<const SourceBox> outlines,
                                    std::span<const int> cap_heights)
{
    // A validated line contains at most 32 words.
    std::array<RowTypography, 32> votes{};
    if (source.words.size() > votes.size())
        return {};
    std::size_t count{};
    for (std::size_t i = 0; i < source.words.size(); ++i)
    {
        const auto &word = source.words[i];
        const auto natural = outlines[i];
        const int cap = cap_heights.empty() ? 1 : cap_heights[i];
        // Punctuation, detached marks, uncertain boxes and abnormally tall
        // boxes cannot supply the row's reference height.
        if (cap <= 0 || !word.has_quad || word.drawing != SourceWord::Drawing::replace || natural.height < 10 || word.text.size() < 2 ||
            !std::all_of(word.text.begin(), word.text.end(), row_letter))
            continue;
        const auto frame = upright_frame(word, 2);
        if (!frame)
            continue;
        const auto scale = (frame->bottom - frame->top) / natural.height;
        if (scale <= 0 || scale * natural.width > 1.22 * (frame->right - frame->left))
            continue;
        votes[count++] = {scale * cap, word.box.y + frame->top - natural.y * scale};
    }
    if (count < 2)
        return {};
    const auto median = [&](auto metric) {
        auto first = votes.begin(), middle = first + count / 2, last = first + count;
        std::nth_element(first, middle, last, [&](auto a, auto b) { return a.*metric < b.*metric; });
        const auto upper = (*middle).*metric;
        return count % 2 ? upper : .5 * (upper + (*std::max_element(first, middle,
            [&](auto a, auto b) { return a.*metric < b.*metric; })).*metric);
    };
    const RowTypography row{median(&RowTypography::scale), median(&RowTypography::baseline)};
    // Require agreement in size and in the baseline implied by the full
    // outline. The latter accounts for letters with descenders.
    const auto baseline_tolerance = std::max(1.5, (cap_heights.empty() ? 2.5 : .11) * row.scale);
    const auto agreeing = std::count_if(votes.begin(), votes.begin() + count, [&](auto vote) {
        return std::abs(vote.scale - row.scale) <= .12 * row.scale &&
               std::abs(vote.baseline - row.baseline) <= baseline_tolerance;
    });
    return agreeing >= 2 && static_cast<std::size_t>(agreeing) * 2 > count ? row : RowTypography{};
}

void align_to_row(XFORM &transform, const SourceWord &word, SourceBox natural, RowTypography row,
                         double width, double height, double top, double raster_x, double raster_y,
                         int x, int y)
{
    if (row.scale <= 0 || word.displaced || word.drawing == SourceWord::Drawing::approximate_separate)
        return;
    if (!word.is_approximate())
    {
        if (!row.has_baseline)
            return;
        const auto baseline = row.baseline - word.box.y - top;
        const auto ink_top = baseline + natural.y * row.scale;
        const auto ink_bottom = ink_top + natural.height * row.scale;
        if (ink_top < -.45 || ink_bottom > height + .45)
            return;
        // At small sizes, a single hinted row is a large share of a glyph.
        // Keep the tight per-word fit for precise small text.
        if (height <= 16)
            return;
        const auto source_scale = height / natural.height;
        const auto width_scale = width / natural.width;
        // A deliberate display size has matching width as well as height.
        // A tall box around ordinary-sized letters does not.
        if (source_scale > 1.18 * row.scale &&
            (width_scale < .72 * row.scale || width_scale > 1.24 * row.scale))
            return;
        transform.eM22 = static_cast<FLOAT>(row.scale * raster_y);
        transform.eDy = static_cast<FLOAT>(y + baseline * raster_y);
        return;
    }
    if (width < .50 * natural.width * row.scale)
        return;
    const double glyph_h = natural.height * row.scale;
    if (glyph_h > height + .9)
        return;
    double baseline{};
    if (row.has_baseline)
    {
        baseline = row.baseline - word.box.y - top;
        const double min_base = -natural.y * row.scale;
        const double max_base = height - (natural.y + natural.height) * row.scale;
        if (baseline < min_base)
        {
            if (min_base - baseline > 3.5)
                return;
            baseline = min_base;
        }
        else if (baseline > max_base)
        {
            if (baseline - max_base > 3.5)
                return;
            baseline = max_base;
        }
    }
    else
    {
        baseline = (height - glyph_h) * .5 - natural.y * row.scale;
    }
    // Single-character or punctuation-only approximate tokens carry relatively
    // large box padding, so cap them at isotropic row scale instead of widening
    // thin glyphs ("I", "-", "...") into heavy blocks.
    const bool narrow_or_punct =
        word.text.size() == 1 ||
        std::none_of(word.text.begin(), word.text.end(), [](wchar_t c) {
            return row_letter(c) || (c >= L'0' && c <= L'9');
        });
    const double max_x_scale = (narrow_or_punct ? 1.0 : 1.25) * row.scale;
    const auto scale_x = std::min(width / natural.width, max_x_scale);
    transform.eM11 = static_cast<FLOAT>(scale_x * raster_x);
    transform.eDx = static_cast<FLOAT>(x + ((width - natural.width * scale_x) * .5 - natural.x * scale_x) * raster_x);
    transform.eM22 = static_cast<FLOAT>(row.scale * raster_y);
    transform.eDy = static_cast<FLOAT>(y + baseline * raster_y);
}

XFORM plain_glyph_transform(const SourceWord &word, SourceBox natural, RowTypography row, int x, int y)
{
    const auto width = word.box.width, height = word.box.height;
    auto transform = fitted_glyph_transform(natural, width, height, 1, 1, x, y);
    // An isolated fallback has no row information to replace its approved
    // frame. Keep its existing fit, including very long and narrow words.
    if (word.is_approximate())
    {
        transform.eM11 = static_cast<FLOAT>(width) / natural.width;
        transform.eM22 = static_cast<FLOAT>(height) / natural.height;
        transform.eDx = static_cast<FLOAT>(x) + (width - natural.width * transform.eM11) * .5F - natural.x * transform.eM11;
        transform.eDy = static_cast<FLOAT>(y) + (height - natural.height * transform.eM22) * .5F - natural.y * transform.eM22;
    }
    align_to_row(transform, word, natural, row, width, height, 0, 1, 1, x, y);
    return transform;
}

SourceBox measure_ink_path(HDC dc, const SourceWord &word, RasterWorkspace &workspace)
{
    demand(BeginPath(dc), "Native batch glyph path start failed.");
    demand(TextOutW(dc, 0, 0, word.text.data(), static_cast<int>(word.text.size())) && EndPath(dc),
           "Native batch glyph path failed.");
    const auto count = GetPath(dc, nullptr, nullptr, 0);
    if (count <= 0 || count > 262144)
    {
        AbortPath(dc);
        return {};
    }
    auto &points = workspace.points;
    auto &kinds = workspace.kinds;
    points.resize(count);
    kinds.resize(count);
    workspace.note_peak();
    demand(GetPath(dc, points.data(), kinds.data(), count) == count, "Native batch glyph path read failed.");
    AbortPath(dc);
    auto left = points[0].x, top = points[0].y, right = left, bottom = top;
    for (const auto p : points)
    {
        left = std::min(left, p.x);
        right = std::max(right, p.x);
        top = std::min(top, p.y);
        bottom = std::max(bottom, p.y);
    }
    return {left, top, right - left, bottom - top};
}

int font_cap_height(HDC dc, const LatinOutlines *outlines)
{
    LONG left{}, top{}, right{}, bottom{};
    bool ink{};
    if (outlines && outlines->bounds(L"H", left, top, right, bottom, ink) && ink)
        return bottom - top;
    constexpr MAT2 identity{{0, 1}, {}, {}, {0, 1}};
    GLYPHMETRICS metrics{};
    return GetGlyphOutlineW(dc, L'H', GGO_METRICS, &metrics, 0, nullptr, &identity) == GDI_ERROR
        ? 0 : static_cast<int>(metrics.gmBlackBoxY);
}

HFONT condensed_display_font(std::uint8_t tier)
{
    // One condensed face per measured stroke weight (round 7: Sol's face with
    // Neon's tiers). Bahnschrift has no weight above Bold, so Black uses Bold.
    struct Fonts
    {
        std::array<HFONT, RasterWorkspace::condensed_weight_count> value{};
        Fonts()
        {
            struct Spec { int weight; const wchar_t *face; };
            constexpr std::array<Spec, 3> specs{{
                {FW_NORMAL, L"Bahnschrift Condensed"},
                {FW_SEMIBOLD, L"Bahnschrift SemiBold Condensed"},
                {FW_BOLD, L"Bahnschrift Bold Condensed"},
            }};
            for (std::size_t i = 0; i < value.size(); ++i)
                value[i] = CreateFontW(-32, 0, 0, 0, specs[i].weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                       OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                                       specs[i].face);
        }
        ~Fonts()
        {
            for (const auto font : value)
                if (font)
                    DeleteObject(font);
        }
    };
    static const Fonts fonts;
    const auto found = fonts.value[std::min<std::size_t>(tier, fonts.value.size() - 1)];
    return found ? found : fonts.value[0];
}

BarredCapitalI::BarredCapitalI()
{
    font = CreateFontW(-64, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Verdana");
    if (!font) return;
    Bitmap bitmap({0, 0, 8, 8});
    const auto old = SelectObject(bitmap.dc, font);
    const BaselineAlignment alignment(bitmap.dc);
    SetBkMode(bitmap.dc, TRANSPARENT);
    bool ink{};
    const auto table = LatinOutlines::of(font, bitmap.dc);
    if (!table || !table->bounds(L"I", left, top, right, bottom, ink) || !ink)
        right = left;
    SelectObject(bitmap.dc, old);
}
BarredCapitalI::~BarredCapitalI() { if (font) DeleteObject(font); }

bool source_has_i_bars(const SourceWord& word, LetterBand band)
{
    const auto& mask = word.ink_cover;
    const auto window = letter_mask_window(word);
    if (!window) return false;
    const auto frame = word.has_quad ? source_projection(word.quad, word.box.width, word.box.height) :
                                      std::optional<SourceProjection>{};
    if (word.has_quad && !frame) return false;
    const auto width_at = [&](double position) {
        int count = 0;
        const double v = (band.top + position*(band.bottom-band.top))/255.;
        for (int i=0; i<9; ++i) {
            const double u = (band.left + (i+.5)*(band.right-band.left)/9.)/255.;
            const auto point = frame ? SourceProjection::map(frame->forward,u,v) :
                                       std::optional(ProjectionPoint{u*window->width,v*window->height});
            if (point && point->x>=0 && point->x<window->width && point->y>=0 && point->y<window->height)
                count += mask->masked(window->x+static_cast<unsigned>(point->x),window->y+static_cast<unsigned>(point->y));
        }
        return count;
    };
    const int top = std::max(width_at(.09),width_at(.16));
    const int bottom = std::max(width_at(.84),width_at(.91));
    const int middle = std::max(width_at(.43),width_at(.57));
    return middle >= 2 && std::min(top,bottom) >= std::max(6,middle+2);
}

bool place_letters(const SourceWord& word, int width, int height,
                          const LatinOutlines* outlines, LetterPlacement& placement)
{
    const auto& bands=word.letters;
    if (!outlines || !bands.count || bands.count!=word.text.size())
        return false;
    // Ordinary typography keeps its shaped run. Require a source gap large
    // enough to distinguish deliberate tracking from the font's side bearings.
    double gap_sum{}, minimum_gap=width;
    for(unsigned i=1;i<bands.count;++i) {
        const double gap=(bands.values[i].left-bands.values[i-1].right)*width/255.;
        gap_sum+=gap;
        minimum_gap=std::min(minimum_gap,gap);
    }
    const bool punctuation=word.text.find_first_of(L"'!")!=std::wstring::npos;
    const bool tracked=word.has_quad && !punctuation && bands.count>=3 && minimum_gap>=height*.20 && gap_sum/(bands.count-1)>=height*.25;
    // In a sloping word the fitted quad's lower edge need not be the
    // lettering baseline. Compare heights and baseline residuals separately.
    const auto& first=bands.values[0];
    const auto& last=bands.values[bands.count-1];
    const double first_x=first.left+first.right, last_x=last.left+last.right;
    const auto baseline_at=[&](LetterBand band) {
        const double fraction=(band.left+band.right-first_x)/(last_x-first_x);
        return first.bottom+fraction*(last.bottom-first.bottom);
    };
    int tallest=0;
    for(unsigned i=0;i<bands.count;++i)
        tallest=std::max(tallest,bands.values[i].bottom-bands.values[i].top);
    const bool capitals=std::none_of(word.text.begin(),word.text.end(),[](wchar_t c){return c>=L'a' && c<=L'z';});
    bool mixed=tallest>=(last.bottom-last.top==tallest && word.text.back()==L'!' ? 150 : 180) && std::abs(last.bottom-first.bottom)<=64;
    int shortest=255,longest_short=0;
    unsigned short_letters=0;
    bool short_cap=false;
    for(unsigned i=0;i<bands.count;++i) {
        const auto b=bands.values[i];
        const auto c=word.text[i];
        const int h=b.bottom-b.top;
        if(c==0x27) {
            mixed=mixed && h<=.50*tallest && b.bottom<baseline_at(b)-.22*tallest;
            continue;
        }
        mixed=mixed && std::abs(b.bottom-baseline_at(b))<=25;
        if(h>=.85*tallest) {
            if(!capitals && i!=0 && c!=L'!') mixed=false;
            continue;
        }
        shortest=std::min(shortest,h);
        longest_short=std::max(longest_short,h);
        mixed=mixed && h>=.43*tallest && h<=.77*tallest && (capitals || i!=0 || word.text.back()==L'!');
        ++short_letters;
        short_cap=short_cap || (c>=L'A' && c<=L'Z') || std::wstring_view(L"bdfhklt").find(c)!=std::wstring_view::npos;
    }
    mixed=mixed && short_letters>=2 && short_cap && longest_short-shortest<=.20*tallest;
    // Outlined display letters often have narrow gaps between the coloured
    // cores. A complete set of bands permits direct placement of those cores.
    const bool outlined = word.has_quad && word.seeded_bands && word.has_outline && bands.count >= 3;
    if (!tracked && !mixed && !outlined) return false;
    for(unsigned i=0;i<bands.count;++i) {
        const auto b=bands.values[i];
        wchar_t c=word.text[i];
        if(mixed && c>=L'a' && c<=L'z') c=static_cast<wchar_t>(c-L'a'+L'A');
        LONG l{},t{},r{},bottom{}; bool ink{};
        if (!outlines->bounds(std::wstring_view(&c,1),l,t,r,bottom,ink) || !ink || r<=l || bottom<=t)
            return false;
        const double span=(b.right-b.left)*width/255.;
        const double band_height=height*(b.bottom-b.top)/255.;
        HFONT alternate{};
        if (mixed && c==L'I' && band_height>=28 && span>=.32*band_height && source_has_i_bars(word,b)) {
            static const BarredCapitalI barred;
            if (barred.right>barred.left && barred.bottom>barred.top) {
                l=barred.left; r=barred.right; t=barred.top; bottom=barred.bottom;
                alternate=barred.font;
            }
        }
        const double sy=band_height/(bottom-t);
        const double sx=std::min((tracked || alternate ? 1.15 : 1.)*sy,span/(r-l));
        const double baseline=height*(c==0x27 ? b.bottom : baseline_at(b))/255.;
        const double origin_y=mixed ? baseline-bottom*sy :
                              height*b.bottom/255.-bottom*sy;
        const double cx=(b.left+b.right)*width/510.;
        placement[i]={c,{static_cast<float>(sx),0,0,static_cast<float>(sy),
                         static_cast<float>(cx-(r+l)*.5*sx),static_cast<float>(origin_y)},alternate};
    }
    return true;
}
HFONT fit_condensed_display(HDC dc, const SourceWord &word, SourceBox &natural, RowTypography &row,
                                   RasterWorkspace &workspace, HFONT source_font, int previous_cap)
{
    const bool approximate = word.drawing == SourceWord::Drawing::approximate && !word.displaced;
    // An unsupported rectangle alone is weak evidence of a narrow face.
    // A local approximation can retain the bands measured at its source.
    if ((!approximate && word.drawing != SourceWord::Drawing::replace) ||
        (approximate && word.letters.count != word.text.size()) ||
        word.box.height < (approximate ? 48 : 28) || natural.height < 14 ||
        word.text.size() < 2 || word.text.size() > 32 ||
        !std::all_of(word.text.begin(), word.text.end(), row_letter))
        return nullptr;
    const auto frame = upright_frame(word, 1.5);
    if (!frame)
        return nullptr;
    const auto width = frame->right - frame->left, height = frame->bottom - frame->top;
    const auto regular_fill = width * natural.height / (height * natural.width);
    if (regular_fill >= .82 || regular_fill < .48)
        return nullptr;
    // If the established row already explains this tall box, keep the row's
    // face. A condensed font would magnify a stray mark or detector fringe.
    if (row.scale > 0 && width >= .80 * row.scale * natural.width && width <= 1.24 * row.scale * natural.width)
        return nullptr;

    // A tall initial narrows the whole-word aspect ratio too. Keep the
    // measured weight when its own glyphs fit the individual source bands.
    if (word.letters.count) {
        LetterPlacement placement{};
        if (place_letters(word, static_cast<int>(std::lround(width)),
                          static_cast<int>(std::lround(height)), workspace.outlines_known(source_font), placement))
            return nullptr;
    }

    const auto font = condensed_display_font(word.weight_tier);
    if (!font)
        return nullptr;
    const auto saved = SaveDC(dc);
    if (!saved)
        return nullptr;
    struct Restore { HDC dc; int state; ~Restore() { RestoreDC(dc, state); } } restore{dc, saved};
    const auto previous = SelectObject(dc, font);
    wchar_t name[LF_FACESIZE]{};
    if (!previous || previous == HGDI_ERROR || !GetTextFaceW(dc, LF_FACESIZE, name) ||
        !std::wstring_view(name).starts_with(L"Bahnschrift"))
        return nullptr;
    const auto condensed = measure_ink_path(dc, word, workspace);
    if (condensed.width <= 0 || condensed.height <= 0)
        return nullptr;
    const auto condensed_fill = width * condensed.height / (height * condensed.width);
    if (condensed_fill < regular_fill + .08 || condensed_fill > 1.17)
        return nullptr;
    // The per-letter renderer must see outlines for the face that draws the
    // word. The ordinary measurement pass only records the Segoe faces.
    const auto *outlines = workspace.reuse_outlines && workspace.compose_outlines
        ? workspace.outlines_for(font, dc) : nullptr;
    if (row.scale > 0)
    {
        const auto condensed_cap = previous_cap > 0 ? font_cap_height(dc, outlines) : 0;
        row.scale *= condensed_cap > 0 ? double(previous_cap) / condensed_cap
                                       : double(natural.height) / condensed.height;
    }
    natural = condensed;
    return font;
}
// Windows keeps one glyph bitmap cache per font realization, that is per font
// and transform scale, and keeps only about a hundred realizations warm
// (measured: speed council r4-fable). A scale that is unique to a word makes
// Windows rasterize every glyph of that word from its outline. This grid
// gives all words of about one size the same scale, so they share glyph
// bitmaps within a read and across reads. The height is the grid step
// nearest to the fitted height, and the width the step nearest to the fitted
// width at that height. A drawn size is at most half a step from the fitted
// size (4.4% in height, 5.9% in width); the projection sampler, which already
// resamples the glyph plane, applies that remainder.

GlyphFontSet create_glyph_font_set(int height) noexcept
{
    struct Spec { int weight; const wchar_t *face; };
    constexpr std::array<Spec, GlyphFontSet::count> specs{{
        {FW_NORMAL, L"Segoe UI"},
        {FW_SEMIBOLD, L"Segoe UI Semibold"},
        {FW_BOLD, L"Segoe UI"},
        {FW_HEAVY, L"Segoe UI Black"},
    }};
    GlyphFontSet set;
    for (std::size_t i = 0; i < GlyphFontSet::count; ++i)
        set.fonts[i] = CreateFontW(height, 0, 0, 0, specs[i].weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                                   specs[i].face);
    return set;
}
void destroy_glyph_font_set(GlyphFontSet &set) noexcept
{
    for (auto &f : set.fonts)
        if (f)
        {
            DeleteObject(f);
            f = nullptr;
        }
}
void prepare_glyph_font_set(const GlyphFontSet &set) noexcept
{
    for (const auto f : set.fonts)
        if (f)
            LatinOutlines::prepare(f);
}
} // namespace okuread::reading_fixture::native
