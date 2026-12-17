// Detector/recognition/word-span conventions derive from OkuFlow
// src/common/uct_tensorrt.cpp and uct_paddle_processing.cpp at
// c0e33a22bcdd9e711a114d3c155134b36242534d. See pristine provenance/notices.
// Whole-screen tiling, capacity recovery, privacy and source authority are new.
#include "pipeline_internal.hpp"

namespace okuread::prototype {
namespace {
int recognizer_pack_gap() {
    if(verified::flag(L"OKUREAD_TEST_RECOGNIZER_UNPACKED"))return -1;
    constexpr int fallback=32;
    if(!on_isolated_test_desktop())return fallback;
    wchar_t value[8]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_RECOGNIZER_PACK_GAP",value,8);
    if(!n)return fallback;
    const std::wstring text(value,n<8?n:0);
    if(text.empty() || text.find_first_not_of(L"0123456789")!=text.npos || text.size()>3)throw std::invalid_argument("Private recognizer pack gap is invalid.");
    const int gap=std::stoi(text);if(gap%8 || gap>256)throw std::invalid_argument("Private recognizer pack gap is invalid.");
    return gap;
}
int recognizer_pack_knob(const wchar_t* name,int fallback,int maximum) {
    if(!on_isolated_test_desktop())return fallback;
    wchar_t value[8]{};const auto n=GetEnvironmentVariableW(name,value,8);
    if(!n)return fallback;
    const std::wstring text(value,n<8?n:0);
    if(text.empty() || text.find_first_not_of(L"0123456789")!=text.npos || text.size()>4)throw std::invalid_argument("Private recognizer packing knob is invalid.");
    const int knob=std::stoi(text);if(knob>maximum)throw std::invalid_argument("Private recognizer packing knob is invalid.");
    return knob;
}
int seam_piece(const Candidate& previous,const Candidate& candidate) {
    if(seam_piece_continues_line(previous.quad,previous.edge,candidate.quad,candidate.edge))return 1;
    if(seam_piece_continues_line(candidate.quad,candidate.edge,previous.quad,previous.edge))return 2;
    return 0;
}
} // namespace

FILE* diagnostic_output(){return stderr;}

PackPolicy recognizer_pack_policy() {
    PackPolicy policy;policy.gap=recognizer_pack_gap();
    policy.row_crops=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_ROW_CROPS",0,gpu::pack_capacity);
    policy.row_columns=std::max(1,recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_ROW_COLUMNS",640,gpu::pack_width));
    const int density=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_DENSE_CROPS",-1,32768);
    if(density>=0)policy.dense_crops=density;
    policy.medium=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_MEDIUM",0,1)!=0;
    policy.small_runs=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_SMALL_RUNS",0,1)!=0;
    // Explicit private packing experiments retain their original layout.
    policy.compact_labels=density<0 && policy.gap==32 && !policy.small_runs && !policy.medium &&
        !policy.row_crops && policy.row_columns==640;
    return policy;
}

RoutePolicy detector_route_policy() {
    RoutePolicy policy;
    policy.enabled=verified::flag(L"OKUREAD_TEST_DETECTOR_SCALE_ROUTING") && !verified::flag(L"OKUREAD_TEST_DETECTOR_SCALE2_ONLY");
    if(!on_isolated_test_desktop())return policy;
    wchar_t value[8]{};
    const auto knob=[&](const wchar_t* name,int fallback,int low,int high){
        const auto n=GetEnvironmentVariableW(name,value,8);if(!n)return fallback;
        const std::wstring text(value,n<8?n:0);
        if(text.empty() || text.find_first_not_of(L"0123456789")!=text.npos)throw std::invalid_argument("Private detector route knob is invalid.");
        const int x=std::stoi(text);if(x<low || x>high)throw std::invalid_argument("Private detector route knob is invalid.");
        return x;};
    auto& rule=policy.rule;
    rule.height=knob(L"OKUREAD_TEST_ROUTE_HEIGHT",rule.height,4,48);
    rule.halo=knob(L"OKUREAD_TEST_ROUTE_HALO",rule.halo,16,256);
    rule.tiles=knob(L"OKUREAD_TEST_ROUTE_TILES",rule.tiles,0,1)!=0;
    rule.tall_tiles=knob(L"OKUREAD_TEST_ROUTE_TALL_TILES",rule.tall_tiles,0,1)!=0;
    rule.mixed=knob(L"OKUREAD_TEST_ROUTE_MIXED",rule.mixed,0,1)!=0;
    rule.floor=knob(L"OKUREAD_TEST_ROUTE_FLOOR",rule.floor,0,16);
    return policy;
}

unsigned retry_batch_policy() {
    if(verified::flag(L"OKUREAD_TEST_RETRY_BATCH1"))return 1;
    if(verified::flag(L"OKUREAD_TEST_RETRY_BATCH4"))return 4;
    return 8;
}

AnalyzeOptions AnalyzeOptions::from_env() {
    AnalyzeOptions opts;
    opts.diagnostic_trace = verified::flag(L"OKUREAD_TEST_PIPELINE_DIAGNOSTICS") || verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE");
    opts.profile_oriented_ink = verified::flag(L"OKUREAD_TEST_ORIENTED_INK_TIMING");
    opts.seam_windows_enabled = !verified::flag(L"OKUREAD_TEST_NO_SEAM_WINDOWS");
    opts.pack_seam_windows = !verified::flag(L"OKUREAD_TEST_SEAM_WINDOWS_APART");
    opts.blank_veto = !verified::flag(L"OKUREAD_TEST_DISABLE_BLANK_VETO");
    opts.audit_blanks = verified::flag(L"OKUREAD_TEST_AUDIT_BLANK_VETO");
    opts.probability_evidence = verified::flag(L"OKUREAD_TEST_PROBABILITY_GATE_EVIDENCE");
    opts.fast_detector_post = !verified::flag(L"OKUREAD_TEST_LEGACY_DETECTOR_POST");
    opts.rec_unpadded = verified::flag(L"OKUREAD_TEST_REC_UNPADDED");
    opts.retry_batch = retry_batch_policy();
    opts.pack = recognizer_pack_policy();
    opts.route = detector_route_policy();
    return opts;
}

Box bounds(const float* points) {
    Box box{points[0],points[1],points[0],points[1]};
    for(int i=1;i<4;++i) { box.left=std::min(box.left,points[i*2]);box.right=std::max(box.right,points[i*2]);box.top=std::min(box.top,points[i*2+1]);box.bottom=std::max(box.bottom,points[i*2+1]); }
    return box;
}
float area(Box a) { return std::max(0.0F,a.right-a.left)*std::max(0.0F,a.bottom-a.top); }
float intersection(Box a,Box b) { return area({std::max(a.left,b.left),std::max(a.top,b.top),std::min(a.right,b.right),std::min(a.bottom,b.bottom)}); }
float width(const gpu::Quad& q) { return q.ribbon.valid?static_cast<float>(q.ribbon.Width()):std::hypot(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]); }
float height(const gpu::Quad& q) { return q.ribbon.valid?static_cast<float>(q.ribbon.Height()):std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]); }

