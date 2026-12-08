#include "glyph_coverage.hpp"

namespace okuread::reading_fixture::native
{
bool compressed_approximation(const SourceWord& word) {
    return word.is_approximate() && static_cast<std::size_t>(word.box.width)<word.text.size()*2;
}
// GDI can suppress glyphs with subpixel advances. Render generated text at
// two pixels per UTF-16 unit, then area-average complete columns into the
// requested box. Scratch stays below 1 MP; row prefixes bound resampling to
// scratch pixels plus output pixels rather than multiplying their dimensions.
void compressed_coverage(const SourceLine& source,const SourceWord& word,SourceBox natural,HFONT font,
        std::span<unsigned char> coverage,std::span<unsigned char> paper,RasterWorkspace& workspace) {
    const int width=static_cast<int>(word.text.size()*2);
    const int height=std::min(word.box.height,static_cast<int>(RasterWorkspace::maximum_pixels/width));
    auto& glyph=workspace.acquire(width,height);
    for(int y=0;y<height;++y)std::fill_n(glyph.pixels+static_cast<std::size_t>(y)*glyph.width,width,0x00ffffffU);
    const auto state=SaveDC(glyph.dc);demand(state!=0,"Compressed glyph state failed.");
    demand(SetTextAlign(glyph.dc, TA_LEFT | TA_BASELINE) != GDI_ERROR, "Compressed glyph alignment failed.");
    SelectObject(glyph.dc,font);SetBkMode(glyph.dc,TRANSPARENT);SetTextColor(glyph.dc,RGB(0,0,0));
    demand(SetGraphicsMode(glyph.dc,GM_ADVANCED)!=0,"Compressed glyph mode failed.");
    XFORM transform{};transform.eM11=static_cast<FLOAT>(width)/natural.width;transform.eM22=static_cast<FLOAT>(height)/natural.height;
    transform.eDx=-natural.x*transform.eM11;transform.eDy=-natural.y*transform.eM22;
    demand(SetWorldTransform(glyph.dc,&transform) && TextOutW(glyph.dc,0,0,word.text.data(),static_cast<int>(word.text.size())),"Compressed glyph reference failed.");
    RestoreDC(glyph.dc,state);GdiFlush();
    auto& sums=workspace.row_sums;sums.resize(static_cast<std::size_t>(width)+1);workspace.note_peak();
    const auto bounds=source.bounds();int previous=-1;
    for(int y=0;y<word.box.height;++y){
        const int row=std::min(height-1,static_cast<int>((y+.5)*height/word.box.height));
        if(row!=previous){
            sums[0]=0;for(int x=0;x<width;++x){const auto p=glyph.pixels[static_cast<std::size_t>(row)*glyph.width+x];sums[x+1]=sums[x]+255-std::min({p&255U,(p>>8)&255U,(p>>16)&255U});}
            previous=row;
        }
        const auto integral=[&](double x){if(x>=width)return double(sums[width]);const int i=static_cast<int>(x);return sums[i]+(x-i)*(sums[i+1]-sums[i]);};
        for(int x=0;x<word.box.width;++x){
            const double left=double(x)*width/word.box.width,right=double(x+1)*width/word.box.width;
            const auto at=static_cast<std::size_t>(word.box.y-bounds.y+y)*bounds.width+word.box.x-bounds.x+x;
            coverage[at]=static_cast<unsigned char>(std::clamp(std::lround((integral(right)-integral(left))/(right-left)),0L,255L));paper[at]=1;
        }
    }
}
// Only the trailing 12% of the reference can contain an eligible right edge.
// Ink closer than one output pixel to the edge immediately rules out filling.
int projected_column_request(std::span<const unsigned char> alpha, int width, int height, int frame_width)
{
    const int first = (88 * width + 99) / 100 - 1;
    const int greatest_right = width - (width + frame_width - 1) / frame_width;
    int right = first;
    for (int y = 0; y < height; ++y)
    {
        const auto* row = alpha.data() + static_cast<std::size_t>(y + 1) * (width + 2) + 1;
        for (int x = width - 1; x >= right; --x)
            if (row[x])
            {
                right = x + 1;
                if (right > greatest_right)
                    return 0;
                break;
            }
    }
    if (right == first)
        return 0;
    return static_cast<int>(std::lround(static_cast<double>(width - right) * frame_width / width));
}

// The same request for a glyph plane drawn at a grid size. A reference raster
// coordinate X lies at plane coordinate X * scale + shift. The right ink edge
// is read in plane columns and judged in reference columns.
int projected_column_request(std::span<const unsigned char> alpha, int plane_width, int plane_height,
                                    int frame_width, int width, double scale, double shift)
{
    const int first = (88 * width + 99) / 100 - 1;
    const int greatest_right = width - (width + frame_width - 1) / frame_width;
    const int plane_first = std::clamp(static_cast<int>(std::floor(first * scale + shift)), 0, plane_width);
    int right = plane_first;
    for (int y = 0; y < plane_height; ++y)
    {
        const auto* row = alpha.data() + static_cast<std::size_t>(y + 1) * (plane_width + 2) + 1;
        for (int x = plane_width - 1; x >= right; --x)
            if (row[x])
            {
                right = x + 1;
                break;
            }
    }
    if (right == plane_first)
        return 0;
    const double reference_right = (right - shift) / scale;
    if (reference_right > greatest_right)
        return 0;
    return static_cast<int>(std::lround((width - reference_right) * frame_width / width));
}

// Ink extent of a padded glyph plane in continuous plane coordinates. An
// edge inside a pixel is placed by the strongest alpha of that edge column
// or row. `inside` is false when ink touches the plane border, where it may
// have been cut off.

GlyphPlaneInk glyph_plane_ink(std::span<const unsigned char> alpha, int width, int height)
{
    int left = width, right = -1, top = height, bottom = -1;
    const auto stride = static_cast<std::size_t>(width) + 2;
    for (int y = 0; y < height; ++y)
    {
        const auto *row = alpha.data() + static_cast<std::size_t>(y + 1) * stride + 1;
        int x = 0;
        while (x < width && !row[x])
            ++x;
        if (x == width)
            continue;
        left = std::min(left, x);
        x = width - 1;
        while (!row[x])
            --x;
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = y;
    }
    if (right < 0)
        return {};
    unsigned char left_alpha{}, right_alpha{}, top_alpha{}, bottom_alpha{};
    for (int y = top; y <= bottom; ++y)
    {
        const auto *row = alpha.data() + static_cast<std::size_t>(y + 1) * stride + 1;
        left_alpha = std::max(left_alpha, row[left]);
        right_alpha = std::max(right_alpha, row[right]);
    }
    const auto *first = alpha.data() + static_cast<std::size_t>(top + 1) * stride + 1;
    const auto *last = alpha.data() + static_cast<std::size_t>(bottom + 1) * stride + 1;
    for (int x = left; x <= right; ++x)
    {
        top_alpha = std::max(top_alpha, first[x]);
        bottom_alpha = std::max(bottom_alpha, last[x]);
    }
    return {left + 1 - left_alpha / 255.0, top + 1 - top_alpha / 255.0, right + right_alpha / 255.0,
            bottom + bottom_alpha / 255.0, true, left > 0 && top > 0 && right < width - 1 && bottom < height - 1};
}

// Input rows of paper come from a convex quad, so each row's paper interval
// is contiguous. Keep every original alpha sample in order, duplicating one
// faint column per existing visible gap when every affected row has space on its right.
void fill_projected_columns(std::span<unsigned char> coverage, std::span<const unsigned char> paper,
                                   int stride, int width, int height, int requested, ProjectedColumnScratch& scratch)
{
    auto& capacity = scratch.capacity;
    auto& mass = scratch.mass;
    enum : unsigned char { gap, visible, duplicate };
    auto& state = scratch.column_state;
    capacity.assign(width, width);
    mass.assign(width, 0);
    state.assign(width, gap);
    int left = width, right = 0, visible_left = width, visible_right = 0;
    for (int y = 0; y < height; ++y)
    {
        const auto offset = static_cast<std::size_t>(y) * stride;
        int ink_end = 0, paper_end = 0;
        for (int x = 0; x < width; ++x)
        {
            if (paper[offset + x])
                paper_end = x + 1;
            if (const auto alpha = coverage[offset + x])
            {
                mass[x] += alpha;
                left = std::min(left, x);
                ink_end = x + 1;
                if (alpha >= 16)
                {
                    state[x] = visible;
                    visible_left = std::min(visible_left, x);
                    visible_right = std::max(visible_right, x + 1);
                }
            }
        }
        if (ink_end)
        {
            capacity[ink_end - 1] = std::min(capacity[ink_end - 1], paper_end - ink_end);
            right = std::max(right, ink_end);
        }
    }
    int runs = 0;
    for (int x = visible_left + 1; x < visible_right; ++x)
        if (state[x] == gap && state[x - 1] == visible)
            ++runs;
    const int steps = std::min({requested, width - right, runs});
    if (steps <= 0)
        return;
    for (int x = right - 2; x >= left; --x)
        capacity[x] = std::min(capacity[x], capacity[x + 1]);

    int visited = 0, inserted = 0;
    for (int x = visible_left + 1; x < visible_right && inserted < steps;)
    {
        if (state[x] == visible)
        {
            ++x;
            continue;
        }
        const int begin = x;
        int least = mass[x];
        while (x < visible_right && state[x] == gap)
        {
            least = std::min(least, mass[x]);
            ++x;
        }
        const int end = x;
        // Share the available pixels across gaps. A clipped insertion can
        // use a later gap, but each gap can grow by at most one output pixel.
        ++visited;
        if (inserted >= (static_cast<std::int64_t>(visited) * steps + runs / 2) / runs)
            continue;
        const int centre = begin + end - 1;
        int best = -1;
        for (int j = begin; j < end; ++j)
            if (mass[j] == least && capacity[j] > inserted &&
                (best < 0 || std::abs(2 * j - centre) < std::abs(2 * best - centre)))
                best = j;
        if (best >= 0)
        {
            state[best] = duplicate;
            ++inserted;
        }
    }
    if (!inserted)
        return;
    for (int y = 0; y < height; ++y)
    {
        auto* row = coverage.data() + static_cast<std::size_t>(y) * stride;
        int dest = right + inserted;
        for (int src = right - 1; src >= left; --src)
        {
            const auto alpha = row[src];
            row[--dest] = alpha;
            if (state[src] == duplicate)
                row[--dest] = alpha;
        }
    }
}

// A word drawn into workspace.glyph_alpha: a plane of width x height pixels
// inside a one-pixel empty border (padded_width bytes per row). A reference
// raster coordinate (X, Y) lies at plane coordinate
// (X * scale_x + shift_x, Y * scale_y + shift_y). At the word's own exact
// scale the plane is the reference raster.

std::vector<SpacedTextRun> space_caption_runs(const SourceWord& word, const LatinOutlines* outlines,
                                                     int raster_width, XFORM exact)
{
    if (!outlines || word.flat_paper || (!word.has_outline && !word.is_approximate()) ||
        !word.ink_cover || word.box.height<24 ||
        !std::all_of(word.text.begin(),word.text.end(),[](wchar_t c){return c>32 && c<=126;}))
        return {};
    const auto frame = upright_frame(word, std::max(2., word.box.height*.15));
    if (!frame || frame->right <= frame->left) return {};
    const auto spans = caption_word_spans(word);
    if (spans.empty()) return {};
    const std::wstring_view text = word.text;
    const auto bounds = [&](std::wstring_view part, LONG& left, LONG& right) {
        LONG top{},bottom{}; bool ink{};
        return outlines->bounds(part,left,top,right,bottom,ink) && ink && right>left;
    };
    LONG full_left{},full_right{};
    if (!bounds(text,full_left,full_right)) return {};
    const double measured = spans.back().right-spans.front().left;
    const double unit = raster_width/(frame->right-frame->left);
    std::vector<SpacedTextRun> runs;
    std::size_t first = 0;
    for (std::size_t i=0; i<spans.size(); ++i) {
        std::size_t end = text.size();
        if (i+1<spans.size()) {
            const double middle = .5*(spans[i].right+spans[i+1].left);
            double nearest = std::max(3.,.30*word.box.height);
            for (std::size_t cut=first+1; cut<text.size(); ++cut) {
                LONG left{},right{},glyph_left{},glyph_right{};
                if (!bounds(text.substr(0,cut),left,right) || !bounds(text.substr(cut,1),glyph_left,glyph_right)) continue;
                LONG next_left{},next_right{};
                if (!bounds(text.substr(0,cut+1),next_left,next_right)) continue;
                const double pen_mid = .5*(right+next_right-(glyph_right-glyph_left));
                const double predicted = spans.front().left + measured*(pen_mid-full_left)/(full_right-full_left);
                const double error = std::abs(predicted-middle);
                if (error<nearest) { nearest=error; end=cut; }
            }
            if (end==text.size()) return {};
        }
        const auto part=text.substr(first,end-first);
        LONG left{},right{};
        if (!bounds(part,left,right)) return {};
        const auto span=spans[i];
        XFORM transform=exact;
        transform.eM11=static_cast<FLOAT>((span.right-span.left)*unit/(right-left));
        if (transform.eM11 < .62*exact.eM11 || transform.eM11 > 1.5*exact.eM11) return {};
        transform.eDx=static_cast<FLOAT>((span.left-frame->left)*unit-left*transform.eM11);
        runs.push_back({part,transform});
        first=end;
    }
    return runs;
}
// Draws `word` for a reference raster of raster_width x raster_height pixels
// in which `exact` places its glyphs: at a size from GlyphSizeGrid when the
// workspace asks for that and the drawn ink can be placed, else at `exact`.
GlyphPlane draw_glyph_plane(const SourceWord &word, SourceBox natural, HFONT font, const XFORM &exact,
                                   int raster_width, int raster_height, RasterWorkspace &workspace, bool projected,
                                   bool below)
{
    auto transform = exact;
    int plane_width = raster_width, plane_height = raster_height, padded_width = plane_width + 2;
    double scale_x = 1, scale_y = 1, shift_x = 0, shift_y = 0;
    bool grid = false;
    auto &alpha_plane = workspace.glyph_alpha;
    // The exact coverage cache is restricted to ASCII, whose glyphs the
    // selected product font supplies without linking.
    LetterPlacement placement_by_letter{};
    const auto* outlines=workspace.outlines_known(font);
    const bool letters_placed=(projected || word.drawing==SourceWord::Drawing::approximate) && place_letters(word,raster_width,raster_height,outlines,placement_by_letter);
    const auto runs = letters_placed ? std::vector<SpacedTextRun>{} : space_caption_runs(word,outlines,raster_width,exact);
    const bool placed=letters_placed || !runs.empty();
    const bool cacheable = !placed && workspace.reuse_projected && std::all_of(word.text.begin(), word.text.end(),
        [](wchar_t c) { return c >= 32 && c <= 126; });
    // Draws the word with `transform` into the plane, or takes the same
    // drawing from the cache.
    const auto draw = [&] {
        padded_width = plane_width + 2;
        std::wstring key;
        if(cacheable) {
            // Include exact float bits, plane extent and font identity.
            key = word.text;
            key.push_back(0);
            const auto append = [&](const auto& value) {
                const auto at=key.size();key.resize(at+sizeof(value)/sizeof(wchar_t));
                std::memcpy(key.data()+at,&value,sizeof(value));
            };
            append(font);append(transform);append(plane_width);append(plane_height);
        }
        const auto hit=cacheable?workspace.projected_alpha.find(key):workspace.projected_alpha.end();
        if(cacheable && hit!=workspace.projected_alpha.end()) {
            alpha_plane=hit->second;
            return;
        }
        auto &glyph = workspace.acquire(plane_width, plane_height);
        for (int y = 0; y < plane_height; ++y)
            std::fill_n(glyph.pixels + static_cast<std::size_t>(y) * glyph.width, plane_width, 0x00ffffffU);
        const auto previous = SelectObject(glyph.dc, font);
        const BaselineAlignment alignment(glyph.dc);
        SetBkMode(glyph.dc, TRANSPARENT);
        SetTextColor(glyph.dc, RGB(0, 0, 0));
        demand(SetGraphicsMode(glyph.dc, GM_ADVANCED) != 0, "Native glyph reference mode failed.");
        if (!runs.empty()) {
            for (const auto& run : runs)
                demand(SetWorldTransform(glyph.dc,&run.transform) && TextOutW(glyph.dc,0,0,run.text.data(),static_cast<int>(run.text.size())),
                       "Native spaced word run failed.");
        } else if (letters_placed) {
            for(unsigned i=0;i<word.letters.count;++i) {
                const auto& letter=placement_by_letter[i];
                if(letter.font) SelectObject(glyph.dc,letter.font);
                demand(SetWorldTransform(glyph.dc,&letter.transform) && TextOutW(glyph.dc,0,0,&letter.character,1),
                       "Native placed glyph failed.");
                if(letter.font) SelectObject(glyph.dc,font);
            }
        } else demand(SetWorldTransform(glyph.dc, &transform) &&
                   TextOutW(glyph.dc, 0, 0, word.text.data(), static_cast<int>(word.text.size())),
               "Native projected glyph reference failed.");
        SelectObject(glyph.dc, previous);
        GdiFlush();
        alpha_plane.assign(static_cast<std::size_t>(padded_width) * (plane_height + 2), 0);
        for (int y = 0; y < plane_height; ++y) {
            const auto *row = glyph.pixels + static_cast<std::size_t>(y) * glyph.width;
            auto *out = alpha_plane.data() + static_cast<std::size_t>(y + 1) * padded_width + 1;
            for (int x = 0; x < plane_width; ++x) {
                const auto rgb = row[x];
                out[x] = static_cast<unsigned char>(255 - std::min({rgb & 255U, (rgb >> 8) & 255U, (rgb >> 16) & 255U}));
            }
        }
        const auto bytes=alpha_plane.size()+key.size()*sizeof(wchar_t)+128;
        if(cacheable && workspace.projected_alpha.size()<8192 && bytes<=RasterWorkspace::maximum_projected_bytes-workspace.projected_bytes) {
            workspace.projected_alpha.emplace(std::move(key),alpha_plane);workspace.projected_bytes+=bytes;
        }
    };
    auto placement = RasterWorkspace::GlyphPlacement::exact;
    float width_ratio = 0;
    GlyphSizeGrid::Size size{};
    if (!placed && workspace.snap_glyph_sizes)
        size = GlyphSizeGrid::nearest(exact.eM11, exact.eM22, below);
    if (size)
    {
        const double rx = static_cast<double>(size.x) / exact.eM11, ry = static_cast<double>(size.y) / exact.eM22;
        const double wide = raster_width * rx, high = raster_height * ry;
        // Room around the scaled raster for ink that Windows lays out wider
        // or taller at the grid size, so it is measured, not cut: two
        // pixels and a twenty-fifth of the height on every side, and the
        // slack on the right, where advance widths add up.
        const int margin = 2 + static_cast<int>(std::ceil(high * .04));
        const auto columns = std::ceil(wide) + 2 * margin + std::ceil(wide * OKUREAD_GLYPH_PLANE_SLACK),
                   rows = std::ceil(high) + 2 * margin;
        // Keep the scratch bound; a word that would exceed it is drawn at
        // its own scale as before.
        if (columns * rows <= static_cast<double>(RasterWorkspace::maximum_pixels))
        {
            transform.eM11 = size.x;
            transform.eM22 = size.y;
            transform.eDx = static_cast<FLOAT>(exact.eDx * rx + margin);
            transform.eDy = static_cast<FLOAT>(exact.eDy * ry + margin);
            plane_width = static_cast<int>(columns);
            plane_height = static_cast<int>(rows);
            scale_x = rx;
            scale_y = ry;
            shift_x = shift_y = margin;
            grid = true;
            placement = RasterWorkspace::GlyphPlacement::ratio;
            draw();
            if (workspace.fit_glyph_ink)
            {
                // Map the drawn ink onto the rectangle the fitted transform
                // gives the natural ink box. Tiny ink keeps the size ratio.
                // Ink that is missing, cut at the plane border, or lies far from
                // where the size ratio puts it, is not trusted: the word is
                // drawn again at its own exact scale, as before the grid.
                enum class Fit { fitted, tiny, distant }; // `far` is a Windows macro.
                const auto fit = [](double drawn_low, double drawn_high, double target_low, double target_high,
                                    double &scale, double &shift, float *ratio) {
                    const double drawn = drawn_high - drawn_low, target = target_high - target_low;
                    if (!(drawn >= 3) || !(target >= 3))
                        return Fit::tiny;
                    const double measured = drawn / target;
                    if (ratio)
                        *ratio = static_cast<float>(measured / scale);
                    if (!(measured > scale * .8 && measured < scale * 1.25) ||
                        !(std::abs(drawn_low - (target_low * scale + shift)) <= 2 + .04 * drawn))
                        return Fit::distant;
                    shift = drawn_low - target_low * measured;
                    scale = measured;
                    return Fit::fitted;
                };
                const auto ink = glyph_plane_ink(alpha_plane, plane_width, plane_height);
                const double left = exact.eDx + static_cast<double>(exact.eM11) * natural.x;
                const auto fitted = ink.any && ink.inside
                                        ? fit(ink.left, ink.right, left, left + static_cast<double>(exact.eM11) * natural.width,
                                              scale_x, shift_x, &width_ratio)
                                        : Fit::distant;
                if (fitted == Fit::fitted)
                {
                    placement = RasterWorkspace::GlyphPlacement::fitted;
                    if (workspace.fit_glyph_ink >= 2)
                    {
                        const double top = exact.eDy + static_cast<double>(exact.eM22) * natural.y;
                        (void)fit(ink.top, ink.bottom, top, top + static_cast<double>(exact.eM22) * natural.height, scale_y, shift_y, nullptr);
                    }
                }
                else if (fitted == Fit::distant)
                {
                    using Placement = RasterWorkspace::GlyphPlacement;
                    placement = !ink.any ? Placement::redrawn_empty : ink.inside ? Placement::redrawn_far : Placement::redrawn_cut;
                    transform = exact;
                    plane_width = raster_width;
                    plane_height = raster_height;
                    scale_x = scale_y = 1;
                    shift_x = shift_y = 0;
                    grid = false;
                }
            }
        }
    }
    if (!grid)
        draw();
    if (workspace.glyph_scale_log)
        workspace.glyph_scale_log->push_back({exact.eM11, exact.eM22, transform.eM11, transform.eM22, placement, width_ratio, projected});
    return {plane_width, plane_height, padded_width, scale_x, scale_y, shift_x, shift_y, grid, placed};
}

// Whether a word without a quad is drawn through the glyph plane at a grid
// size (plain_coverage) and not straight into the line. Its box must fit the
// plane scratch, which also holds its drawing at exact scale when the grid
// size cannot be used.
bool plain_on_grid(const SourceWord &word, const RasterWorkspace &workspace) noexcept
{
    return ((workspace.snap_glyph_sizes && workspace.snap_plain_words) || word.letters.count) && !word.has_quad && !compressed_approximation(word) &&
           word.box.width > 0 && word.box.height > 0 &&
           static_cast<std::uint64_t>(word.box.width) * word.box.height <= RasterWorkspace::maximum_pixels;
}
// A word without a quad is fitted into its box. Its glyph plane is
// resampled onto the box pixels by one scale and
// one shift per axis: the remainder of the grid step and the measured ink
// placement. At exact scale that is a copy. Boxes of one line may overlap;
// as when such words were drawn into one canvas, the stronger ink is kept.
void plain_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                           std::span<unsigned char> coverage, std::span<unsigned char> paper,
                           RasterWorkspace &workspace, RowTypography typography)
{
    const int width = word.box.width, height = word.box.height;
    const auto exact = plain_glyph_transform(word, natural, typography);
    auto plane = draw_glyph_plane(word, natural, font, exact, width, height, workspace, false, workspace.plain_copy == 2);
    if (plane.grid && workspace.plain_copy)
    {
        // Copy pixel rows (and, when the ink is no wider than the box, pixel
        // columns) one to one, with the drawn ink centred in the box.
        const auto ink = glyph_plane_ink(workspace.glyph_alpha, plane.width, plane.height);
        if (ink.any)
        {
            plane.scale_y = 1;
            plane.shift_y = std::round((ink.top + ink.bottom - height) / 2);
            if (workspace.plain_copy == 2 && ink.right - ink.left <= width)
            {
                plane.scale_x = 1;
                plane.shift_x = std::round((ink.left + ink.right - width) / 2);
            }
        }
    }
    // Per output column and row: the first of two neighbouring plane samples
    // (stored plus two; zero when both lie outside) and the weight of the
    // second in 1/256.
    auto &taps = workspace.plain_taps;
    taps.assign(static_cast<std::size_t>(width) + height, 0);
    workspace.note_peak();
    const auto tap = [](int at, double scale, double shift, int extent) -> std::uint32_t {
        const double position = (at + .5) * scale + shift - .5;
        const double low = std::floor(position);
        if (!(low >= -1) || !(low < extent))
            return 0;
        return static_cast<std::uint32_t>(static_cast<int>(low) + 2) << 9 |
               static_cast<std::uint32_t>(std::lround((position - low) * 256));
    };
    for (int x = 0; x < width; ++x)
        taps[static_cast<std::size_t>(x)] = tap(x, plane.scale_x, plane.shift_x, plane.width);
    for (int y = 0; y < height; ++y)
        taps[static_cast<std::size_t>(width) + y] = tap(y, plane.scale_y, plane.shift_y, plane.height);
    const auto &alpha = workspace.glyph_alpha;
    const auto b = source.bounds();
    const auto padded = static_cast<std::size_t>(plane.padded_width);
    for (int y = 0; y < height; ++y)
    {
        const auto at = static_cast<std::size_t>(word.box.y - b.y + y) * b.width + word.box.x - b.x;
        std::fill_n(paper.data() + at, width, static_cast<unsigned char>(1));
        const auto row = taps[static_cast<std::size_t>(width) + y];
        if (!row)
            continue;
        // Plane row r is at padded row r + 1, plane column c at padded column c + 1.
        const auto *upper = alpha.data() + static_cast<std::size_t>((row >> 9) - 1) * padded;
        const auto *lower = upper + padded;
        const unsigned fy = row & 511U;
        auto *out = coverage.data() + at;
        for (int x = 0; x < width; ++x)
        {
            const auto column = taps[static_cast<std::size_t>(x)];
            if (!column)
                continue;
            const auto c = static_cast<std::size_t>((column >> 9) - 1);
            const unsigned fx = column & 511U;
            const unsigned value = ((upper[c] * (256 - fx) + upper[c + 1] * fx) * (256 - fy) +
                                    (lower[c] * (256 - fx) + lower[c + 1] * fx) * fy + 32768) >> 16;
            out[x] = std::max(out[x], static_cast<unsigned char>(std::min(value, 255U)));
        }
    }
}


