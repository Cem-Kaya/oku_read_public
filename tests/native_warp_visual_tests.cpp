// Generated glyph buffers only. No HWNDs, capture, input or saved pixels.
#include "native_surfaces.hpp"
#include "source_overlap.hpp"
#include "best_effort_source.hpp"
#include <array>
#include <cstdio>
#include <limits>
#include <random>

using namespace okuread::reading_fixture;

namespace
{
unsigned fringe_cases{};
void horizontal_fringe_pixels(HFONT font)
{
    for(int height:{8,24,64})for(int factor:{2,8,64})for(int side:{0,1})for(int tilt:{0,1})for(int shape:{0,1,2})
    for(const auto text:{L"ADANA",L"THERE",L"MEWGENICS",L"iiiiiiiiiiii",L"WWWWWWWWWWWW"}) {
        if(shape==2 && height==8)continue; // Perspective insets would make this frame smaller than the rescue minimum.
        const int width=height*factor,skew=height>=24 && tilt?3:0;
        SourceWord original{{0,0,width,height},text,0xf5e258,0x101010,true};
        original.drawing=SourceWord::Drawing::tilted;original.has_quad=true;
        original.quad={0.F,float(skew),float(width),0.F,float(width),float(height-skew),0.F,float(height)};
        if(shape==1)for(unsigned i=0;i<4;++i){original.quad[2*i]+=.375F;original.quad[2*i+1]-=.25F;}
        if(shape==2)original.quad={-.375F,float(skew)+.125F,float(width)+.375F,.375F,
                                  float(width)-.125F,float(height-skew)-.375F,.125F,float(height)-.125F};
        const std::array<SourceBox,1> other{{side?SourceBox{width-1,0,12,height}:SourceBox{-11,0,12,height}}};
        const auto rescued=reading_overlap_fallback(original,other);
        native::demand(rescued && rescued->can_draw() && rescued->has_quad,"Qualified horizontal fringe lost drawing.");
        native::demand(rescued->text==original.text && rescued->foreground==original.foreground &&
                       rescued->background==original.background,"Fringe changed literal text or palette.");
        const auto before=source_projection(original.quad,width,height),after=source_projection(rescued->quad,rescued->box.width,height);
        native::demand(before.has_value() && after.has_value(),"Fringe projection became invalid.");
        for(int y=0;y<=16;++y)for(int x=0;x<=16;++x) {
            const auto a=SourceProjection::map(before->forward,x/16.,y/16.);
            const auto b=SourceProjection::map(after->forward,x/16.,y/16.);
            native::demand(a && b && std::abs(a->x-(b->x+rescued->box.x))<=.001 && std::abs(a->y-b->y)<=.001,
                           "Fringe moved the original global drawing frame.");
        }
        const SourceBox monitor{-20,-20,9000,4096};
        SourceLine a{monitor,{original}},b{monitor,{*rescued}};a.validate();b.validate();
        native::Surface old_pixels(a,native::Appearance::source_colors,true),new_pixels(b,native::Appearance::source_colors,true);
        old_pixels.rasterize(font);new_pixels.rasterize(font);
        unsigned old_ink{},new_ink{};
        for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
            if(x>=rescued->box.x && x<rescued->box.right()) {
                const auto before_pixel=old_pixels.bitmap.pixels[static_cast<size_t>(y)*width+x];
                const auto after_pixel=new_pixels.bitmap.pixels[static_cast<size_t>(y)*new_pixels.bitmap.width+x-rescued->box.x];
                for(unsigned shift:{0U,8U,16U,24U})
                    native::demand(std::abs(int((before_pixel>>shift)&255)-int((after_pixel>>shift)&255))<=2,
                                   "Horizontal clipping changed glyphs beyond the one removed column.");
                old_ink+=(before_pixel>>24)>=16;new_ink+=(after_pixel>>24)>=16;
            }
        }
        if(!old_ink || !new_ink) {
            unsigned old_nonzero{},new_nonzero{};
            for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
                old_nonzero+=(old_pixels.bitmap.pixels[static_cast<size_t>(y)*width+x]>>24)!=0;
                if(x<new_pixels.bitmap.width)new_nonzero+=(new_pixels.bitmap.pixels[static_cast<size_t>(y)*new_pixels.bitmap.width+x]>>24)!=0;
            }
            std::printf("{\"event\":\"fringe_thin_raster\",\"width\":%d,\"height\":%d,\"side\":%d,\"tilt\":%d,\"characters\":%zu,\"old_alpha64\":%u,\"new_alpha64\":%u,\"old_nonzero\":%u,\"new_nonzero\":%u}\n",
                width,height,side,tilt,wcslen(text),old_ink,new_ink,old_nonzero,new_nonzero);
            native::demand(old_nonzero && new_nonzero,"Fringe generated an empty word.");
        }
        ++fringe_cases;
    }
    SourceWord original{{0,0,100,20},L"Safe",0xffffff,0,true};original.has_quad=true;original.quad={0,0,100,0,100,20,0,20};
    for(int mode=0;mode<8;++mode) {
        auto a=original,b=original;b.box.width=99;
        if(mode==0)a.drawing=SourceWord::Drawing::unfitted_ink;
        if(mode==1)a.has_quad=false;
        if(mode==2)a.drawing=SourceWord::Drawing::curved;
        if(mode==3){b.box.width=100;b.box.height=19;}
        if(mode==4)b.box.width=98;
        if(mode==5)a.quad[0]=std::numeric_limits<float>::quiet_NaN();
        if(mode==6){a.box.width=20;b.box.width=19;a.quad={0,0,20,0,20,20,0,20};}
        if(mode==7)a.quad={0,30,100,0,100,10,0,40};
        native::demand(!preserve_horizontal_fringe_drawing(a,b),"Unqualified trim acquired drawing authority.");
    }
    for(float outside:{.49F,.5F,.51F,1.F,1.49F,1.5F,1.501F}) {
        const std::array<float,8> q{-outside,0,99,0,99,20,-outside,20};
        native::demand(source_projection(q,100,20).has_value()==(outside<=1.5F),"Horizontal clip bound drifted.");
    }
    native::demand(!source_projection({-1,0,101,0,101,20,-1,20},100,20),"Both-side protrusion was accepted.");
    native::demand(!source_projection({0,-.51F,100,-.51F,100,19,0,19},100,20),"Vertical clip bound was expanded.");
    native::demand(!source_projection({-1,0,37,0,37,20,-1,20},38,20),"Narrow clipped frame was accepted.");
    native::demand(!source_projection({-1,0,99,0,99,1,-1,1},100,20),"Tiny projected frame bypassed the clipped minimum.");
    std::printf("{\"event\":\"horizontal_fringe_pixels\",\"passed\":true,\"cases\":%u,\"negative_cases\":8,\"actual_raster\":true}\n",fringe_cases);
}
SourceBox ink_bounds(const native::Bitmap &bitmap, unsigned threshold = 128)
{
    int left = bitmap.width, top = bitmap.height, right{}, bottom{};
    for (int y = 0; y < bitmap.height; ++y)
        for (int x = 0; x < bitmap.width; ++x)
            if ((bitmap.pixels[static_cast<std::size_t>(y) * bitmap.width + x] >> 24) >= threshold)
            {
                left = std::min(left, x);
                top = std::min(top, y);
                right = std::max(right, x + 1);
                bottom = std::max(bottom, y + 1);
            }
    return right > left && bottom > top ? SourceBox{left, top, right - left, bottom - top} : SourceBox{};
}
void row_glyph_check(HFONT font)
{
    const auto precise = [](SourceBox box, const wchar_t *text) {
        SourceWord word{box, text};
        const auto width = static_cast<float>(box.width), height = static_cast<float>(box.height);
        word.has_quad = true;
        word.quad = {0, 0, width, 0, width, height, 0, height};
        return word;
    };
    SourceWord approximate{{104, 10, 72, 39}, L"right"};
    approximate.drawing = SourceWord::Drawing::approximate;
    SourceLine line{{0, 0, 320, 96}, {precise({8, 25, 30, 15}, L"ace"),
        precise({48, 20, 48, 25}, L"Hyp"), approximate, precise({190, 8, 47, 39}, L"END!")}};
    line.validate();
    const std::array<SourceBox, 4> outlines{{{0, -15, 30, 15}, {0, -20, 48, 25},
                                            {0, -19, 56, 23}, {0, -20, 47, 20}}};
    const auto row = native::row_typography(line, outlines);
    native::demand(row.scale == 1 && row.baseline == 40, "Row baseline confused caps, descenders or punctuation.");
    const auto borrowed = native::plain_glyph_transform(approximate, outlines[2], row);
    native::demand(borrowed.eM22 == 1 && borrowed.eDy == 30, "Approximate word did not take its row's size and baseline.");
    const std::array<SourceBox, 4> mixed_outlines{{{0, -12, 24, 12}, {0, -25, 60, 31},
                                                  outlines[2], outlines[3]}};
    const std::array<int, 4> cap_heights{16, 25, 20, 20};
    const auto cap_row = native::row_typography(line, mixed_outlines, cap_heights);
    native::demand(std::abs(cap_row.scale - 20) < .1 && std::abs(cap_row.baseline - 40) < .1,
                   "A change of font metrics broke the physical cap-height vote.");
    line.words[0].origin = 0;
    line.words[1].origin = 1;
    const auto peer_row = native::approx_row_typography(approximate, line.monitor, mixed_outlines[2], std::span(&line, 1),
        [&](const SourceWord &peer) { return mixed_outlines[peer.origin]; }, cap_heights[2],
        [&](const SourceWord &peer) { return cap_heights[peer.origin]; });
    native::demand(std::abs(peer_row.scale - 1) < .01 && std::abs(peer_row.baseline - 40) < .3,
                   "An approximate word inherited the scale of a different face.");
    const auto &inflated = line.words[3];
    auto tall = native::fitted_glyph_transform(outlines[3], inflated.box.width, inflated.box.height, 1, 1);
    native::align_to_row(tall, inflated, outlines[3], row, inflated.box.width, inflated.box.height, 0, 1, 1);
    native::demand(tall.eM22 == 1 && tall.eDy == 32, "Inflated box set the raster height.");
    auto display = native::fitted_glyph_transform(outlines[3], 95, 42, 1, 1);
    const auto previous = display.eM22;
    native::align_to_row(display, inflated, outlines[3], row, 95, 42, 0, 1, 1);
    native::demand(display.eM22 == previous, "A deliberate change in display size was flattened.");
    approximate.displaced = true;
    const auto displaced = native::plain_glyph_transform(approximate, outlines[2], row);
    const auto isolated = native::plain_glyph_transform(approximate, outlines[2], {});
    native::demand(displaced.eM22 == isolated.eM22 && displaced.eDy == isolated.eDy,
           "A displaced word followed the row's baseline.");

    const auto small = precise({10, 60, 30, 15}, L"ace");
    const SourceLine tiny{line.monitor, {small}};
    tiny.validate();
    native::RasterWorkspace workspace;
    workspace.snap_glyph_sizes = true;
    workspace.fit_glyph_ink = 0; // Use the unity grid size without an ink-width correction.
    workspace.fill_projected_slack = false;
    std::vector<native::RasterWorkspace::GlyphScales> scales;
    workspace.glyph_scale_log = &scales;
    std::array<unsigned char, 450> alpha{}, paper{};
    native::project_coverage(tiny, small, outlines[0], font, alpha, paper, workspace);
    native::demand(scales.size() == 1 && scales.front().placement == native::RasterWorkspace::GlyphPlacement::native_pixels &&
           std::count(paper.begin(), paper.end(), 1) == 30 * 15 &&
           std::any_of(alpha.begin(), alpha.end(), [](auto value) { return value >= 128; }),
           "Small upright glyphs left the native-pixel path or lost their ink.");
    // The unity grid has a three-pixel margin on each side and eight extra
    // columns of right slack. The saved alpha plane also has its one-pixel pad.
    for (int y = 0; y < 15; ++y)
        for (int x = 0; x < 30; ++x)
            native::demand(alpha[y * 30 + x] == workspace.glyph_alpha[(y + 4) * 46 + x + 4],
                   "Small upright glyphs were resampled after drawing.");
    auto nearly_upright = small;
    nearly_upright.quad = {0, 0, 30, .03F, 29.99F, 15, 0, 14.97F};
    const SourceLine nearly_flat{line.monitor, {nearly_upright}};
    nearly_flat.validate();
    native::project_coverage(nearly_flat, nearly_upright, outlines[0], font, alpha, paper, workspace);
    native::demand(scales.back().placement == native::RasterWorkspace::GlyphPlacement::native_pixels,
                   "Subpixel skew disabled an aligned raster copy.");
    auto outlined_display = precise({10, 60, 96, 21}, L"SAMPLE");
    outlined_display.has_colors = outlined_display.has_outline = true;
    outlined_display.foreground = 0xc61e20;
    outlined_display.weight_tier = 1;
    outlined_display.outline_width = 1;
    native::demand(native::drawing_weight(outlined_display) == 0, "The narrow coloured core retained a heavy weight.");
    outlined_display.foreground = 0xf0f0f0;
    native::demand(native::drawing_weight(outlined_display) == 1, "Neutral outlined text lost its selected face.");
    std::printf("{\"event\":\"source_row_glyph_fit\",\"passed\":true,\"baseline\":40,\"native_pixel_area\":450}\n");
}