std::vector<size_t> Index::nearby(Box box) const {
    std::vector<size_t> result;
    visit(box,[&](std::uint64_t key) { if(const auto it=buckets_.find(key);it!=buckets_.end())result.insert(result.end(),it->second.begin(),it->second.end()); });
    std::sort(result.begin(),result.end());result.erase(std::unique(result.begin(),result.end()),result.end());return result;
}
void Index::add(Box box,size_t index) { visit(box,[&](std::uint64_t key) { buckets_[key].push_back(index); }); }

gpu::Quad union_frame(const gpu::Quad& a,const gpu::Quad& b) {
    auto result=a;const float w=std::max(1.0F,width(a));
    const float ux=(a.xy[2]-a.xy[0])/w,uy=(a.xy[3]-a.xy[1])/w,vx=-uy,vy=ux;
    float u0=1e20F,u1=-1e20F,v0=1e20F,v1=-1e20F;
    for(const auto* points:{a.xy,b.xy})for(int i=0;i<4;++i) {
        const auto u=points[i*2]*ux+points[i*2+1]*uy,v=points[i*2]*vx+points[i*2+1]*vy;
        u0=std::min(u0,u);u1=std::max(u1,u);v0=std::min(v0,v);v1=std::max(v1,v);
    }
    for(int i=0;i<4;++i) { const auto u=(i==0||i==3)?u0:u1,v=i<2?v0:v1;result.xy[i*2]=u*ux+v*vx;result.xy[i*2+1]=u*uy+v*vy; }
    result.score=std::min(a.score,b.score);result.validWidth=std::max(1,static_cast<int>(std::ceil(48*(u1-u0)/std::max(1.0F,v1-v0))));return result;
}
void collect(std::vector<Candidate>& output,Index& index,Candidate candidate,bool join_seam_pieces) {
    auto box=bounds(candidate.quad.xy);Box search{box.left-4,box.top-4,box.right+4,box.bottom+4};
    for(const auto i:index.nearby(search)) {
        auto& previous=output[i];
        const bool closed_gap=join_seam_pieces &&
            ((previous.edge && !candidate.edge && closed_tile_gap(previous.quad,previous.tile_ends,candidate.quad)) ||
             (candidate.edge && !previous.edge && closed_tile_gap(candidate.quad,candidate.tile_ends,previous.quad)));
        const bool opposite_cuts=((previous.cut&seam_cut_top) && (candidate.cut&seam_cut_bottom)) ||
                                 ((previous.cut&seam_cut_bottom) && (candidate.cut&seam_cut_top));
        if(compatible_detection_frames(previous.quad,previous.edge,candidate.quad,candidate.edge,!closed_gap,opposite_cuts)) {
            if(complete_detection_covers_fragment(candidate.quad,candidate.edge,previous.quad,previous.edge)) {
                previous.quad=candidate.quad;previous.edge=false;previous.reframed=candidate.reframed;previous.clipped=false;previous.cut=0;
            }else if(!complete_detection_covers_fragment(previous.quad,previous.edge,candidate.quad,candidate.edge)) {
                // Re-frame only a short clipped fragment beside a dominant
                // observation. Comparable halves retain their corner geometry.
                const bool reframe=previous.reframed || candidate.reframed || provisional_edge_fragment(previous.quad,previous.edge,candidate.quad,candidate.edge);
                if(reframe)previous.quad=union_continuation_frames(previous.quad,candidate.quad);
                else previous.quad=width(previous.quad)>=width(candidate.quad)?union_frame(previous.quad,candidate.quad):union_frame(candidate.quad,previous.quad);
                previous.reframed=reframe;
                previous.edge=previous.edge && candidate.edge;
                previous.clipped=previous.edge && (previous.clipped || candidate.clipped);
                previous.cut=previous.clipped?static_cast<unsigned char>(previous.cut|candidate.cut):static_cast<unsigned char>(0);
            }
        }else if(const int seam=join_seam_pieces?seam_piece(previous,candidate):0;seam) {
            // The anchor keeps its frame and band; the piece only lengthens it.
            if(seam==1)previous.quad=union_seam_piece(previous.quad,candidate.quad);
            else{previous.quad=union_seam_piece(candidate.quad,previous.quad);previous.reframed=candidate.reframed;}
            previous.clipped=previous.clipped || candidate.clipped;previous.cut|=candidate.cut;
        }else {
            continue;
        }
        if(previous.edge)previous.tile_ends.include(candidate.tile_ends);
        else previous.tile_ends={};
        previous.recognition_retry=previous.recognition_retry || candidate.recognition_retry;
        previous.fragment_retry=previous.fragment_retry || candidate.fragment_retry;
        index.add(bounds(previous.quad.xy),i);return;
    }
    if(output.size()>=maximum_candidates)throw std::length_error("The screen has more text regions than this prototype can safely process.");
    index.add(box,output.size());output.push_back(candidate);
}
// A cut sliver of a letter that lies inside another primary line is read by
// that line's crop; read on its own it speaks a stray letter
// (seam_sliver_inside_line). Runs once every tile, atlas slot and seam
// window is collected.
void drop_seam_slivers(std::vector<Candidate>& candidates) {
    Index index;for(size_t i=0;i<candidates.size();++i)index.add(bounds(candidates[i].quad.xy),i);
    std::vector<bool> gone(candidates.size());bool any{};
    for(size_t j=0;j<candidates.size();++j) {
        const auto& piece=candidates[j];
        // A detector sliver can contain a complete short label. Only prune
        // pieces already assigned to a geometrically validated seam window.
        if(!piece.cut || !piece.seam_group)continue;
        const auto box=bounds(piece.quad.xy);
        for(const auto i:index.nearby({box.left-4,box.top-4,box.right+4,box.bottom+4})) {
            if(i==j || gone[i] || piece.seam_group!=candidates[i].seam_group ||
               piece.seam_window!=candidates[i].seam_window || !seam_sliver_inside_line(candidates[i].quad,piece.quad,piece.cut))continue;
            auto& line=candidates[i];
            line.recognition_retry=line.recognition_retry || piece.recognition_retry;
            line.fragment_retry=line.fragment_retry || piece.fragment_retry;
            gone[j]=any=true;break;
        }
    }
    if(!any)return;
    size_t kept=0;
    for(size_t i=0;i<candidates.size();++i)if(!gone[i])candidates[kept++]=candidates[i];
    candidates.resize(kept);
}
bool split_stylized_line(const Candidate& a,const Candidate& b) {
    // Differently slanted glyph clusters can split one otherwise flat label.
    // Retry the source pixels as a whole; do not concatenate OCR strings or
    // alter either primary detection before the retry has been recognized.
    if(a.quad.ribbon.valid || b.quad.ribbon.valid || a.quad.ribbon.unsupported || b.quad.ribbon.unsupported)return false;
    const auto aw=width(a.quad),bw=width(b.quad),ah=height(a.quad),bh=height(b.quad);
    if(aw<2 || bw<2 || ah<2 || bh<2 || ah>bh*2 || bh>ah*2)return false;
    const auto ax=(a.quad.xy[2]-a.quad.xy[0])/aw,ay=(a.quad.xy[3]-a.quad.xy[1])/aw;
    const auto bx=(b.quad.xy[2]-b.quad.xy[0])/bw,by=(b.quad.xy[3]-b.quad.xy[1])/bw;
    const auto cosine=ax*bx+ay*by;
    if(ax<.9F || bx<.9F || cosine<.9F || cosine>=.985F)return false;
    const auto aa=bounds(a.quad.xy),bb=bounds(b.quad.xy);
    const auto h=std::min(aa.bottom-aa.top,bb.bottom-bb.top),w=std::min(aa.right-aa.left,bb.right-bb.left);
    const auto overlap_x=std::min(aa.right,bb.right)-std::max(aa.left,bb.left);
    const auto overlap_y=std::min(aa.bottom,bb.bottom)-std::max(aa.top,bb.top);
    const auto combined_w=std::max(aa.right,bb.right)-std::min(aa.left,bb.left);
    const auto combined_h=std::max(aa.bottom,bb.bottom)-std::min(aa.top,bb.top);
    return overlap_x>=-.1F*h && overlap_x<=.35F*w && overlap_y>=.7F*h && combined_w>=2.5F*combined_h;
}
std::vector<gpu::Quad> windows(const gpu::Quad& q) {
    std::vector<gpu::Quad> result;const auto w=width(q),h=height(q);
    if(h<1 || w/h<=20)return {q};
    // Fixed 1024-wide recognizer inputs need enough windows for any source
    // width. Do not silently cap a very wide display at eight crops or add an
    // aggressively compressed whole-line reading alongside its detail crops.
    const int n=std::max(2,static_cast<int>(std::ceil((w/h-8)/12)));
    if(n>4096)throw std::length_error("A detected line exceeds the prototype's bounded recognition window count.");
    const auto span=std::max(20.0F,(w/h+8*(n-1))/n),fraction=std::min(1.0F,span*h/w);
    for(int i=0;i<n;++i) {
        const float start=i*(1-fraction)/(n-1),end=start+fraction;auto part=q;
        for(int axis=0;axis<2;++axis) {
            part.xy[axis]=q.xy[axis]*(1-start)+q.xy[2+axis]*start;
            part.xy[2+axis]=q.xy[axis]*(1-end)+q.xy[2+axis]*end;
            part.xy[4+axis]=q.xy[6+axis]*(1-end)+q.xy[4+axis]*end;
            part.xy[6+axis]=q.xy[6+axis]*(1-start)+q.xy[4+axis]*start;
        }
        if(q.ribbon.valid) {
            part.ribbon.start=q.ribbon.start+(q.ribbon.end-q.ribbon.start)*start;
            part.ribbon.end=q.ribbon.start+(q.ribbon.end-q.ribbon.start)*end;
            for(int k=0;k<4;++k) { const auto p=part.ribbon.At(k==0||k==3?0:1,k<2?0:1);part.xy[k*2]=static_cast<float>(p.x);part.xy[k*2+1]=static_cast<float>(p.y); }
        }
        part.validWidth=std::max(1,static_cast<int>(std::ceil(48*width(part)/std::max(height(part),1.0F))));
        part.internalEdges=(i>0?1:0)|(i+1<n?2:0);result.push_back(part);
    }
    return result;
}
bool overlaps_privacy(const Word& word,std::span<const gpu::Region> masks) {
    const auto box=bounds(word.quad.data());
    return std::any_of(masks.begin(),masks.end(),[&](const auto& mask) {
        return box.right>mask.x && box.bottom>mask.y && box.left<mask.x+mask.width && box.top<mask.y+mask.height;
    });
}
void collect_word(std::vector<Word>& output,Index& index,Word word,bool reading_fallback) {
    const auto box=bounds(word.quad.data());
    if(reading_fallback && !word.needs_verification && word.confidence>=.8F) {
        std::vector<size_t> fragments;
        for(const auto i:index.nearby(box)) {
            const auto& previous=output[i];if(previous.text.empty())continue;
            const auto old=bounds(previous.quad.data());
            const bool agrees=word.text.size()>previous.text.size() && std::search(word.text.begin(),word.text.end(),previous.text.begin(),previous.text.end(),[](unsigned char a,unsigned char b){
                const auto fold=[](unsigned char c){return c>='A' && c<='Z'?c+('a'-'A'):int(c);};return fold(a)==fold(b);
            })!=word.text.end();
            if(agrees && area(box)>=1.25F*area(old) && intersection(box,old)>=.8F*area(old))fragments.push_back(i);
        }
        if(fragments.size()>=2) {
            // All removed observations agree with the independently recognized
            // larger word. Retain indices until recognition finishes so the
            // spatial index never references moved or freed entries.
            for(const auto i:fragments)output[i].text.clear();
            index.add(box,output.size());output.push_back(std::move(word));return;
        }
    }
    for(const auto i:index.nearby(box)) {
        auto& previous=output[i];const auto old=bounds(previous.quad.data());
        if(previous.text.empty())continue;
        if(intersection(box,old)<.5F*std::min(area(box),area(old)))continue;
        if(reading_fallback && !word.needs_verification && word.confidence>=.8F &&
           word.confidence>=previous.confidence && intersection(box,old)>=.8F*area(old) &&
           ((word.text.size()>previous.text.size() && word.text.find(previous.text)!=std::string::npos) ||
            (!previous.geometry_valid && area(box)>=1.25F*area(old)))) {
            // A qualified whole-word retry supersedes its earlier overlapping
            // suffix, rather than letting that suffix hide the complete word.
            previous=std::move(word);index.add(box,i);return;
        }
        if(word.text==previous.text) {
            if((word.geometry_valid && !previous.geometry_valid) || (word.from_curve && word.geometry_valid && !previous.from_curve) ||
                (word.from_curve==previous.from_curve && word.confidence>previous.confidence)) { previous=std::move(word);index.add(box,i); }return;
        }
        // A larger phrase may legitimately overlap individual CTC words; keep
        // only the clearer overlapping reading, never concatenate guesses.
        if(intersection(box,old)>.7F*std::max(area(box),area(old))) {
            if(word.confidence>previous.confidence+.05F) { previous=std::move(word);index.add(box,i); }
            else if(std::abs(word.confidence-previous.confidence)<=.05F)previous.needs_verification=true;
            return;
        }
    }
    if(output.size()>=maximum_words)throw std::length_error("Recognized text exceeds this prototype's safe result bound.");
    index.add(box,output.size());output.push_back(std::move(word));
}