std::optional<NativePixelCopy> native_pixel_copy(const SourceWord &word, const SourceProjection &projection,
                                                       const GlyphPlane &plane, int first, int width, int height)
{
    const auto frame = upright_frame(word, .25);
    if (!frame)
        return {};
    const auto edge = [](double v) { return static_cast<int>(std::ceil(v - .5)); };
    const auto &q = word.quad;
    // Both ends of each edge must enclose the same screen pixels.
    if (edge(q[0]) != edge(q[6]) || edge(q[2]) != edge(q[4]) ||
        edge(q[1]) != edge(q[3]) || edge(q[5]) != edge(q[7]))
        return {};
    NativePixelCopy copy{std::clamp(edge(frame->left) - first, 0, width),
                         std::clamp(edge(frame->top), 0, height),
                         std::clamp(edge(frame->right) - first, 0, width),
                         std::clamp(edge(frame->bottom), 0, height), 0, 0};
    if (copy.right <= copy.left || copy.bottom <= copy.top)
        return {};
    const auto plane_at = [&](int x, int y) -> std::optional<ProjectionPoint> {
        const auto unit = SourceProjection::map(projection.inverse, first + x + .5, y + .5);
        if (!unit || unit->x < 0 || unit->y < 0 || unit->x >= 1 || unit->y >= 1)
            return {};
        return ProjectionPoint{unit->x * (projection.raster_width * plane.scale_x) + (plane.shift_x - .5),
                               unit->y * (projection.raster_height * plane.scale_y) + (plane.shift_y - .5)};
    };
    const auto origin = plane_at(copy.left, copy.top);
    if (!origin)
        return {};
    copy.sx = static_cast<int>(std::lround(origin->x));
    copy.sy = static_cast<int>(std::lround(origin->y));
    if (copy.sx < 0 || copy.sy < 0 || copy.sx + copy.right - copy.left > plane.width ||
        copy.sy + copy.bottom - copy.top > plane.height)
        return {};
    // Keep the selected glyph size and ink fit. Every corner must map close
    // to the pixel reached by an integer translation of the existing plane.
    for (const int y : {copy.top, copy.bottom - 1})
        for (const int x : {copy.left, copy.right - 1})
        {
            const auto point = plane_at(x, y);
            constexpr double maximum_phase_error = .16;
            if (!point || std::abs(point->x - (copy.sx + x - copy.left)) > maximum_phase_error ||
                std::abs(point->y - (copy.sy + y - copy.top)) > maximum_phase_error)
                return {};
        }
    return copy;
}

