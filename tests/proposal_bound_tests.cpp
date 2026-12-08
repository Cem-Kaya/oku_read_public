#include "proposal_bound.hpp"
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace okuread::prototype;
int main() {
    unsigned checks{};
    const auto check=[&](bool ok){++checks;if(!ok)throw std::runtime_error("proposal bound contract");};
    for(const auto [width,height]:{std::pair{2000,674},std::pair{674,2000},std::pair{5120,1440},std::pair{3440,2560},std::pair{320,320}}) {
        std::vector<ProposalBoundTile> tiles;
        for(int y=0;y<height;y+=400)for(int x=0;x<width;x+=400)
            tiles.push_back({{2*x,2*y,2*std::min(480,width-x),2*std::min(480,height-y)},960,960});
        check(!proposal_requires_baseline({},tiles,width,height));
        std::vector<ProposalBoundRect> all{{0,0,width,height}};
        check(proposal_requires_baseline(all,tiles,width,height)==(width>472 || height>472));
        std::vector<ProposalBoundRect> small{{width/2,height/2,1,1}};
        check(!proposal_requires_baseline(small,tiles,width,height));
        // Once proven, adding cells (including bridges) must never undo it.
        std::mt19937 random(17);std::vector<ProposalBoundRect> rects;bool proven=false;
        for(int i=0;i<180;++i) {
            const int x=int(random()%unsigned(width)),y=int(random()%unsigned(height));
            rects.push_back({x,y,std::min(160,width-x),std::min(160,height-y)});
            const bool now=proposal_requires_baseline(rects,tiles,width,height);
            check(!proven || now);proven=now;
        }
    }
    // Strict >60%, not >=60%: a horizontal component selects three of five tiles.
    std::vector<ProposalBoundTile> tiles;
    for(int x=0;x<5;++x)tiles.push_back({{x*800,0,800,400},960,960});
    check(!proposal_requires_baseline(std::vector<ProposalBoundRect>{{0,0,1100,100}},tiles,2000,200));
    check(proposal_requires_baseline(std::vector<ProposalBoundRect>{{0,0,1500,100}},tiles,2000,200));
    check(!proposal_requires_baseline({},tiles,0,200));
    check(!proposal_requires_baseline({},tiles,200,-1));
    check(!proposal_requires_baseline({},tiles,30721,200));
    check(!proposal_requires_baseline({}, {},200,200));
    check(!proposal_requires_baseline(std::vector<ProposalBoundRect>{{0,0,0,100},{0,0,100,-1}},tiles,2000,200));
    auto invalid_tiles=tiles;
    for(auto& tile:invalid_tiles)tile.padded_w=0;
    check(!proposal_requires_baseline(std::vector<ProposalBoundRect>{{0,0,2000,200}},invalid_tiles,2000,200));
    // Detector scale routing: strict height boundary, evidence/level rules,
    // slot geometry on portrait, ultrawide and small screens, coordinates.
    {
        const ScaleRouteRule rule{};ProposalBoundRect source{};
        const ProposalBoundRect core{320,192,256,64};
        check(route_scale_group(core,rule.height,1,false,rule,1920,1080,source)==ScaleRoute::slot1);
        check(source.x==256 && source.y==128 && source.width==384 && source.height==192);
        check(route_scale_group(core,rule.height-1,1,false,rule,1920,1080,source)==ScaleRoute::scale2 && source.width==0);
        check(route_scale_group(core,route_no_evidence,1,false,rule,1920,1080,source)==ScaleRoute::scale2);
        check(route_scale_group(core,80,2,false,rule,1920,1080,source)==ScaleRoute::scale2);      // half-only: no level-0 heights
        check(route_scale_group(core,80,3,false,rule,1920,1080,source)==ScaleRoute::slot1);       // level 0 + level 1 cells
        auto strict=rule;strict.mixed=false;
        check(route_scale_group(core,80,3,false,strict,1920,1080,source)==ScaleRoute::scale2);
        check(route_scale_group(core,80,1,true,rule,1920,1080,source)==ScaleRoute::tiles1);       // tall components keep a whole tile
        auto slots=rule;slots.tall_tiles=false;
        check(route_scale_group(core,80,1,true,slots,1920,1080,source)==ScaleRoute::slot1);
        auto tiled=rule;tiled.tiles=true;
        check(route_scale_group(core,80,1,false,tiled,1920,1080,source)==ScaleRoute::tiles1);
        check(route_scale_group(core,80,1,false,rule,0,1080,source)==ScaleRoute::scale2);
        check(route_scale_group({0,0,0,32},80,1,false,rule,1920,1080,source)==ScaleRoute::scale2);
        // A slot needs core+halo <= 944 px (960 with 16 padding) in both axes; larger goes to scale-1 tiles.
        check(route_scale_group({64,64,816,32},80,1,false,rule,4000,1000,source)==ScaleRoute::slot1 && proposal_geometry::padded1(source.width)==960);
        check(route_scale_group({64,64,848,32},80,1,false,rule,4000,1000,source)==ScaleRoute::tiles1);
        std::mt19937 random(23);
        for(const auto [width,height]:{std::pair{1080,1920},std::pair{7680,1440},std::pair{5120,1440},std::pair{320,200},std::pair{33,17}})
            for(int i=0;i<400;++i){
                const int x=int(random()%unsigned(width)),y=int(random()%unsigned(height));
                const ProposalBoundRect b{x,y,1+int(random()%unsigned(std::min(1200,width-x))),1+int(random()%unsigned(std::min(1200,height-y)))};
                const int lowest=int(random()%64);const auto path=route_scale_group(b,lowest,1,false,rule,width,height,source);
                check((path==ScaleRoute::scale2)==(lowest<rule.height));
                if(path==ScaleRoute::scale2)continue;
                // The source holds the core, stays on screen and keeps the halo where the screen allows.
                check(source.x>=0 && source.y>=0 && source.x+source.width<=width && source.y+source.height<=height);
                check(source.x<=b.x && source.y<=b.y && source.x+source.width>=std::min(width,b.x+b.width) && source.y+source.height>=std::min(height,b.y+b.height));
                check(source.x==std::max(0,b.x-rule.halo) && source.x+source.width==std::min(width,b.x+b.width+rule.halo));
                check((path==ScaleRoute::slot1)==(proposal_geometry::padded1(source.width)<=proposal_geometry::atlas && proposal_geometry::padded1(source.height)<=proposal_geometry::atlas));
                // Round trip through a slot at either scale, as AtlasSlot samples it.
                for(int s:{1,2}){const int ax=int(random()%960),ay=int(random()%960);
                    const float px=float(source.x)+float(random()%1000)/1000.F*float(source.width),py=float(source.y)+float(random()%1000)/1000.F*float(source.height);
                    const float back_x=atlas_to_source(source_to_atlas(px,ax,source.x,s),ax,source.x,s),back_y=atlas_to_source(source_to_atlas(py,ay,source.y,s),ay,source.y,s);
                    check(std::abs(back_x-px)<1e-3F && std::abs(back_y-py)<1e-3F);
                    check(atlas_to_source(float(ax)+.5F,ax,source.x,s)==float(source.x)+.5F/float(s));}
            }
    }
    std::cout<<checks<<" proposal bound checks passed\n";
}
