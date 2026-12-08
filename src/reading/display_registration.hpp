#pragma once
#include "source_line.hpp"
#include <array>
#include <cmath>
#include <span>
#include <vector>

namespace okuread::reading_fixture::native {

inline constexpr unsigned matched_outline_seed = 140;

// Both cover transports attach the mask to the measured source word. The
// padded transport exposes its absolute rectangle; the original transport
// uses the drawing box itself. Sample both in the word's local coordinates.
template<class Word>
inline std::optional<SourceBox> letter_mask_window(const Word& word)
{
    if (!word.ink_cover || word.displaced) return {};
    auto rect = word.box;
    if constexpr (requires { cover_rectangle(word); })
        rect = cover_rectangle(word);
    else if (rect.width != word.ink_cover->width || rect.height != word.ink_cover->height)
        return {};
    if (word.box.x < rect.x || word.box.y < rect.y ||
        word.box.right() > rect.right() || word.box.bottom() > rect.bottom()) return {};
    return SourceBox{word.box.x-rect.x, word.box.y-rect.y, word.box.width, word.box.height};
}

struct HorizontalInk { int left{}, right{}; };

// A cover includes a fringe on both sides of a stroke. Count rows that
// support the column from both sides, including the padding outside the box.
// Scattered pixels on textured paper do not establish a word boundary.
inline int supported_column(const InkCover& mask, SourceBox window, int x, int inset)
{
    const int column = window.x + x;
    if (column < inset || column + inset >= mask.width) return 0;
    int count = 0;
    for (int y = window.y; y < window.bottom(); ++y)
        count += mask.masked(column, y) && mask.masked(column-inset, y) && mask.masked(column+inset, y);
    return count;
}

// At small sizes the contrast curve can make a fringe as dark as a stem.
// Keep the fringe translucent in the columns measured as source paper
// before the cover grew. This preserves the original antialiasing footprint.
inline void retain_small_word_bearings(const SourceWord& word, std::span<unsigned char> alpha, int stride)
{
    if (!word.flat_paper || word.has_outline || !word.has_quad || word.displaced || word.box.height>24 ||
        !word.ink_cover || !word.ink_cover->paper_insets) return;
    const int left=word.ink_cover->paper_insets&15, right=word.ink_cover->paper_insets>>4;
    for (int y=0;y<word.box.height;++y) {
        auto* row=alpha.data()+y*stride;
        for (int x=0;x<left;++x) row[x]=std::min<unsigned char>(row[x],40);
        for (int x=word.box.width-right;x<word.box.width;++x) row[x]=std::min<unsigned char>(row[x],40);
    }
}

inline std::vector<HorizontalInk> caption_word_spans(const SourceWord& word)
{
    const int width = word.box.width, height = word.box.height;
    if (word.flat_paper || !(word.has_outline || word.is_approximate()) || height < 24 || height > 120 ||
        width > 1024 || width * height > 65536 || word.text.size() < 2 || word.text.size() > 48 ||
        !word.ink_cover || word.ink_cover->kind != InkCover::grown) return {};
    const auto window = letter_mask_window(word);
    if (!window) return {};

    // Outlined type on almost uniform paper can have a loose outer mask even
    // when its original word fit is accurate. Use caption fitting only where
    // the measured background grid shows a visible change across the word.
    const auto& grid = word.ink_cover->grid;
    if (!word.ink_cover->cell || grid.empty()) return {};
    // Trim the outer deciles. An isolated contrasting sample in a letter
    // counter or near a border is not a change of the underlying paper.
    std::array<std::array<std::uint16_t,256>,3> levels{};
    for (std::size_t k=0; k<grid.size(); k+=3)
        for (int ch=0; ch<3; ++ch) ++levels[ch][grid[k+ch]];
    const auto tail=(grid.size()/3-1)/10;
    bool varying_paper = false;
    for (const auto& channel : levels) {
        int low=0, high=255;
        std::size_t below=0, above=0;
        while (below+channel[low]<=tail) below+=channel[low++];
        while (above+channel[high]<=tail) above+=channel[high--];
        if (high-low>=48) { varying_paper=true; break; }
    }
    if (!varying_paper) return {};

    std::vector<HorizontalInk> spans;
    const int space = std::max(5, (height + 3) / 5);
    const int left=word.ink_cover->paper_insets&15, right=width-(word.ink_cover->paper_insets>>4);
    for (int x = left; x < right; ++x) {
        if (supported_column(*word.ink_cover, *window, x, 2) < std::max(2, height/12)) continue;
        if (spans.empty() || x - spans.back().right >= std::max(4,2*space/3)) spans.push_back({x,x+1});
        else spans.back().right = x+1;
    }
    if (spans.empty()) return {};
    // A neighbouring stroke can just enter a loose fit at either end. A
    // slender terminal letter or punctuation might be this word's own ink.
    const auto wide_letter = [](wchar_t c) { return std::wstring_view(L"abdeghmnopqrsuvwxyzABDEGHMNOPQRSUVWXYZ").find(c) != std::wstring_view::npos; };
    const auto sliver = [height](HorizontalInk s){ return s.right-s.left <= std::max(2,height/12); };
    if (spans.size()>1 && sliver(spans.front()) && wide_letter(word.text.front())) spans.erase(spans.begin());
    if (spans.size()>1 && sliver(spans.back()) && wide_letter(word.text.back())) spans.pop_back();
    std::size_t count=1;
    for (std::size_t i=1;i<spans.size();++i) {
        if (spans[i].left-spans[count-1].right<space) spans[count-1].right=spans[i].right;
        else spans[count++]=spans[i];
    }
    spans.resize(count);
    if (count==1 && left<3 && width-right<3 && spans.front().left<space && width-spans.back().right<space) return {};
    if (spans.size()>8 || spans.front().left > height/2 || width-spans.back().right > height/2) return {};
    return spans;
}

// The grown ink includes the source rim and a fringe. Its interior is a
// better registration target for the generated glyph than its outer edge.
// Shift separated pieces of the *drawn* run, preserving their pixels, order
// and at least one clear column between pieces. No mask pixels are painted.
inline void register_caption_letters(const SourceWord& word, std::span<unsigned char> alpha,
                                     std::span<const unsigned char> paper, int stride)
{
    const auto& mask = word.ink_cover;
    const int width = word.box.width, height = word.box.height;
    if (!word.has_outline || word.flat_paper || word.displaced || !mask || mask->kind != InkCover::grown ||
        height < 25 || height > 120 ||
        width * height > 65536 || word.text.size() < 2 || word.text.size() > 48)
        return;
    const auto window = letter_mask_window(word);
    if (!window) return;

    constexpr int radius = 8, choices = 2 * radius + 1;
    struct Run {
        int left{}, right{}, top{}, bottom{}, dx{}, dy{};
        std::array<int,choices> parent{};
    };
    std::vector<Run> runs;
    std::vector<signed char> target(width * height);
    const int inset = height >= 40 ? 3 : 2;
    int highest = height, lowest = 0;
    for (int x = 0; x < width; ++x) {
        int top = height, bottom = 0;
        for (int y = 0; y < height; ++y) {
            if (alpha[y*stride+x]) {
                top = std::min(top,y);
                bottom = y+1;
            }
            const auto inside = [&](int xx, int yy) {
                return mask->masked(window->x+std::clamp(xx,0,width-1),window->y+std::clamp(yy,0,height-1));
            };
            target[y*width+x] = inside(x,y) ? static_cast<signed char>(
                inside(x-inset,y) + inside(x+inset,y) + inside(x,y-inset) + inside(x,y+inset) - 2) : -5;
        }
        if (!bottom) continue;
        highest = std::min(highest,top);
        lowest = std::max(lowest,bottom);
        if (runs.empty() || runs.back().right < x) runs.push_back({x,x+1,top,bottom});
        else {
            auto& run = runs.back();
            run.right = x+1;
            run.top = std::min(run.top,top);
            run.bottom = std::max(run.bottom,bottom);
        }
    }
    if (runs.empty() || runs.size() > 2*word.text.size()) return;

    // Correlate solid generated ink with the interior of the measured ink.
    // A two-pixel sampling grid bounds the search cost. Moving a full pixel
    // must improve the agreement, even when the mask has leaked into a photo.
    const auto agreement = [&](const Run& r, int dx, int dy) {
        int total = 0, samples = 0;
        for (int y = r.top; y < r.bottom; y += 2)
            for (int x = r.left; x < r.right; x += 2)
                if (alpha[y*stride+x] >= 128) {
                    total += target[(y+dy)*width+x+dx];
                    ++samples;
                }
        return 12*total - (std::abs(dx)+std::abs(dy))*std::max(samples,1);
    };
    const int reach = std::min(radius,height/5);
    constexpr int impossible = -100000000;
    std::array<int,choices> previous{};
    for (std::size_t i = 0; i < runs.size(); ++i) {
        auto& r = runs[i];
        std::array<int,choices> scores;
        scores.fill(impossible);
        // The outside bearings belong to the fitted word. Place its interior
        // letters without moving either end of the already drawn word.
        const int horizontal = (i && i+1<runs.size()) ? reach : 0;
        const int separation=i ? r.left-runs[i-1].right : 0;
        int space_left=0, space_right=0;
        if (separation>=std::max(5,height/5)) {
            const int middle=r.left-(separation+1)/2;
            const auto clear=[&](int x) {
                int support=0;
                for (int y=0;y<height;++y) support+=target[y*width+x]>0;
                return support<std::max(2,height/10);
            };
            if (clear(middle)) {
                space_left=middle; space_right=middle+1;
                while (space_left>runs[i-1].right && clear(space_left-1)) --space_left;
                while (space_right<r.left && clear(space_right)) ++space_right;
            }
        }
        for (int dx = std::max(-horizontal,-r.left); dx <= std::min(horizontal,width-r.right); ++dx) {
            int best = i ? impossible : 0;
            if (i) {
                for (int prev = -reach; prev <= reach; ++prev) {
                    // Keep the spacing of a shaped run. Registration may
                    // refine the bearings, but may not open a word-sized
                    // hole between two neighbouring pieces of one glyph run.
                    if (runs[i-1].right + prev >= r.left + dx || dx-prev > std::max(2,height/12) ||
                        (space_right && (runs[i-1].right+prev>space_left || r.left+dx<space_right))) continue;
                    if (previous[radius+prev] > best) {
                        best = previous[radius+prev];
                        r.parent[radius+dx] = prev;
                    }
                }
            }
            if (best != impossible) scores[radius+dx] = best + agreement(r,dx,0);
        }
        previous = scores;
    }
    int dx = static_cast<int>(std::max_element(previous.begin(),previous.end())-previous.begin())-radius;
    bool changed = false;
    for (std::size_t i = runs.size(); i-- > 0;) {
        auto& r = runs[i];
        r.dx = dx;
        dx = r.parent[radius+dx];
        int best = agreement(r,r.dx,0);
        const int vertical = (r.top>highest && r.bottom<lowest) ? reach/2 : 0;
        for (int dy = std::max(-vertical,highest-r.top); dy <= std::min(vertical,lowest-r.bottom); ++dy) {
            const int score = agreement(r,r.dx,dy);
            if (score > best) { best = score; r.dy = dy; }
        }
        changed |= r.dx != 0 || r.dy != 0;
    }
    if (!changed) return;

    std::vector<unsigned char> moved(width * height);
    for (const auto& r : runs)
        for (int y = r.top; y < r.bottom; ++y)
            for (int x = r.left; x < r.right; ++x) {
                const auto value = alpha[y*stride+x];
                if (value && !paper[(y+r.dy)*stride+x+r.dx]) return;
                moved[(y+r.dy)*width+x+r.dx] = value;
            }
    // A fitted quad can clip a faint edge or its one-pixel outline. Preserve
    // the visible word envelope even there, at the same low-alpha threshold
    // used to find occupied columns of a projected glyph.
    const auto visible_bounds = [&](std::span<const unsigned char> raster, int pitch) {
        std::array<int,4> bounds{width,height,0,0};
        for (int y=0; y<height; ++y) for (int x=0; x<width; ++x) {
            if (!paper[y*stride+x]) continue;
            const auto at = y*pitch+x;
            if (raster[at]<16 && !(x>0 && raster[at-1]>=matched_outline_seed) &&
                !(x+1<width && raster[at+1]>=matched_outline_seed) &&
                !(y>0 && raster[at-pitch]>=matched_outline_seed) &&
                !(y+1<height && raster[at+pitch]>=matched_outline_seed)) continue;
            bounds[0]=std::min(bounds[0],x); bounds[1]=std::min(bounds[1],y);
            bounds[2]=std::max(bounds[2],x+1); bounds[3]=std::max(bounds[3],y+1);
        }
        return bounds;
    };
    if (visible_bounds(alpha,stride)!=visible_bounds(moved,width)) return;
    for (int y = 0; y < height; ++y)
        std::copy_n(moved.data()+y*width,width,alpha.data()+y*stride);
}
}