void project_coverage(const SourceLine &source, const SourceWord &word, SourceBox natural, HFONT font,
                             std::span<unsigned char> coverage, std::span<unsigned char> paper,
                             RasterWorkspace &workspace, RowTypography row)
{
    const auto glyph_began = RasterProfile::now();
    const auto projection = source_projection(word.quad, word.box.width, word.box.height);
    demand(projection.has_value(), "Native source projection is not qualified.");
    const auto &p = *projection;
    const auto b = source.bounds();
    const auto start = static_cast<std::size_t>(word.box.y - b.y) * b.width + word.box.x - b.x;
    const auto raster_x = p.raster_width / p.width, raster_y = p.raster_height / p.height;
    auto exact = fitted_glyph_transform(natural, p.width, p.height, raster_x, raster_y);
    if (row.scale > 0 && word.drawing == SourceWord::Drawing::replace)
        if (const auto frame = upright_frame(word, .75))
            align_to_row(exact, word, natural, row, p.width, p.height, frame->top, raster_x, raster_y);
    const auto plane = draw_glyph_plane(word, natural, font, exact, p.raster_width, p.raster_height, workspace, true);
    const int plane_width = plane.width, plane_height = plane.height, padded_width = plane.padded_width;
    const double scale_x = plane.scale_x, scale_y = plane.scale_y, shift_x = plane.shift_x, shift_y = plane.shift_y;
    const bool grid = plane.grid;
    const auto &alpha_plane = workspace.glyph_alpha;
    const double extent_x = p.raster_width * scale_x, extent_y = p.raster_height * scale_y,
                 offset_x = shift_x - .5, offset_y = shift_y - .5;
    const int height = word.box.height;
    int first = 0, width = word.box.width, stride = b.width, requested = 0;
    auto output = coverage.subspan(start);
    auto output_paper = paper.subspan(start);
    auto& scratch = workspace.column_scratch;
    bool clip_fringe = false;
    if (workspace.fill_projected_slack && !plane.placed && word.text.size() >= 3)
    {
        const auto& q = word.quad;
        // Use the same screen-space columns before and after a one-column
        // horizontal trim. Apply fill in this frame, then respect the box.
        const int frame_first = static_cast<int>(std::ceil(std::min({q[0], q[2], q[4], q[6]}) - .5));
        const int frame_end = static_cast<int>(std::floor(std::max({q[0], q[2], q[4], q[6]}) - .5)) + 1;
        const int frame_width = frame_end - frame_first;
        if (frame_width > 0 && static_cast<std::uint64_t>(frame_width) * height <= RasterWorkspace::maximum_pixels)
            requested = grid ? projected_column_request(alpha_plane, plane_width, plane_height, frame_width,
                                                        p.raster_width, scale_x, shift_x)
                             : projected_column_request(alpha_plane, p.raster_width, p.raster_height, frame_width);
        if (requested)
        {
            first = frame_first;
            width = frame_width;
            clip_fringe = first < 0 || frame_end > word.box.width;
            if (clip_fringe)
            {
                const auto pixels = static_cast<std::size_t>(width) * height;
                scratch.fringe_alpha.assign(pixels, 0);
                scratch.fringe_paper.assign(pixels, 0);
                output = scratch.fringe_alpha;
                output_paper = scratch.fringe_paper;
                stride = width;
            }
            else
            {
                output = output.subspan(first);
                output_paper = output_paper.subspan(first);
            }
        }
    }
    workspace.note_peak();
    RasterProfile::get().add(RasterProfile::projected_glyph, glyph_began);
    const auto sample = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= plane_width || y >= plane_height)
            return 0.0;
        return static_cast<double>(alpha_plane[static_cast<std::size_t>(y+1)*padded_width+x+1]);
    };
    std::optional<NativePixelCopy> copy;
    if (workspace.snap_glyph_sizes && word.drawing == SourceWord::Drawing::replace && height <= 16)
        copy = native_pixel_copy(word, p, plane, first, width, height);
    if (copy)
    {
        for (int y = copy->top; y < copy->bottom; ++y)
        {
            const auto at = static_cast<std::size_t>(y) * stride + copy->left;
            const auto from = static_cast<std::size_t>(y - copy->top + copy->sy + 1) * padded_width + copy->sx + 1;
            std::copy_n(alpha_plane.data() + from, copy->right - copy->left, output.data() + at);
            std::fill_n(output_paper.data() + at, copy->right - copy->left, static_cast<unsigned char>(1));
        }
        if (workspace.glyph_scale_log)
            workspace.glyph_scale_log->back().placement = RasterWorkspace::GlyphPlacement::native_pixels;
    }
    for (int y = 0; !copy && y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto unit = SourceProjection::map(p.inverse, first + x + .5, y + .5);
            if (!unit || unit->x < 0 || unit->y < 0 || unit->x >= 1 || unit->y >= 1)
                continue;
            const auto at = static_cast<std::size_t>(y) * stride + x;
            output_paper[at] = 1;
            const auto rx = unit->x * extent_x + offset_x, ry = unit->y * extent_y + offset_y;
            const auto ix = static_cast<int>(std::floor(rx)), iy = static_cast<int>(std::floor(ry));
            const auto fx = rx - ix, fy = ry - iy;
            double s00, s10, s01, s11;
            if (ix >= -1 && iy >= -1 && ix < plane_width && iy < plane_height)
            {
                const auto *tap = alpha_plane.data() + static_cast<std::size_t>(iy + 1) * padded_width + (ix + 1);
                s00 = tap[0];
                s10 = tap[1];
                s01 = tap[padded_width];
                s11 = tap[padded_width + 1];
            }
            else
            {
                s00 = sample(ix, iy);
                s10 = sample(ix + 1, iy);
                s01 = sample(ix, iy + 1);
                s11 = sample(ix + 1, iy + 1);
            }
            const auto alpha = (s00 * (1 - fx) + s10 * fx) * (1 - fy) + (s01 * (1 - fx) + s11 * fx) * fy;
            output[at] = static_cast<unsigned char>(std::clamp(std::lround(alpha), 0L, 255L));
        }
    if (requested)
    {
        fill_projected_columns(output, output_paper, stride, width, height, requested, scratch);
        workspace.note_peak();
    }
    if (clip_fringe)
        for (int y = 0; y < height; ++y)
            for (int x = std::max(0, first); x < std::min(word.box.width, first + width); ++x)
            {
                const auto from = static_cast<std::size_t>(y) * width + x - first;
                if (!output_paper[from])
                    continue;
                const auto at = start + static_cast<std::size_t>(y) * b.width + x;
                coverage[at] = output[from];
                paper[at] = 1;
            }
}
} // namespace okuread::reading_fixture::native