void condensed_approximation_check(HFONT font)
{
    native::Bitmap canvas({0, 0, 8, 8});
    const auto previous = SelectObject(canvas.dc, font);
    const native::BaselineAlignment alignment(canvas.dc);
    native::RasterWorkspace workspace;
    SourceWord word{{0, 0, 1, 80}, L"NARROW"};
    word.drawing = SourceWord::Drawing::approximate;
    word.weight_tier = 2;
    const auto outline = native::measure_ink_path(canvas.dc, word, workspace);
    native::demand(outline.height > 0 && outline.width > 0, "The condensed fixture needs a regular outline.");
    word.box.width = static_cast<int>(std::lround(.70 * word.box.height * outline.width / outline.height));
    auto natural = outline;
    native::RowTypography row{};
    native::demand(!native::fit_condensed_display(canvas.dc, word, natural, row, workspace),
                   "An approximate rectangle alone selected a condensed face.");
    word.letters = {6, {{0, 35, 0, 255}, {42, 76, 0, 255}, {84, 120, 0, 255},
                        {130, 160, 0, 255}, {169, 206, 0, 255}, {213, 255, 0, 255}}};
    auto precise = word;
    precise.drawing = SourceWord::Drawing::replace;
    auto precise_ink = outline;
    const auto expected = native::fit_condensed_display(canvas.dc, precise, precise_ink, row, workspace);
    const auto condensed = native::fit_condensed_display(canvas.dc, word, natural, row, workspace);
    native::demand(condensed == expected, "Qualified large approximations and exact words chose different faces.");
    if (condensed)
        native::demand(condensed == native::condensed_display_font(2) &&
                       natural.width * outline.height < outline.width * natural.height,
                       "The condensed approximation did not use its weighted, narrower outline.");
    word.displaced = true;
    natural = outline;
    native::demand(!native::fit_condensed_display(canvas.dc, word, natural, row, workspace),
                   "A displaced approximation selected a condensed face using its old source bands.");
    std::printf("{\"event\":\"condensed_approximation_fit\",\"narrower_face\":%s}\n", condensed ? "true" : "false");
    SelectObject(canvas.dc, previous);
}