ClockRequest& DeviceClocks::of(int device) {
    std::lock_guard lock(mutex);
    if(const auto found=requests.find(device);found!=requests.end())return *found->second;
    auto request=std::make_unique<ClockRequest>(device,!verified::flag(L"OKUREAD_TEST_CLOCK_REQUEST_OFF"));
    return *requests.emplace(device,std::move(request)).first->second;
}
DeviceClocks& device_clocks() {static DeviceClocks clocks;return clocks;}

Pipeline::Pipeline(const std::filesystem::path& data,int device,const Progress& progress,PipelineSetupTiming* timing,StreamPriority priority,const Cancel& cancel,bool reuse,bool prepare_missing,const EnginePreparation& preparation,size_t residency_budget,bool extra_models,EnginePrecision precision,EngineProfile retries)
    :impl_(std::make_unique<Impl>(data,device,progress,timing,priority,cancel?cancel:Cancel{[]{return false;}},reuse,prepare_missing,preparation,residency_budget,extra_models && !verified::flag(L"OKUREAD_TEST_EXTRA_MODELS_OFF"),precision,retries)) { }
Pipeline::~Pipeline()=default;
void Pipeline::refuse_verified_cache() { clear_verified_cache();impl_->cache.enabled=false;impl_->cache.hasher.release();impl_->cache.image_hasher.release(); }
void Pipeline::verified_cache_epoch(std::uint64_t epoch) { if(impl_->cache.epoch!=epoch){clear_verified_cache();impl_->cache.epoch=epoch;} }
void Pipeline::test_cache_enabled(bool value) { impl_->stream.wait();impl_->cache.clear();impl_->recent_results.clear();impl_->result_domain={};impl_->cache.enabled=value && impl_->cache.hasher.ready() && on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_VERIFIED_CACHE"); }
std::array<unsigned char,32> Pipeline::test_token_identity() const { return impl_->cache.token_identity; }
size_t Pipeline::test_cache_entries() const { return impl_->cache.detector.size()+impl_->cache.recognizer.size()+impl_->recent_results.size(); }
void Pipeline::clear_verified_cache() { impl_->stream.wait();impl_->cache.clear();impl_->recent_results.clear();impl_->result_domain={}; }
cudaStream_t Pipeline::stream() const noexcept { return impl_->stream.get(); }
void Pipeline::wait() const { impl_->stream.wait(); }
std::uint64_t Pipeline::test_wait_count() const noexcept {return impl_->stream.wait_count();}
bool Pipeline::detector_bf16() const noexcept { return impl_->detector.bf16(); }
bool Pipeline::recognizer_bf16() const noexcept { return impl_->recognizer.bf16(); }
size_t Pipeline::replay_reservation_bytes() const noexcept {return impl_->replay_bytes();}
void Pipeline::disable_replay_before_inference(){
    impl_->detector.disable_replay_before_inference();
    impl_->recognizer.disable_replay_before_inference();
    if(impl_->small_recognizer)impl_->small_recognizer->disable_replay_before_inference();
    if(impl_->proposal)impl_->proposal->disable_replay_before_inference();
    if(impl_->compact_medium) {
        impl_->compact_medium->disable_replay_before_inference();
        impl_->compact_stats.replay_reservation_bytes=impl_->compact_medium->replay_reservation_bytes();
    }
}

OcrResult Pipeline::analyze(gpu::Image image,std::span<const gpu::Region> masks,unsigned scale,const Cancel& cancel,const Progress& progress,bool curved,const Observation& observe,const DetectionObservation& detect,PipelineTiming* timing,const InkObservation& ink_observe) {
    auto& p=*impl_;const auto started=std::chrono::steady_clock::now();
    struct ClockEnd {ClockRequest& clock;~ClockEnd(){clock.end();}} clock_end{p.clock};
    verified::Transaction transaction{p.cache};
    struct ResultTransaction {Impl& p;verified::Transaction& t;~ResultTransaction(){if(!t.committed)p.recent_results.clear();}} result_transaction{p,transaction};
    if(timing)*timing={};
    const auto opts=AnalyzeOptions::from_env();
    // Spare detector contexts are created between requests, never during one
    // (create_spare_contexts). A creation still in flight finishes before any inference.
    p.detector.adopt_requested_contexts();if(p.proposal)p.proposal->adopt_requested_contexts();
    struct Drain { const Stream& stream;~Drain() { stream.wait(); } } drain{p.stream};
    if(!image.surface || image.width<1 || image.height<1 || image.width>30720 || image.height>30720 ||
        (scale!=1 && scale!=2) || masks.size()>128 || !std::isfinite(image.white_nits) || image.white_nits<=0 || image.white_nits>10000)
        throw std::invalid_argument("Unsupported image or privacy metadata.");
    for(const auto& mask:masks)if(mask.x<0 || mask.y<0 || mask.width<1 || mask.height<1 || mask.x>image.width-mask.width || mask.y>image.height-mask.height)
        throw std::invalid_argument("Privacy mask is outside the source.");

    verified::Bytes authority;verified::u64(authority,p.cache.epoch);verified::string(authority,"OkuRead pipeline v15:atlas-v1.1-small48-doubt050095-medium-tall-fixedW1024-batch8-seam-label-retries-normalized-native-detail-square-labels-spacing-split-lines-vertical-stack-inverted-columns");
    verified::u64(authority,opts.seam_windows_enabled);verified::u64(authority,opts.pack_seam_windows);
    verified::u64(authority,blank_veto_min_width);
    verified::append(authority,&blank_veto_threshold,sizeof(blank_veto_threshold));
    verified::u64(authority,opts.blank_veto);
    verified::u64(authority,opts.retry_batch);verified::u64(authority,!opts.rec_unpadded);
    {const auto& pack=opts.pack;verified::u64(authority,static_cast<std::uint64_t>(pack.gap+1));verified::u64(authority,static_cast<std::uint64_t>(pack.row_crops));verified::u64(authority,static_cast<std::uint64_t>(pack.row_columns));verified::u64(authority,static_cast<std::uint64_t>(pack.dense_crops));verified::u64(authority,pack.medium);verified::u64(authority,pack.small_runs);verified::u64(authority,pack.compact_labels);}
    {const auto& route=opts.route;verified::string(authority,"detector-scale-route-v1");verified::u64(authority,route.enabled);verified::u64(authority,static_cast<std::uint64_t>(route.rule.height));
     verified::u64(authority,static_cast<std::uint64_t>(route.rule.halo));verified::u64(authority,route.rule.tiles);verified::u64(authority,route.rule.tall_tiles);verified::u64(authority,route.rule.mixed);verified::u64(authority,static_cast<std::uint64_t>(route.rule.floor));}
    verified::u64(authority,p.extra_models_enabled);verified::u64(authority,image.width);verified::u64(authority,image.height);verified::u64(authority,image.fp16);
    verified::append(authority,&image.white_nits,sizeof(image.white_nits));verified::u64(authority,scale);verified::u64(authority,curved);
    verified::string(authority,p.proposal?p.proposal->plan_digest():"no-tiny");verified::string(authority,p.small_recognizer?p.small_recognizer->plan_digest():"no-small");
    verified::string(authority,p.detector.plan_digest());verified::string(authority,p.recognizer.plan_digest());verified::append(authority,p.cache.dictionary.data(),32);
    if(p.compact_medium) {
        verified::string(authority,p.compact_medium->plan_digest());
        verified::string(authority,"short-or-full-v2-verify-blanks");
        verified::u64(authority,compact_retries::valid_limit);
        verified::append(authority,&compact_retries::confidence_margin,sizeof(compact_retries::confidence_margin));
    }
    verified::u64(authority,masks.size());for(const auto& m:masks){verified::u64(authority,m.x);verified::u64(authority,m.y);verified::u64(authority,m.width);verified::u64(authority,m.height);}
    verified::Bytes domain;verified::u64(domain,p.cache.epoch);verified::u64(domain,scale);verified::u64(domain,curved);verified::u64(domain,masks.size());
    verified::u64(domain,opts.seam_windows_enabled);verified::u64(domain,opts.pack_seam_windows);
    for(const auto& m:masks){verified::u64(domain,m.x);verified::u64(domain,m.y);verified::u64(domain,m.width);verified::u64(domain,m.height);}
    const auto domain_key=verified::sha(domain);
    if(p.result_domain!=domain_key){p.recent_results.clear();p.result_domain=domain_key;}
    p.cache.begin(authority);
    image.privacy_count=static_cast<int>(masks.size());image.privacy=nullptr;
    if(!masks.empty()) {
        image.privacy=p.privacy.reserve(masks.size());
        check(cudaMemcpyAsync(p.privacy.get(),masks.data(),masks.size_bytes(),cudaMemcpyHostToDevice,p.stream.get()),"upload_privacy_metadata");
    }
    Impl::AnalyzeContext ctx{
        p, image, masks, scale, curved, cancel, progress, observe, detect, ink_observe, timing,
        started, started, authority, opts,
        GpuTiming(timing!=nullptr || opts.diagnostic_trace),
        GpuTiming(opts.profile_oriented_ink),
        {}, {}, {}, {}, {}, {}, {}, {}, false
    };
    if(ctx.cancelled())return ctx.result;
    if(verified::flag(L"OKUREAD_TEST_DETECTOR_SCALE_ONE"))ctx.scale=1;
    p.cache.image(ctx.image,p.stream,(p.proposal || p.small_recognizer)?24:tile_screen({ctx.image.width,ctx.image.height},ctx.scale).size());
    if(ctx.cancelled())return ctx.result;

    const auto trace_replay=[&] {
        if(!verified::flag(L"OKUREAD_TEST_GRAPH_TRACE"))return;
        // Report the same set of engines charged to the replay budget.
        ReplayStats total{};
        for(const auto* model:{&p.detector,&p.recognizer,p.proposal.get(),p.small_recognizer.get(),p.compact_medium.get()}) {
            if(!model)continue;
            const auto stats=model->replay_stats();
            total.captures+=stats.captures;total.replays+=stats.replays;total.plain+=stats.plain;
            total.releases+=stats.releases;total.refused+=stats.refused;
            total.peak_observed_bytes+=stats.peak_observed_bytes;
            total.binds+=stats.binds;total.shortcuts+=stats.shortcuts;
        }
        std::fprintf(stderr,"{\"event\":\"graph_replay_stats\",\"captures\":%llu,\"replays\":%llu,\"plain\":%llu,\"releases\":%llu,\"refused\":%llu,\"reservation_bytes\":%zu,\"peak_observed_bytes\":%llu,\"binds\":%llu,\"shortcuts\":%llu}\n",
            total.captures,total.replays,total.plain,total.releases,total.refused,replay_reservation_bytes(),
            total.peak_observed_bytes,total.binds,total.shortcuts);
    };
    const bool cascade_reuse=p.cache.enabled && (p.proposal || p.small_recognizer);
    const bool result_cache=cascade_reuse && p.cache.source_ready && !observe && !detect && !ink_observe;
    auto retained=p.recent_results.end();
    if(result_cache)retained=std::find_if(p.recent_results.begin(),p.recent_results.end(),[&](const Impl::CachedResult& entry){return entry.source==p.cache.source_identity;});
    if(retained!=p.recent_results.end()){
        ctx.result=retained->result;ctx.result.detector_calls=0;ctx.result.recognizer_calls=0;ctx.result.elapsed_ms=elapsed_ms(started);
        p.cache.token_identity=retained->tokens;
        std::rotate(p.recent_results.begin(),retained,retained+1);transaction.committed=true;
        trace_replay();
        return ctx.result;
    }

    struct RestoreCache {bool& enabled;bool old;~RestoreCache(){enabled=old;}} restore_cache{p.cache.enabled,p.cache.enabled};
    if(cascade_reuse)p.cache.enabled=false;
    if(p.cache.source_ready && verified::flag(L"OKUREAD_TEST_SOURCE_DROP_INFERENCE")){p.cache.detector.clear();p.cache.recognizer.clear();}
    if(opts.probability_evidence){
        if(p.cache.enabled)throw std::logic_error("Probability gate evidence requires fresh inference.");
        check(cudaMemsetAsync(p.probability_counts.reserve(8),0,8*sizeof(int),p.stream.get()),"probability_gate_reset");
        for(auto& buffer:p.probability_regions)buffer.reserve(8192);
    }

    const bool regional_reuse=result_cache && p.cache.image_hasher.spatial_layout();
    Impl::run_detection_stage(ctx,regional_reuse);
    if(ctx.result.cancelled)return ctx.result;
    Impl::run_recognition_stage(ctx,regional_reuse);
    if(ctx.result.cancelled)return ctx.result;
    Impl::run_appearance_stage(ctx);
    if(ctx.result.cancelled)return ctx.result;

    if(opts.probability_evidence){
        std::array<int,8> found{};check(cudaMemcpyAsync(found.data(),p.probability_counts.get(),sizeof(found),cudaMemcpyDeviceToHost,p.stream.get()),"probability_gate_counts");p.stream.wait();
        for(unsigned g=0;g<found.size();++g){
            std::vector<gpu::Region> regions(found[g]<=8192?found[g]:0);
            if(!regions.empty()){check(cudaMemcpyAsync(regions.data(),p.probability_regions[g].get(),regions.size()*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"probability_gate_worklist");p.stream.wait();}
            std::sort(regions.begin(),regions.end(),[](const auto& a,const auto& b){return std::tie(a.y,a.x,a.width,a.height)<std::tie(b.y,b.x,b.width,b.height);});
            if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"probability_gate\",\"threshold\":%.7g,\"count\":%d,\"overflow\":%s,\"metadata_bytes\":%zu,\"regions\":[",probability_thresholds[g],found[g],found[g]>8192?"true":"false",sizeof(int)+regions.size()*sizeof(gpu::Region));
            for(size_t k=0;k<regions.size();++k){const auto r=regions[k];if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"%s[%d,%d,%d,%d]",k?",":"",r.x,r.y,r.x+r.width,r.y+r.height);}if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"]}\n");std::fflush(stdout);
        }
    }
    if(ctx.cancelled())return ctx.result;
    transaction.committed=true;p.cache.previous_work=p.cache.det_new+p.cache.det_hits+p.cache.rec_new+p.cache.rec_hits;p.cache.report();
    trace_replay();
    if(verified::flag(L"OKUREAD_TEST_REQUEST_WARMUP_AFTER_IDLE"))p.warmup_last_request=std::chrono::steady_clock::now();
    if(result_cache){
        if(p.recent_results.size()==8)p.recent_results.pop_back();
        p.recent_results.insert(p.recent_results.begin(),{p.cache.source_identity,p.cache.token_identity,ctx.result});
    }
    if(ctx.result.detector_calls)p.analyzed.store(true,std::memory_order_relaxed);
    ctx.result.elapsed_ms=elapsed_ms(started);
    ctx.result.context_tensor_bytes=p.detector.memory_bytes()+p.medium_bytes()+(p.proposal?p.proposal->memory_bytes():0)+(p.small_recognizer?p.small_recognizer->memory_bytes():0);
    return ctx.result;
}

} // namespace okuread::prototype

