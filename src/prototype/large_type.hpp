#pragma once
#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>
#include <vector>
#include <span>
#include <tuple>
#include <okuread/prototype/gpu.hpp>
#include <okuread/display/geometry.hpp>

namespace okuread::prototype::large_type {
using Region=gpu::Region;

// A native grid covers the entire source. Isolated small labels on a
// dense screen get separate double-scale passes with context. Restrict
// each pass to its own label, even if two context windows overlap.
struct NativeGrid {
    static constexpr int max_labels=16;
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

// Avoid slicing through aligned text. This changes neither the source
// scale nor the minimum 48-pixel overlap of the native fallback tiles.
// Keep one tensor shape for the whole axis for TensorRT graph reuse.
inline std::vector<AxisTile> clear_axis(std::span<const Region> proposals,int n,bool x) {
    constexpr int margin=3;
    const auto original=tile_axis(n);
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
}
