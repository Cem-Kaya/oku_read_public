// Detection stage: ROI/pyramid proposal, tiled/atlas detection, detector
// lookahead, and seam-window re-detection.
#include "pipeline_internal.hpp"
#include "large_type.hpp"

namespace okuread::prototype {

void Pipeline::Impl::run_detection_stage(AnalyzeContext& ctx, bool regional_reuse) {
    auto& p = ctx.p;
    const auto& authority = ctx.authority;
    auto& image = ctx.image;
    const auto scale = ctx.scale;
    const auto curved = ctx.curved;
    const auto& cancel = ctx.cancel;
    const auto& progress = ctx.progress;
    const auto& detect = ctx.detect;
    auto* timing = ctx.timing;
    const auto started = ctx.started;
    auto& gpu_timing = ctx.gpu_timing;
    auto& result = ctx.result;
    auto& candidates = ctx.candidates;
    auto& flat_fallbacks = ctx.flat_fallbacks;
    auto& fallback_index = ctx.fallback_index;
    auto& unsupported = ctx.unsupported;
    auto& cut_unsupported = ctx.cut_unsupported;
    auto& retry_sources = ctx.retry_sources;
    auto& seam_choices = ctx.seam_choices;
    auto& ahead = ctx.ahead;
    const bool diagnostic_trace = ctx.opts.diagnostic_trace;
    const bool seam_windows_enabled = ctx.opts.seam_windows_enabled;
    const bool pack_seam_windows = ctx.opts.pack_seam_windows;
    const bool probability_evidence = ctx.opts.probability_evidence;
    const auto cancelled = [&]() { return ctx.cancelled(); };

    struct Slot { gpu::Region source,core,atlas;int scale{2}; };
    // routed: an original scale-1 lattice tile run for scale-routed groups.
    struct Work { gpu::DetectorRegion region;int padded_w{},padded_h{},depth{};std::vector<Slot> slots;gpu::Region owner{};bool routed{};int detail{-1};bool recheck{}; };
    std::deque<Work> work;
    for(const auto& tile:tile_screen({image.width,image.height},scale))work.push_back({{{tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height},static_cast<int>(scale)},tile.scaled.width,tile.scaled.height,0});
    const bool cascade=bool(p.proposal) && scale==2;
    const bool previous_tiles=regional_reuse && p.cache.detector.size()!=0;
    const bool region_guard=cascade;
    const bool half_guard=region_guard;
    const bool skip_only=verified::flag(L"OKUREAD_TEST_TILE_SKIP");
    const bool lattice=verified::flag(L"OKUREAD_TEST_CASCADE_V2");
    const bool self_check=verified::flag(L"OKUREAD_TEST_CASCADE_V3");
    const bool fast_detector_post=ctx.opts.fast_detector_post;
    const auto original_work=work;unsigned crop_reruns{};
    std::vector<bool> full_selected(original_work.size());
    const auto cover_full=[&](gpu::Region b){for(size_t i=0;i<original_work.size();++i){const auto r=original_work[i].region.scaled;
        if(2*b.x<r.x+r.width && 2*(b.x+b.width)>r.x && 2*b.y<r.y+r.height && 2*(b.y+b.height)>r.y)full_selected[i]=true;}};
    const auto full_owns=[&](float x,float y){for(size_t i=0;i<original_work.size();++i)if(full_selected[i]){const auto r=original_work[i].region.scaled;
        if(2*x>=r.x && 2*y>=r.y && 2*x<r.x+r.width && 2*y<r.y+r.height)return true;}return false;};
    std::vector<gpu::Region> guarded_components,source_components;
    auto route=ctx.opts.route;route.enabled=route.enabled && region_guard;
    const bool route_components=route.enabled && verified::flag(L"OKUREAD_TEST_ROUTE_COMPONENTS") && on_isolated_test_desktop();
    constexpr int route_infinite=route_no_evidence;
    // Scale-1 lattice for routed groups too large for an atlas slot. Its
    // tiles keep only detections centred in routed group cores that no
    // selected scale-2 tile owns.
    std::deque<Work> original_work1;std::vector<bool> full1_selected;std::vector<gpu::Region> routed_cores;
    if(route.enabled){for(const auto& tile:tile_screen({image.width,image.height},1)){Work item{{{tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height},1},tile.scaled.width,tile.scaled.height,0};item.routed=true;original_work1.push_back(item);}full1_selected.resize(original_work1.size());}
    const auto cover_full1=[&](gpu::Region b){for(size_t i=0;i<original_work1.size();++i){const auto r=original_work1[i].region.scaled;
        if(b.x<r.x+r.width && b.x+b.width>r.x && b.y<r.y+r.height && b.y+b.height>r.y)full1_selected[i]=true;}routed_cores.push_back(b);};
    const auto routed_owns=[&](float x,float y){for(const auto& b:routed_cores)if(x>=b.x && y>=b.y && x<b.x+b.width && y<b.y+b.height)return true;return false;};
    std::vector<int> route_min;int* route_heights=nullptr;const int route_columns=(image.width+31)/32,route_rows=(image.height+31)/32;
    unsigned routed_slot_groups{},routed_tile_groups{},scale2_groups{};

    double stage_a_ms{},region_ms{},pack_ms{};unsigned tiny_calls{},tiny_replay_calls{},half_only_regions{},mixed_regions{};double packed_fraction=1;bool cascade_fallback=false;
    const auto cascade_replay=p.detector.replay_stats();
    std::vector<gpu::Region> rects;
    if(cascade){
        if(region_guard && (skip_only || lattice || self_check))throw std::logic_error("Region guards require the untrimmed atlas cascade.");
        if(scale!=2 || !p.proposal)throw std::logic_error("Cascade requires private fresh Medium-2.");
        const auto proposal_started=std::chrono::steady_clock::now();
        constexpr int capacity=8192;
        // Region prefixes read with their counts (32 KiB and 8 KiB pinned
        // copies); longer lists finish with a second copy and wait.
        constexpr int proposal_readback_prefix=2048,tall_readback_prefix=512;
        auto* count=p.probability_counts.reserve(2);auto* regions=p.probability_regions[0].reserve(capacity);
        const float threshold=.1F;
        size_t main_rect_count{};int n{};
        using namespace proposal_geometry;
        bool bound_fired=false;
        const bool check_bound=verified::flag(L"OKUREAD_TEST_PROPOSAL_BOUND_CHECK");
        const bool serial_tall=verified::flag(L"OKUREAD_TEST_SERIAL_TALL");
        const int tall_capacity=int(verified::limit(L"OKUREAD_TEST_TALL_LEVEL_CAPACITY",capacity));
        // Obtain the small components from the same Tiny labeling pass.
        // Collect only on the normal two-scale cascade. Serial recovery
        // and incomplete evidence leave the double-scale fallback intact.
        const bool measure_type=fast_detector_post && !route.enabled && !ahead &&
            !probability_evidence && !serial_tall && tall_capacity==capacity &&
            original_work.size()>=4 && image.width<=16384 && image.height<=16384;
        if(route.enabled){const size_t cells=size_t(route_columns)*route_rows;route_heights=p.route_heights.reserve(cells);
            check(cudaMemsetAsync(route_heights,0x7f,cells*sizeof(int),p.stream.get()),"route_heights_reset");}
        for(int level=0;level<(skip_only?3:half_guard?2:1);++level){
            const int divisor=1<<level;
            const auto level_tiles=tile_screen({(image.width+divisor-1)/divisor,(image.height+divisor-1)/divisor},1);
            const bool reuse_proposals=regional_reuse && fast_detector_post && !route.enabled &&
                !ahead && !diagnostic_trace && !probability_evidence && !serial_tall && tall_capacity==capacity;
            unsigned calls{};
            bool serial=serial_tall;
            bool level_handled=false;
            const size_t guarded_begin=guarded_components.size();const unsigned level_tiny_begin=tiny_calls;
            verified::ProposalLevel proposals(reuse_proposals,level_tiles.size(),capacity,
                std::span(p.host_proposal_counts.get()+2,2*verified::ProposalLevel::max_tiles));
            for(;;){
            if(serial)proposals=verified::ProposalLevel{};
            const bool collect=measure_type && level==0 && !serial;
            bool integral=true;
            check(cudaMemsetAsync(count,0,2*sizeof(int),p.stream.get()),"proposal_level_reset");
            // The tiles of a level have one size and never depend on each other.
            std::vector<const Tile*> missing;missing.reserve(level_tiles.size());
            for(const auto& tile:level_tiles){
                if(cancelled())return;
                if(!proposals.reuse(p.cache,image,tile,divisor,threshold,collect))missing.push_back(&tile);
            }
            const auto extent=level_tiles.front().scaled;
            const size_t image_elements=size_t(3)*extent.height*extent.width;
            // Equal shares of the whole level, so that one captured graph serves
            // them. A single tile runs alone if the proposer can keep graphs for
            // both levels, whole and single.
            constexpr unsigned level_shapes=4;
            const size_t most=size_t(p.proposal->tiles_per_call(extent.height,extent.width));
            const size_t shares=(level_tiles.size()+most-1)/most,share=(level_tiles.size()+shares-1)/shares;
            for(size_t first=0;first<missing.size() && !cascade_fallback;){
                if(cancelled())return;
                const size_t used=std::min(share,missing.size()-first);
                const bool single=used==1 && share>1,alone=single && p.proposal->keeps_shapes(level_shapes);
                if(single && !alone)p.proposal->want_shapes(level_shapes);
                const size_t batch=alone?1:share;
                const std::array<std::int64_t,4> shape{std::int64_t(batch),3,extent.height,extent.width};const auto binding=p.proposal->bind(shape);
                const auto region_of=[](const Tile& tile){return gpu::DetectorRegion{{tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height},1};};
                for(size_t k=0;k<used;++k)
                    gpu::Normalize(image,region_of(*missing[first+k]),binding.input+k*image_elements,extent.width,extent.height,p.stream.get(),divisor);
                if(batch>used)check(cudaMemsetAsync(binding.input+used*image_elements,0,(batch-used)*image_elements*sizeof(float),p.stream.get()),"proposal_pad_tiles");
                check(cudaGetLastError(),"proposal_preprocess");
                p.proposal->enqueue(p.stream.get(),2);++tiny_calls;++calls;
                const size_t map_elements=size_t(binding.output_shape[2])*size_t(binding.output_shape[3]);
                for(size_t k=0;k<used;++k){
                const auto& tile=*missing[first+k];const auto region=region_of(tile);const auto* map=binding.output+k*map_elements;
                gpu::ProbabilityGate(map,int(binding.output_shape[3]),int(binding.output_shape[2]),tile.scaled.width,tile.scaled.height,region,threshold,count,regions,capacity,p.stream.get());
                check(cudaGetLastError(),"proposal_cells");
                if(region_guard && level==0){
                    const int mw=int(binding.output_shape[3]),mh=int(binding.output_shape[2]);
                    auto* tall_count=count+1;if(serial)check(cudaMemsetAsync(tall_count,0,sizeof(int),p.stream.get()),"tall_reset");
                    // For integral map steps, the reported height equals the
                    // kernel's unrounded guard height. On a different model
                    // shape replay the original, guard-only collector.
                    if(collect && (mw<=0 || mh<=0 || tile.scaled.width%mw || tile.scaled.height%mh))integral=false;
                    gpu::TallComponents(map,mw,mh,tile.scaled.width,tile.scaled.height,region,threshold,collect?0:halo,p.labels.reserve(mw*mh),reinterpret_cast<gpu::Region*>(p.components()),tall_count,p.probability_regions[1].reserve(capacity),serial?capacity:tall_capacity,p.stream.get());
                    // Same stream and scratch: the heights read this tile's labels before the next tile reuses them.
                    if(route.enabled)gpu::ProposalHeights(p.labels.get(),reinterpret_cast<const gpu::Region*>(p.components()),mw,mh,tile.scaled.width,tile.scaled.height,region,image.height,route_columns,route_rows,route.rule.floor,route_heights,p.stream.get());
                    // Private calibration rows: every level-0 component's source box (numeric only; extra waits).
                    if(route_components && !serial){
                        auto* diagnostic_count=p.route_diagnostic_count.reserve(1);auto* boxes=p.probability_regions[2].reserve(capacity);
                        check(cudaMemsetAsync(diagnostic_count,0,sizeof(int),p.stream.get()),"route_component_reset");
                        gpu::TallComponents(map,mw,mh,tile.scaled.width,tile.scaled.height,region,threshold,0,p.labels.get(),reinterpret_cast<gpu::Region*>(p.components()),diagnostic_count,boxes,capacity,p.stream.get());
                        int cn{};check(cudaMemcpyAsync(&cn,diagnostic_count,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"route_component_count");p.stream.wait();
                        std::vector<gpu::Region> cs(size_t(std::clamp(cn,0,capacity)));
                        if(!cs.empty()){check(cudaMemcpyAsync(cs.data(),boxes,cs.size()*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"route_component_boxes");p.stream.wait();}
                        for(const auto& c:cs)std::fprintf(diagnostic_output(),"{\"event\":\"route_component\",\"box\":[%d,%d,%d,%d],\"tile\":[%d,%d,%d,%d]}\n",c.x,c.y,c.width,c.height,tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height);
                    }
                    if(serial){int tn{};check(cudaMemcpyAsync(&tn,tall_count,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"tall_count");p.stream.wait();
                    if(tn<0 || tn>capacity){cascade_fallback=true;break;}
                    else if(tn){std::vector<gpu::Region> ts(tn);check(cudaMemcpyAsync(ts.data(),p.probability_regions[1].get(),tn*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"tall_metadata");p.stream.wait();guarded_components.insert(guarded_components.end(),ts.begin(),ts.end());}}
                }
                proposals.mark(first+k,count,p.stream.get());
                }
                first+=used;
            }
            if(cascade_fallback)break;
            if(fast_detector_post && region_guard && level==0 && !serial){
                // One wait for both counts, the route heights and bounded
                // prefixes of both region lists; only longer lists wait again.
                auto* host_counts=p.host_proposal_counts.reserve(2);
                auto* host_tall=p.host_tall_regions.reserve(capacity);auto* host_cells=p.host_proposal_regions.reserve(capacity);
                const int tall_prefix=std::min(tall_readback_prefix,std::min(capacity,tall_capacity)),cell_prefix=std::min(proposal_readback_prefix,capacity);
                check(cudaMemcpyAsync(host_counts,count,2*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_and_tall_counts");
                if(tall_prefix)check(cudaMemcpyAsync(host_tall,p.probability_regions[1].get(),size_t(tall_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"tall_level_prefix");
                check(cudaMemcpyAsync(host_cells,regions,size_t(cell_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_prefix");
                // Pinned: a pageable read-back would block inside the copy call.
                const size_t route_cells=route.enabled?size_t(route_columns)*route_rows:0;int* host_route=nullptr;
                if(route_cells){host_route=p.host_route_heights.reserve(route_cells);check(cudaMemcpyAsync(host_route,route_heights,route_cells*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"route_heights_metadata");}
                p.stream.wait();
                if(route_cells)route_min.assign(host_route,host_route+route_cells);
                int tn=host_counts[1];
                // The bounded shared list can overflow even when each tile fits.
                // Replay this level with the original per-tile collector; never
                // truncate guards or turn a benign aggregate overflow into fallback.
                if(!integral || tn<0 || tn>tall_capacity-proposals.reused_tall()){
                    serial=true;guarded_components.resize(guarded_begin);tiny_replay_calls+=calls;tiny_calls=level_tiny_begin;calls=0;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"tall_level_recovery\"}\n");
                    continue;
                }
                int found=host_counts[0];
                if(found<0 || found>capacity-proposals.reused_cells()){cascade_fallback=true;level_handled=true;break;}
                bool remainder=false;
                if(tn>tall_prefix){check(cudaMemcpyAsync(host_tall+tall_prefix,p.probability_regions[1].get()+tall_prefix,size_t(tn-tall_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"tall_level_metadata");remainder=true;}
                if(found>cell_prefix){check(cudaMemcpyAsync(host_cells+cell_prefix,regions+cell_prefix,size_t(found-cell_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_metadata");remainder=true;}
                if(remainder)p.stream.wait();
                proposals.combine(p.cache.detector,host_cells,found,host_tall,tn);
                if(collect) {
                    source_components.assign(host_tall,host_tall+tn);
                    for(const auto& r:source_components)if(r.height>halo)guarded_components.push_back(r);
                } else if(tn)guarded_components.insert(guarded_components.end(),host_tall,host_tall+tn);
                const int pad=skip_only?grid*int(verified::limit(L"OKUREAD_TEST_CASCADE_DILATION",padding))*(divisor-1):0;
                for(int ci=0;ci<found;++ci){const auto r=host_cells[ci];int l=std::max(0,r.x*divisor-pad),t=std::max(0,r.y*divisor-pad);
                    int rr=std::min(image.width,(r.x+r.width)*divisor+pad),bb=std::min(image.height,(r.y+r.height)*divisor+pad);
                    rects.push_back({l,t,rr-l,bb-t});}
                main_rect_count=rects.size();
                if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"pyramid_level\",\"divisor\":%d,\"calls\":%u,\"cells\":%d}\n",divisor,calls,found);
                if(!verified::flag(L"OKUREAD_TEST_FULL_PROPOSER")) {
                    std::vector<ProposalBoundRect> bounds;bounds.reserve(rects.size());
                    for(const auto r:rects)bounds.push_back({r.x,r.y,r.width,r.height});
                    std::vector<ProposalBoundTile> tiles;tiles.reserve(original_work.size());
                    for(const auto& item:original_work) {
                        const auto r=item.region.scaled;
                        tiles.push_back({{r.x,r.y,r.width,r.height},item.padded_w,item.padded_h});
                    }
                    if(proposal_requires_baseline(bounds,tiles,image.width,image.height)) {
                        cascade_fallback=!check_bound;bound_fired=true;
                        if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"proposal_bound_fallback\",\"tiny_calls\":%u}\n",tiny_calls);
                    }
                }
                level_handled=true;
                break;
            }
            if(region_guard && level==0 && !serial){
                int tn{};check(cudaMemcpyAsync(&tn,count+1,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"tall_level_count");p.stream.wait();
                // The bounded shared list can overflow even when each tile fits.
                // Replay this level with the original per-tile collector; never
                // truncate guards or turn a benign aggregate overflow into fallback.
                if(tn<0 || tn>tall_capacity){
                    serial=true;guarded_components.resize(guarded_begin);tiny_replay_calls+=calls;tiny_calls=level_tiny_begin;calls=0;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"tall_level_recovery\"}\n");
                    continue;
                }
                if(tn){std::vector<gpu::Region> ts(tn);check(cudaMemcpyAsync(ts.data(),p.probability_regions[1].get(),tn*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"tall_level_metadata");p.stream.wait();guarded_components.insert(guarded_components.end(),ts.begin(),ts.end());}
            }
            break;
            }
            // Same exits as the path below: a count overflow, or a fired bound
            // without the private check, ends the levels; otherwise continue.
            if(level_handled){
                if(cascade_fallback)break;
                continue;
            }
            if(cascade_fallback){if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"pyramid_level\",\"divisor\":%d,\"calls\":%u,\"cells\":0,\"fallback\":true}\n",divisor,calls);break;}
            // Level-0 height evidence travels with the count read (one wait).
            if(route.enabled && level==0){route_min.resize(size_t(route_columns)*route_rows);check(cudaMemcpyAsync(route_min.data(),route_heights,route_min.size()*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"route_heights_metadata");}
            int found{};std::vector<gpu::Region> cells;
            if(fast_detector_post){
                // The count and a bounded prefix of the cells share one wait.
                auto* host_cells=p.host_proposal_regions.reserve(capacity);const int cell_prefix=std::min(proposal_readback_prefix,capacity);
                check(cudaMemcpyAsync(p.host_proposal_counts.reserve(2),count,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_count");
                check(cudaMemcpyAsync(host_cells,regions,size_t(cell_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_prefix");p.stream.wait();
                found=p.host_proposal_counts.get()[0];
                if(found<0 || found>capacity-proposals.reused_cells()){cascade_fallback=true;break;}
                if(found>cell_prefix){check(cudaMemcpyAsync(host_cells+cell_prefix,regions+cell_prefix,size_t(found-cell_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_metadata");p.stream.wait();}
                int no_tall{};
                proposals.combine(p.cache.detector,host_cells,found,nullptr,no_tall);
                cells.assign(host_cells,host_cells+found);
            }else{
                check(cudaMemcpyAsync(&found,count,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_count");p.stream.wait();
                if(found<0 || found>capacity){cascade_fallback=true;break;}
                cells.resize(found);
                if(found){check(cudaMemcpyAsync(cells.data(),regions,found*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_metadata");p.stream.wait();}
            }
            // Map cells to source coordinates before proportional dilation. Metadata only.
            const int pad=skip_only?grid*int(verified::limit(L"OKUREAD_TEST_CASCADE_DILATION",padding))*(divisor-1):0;
            for(auto r:cells){int l=std::max(0,r.x*divisor-pad),t=std::max(0,r.y*divisor-pad);
                int rr=std::min(image.width,(r.x+r.width)*divisor+pad),bb=std::min(image.height,(r.y+r.height)*divisor+pad);
                if(half_guard && level==1){
                    const int extra=std::max(0,halo-grid*dilation);
                    rects.push_back({std::max(0,l-extra),std::max(0,t-extra),std::min(image.width,rr+extra)-std::max(0,l-extra),std::min(image.height,bb+extra)-std::max(0,t-extra)});
                }else rects.push_back({l,t,rr-l,bb-t});}
            if(level==0)main_rect_count=rects.size();
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"pyramid_level\",\"divisor\":%d,\"calls\":%u,\"cells\":%d}\n",divisor,calls,found);
            if(level==0 && region_guard && !verified::flag(L"OKUREAD_TEST_FULL_PROPOSER")) {
                std::vector<ProposalBoundRect> bounds;bounds.reserve(rects.size());
                for(const auto r:rects)bounds.push_back({r.x,r.y,r.width,r.height});
                std::vector<ProposalBoundTile> tiles;tiles.reserve(original_work.size());
                for(const auto& item:original_work) {
                    const auto r=item.region.scaled;
                    tiles.push_back({{r.x,r.y,r.width,r.height},item.padded_w,item.padded_h});
                }
                if(proposal_requires_baseline(bounds,tiles,image.width,image.height)) {
                    cascade_fallback=!check_bound;bound_fired=true;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"proposal_bound_fallback\",\"tiny_calls\":%u}\n",tiny_calls);
                    if(!check_bound)break;
                }
            }
        }
        if(skip_only && verified::flag(L"OKUREAD_TEST_PYRAMID_GRADIENT")){
            gpu::TextGate(image,8,padding,count,reinterpret_cast<int*>(regions),capacity,p.stream.get());
            int found{};check(cudaMemcpyAsync(&found,count,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"pyramid_gradient_count");p.stream.wait();
            if(found<0 || found>capacity)cascade_fallback=true;
            else{std::vector<int> cells(found);if(found){check(cudaMemcpyAsync(cells.data(),regions,found*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"pyramid_gradient_cells");p.stream.wait();}
                const int cols=(image.width+(grid-1))/grid;for(auto id:cells)rects.push_back({(id%cols)*grid,(id/cols)*grid,std::min(grid,image.width-(id%cols)*grid),std::min(grid,image.height-(id/cols)*grid)});}
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"pyramid_gradient\",\"cells\":%d}\n",found);
        }
        n=int(rects.size());stage_a_ms=elapsed_ms(proposal_started);const auto built=std::chrono::steady_clock::now();
        // The proof is terminal. Only the private differential check runs the
        // real planner to independently verify its fallback decision.
        if(!cascade_fallback) {
        const int columns=(image.width+(grid-1))/grid,rows=(image.height+(grid-1))/grid;
        std::vector<unsigned char> occupied(size_t(columns)*rows);
        if(lattice && !skip_only && !cascade_fallback){
            const size_t cells=size_t(columns)*rows;auto* mask=p.proposal_union.reserve(cells);
            check(cudaMemsetAsync(mask,0,cells*sizeof(int),p.stream.get()),"proposal_union_reset");
            gpu::ProposalUnion(regions,n,columns,rows,dilation,mask,p.stream.get());
            std::vector<int> host_mask(cells);
            check(cudaMemcpyAsync(host_mask.data(),mask,cells*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_union_metadata");p.stream.wait();
            for(size_t i=0;i<cells;++i)occupied[i]=host_mask[i]!=0;
        }else{
            for(size_t ri=0;ri<rects.size();++ri){const auto b=rects[ri];const unsigned char source=half_guard && ri>=main_rect_count?2:1;
            for(int y=std::max(0,b.y/grid-dilation);y<std::min(rows,(b.y+b.height+(grid-1))/grid+dilation);++y)
                for(int x=std::max(0,b.x/grid-dilation);x<std::min(columns,(b.x+b.width+(grid-1))/grid+dilation);++x)occupied[size_t(y)*columns+x]|=source;
            }
        }
        if(skip_only){
            const int margin=int(verified::limit(L"OKUREAD_TEST_TILE_MARGIN",halo));
            std::deque<Work> selected;
            for(const auto& item:original_work){const auto r=item.region.scaled;bool hit=cascade_fallback;
                for(int yy=std::max(0,(r.y/2-margin)/grid);!hit && yy<std::min(rows,(r.y+r.height+1)/2/grid+margin/grid+1);++yy)
                    for(int xx=std::max(0,(r.x/2-margin)/grid);xx<std::min(columns,(r.x+r.width+1)/2/grid+margin/grid+1);++xx)
                        if(occupied[size_t(yy)*columns+xx]){hit=true;break;}
                if(hit)selected.push_back(item);
                if(verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE"))if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"skip_tile\",\"box\":[%d,%d,%d,%d],\"run\":%s}\n",r.x/2,r.y/2,(r.x+r.width+1)/2,(r.y+r.height+1)/2,hit?"true":"false");
            }
            size_t area{};for(auto v:occupied)area+=bool(v);
            if(verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE"))for(int yy=0;yy<rows;++yy)for(int xx=0;xx<columns;++xx)if(occupied[size_t(yy)*columns+xx])if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"proposal_cell\",\"box\":[%d,%d,%d,%d]}\n",xx*grid,yy*grid,std::min(image.width,(xx+1)*grid),std::min(image.height,(yy+1)*grid));
            work=std::move(selected);region_ms=elapsed_ms(built);
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"tile_skip\",\"run\":%zu,\"baseline\":%zu,\"area\":%.6f,\"proposer_ms\":%.6f,\"overflow\":%s}\n",work.size(),original_work.size(),double(area)/(columns*rows),stage_a_ms+region_ms,cascade_fallback?"true":"false");
        }else{
        const auto union_cells=occupied;
        std::vector<gpu::Region> groups;std::vector<unsigned char> group_sources;std::vector<int> queue,group_heights;
        for(int i=0;i<columns*rows;++i)if(occupied[i]){
            unsigned char sources=occupied[i];queue.clear();queue.push_back(i);occupied[i]=0;int x0=i%columns,x1=x0,y0=i/columns,y1=y0;
            int lowest=route_infinite;
            for(size_t k=0;k<queue.size();++k){if(route.enabled)lowest=std::min(lowest,route_min[size_t(queue[k])]);const int x=queue[k]%columns,y=queue[k]/columns;x0=std::min(x0,x);x1=std::max(x1,x);y0=std::min(y0,y);y1=std::max(y1,y);
                for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){const int xx=x+dx,yy=y+dy;if(xx>=0 && xx<columns && yy>=0 && yy<rows && occupied[yy*columns+xx]){sources|=occupied[yy*columns+xx];occupied[yy*columns+xx]=0;queue.push_back(yy*columns+xx);}}
            }
            group_sources.push_back(sources);group_heights.push_back(lowest);
            groups.push_back({x0*grid,y0*grid,std::min(image.width,(x1+1)*grid)-x0*grid,std::min(image.height,(y1+1)*grid)-y0*grid});
        }
        if(self_check && std::any_of(groups.begin(),groups.end(),[](const gpu::Region& r){return r.height>int(verified::limit(L"OKUREAD_TEST_CASCADE_TALL",96));}))cascade_fallback=true;

        const int core=480-2*halo-8;std::vector<Slot> slots;
        // With routing on, the unchanged scale-2 plan of every group is also
        // built: it alone decides cascade fallback, so routing never admits a
        // page the scale-2 planner would read with original tiles.
        std::vector<Slot> scale2_slots;std::vector<bool> scale2_full(original_work.size());
        for(size_t gi=0;gi<groups.size();++gi){const auto b=groups[gi];const bool half_only=half_guard && !(group_sources[gi]&1);
            half_only_regions+=half_only;mixed_regions+=group_sources[gi]==3;
            if(verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE"))if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"proposal_region\",\"box\":[%d,%d,%d,%d]}\n",b.x,b.y,b.x+b.width,b.y+b.height);
            if(region_guard){
                const int l=std::max(0,b.x-halo),t=std::max(0,b.y-halo),r=std::min(image.width,b.x+b.width+halo),bb=std::min(image.height,b.y+b.height+halo);
                const bool tall=std::any_of(guarded_components.begin(),guarded_components.end(),[&](const gpu::Region& a){return a.x<b.x+b.width && a.x+a.width>b.x && a.y<b.y+b.height && a.y+a.height>b.y;});
                const bool scale2_tiles=padded(r-l)>atlas || padded(bb-t)>atlas || tall || half_only;
                if(route.enabled){if(!scale2_tiles)scale2_slots.push_back({{l,t,r-l,bb-t},b,{0,0,padded(r-l),padded(bb-t)}});
                    else for(size_t i=0;i<original_work.size();++i){const auto o=original_work[i].region.scaled;
                        if(2*b.x<o.x+o.width && 2*(b.x+b.width)>o.x && 2*b.y<o.y+o.height && 2*(b.y+b.height)>o.y)scale2_full[i]=true;}}
                const int lowest=group_heights[gi];ProposalBoundRect rs{};
                const auto path=route.enabled?route_scale_group({b.x,b.y,b.width,b.height},lowest,group_sources[gi],tall,route.rule,image.width,image.height,rs):ScaleRoute::scale2;
                if(path!=ScaleRoute::scale2){
                    const bool slot=path==ScaleRoute::slot1;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"route_group\",\"box\":[%d,%d,%d,%d],\"lowest\":%d,\"sources\":%d,\"tall\":%s,\"path\":\"%s\"}\n",b.x,b.y,b.width,b.height,lowest,int(group_sources[gi]),tall?"true":"false",slot?"slot1":"tiles1");
                    if(slot){slots.push_back({{rs.x,rs.y,rs.width,rs.height},b,{0,0,padded1(rs.width),padded1(rs.height)},1});++routed_slot_groups;}
                    else{cover_full1(b);++routed_tile_groups;}
                    continue;
                }
                if(route.enabled){++scale2_groups;if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"route_group\",\"box\":[%d,%d,%d,%d],\"lowest\":%d,\"sources\":%d,\"tall\":%s,\"path\":\"scale2\"}\n",b.x,b.y,b.width,b.height,lowest<route_infinite?lowest:-1,int(group_sources[gi]),tall?"true":"false");}
                if(scale2_tiles){cover_full(b);continue;}
                slots.push_back({{l,t,r-l,bb-t},b,{0,0,padded(r-l),padded(bb-t)}});continue;
            }
            for(int y=b.y;y<b.y+b.height;y+=core)for(int x=b.x;x<b.x+b.width;x+=core){
                const gpu::Region owner{x,y,std::min(core,b.x+b.width-x),std::min(core,b.y+b.height-y)};
                const int left=std::max(0,x-halo),top=std::max(0,y-halo),right=std::min(image.width,x+owner.width+halo),bottom=std::min(image.height,y+owner.height+halo);
                slots.push_back({{left,top,right-left,bottom-top},owner,{0,0,padded(right-left),padded(bottom-top)}});
            }
        }
        // Deterministic shelf packing, one canonical square tensor.
        const auto shelf_pack=[&](std::vector<Slot>& list){
            std::stable_sort(list.begin(),list.end(),[](const Slot&a,const Slot&b){return a.atlas.height>b.atlas.height;});
            std::deque<Work> packed;int x=0,y=0,shelf=0;
            for(auto slot:list){
                if(packed.empty() || y+slot.atlas.height>atlas){packed.push_back({{{0,0,atlas,atlas},2},atlas,atlas,0});x=y=shelf=0;}
                if(x+slot.atlas.width>atlas){x=0;y+=shelf;shelf=0;}
                if(y+slot.atlas.height>atlas){packed.push_back({{{0,0,atlas,atlas},2},atlas,atlas,0});x=y=shelf=0;}
                slot.atlas.x=x;slot.atlas.y=y;packed.back().slots.push_back(slot);x+=slot.atlas.width;shelf=std::max(shelf,slot.atlas.height);
            }
            return packed;};
        std::deque<Work> atlases=shelf_pack(slots);
        if(verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE"))for(const auto& a:atlases)for(const auto& z:a.slots)
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"cascade_slot\",\"source\":[%d,%d,%d,%d],\"core\":[%d,%d,%d,%d]}\n",z.source.x,z.source.y,z.source.width,z.source.height,z.core.x,z.core.y,z.core.width,z.core.height);
        std::uint64_t baseline_area{};for(const auto& item:work)baseline_area+=std::uint64_t(item.padded_w)*item.padded_h;
        std::uint64_t guarded_area{};for(size_t i=0;i<original_work.size();++i)if(full_selected[i])guarded_area+=std::uint64_t(original_work[i].padded_w)*original_work[i].padded_h;
        for(size_t i=0;i<original_work1.size();++i)if(full1_selected[i])guarded_area+=std::uint64_t(original_work1[i].padded_w)*original_work1[i].padded_h;
        packed_fraction=double(atlases.size()*std::uint64_t(atlas)*atlas+guarded_area)/double(baseline_area);
        double scale2_fraction=packed_fraction;
        if(route.enabled){std::uint64_t area2{};for(size_t i=0;i<original_work.size();++i)if(scale2_full[i])area2+=std::uint64_t(original_work[i].padded_w)*original_work[i].padded_h;
            scale2_fraction=double(shelf_pack(scale2_slots).size()*std::uint64_t(atlas)*atlas+area2)/double(baseline_area);}

        if(lattice && !cascade_fallback){
            // Crop only within the original scale-two lattice; local origins stay
            // aligned to its network grid. Halo uses real source pixels.
            std::deque<Work> trimmed;std::uint64_t trim_area{};
            constexpr std::array<int,4> canonical{256,480,736,atlas};
            for(const auto& item:work){
                const auto r=item.region.scaled;
                int left=r.x+r.width,top=r.y+r.height,right=r.x,bottom=r.y;
                for(int yy=0;yy<rows;++yy)for(int xx=0;xx<columns;++xx)if(union_cells[size_t(yy)*columns+xx]){
                    const int l=std::max(r.x,xx*(2*grid)-2*halo),t=std::max(r.y,yy*(2*grid)-2*halo);
                    const int rr=std::min(r.x+r.width,(xx+1)*(2*grid)+2*halo),bb=std::min(r.y+r.height,(yy+1)*(2*grid)+2*halo);
                    if(l<rr && t<bb){left=std::min(left,l);top=std::min(top,t);right=std::max(right,rr);bottom=std::max(bottom,bb);}
                }
                if(left>=right || top>=bottom)continue;
                const auto axis=[&](int low,int high,int origin,int extent){
                    const int offset=(low-origin)/grid*grid;
                    for(const int side:canonical)if(side>=high-origin-offset && side<=extent){
                        const int start=std::min(offset,(extent-side)/grid*grid);
                        if(start+side>=high-origin)return std::pair{origin+start,side};
                    }
                    return std::pair{origin,extent};
                };
                const auto [cx,cw]=axis(left,right,r.x,item.padded_w);
                const auto [cy,ch]=axis(top,bottom,r.y,item.padded_h);
                Work crop{{{cx,cy,std::min(cw,r.x+r.width-cx),std::min(ch,r.y+r.height-cy)},2},cw,ch,0};crop.owner=r;
                trimmed.push_back(crop);trim_area+=std::uint64_t(cw)*ch;
            }
            const double trim_fraction=double(trim_area)/double(baseline_area);
            const bool use_trim=trim_fraction<=packed_fraction;
            const double selected=std::min(trim_fraction,packed_fraction);
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"cascade_choice\",\"trim_fraction\":%.9f,\"atlas_fraction\":%.9f,\"path\":\"%s\"}\n",trim_fraction,packed_fraction,selected*permille>cutoff?"baseline":use_trim?"trim":"atlas");
            if(use_trim){atlases=std::move(trimmed);slots.clear();}
            packed_fraction=selected;
            std::stable_sort(atlases.begin(),atlases.end(),[](const Work& a,const Work& b){return std::tie(a.padded_h,a.padded_w)<std::tie(b.padded_h,b.padded_w);});
        }
        cascade_fallback=cascade_fallback || (route.enabled?scale2_fraction:packed_fraction)*permille>cutoff || slots.size()>4096 || scale2_slots.size()>4096;
        if(bound_fired && !cascade_fallback)throw std::logic_error("Proposal bound disagrees with real planner.");
        if(!cascade_fallback){work=std::move(atlases);for(size_t i=0;i<original_work.size();++i)if(full_selected[i])work.push_back(original_work[i]);
            for(size_t i=0;i<original_work1.size();++i)if(full1_selected[i])work.push_back(original_work1[i]);}
        else {std::fill(full_selected.begin(),full_selected.end(),false);std::fill(full1_selected.begin(),full1_selected.end(),false);routed_cores.clear();}
        if(route.enabled)if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"route_summary\",\"height\":%d,\"slot1_groups\":%u,\"tile1_groups\":%u,\"scale2_groups\":%u,\"scale1_tiles\":%zu,\"fraction\":%.9f,\"scale2_fraction\":%.9f,\"fallback\":%s}\n",route.rule.height,routed_slot_groups,routed_tile_groups,scale2_groups,size_t(std::count(full1_selected.begin(),full1_selected.end(),true)),packed_fraction,scale2_fraction,cascade_fallback?"true":"false");
        region_ms=elapsed_ms(built);
        if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"cascade_proposals\",\"tiny_calls\":%u,\"tiny_replay_calls\":%u,\"cells\":%d,\"groups\":%zu,\"slots\":%zu,\"fraction\":%.9f,\"fallback\":%s,\"stage_a_ms\":%.6f,\"region_ms\":%.6f}\n",tiny_calls,tiny_replay_calls,n,groups.size(),slots.size(),packed_fraction,cascade_fallback?"true":"false",stage_a_ms,region_ms);
    }
        }else if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"cascade_proposals\",\"tiny_calls\":%u,\"tiny_replay_calls\":%u,\"cells\":%d,\"groups\":0,\"slots\":0,\"fraction\":1.0,\"fallback\":true,\"stage_a_ms\":%.6f,\"region_ms\":0.0}\n",tiny_calls,tiny_replay_calls,n,stage_a_ms);
    }
    // A full fallback still covers every pixel. Try native pixels before
    // doubling both axes. native_trial below watches that pass and returns
    // the page to double scale if labels found by Tiny go missing.
    // Recompute from the current whole-image proposals on every refresh.
    auto native_lattice=large_type::trial_grid(source_components,{image.width,image.height});
    std::optional<large_type::NativeTrial> native_trial;
    // The double-scale patches of a page that is only partly covered.
    struct Plan { std::deque<Work> work;std::vector<bool> full; };
    std::optional<Plan> patch_plan;
    large_type::NativeGrid::Detections detail_detected{};
    int native_width{},native_height{};
    const auto lay_native_tiles=[&] {
        const gpu::DetectorRegion grid{{},native_lattice->scale(),native_lattice->divisor()};
        const auto boxes=large_type::detector_boxes(source_components,grid);
        const auto [xx,yy]=large_type::native_tiles(boxes,{grid.extent(image.width),grid.extent(image.height)});
        native_width=xx.front().padded;native_height=yy.front().padded;
        work.clear();
        // Run the small labels first. The work queue retains this order on
        // cache hits, lookahead and subdivision of an overflowing tile.
        for(int i=0;i<native_lattice->count;++i) {
            const auto r=native_lattice->patch({image.width,image.height},i);
            work.push_back({{{2*r.x,2*r.y,2*r.width,2*r.height},2},
                2*native_lattice->context_width(),2*native_lattice->context_height(),0});
            work.back().detail=i;
        }
        for(const auto y:yy)for(const auto x:xx)
            work.push_back({{{x.origin,y.origin,x.valid,y.valid},grid.scale,grid.divisor},x.padded,y.padded,0});
    };
    if(native_lattice && (cascade_fallback || !(route.enabled || skip_only || lattice || self_check))) {
        const auto tensor_area=[](const std::deque<Work>& tiles) {
            std::uint64_t area{};
            for(const auto& tile:tiles)area+=std::uint64_t(tile.padded_w)*tile.padded_h;
            return area;
        };
        if(!cascade_fallback)patch_plan=Plan{work,full_selected};
        lay_native_tiles();
        // Patches at double scale can cost more than the whole page at this
        // one. Leave a margin for labels that need a second look.
        if(patch_plan && 4*tensor_area(work)>3*tensor_area(patch_plan->work)) {
            work=std::move(patch_plan->work);
            patch_plan.reset();
            native_lattice.reset();
        } else if(patch_plan) {
            cascade_fallback=true;
            std::fill(full_selected.begin(),full_selected.end(),false);
        }
    } else native_lattice.reset();
    if(native_lattice)native_trial.emplace(source_components);
    // A large connected proposal can force the full lattice even when
    // several of its tiles are blank. Tiny evidence only decides whether
    // to pay for the proof. It can never justify skipping a tile.
    const size_t grid_cells=size_t(route_columns)*route_rows;
    const auto skip_blank_tiles=[&] {
        if(native_lattice || !cascade_fallback || !fast_detector_post || work.size()<12 || grid_cells>32768 ||
           skip_only || lattice || self_check || probability_evidence || ahead)return;
        const auto no_proposal=[&](const Work& item) {
            const auto r=item.region.scaled;
            return std::none_of(rects.begin(),rects.end(),[&](gpu::Region b) {
                return 2*b.x<r.x+r.width && 2*(b.x+b.width)>r.x &&
                       2*b.y<r.y+r.height && 2*(b.y+b.height)>r.y;
            });
        };
        if(std::any_of(work.begin(),work.end(),no_proposal)) {
            if(cancelled())return;
            // Tiny has finished with the labels and route-height scratch.
            // One count and bounded cell indices, never image pixels.
            auto *device=p.labels.get();
            auto *host=p.host_route_heights.reserve(1+grid_cells);
            const auto bytes=(1+grid_cells)*sizeof(int);
            check(cudaMemsetAsync(device,0,bytes,p.stream.get()),"clear_edge_cells");
            gpu::TextGate(image,1,1,device,device+1,static_cast<int>(grid_cells),p.stream.get());
            check(cudaGetLastError(),"uniform_tile_gate");
            check(cudaMemcpyAsync(host,device,bytes,cudaMemcpyDeviceToHost,p.stream.get()),"edge_cell_metadata");
            p.stream.wait();
            if(cancelled())return;
            std::vector<std::uint8_t> edges(grid_cells);
            const int count=host[0];
            bool valid=count>=0 && size_t(count)<=grid_cells;
            for(int i=1;valid && i<=count;++i) {
                const auto cell=size_t(host[i]);
                if(cell>=grid_cells || edges[cell])valid=false;
                else edges[cell]=1;
            }
            if(valid)std::erase_if(work,[&](const Work& item) {
                return !item.owner.width && item.slots.empty() && !item.routed && item.region.scale==2 &&
                       regionalproof::uniform_detector_tile(item.region,image.width,image.height,edges);
            });
        }
    };
    skip_blank_tiles();
    const bool roi_gate=verified::flag(L"OKUREAD_TEST_ROI_GATE");
    const auto roi_replay_before=p.detector.replay_stats();
    if(roi_gate){
        if(scale!=2 || p.cache.enabled)throw std::logic_error("Private ROI gate requires fresh scale-two inference.");
        const auto gate_started=std::chrono::steady_clock::now();
        constexpr int capacity=2048;
        // Reuse detector scratch, then drain before it is reused by components.
        // Only a count and at most 8 KiB of positive-cell IDs leave the GPU.
        auto* gate_count=&p.detector_packet.reserve(1)->status.eligible;
        gpu::TextGate(image,8,16,gate_count,p.labels.get(),capacity,p.stream.get());
        check(cudaGetLastError(),"roi_text_gate");int count{};
        check(cudaMemcpyAsync(&count,gate_count,sizeof(count),cudaMemcpyDeviceToHost,p.stream.get()),"roi_gate_count");p.stream.wait();
        bool fallback=count<0 || count>capacity;std::vector<int> cells;
        if(!fallback){cells.resize(count);if(count){check(cudaMemcpyAsync(cells.data(),p.labels.get(),count*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"roi_gate_cells");p.stream.wait();}}
        const int columns=(image.width+31)/32,rows=(image.height+31)/32;
        std::sort(cells.begin(),cells.end());
        std::vector<int> parent(cells.size());std::iota(parent.begin(),parent.end(),0);
        std::unordered_map<int,int> index;
        const auto root=[&](int i){while(parent[i]!=i){parent[i]=parent[parent[i]];i=parent[i];}return i;};
        for(size_t i=0;i<cells.size();++i){
            const int id=cells[i];if(id<0 || id>=columns*rows)throw std::runtime_error("ROI gate cell is outside its source.");
            const int x=id%columns,y=id/columns;
            for(int dy=-1;dy<=0;++dy)for(int dx=-1;dx<=1;++dx){
                if(x+dx<0 || x+dx>=columns || y+dy<0 || (dy==0 && dx>=0))continue;
                if(const auto found=index.find((y+dy)*columns+x+dx);found!=index.end()){
                    const int a=root(static_cast<int>(i)),b=root(found->second);if(a!=b)parent[std::max(a,b)]=std::min(a,b);
                }
            }
            index.emplace(id,static_cast<int>(i));
        }
        std::map<int,gpu::Region> groups;
        for(size_t i=0;i<cells.size();++i){
            const int x=cells[i]%columns*32,y=cells[i]/columns*32;
            const gpu::Region b{x,y,std::min(32,image.width-x),std::min(32,image.height-y)};
            const auto [it,inserted]=groups.emplace(root(static_cast<int>(i)),b);
            if(!inserted){const auto a=it->second;const int left=std::min(a.x,b.x),top=std::min(a.y,b.y);it->second={left,top,std::max(a.x+a.width,b.x+b.width)-left,std::max(a.y+a.height,b.y+b.height)-top};}
        }
        const int halo=static_cast<int>(verified::limit(L"OKUREAD_TEST_ROI_HALO",192)),core=480-2*halo;
        constexpr std::array<int,6> dimensions{64,128,256,512,768,960};
        const auto padded=[&](int n){return *std::lower_bound(dimensions.begin(),dimensions.end(),n);};
        std::deque<Work> candidate;std::uint64_t area{},baseline_area{};
        for(const auto& item:work)baseline_area+=std::uint64_t(item.padded_w)*item.padded_h;
        for(const auto& [_,b]:groups)for(int y=b.y;y<b.y+b.height && candidate.size()<=4096;y+=core)for(int x=b.x;x<b.x+b.width && candidate.size()<=4096;x+=core){
            const int left=std::max(0,x-halo),top=std::max(0,y-halo);
            const int right=std::min(image.width,std::min(x+core,b.x+b.width)+halo),bottom=std::min(image.height,std::min(y+core,b.y+b.height)+halo);
            const int pw=padded((right-left)*2),ph=padded((bottom-top)*2);
            candidate.push_back({{{left*2,top*2,(right-left)*2,(bottom-top)*2},2},pw,ph,0});area+=std::uint64_t(pw)*ph;
            if(candidate.size()>4096){fallback=true;break;}
        }
        // Non-beneficial geometry falls back without changing the baseline.
        const auto max_area_permille=verified::limit(L"OKUREAD_TEST_ROI_MAX_AREA_PERMILLE",1000);
        fallback=fallback || candidate.size()>4096 || area>=baseline_area || area*1000>baseline_area*max_area_permille;
        if(!fallback){
            std::stable_sort(candidate.begin(),candidate.end(),[](const Work& a,const Work& b){return std::tie(a.padded_h,a.padded_w,a.region.scaled.y,a.region.scaled.x)<std::tie(b.padded_h,b.padded_w,b.region.scaled.y,b.region.scaled.x);});work=std::move(candidate);
        }
        if(verified::flag(L"OKUREAD_TEST_ROI_EVIDENCE"))if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"roi_gate\",\"halo\":%d,\"positive_cells\":%d,\"fallback\":%s,\"metadata_bytes\":%zu,\"calls\":%zu,\"padded_area_fraction\":%.9f,\"gate_ms\":%.6f}\n",halo,count,fallback?"true":"false",sizeof(int)+cells.size()*sizeof(int),work.size(),fallback?1.:double(area)/double(baseline_area),elapsed_ms(gate_started));
    }
    if(scale==2 && verified::flag(L"OKUREAD_TEST_COARSE_REFINE")) {
        if(p.cache.enabled)throw std::logic_error("Private coarse refinement requires inference reuse off.");
        const auto map=p.coarse_probabilities(image,cancel);
        // Deliberately conservative private candidate. Retain entire original
        // tiles, including overlap and subsequent capacity recursion.
        const int radius=static_cast<int>(verified::limit(L"OKUREAD_TEST_COARSE_RADIUS",64));
        const unsigned milli=experiment_value(L"OKUREAD_TEST_COARSE_THRESHOLD_MILLI",nullptr,0)?static_cast<unsigned>(verified::limit(L"OKUREAD_TEST_COARSE_THRESHOLD_MILLI",300)):50U;
        const unsigned micro=experiment_value(L"OKUREAD_TEST_COARSE_THRESHOLD_MICRO",nullptr,0)?static_cast<unsigned>(verified::limit(L"OKUREAD_TEST_COARSE_THRESHOLD_MICRO",300000)):milli*1000;
        const float threshold=static_cast<float>(micro)/1000000.F;
        std::erase_if(work,[&](const Work& item){
            const auto r=item.region.scaled;
            const int x0=std::max(0,r.x/2-radius),y0=std::max(0,r.y/2-radius);
            const int x1=std::min(image.width,(r.x+r.width+1)/2+radius),y1=std::min(image.height,(r.y+r.height+1)/2+radius);
            for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x)if(map[static_cast<size_t>(y)*image.width+x]>=threshold)return false;
            return true;
        });
        result.detector_calls=static_cast<unsigned>(tile_screen({image.width,image.height},1).size());
    }
    Index candidate_index;
    // The refused curves of observations a tile border clipped (a subset of `unsupported`).
    // cut_unsupported lives on ctx.
    // Rectangle of every detection whose curve hypothesis asked for a flat
    // retry. A merged fallback line is also judged against these pieces.
    // retry_sources lives on ctx.
    ahead=verified::flag(L"OKUREAD_TEST_ENQUEUE_AHEAD") && !p.cache.enabled && !timing && !cascade;
    struct DetSlot { Work work;Impl::DetectorPacket* packet{};bool ready{}; };
    std::array<DetSlot,4> det_slots;
    if(ahead)for(size_t i=0;i<det_slots.size();++i)det_slots[i].packet=p.ahead_host_detection[i].get();
    bool atlas_filtered=false;
    std::vector<Candidate> atlas_candidates,atlas_flat;
    const auto observation=[&](std::vector<Candidate>& pending,std::vector<Candidate>& merged,Index& index,Candidate candidate,bool atlas){
        if(region_guard && atlas){if(pending.size()>=maximum_candidates*8)throw std::length_error("Private atlas observation capacity exceeded.");pending.push_back(candidate);}
        else collect(merged,index,candidate,&merged==&candidates);
    };
    const auto flush_atlas=[&]{
        if(atlas_filtered)return;
        const auto owned=[&](Box b){return full_owns((b.left+b.right)/2,(b.top+b.bottom)/2);};
        const auto owned_quad=[&](const std::array<float,8>& q){return owned(bounds(q.data()));};
        for(const auto& c:atlas_candidates)if(!owned(bounds(c.quad.xy)))collect(candidates,candidate_index,c,true);
        for(const auto& c:atlas_flat)if(!owned(bounds(c.quad.xy)))collect(flat_fallbacks,fallback_index,c);
        std::erase_if(unsupported,owned_quad);std::erase_if(retry_sources,owned);atlas_candidates.clear();atlas_flat.clear();atlas_filtered=true;
    };
    std::uint64_t medium_area{},original_area{};for(const auto& item:original_work)original_area+=std::uint64_t(item.padded_w)*item.padded_h;
    unsigned atlas_calls{},full_calls{};
    unsigned logical_detector_calls{};
    // The largest detector tensor of this read; seam windows are read in it.
    int seam_tensor_w{},seam_tensor_h{};
    // Fast detector post-processing queues one tile's components, batched
    // slot-border checks and packed read-back into packet set b without waiting.
    const auto pack_atlas=[&](const Work& item,float* input,int b){
        auto* host_requests=p.host_atlas_requests[b].reserve(item.slots.size());int blocks=0;
        for(size_t j=0;j<item.slots.size();++j){const auto& slot=item.slots[j];
            if(slot.scale!=1 && slot.scale!=2)throw std::invalid_argument("Unsupported atlas slot scale.");
            host_requests[j]={slot.source,slot.atlas,slot.scale,blocks};blocks+=(slot.atlas.width*slot.atlas.height+255)/256;}
        // The requests ride in component scratch, which Detect overwrites only after this kernel.
        auto* device_requests=reinterpret_cast<gpu::AtlasSlotRequest*>(p.components());
        check(cudaMemcpyAsync(device_requests,host_requests,item.slots.size()*sizeof(gpu::AtlasSlotRequest),cudaMemcpyHostToDevice,p.stream.get()),"atlas_slot_requests");
        gpu::AtlasSlots(image,device_requests,static_cast<int>(item.slots.size()),blocks,input,item.padded_w,item.padded_h,p.stream.get());
    };
    const auto queue_detection=[&](const Work& item,const TensorBinding& binding,int b,bool borders,cudaEvent_t* checkpoints,cudaEvent_t components_end){
        const auto map_h=static_cast<int>(binding.output_shape[2]),map_w=static_cast<int>(binding.output_shape[3]);const auto pixels=static_cast<size_t>(map_h)*map_w;
        auto* device_packet=p.detector_packet.get()+b;
        gpu::Detect(binding.output,map_w,map_h,item.padded_w,item.padded_h,p.labels.reserve(pixels),p.components(),
            device_packet->quads,&device_packet->status,p.stream.get(),curved?p.ribbon_offsets.get():nullptr,checkpoints);check(cudaGetLastError(),"detector_components");
        if(components_end)check(cudaEventRecord(components_end,p.stream.get()),"profile_components_end");
        if(borders){
            const size_t nslots=item.slots.size();
            auto* host_requests=p.host_slot_requests[b].reserve(nslots);
            for(size_t j=0;j<nslots;++j){
                const auto& slot=item.slots[j];const auto r=slot.source;
                const int edges=(r.x>0?1:0)|(r.y>0?2:0)|(r.x+r.width<image.width?4:0)|(r.y+r.height<image.height?8:0);
                host_requests[j]={gpu::Region{slot.atlas.x,slot.atlas.y,slot.scale*r.width,slot.scale*r.height},edges};
            }
            // Reuse dead component/label scratch after Detect; zero new GPU memory.
            auto* device_requests=reinterpret_cast<gpu::SlotBorderRequest*>(p.components());
            auto* device_touched=p.labels.reserve(std::max(pixels,nslots));
            check(cudaMemcpyAsync(device_requests,host_requests,nslots*sizeof(gpu::SlotBorderRequest),cudaMemcpyHostToDevice,p.stream.get()),"slot_borders_requests");
            gpu::SlotBorders(binding.output,map_w,map_h,item.padded_w,item.padded_h,device_requests,static_cast<int>(nslots),device_touched,p.stream.get());
            check(cudaGetLastError(),"slot_borders_launch");
            check(cudaMemcpyAsync(p.host_slot_touched[b].reserve(nslots),device_touched,nslots*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"slot_borders_metadata");
        }
        check(cudaMemcpyAsync(p.host_detector_packet[b].get(),device_packet,sizeof(Impl::DetectorPacket),cudaMemcpyDeviceToHost,p.stream.get()),"detector_packet_metadata");
        check(cudaEventRecord(p.packet_ready[b],p.stream.get()),"detector_packet_ready");
    };
    // Detector lookahead: the next queued tile of the same tensor shape is
    // queued before the current tile's wait, so the wake-up and the host work
    // on this tile overlap its inference. Output is unchanged: the next tile
    // is queued exactly as it would be after this one, and a different next
    // tile (an overflow split) simply discards it. Only paths with no host
    // reads of the shared map or labels after the wait take part.
    const bool lookahead_allowed=fast_detector_post && !verified::flag(L"OKUREAD_TEST_NO_DETECTOR_LOOKAHEAD") && !p.cache.enabled && !ahead &&
        !probability_evidence && !self_check && !diagnostic_trace;
    // The proposal planner still covers the whole current frame. Reuse the
    // raw Medium packet before ownership, border recovery and merging.
    // All consumers of the shared probability map must have finished on GPU.
    const bool reuse_tiles=regional_reuse && cascade && fast_detector_post && !ahead &&
        !probability_evidence && !self_check && !diagnostic_trace;
    const auto tile_key=[&](const Work& item,verified::Digest& key){
        if(!reuse_tiles || item.slots.size()>gpu::pack_capacity || item.slots.size()>gpu::slot_border_capacity)return false;
        auto descriptor=authority;
        verified::string(descriptor,"cascade-medium-tile-borders-v1");
        verified::u64(descriptor,item.padded_w);verified::u64(descriptor,item.padded_h);
        const auto add=[&](gpu::Region r){
            verified::u64(descriptor,r.x);verified::u64(descriptor,r.y);
            verified::u64(descriptor,r.width);verified::u64(descriptor,r.height);
        };
        add(item.region.scaled);verified::u64(descriptor,item.region.scale);verified::u64(descriptor,item.region.divisor);
        verified::u64(descriptor,item.slots.size());
        if(item.slots.empty()){
            gpu::Region sampled{};
            return regionalproof::detector(item.region,image.width,image.height,sampled) &&
                p.cache.regional(descriptor,std::span(&sampled,1),key);
        }
        // AtlasSlots clamps *both* bilinear neighbours to each source
        // rectangle. Every slot, including its halo, affects the same map.
        if(cascade_fallback && !item.recheck)return false;
        std::array<gpu::Region,gpu::pack_capacity> sources;
        for(size_t i=0;i<item.slots.size();++i){
            const auto& slot=item.slots[i];
            add(slot.source);add(slot.atlas);add(slot.core);verified::u64(descriptor,slot.scale);
            sources[i]=slot.source;
        }
        return p.cache.regional(descriptor,std::span(sources.data(),item.slots.size()),key);
    };
    const auto same_tile=[](const Work& a,const Work& b){
        const auto same_region=[](gpu::Region l,gpu::Region r){return l.x==r.x && l.y==r.y && l.width==r.width && l.height==r.height;};
        if(!same_region(a.region.scaled,b.region.scaled) || a.region.scale!=b.region.scale || a.region.divisor!=b.region.divisor || a.padded_w!=b.padded_w || a.padded_h!=b.padded_h ||
           a.depth!=b.depth || !same_region(a.owner,b.owner) || a.routed!=b.routed || a.slots.size()!=b.slots.size())return false;
        for(size_t j=0;j<a.slots.size();++j){const auto& l=a.slots[j];const auto& r=b.slots[j];
            if(!same_region(l.source,r.source) || !same_region(l.core,r.core) || !same_region(l.atlas,r.atlas) || l.scale!=r.scale)return false;}
        return true;
    };
    struct Lookahead { Work work;int buffer{};bool valid{}; } lookahead;int next_buffer=0;unsigned lookahead_tiles{},lookahead_discarded{};
    const auto queue_lookahead=[&](const Work& done,const TensorBinding& binding){
        if(work.empty() || logical_detector_calls>=4096)return;
        const auto& item=work.front();
        if(item.padded_w!=done.padded_w || item.padded_h!=done.padded_h || item.slots.size()>static_cast<size_t>(gpu::slot_border_capacity))return;
        // Never issue speculative inference for the next verified hit.
        verified::Digest key{};
        if(previous_tiles && tile_key(item,key) && p.cache.detector.contains(key))return;
        const int b=next_buffer;next_buffer^=1;
        if(item.slots.empty())gpu::Normalize(image,item.region,binding.input,item.padded_w,item.padded_h,p.stream.get());
        else{check(cudaMemsetAsync(binding.input,0,3ULL*item.padded_w*item.padded_h*sizeof(float),p.stream.get()),"atlas_clear");pack_atlas(item,binding.input,b);}
        check(cudaGetLastError(),"detector_preprocess");
        unsigned next_same{};for(size_t k=1;k<work.size();++k){const auto& next=work[k];if(next.padded_h!=item.padded_h || next.padded_w!=item.padded_w || next_same==2)break;++next_same;}
        p.detector.enqueue(p.stream.get(),next_same);
        queue_detection(item,binding,b,region_guard && !cascade_fallback && !item.slots.empty(),nullptr,nullptr);
        lookahead={item,b,true};++lookahead_tiles;
    };
    // The native tile whose detections are all recorded, if not yet judged.
    std::optional<gpu::Region> native_tile;
    bool rechecked{};
    const auto leave_native_scale=[&] {
        if(!native_trial)return false;
        const Size size{image.width,image.height};
        const bool holds=work.empty()?native_trial->holds():
            !native_tile || native_trial->holds_after(*native_tile,size);
        native_tile.reset();
        if(holds) {
            if(work.empty() && !rechecked) {
                // Read the few labels without a detection once more, close up.
                rechecked=true;
                const auto missing=native_trial->missing();
                for(const auto& sheet:large_type::recheck_sheets(missing,size,native_width,native_height)) {
                    Work patches{{{0,0,native_width,native_height},2},native_width,native_height,0};
                    for(const auto& patch:sheet)patches.slots.push_back({patch.source,patch.core,patch.sheet,2});
                    patches.recheck=true;work.push_back(std::move(patches));
                }
            }
            return false;
        }
        rechecked=false;
        // Nothing read at this scale survives. The next larger one starts
        // over, and double scale from its original plan, as on a page that
        // never tried another.
        native_lattice=native_lattice->shrunk?
            large_type::trial_grid(source_components,size,false):std::nullopt;
        native_trial.reset();
        if(lookahead.valid){++lookahead_discarded;p.stream.wait();lookahead.valid=false;}
        candidates.clear();candidate_index=Index{};flat_fallbacks.clear();fallback_index=Index{};
        unsupported.clear();cut_unsupported.clear();retry_sources.clear();
        seam_tensor_w=seam_tensor_h=0;
        detail_detected={};
        if(native_lattice) {
            native_trial.emplace(source_components);
            lay_native_tiles();
        } else if(patch_plan) {
            work=std::move(patch_plan->work);
            full_selected=std::move(patch_plan->full);
            cascade_fallback=false;
            patch_plan.reset();
        } else {
            work=original_work;
            skip_blank_tiles();
        }
        return true;
    };
    while(leave_native_scale() || !work.empty()) {
        if(cancelled())return;
        const auto current=work.front();work.pop_front();const auto roi=current.owner.width?current.owner:current.region.scaled;
        if(region_guard && current.slots.empty())flush_atlas();
        if(logical_detector_calls++>=4096)throw std::length_error("Whole-screen detector work exceeded its finite prototype bound.");
        medium_area+=std::uint64_t(current.padded_w)*current.padded_h;
        if(current.slots.empty())++full_calls;else ++atlas_calls;
        if(std::int64_t(current.padded_w)*current.padded_h>std::int64_t(seam_tensor_w)*seam_tensor_h){seam_tensor_w=current.padded_w;seam_tensor_h=current.padded_h;}
        progress(std::format("Finding text: region {}",logical_detector_calls));
        const std::array<std::int64_t,4> shape{1,3,current.padded_h,current.padded_w};const auto binding=p.detector.bind(shape);
        // A tile queued by the previous tile's lookahead is already in flight.
        const bool prefetched=lookahead.valid && same_tile(lookahead.work,current);
        // Rare (an overflow split went first): retire the discarded tile before
        // its pinned request and packet buffers can be reused.
        if(lookahead.valid && !prefetched){++lookahead_discarded;p.stream.wait();}
        int packet_buffer=0;
        if(prefetched)packet_buffer=lookahead.buffer;else{packet_buffer=next_buffer;next_buffer^=1;}
        lookahead.valid=false;
        auto* host_packet=p.host_detector_packet[packet_buffer].get();
        if(lattice)if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"cascade_shape\",\"width\":%d,\"height\":%d}\n",current.padded_w,current.padded_h);
        if(verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE"))if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"crop_geometry\",\"region\":[%d,%d,%d,%d],\"owner\":[%d,%d,%d,%d]}\n",current.region.scaled.x,current.region.scaled.y,current.region.scaled.width,current.region.scaled.height,roi.x,roi.y,roi.width,roi.height);
        bool detector_prepared=false;const auto prepare_detector=[&]{const auto pack_start=std::chrono::steady_clock::now();
            if(current.slots.empty())gpu::Normalize(image,current.region,binding.input,current.padded_w,current.padded_h,p.stream.get());
            else check(cudaMemsetAsync(binding.input,0,3ULL*current.padded_w*current.padded_h*sizeof(float),p.stream.get()),"atlas_clear");
            // One launch packs every slot of an atlas.
            if(fast_detector_post && !current.slots.empty() && current.slots.size()<=static_cast<size_t>(gpu::slot_border_capacity))pack_atlas(current,binding.input,packet_buffer);
            else for(const auto& slot:current.slots)gpu::AtlasSlot(image,slot.source,slot.atlas,binding.input,current.padded_w,current.padded_h,p.stream.get(),slot.scale);
            if(!current.slots.empty() && (!fast_detector_post || diagnostic_trace)){p.stream.wait();pack_ms+=elapsed_ms(pack_start);}
            check(cudaGetLastError(),"detector_preprocess");detector_prepared=true;};
        const auto map_h=static_cast<int>(binding.output_shape[2]),map_w=static_cast<int>(binding.output_shape[3]);
        verified::Digest detector_key{};verified::Bytes detector_payload,detector_proof;bool detector_hit=false;
        const bool regional_tile=tile_key(current,detector_key);
        if(regional_tile && !prefetched)detector_hit=p.cache.detector.get(detector_key,detector_payload);
        if(p.cache.enabled){
            auto descriptor=authority;verified::string(descriptor,"detector-local-status-quads-v1");
            for(auto d:shape)verified::u64(descriptor,d);verified::u64(descriptor,roi.width);verified::u64(descriptor,roi.height);
            auto source_descriptor=descriptor;verified::string(source_descriptor,"source-to-detector-preprocess-v1");
            verified::u64(source_descriptor,roi.x);verified::u64(source_descriptor,roi.y);verified::u64(source_descriptor,current.region.scale);verified::u64(source_descriptor,current.region.divisor);
            gpu::Region source_region{};verified::Digest region_proof{};
            const bool regional=regionalproof::detector(current.region,image.width,image.height,source_region) &&
                p.cache.regional(source_descriptor,std::span(&source_region,1),region_proof);
            // Detector aliases must retain position-independent normalized
            // tensor identity: repeated blank/text tiles can share inference.
            // A regional proof maps to that identity, rather than replacing it.
            const bool resolved=regional?p.cache.mapped(region_proof,detector_key,detector_proof):
                p.cache.key(source_descriptor,detector_key,detector_proof);
            if(!resolved){
                prepare_detector();detector_key=p.cache.fingerprint(binding.input,static_cast<size_t>(3)*current.padded_w*current.padded_h*sizeof(float),descriptor,p.stream);
            }
            if(cancelled())return;
            detector_hit=p.cache.detector.get(detector_key,detector_payload);
        }
        if(ahead) {
            const auto same=[&](const Work& a,const Work& b){return a.region.scaled.x==b.region.scaled.x && a.region.scaled.y==b.region.scaled.y && a.region.scaled.width==b.region.scaled.width && a.region.scaled.height==b.region.scaled.height && a.region.scale==b.region.scale && a.region.divisor==b.region.divisor && a.depth==b.depth;};
            auto found=std::find_if(det_slots.begin(),det_slots.end(),[&](const DetSlot& slot){return slot.ready && same(slot.work,current);});
            if(found==det_slots.end()) {
                // Pending sibling receipts survive overflow recursion. If all
                // slots are occupied, execute the split through the old path.
                std::vector<Work> pending{current};
                for(const auto& next:work) {
                    if(pending.size()==det_slots.size() || next.padded_w!=current.padded_w || next.padded_h!=current.padded_h)break;
                    if(std::none_of(det_slots.begin(),det_slots.end(),[&](const DetSlot& slot){return slot.ready && same(slot.work,next);}))pending.push_back(next);
                }
                bool submitted=false;
                for(const auto& item:pending) {
                    if(cancel())break;
                    if(result.detector_calls>=4096)break;
                    auto free=std::find_if(det_slots.begin(),det_slots.end(),[](const DetSlot& slot){return !slot.ready;});if(free==det_slots.end())break;
                    free->work=item;auto* output=p.ahead_detection.get()+static_cast<size_t>(free-det_slots.begin());
                    gpu::Normalize(image,item.region,binding.input,item.padded_w,item.padded_h,p.stream.get());check(cudaGetLastError(),"ahead_detector_preprocess");
                    p.detector.enqueue(p.stream.get(),2);
                    gpu::Detect(binding.output,map_w,map_h,item.padded_w,item.padded_h,p.labels.get(),p.components(),output->quads,&output->status,p.stream.get(),curved?p.ribbon_offsets.get():nullptr);
                    check(cudaGetLastError(),"ahead_detector_components");
                    check(cudaMemcpyAsync(free->packet,output,sizeof(Impl::DetectorPacket),cudaMemcpyDeviceToHost,p.stream.get()),"ahead_detection_packet");
                    free->ready=true;submitted=true;++result.detector_calls;
                }
                if(submitted)p.stream.wait();
                found=std::find_if(det_slots.begin(),det_slots.end(),[&](const DetSlot& slot){return slot.ready && same(slot.work,current);});
            }
            if(found!=det_slots.end()) {
                const auto status=found->packet->status;
                // Overflow must reach the existing recursive split unchanged.
                if(status.eligible>gpu::detection_capacity){host_packet->status=status;detector_hit=true;}
                else {
                    verified::append(detector_payload,&status,sizeof(status));
                    if(status.eligible>=0)verified::append(detector_payload,found->packet->quads,size_t(status.eligible)*sizeof(gpu::Quad));
                    detector_hit=true;
                }
                found->ready=false;
            }
        }
        if(ahead && cancelled())return;
        if(ahead && !detector_hit && result.detector_calls>=4096)throw std::length_error("Private ahead detector work exceeded its bound.");
        if(!detector_hit && !detector_prepared && !prefetched)prepare_detector();
        if(detector_hit && !detector_prepared && !ahead)++p.cache.det_preprocess_skipped;
        if(detector_hit && verified::flag(L"OKUREAD_TEST_CACHE_TRUNCATE"))detector_payload.resize(1);
        const bool batch_slot_borders=fast_detector_post && (!detector_hit || regional_tile) && region_guard &&
            !cascade_fallback && !current.slots.empty() && current.slots.size()<=static_cast<size_t>(gpu::slot_border_capacity);
        const size_t border_bytes=regional_tile && batch_slot_borders?current.slots.size()*sizeof(int):0;
        if(detector_hit && detector_payload.empty() && ahead) {
            // Status already copied; recursion below handles overflow.
        }else if(detector_hit){
            if(detector_payload.size()<sizeof(gpu::DetectionStatus))throw std::runtime_error("Truncated cached detector status.");
            std::memcpy(&host_packet->status,detector_payload.data(),sizeof(gpu::DetectionStatus));
            const int n=std::min(host_packet->status.eligible,gpu::detection_capacity);
            if(n<0||detector_payload.size()!=sizeof(gpu::DetectionStatus)+size_t(n)*sizeof(gpu::Quad)+border_bytes)throw std::runtime_error("Invalid cached detector count.");
            if(border_bytes)std::memcpy(p.host_slot_touched[packet_buffer].reserve(current.slots.size()),
                detector_payload.data()+detector_payload.size()-border_bytes,border_bytes);
            std::memcpy(host_packet->quads,detector_payload.data()+sizeof(gpu::DetectionStatus),size_t(n)*sizeof(gpu::Quad));if(!ahead)++p.cache.det_hits;
        }else{
        if(!prefetched){
        if(timing)check(cudaEventRecord(gpu_timing.events[0],p.stream.get()),"profile_detector_begin");
        const auto enqueue_begin=timing?std::chrono::steady_clock::now():started;
        unsigned next_same{};for(const auto& next:work){if(next.padded_h!=current.padded_h || next.padded_w!=current.padded_w || next_same==2)break;++next_same;}
        p.detector.enqueue(p.stream.get(),next_same);
        if(timing){timing->detector_enqueue_ms+=elapsed_ms(enqueue_begin);check(cudaEventRecord(gpu_timing.events[1],p.stream.get()),"profile_detector_end");}
        if(probability_evidence)for(unsigned g=0;g<probability_thresholds.size();++g)
            gpu::ProbabilityGate(binding.output,map_w,map_h,current.padded_w,current.padded_h,current.region,probability_thresholds[g],p.probability_counts.get()+g,p.probability_regions[g].get(),8192,p.stream.get());
        if(fast_detector_post)queue_detection(current,binding,packet_buffer,batch_slot_borders,timing?gpu_timing.events.data()+3:nullptr,timing?gpu_timing.events[2]:nullptr);
        else{
            const auto pixels=static_cast<size_t>(map_h)*map_w;auto* device_packet=p.detector_packet.get()+packet_buffer;
            gpu::Detect(binding.output,map_w,map_h,current.padded_w,current.padded_h,p.labels.reserve(pixels),p.components(),
                device_packet->quads,&device_packet->status,p.stream.get(),curved?p.ribbon_offsets.get():nullptr,timing?gpu_timing.events.data()+3:nullptr);check(cudaGetLastError(),"detector_components");
            if(timing)check(cudaEventRecord(gpu_timing.events[2],p.stream.get()),"profile_components_end");
            check(cudaMemcpyAsync(&host_packet->status,&device_packet->status,sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,p.stream.get()),"component_count_metadata");
        }
        }
        // No host reads of this tile's map or labels follow the wait on these paths.
        if(lookahead_allowed && (current.slots.empty() || batch_slot_borders))queue_lookahead(current,binding);
        if(fast_detector_post)p.stream.wait_for(p.packet_ready[packet_buffer]);else p.stream.wait();
        ++result.detector_calls;
        // A prefetched tile was queued without profile events.
        if(timing && !prefetched){float inference{},components{};check(cudaEventElapsedTime(&inference,gpu_timing.events[0],gpu_timing.events[1]),"profile_detector_elapsed");check(cudaEventElapsedTime(&components,gpu_timing.events[1],gpu_timing.events[2]),"profile_components_elapsed");timing->detector_gpu_ms+=inference;timing->components_gpu_ms+=components;}
        if(timing && !prefetched)for(unsigned k=0;k<9;++k){float ms{};check(cudaEventElapsedTime(&ms,gpu_timing.events[k?k+2:1],gpu_timing.events[k+3]),"profile_component_stage");timing->component_stages_ms[k]+=ms;}
        ++p.cache.det_new;
        }
        const auto status=host_packet->status;const int eligible=status.eligible;
        const bool detector_audit=verified::flag(L"OKUREAD_TEST_DETECTOR_AUDIT");
        if(detector_audit)if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"detector_status_audit\",\"call\":%u,\"eligible\":%d,\"region\":[%d,%d,%d,%d],\"shape\":[%d,%d],\"scale\":%d}\n",logical_detector_calls,eligible,roi.x,roi.y,roi.width,roi.height,current.padded_h,current.padded_w,current.region.scale);
        result.detector_threshold_pixels+=static_cast<unsigned>(std::max(0,status.above_threshold));result.detector_maximum=std::max(result.detector_maximum,status.maximum);
        if(status.invalid_probability || eligible<0 || eligible>map_w*map_h)throw std::runtime_error("Detector probability or capacity metadata is invalid.");
        if(region_guard && !cascade_fallback && !current.slots.empty()){
            for(size_t j=0;j<current.slots.size();++j){const auto& slot=current.slots[j];const auto r=slot.source;
                int touched{};
                if(batch_slot_borders){
                    touched=p.host_slot_touched[packet_buffer].get()[j];
                }else{
                    const int edges=(r.x>0?1:0)|(r.y>0?2:0)|(r.x+r.width<image.width?4:0)|(r.y+r.height<image.height?8:0);
                    gpu::SlotBorder(binding.output,map_w,map_h,current.padded_w,current.padded_h,gpu::Region{slot.atlas.x,slot.atlas.y,slot.scale*r.width,slot.scale*r.height},edges,p.probability_counts.reserve(2),p.stream.get());
                    check(cudaMemcpyAsync(&touched,p.probability_counts.get(),sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"slot_border_metadata");p.stream.wait();
                }
                if(verified::flag(L"OKUREAD_TEST_FORCE_SLOT_RERUN") && crop_reruns==0 && std::none_of(work.begin(),work.end(),[](const Work& next){return !next.slots.empty();}))touched=1;
                if(touched){++crop_reruns;const auto before=full_selected;cover_full(slot.core);
                    for(size_t i=0;i<original_work.size();++i)if(full_selected[i] && !before[i])work.push_back(original_work[i]);}
            }
        }
        if(self_check && !cascade_fallback && (current.owner.width || !current.slots.empty())){
            int edges=15;
            if(current.slots.empty()){
                edges=(current.region.scaled.x>roi.x?1:0)|(current.region.scaled.y>roi.y?2:0)|
                    (current.region.scaled.x+current.region.scaled.width<roi.x+roi.width?4:0)|
                    (current.region.scaled.y+current.region.scaled.height<roi.y+roi.height?8:0);
            }
            // Raw threshold pixels include every pre-filter component extent.
            // Atlas is conservatively refused until per-slot edge checks qualify.
            int touched=!current.slots.empty();
            if(!touched){gpu::CropBorder(binding.output,map_w,map_h,edges,p.probability_counts.reserve(1),p.stream.get());
                check(cudaMemcpyAsync(&touched,p.probability_counts.get(),sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"crop_border_metadata");p.stream.wait();}
            if(verified::flag(L"OKUREAD_TEST_FORCE_CROP_RERUN") && crop_reruns==0)touched=1;
            if(touched){
                ++crop_reruns;cascade_fallback=true;work=original_work;
                candidates.clear();candidate_index=Index{};flat_fallbacks.clear();fallback_index=Index{};unsupported.clear();cut_unsupported.clear();retry_sources.clear();
                if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"crop_rerun\",\"count\":%u,\"full_tiles\":%zu}\n",crop_reruns,work.size());
                continue;
            }
        }
        const auto keep_packet=[&](int lines) {
            verified::Bytes payload;verified::append(payload,&status,sizeof(status));verified::append(payload,host_packet->quads,size_t(lines)*sizeof(gpu::Quad));
            if(border_bytes)verified::append(payload,p.host_slot_touched[packet_buffer].get(),border_bytes);
            p.cache.detector.put(detector_key,payload);
        };
        if(eligible>gpu::detection_capacity) {
            // A later read need not repeat this tile only to split it again.
            if(regional_tile && !detector_hit)keep_packet(gpu::detection_capacity);
            if(current.recheck) {
                // Optional patches: read them in two halves, or keep the native reading.
                if(current.slots.size()>1)for(int half:{0,1}) {
                    auto part=current;const auto middle=part.slots.begin()+part.slots.size()/2;
                    if(half)part.slots.erase(part.slots.begin(),middle);else part.slots.erase(middle,part.slots.end());
                    work.push_front(std::move(part));
                }
                continue;
            }
            if(!current.slots.empty())throw std::length_error("Private atlas component capacity exceeded.");
            if(current.depth>=6 || (roi.width<=96 && roi.height<=96))throw std::length_error("Text density exceeds the prototype's safe capacity; coverage is incomplete.");
            if(native_trial && current.detail<0 && fast_detector_post && !ahead) {
                // The packet still holds the first lines from the top. Judge
                // the labels above the last of them before reading the tile
                // again in pieces.
                auto seen=large_type::source_box(current.region);
                const float shrink=float(current.region.divisor)/float(current.region.scale);
                float last{};
                for(const auto& q:host_packet->quads) {
                    if(q.score<.4F)continue;
                    const auto b=bounds(q.xy);
                    native_trial->detected((b.left+roi.x)*shrink,(b.top+roi.y)*shrink,(b.right+roi.x)*shrink,(b.bottom+roi.y)*shrink);
                    last=std::max(last,(b.top+roi.y)*shrink);
                }
                seen.height=std::min(seen.height,int(last)-seen.y);
                native_tile=seen;
            }
            const bool horizontal=roi.width>=roi.height;const int extent=horizontal?roi.width:roi.height;
            const int half=(extent+48+1)/2;
            auto left=roi,right=roi;
            if(horizontal) { left.width=right.width=half;right.x+=extent-half; }
            else { left.height=right.height=half;right.y+=extent-half; }
            for(const auto part:{left,right}){Work piece{{part,current.region.scale,current.region.divisor},((part.width+31)/32)*32,((part.height+31)/32)*32,current.depth+1};piece.routed=current.routed;piece.detail=current.detail;work.push_front(piece);}
            continue;
        }
        result.eligible_components+=static_cast<unsigned>(eligible);
        if(native_trial && current.detail<0 && !current.recheck)native_tile=large_type::source_box(current.region);
        auto* host_quads_ptr=host_packet->quads;
        if(!detector_hit && !fast_detector_post && eligible){
            check(cudaMemcpyAsync(host_quads_ptr,(p.detector_packet.get()+packet_buffer)->quads,static_cast<size_t>(eligible)*sizeof(gpu::Quad),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_quad_metadata");p.stream.wait();
        }
        if((p.cache.enabled || regional_tile) && !detector_hit){
            if(cancelled())return;
            keep_packet(eligible);
        }
        if(p.cache.enabled)p.cache.remember(detector_proof,detector_key);
        if(detector_audit)for(int i=0;i<eligible;++i){const auto& q=host_quads_ptr[i];
            if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"detector_quad_audit\",\"call\":%u,\"index\":%d,\"root\":%d,\"scale\":%d,\"score\":%.9g,\"flags\":[%d,%d,%d],\"quad\":[%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g]}\n",logical_detector_calls,i,q.componentRoot,current.region.scale,q.score,gpu::StraightEligible(q)?gpu::detector_straight_eligible:0,int(q.ribbon.valid),int(q.ribbon.unsupported),q.xy[0],q.xy[1],q.xy[2],q.xy[3],q.xy[4],q.xy[5],q.xy[6],q.xy[7]);
        }
        if(!eligible)continue;
        for(int i=0;i<eligible;++i) {
            auto q=host_quads_ptr[i];
            // Detector scale of this observation: its tile's, or its atlas slot's.
            float qs=float(current.region.scale)/float(current.region.divisor);
            if(current.owner.width){
                const float dx=float(current.region.scaled.x-roi.x),dy=float(current.region.scaled.y-roi.y);
                for(int k=0;k<4;++k){q.xy[k*2]+=dx;q.xy[k*2+1]+=dy;}
                auto& ribbon=q.ribbon;ribbon.ox+=dx;ribbon.oy+=dy;ribbon.protectLeft+=dx;ribbon.protectRight+=dx;ribbon.protectTop+=dy;ribbon.protectBottom+=dy;
            }
            if(!current.slots.empty()){
                const auto a=bounds(q.xy);const float cx=(a.left+a.right)/2,cy=(a.top+a.bottom)/2;
                const auto found=std::find_if(current.slots.begin(),current.slots.end(),[&](const Slot& slot){
                    const float sx=atlas_to_source(cx,slot.atlas.x,slot.source.x,slot.scale),sy=atlas_to_source(cy,slot.atlas.y,slot.source.y,slot.scale);
                    return cx>=slot.atlas.x && cy>=slot.atlas.y && cx<slot.atlas.x+slot.atlas.width && cy<slot.atlas.y+slot.atlas.height && sx>=slot.core.x && sy>=slot.core.y && sx<slot.core.x+slot.core.width && sy<slot.core.y+slot.core.height;
                });
                if(verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE"))for(const auto& z:current.slots)if(cx>=z.atlas.x && cy>=z.atlas.y && cx<z.atlas.x+z.atlas.width && cy<z.atlas.y+z.atlas.height)
                    if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"cascade_detection\",\"box\":[%.3f,%.3f,%.3f,%.3f],\"owned\":%s}\n",(a.left-z.atlas.x)/2+z.source.x,(a.top-z.atlas.y)/2+z.source.y,(a.right-z.atlas.x)/2+z.source.x,(a.bottom-z.atlas.y)/2+z.source.y,found==current.slots.end()?"false":"true");
                if(found==current.slots.end())continue;
                qs=static_cast<float>(found->scale);
                const float dx=qs*found->source.x-found->atlas.x,dy=qs*found->source.y-found->atlas.y;
                for(int k=0;k<4;++k){q.xy[k*2]+=dx;q.xy[k*2+1]+=dy;}
                auto& r=q.ribbon;r.ox+=dx;r.oy+=dy;r.protectLeft+=dx;r.protectRight+=dx;r.protectTop+=dy;r.protectBottom+=dy;
            }
            const auto box=bounds(q.xy);
            if(region_guard && !cascade_fallback && !current.slots.empty() && full_owns((box.left+box.right)/(2*qs),(box.top+box.bottom)/(2*qs)))continue;
            if(current.slots.empty() && ((box.left+box.right)*.5F>=roi.width || (box.top+box.bottom)*.5F>=roi.height))continue;
            const bool edge=current.slots.empty() && (box.left<8 || box.top<8 || box.right>roi.width-8 || box.bottom>roi.height-8);
            unsigned char cut=0;
            if(current.slots.empty()) {
                if(roi.x>0 && box.left<=.5F)cut|=seam_cut_left;
                if(roi.y>0 && box.top<=.5F)cut|=seam_cut_top;
                if(roi.x+roi.width<current.region.extent(image.width) && box.right>=roi.width-.5F)cut|=seam_cut_right;
                if(roi.y+roi.height<current.region.extent(image.height) && box.bottom>=roi.height-.5F)cut|=seam_cut_bottom;
            }
            const bool clipped=cut!=0;
            DetectionTileEnds tile_ends;
            if(current.slots.empty()) {
                // Record the same inner-edge reach that can authorize a later
                // continuation, even if the current piece misses the hard cut.
                if(roi.x>0 && box.left<8)tile_ends.left=roi.x/qs;
                if(roi.x+roi.width<current.region.extent(image.width) && box.right>roi.width-8)
                    tile_ends.right=(roi.x+roi.width)/qs;
            }
            bool cut_by_display{};
            for(int k=0;k<4;++k) {
                const float x=(q.xy[k*2]+roi.x)/qs,y=(q.xy[k*2+1]+roi.y)/qs;
                q.xy[k*2]=std::clamp(x,0.0F,static_cast<float>(image.width));
                q.xy[k*2+1]=std::clamp(y,0.0F,static_cast<float>(image.height));
                cut_by_display=cut_by_display || x!=q.xy[k*2] || y!=q.xy[k*2+1];
            }
            if(native_lattice && native_lattice->count) {
                const auto s=bounds(q.xy);
                if(!native_lattice->accepts(current.detail,(s.left+s.right)/2,(s.top+s.bottom)/2,detail_detected))
                    continue;
            }
            if(current.routed){const auto s=bounds(q.xy);const float cx=(s.left+s.right)/2,cy=(s.top+s.bottom)/2;if(!routed_owns(cx,cy) || full_owns(cx,cy))continue;}
            auto& curve=q.ribbon;
            if(curve.valid || curve.unsupported) {
                curve.ox=(curve.ox+roi.x)/qs;curve.oy=(curve.oy+roi.y)/qs;
                curve.ux/=qs;curve.uy/=qs;curve.vx/=qs;curve.vy/=qs;
                curve.protectLeft=(curve.protectLeft+roi.x)/qs;curve.protectRight=(curve.protectRight+roi.x)/qs;
                curve.protectTop=(curve.protectTop+roi.y)/qs;curve.protectBottom=(curve.protectBottom+roi.y)/qs;
                if(curve.valid && !curve.Inside(image.width,image.height)) { curve.valid=false;curve.unsupported=true; }
                if(curve.unsupported){
                    const auto frame=protected_frame(q,cut_by_display);
                    unsupported.push_back(frame);if(clipped)cut_unsupported.push_back(frame);
                }
            }
            if(q.score<.4F)continue; // unqualified curved-only hypothesis
            if(native_trial){const auto b=bounds(q.xy);native_trial->detected(b.left,b.top,b.right,b.bottom);}
            if(curved && gpu::StraightEligible(q)) {
                // Preserve the detector's independently qualified rectangle.
                // Curve fitting is an optional hypothesis, not permission to
                // erase readable text when that hypothesis fails recognition.
                auto flat=q;flat.ribbon={};gpu::ClearStageEncoding(flat);
                if(width(flat)>=2 && height(flat)>=2)
                {
                    flat.validWidth=std::max(1,static_cast<int>(std::ceil(48*width(flat)/height(flat))));
                    // Merge across ordinary neighbours exactly as the flat
                    // detector path does, including tile-edge continuations.
                    if(curve.valid || curve.unsupported)retry_sources.push_back(bounds(flat.xy));
                    observation(atlas_flat,flat_fallbacks,fallback_index,{flat,edge,curve.valid || curve.unsupported,false,false,clipped,cut},!current.slots.empty() && !current.recheck);
                }
            }
            gpu::ClearStageEncoding(q);
            if(curve.unsupported)continue;
            if(width(q)<2 || height(q)<2)continue;
            q.validWidth=std::max(1,static_cast<int>(std::ceil(48*width(q)/height(q))));
            if(current.detail>=0)detail_detected[current.detail]=true;
            if(detect)detect(q,false,edge);
            observation(atlas_candidates,candidates,candidate_index,{q,edge,false,false,false,clipped,cut,tile_ends},!current.slots.empty() && !current.recheck);
        }
    }
    if(cancelled())return;
    if(region_guard)flush_atlas();
    if(region_guard)if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"region_guard\",\"atlas_calls\":%u,\"full_calls\":%u,\"reruns\":%u,\"actual_fraction\":%.9f,\"half_only_regions\":%u,\"mixed_regions\":%u}\n",atlas_calls,full_calls,crop_reruns,double(medium_area)/original_area,half_only_regions,mixed_regions);
    if(verified::flag(L"OKUREAD_TEST_LOOKAHEAD_TRACE"))std::fprintf(stderr,"{\"event\":\"detector_lookahead\",\"queued\":%u,\"discarded\":%u}\n",lookahead_tiles,lookahead_discarded);
    if(cascade){const auto stats=p.detector.replay_stats();if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"cascade_timing\",\"medium_calls\":%u,\"pack_ms\":%.6f,\"replays\":%llu}\n",result.detector_calls,pack_ms,static_cast<unsigned long long>(stats.replays-cascade_replay.replays));}
    if(roi_gate && verified::flag(L"OKUREAD_TEST_ROI_EVIDENCE")){const auto stats=p.detector.replay_stats();if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"roi_gate_replay\",\"captures\":%llu,\"replays\":%llu,\"plain\":%llu}\n",static_cast<unsigned long long>(stats.captures-roi_replay_before.captures),static_cast<unsigned long long>(stats.replays-roi_replay_before.replays),static_cast<unsigned long long>(stats.plain-roi_replay_before.plain));}
    // Large text cut by a tile seam is detected once more, whole, in a window
    // centred on its pieces (rules and reasons: detection_merge.hpp). Pages
    // without such text plan no window and pay nothing. A window's detection
    // replaces the pieces only when it agrees with them; otherwise the
    // stitched pieces stay exactly as the tile pass left them. The windows of
    // one read share detector tensors of the tile pass's own shape, white
    // between them. Measured per window: 4.5 ms in a tensor shape of its own
    // (the detector's input shape changes), 3.0 ms alone in the tile's shape,
    // which is one tile's inference; packed, all windows of a read usually
    // cost that one inference together.
    // seam_choices lives on ctx.
    static_assert(seam_window_limit<=gpu::window_slot_capacity);
    if(seam_tensor_w && seam_windows_enabled) {
        const auto flat=[](const Candidate& c){return !c.quad.ribbon.valid && !c.quad.ribbon.unsupported;};
        std::vector<SeamCut> cuts;
        const auto wants=[&](const Candidate& c){
            if(!c.clipped || !c.cut || !flat(c))return;
            const auto b=bounds(c.quad.xy);const float thickness=seam_thickness(c.quad);
            const float w=b.right-b.left,h=b.bottom-b.top;
            if(!seam_cut_needs_window(w,h,thickness,c.cut))return;
            bool along=seam_cut_along(w,h,c.cut);
            if(along && h>w && !(c.cut&(seam_cut_top|seam_cut_bottom))) {
                // A turned fragment inside a much wider flat line supplies
                // no evidence that the line's height was cut.
                along=std::none_of(candidates.begin(),candidates.end(),[&](const Candidate& line) {
                    return width(line.quad)>=2*height(line.quad) &&
                           width(line.quad)>=3*w && seam_window_supports(line.quad,c.quad);
                });
            }
            if(along || thickness>=64.F){
                std::array<float,8> quad_xy{};std::copy(std::begin(c.quad.xy),std::end(c.quad.xy),quad_xy.begin());
                cuts.push_back({b.left,b.top,b.right,b.bottom,thickness,along,quad_xy});
            }
        };
        for(const auto& c:candidates)wants(c);
        // A flat copy asks only when its primary was a curve or a refused curve:
        // the copy of a flat primary repeats a piece that was judged above.
        for(const auto& c:flat_fallbacks)if(c.recognition_retry)wants(c);
        const auto planned=cuts.empty()?std::vector<SeamWindow>{}:seam_windows(cuts,image.width,image.height,seam_tensor_w,seam_tensor_h);
        const auto seam_started=std::chrono::steady_clock::now();
        unsigned seam_calls{},seam_cache_hits{},seam_found{},seam_replaced{};
        // First the detector calls, then the windows in planning order: each
        // window's detections are judged against the pieces still present.
        struct WindowRead { std::vector<gpu::Quad> quads;int sheet{-1},columns{},rows{},x{},y{}; };
        std::vector<WindowRead> reads(planned.size());
        auto sheets=seam_sheets(planned,seam_tensor_w,seam_tensor_h,pack_seam_windows);
        for(size_t sheet_index=0;sheet_index<sheets.size();++sheet_index) {
            if(cancelled())return;
            if((reuse_tiles?logical_detector_calls+seam_calls+seam_cache_hits:result.detector_calls)>=4096)break;
            const auto sheet=sheets[sheet_index]; // a copy: an overflow below appends to `sheets`
            const std::array<std::int64_t,4> shape{1,3,sheet.rows,sheet.columns};const auto binding=p.detector.bind(shape);
            const auto map_h=static_cast<int>(binding.output_shape[2]),map_w=static_cast<int>(binding.output_shape[3]);
            gpu::WindowSheet layout{};
            for(const auto& place:sheet.places) {
                const auto& window=planned[static_cast<size_t>(place.window)];
                layout.slot[layout.count++]={window.x,window.y,place.x,place.y,window.columns(),window.rows(),window.divisor};
            }
            const auto prepare_sheet=[&] {
                gpu::NormalizeWindows(image,layout,binding.input,sheet.columns,sheet.rows,p.stream.get());
                check(cudaGetLastError(),"seam_window_preprocess");
            };
            verified::Digest sheet_key{};
            verified::Bytes sheet_payload,sheet_proof;
            bool prepared=false,hit=false,regional_sheet=false;
            if(p.cache.enabled || reuse_tiles) {
                auto descriptor=authority;
                verified::string(descriptor,"seam-sheet-flat-status-quads-v1");
                for(auto dimension:shape)verified::u64(descriptor,dimension);
                auto source_descriptor=descriptor;
                verified::u64(source_descriptor,layout.count);
                for(int i=0;i<layout.count;++i) {
                    const auto& slot=layout.slot[i];
                    verified::u64(source_descriptor,slot.source_x);
                    verified::u64(source_descriptor,slot.source_y);
                    verified::u64(source_descriptor,slot.x);
                    verified::u64(source_descriptor,slot.y);
                    verified::u64(source_descriptor,slot.columns);
                    verified::u64(source_descriptor,slot.rows);
                    verified::u64(source_descriptor,slot.divisor);
                }
                if(reuse_tiles) {
                    std::array<gpu::Region,gpu::window_slot_capacity> sampled;
                    bool bounded=true;
                    for(int i=0;i<layout.count && bounded;++i)
                        bounded=regionalproof::window(layout.slot[i],image.width,image.height,sampled[i]);
                    regional_sheet=bounded && p.cache.regional(source_descriptor,std::span(sampled.data(),size_t(layout.count)),sheet_key);
                }else if(!p.cache.key(source_descriptor,sheet_key,sheet_proof)) {
                    prepare_sheet();prepared=true;
                    const auto bytes=3ULL*sheet.columns*sheet.rows*sizeof(float);
                    sheet_key=p.cache.fingerprint(binding.input,bytes,descriptor,p.stream);
                }
                if(cancelled())return;
                hit=(p.cache.enabled || regional_sheet) && p.cache.detector.get(sheet_key,sheet_payload);
            }
            auto* host_packet=p.host_detector_packet[0].get();
            if(hit) {
                if(!prepared)++p.cache.det_preprocess_skipped;
                if(verified::flag(L"OKUREAD_TEST_CACHE_TRUNCATE"))sheet_payload.resize(1);
                if(sheet_payload.size()<sizeof(gpu::DetectionStatus))throw std::runtime_error("Truncated cached seam detector status.");
                std::memcpy(&host_packet->status,sheet_payload.data(),sizeof(gpu::DetectionStatus));
                const auto count=host_packet->status.eligible;
                if(count<0 || count>gpu::detection_capacity ||
                   sheet_payload.size()!=sizeof(gpu::DetectionStatus)+static_cast<size_t>(count)*sizeof(gpu::Quad))
                    throw std::runtime_error("Invalid cached seam detector count.");
                std::memcpy(host_packet->quads,sheet_payload.data()+sizeof(gpu::DetectionStatus),static_cast<size_t>(count)*sizeof(gpu::Quad));
                ++p.cache.det_hits;++seam_cache_hits;
            }else {
                if(!prepared)prepare_sheet();
                unsigned same_shape_next{};
                for(size_t later=sheet_index+1;later<sheets.size() && same_shape_next<2 && sheets[later].columns==sheet.columns && sheets[later].rows==sheet.rows;++later)++same_shape_next;
                p.detector.enqueue(p.stream.get(),same_shape_next);
                auto* device_packet=p.detector_packet.get();
                // Flat frames only: a curve fitted at this scale is never used.
                gpu::Detect(binding.output,map_w,map_h,sheet.columns,sheet.rows,p.labels.reserve(static_cast<size_t>(map_h)*map_w),p.components(),
                    device_packet->quads,&device_packet->status,p.stream.get(),nullptr);check(cudaGetLastError(),"seam_window_components");
                check(cudaMemcpyAsync(host_packet,device_packet,sizeof(Impl::DetectorPacket),cudaMemcpyDeviceToHost,p.stream.get()),"seam_window_packet");
                p.stream.wait();++result.detector_calls;++seam_calls;++p.cache.det_new;
            }
            const auto status=host_packet->status;const int eligible=status.eligible;
            if(status.invalid_probability || eligible<0 || eligible>map_w*map_h)throw std::runtime_error("Detector probability or capacity metadata is invalid.");
            if((p.cache.enabled || regional_sheet) && eligible<=gpu::detection_capacity) {
                if(!hit) {
                    verified::append(sheet_payload,&status,sizeof(status));
                    verified::append(sheet_payload,host_packet->quads,static_cast<size_t>(eligible)*sizeof(gpu::Quad));
                    p.cache.detector.put(sheet_key,sheet_payload);
                }
                p.cache.remember(sheet_proof,sheet_key);
            }
            if(eligible>gpu::detection_capacity) {
                // More detections than one packet holds: each window once more, alone.
                // A window that overflows alone is too dense to be display text: its pieces stay.
                if(sheet.places.size()>1)for(const auto& place:sheet.places)sheets.push_back({sheet.columns,sheet.rows,{{place.window,0,0}}});
                continue;
            }
            for(const auto& place:sheet.places) {
                const auto& window=planned[static_cast<size_t>(place.window)];auto& read=reads[static_cast<size_t>(place.window)];
                read.sheet=static_cast<int>(sheet_index);read.columns=sheet.columns;read.rows=sheet.rows;read.x=place.x;read.y=place.y;read.quads.clear();
                const float slot_left=static_cast<float>(place.x),slot_top=static_cast<float>(place.y),slot_right=slot_left+static_cast<float>(window.columns()),slot_bottom=slot_top+static_cast<float>(window.rows());
                for(int i=0;i<eligible;++i) {
                    auto q=host_packet->quads[i];const auto box=bounds(q.xy);
                    const float centre_x=(box.left+box.right)*.5F,centre_y=(box.top+box.bottom)*.5F;
                    if(centre_x<slot_left || centre_y<slot_top || centre_x>=slot_right || centre_y>=slot_bottom)continue;
                    // One reaching well into the white around its slot joined a neighbour's ink: it belongs to neither window.
                    if(box.left<slot_left-8 || box.top<slot_top-8 || box.right>slot_right+8 || box.bottom>slot_bottom+8)continue;
                    for(int corner=0;corner<4;++corner){q.xy[corner*2]-=slot_left;q.xy[corner*2+1]-=slot_top;}
                    read.quads.push_back(q);
                }
            }
        }
        for(size_t planned_index=0;planned_index<planned.size();++planned_index) {
            const auto& window=planned[planned_index];const auto& read=reads[planned_index];
            if(read.sheet<0)continue; // not read (too dense, or the call bound): its pieces stay
            const int divisor=window.divisor,columns=window.columns(),rows=window.rows(),eligible=static_cast<int>(read.quads.size());
            // Every piece of this read that a seam cut. A cut piece the tile
            // pass took for a curve (the uneven outline of half letters) is no
            // evidence for a line, but it goes with the line: its flat frame.
            // The flat pieces no seam cut are complete observations: a
            // detection that holds one without spanning it is refused.
            const auto is_cut=[&](const Candidate& c){return c.clipped && c.cut && !c.quad.ribbon.unsupported;};
            const auto frame=[](const Candidate& c){auto q=c.quad;q.ribbon={};return q;};
            std::vector<SeamPiece> cut_pieces;std::vector<gpu::Quad> whole_pieces;
            for(const auto* list:{&candidates,&flat_fallbacks})for(const auto& c:*list) {
                if(is_cut(c))cut_pieces.push_back({frame(c),c.cut,flat(c)});
                else if(flat(c))whole_pieces.push_back(c.quad);
            }
            std::vector<gpu::Quad> accepted;
            for(auto q:read.quads) {
                q.ribbon={};gpu::ClearStageEncoding(q);
                if(q.score<.4F)continue;
                const auto local=bounds(q.xy);
                // Cut by the window itself: no better than the tile pieces.
                if((window.x>0 && local.left<=.5F) || (window.y>0 && local.top<=.5F) ||
                   (window.x+window.width<image.width && local.right>=columns-.5F) || (window.y+window.height<image.height && local.bottom>=rows-.5F))continue;
                for(int k=0;k<4;++k) {
                    q.xy[k*2]=std::clamp(q.xy[k*2]*divisor+window.x,0.0F,static_cast<float>(image.width));
                    q.xy[k*2+1]=std::clamp(q.xy[k*2+1]*divisor+window.y,0.0F,static_cast<float>(image.height));
                }
                if(width(q)<2 || height(q)<2)continue;
                q.validWidth=std::max(1,static_cast<int>(std::ceil(48*width(q)/height(q))));
                const auto box=bounds(q.xy);
                // A whole curve the tile pass fitted here keeps its own handling.
                if(std::any_of(candidates.begin(),candidates.end(),[&](const Candidate& c){
                    if(!c.quad.ribbon.valid || is_cut(c))return false;
                    return seam_window_overlaps_curve(c.quad,q);}))continue;
                const auto judgement=seam_window_judge(q,cut_pieces,whole_pieces,divisor);
                if(judgement.verdict==SeamVerdict::agrees)accepted.push_back(q);
                else if(diagnostic_trace) {
                    // Numbers only: the refused frame and, where one piece refused it, that piece and the tile sides that cut it.
                    const gpu::Quad* piece=judgement.piece<0?nullptr:judgement.verdict==SeamVerdict::misfit?&cut_pieces[static_cast<size_t>(judgement.piece)].quad:&whole_pieces[static_cast<size_t>(judgement.piece)];
                    const auto pb=piece?bounds(piece->xy):Box{};
                    std::fprintf(diagnostic_output(),"{\"event\":\"seam_refused\",\"reason\":\"%s\",\"frame\":[%.0f,%.0f,%.0f,%.0f],\"thickness\":%.1f,\"piece\":[%.0f,%.0f,%.0f,%.0f],\"piece_thickness\":%.1f,\"piece_cut\":%d}\n",
                        seam_verdict_name(judgement.verdict),box.left,box.top,box.right,box.bottom,seam_thickness(q),pb.left,pb.top,pb.right,pb.bottom,piece?seam_thickness(*piece):0.F,
                        judgement.verdict==SeamVerdict::misfit?static_cast<int>(cut_pieces[static_cast<size_t>(judgement.piece)].cut):0);
                }
            }
            const auto agreed=accepted.size();
            // A detection is used only when every cut piece of its line goes with it:
            // never a whole line beside a remaining half of it.
            for(bool changed=true;changed;) {
                changed=false;
                for(size_t n=0;n<accepted.size() && !changed;++n)
                    if(!std::all_of(cut_pieces.begin(),cut_pieces.end(),[&](const SeamPiece& piece){
                        return !seam_piece_of_line(accepted[n],piece.quad,piece.cut) || seam_window_replaced(piece.quad,piece.cut,accepted);})) {
                        accepted.erase(accepted.begin()+static_cast<std::ptrdiff_t>(n));changed=true;
                    }
            }
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"seam_window\",\"region\":[%d,%d,%d,%d],\"divisor\":%d,\"sheet\":%d,\"slot\":[%d,%d],\"shape\":[%d,%d],\"eligible\":%d,\"agreed\":%zu,\"kept\":%zu}\n",
                window.x,window.y,window.width,window.height,divisor,read.sheet,read.x,read.y,read.rows,read.columns,eligible,agreed,accepted.size());
            if(accepted.empty())continue;
            const auto replaced=[&](const Candidate& c){
                if(!flat(c) && !is_cut(c))return false;
                const auto b=bounds(c.quad.xy);
                if(std::none_of(accepted.begin(),accepted.end(),[&](const gpu::Quad& d){return intersection(b,bounds(d.xy))>0;}))return false;
                return seam_window_replaced(frame(c),is_cut(c)?c.cut:0U,accepted);
            };
            // Keep the tile reading available until recognition checks the
            // window reading. Do not let overlapping windows take ownership
            // of the same baseline observations.
            if(std::any_of(candidates.begin(),candidates.end(),[&](const Candidate& c){
                return c.seam_group && replaced(c);
            }))continue;
            const auto group=static_cast<unsigned>(seam_choices.size()+1);
            for(auto& candidate:candidates)if(replaced(candidate)) {
                candidate.seam_group=group;++seam_replaced;
            }
            seam_found+=static_cast<unsigned>(accepted.size());
            if(candidates.size()+accepted.size()>maximum_candidates)throw std::length_error("The screen has more text regions than this prototype can safely process.");
            for(const auto& d:accepted) {
                if(detect)detect(d,false,false);
                Candidate candidate{d};
                candidate.seam_group=group;candidate.seam_window=true;
                candidates.push_back(candidate);
            }
            seam_choices.push_back(std::move(accepted));
        }
        if(diagnostic_trace && !planned.empty())std::fprintf(diagnostic_output(),"{\"event\":\"seam_windows\",\"cut_pieces\":%zu,\"windows\":%zu,\"calls\":%u,\"cache_hits\":%u,\"found\":%u,\"replaced\":%u,\"ms\":%.6f}\n",
            cuts.size(),planned.size(),seam_calls,seam_cache_hits,seam_found,seam_replaced,elapsed_ms(seam_started));
    }
    drop_seam_slivers(candidates);
    std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b) {
        const auto aa=bounds(a.quad.xy),bb=bounds(b.quad.xy);return std::tie(aa.top,aa.left)<std::tie(bb.top,bb.left);
    });
}

} // namespace okuread::prototype
