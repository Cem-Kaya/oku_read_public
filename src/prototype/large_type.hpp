#pragma once
#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>
#include <vector>
#include <span>
#include <tuple>
#include <okuread/prototype/ocr_types.hpp>
#include <okuread/display/geometry.hpp>

namespace okuread::prototype::large_type {
using Region=gpu::Region;

// A native grid covers the entire source. Isolated small labels on a
// dense screen get separate double-scale passes with context. Restrict
// each pass to its own label, even if two context windows overlap.
struct NativeGrid {
    static constexpr int max_labels=16;
    // Large type also reads at two thirds of the source. See trial_grid.
    bool shrunk{};
    [[nodiscard]] int scale() const noexcept { return shrunk?2:1; }
    [[nodiscard]] int divisor() const noexcept { return shrunk?3:1; }
    std::array<Region,max_labels> labels{};
    int count{};
    [[nodiscard]] int context_width() const noexcept {return count==1?256:192;}
    [[nodiscard]] int context_height() const noexcept {return context_width()/2;}
    [[nodiscard]] Region patch(Size size,int index) const noexcept {
        if(index<0 || index>=count)return {};
        const auto& label=labels[index];
        const int w=std::min(context_width(),size.width),h=std::min(context_height(),size.height);
        return {std::clamp(label.x+(label.width-w)/2,0,size.width-w),
                std::clamp(label.y+(label.height-h)/2,0,size.height-h),w,h};
    }
    // Use the first matching region so that a proposal is owned by only
    // one pass. A few pixels of guard allow detector boxes to differ.
    [[nodiscard]] int owner(float x,float y) const noexcept {
        constexpr int guard=6;
        for(int i=0;i<count;++i) {
            const auto& r=labels[i];
            if(x>=r.x-guard && x<=r.x+r.width+guard && y>=r.y-guard && y<=r.y+r.height+guard)return i;
        }
        return -1;
    }
    using Detections=std::array<bool,max_labels>;
    [[nodiscard]] bool accepts(int index,float x,float y,const Detections& found) const noexcept {
        const int region=owner(x,y);
        if(index>=0)return index==region;
        // No usable detection in that patch. Keep the native reading.
        return region<0 || !found[region];
    }
};

// Tiny runs on the whole source before the Medium fallback is scheduled.
// These are connected probability regions, not recognized glyphs or an
// estimate of the OS text setting. Sparse pages and dense fields of
// small labels retain the normal double-scale lattice.
inline std::optional<NativeGrid> native_grid(std::span<const Region> components,Size size) {
    if(components.size()<24 || components.size()>8192 ||
       size.width<=0 || size.height<=0 || size.width>16384 || size.height>16384)return {};
    const auto rows=tile_axis(size.height);
    int total{},tall{},wide{},narrow{};
    for(auto r:components) {
        if(r.width<1 || r.height<1 || r.x<0 || r.y<0 || r.x>size.width-r.width || r.y>size.height-r.height)return {};
        if(r.height>64)return {};
        if(r.width<5 || r.height<2)continue;
        ++total;
        tall+=r.height>=9;
        wide+=r.width>=40;
        narrow+=r.width<=24;
    }
    if(total<24 || tall*5<total*4 || wide*5<total*3 || narrow*5>total)return {};
    const auto collect=[&](int limit)->std::optional<NativeGrid> {
        NativeGrid grid;
        int short_count{};
        for(auto r:components) {
            if(r.width<5 || r.height<2 || r.height>limit)continue;
            // Hairlines and isolated dots still count against the 1/12 limit.
            if(++short_count*12>total)return {};
            if(r.width>=8*r.height || r.width<=8)continue;
            // A short strip cut by an internal Tiny boundary is normally
            // also visible in full in the overlapping tile. Do not excuse
            // components at the outer edges of the monitor.
            bool clipped=false;
            for(auto row:rows) {
                const int end=row.origin+row.valid;
                if((row.origin>0 && std::abs(r.y-row.origin)<=4) ||
                   (end<size.height && std::abs(r.y+r.height-end)<=4))clipped=true;
            }
            if(clipped)continue;
            if(total<64 || grid.count==NativeGrid::max_labels)return {};
            grid.labels[grid.count++]=r;
        }
        // Atomic proposal emission and partial reuse can permute components.
        // Canonicalize the bounded detail set before selecting the owner
        // of an overlapping guard or submitting patches to the detector.
        std::sort(grid.labels.begin(),grid.labels.begin()+grid.count,[](Region a,Region b) {
            return std::tie(a.y,a.x,a.height,a.width)<std::tie(b.y,b.x,b.height,b.width);
        });
        return grid;
    };
    // A group of small labels may also contain slightly taller glyphs.
    // Apply the same limits to the expanded set, falling back as a unit.
    const auto grid=collect(7);
    return grid && grid->count>1?collect(9):grid;
}

// Most pages of ordinary interface text also read well at native scale, at
// a quarter of the detector's pixels. Try that first when there is enough
// Tiny evidence for NativeTrial to notice a page where it does not hold.
// Large type, as on a display scaled to 150 %, reads well at two thirds of
// that again. Icons can make tiny labels look tall, and a small screen has
// little to gain, so ask for clearly larger type there.
inline std::optional<NativeGrid> trial_grid(std::span<const Region> components,Size size,bool shrink=true) {
    constexpr int enough_text=24,large_screen=2560*1440;
    if(components.size()>8192 || size.width<=0 || size.height<=0 || size.width>16384 || size.height>16384)return {};
    const int tall=size.width*size.height>=large_screen?10:16;
    int text{},large{};
    for(const auto& r:components) {
        if(r.width<1 || r.height<1 || r.x<0 || r.y<0 || r.x>size.width-r.width || r.y>size.height-r.height)return {};
        if(r.width<5 || r.height<2)continue;
        ++text;
        large+=r.height>=tall;
    }
    if(text<enough_text)return {};
    auto grid=native_grid(components,size).value_or(NativeGrid{});
    grid.shrunk=shrink && large*5>=text*4;
    return grid;
}

// Very small labels, such as single digits in a dense grid, can vanish at
// native scale. Tiny has already found them. Compare its proposals with the
// Medium detections as each native tile finishes, and stop trusting the
// scale once too many have no detection of their own. The caller then reads
// the whole page at a larger scale, as if this one had never been tried.
class NativeTrial {
public:
    static constexpr int miss_percent=9;
    // A label this close to an inner tile edge is judged after the last
    // tile, when the neighbouring tile has read it too.
    static constexpr int margin=24;

