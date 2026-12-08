#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace okuread::prototype {
namespace proposal_geometry {
inline constexpr int grid=32, dilation=1, halo=64, atlas=960, padding=16;
inline constexpr unsigned cutoff=600, permille=1000;
inline constexpr int padded(int extent) { return ((2*extent+padding+grid-1)/grid)*grid; }
inline constexpr int padded1(int extent) { return ((extent+padding+grid-1)/grid)*grid; }
}
struct ProposalBoundRect { int x,y,width,height; };
// Detector scale routing for one proposer group (council round 4). `lowest`
// is the minimum unclipped level-0 Tiny component height (source px) over the
// group's cells, route_no_evidence when there is none; `sources` bit 1 marks
// level-0 cells, bit 2 level-1 (half-resolution) cells.
enum class ScaleRoute : unsigned char { scale2, slot1, tiles1 };
// `mixed` admits groups that also hold half-resolution cells: on the measured
// cascade pages almost every group does, because level 1 sees the same text.
// Mixed component heights are handled by the group minimum, not by this bit.
// `floor`: proposer components shorter than this many source px are not
// height evidence (isolated specks); 0 keeps every component.
// Frozen on TUNE (council round 4): floor 3 is one below the first floor (5)
// that changes which TUNE labels fall in routable groups; height 12 is the
// smallest threshold placing no <=10 px TUNE label in a routable group (10),
// plus a 2 px margin. Halo matches the scale-2 slot halo in source pixels.
struct ScaleRouteRule { int height{12},halo{64};bool tiles{},tall_tiles{true},mixed{true};int floor{3}; };
inline constexpr int route_no_evidence=0x7f7f7f7f;
inline ScaleRoute route_scale_group(ProposalBoundRect core,int lowest,unsigned sources,bool tall,const ScaleRouteRule& rule,int width,int height,ProposalBoundRect& source) {
    using namespace proposal_geometry;
    source={};
    if(width<=0 || height<=0 || core.width<=0 || core.height<=0 || rule.height<1 || rule.halo<0)return ScaleRoute::scale2;
    // Half-only (no level-0 evidence), mixed-level, small or unknown height: scale 2.
    if(!(sources&1) || lowest==route_no_evidence || lowest<rule.height || (sources==3 && !rule.mixed))return ScaleRoute::scale2;
    const int l=std::max(0,core.x-rule.halo),t=std::max(0,core.y-rule.halo);
    const int r=std::min(width,core.x+core.width+rule.halo),b=std::min(height,core.y+core.height+rule.halo);
    source={l,t,r-l,b-t};
    if(!rule.tiles && !(tall && rule.tall_tiles) && padded1(r-l)<=atlas && padded1(b-t)<=atlas)return ScaleRoute::slot1;
    return ScaleRoute::tiles1;
}
// Atlas-local detector coordinate <-> source pixel for a slot sampled at
// `scale` (AtlasSlot samples source origin + (x+.5)/scale - .5).
inline constexpr float atlas_to_source(float atlas_coordinate,int atlas_origin,int source_origin,int scale) {
    return (atlas_coordinate-atlas_origin)/scale+source_origin;
}
inline constexpr float source_to_atlas(float source_coordinate,int atlas_origin,int source_origin,int scale) {
    return (source_coordinate-source_origin)*scale+atlas_origin;
}
struct ProposalBoundTile { ProposalBoundRect scaled; int padded_w,padded_h; };
// A lower bound only: adding proposals can merge/expand these components,
// but cannot shrink an oversized component or unselect a tile it covers.
// Scale routing never changes this decision: it applies only to pages the
// scale-2 plan already admits to the cascade.
inline bool proposal_requires_baseline(std::span<const ProposalBoundRect> rects,
    std::span<const ProposalBoundTile> tiles,int width,int height) {
    if(width<=0 || height<=0 || width>30720 || height>30720 || tiles.empty())return false;
    using namespace proposal_geometry;
    const int columns=(width+grid-1)/grid,rows=(height+grid-1)/grid;
    std::vector<unsigned char> occupied(size_t(columns)*rows),selected(tiles.size());
    for(const auto b:rects)if(b.width>0 && b.height>0)
        for(int y=std::max(0,b.y/grid-dilation);y<std::min(rows,(b.y+b.height+grid-1)/grid+dilation);++y)
            for(int x=std::max(0,b.x/grid-dilation);x<std::min(columns,(b.x+b.width+grid-1)/grid+dilation);++x)occupied[size_t(y)*columns+x]=1;
    std::vector<int> queue;
    for(int i=0;i<columns*rows;++i)if(occupied[i]) {
        queue.clear();queue.push_back(i);occupied[i]=0;int l=i%columns,r=l,t=i/columns,b=t;
        for(size_t k=0;k<queue.size();++k) {
            const int x=queue[k]%columns,y=queue[k]/columns;
            l=std::min(l,x);r=std::max(r,x);t=std::min(t,y);b=std::max(b,y);
            for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                const int xx=x+dx,yy=y+dy;
                if(xx>=0 && xx<columns && yy>=0 && yy<rows && occupied[size_t(yy)*columns+xx]) {
                    occupied[size_t(yy)*columns+xx]=0;queue.push_back(yy*columns+xx);
                }
            }
        }
        l*=grid;t*=grid;r=std::min(width,(r+1)*grid);b=std::min(height,(b+1)*grid);

        if(padded(std::min(width,r+halo)-std::max(0,l-halo))<=atlas &&
           padded(std::min(height,b+halo)-std::max(0,t-halo))<=atlas)continue;
        for(size_t j=0;j<tiles.size();++j) {
            const auto a=tiles[j].scaled;
            if(a.width<=0 || a.height<=0 || tiles[j].padded_w<=0 || tiles[j].padded_h<=0)continue;
            if(2*l<a.x+a.width && 2*r>a.x && 2*t<a.y+a.height && 2*b>a.y)selected[j]=1;
        }
    }
    std::uint64_t total{},required{};
    for(size_t i=0;i<tiles.size();++i) {
        if(tiles[i].padded_w<=0 || tiles[i].padded_h<=0 || tiles[i].scaled.width<=0 || tiles[i].scaled.height<=0)continue;
        const auto area=std::uint64_t(tiles[i].padded_w)*tiles[i].padded_h;
        total+=area;if(selected[i])required+=area;
    }
    return total && required*permille>total*cutoff;
}
}