// File-fixture feasibility probe only. Probability maps stay in memory and
// only numeric word-index statistics leave this function.
void okuread::prototype::Pipeline::test_coarse_evidence(gpu::Image image,const OcrResult& baseline,std::span<const unsigned> accepted) {
    if(!verified::flag(L"OKUREAD_TEST_COARSE_EVIDENCE"))return;
    auto& p=*impl_;p.stream.wait();
    auto map=p.coarse_probabilities(image);
    const auto calls=static_cast<unsigned>(tile_screen({image.width,image.height},1).size());
    const auto maximum=[&](int x0,int y0,int x1,int y1,float threshold,unsigned& count) {
        float value{};count=0;
        for(int y=std::max(0,y0);y<std::min(image.height,y1);++y)for(int x=std::max(0,x0);x<std::min(image.width,x1);++x) {
            const float v=map[static_cast<size_t>(y)*image.width+x];value=std::max(value,v);count+=v>=threshold;
        }return value;
    };
    for(const float threshold:{.0005F,.05F,.1F,.2F,.3F})for(const int radius:{0,8,16,32,64}) {
        std::vector<gpu::Region> refined;
        size_t area{},all_area{};
        for(const auto& tile:tile_screen({image.width,image.height},2)) {
            const int x0=tile.valid.x/2,y0=tile.valid.y/2,x1=(tile.valid.x+tile.valid.width+1)/2,y1=(tile.valid.y+tile.valid.height+1)/2;
            unsigned count{};(void)maximum(x0-radius,y0-radius,x1+radius,y1+radius,threshold,count);
            all_area+=static_cast<size_t>(tile.valid.width)*tile.valid.height;
            if(count){refined.push_back({x0,y0,x1-x0,y1-y0});area+=static_cast<size_t>(tile.valid.width)*tile.valid.height;}
        }
        unsigned lost{};
        for(const auto index:accepted) {
            const auto b=bounds(baseline.words[index].quad.data());unsigned count{};
            const auto value=maximum(static_cast<int>(std::floor(b.left)),static_cast<int>(std::floor(b.top)),static_cast<int>(std::ceil(b.right)),static_cast<int>(std::ceil(b.bottom)),threshold,count);
            bool covered=false;for(const auto& r:refined)if(b.left<r.x+r.width && b.right>r.x && b.top<r.y+r.height && b.bottom>r.y){covered=true;break;}
            lost+=!covered;
            if(!covered)if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"coarse_lost\",\"index\":%zu,\"threshold\":%.6f,\"radius\":%d}\n",static_cast<size_t>(index),threshold,radius);
            if(radius==0)if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"coarse_word\",\"index\":%zu,\"threshold\":%.6f,\"maximum\":%.6f,\"above\":%u}\n",static_cast<size_t>(index),threshold,value,count);
        }
        if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"coarse_summary\",\"threshold\":%.6f,\"radius\":%d,\"baseline_words\":%zu,\"lost\":%u,\"refined_tiles\":%zu,\"area_fraction\":%.6f,\"coarse_calls\":%u}\n",threshold,radius,accepted.size(),lost,refined.size(),double(area)/double(all_area),calls);
    }
}