    explicit NativeTrial(std::span<const Region> components) {
        labels_.reserve(components.size());
        // A digit such as 1 is only a few pixels wide.
        for(const auto& r:components)
            if(r.height<=tallest && (r.width>=5?r.height>=4:r.width>=2 && r.height>=6))labels_.push_back({r});
        std::sort(labels_.begin(),labels_.end(),[](const Label& a,const Label& b){return a.box.y<b.box.y;});
    }
    void detected(float left,float top,float right,float bottom) {
        auto label=std::lower_bound(labels_.begin(),labels_.end(),top-tallest,
            [](const Label& a,float y){return float(a.box.y)<y;});
        for(;label!=labels_.end() && float(label->box.y)<bottom;++label) {
            const auto& r=label->box;
            const float w=std::min(right,float(r.x+r.width))-std::max(left,float(r.x));
            const float h=std::min(bottom,float(r.y+r.height))-std::max(top,float(r.y));
            // One detection has to account for the label. Fragments of
            // several neighbours are no evidence that it was read.
            if(w>0 && h>0 && w*h>=.4F*float(r.width)*float(r.height))label->found=true;
        }
    }
    [[nodiscard]] bool holds_after(Region tile,Size size) {
        const int left=tile.x>0?tile.x+margin:0,top=tile.y>0?tile.y+margin:0;
        const int right=tile.x+tile.width<size.width?tile.x+tile.width-margin:size.width;
        const int bottom=tile.y+tile.height<size.height?tile.y+tile.height-margin:size.height;
        return judge([&](const Region& r) {
            return r.x>=left && r.y>=top && r.x+r.width<=right && r.y+r.height<=bottom;
        });
    }
    [[nodiscard]] bool holds() {return judge([](const Region&){return true;});}
    // Labels without a detection, joined along a row so that a line keeps
    // its own centre.
    [[nodiscard]] std::vector<Region> missing() const {
        std::vector<Region> out;
        for(const auto& label:labels_)if(!label.found)out.push_back(label.box);
        std::sort(out.begin(),out.end(),[](Region a,Region b){return std::tie(a.x,a.y,a.width,a.height)<std::tie(b.x,b.y,b.width,b.height);});
        for(size_t i=0;i<out.size();++i)for(size_t j=i+1;j<out.size();) {
            auto& a=out[i];const auto b=out[j];
            const int overlap=std::min(a.y+a.height,b.y+b.height)-std::max(a.y,b.y);
            const int gap=b.x-(a.x+a.width);
            if(2*overlap>=std::min(a.height,b.height) && gap<=std::max(a.height,b.height) &&
               std::max(a.height,b.height)<=2*std::min(a.height,b.height)) {
                const int top=std::min(a.y,b.y),bottom=std::max(a.y+a.height,b.y+b.height);
                a={a.x,top,std::max(a.x+a.width,b.x+b.width)-a.x,bottom-top};
                out.erase(out.begin()+j);j=i+1;
            } else ++j;
        }
        return out;
    }

private:
    static constexpr int tallest=64;
    struct Label { Region box;bool found{},judged{}; };
    template<class Inside>
    bool judge(Inside inside) {
        for(auto& label:labels_)if(!label.judged && inside(label.box)) {
            label.judged=true;
            ++judged_;
            missed_+=!label.found;
        }
        // Do not finish a pass that is well over the limit so far. Pages
        // that fail in the end almost always show it in the first tile.
        if(missed_>=8 && missed_*200>judged_*3*miss_percent)return false;
        return missed_*100<=int(labels_.size())*miss_percent;
    }
    std::vector<Label> labels_;
    int judged_{},missed_{};
};

// Avoid slicing through aligned text. This changes neither the source
// scale nor the minimum 48-pixel overlap of the native fallback tiles.
// Keep one tensor shape for the whole axis for TensorRT graph reuse.
inline std::vector<AxisTile> clear_axis(std::span<const Region> proposals,int n,bool x,int least=1) {
    constexpr int margin=3;
    const auto original=tile_axis(n,least);
    const int count=int(original.size());
    if(count<2 || n>16384 || proposals.empty() || proposals.size()>8192)return original;
    std::vector<int> blocked(n+1);
    for(const auto& box:proposals) {
        const int start=x?box.x:box.y, length=x?box.width:box.height;
        if(start<0 || length<=0 || start>n-length)return original;
        ++blocked[std::max(0,start-margin)];
        --blocked[std::min(n,start+length+margin+1)];
    }
    for(int i=1;i<n;++i)blocked[i]+=blocked[i-1];
    blocked[0]=blocked[n]=0;
    const int side=original[0].padded;
    if(std::none_of(original.begin(),original.end(),[&](AxisTile t){return blocked[t.origin] || blocked[t.origin+side];}))return original;
    // Greedily find the latest admissible origin at each step. A later
    // valid origin permits every next boundary that an earlier one would.
    const int widest=std::min(960,side+32);
    for(int width=side;width<=widest;width+=32) {
        if(blocked[width] || blocked[n-width])continue;
        std::vector<AxisTile> out{{0,width,width}};
        for(int i=1;i<count-1;++i) {
            const int first=n-width-(count-1-i)*(width-48);
            int pos=out.back().origin+width-48;
            if(first<=out.back().origin || pos>=n-width)break;
            while(pos>=first && (blocked[pos] || blocked[pos+width]))--pos;
            if(pos<first)break;
            out.push_back({pos,width,width});
        }
        if(int(out.size())!=count-1 || out.back().origin+width-48<n-width)continue;
        out.push_back({n-width,width,width});
        return out;
    }
    // Starting at a fixed edge, extend to the furthest clear end,
    // then pick the furthest clear start retaining 48 pixels of overlap.
    // The two upper bounds are monotone, so backing up at any step
    // cannot improve reach. Only the valid region shrinks. The profile
    // stays constant and Normalize paints the unused area white.
    for(int width=side;width<=widest;width+=32) {
        std::vector<AxisTile> out;
        int start=0;
        for(int i=0;i<count;++i) {
            int end=std::min(n,start+width);
            while(end>start && blocked[end])--end;
            if(end<=start+48)break;
            out.push_back({start,width,end-start});
            if(end==n)return out;
            int next=end-48;
            while(next>start && blocked[next])--next;
            if(next<=start)break;
            start=next;
        }
    }
    return original;
}

// Source boxes in the pixels of a detector grid, and a tile in source pixels.
inline std::vector<Region> detector_boxes(std::span<const Region> boxes,gpu::DetectorRegion grid) {
    std::vector<Region> out(boxes.begin(),boxes.end());
    if(grid.scale==grid.divisor)return out;
    for(auto& r:out) {
        const int x=r.x*grid.scale/grid.divisor,y=r.y*grid.scale/grid.divisor;
        r={x,y,grid.extent(r.x+r.width)-x,grid.extent(r.y+r.height)-y};
    }
    return out;
}
inline Region source_box(gpu::DetectorRegion tile) {
    const auto& r=tile.scaled;
    const auto at=[&](int v){return v*tile.divisor/tile.scale;};
    return {at(r.x),at(r.y),at(r.x+r.width)-at(r.x),at(r.y+r.height)-at(r.y)};
}

// Labels that a native pass missed, packed at double scale into detector
// tensors of the page's own tile shape. Each patch keeps real surrounding
// pixels, and owns only detections centred on its label.
struct Recheck { Region source,core,sheet; };
inline std::vector<std::vector<Recheck>> recheck_sheets(std::span<const Region> labels,Size size,int width,int height) {
    constexpr int context=20,reach=4,most=48;
    std::vector<Recheck> patches;
    for(const auto& r:labels) {
        const auto around=[&](int by) {
            const int l=std::max(0,r.x-by),t=std::max(0,r.y-by);
            return Region{l,t,std::min(size.width,r.x+r.width+by)-l,std::min(size.height,r.y+r.height+by)-t};
        };
        const auto source=around(context);
        const Region sheet{0,0,(2*source.width+31)/32*32,(2*source.height+31)/32*32};
        if(sheet.width<=width && sheet.height<=height)patches.push_back({source,around(reach),sheet});
    }
    std::stable_sort(patches.begin(),patches.end(),[](const Recheck& a,const Recheck& b){return a.sheet.height>b.sheet.height;});
    std::vector<std::vector<Recheck>> sheets;
    int x{},y{},shelf{};
    for(auto patch:patches) {
        if(!sheets.empty() && x+patch.sheet.width>width){x=0;y+=shelf;shelf=0;}
        if(sheets.empty() || y+patch.sheet.height>height || int(sheets.back().size())==most){sheets.emplace_back();x=y=shelf=0;}
        patch.sheet.x=x;patch.sheet.y=y;
        x+=patch.sheet.width;shelf=std::max(shelf,patch.sheet.height);
        sheets.back().push_back(patch);
    }
    return sheets;
}

struct NativeTiles { std::vector<AxisTile> columns,rows; };

// A detector pass reports at most 128 lines. A denser tile is read for
// nothing, then split and read again in another tensor shape. Tiny's own
// count shows that in advance: of 378 native tiles on generated pages, every
// one with 170 labels or more overflowed. Use smaller tiles there at once.
inline NativeTiles native_tiles(std::span<const Region> proposals,Size size) {
    constexpr int crowded=170,attempts=4;
    int columns=1,rows=1;
    for(int attempt=1;;++attempt) {
        NativeTiles tiles{clear_axis(proposals,size.width,true,columns),clear_axis(proposals,size.height,false,rows)};
        if(attempt==attempts)return tiles;
        std::ptrdiff_t busiest{};
        for(const auto& y:tiles.rows)for(const auto& x:tiles.columns)
            busiest=std::max(busiest,std::count_if(proposals.begin(),proposals.end(),[&](const Region& r) {
                const int cx=r.x+r.width/2,cy=r.y+r.height/2;
                return r.width>=5 && r.height>=4 && cx>=x.origin && cx<x.origin+x.valid && cy>=y.origin && cy<y.origin+y.valid;
            }));
        if(busiest<crowded)return tiles;
        // The same longer side that an overflowing tile is split along.
        if(tiles.columns.front().padded>=tiles.rows.front().padded)columns=int(tiles.columns.size())+1;
        else rows=int(tiles.rows.size())+1;
    }
}
}