void baseline_fit_large_lowercase()
{
    const auto font = CreateFontW(-32, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  0, 0, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    native::demand(font != nullptr, "Baseline fixture font failed.");
    SourceLine line{{0, 0, 600, 128}, {{{0, 0, 600, 128}, L"oxen", 0, 0xffffff, true}}};
    for (const bool projected : {false, true}) {
        auto& word = line.words.front();
        word.has_quad = projected;
        if (projected)
            word.quad = {0, 0, 600, 0, 600, 128, 0, 128};
        line.validate();
        native::Surface rendered(line, native::Appearance::source_colors, true);
        rendered.rasterize(font);
        const auto ink = ink_bounds(rendered.bitmap, 16);
        native::demand(ink.height > 0 && ink.y <= 3 && ink.bottom() >= 124,
                       "Large lowercase ink drifted vertically during font realization.");
    }
    DeleteObject(font);
}

bool inside(const std::array<float,8> &quad, double x, double y)
{
    for (unsigned i = 0; i < 4; ++i)
    {
        const auto j = (i + 1) % 4;
        if ((quad[2*j]-quad[2*i])*(y-quad[2*i+1]) - (quad[2*j+1]-quad[2*i+1])*(x-quad[2*i]) < -1e-5)
            return false;
    }
    return true;
}

void projected_pixels(HFONT font, const std::array<float,8> &quad, int width, int height, bool slope)
{
    SourceLine line{{-500,-300,2000,1000}, {{{-420,-220,width,height},L"HHHH",0xdab873,0x161d2a,true}}};
    auto &word = line.words[0];
    word.drawing = SourceWord::Drawing::tilted;
    word.has_quad = true;
    word.quad = quad;
    line.validate();
    native::Surface rendered(line, native::Appearance::source_colors, true);
    rendered.rasterize(font);
    unsigned count{}, clear{};
    double sx{}, sy{}, xx{}, xy{};
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const auto pixel = rendered.bitmap.pixels[static_cast<std::size_t>(y)*width+x];
            const auto alpha = pixel >> 24;
            native::demand((pixel & 255) <= alpha && ((pixel >> 8) & 255) <= alpha && ((pixel >> 16) & 255) <= alpha,
                           "Projected glyphs are not premultiplied.");
            if (!inside(quad,x+.5,y+.5))
            {
                native::demand(pixel == 0, "Projected ink escaped its independent source polygon.");
                ++clear;
            }
            if (alpha >= 128)
            {
                ++count;
                sx += x;sy += y;xx += double(x)*x;xy += double(x)*y;
            }
        }
    native::demand(count > 100 && clear > 100, "A source projection was blank or filled its bounding rectangle.");
    if (slope)
        native::demand((xy-sx*sy/count)/(xx-sx*sx/count) > .08,
                       "Tilted source text was flattened into a horizontal word.");
    auto moved = line;
    moved.monitor.x += 700;moved.monitor.y += 100;
    moved.words[0].box.x += 700;moved.words[0].box.y += 100;
    moved.validate();
    native::Surface translated(moved, native::Appearance::source_colors, true);
    translated.rasterize(font);
    native::demand(std::equal(rendered.bitmap.pixels,rendered.bitmap.pixels+std::size_t(width)*height,
                              translated.bitmap.pixels),
                   "Source projection changed pixels at a different monitor origin.");
}
void approximate_raster_pixels(HFONT font) {
    for(const auto offset:std::array<POINT,3>{{{0,0},{-733,-211},{901,403}}}){
        const SourceBox monitor{offset.x,offset.y,400,300};
        SourceWord precise{{offset.x+100,offset.y+100,128,36},L"IIII",0xffffff,0,true};
        precise.origin=0;precise.has_quad=true;precise.quad={0,0,128,0,128,36,0,36};
        auto missing=precise;missing.origin=1;missing.drawing=SourceWord::Drawing::unfitted_ink;missing.has_quad=false;missing.quad={};
        auto positioned=missing;positioned.origin=2;positioned.box.y+=100;
        SourceLines source{{{monitor,{precise}},{monitor,{positioned}}}};source.validate();
        std::vector<ApproximateCandidate> candidates;
        for(const auto& word:std::array{precise,missing,positioned})candidates.push_back(*approximate_candidate(word,monitor,word.origin));
        native::Surface original(source.lines[0],native::Appearance::source_colors,true);original.rasterize(font);
        const auto completed=complete_approximate_drawing(source,candidates);
        native::demand(completed.promoted.size()==1 && completed.added.size()==1,"A bounded fallback failed to retain all complete literals.");
        source.validate();
        native::Surface unchanged(source.lines[0],native::Appearance::source_colors,true);unchanged.rasterize(font);
        native::demand(std::equal(original.bitmap.pixels,original.bitmap.pixels+128*36,unchanged.bitmap.pixels),"Fallback changed the existing precise word's pixels.");
        for(const auto& line:source.lines){
            native::Surface painted(line,native::Appearance::source_colors,true);painted.rasterize(font);
            unsigned groups{};bool in_ink=false;
            for(int x=0;x<painted.bitmap.width;++x){
                bool column=false;for(int y=0;y<painted.bitmap.height;++y)column=column || (painted.bitmap.pixels[static_cast<size_t>(y)*painted.bitmap.width+x]>>24)>=16;
                if(column && !in_ink)++groups;in_ink=column;
            }
            native::demand(groups==4,"Approximate raster lost a complete glyph in a four-glyph literal.");
        }
        const auto& moved=source.lines.back().words[0];
        native::demand(moved.approximate && moved.displaced && std::abs(moved.box.x-missing.box.x)<=36 && std::abs(moved.box.y-missing.box.y)<=36,
                       "A fully occupied word moved outside its bounded nearby fallback.");
        std::size_t exhausted=2000001;
        native::demand(!approximate_position(candidates[1],{&precise.box,1},exhausted),"Approximate placement bypassed its work budget.");
    }
    native::demand(!approximate_candidate({{-100,0,20,20},L"Offscreen"},{0,0,400,300}),"Off-screen source text acquired a guessed position.");
    const auto large=approximate_candidate({{0,0,2000,2000},L"Complete"},{0,0,2000,2000});
    native::demand(large && std::uint64_t(large->word.box.width)*large->word.box.height<=1048576,"Approximate title bypassed the allocation cap.");
    for(const auto palette:{0,1,2}) {
        SourceWord word{{20,20,256,48},std::wstring(32,L'W')};
        if(palette){word.has_colors=true;word.foreground=palette==1?0:0x181818;word.background=0;}
        word=approximate_drawing(word);
        SourceLine line{{0,0,400,200},{word}};
        // Round-trip to exercise the exact mode consumed by the product.
        const auto decoded=decode_source_lines(encode_source_lines(SourceLines{{line}}));
        native::Surface raster(decoded.lines[0],native::Appearance::source_colors,true);raster.rasterize(font);
        const auto ink=ink_bounds(raster.bitmap,16);
        native::demand(ink.height>=44 && ink.width>=250,"A long approximate literal shrank to a thin line.");
        unsigned dark{},light{};
        for(int i=0;i<256*48;++i){const auto p=raster.bitmap.pixels[i];if((p>>24)<200)continue;dark+=(p&0xffffff)<0x202020;light+=(p&0xffffff)>0xe0e0e0;}
        native::demand(dark && light,"Unknown-palette approximate text lacks opposite-contrast ink and outline.");
    }
    for(const int length:{32,256,1024,2048})for(const auto size:std::array<SourceBox,3>{{{0,0,64,6},{0,0,128,24},{0,0,512,64}}}) {
        SourceWord word{size,std::wstring(static_cast<std::size_t>(length),L'W'),0xffffff,0,true};word=approximate_drawing(word);
        const auto decoded=decode_source_lines(encode_source_lines(SourceLines{{{{0,0,600,100},{word}}}}));
        native::Surface painted(decoded.lines[0],native::Appearance::source_colors,true);painted.rasterize(font);
        const auto ink=ink_bounds(painted.bitmap,16);
        native::demand(ink.width>0 && ink.height>=size.height-2,"A maximum-length fallback lost its complete vertical ink span.");
    }
    {
        auto candidate=*approximate_candidate({{100,100,20,20},L"Test"},{0,0,400,300});
        std::vector<SourceBox> occupied{{100,100,20,20},{80,100,20,20},{120,100,20,20},{100,80,20,20},{100,120,20,20}};
        std::size_t work{};const auto diagonal=approximate_position(candidate,occupied,work);
        native::demand(diagonal && diagonal->width==20 && diagonal->height==20 && diagonal->x!=100 && diagonal->y!=100,
                       "Cardinal blockers hid a free bounded diagonal position.");
        occupied.clear();for(int y=0;y<13;++y)for(int x=0;x<13;++x)if(x!=6 || y!=6)occupied.push_back({x*12,y*12,12,12});
        std::mt19937 random(0);std::shuffle(occupied.begin(),occupied.end(),random);
        candidate=*approximate_candidate({{0,0,156,156},L"Test"},{0,0,156,156});work=0;
        const auto hole=approximate_position(candidate,occupied,work);
        native::demand(hole && same_source_box(*hole,{72,72,12,12}) && work<=2000000,"Bounded exact search lost a valid hole after beam pruning.");
        candidate=*approximate_candidate({{30,30,4,4},L"I"},{0,0,100,100});work=0;
        const auto empty=approximate_position(candidate,{},work);occupied={{80,80,4,4}};work=0;
        const auto unrelated=approximate_position(candidate,occupied,work);
        native::demand(empty && unrelated && same_source_box(*empty,*unrelated),"A far-away box changed minimum fallback eligibility.");
    }
}
}