void okuread::prototype::Pipeline::test_request_warmup(const Cancel& stop) {
    auto& p=*impl_;p.warmup_active=false;
    if(stop && stop())return;
    if(!verified::flag(L"OKUREAD_TEST_REQUEST_WARMUP"))return;
    const auto now=std::chrono::steady_clock::now();const auto prior=p.warmup_last_request;p.warmup_last_request=now;
    if(verified::flag(L"OKUREAD_TEST_REQUEST_WARMUP_AFTER_IDLE") && prior!=std::chrono::steady_clock::time_point{} && now-prior<std::chrono::seconds(2))return;
    const unsigned count=static_cast<unsigned>(verified::limit(L"OKUREAD_TEST_REQUEST_WARMUP_CALLS",8));
    if(!count)return;p.warmup_active=true;
    if(!p.warmup_begin){check(cudaEventCreate(&p.warmup_begin),"warmup_begin_event");check(cudaEventCreate(&p.warmup_end),"warmup_end_event");}
    check(cudaEventRecord(p.warmup_begin,p.stream.get()),"warmup_begin_record");
    const std::array<std::int64_t,4> shape{1,3,960,960};const auto binding=p.detector.bind(shape,true);
    check(cudaMemsetAsync(binding.input,0,3ULL*960*960*sizeof(float),p.stream.get()),"request_scratch_initialize");
    const auto mode=verified::limit(L"OKUREAD_TEST_CLOCK_LOAD",4);
    if(verified::flag(L"OKUREAD_TEST_CLOCK_EXPERIMENT")) {
        const auto began=std::chrono::steady_clock::now();
        const bool hold=verified::flag(L"OKUREAD_TEST_CLOCK_HOLD");
        const auto bound=verified::limit(L"OKUREAD_TEST_CLOCK_DURATION_MS",hold?10000:500);
        const auto period=hold?verified::limit(L"OKUREAD_TEST_CLOCK_PERIOD_MS",1000):0;
        if(hold){for(unsigned i=0;i<8;++i)p.detector.enqueue(p.stream.get(),7-i);p.stream.wait();}
        unsigned calls=0;std::string rows;
        if(mode==1 && verified::flag(L"OKUREAD_TEST_CLOCK_BURST8")){
            struct Events {std::array<cudaEvent_t,9> values{};~Events(){for(const auto event:values)if(event)cudaEventDestroy(event);}} events;
            for(auto& event:events.values)check(cudaEventCreate(&event),"burst_probe_event_create");
            check(cudaEventRecord(events.values[0],p.stream.get()),"burst_probe_begin");
            for(unsigned i=0;i<8 && (!stop || !stop());++i){p.detector.enqueue(p.stream.get(),7-i);check(cudaEventRecord(events.values[++calls],p.stream.get()),"burst_probe_call");}
            p.stream.wait();const auto ended=GetTickCount64();float total{};
            check(cudaEventElapsedTime(&total,events.values[0],events.values[calls]),"burst_probe_total");
            for(unsigned i=1;i<=calls;++i){float call_ms{},offset{};check(cudaEventElapsedTime(&call_ms,events.values[i-1],events.values[i]),"burst_probe_interval");check(cudaEventElapsedTime(&offset,events.values[0],events.values[i]),"burst_probe_offset");
                rows+=std::format("{{\"event\":\"clock_load\",\"mode\":1,\"burst8\":true,\"timing\":\"cuda_event_enqueue_interval\",\"tick_ms\":{},\"elapsed_ms\":{},\"call_ms\":{}}}\n",ended-static_cast<ULONGLONG>(std::max(0.F,total-offset)),offset,call_ms);
            }
        }else {
        do {
            if(stop && stop())break;
            const auto start=std::chrono::steady_clock::now();
            if(mode==1)p.detector.enqueue(p.stream.get(),2);
            else gpu::ClockLoad(binding.input,3*960*960,mode==3?3:2,p.stream.get());
            p.stream.wait();++calls;
            rows+=std::format("{{\"event\":\"clock_load\",\"mode\":{},\"tick_ms\":{},\"elapsed_ms\":{},\"call_ms\":{}}}\n",mode,GetTickCount64(),elapsed_ms(began),elapsed_ms(start));
            if(mode==4)break;
            if(period && (!stop || !stop()))Sleep(static_cast<DWORD>(period));
        }while(elapsed_ms(began)<bound && calls<100000 && (!stop || !stop()));
        }
        wchar_t path[1024]{};const auto length=GetEnvironmentVariableW(L"OKUREAD_TEST_CLOCK_LOAD_TRACE",path,1024);
        if(length && length<1024){
            const std::wstring name(path);
            if(!installation::is_under_evidence(std::filesystem::path(name)))throw std::invalid_argument("Private clock trace path invalid.");
            std::ofstream trace(std::filesystem::path(name),std::ios::app);trace<<rows;
            if(!trace)throw std::runtime_error("Private clock trace write failed.");
        }

    }else {
    for(unsigned i=0;i<count;++i)p.detector.enqueue(p.stream.get(),count-i-1);
    }
    check(cudaEventRecord(p.warmup_end,p.stream.get()),"warmup_end_record");
    // Same-stream ordering protects scratch output. The caller's normal
    // upload/analysis completion drains the burst; no idle GPU work is added.
}

double okuread::prototype::Pipeline::test_request_warmup_ms() const {
    if(!impl_->warmup_end || !impl_->warmup_active)return 0;
    float ms{};check(cudaEventElapsedTime(&ms,impl_->warmup_begin,impl_->warmup_end),"warmup_elapsed_after_completion");return ms;
}

void okuread::prototype::Pipeline::create_spare_contexts() noexcept {
    impl_->detector.create_requested_contexts();if(impl_->proposal)impl_->proposal->create_requested_contexts();
}

void okuread::prototype::Pipeline::request_wake(const Cancel& stop){
    if(verified::flag(L"OKUREAD_TEST_WAKE_OFF"))return;
    auto& p=*impl_;const auto began=std::chrono::steady_clock::now();
    // A spare context still being created after the previous request finishes
    // here, on the wake thread while the screen is captured, not in the read.
    // The scratch load below can then never overlap that creation.
    p.detector.adopt_requested_contexts();if(p.proposal)p.proposal->adopt_requested_contexts();
    // Posted, never awaited. With the driver's clock request ready the GPU is at
    // full clock within about 20 ms and no scratch inference is needed. The load
    // below remains for a pipeline that has not analysed yet (it also absorbs the
    // slower first inference), while the interface is being prepared, and for
    // drivers without it. OKUREAD_TEST_WAKE_LOAD_KEEP=1 always runs both.
    if(p.clock.begin() && p.analyzed.load(std::memory_order_relaxed) && !verified::flag(L"OKUREAD_TEST_WAKE_LOAD_KEEP"))return;
    const std::array<std::int64_t,4> shape{1,3,960,960};const auto binding=p.detector.bind(shape,true);
    check(cudaMemsetAsync(binding.input,0,3ULL*960*960*sizeof(float),p.stream.get()),"wake_scratch");
    while((!stop || !stop()) && elapsed_ms(began)<1000){p.detector.enqueue(p.stream.get(),0);p.stream.wait();}
    p.stream.wait();
}