int main()
{
    HFONT font{};
    try
    {
        font = CreateFontW(-64, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                           ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        native::demand(font != nullptr, "Generated warp font failed.");
        baseline_fit_large_lowercase();
        {
            // Two source words recognized as a single token. Register two
            // shaped runs at their gap, including a mask with padded origin.
            SourceLine caption{{0,0,200,100},{{{8,8,100,32},L"mmmm",0xffffff,0,true}}};
            auto& w=caption.words.front();
            w.has_quad=true; w.quad={0,0,100,0,100,32,0,32};
            w.has_outline=true; w.outline_width=1;
            auto mask=std::make_shared<okuread::InkCover>();
            mask->width=104; mask->height=36; mask->dx=-2; mask->dy=-2;
            mask->box_width=100; mask->box_height=32; mask->kind=okuread::InkCover::grown;
            mask->bits.resize(mask->stride()*mask->height); mask->grid.resize(3);
            for (int y=3;y<33;++y) for (int x=0;x<104;++x)
                if (x<47 || x>=57) mask->bits[y*mask->stride()+x/8]|=static_cast<unsigned char>(1U<<(x%8));
            w.ink_cover=mask;
            native::demand(native::caption_word_spans(w).empty(),
                           "Uniform paper changed an existing word fit.");
            mask->cell=16;
            mask->grid.resize(3*mask->columns()*mask->rows());
            std::fill_n(mask->grid.begin(),3,std::uint8_t{255});
            native::demand(native::caption_word_spans(w).empty(),
                           "An isolated paper sample changed an ordinary word fit.");
            for (unsigned c=0; c<mask->columns()*mask->rows(); ++c)
                std::fill_n(mask->grid.begin()+3*c,3,static_cast<unsigned char>(12*(c%mask->columns())));
            const auto spans=native::caption_word_spans(w);
            native::demand(spans.size()==2 && spans[0].right==43 && spans[1].left==57,
                           "Padded source word separator lost its bearings.");
            native::Surface draw(caption,native::Appearance::source_colors,true);
            draw.rasterize(font);
            int left=0, right=0, gap=0;
            for (int y=0;y<32;++y) for (int x=0;x<100;++x)
                if (draw.bitmap.pixels[y*draw.bitmap.width+x]>>24 >=128U) {
                    if (x<43) ++left;
                    else if (x>=57) ++right;
                    else if (x>=45 && x<=54) ++gap;
                }
            native::demand(left && right && !gap && caption.text()==L"mmmm",
                           "A fused OCR token lost its source space in the drawn raster.");
        }
        // Check the final alpha plane, including the fractional quad sampler.
        SourceLine mixed{{0,0,200,100},{{{0,0,124,66},L"Get",0xffffff,0,true}}};
        auto& word=mixed.words[0];
        word.has_quad=true;
        word.quad={0,0,124,0,124,66,0,66};
        word.letters={3,{{0,100,0,248},{114,173,96,252},{189,254,96,250}}};
        native::Surface mixed_raster(mixed,native::Appearance::source_colors,true);
        mixed_raster.rasterize(font);
        const auto band=[&](int low,int high) {
            int first=66,last=-1;
            for(int x=low;x<high;++x)for(int y=0;y<66;++y)
                if((mixed_raster.bitmap.pixels[y*mixed_raster.bitmap.width+x]>>24)>=128) {
                    first=std::min(first,y);last=std::max(last,y);
                }
            return std::pair(first,last);
        };
        const auto initial=band(0,52), body=band(54,88), final_letter=band(91,124);
        native::demand(initial.first<5 && body.first>=20 && final_letter.first>=20 &&
                       std::abs(initial.second-body.second)<=3 && std::abs(initial.second-final_letter.second)<=3 &&
                       mixed.text()==L"Get", "Mixed capitals lost their size step, baseline or readable spelling.");
        // Production font height and weight selection, including the semibold
        // face whose whole-word aspect ratio also qualifies for condensation.
        auto weights=native::create_glyph_font_set();
        for (std::uint8_t tier=0;tier<weights.count;++tier) {
            word.weight_tier=tier;
            word.text=L"GET";
            native::Surface weighted(mixed,native::Appearance::source_colors,true);
            weighted.rasterize(weights.select(0), nullptr, &weights);
            unsigned tall{}, short_top{};
            for(int y=0;y<20;++y)for(int x=0;x<124;++x)
                if ((weighted.bitmap.pixels[y*weighted.bitmap.width+x]>>24)>=128) {
                    if (x<52) ++tall; else ++short_top;
                }
            native::demand(tall && !short_top,"Weight selection lost the measured small capitals.");
        }
        word.text=L"HHH";
        word.letters={3,{{0,39,36,227},{95,148,9,245},{205,253,31,229}}};
        for (std::uint8_t tier=0;tier<weights.count;++tier) {
            word.weight_tier=tier;
            native::Surface tracked(mixed,native::Appearance::source_colors,true);
            tracked.rasterize(weights.select(0),nullptr,&weights);
            unsigned raised_middle=0, raised_outer=0, gap=0;
            for(int y=0;y<66;++y)for(int x=0;x<124;++x) {
                if((tracked.bitmap.pixels[y*tracked.bitmap.width+x]>>24)<128) continue;
                if(y<6) {
                    if(x>35 && x<90) ++raised_middle;
                    else ++raised_outer;
                }
                gap+=(x>24 && x<43) || (x>78 && x<97);
            }
            native::demand(raised_middle && !raised_outer && !gap,
                           "Weighted display lettering lost a measured top edge or its tracking.");
        }
        native::destroy_glyph_font_set(weights);
        word.text=L"TEG";
        word.letters={3,{{0,68,96,250},{72,139,96,250},{145,254,0,250}}};
        native::Surface trailing_cap(mixed,native::Appearance::source_colors,true);
        trailing_cap.rasterize(font);
        unsigned high_left{},high_right{};
        for(int y=0;y<18;++y)for(int x=0;x<124;++x)
            if((trailing_cap.bitmap.pixels[y*trailing_cap.bitmap.width+x]>>24)>=128) {
                if(x<68) ++high_left; else ++high_right;
            }
        native::demand(!high_left && high_right,"A tall noninitial capital lost its shared baseline.");
        word.text=L"III";
        word.has_outline=true; word.outline_width=1; word.seeded_bands=true;
        word.letters={3,{{0,65,90,230},{75,160,0,250},{172,250,90,190}}};
        native::Surface outlined_core(mixed,native::Appearance::source_colors,true);
        outlined_core.rasterize(font);
        unsigned outer_high{},middle_high{};
        for(int y=0;y<16;++y)for(int x=0;x<124;++x)
            if((outlined_core.bitmap.pixels[y*outlined_core.bitmap.width+x]>>24)>=128) {
                if(x<36 || x>=80) ++outer_high; else ++middle_high;
            }
        native::demand(!outer_high && middle_high,"Close outlined capitals lost their measured core heights.");
        word.has_outline=false; word.outline_width=0; word.seeded_bands=false;
        // Keep the raised mark above the body on a sloping baseline.
        word.text=L"I'll";
        word.letters={4,{{0,70,2,252},{75,102,75,134},{111,176,98,236},{183,251,91,229}}};
        auto initial_mask=std::make_shared<okuread::InkCover>();
        initial_mask->width=124; initial_mask->height=66; initial_mask->kind=okuread::InkCover::grown;
        initial_mask->bits.resize(initial_mask->stride()*66);
        for (int y=0;y<66;++y) for (int x=0;x<35;++x)
            if (y<12 || y>=53 || (x>=10 && x<24))
                initial_mask->bits[y*initial_mask->stride()+x/8]|=static_cast<unsigned char>(1U<<(x%8));
        word.ink_cover=initial_mask;
        native::Surface contraction(mixed,native::Appearance::source_colors,true);
        contraction.rasterize(font);
        unsigned marked{}, below_mark{}, above_body{};
        for(int y=0;y<66;++y)for(int x=0;x<124;++x) {
            if((contraction.bitmap.pixels[y*contraction.bitmap.width+x]>>24)<128) continue;
            if(x>=37 && x<49) {
                if(y<40) ++marked; else ++below_mark;
            }
            if(x>=55 && y<18) ++above_body;
        }
        native::demand(marked && !below_mark && !above_body && mixed.text()==L"I'll",
                       "Mixed-cap contraction lost its raised mark or readable spelling.");
        const auto initial_width=[&](int y) {
            int width=0;
            for (int x=0;x<36;++x) width+=(contraction.bitmap.pixels[y*contraction.bitmap.width+x]>>24)>=128;
            return width;
        };
        native::demand(initial_width(5)>initial_width(32)*1.5 && initial_width(60)>initial_width(32)*1.5,
                       "A broad mixed-cap I lost its bars or widened its stem.");
        word.ink_cover.reset();
        word.seeded_bands=true;
        native::demand(!approximate_drawing(word).seeded_bands,"Discarded bands retained their provenance.");
        const auto candidate=approximate_candidate(word,mixed.monitor);
        native::demand(candidate.has_value(),"Expected a bounded fallback.");
        SourceWord boxed=candidate->word;
        boxed.box.width-=4;
        boxed.letters=approximate_letter_bands(*candidate,boxed.box);
        const auto decoded=decode_source_lines(encode_source_lines(SourceLines{{{mixed.monitor,{boxed}}}}));
        const auto& restored=decoded.lines.front().words.front();
        native::demand(!restored.has_quad && restored.letters.count==4 && restored.text==word.text &&
                       restored.drawing==SourceWord::Drawing::approximate,"In-place letter bands lost on the wire.");
        auto reading_only=boxed;
        reading_only.drawing=SourceWord::Drawing::unfitted_ink;
        reading_only.letters={};
        reading_only.seeded_bands=false;
        SourceLines promoted{{{mixed.monitor,{reading_only}}}};
        complete_approximate_drawing(promoted,{&*candidate,1});
        native::demand(promoted.lines.front().words.front().seeded_bands && promoted.lines.front().words.front().letters.count==4 &&
                       promoted.lines.front().words.front().letters.values[3].left==boxed.letters.values[3].left,
                       "A promoted in-place word did not remap from its original fitted quad.");
        auto moved_box=boxed.box;
        moved_box.x+=30;
        native::demand(!approximate_letter_bands(*candidate,moved_box).count,
                       "A displaced fallback retained the letter coordinates.");
        {
            // The middle glyph is three pixels left of its grown source
            // silhouette. Both exterior bearings already fit.
            SourceWord caption{{0,0,48,32},L"Hit"};
            caption.has_outline=true;
            auto mask=std::make_shared<okuread::InkCover>();
            mask->width=48; mask->height=32; mask->kind=okuread::InkCover::grown;
            mask->bits.resize(mask->stride()*32);
            std::vector<unsigned char> ink(48*32),wanted(48*32),paper(48*32,1);
            for (int y=0;y<32;++y) for (int x=0;x<48;++x) {
                if (y>=4 && y<28 && ((x>=3 && x<9) || (x>=21 && x<27) || (x>=38 && x<44))) {
                    const int shift=(x>=21 && x<27) ? 3 : 0;
                    ink[y*48+x-shift]=wanted[y*48+x]=255;
                }
                if (y>=2 && y<30 && ((x>=1 && x<11) || (x>=19 && x<29) || (x>=36 && x<46)))
                    mask->bits[y*mask->stride()+x/8]|=static_cast<unsigned char>(1U<<(x%8));
            }
            caption.ink_cover=mask;
            const auto original=ink;
            caption.displaced=true;
            native::register_caption_letters(caption,ink,paper,48);
            native::demand(ink==original,"A moved caption borrowed registration from its original box.");
            caption.displaced=false;
            native::register_caption_letters(caption,ink,paper,48);
            const auto agreement=[&](const auto& raster) {
                unsigned overlap=0;
                for (std::size_t i=0;i<raster.size();++i) overlap+=raster[i] && wanted[i];
                return overlap;
            };
            native::demand(agreement(ink)>agreement(original) &&
                           std::count(ink.begin(),ink.end(),255)==std::count(original.begin(),original.end(),255),
                           "Caption registration missed the measured ink or changed its glyph mass.");
            for (int y=0;y<32;++y) for (int x=0;x<48;++x)
                if (x<12 || x>32) native::demand(ink[y*48+x]==original[y*48+x],"Caption registration moved a word bearing.");
        }
        horizontal_fringe_pixels(font);
        row_glyph_check(font);
        condensed_approximation_check(font);
        approximate_raster_pixels(font);
        {
            // A fitted partial reading inside a fitted whole word yields its
            // target; unrelated, curved, approximate or outside words do not.
            const auto fitted=[](SourceBox box,const wchar_t* text){
                SourceWord w{box,text,0x101010,0xf0f0f0,true};w.drawing=SourceWord::Drawing::tilted;w.has_quad=true;
                w.quad={0.F,0.F,float(box.width),0.F,float(box.width),float(box.height),0.F,float(box.height)};return w;};
            const auto whole=fitted({100,100,120,24},L"Readable");
            native::demand(fitted_word_covers_partial_reading(fitted({102,100,40,24},L"rea"),whole),"A fitted prefix did not yield to its whole word.");
            native::demand(fitted_word_covers_partial_reading(fitted({180,101,38,22},L"BLE"),whole),"A fitted suffix did not yield to its whole word.");
            native::demand(!fitted_word_covers_partial_reading(fitted({102,100,40,24},L"xyz"),whole),"Unrelated text yielded to a neighbour.");
            native::demand(!fitted_word_covers_partial_reading(fitted({60,100,60,24},L"Rea"),whole),"A mostly outside reading yielded.");
            native::demand(!fitted_word_covers_partial_reading(whole,fitted({102,100,40,24},L"rea")),"A whole word yielded to its part.");
            native::demand(!fitted_word_covers_partial_reading(fitted({100,100,120,24},L"Readable"),whole),"An equal reading yielded.");
            auto curved=whole;curved.drawing=SourceWord::Drawing::curved;
            native::demand(!fitted_word_covers_partial_reading(fitted({102,100,40,24},L"rea"),curved),"A part yielded to a curved word.");
            // A tilted word's axis-aligned box spans empty corners over the next
            // line; a separate short word there keeps its target.
            auto tilted=fitted({100,100,200,40},L"Readable");
            tilted.quad={0.F,20.F,200.F,0.F,200.F,20.F,0.F,40.F};
            native::demand(!fitted_word_covers_partial_reading(fitted({104,102,16,14},L"a"),tilted),"A word in a tilted box's empty corner yielded.");
            native::demand(!fitted_word_covers_partial_reading(fitted({102,104,40,12},L"rea"),whole),"A much shorter reading yielded.");
            {
                // One clear partial yields; two disjoint partials (a merged reading)
                // or an unrelated blocker on the whole keep ordinary arbitration.
                const auto part=fitted({102,100,40,24},L"rea"),tail=fitted({170,100,48,24},L"able"),blocker=fitted({150,90,30,40},L"zz");
                const std::array<const SourceWord*,2> clear_set{&whole,&part};
                native::demand(fitted_partial_reading(part,clear_set),"A clear partial did not yield.");
                const std::array<const SourceWord*,3> merged{&whole,&part,&tail};
                native::demand(!fitted_partial_reading(part,merged),"A partial yielded to a merged reading.");
                const std::array<const SourceWord*,3> blocked{&whole,&part,&blocker};
                native::demand(!fitted_partial_reading(part,blocked),"A partial yielded to a blocked whole word.");
            }
        }
        const std::wstring title = L"MEWGENICS";
        native::Bitmap reference({0, 0, 1000, 150});
        std::fill_n(reference.pixels, 1000 * 150, 0x00ffffffU);
        const auto previous = SelectObject(reference.dc, font);
        SetTextColor(reference.dc, RGB(0, 0, 0));
        SetBkMode(reference.dc, TRANSPARENT);
        native::demand(TextOutW(reference.dc, 5, 5, title.data(), static_cast<int>(title.size())) != FALSE,
                       "Generated natural title failed.");
        SelectObject(reference.dc, previous);
        GdiFlush();
        // Independent natural ink: no transformed GetPath bounds as oracle.
        for (int i = 0; i < 1000 * 150; ++i)
            reference.pixels[i] = (reference.pixels[i] & 0xffffffU) < 0x808080U ? 0xff000000U : 0;
        const auto natural = ink_bounds(reference);
        native::demand(natural.width > 0 && natural.height > 0, "Natural title has no generated ink.");
        SourceLine line{{0, 0, 1024, 600}, {{{40, 40, 420, 180}, title, 0xffffff, 0, true}}};
        line.validate();
        native::Surface rendered(line, native::Appearance::source_colors, true);
        rendered.rasterize(font);
        const auto actual = ink_bounds(rendered.bitmap);
        const auto fitted_height = 420.0 * natural.height / natural.width;
        std::printf("{\"event\":\"native_title_aspect\",\"natural_width\":%d,\"natural_height\":%d,"
                    "\"box_width\":420,\"box_height\":180,\"ink_width\":%d,\"ink_height\":%d,"
                    "\"windows_created\":false,\"generated_only\":true}\n",
                    natural.width, natural.height, actual.width, actual.height);
        native::demand(actual.height > 0 && actual.height <= fitted_height * 1.1 + 3,
                       "A tall source box stretched the generated title vertically.");
        line.words[0].has_quad = true;
        line.words[0].quad = {0,0,420,0,420,180,0,180};
        native::Surface projected_title(line, native::Appearance::source_colors, true);
        projected_title.rasterize(font);
        const auto projected_ink = ink_bounds(projected_title.bitmap);
        native::demand(projected_ink.height > 0 && projected_ink.height <= fitted_height * 1.1 + 3,
                       "Projective fitting stretched a title before mapping it.");
        projected_pixels(font, {16,0,200,36,184,88,0,52}, 200, 88, true);
        projected_pixels(font, {.25F,.125F,199.75F,14,157,89.75F,30,70}, 200, 90, false);
        // Drawing is bounded by allocation area, not the recognizer's old
        // strip-height limit. Large, complete title frames remain renderable.
        projected_pixels(font, {16,0,1200,80,1184,420,0,340}, 1200, 420, false);
        projected_pixels(font, {.25F,.125F,1199.75F,14,1157,799.75F,30,770}, 1200, 800, false);
        native::demand(!source_projection({0,0,2048,0,2048,513,0,513},2048,513),
                       "A large projection bypassed the canonical one-megapixel cap.");
        native::demand(!source_projection({0,0,1,0,1,8194,0,8194},1,8194),
                       "An excessive canonical dimension was accepted.");
        const std::array<float,8> fractional{.25F,.125F,159.75F,3.125F,156.75F,39.75F,0,35.5F};
        const auto projection = source_projection(fractional,160,40);
        native::demand(projection.has_value(), "Fractional source projection was refused.");
        const std::array<ProjectionPoint,4> units{{{0,0},{1,0},{1,1},{0,1}}};
        for (unsigned i = 0; i < units.size(); ++i)
        {
            const auto source = SourceProjection::map(projection->forward,units[i].x,units[i].y);
            native::demand(source && std::abs(source->x-fractional[2*i]) < 1e-5 &&
                               std::abs(source->y-fractional[2*i+1]) < 1e-5,
                           "Projection missed an independently supplied source corner.");
            const auto back = SourceProjection::map(projection->inverse,source->x,source->y);
            native::demand(back && std::abs(back->x-units[i].x) < 1e-6 && std::abs(back->y-units[i].y) < 1e-6,
                           "Projection inverse did not recover a source corner.");
        }
        auto invalid = fractional;
        invalid[2] = std::numeric_limits<float>::quiet_NaN();
        native::demand(!source_projection(invalid,160,40), "Nonfinite drawing geometry was accepted.");
        invalid = {0,0,160,40,160,0,0,40};
        native::demand(!source_projection(invalid,160,40), "Folded drawing geometry was accepted.");
        invalid = {0,0,0,40,160,40,160,0};
        native::demand(!source_projection(invalid,160,40), "Reversed drawing geometry was accepted.");
        SourceLine tiny{{0,0,20,20}, {{{1,1,1,4},L"I",0xffffff,0,true}}};
        tiny.words[0].has_quad = true;
        tiny.words[0].quad = {0,0,1,0,1,4,0,4};
        tiny.validate();
        native::Surface tiny_glyph(tiny,native::Appearance::source_colors,true);
        tiny_glyph.rasterize(font);
        native::demand(tiny_glyph.ink > 0, "A tiny projected token discarded its snapshot.");
        LARGE_INTEGER began{}, ended{}, frequency{};
        QueryPerformanceFrequency(&frequency);QueryPerformanceCounter(&began);
        std::uint64_t bytes{};
        for (int index = 0; index < 512; ++index)
        {
            SourceLine sample{{0,0,800,8000}, {{{20,10+index*14,120,12},L"Generated",0xffffff,0,true}}};
            sample.words[0].has_quad = true;
            sample.words[0].quad = {0,0,120,2,120,12,0,10};
            native::Surface generated(sample,native::Appearance::source_colors,true);
            generated.rasterize(font);
            native::demand(generated.ink > 0, "Generated 512-line drawing lost a line.");
            bytes += std::uint64_t(generated.bitmap.width)*generated.bitmap.height*4;
        }
        QueryPerformanceCounter(&ended);
        std::printf("{\"event\":\"native_projected_raster_cost\",\"lines\":512,\"generated_surface_bytes\":%llu,"
                    "\"raster_us\":%lld,\"windows_created\":false,\"capture_used\":false}\n",
                    static_cast<unsigned long long>(bytes),
                    (ended.QuadPart-began.QuadPart)*1000000/frequency.QuadPart);
        DeleteObject(font);
        std::printf("{\"event\":\"native_warp_visual\",\"passed\":true,\"windows_created\":false,"
                    "\"generated_only\":true}\n");
        return 0;
    }
    catch (...)
    {
        native::report_failure();
        if (font)
            DeleteObject(font);
        return 1;
    }
}