void okuread::prototype::Pipeline::prepare_wake(int device) noexcept {try{device_clocks().of(device).prepare();}catch(...){}}
void okuread::prototype::Pipeline::request_wake_without_models() noexcept {
    try{
        if(verified::flag(L"OKUREAD_TEST_WAKE_OFF") || verified::flag(L"OKUREAD_TEST_CLOCK_REQUEST_RESIDENT_ONLY"))return;
        auto& clocks=device_clocks();std::lock_guard lock(clocks.mutex);
        // Only where the interface is ready: this hint never starts a preparation, so a
        // private device cannot be created while the read that follows loads its models.
        for(auto& [device,request]:clocks.requests){(void)device;if(request->state().setup_status==0)(void)request->begin();}
    }catch(...){}
}
okuread::prototype::ClockRequestState okuread::prototype::Pipeline::test_clock_request() const noexcept {return impl_->clock.state();}

std::array<size_t,4> okuread::prototype::Pipeline::model_memory_bytes() const noexcept {const auto& p=*impl_;return {p.detector.memory_bytes(),p.medium_bytes(),p.proposal?p.proposal->memory_bytes():0,p.small_recognizer?p.small_recognizer->memory_bytes():0};}
std::array<okuread::prototype::ModelPlan, 4> okuread::prototype::Pipeline::model_plans() const {
    const auto& p = *impl_;
    auto medium=p.recognizer.model_plan();
    if(p.compact_medium) {
        const auto compact=p.compact_medium->replay_stats();
        medium.plain+=compact.plain;
        medium.replays+=compact.replays;
    }
    return {p.detector.model_plan(), std::move(medium),
            p.proposal ? p.proposal->model_plan() : ModelPlan{},
            p.small_recognizer ? p.small_recognizer->model_plan() : ModelPlan{}};
}

okuread::prototype::ModelPlan okuread::prototype::Pipeline::compact_retry_plan() const {
    return impl_->compact_medium?impl_->compact_medium->model_plan():ModelPlan{};
}

okuread::prototype::CompactRetryStats okuread::prototype::Pipeline::compact_retry_stats() const noexcept {
    return impl_->compact_stats;
}
