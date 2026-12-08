// Detector/recognition/word-span conventions derive from OkuFlow
// src/common/uct_tensorrt.cpp and uct_paddle_processing.cpp at
// c0e33a22bcdd9e711a114d3c155134b36242534d. See pristine provenance/notices.
// Whole-screen tiling, capacity recovery, privacy and source authority are new.
#include "pipeline.hpp"
#include "reading_geometry.hpp"
#include "clock_request.hpp"
#include "proposal_bound.hpp"
#include "recognition_words.hpp"
#include "line_appearance.hpp"
#include "peripheral_ink.hpp"
#include <okuread/prototype/text_style.hpp>
#include "verified_cache.hpp"
#include "detection_merge.hpp"
#include "isolated_desktop.hpp"
#include "paper_cover.hpp"
#include <okuread/display/geometry.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <format>
#include <fstream>
#include <filesystem>
#include <numeric>
#include <map>
#include <mutex>
#include <tuple>
#include <unordered_map>

namespace okuread::prototype {
namespace {
// The worker stdout is a framed binary channel. Private file-app benchmarks
// route experiment diagnostics to stderr; offline JSON stays on stdout.
FILE* diagnostic_output(){return stderr;}
// Blank columns between packed recognizer crops (a multiple of the 8-pixel
// CTC stride); -1 selects the one-crop-per-row layout. Packing is on by
// default since 0.2.17 by the owner's decision: it cuts recognizer calls on
// text-heavy pages. The Small recognizer is row-global, so a packed crop's
// reading depends on its row neighbours; council round 3 measured a few
// changed raw words on nine protected owner pages with labelled accuracy
// unchanged. Only dense Small runs are packed (see PackPolicy).
// OKUREAD_TEST_RECOGNIZER_UNPACKED=1 restores one crop per row.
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
// Private packing-geometry knobs for TUNE-only sweeps (numeric, bounded).
int recognizer_pack_knob(const wchar_t* name,int fallback,int maximum) {
    if(!on_isolated_test_desktop())return fallback;
    wchar_t value[8]{};const auto n=GetEnvironmentVariableW(name,value,8);
    if(!n)return fallback;
    const std::wstring text(value,n<8?n:0);
    if(text.empty() || text.find_first_not_of(L"0123456789")!=text.npos || text.size()>4)throw std::invalid_argument("Private recognizer packing knob is invalid.");
    const int knob=std::stoi(text);if(knob>maximum)throw std::invalid_argument("Private recognizer packing knob is invalid.");
    return knob;
}
// Row columns bound the occupied fraction of a packed row: the recognizer's
// row-wide squeeze-excitation and attention see the blank remainder, and a
// fuller row changed readings on protected owner files. Large Small runs
// (dense pages, where the call count matters) may fill whole rows.
// Shipping policy: only runs of at least dense_crops Small crops are packed.
// Packing shorter runs saved about 6 ms on an ordinary page and lost an
// expected word on a supplied heading (native_runtime_structure_seam_cascade),
// so they keep one crop per row unless a private knob packs them.
struct PackPolicy { int gap{-1},row_crops{},row_columns{640},dense_crops{256};bool medium{},small_runs{}; };
PackPolicy recognizer_pack_policy() {
    PackPolicy policy;policy.gap=recognizer_pack_gap();
    policy.row_crops=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_ROW_CROPS",0,gpu::pack_capacity);
    policy.row_columns=std::max(1,recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_ROW_COLUMNS",640,gpu::pack_width));
    policy.dense_crops=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_DENSE_CROPS",256,32768);
    // TUNE sweep: packing Medium crops (large-text primaries and doubt retries)
    // raised no-label words on thumbnail grids; Small-only packing did not.
    policy.medium=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_MEDIUM",0,1)!=0;
    policy.small_runs=recognizer_pack_knob(L"OKUREAD_TEST_RECOGNIZER_PACK_SMALL_RUNS",0,1)!=0;
    return policy;
}
// Detector scale routing (council round 4, default on). A proposer group
// whose level-0 Tiny components (specks below `floor` aside) are all at least
// `height` source pixels tall runs Medium at scale 1 (a quarter of the
// pixels); groups with any smaller component, half-only groups (no level-0
// evidence) and pages the unchanged scale-2 plan sends to the full-page
// fallback keep scale 2. Thresholds were frozen on TUNE only (see
// ScaleRouteRule). Without the Tiny proposer there is no height evidence and
// the Medium-only path is unchanged.
//
// Routing is OFF by default after the council round 4 review and is enabled
// for measurement with OKUREAD_TEST_DETECTOR_SCALE_ROUTING=1
// (OKUREAD_TEST_DETECTOR_SCALE2_ONLY=1 still forces scale 2). Open before
// adoption: routed tall/oversized groups keep only detections centred in the
// group core, where the scale-2 tiles they replace kept everything in the
// tile; a routed tile's bounding box can overlap another group's slot; no
// test covers a capacity split inside a routed tile; the height is that of a
// connected proposer component, not of a character; and none of the twenty
// protected owner pages is routed at all (every one takes the full-page
// fallback), so they give no evidence for it.
struct RoutePolicy { bool enabled{};ScaleRouteRule rule; };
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
    // Vertically clipped proposer fragments are skipped as evidence; that is
    // safe only while the threshold does not exceed the 48-px tile overlap.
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
    if(verified::flag(L"OKUREAD_TEST_RETRY_BATCH8"))return 8;
    return 8;
}
constexpr size_t maximum_candidates=16384,maximum_words=32768,maximum_text_bytes=2*1024*1024;
// Round 8, decision 0026 amended: the seeded ink masks of one analysis. Fixed
// buffers: one scratch byte per masked box pixel, and the bounded records
// (header, one bit per box pixel, background grid) that are read back.
constexpr size_t maximum_ink_masks=4096,ink_mask_state_bytes=4ULL*1024*1024,ink_mask_output_bytes=2ULL*1024*1024;
// Round 9: the per-pixel fill on paper that is not flat, 3 bytes per masked
// pixel, read back; a word past this budget keeps its background grid.
constexpr size_t ink_fill_packed_bytes=2ULL*1024*1024;
// Words whose band/peripheral ink retries are fitted speculatively in one launch.
constexpr size_t speculative_ink_limit=512;
struct Box { float left{},top{},right{},bottom{}; };
Box bounds(const float* points) {
    Box box{points[0],points[1],points[0],points[1]};
    for(int i=1;i<4;++i) { box.left=std::min(box.left,points[i*2]);box.right=std::max(box.right,points[i*2]);box.top=std::min(box.top,points[i*2+1]);box.bottom=std::max(box.bottom,points[i*2+1]); }
    return box;
}
float area(Box a) { return std::max(0.0F,a.right-a.left)*std::max(0.0F,a.bottom-a.top); }
float intersection(Box a,Box b) { return area({std::max(a.left,b.left),std::max(a.top,b.top),std::min(a.right,b.right),std::min(a.bottom,b.bottom)}); }
float width(const gpu::Quad& q) { return q.ribbon.valid?static_cast<float>(q.ribbon.Width()):std::hypot(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]); }
float height(const gpu::Quad& q) { return q.ribbon.valid?static_cast<float>(q.ribbon.Height()):std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]); }
// cut: the tile borders that clip the observation (seam_cut_* bits); non-zero exactly while clipped.
// tile_ends: the horizontal inner tile edges approached by the observations behind the frame.
struct Candidate {
    gpu::Quad quad;
    bool edge{},recognition_retry{},fragment_retry{},reframed{},clipped{};
    unsigned char cut{};
    DetectionTileEnds tile_ends;
    unsigned seam_group{};
    bool seam_window{};
};
// Spatial buckets limit neighbour comparisons on dense multi-monitor pages.
// Bucket dimensions are an implementation unit, never a display shape rule.
class Index {
public:
    std::vector<size_t> nearby(Box box) const {
        std::vector<size_t> result;
        visit(box,[&](std::uint64_t key) { if(const auto it=buckets_.find(key);it!=buckets_.end())result.insert(result.end(),it->second.begin(),it->second.end()); });
        std::sort(result.begin(),result.end());result.erase(std::unique(result.begin(),result.end()),result.end());return result;
    }
    void add(Box box,size_t index) { visit(box,[&](std::uint64_t key) { buckets_[key].push_back(index); }); }
private:
    template<class Callback> static void visit(Box box,Callback callback) {
        constexpr float cell=128;
        const int x0=static_cast<int>(std::floor(box.left/cell)),x1=static_cast<int>(std::floor(box.right/cell));
        const int y0=static_cast<int>(std::floor(box.top/cell)),y1=static_cast<int>(std::floor(box.bottom/cell));
        if(x1<x0 || y1<y0 || static_cast<std::int64_t>(x1-x0+1)*(y1-y0+1)>16384)throw std::length_error("Text geometry exceeds its spatial bound.");
        for(int y=y0;y<=y1;++y)for(int x=x0;x<=x1;++x)callback((static_cast<std::uint64_t>(static_cast<std::uint32_t>(x))<<32)|static_cast<std::uint32_t>(y));
    }
    std::unordered_map<std::uint64_t,std::vector<size_t>> buckets_;
};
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
// 1: the candidate is a seam piece of the previous line; 2: the reverse.
// Primary detections only: a flat fallback line keeps its own pieces, and its
// recovery read must not grow over a primary word it already overlaps.
int seam_piece(const Candidate& previous,const Candidate& candidate) {
    if(seam_piece_continues_line(previous.quad,previous.edge,candidate.quad,candidate.edge))return 1;
    if(seam_piece_continues_line(candidate.quad,candidate.edge,previous.quad,previous.edge))return 2;
    return 0;
}
void collect(std::vector<Candidate>& output,Index& index,Candidate candidate,bool join_seam_pieces=false) {
    auto box=bounds(candidate.quad.xy);Box search{box.left-4,box.top-4,box.right+4,box.bottom+4};
    for(const auto i:index.nearby(search)) {
        auto& previous=output[i];
        const bool closed_gap=join_seam_pieces &&
            ((previous.edge && !candidate.edge && closed_tile_gap(previous.quad,previous.tile_ends,candidate.quad)) ||
             (candidate.edge && !previous.edge && closed_tile_gap(candidate.quad,candidate.tile_ends,previous.quad)));
        if(compatible_detection_frames(previous.quad,previous.edge,candidate.quad,candidate.edge,!closed_gap)) {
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
void collect_word(std::vector<Word>& output,Index& index,Word word,bool reading_fallback=false) {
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
// One clock request per CUDA device for the life of the process. A pipeline
// is destroyed when its models leave the GPU, and the read that reloads them
// is the one that most needs full clocks, so the request cannot live in it.
struct DeviceClocks {
    std::mutex mutex;std::map<int,std::unique_ptr<ClockRequest>> requests;
    ClockRequest& of(int device) {
        std::lock_guard lock(mutex);
        if(const auto found=requests.find(device);found!=requests.end())return *found->second;
        auto request=std::make_unique<ClockRequest>(device,!verified::flag(L"OKUREAD_TEST_CLOCK_REQUEST_OFF"));
        return *requests.emplace(device,std::move(request)).first->second;
    }
};
DeviceClocks& device_clocks() {static DeviceClocks clocks;return clocks;}
} // namespace

struct Pipeline::Impl {
    verified::State cache;
    struct CachedResult {verified::Digest source,tokens;OcrResult result;};
    std::vector<CachedResult> recent_results;verified::Digest result_domain{};
    Stream stream;
    size_t initial_free{};bool extra_models_enabled{true};
    EngineWorkspace workspace;
    EngineOutputScratch stage_scratch;
    // Every engine's model and plan verification starts before the first
    // engine loads, so CPU hashing overlaps serial GPU loading. The engines
    // consume these; the GPU order, admission and outputs are unchanged.
    struct PrefetchedFiles {
        std::array<std::unique_ptr<EngineFiles>,4> files;
        PrefetchedFiles(const std::filesystem::path& data,int device,const Cancel& cancel,bool proposal,bool routed) {
            if(verified::flag(L"OKUREAD_TEST_SERIAL_ENGINE_FILES"))return;
            files[0]=std::make_unique<EngineFiles>(data,true,cancel);
            files[1]=std::make_unique<EngineFiles>(data,false,cancel);
            if(proposal)files[2]=std::make_unique<EngineFiles>(data,true,cancel,true,false);
            if(routed)files[3]=std::make_unique<EngineFiles>(data,false,cancel,false,true);
            for(auto& entry:files)if(entry)entry->prefetch_plan(device);
        }
        EngineFiles* operator[](size_t index) const noexcept {return files[index].get();}
    } prefetched;
    Engine detector,recognizer;
    std::unique_ptr<Engine> proposal,small_recognizer;
    cudaEvent_t warmup_begin{},warmup_end{};
    std::chrono::steady_clock::time_point warmup_last_request{};bool warmup_active{};
    // Full GPU clocks from the request hint until this read's analysis ends
    // (decision 0023). OKUREAD_TEST_CLOCK_REQUEST_OFF=1 on a private test
    // desktop restores the scratch load of request_wake as the only remedy.
    // The request belongs to the CUDA device and outlives this pipeline.
    ClockRequest& clock;
    // The first inference of a new pipeline is slower, and the scratch load of
    // the first hint absorbs that. It is kept until one analysis has run.
    std::atomic_bool analyzed{};
    std::vector<std::string> dictionary;
    struct DetectorPacket {gpu::DetectionStatus status;gpu::Quad quads[gpu::detection_capacity];};
    struct RecognizerPacket {int counts[gpu::recognition_batch];gpu::Token tokens[gpu::recognition_batch*1024];};
    static_assert(sizeof(DetectorPacket)==24592 && sizeof(RecognizerPacket)==131104);
    DeviceBuffer<DetectorPacket> ahead_detection;
    DeviceBuffer<RecognizerPacket> ahead_recognition;
    std::array<HostBuffer<DetectorPacket>,4> ahead_host_detection;
    std::array<HostBuffer<RecognizerPacket>,4> ahead_host_recognition;
    DeviceBuffer<int> labels,ids,counts,ribbon_offsets;
    DeviceBuffer<DetectorPacket> detector_packet;
    DeviceBuffer<float> scores;
    DeviceBuffer<int> proposal_union,route_heights,route_diagnostic_count;DeviceBuffer<int> probability_counts;std::array<DeviceBuffer<gpu::Region>,8> probability_regions;
    gpu::Component* components() const noexcept { return static_cast<gpu::Component*>(stage_scratch.data()); }
    DeviceBuffer<gpu::Quad> crops,searches;
    DeviceBuffer<gpu::Colors> colors;
    DeviceBuffer<gpu::OrientedFit> fits;
    DeviceBuffer<gpu::Token> tokens;
    DeviceBuffer<gpu::Region> privacy;
    HostBuffer<int> host_counts,host_proposal_counts,host_route_heights;
    // Two sets: detector lookahead queues the next same-shape tile into the
    // other set before the current tile's wait.
    std::array<HostBuffer<DetectorPacket>,2> host_detector_packet;std::array<HostBuffer<int>,2> host_slot_touched;
    std::array<HostBuffer<gpu::SlotBorderRequest>,2> host_slot_requests;std::array<HostBuffer<gpu::AtlasSlotRequest>,2> host_atlas_requests;
    std::array<cudaEvent_t,2> packet_ready{};
    HostBuffer<gpu::Region> host_proposal_regions,host_tall_regions;
    HostBuffer<gpu::Token> host_tokens;
    HostBuffer<gpu::Colors> host_colors;
    HostBuffer<gpu::OrientedFit> host_fits;
    DeviceBuffer<unsigned> fit_mask_pool;
    DeviceBuffer<gpu::InkMaskRequest> ink_mask_requests;
    DeviceBuffer<unsigned char> ink_mask_state,ink_mask_output;
    HostBuffer<unsigned char> host_ink_mask_output;
    DeviceBuffer<unsigned char> ink_fill_packed;
    DeviceBuffer<int> ink_fill_offsets;
    HostBuffer<unsigned char> host_ink_fill_packed;
    HostBuffer<int> host_ink_fill_offsets;
    Impl(const std::filesystem::path& data,int device,const Progress& progress,PipelineSetupTiming* timing,StreamPriority priority,const Cancel& cancel,bool reuse,bool prepare_missing,const EnginePreparation& preparation,size_t residency_budget,bool extra_models):
        stream(priority),
        initial_free([&]{size_t free{},total{};check(cudaMemGetInfo(&free,&total),"mandatory_budget_before");return free;}()),extra_models_enabled(extra_models),
        workspace(stream.get()),stage_scratch(stream.get(),960*960*sizeof(gpu::Component)),
        prefetched(data,device,cancel,extra_models && !verified::flag(L"OKUREAD_TEST_ATLAS_OFF"),extra_models && !verified::flag(L"OKUREAD_TEST_RECOGNIZER_OFF")),
        detector(data,true,device,stream.get(),false,cancel,progress,EnginePrecision::preferred,timing?&timing->engines[0]:nullptr,prepare_missing,preparation,false,false,&workspace,nullptr,prefetched[0]),
        recognizer(data,false,device,stream.get(),false,cancel,progress,EnginePrecision::preferred,timing?&timing->engines[1]:nullptr,prepare_missing,preparation,false,false,&workspace,&stage_scratch,prefetched[1]),
        clock(device_clocks().of(device)) {
        if(cancel())throw std::runtime_error("Model loading cancelled.");
        auto phase=std::chrono::steady_clock::now();dictionary=load_dictionary(data);
        if(timing)timing->dictionary_ms=elapsed_ms(phase);
        phase=std::chrono::steady_clock::now();
        // Prepare the maximum accepted tensors/scratch before OS capture. Warm
        // inference never allocates a new per-call GPU or pinned-host buffer.
        const std::array<std::int64_t,4> det_shape{1,3,960,960},rec_shape{8,3,48,1024};
        (void)detector.bind(det_shape,true);(void)recognizer.bind(rec_shape);
        (void)labels.reserve(960*960);(void)detector_packet.reserve(2);
        (void)ribbon_offsets.reserve(3600);
        for(auto& packet:host_detector_packet)(void)packet.reserve(1);
        (void)crops.reserve(maximum_words);(void)privacy.reserve(128);
        (void)searches.reserve(maximum_words);(void)colors.reserve(maximum_words);(void)fits.reserve(maximum_words);
        (void)host_colors.reserve(maximum_words);(void)host_fits.reserve(maximum_words);
        (void)fit_mask_pool.reserve(gpu::fit_mask_pool_bytes/sizeof(unsigned));
        (void)ink_mask_requests.reserve(maximum_ink_masks);(void)ink_mask_state.reserve(ink_mask_state_bytes);
        (void)ink_mask_output.reserve(ink_mask_output_bytes);(void)host_ink_mask_output.reserve(ink_mask_output_bytes);
        (void)ink_fill_packed.reserve(ink_fill_packed_bytes);
        (void)ink_fill_offsets.reserve(maximum_ink_masks);(void)host_ink_fill_offsets.reserve(maximum_ink_masks);(void)host_ink_fill_packed.reserve(ink_fill_packed_bytes);
        (void)ids.reserve(8*1024);(void)scores.reserve(8*1024);(void)tokens.reserve(8*1024);(void)counts.reserve(2*gpu::pack_capacity);
        (void)host_tokens.reserve(8*1024);(void)host_counts.reserve(2*gpu::pack_capacity); // Packed calls need two counts per slot; no growth inside a warm read.
        if(verified::flag(L"OKUREAD_TEST_ENQUEUE_AHEAD")) {
            ahead_detection.reserve(4);ahead_recognition.reserve(4);
            check(cudaMemsetAsync(ahead_detection.get(),0,ahead_detection.bytes(),stream.get()),"ahead_initialize_detection");
            check(cudaMemsetAsync(ahead_recognition.get(),0,ahead_recognition.bytes(),stream.get()),"ahead_initialize_recognition");
            for(auto& slot:ahead_host_detection)slot.reserve(1);
            for(auto& slot:ahead_host_recognition)slot.reserve(1);
            stream.wait();
        }
        // Mandatory Medium engines and their maximum tensors are resident first.
        size_t optional_before{},optional_total{};
        check(cudaMemGetInfo(&optional_before,&optional_total),"optional_budget_before");
        size_t admitted=initial_free>optional_before?initial_free-optional_before:0;
        const auto optional=[&](bool tiny,std::unique_ptr<Engine>& target){
            if(cancel())throw std::runtime_error("Model loading cancelled.");
            // Sharing scratch lowers the allocation, but admitting Small at
            // these caps changes which recognizer reads the page.
            const bool preserve_medium_route=!tiny && residency_budget<=640ULL*1024*1024;
            if(!extra_models_enabled || preserve_medium_route || verified::flag(tiny?L"OKUREAD_TEST_ATLAS_OFF":L"OKUREAD_TEST_RECOGNIZER_OFF")){if(preparation)preparation(tiny,PreparationPhase::ready);return;}
            try {
                struct OptionalAllocation {bool old=optional_model_allocation;OptionalAllocation(){optional_model_allocation=true;}~OptionalAllocation(){optional_model_allocation=old;}} allocation_scope;
                auto engine=std::make_unique<Engine>(data,tiny,device,stream.get(),false,cancel,Progress{[](const std::string&){}},EnginePrecision::preferred,nullptr,prepare_missing,[&](bool d,PreparationPhase phase){if(preparation && phase!=PreparationPhase::ready)preparation(d,phase);},tiny,!tiny,&workspace,tiny?nullptr:&stage_scratch,prefetched[tiny?2:3]);
                if(tiny)(void)engine->bind(det_shape,true);else (void)engine->bind(rec_shape);
                size_t free{},total{};check(cudaMemGetInfo(&free,&total),"optional_budget_after");
                const auto charge=(optional_before>free?optional_before-free:0)+engine->replay_reservation_bytes();
                if(admitted+charge<=residency_budget && free>=640ULL*1024*1024){admitted+=charge;optional_before=free;target=std::move(engine);}
            } catch(const std::exception&) {
                // Optional accelerators never turn a usable Medium read into an error.
                stream.wait();
            }
            if(cancel())throw std::runtime_error("Model loading cancelled.");
            if(preparation)preparation(tiny,PreparationPhase::ready);
        };
        optional(true,proposal);optional(false,small_recognizer);
        (void)host_proposal_counts.reserve(2);
        for(int b=0;b<2;++b){(void)host_slot_touched[b].reserve(gpu::slot_border_capacity);(void)host_slot_requests[b].reserve(gpu::slot_border_capacity);
            (void)host_atlas_requests[b].reserve(gpu::slot_border_capacity);check(cudaEventCreateWithFlags(&packet_ready[b],cudaEventDisableTiming|cudaEventBlockingSync),"create_packet_event");}
        (void)host_proposal_regions.reserve(8192);(void)host_tall_regions.reserve(8192);
        (void)host_route_heights.reserve(240*135); // 32-px route cells of a 7680x4320 screen; larger screens grow once.
        verified::Bytes dict;for(const auto& value:dictionary)verified::string(dict,value);cache.dictionary=verified::sha(dict);
        // Itemized allocated CUDA buffers plus engine-reported context/tensors.
        // This is not a device-global delta or an exclusive process measurement.
        size_t known=detector.memory_bytes()+recognizer.memory_bytes()+(proposal?proposal->memory_bytes():0)+(small_recognizer?small_recognizer->memory_bytes():0);
        known+=ahead_detection.bytes()+ahead_recognition.bytes();
        known+=labels.bytes()+detector_packet.bytes()+ribbon_offsets.bytes()+crops.bytes()+privacy.bytes()+searches.bytes()+colors.bytes()+fits.bytes()+ids.bytes()+scores.bytes()+tokens.bytes()+counts.bytes();
        // Reserve optional graph metadata before verified-cache admission.
        // This is a policy charge, separate from allocated context/tensors.
        cache.configure(known+detector.replay_reservation_bytes()+recognizer.replay_reservation_bytes()+(small_recognizer?small_recognizer->replay_reservation_bytes():0)+(proposal?proposal->replay_reservation_bytes():0),reuse);


        prefetched.files={};
        if(timing)timing->buffers_ms=elapsed_ms(phase);
    }
    std::vector<float> coarse_probabilities(gpu::Image image,const Cancel& cancel={}) {
    if(static_cast<size_t>(image.width)*image.height>64ULL*1024*1024)throw std::length_error("Private coarse map exceeds its fixture bound.");
    std::vector<float> map(static_cast<size_t>(image.width)*image.height,0.F);

    const auto tiles=tile_screen({image.width,image.height},1);unsigned coarse_index{};
    for(const auto& tile:tiles) {
        if(cancel && cancel())throw std::runtime_error("Private coarse refinement cancelled.");
        const std::array<std::int64_t,4> shape{1,3,tile.scaled.height,tile.scaled.width};
        const auto binding=detector.bind(shape);
        gpu::Normalize(image,{{tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height},1},binding.input,tile.scaled.width,tile.scaled.height,stream.get());
        check(cudaGetLastError(),"coarse_normalize");detector.enqueue(stream.get(),std::min(2U,static_cast<unsigned>(tiles.size())-++coarse_index));
        const int h=static_cast<int>(binding.output_shape[2]),w=static_cast<int>(binding.output_shape[3]);
        std::vector<float> probabilities(static_cast<size_t>(w)*h);
        check(cudaMemcpyAsync(probabilities.data(),binding.output,probabilities.size()*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"coarse_fixture_probabilities");stream.wait();
        for(int y=0;y<tile.valid.height;++y)for(int x=0;x<tile.valid.width;++x) {
            const int mx=x*w/tile.scaled.width,my=y*h/tile.scaled.height;
            auto& value=map[static_cast<size_t>(y+tile.valid.y)*image.width+x+tile.valid.x];
            const auto probability=probabilities[static_cast<size_t>(my)*w+mx];
            if(!std::isfinite(probability) || probability<0 || probability>1)throw std::runtime_error("Private coarse probability is invalid.");
            value=std::max(value,probability);
        }
    }
        return map;
    }
    ~Impl() { stream.wait();for(const auto event:packet_ready)if(event)check(cudaEventDestroy(event),"destroy_packet_event");if(warmup_begin)check(cudaEventDestroy(warmup_begin),"warmup_release_begin");if(warmup_end)check(cudaEventDestroy(warmup_end),"warmup_release_end"); }
};
Pipeline::Pipeline(const std::filesystem::path& data,int device,const Progress& progress,PipelineSetupTiming* timing,StreamPriority priority,const Cancel& cancel,bool reuse,bool prepare_missing,const EnginePreparation& preparation,size_t residency_budget,bool extra_models)
    :impl_(std::make_unique<Impl>(data,device,progress,timing,priority,cancel?cancel:Cancel{[]{return false;}},reuse,prepare_missing,preparation,residency_budget,extra_models && !verified::flag(L"OKUREAD_TEST_EXTRA_MODELS_OFF"))) { }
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
size_t Pipeline::replay_reservation_bytes() const noexcept {return impl_->detector.replay_reservation_bytes()+impl_->recognizer.replay_reservation_bytes()+(impl_->small_recognizer?impl_->small_recognizer->replay_reservation_bytes():0)+(impl_->proposal?impl_->proposal->replay_reservation_bytes():0);}
void Pipeline::disable_replay_before_inference(){impl_->detector.disable_replay_before_inference();impl_->recognizer.disable_replay_before_inference();if(impl_->small_recognizer)impl_->small_recognizer->disable_replay_before_inference();if(impl_->proposal)impl_->proposal->disable_replay_before_inference();}
OcrResult Pipeline::analyze(gpu::Image image,std::span<const gpu::Region> masks,unsigned scale,const Cancel& cancel,const Progress& progress,bool curved,const Observation& observe,const DetectionObservation& detect,PipelineTiming* timing,const InkObservation& ink_observe) {
    auto& p=*impl_;const auto started=std::chrono::steady_clock::now();OcrResult result;
    struct ClockEnd {ClockRequest& clock;~ClockEnd(){clock.end();}} clock_end{p.clock};
    verified::Transaction transaction{p.cache};
    struct ResultTransaction {Impl& p;verified::Transaction& t;~ResultTransaction(){if(!t.committed)p.recent_results.clear();}} result_transaction{p,transaction};
    auto phase=started;
    const auto mark=[&](double PipelineTiming::* field){if(timing){timing->*field=elapsed_ms(phase);phase=std::chrono::steady_clock::now();}};
    if(timing)*timing={};
    const bool diagnostic_trace=verified::flag(L"OKUREAD_TEST_PIPELINE_DIAGNOSTICS") || verified::flag(L"OKUREAD_TEST_CASCADE_EVIDENCE");
    struct GpuTiming {
        std::array<cudaEvent_t,12> events{};
        explicit GpuTiming(bool enabled){if(enabled)for(auto& event:events)check(cudaEventCreate(&event),"create_profile_event");}
        ~GpuTiming(){for(const auto event:events)if(event)check(cudaEventDestroy(event),"destroy_profile_event");}
    } gpu_timing(timing!=nullptr || diagnostic_trace);
    const bool profile_oriented_ink=verified::flag(L"OKUREAD_TEST_ORIENTED_INK_TIMING");
    GpuTiming ink_timing(profile_oriented_ink);
    // Spare detector contexts are created between requests, never during one
    // (create_spare_contexts). A creation still in flight finishes before any inference.
    p.detector.adopt_requested_contexts();if(p.proposal)p.proposal->adopt_requested_contexts();
    struct Drain { const Stream& stream;~Drain() { stream.wait(); } } drain{p.stream};
    if(!image.surface || image.width<1 || image.height<1 || image.width>30720 || image.height>30720 ||
        (scale!=1 && scale!=2) || masks.size()>128 || !std::isfinite(image.white_nits) || image.white_nits<=0 || image.white_nits>10000)
        throw std::invalid_argument("Unsupported image or privacy metadata.");
    for(const auto& mask:masks)if(mask.x<0 || mask.y<0 || mask.width<1 || mask.height<1 || mask.x>image.width-mask.width || mask.y>image.height-mask.height)
        throw std::invalid_argument("Privacy mask is outside the source.");
    verified::Bytes authority;verified::u64(authority,p.cache.epoch);verified::string(authority,"OkuRead pipeline v3:atlas-v1.1-small48-doubt050095-medium-tall-fixedW1024-batch8-seam");
    const bool seam_windows_enabled=!verified::flag(L"OKUREAD_TEST_NO_SEAM_WINDOWS");
    const bool pack_seam_windows=!verified::flag(L"OKUREAD_TEST_SEAM_WINDOWS_APART");
    verified::u64(authority,seam_windows_enabled);verified::u64(authority,pack_seam_windows);
    // Long rectified windows include line-like background on the menu fixtures.
    // Preserve Medium recovery on shorter windows, even after an empty Small pass.
    constexpr int blank_veto_min_width=512;
    constexpr float blank_veto_threshold=0.35F;
    const bool blank_veto=!verified::flag(L"OKUREAD_TEST_DISABLE_BLANK_VETO");
    const bool audit_blanks=verified::flag(L"OKUREAD_TEST_AUDIT_BLANK_VETO");
    verified::u64(authority,blank_veto_min_width);
    verified::append(authority,&blank_veto_threshold,sizeof(blank_veto_threshold));
    verified::u64(authority,blank_veto);
    verified::u64(authority,retry_batch_policy());verified::u64(authority,!verified::flag(L"OKUREAD_TEST_REC_UNPADDED"));
    {const auto pack=recognizer_pack_policy();verified::u64(authority,static_cast<std::uint64_t>(pack.gap+1));verified::u64(authority,static_cast<std::uint64_t>(pack.row_crops));verified::u64(authority,static_cast<std::uint64_t>(pack.row_columns));verified::u64(authority,static_cast<std::uint64_t>(pack.dense_crops));verified::u64(authority,pack.medium);verified::u64(authority,pack.small_runs);}
    {const auto route=detector_route_policy();verified::string(authority,"detector-scale-route-v1");verified::u64(authority,route.enabled);verified::u64(authority,static_cast<std::uint64_t>(route.rule.height));
     verified::u64(authority,static_cast<std::uint64_t>(route.rule.halo));verified::u64(authority,route.rule.tiles);verified::u64(authority,route.rule.tall_tiles);verified::u64(authority,route.rule.mixed);verified::u64(authority,static_cast<std::uint64_t>(route.rule.floor));}
    verified::u64(authority,p.extra_models_enabled);verified::u64(authority,image.width);verified::u64(authority,image.height);verified::u64(authority,image.fp16);
    verified::append(authority,&image.white_nits,sizeof(image.white_nits));verified::u64(authority,scale);verified::u64(authority,curved);
    verified::string(authority,p.proposal?p.proposal->plan_digest():"no-tiny");verified::string(authority,p.small_recognizer?p.small_recognizer->plan_digest():"no-small");
    verified::string(authority,p.detector.plan_digest());verified::string(authority,p.recognizer.plan_digest());verified::append(authority,p.cache.dictionary.data(),32);
    verified::u64(authority,masks.size());for(const auto& m:masks){verified::u64(authority,m.x);verified::u64(authority,m.y);verified::u64(authority,m.width);verified::u64(authority,m.height);}
    // Full fingerprints bind dimensions and color metadata independently per
    // monitor. Keep a bounded set across alternating sources, while a policy,
    // privacy or session change purges every retained reading result.
    verified::Bytes domain;verified::u64(domain,p.cache.epoch);verified::u64(domain,scale);verified::u64(domain,curved);verified::u64(domain,masks.size());
    verified::u64(domain,seam_windows_enabled);verified::u64(domain,pack_seam_windows);
    for(const auto& m:masks){verified::u64(domain,m.x);verified::u64(domain,m.y);verified::u64(domain,m.width);verified::u64(domain,m.height);}
    const auto domain_key=verified::sha(domain);
    if(p.result_domain!=domain_key){p.recent_results.clear();p.result_domain=domain_key;}
    p.cache.begin(authority);
    image.privacy_count=static_cast<int>(masks.size());image.privacy=nullptr;
    if(!masks.empty()) {
        image.privacy=p.privacy.reserve(masks.size());
        check(cudaMemcpyAsync(p.privacy.get(),masks.data(),masks.size_bytes(),cudaMemcpyHostToDevice,p.stream.get()),"upload_privacy_metadata");
    }
    const auto cancelled=[&] { if(cancel()) { result.cancelled=true;result.complete=false;result.words.clear();return true; }return false; };
    if(cancelled())return result;
    if(verified::flag(L"OKUREAD_TEST_DETECTOR_SCALE_ONE"))scale=1;
    p.cache.image(image,p.stream,(p.proposal || p.small_recognizer)?24:tile_screen({image.width,image.height},scale).size());
    if(cancelled())return result;
    const bool cascade_reuse=p.cache.enabled && (p.proposal || p.small_recognizer);
    const bool result_cache=cascade_reuse && p.cache.source_ready && !observe && !detect && !ink_observe;
    auto retained=p.recent_results.end();
    if(result_cache)retained=std::find_if(p.recent_results.begin(),p.recent_results.end(),[&](const Impl::CachedResult& entry){return entry.source==p.cache.source_identity;});
    if(retained!=p.recent_results.end()){
        result=retained->result;result.detector_calls=0;result.recognizer_calls=0;result.elapsed_ms=elapsed_ms(started);
        p.cache.token_identity=retained->tokens;
        std::rotate(p.recent_results.begin(),retained,retained+1);transaction.committed=true;
    if(verified::flag(L"OKUREAD_TEST_GRAPH_TRACE")) {
        const auto a=p.detector.replay_stats(),b=p.recognizer.replay_stats();
        std::fprintf(stderr,"{\"event\":\"graph_replay_stats\",\"captures\":%llu,\"replays\":%llu,\"plain\":%llu,\"releases\":%llu,\"refused\":%llu,\"reservation_bytes\":%zu,\"peak_observed_bytes\":%llu,\"binds\":%llu,\"shortcuts\":%llu}\n",
            static_cast<unsigned long long>(a.captures+b.captures),static_cast<unsigned long long>(a.replays+b.replays),
            static_cast<unsigned long long>(a.plain+b.plain),static_cast<unsigned long long>(a.releases+b.releases),
            static_cast<unsigned long long>(a.refused+b.refused),replay_reservation_bytes(),
            static_cast<unsigned long long>(a.peak_observed_bytes+b.peak_observed_bytes),
            static_cast<unsigned long long>(a.binds+b.binds),static_cast<unsigned long long>(a.shortcuts+b.shortcuts));
    }
        return result;
    }
    struct RestoreCache {bool& enabled;bool old;~RestoreCache(){enabled=old;}} restore_cache{p.cache.enabled,p.cache.enabled};
    if(cascade_reuse)p.cache.enabled=false;
    if(p.cache.source_ready && verified::flag(L"OKUREAD_TEST_SOURCE_DROP_INFERENCE")){p.cache.detector.clear();p.cache.recognizer.clear();}
    const bool probability_evidence=verified::flag(L"OKUREAD_TEST_PROBABILITY_GATE_EVIDENCE");
    constexpr std::array<float,8> probability_thresholds{.00001F,.0001F,.0005F,.005F,.05F,.1F,.2F,.3F};
    if(probability_evidence){
        if(p.cache.enabled)throw std::logic_error("Probability gate evidence requires fresh inference.");
        check(cudaMemsetAsync(p.probability_counts.reserve(8),0,8*sizeof(int),p.stream.get()),"probability_gate_reset");
        for(auto& buffer:p.probability_regions)buffer.reserve(8192);
    }
    struct Slot { gpu::Region source,core,atlas;int scale{2}; };
    // routed: an original scale-1 lattice tile run for scale-routed groups.
    struct Work { gpu::DetectorRegion region;int padded_w{},padded_h{},depth{};std::vector<Slot> slots;gpu::Region owner{};bool routed{}; };
    std::deque<Work> work;
    for(const auto& tile:tile_screen({image.width,image.height},scale))work.push_back({{{tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height},static_cast<int>(scale)},tile.scaled.width,tile.scaled.height,0});
    const bool cascade=bool(p.proposal) && scale==2;
    const bool region_guard=cascade;
    const bool half_guard=region_guard;
    const bool skip_only=verified::flag(L"OKUREAD_TEST_TILE_SKIP");
    const bool lattice=verified::flag(L"OKUREAD_TEST_CASCADE_V2");
    const bool self_check=verified::flag(L"OKUREAD_TEST_CASCADE_V3");
    const bool fast_detector_post=!verified::flag(L"OKUREAD_TEST_LEGACY_DETECTOR_POST");
    const auto original_work=work;unsigned crop_reruns{};
    std::vector<bool> full_selected(original_work.size());
    const auto cover_full=[&](gpu::Region b){for(size_t i=0;i<original_work.size();++i){const auto r=original_work[i].region.scaled;
        if(2*b.x<r.x+r.width && 2*(b.x+b.width)>r.x && 2*b.y<r.y+r.height && 2*(b.y+b.height)>r.y)full_selected[i]=true;}};
    const auto full_owns=[&](float x,float y){for(size_t i=0;i<original_work.size();++i)if(full_selected[i]){const auto r=original_work[i].region.scaled;
        if(2*x>=r.x && 2*y>=r.y && 2*x<r.x+r.width && 2*y<r.y+r.height)return true;}return false;};
    std::vector<gpu::Region> guarded_components;
    auto route=detector_route_policy();route.enabled=route.enabled && region_guard;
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
    if(cascade){
        if(region_guard && (skip_only || lattice || self_check))throw std::logic_error("Region guards require the untrimmed atlas cascade.");
        if(scale!=2 || !p.proposal)throw std::logic_error("Cascade requires private fresh Medium-2.");
        const auto proposal_started=std::chrono::steady_clock::now();
        constexpr int capacity=8192;
        // Region prefixes read with their counts (32 KiB and 8 KiB pinned
        // copies); longer lists finish with a second copy and wait.
        constexpr int proposal_readback_prefix=2048,tall_readback_prefix=512;
        auto* count=p.probability_counts.reserve(2);auto* regions=p.probability_regions[0].reserve(capacity);
        check(cudaMemsetAsync(count,0,sizeof(int),p.stream.get()),"proposal_reset");
        const float threshold=.1F;
        std::vector<gpu::Region> rects;size_t main_rect_count{};int n{};
        using namespace proposal_geometry;
        bool bound_fired=false;
        const bool check_bound=verified::flag(L"OKUREAD_TEST_PROPOSAL_BOUND_CHECK");
        const bool serial_tall=verified::flag(L"OKUREAD_TEST_SERIAL_TALL");
        const int tall_capacity=int(verified::limit(L"OKUREAD_TEST_TALL_LEVEL_CAPACITY",capacity));
        if(route.enabled){const size_t cells=size_t(route_columns)*route_rows;route_heights=p.route_heights.reserve(cells);
            check(cudaMemsetAsync(route_heights,0x7f,cells*sizeof(int),p.stream.get()),"route_heights_reset");}
        for(int level=0;level<(skip_only?3:half_guard?2:1);++level){
            const int divisor=1<<level;
            unsigned calls{};
            bool serial=serial_tall;
            bool level_handled=false;
            const size_t guarded_begin=guarded_components.size();const unsigned level_tiny_begin=tiny_calls;
            for(;;){
            check(cudaMemsetAsync(count,0,2*sizeof(int),p.stream.get()),"proposal_level_reset");
            for(const auto& tile:tile_screen({(image.width+divisor-1)/divisor,(image.height+divisor-1)/divisor},1)){
                if(cancelled())return result;
                const std::array<std::int64_t,4> shape{1,3,tile.scaled.height,tile.scaled.width};const auto binding=p.proposal->bind(shape);
                gpu::DetectorRegion region{{tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height},1};
                gpu::Normalize(image,region,binding.input,tile.scaled.width,tile.scaled.height,p.stream.get(),divisor);
                p.proposal->enqueue(p.stream.get(),2);++tiny_calls;++calls;
                gpu::ProbabilityGate(binding.output,int(binding.output_shape[3]),int(binding.output_shape[2]),tile.scaled.width,tile.scaled.height,region,threshold,count,regions,capacity,p.stream.get());
                check(cudaGetLastError(),"proposal_cells");
                if(region_guard && level==0){
                    const int mw=int(binding.output_shape[3]),mh=int(binding.output_shape[2]);
                    auto* tall_count=count+1;if(serial)check(cudaMemsetAsync(tall_count,0,sizeof(int),p.stream.get()),"tall_reset");
                    gpu::TallComponents(binding.output,mw,mh,tile.scaled.width,tile.scaled.height,region,threshold,halo,p.labels.reserve(mw*mh),reinterpret_cast<gpu::Region*>(p.components()),tall_count,p.probability_regions[1].reserve(capacity),serial?capacity:tall_capacity,p.stream.get());
                    // Same stream and scratch: the heights read this tile's labels before the next tile reuses them.
                    if(route.enabled)gpu::ProposalHeights(p.labels.get(),reinterpret_cast<const gpu::Region*>(p.components()),mw,mh,tile.scaled.width,tile.scaled.height,region,image.height,route_columns,route_rows,route.rule.floor,route_heights,p.stream.get());
                    // Private calibration rows: every level-0 component's source box (numeric only; extra waits).
                    if(route_components && !serial){
                        auto* diagnostic_count=p.route_diagnostic_count.reserve(1);auto* boxes=p.probability_regions[2].reserve(capacity);
                        check(cudaMemsetAsync(diagnostic_count,0,sizeof(int),p.stream.get()),"route_component_reset");
                        gpu::TallComponents(binding.output,mw,mh,tile.scaled.width,tile.scaled.height,region,threshold,0,p.labels.get(),reinterpret_cast<gpu::Region*>(p.components()),diagnostic_count,boxes,capacity,p.stream.get());
                        int cn{};check(cudaMemcpyAsync(&cn,diagnostic_count,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"route_component_count");p.stream.wait();
                        std::vector<gpu::Region> cs(size_t(std::clamp(cn,0,capacity)));
                        if(!cs.empty()){check(cudaMemcpyAsync(cs.data(),boxes,cs.size()*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"route_component_boxes");p.stream.wait();}
                        for(const auto& c:cs)std::fprintf(diagnostic_output(),"{\"event\":\"route_component\",\"box\":[%d,%d,%d,%d],\"tile\":[%d,%d,%d,%d]}\n",c.x,c.y,c.width,c.height,tile.valid.x,tile.valid.y,tile.valid.width,tile.valid.height);
                    }
                    if(serial){int tn{};check(cudaMemcpyAsync(&tn,tall_count,sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"tall_count");p.stream.wait();
                    if(tn<0 || tn>capacity){cascade_fallback=true;break;}
                    else if(tn){std::vector<gpu::Region> ts(tn);check(cudaMemcpyAsync(ts.data(),p.probability_regions[1].get(),tn*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"tall_metadata");p.stream.wait();guarded_components.insert(guarded_components.end(),ts.begin(),ts.end());}}
                }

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
                const int tn=host_counts[1];
                // The bounded shared list can overflow even when each tile fits.
                // Replay this level with the original per-tile collector; never
                // truncate guards or turn a benign aggregate overflow into fallback.
                if(tn<0 || tn>tall_capacity){
                    serial=true;guarded_components.resize(guarded_begin);tiny_replay_calls+=calls;tiny_calls=level_tiny_begin;calls=0;
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"tall_level_recovery\"}\n");
                    continue;
                }
                const int found=host_counts[0];
                if(found<0 || found>capacity){cascade_fallback=true;level_handled=true;break;}
                bool remainder=false;
                if(tn>tall_prefix){check(cudaMemcpyAsync(host_tall+tall_prefix,p.probability_regions[1].get()+tall_prefix,size_t(tn-tall_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"tall_level_metadata");remainder=true;}
                if(found>cell_prefix){check(cudaMemcpyAsync(host_cells+cell_prefix,regions+cell_prefix,size_t(found-cell_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_metadata");remainder=true;}
                if(remainder)p.stream.wait();
                if(tn)guarded_components.insert(guarded_components.end(),host_tall,host_tall+tn);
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
                if(found<0 || found>capacity){cascade_fallback=true;break;}
                if(found>cell_prefix){check(cudaMemcpyAsync(host_cells+cell_prefix,regions+cell_prefix,size_t(found-cell_prefix)*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"proposal_metadata");p.stream.wait();}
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
        const unsigned milli=GetEnvironmentVariableW(L"OKUREAD_TEST_COARSE_THRESHOLD_MILLI",nullptr,0)?static_cast<unsigned>(verified::limit(L"OKUREAD_TEST_COARSE_THRESHOLD_MILLI",300)):50U;
        const unsigned micro=GetEnvironmentVariableW(L"OKUREAD_TEST_COARSE_THRESHOLD_MICRO",nullptr,0)?static_cast<unsigned>(verified::limit(L"OKUREAD_TEST_COARSE_THRESHOLD_MICRO",300000)):milli*1000;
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
    std::vector<Candidate> candidates,flat_fallbacks;Index candidate_index,fallback_index;std::vector<Box> unsupported;
    // The refused curves of observations a tile border clipped (a subset of `unsupported`).
    std::vector<Box> cut_unsupported;
    // Rectangle of every detection whose curve hypothesis asked for a flat
    // retry. A merged fallback line is also judged against these pieces.
    std::vector<Box> retry_sources;
    const bool ahead=verified::flag(L"OKUREAD_TEST_ENQUEUE_AHEAD") && !p.cache.enabled && !timing && !cascade;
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
        for(const auto& c:atlas_candidates)if(!owned(bounds(c.quad.xy)))collect(candidates,candidate_index,c,true);
        for(const auto& c:atlas_flat)if(!owned(bounds(c.quad.xy)))collect(flat_fallbacks,fallback_index,c);
        std::erase_if(unsupported,owned);std::erase_if(retry_sources,owned);atlas_candidates.clear();atlas_flat.clear();atlas_filtered=true;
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
    const auto same_tile=[](const Work& a,const Work& b){
        const auto same_region=[](gpu::Region l,gpu::Region r){return l.x==r.x && l.y==r.y && l.width==r.width && l.height==r.height;};
        if(!same_region(a.region.scaled,b.region.scaled) || a.region.scale!=b.region.scale || a.padded_w!=b.padded_w || a.padded_h!=b.padded_h ||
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
        const int b=next_buffer;next_buffer^=1;
        if(item.slots.empty())gpu::Normalize(image,item.region,binding.input,item.padded_w,item.padded_h,p.stream.get());
        else{check(cudaMemsetAsync(binding.input,0,3ULL*item.padded_w*item.padded_h*sizeof(float),p.stream.get()),"atlas_clear");pack_atlas(item,binding.input,b);}
        check(cudaGetLastError(),"detector_preprocess");
        unsigned next_same{};for(size_t k=1;k<work.size();++k){const auto& next=work[k];if(next.padded_h!=item.padded_h || next.padded_w!=item.padded_w || next_same==2)break;++next_same;}
        p.detector.enqueue(p.stream.get(),next_same);
        queue_detection(item,binding,b,region_guard && !cascade_fallback && !item.slots.empty(),nullptr,nullptr);
        lookahead={item,b,true};++lookahead_tiles;
    };
    while(!work.empty()) {
        if(cancelled())return result;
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
        if(p.cache.enabled){
            auto descriptor=authority;verified::string(descriptor,"detector-local-status-quads-v1");
            for(auto d:shape)verified::u64(descriptor,d);verified::u64(descriptor,roi.width);verified::u64(descriptor,roi.height);
            auto source_descriptor=descriptor;verified::string(source_descriptor,"source-to-detector-preprocess-v1");
            verified::u64(source_descriptor,roi.x);verified::u64(source_descriptor,roi.y);verified::u64(source_descriptor,current.region.scale);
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
            if(cancelled())return result;
            detector_hit=p.cache.detector.get(detector_key,detector_payload);
        }
        if(ahead) {
            const auto same=[&](const Work& a,const Work& b){return a.region.scaled.x==b.region.scaled.x && a.region.scaled.y==b.region.scaled.y && a.region.scaled.width==b.region.scaled.width && a.region.scaled.height==b.region.scaled.height && a.region.scale==b.region.scale && a.depth==b.depth;};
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
        if(ahead && cancelled())return result;
        if(ahead && !detector_hit && result.detector_calls>=4096)throw std::length_error("Private ahead detector work exceeded its bound.");
        if(!detector_hit && !detector_prepared && !prefetched)prepare_detector();
        if(detector_hit && !detector_prepared && !ahead)++p.cache.det_preprocess_skipped;
        if(detector_hit && verified::flag(L"OKUREAD_TEST_CACHE_TRUNCATE"))detector_payload.resize(1);
        const bool batch_slot_borders=fast_detector_post && !detector_hit && region_guard && !cascade_fallback && !current.slots.empty() && current.slots.size()<=static_cast<size_t>(gpu::slot_border_capacity);
        if(detector_hit && detector_payload.empty() && ahead) {
            // Status already copied; recursion below handles overflow.
        }else if(detector_hit){
            if(detector_payload.size()<sizeof(gpu::DetectionStatus))throw std::runtime_error("Truncated cached detector status.");
            std::memcpy(&host_packet->status,detector_payload.data(),sizeof(gpu::DetectionStatus));
            const int n=host_packet->status.eligible;
            if(n<0||n>gpu::detection_capacity||detector_payload.size()!=sizeof(gpu::DetectionStatus)+size_t(n)*sizeof(gpu::Quad))throw std::runtime_error("Invalid cached detector count.");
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
        if(eligible>gpu::detection_capacity) {
            if(!current.slots.empty())throw std::length_error("Private atlas component capacity exceeded.");
            if(current.depth>=6 || (roi.width<=96 && roi.height<=96))throw std::length_error("Text density exceeds the prototype's safe capacity; coverage is incomplete.");
            const bool horizontal=roi.width>=roi.height;const int extent=horizontal?roi.width:roi.height;
            const int half=(extent+48+1)/2;
            auto left=roi,right=roi;
            if(horizontal) { left.width=right.width=half;right.x+=extent-half; }
            else { left.height=right.height=half;right.y+=extent-half; }
            for(const auto part:{left,right}){Work piece{{part,current.region.scale},((part.width+31)/32)*32,((part.height+31)/32)*32,current.depth+1};piece.routed=current.routed;work.push_front(piece);}
            continue;
        }
        result.eligible_components+=static_cast<unsigned>(eligible);
        auto* host_quads_ptr=host_packet->quads;
        if(!detector_hit && !fast_detector_post && eligible){
            check(cudaMemcpyAsync(host_quads_ptr,(p.detector_packet.get()+packet_buffer)->quads,static_cast<size_t>(eligible)*sizeof(gpu::Quad),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_quad_metadata");p.stream.wait();
        }
        if(p.cache.enabled && !detector_hit){
            if(cancelled())return result;
            verified::Bytes payload;verified::append(payload,&status,sizeof(status));verified::append(payload,host_quads_ptr,static_cast<size_t>(eligible)*sizeof(gpu::Quad));
            p.cache.detector.put(detector_key,payload);
        }
        if(p.cache.enabled)p.cache.remember(detector_proof,detector_key);
        if(detector_audit)for(int i=0;i<eligible;++i){const auto& q=host_quads_ptr[i];
            if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"detector_quad_audit\",\"call\":%u,\"index\":%d,\"root\":%d,\"scale\":%d,\"score\":%.9g,\"flags\":[%d,%d,%d],\"quad\":[%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g]}\n",logical_detector_calls,i,q.componentRoot,current.region.scale,q.score,q.internalEdges,int(q.ribbon.valid),int(q.ribbon.unsupported),q.xy[0],q.xy[1],q.xy[2],q.xy[3],q.xy[4],q.xy[5],q.xy[6],q.xy[7]);
        }
        if(!eligible)continue;
        for(int i=0;i<eligible;++i) {
            auto q=host_quads_ptr[i];
            // Detector scale of this observation: its tile's, or its atlas slot's.
            float qs=static_cast<float>(current.region.scale);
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
                if(roi.x+roi.width<image.width*current.region.scale && box.right>=roi.width-.5F)cut|=seam_cut_right;
                if(roi.y+roi.height<image.height*current.region.scale && box.bottom>=roi.height-.5F)cut|=seam_cut_bottom;
            }
            const bool clipped=cut!=0;
            DetectionTileEnds tile_ends;
            if(current.slots.empty()) {
                // Record the same inner-edge reach that can authorize a later
                // continuation, even if the current piece misses the hard cut.
                if(roi.x>0 && box.left<8)tile_ends.left=roi.x/qs;
                if(roi.x+roi.width<image.width*current.region.scale && box.right>roi.width-8)
                    tile_ends.right=(roi.x+roi.width)/qs;
            }
            for(int k=0;k<4;++k) {
                q.xy[k*2]=std::clamp((q.xy[k*2]+roi.x)/qs,0.0F,static_cast<float>(image.width));
                q.xy[k*2+1]=std::clamp((q.xy[k*2+1]+roi.y)/qs,0.0F,static_cast<float>(image.height));
            }
            if(current.routed){const auto s=bounds(q.xy);const float cx=(s.left+s.right)/2,cy=(s.top+s.bottom)/2;if(!routed_owns(cx,cy) || full_owns(cx,cy))continue;}
            auto& curve=q.ribbon;
            if(curve.valid || curve.unsupported) {
                curve.ox=(curve.ox+roi.x)/qs;curve.oy=(curve.oy+roi.y)/qs;
                curve.ux/=qs;curve.uy/=qs;curve.vx/=qs;curve.vy/=qs;
                curve.protectLeft=(curve.protectLeft+roi.x)/qs;curve.protectRight=(curve.protectRight+roi.x)/qs;
                curve.protectTop=(curve.protectTop+roi.y)/qs;curve.protectBottom=(curve.protectBottom+roi.y)/qs;
                if(curve.valid && !curve.Inside(image.width,image.height)) { curve.valid=false;curve.unsupported=true; }
                if(curve.unsupported){unsupported.push_back(bounds(q.xy));if(clipped)cut_unsupported.push_back(bounds(q.xy));}
            }
            if(q.score<.4F)continue; // unqualified curved-only hypothesis
            if(curved && (q.internalEdges&4)) {
                // Preserve the detector's independently qualified rectangle.
                // Curve fitting is an optional hypothesis, not permission to
                // erase readable text when that hypothesis fails recognition.
                auto flat=q;flat.ribbon={};flat.internalEdges=0;
                if(width(flat)>=2 && height(flat)>=2)
                {
                    flat.validWidth=std::max(1,static_cast<int>(std::ceil(48*width(flat)/height(flat))));
                    // Merge across ordinary neighbours exactly as the flat
                    // detector path does, including tile-edge continuations.
                    if(curve.valid || curve.unsupported)retry_sources.push_back(bounds(flat.xy));
                    observation(atlas_flat,flat_fallbacks,fallback_index,{flat,edge,curve.valid || curve.unsupported,false,false,clipped,cut},!current.slots.empty());
                }
            }
            q.internalEdges=0;
            if(curve.unsupported)continue;
            if(width(q)<2 || height(q)<2)continue;
            q.validWidth=std::max(1,static_cast<int>(std::ceil(48*width(q)/height(q))));
            if(detect)detect(q,false,edge);
            observation(atlas_candidates,candidates,candidate_index,{q,edge,false,false,false,clipped,cut,tile_ends},!current.slots.empty());
        }
    }
    if(cancelled())return result;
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
    std::vector<std::vector<gpu::Quad>> seam_choices;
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
            if(along || thickness>=64.F)cuts.push_back({b.left,b.top,b.right,b.bottom,thickness,along});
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
            if(cancelled())return result;
            if(result.detector_calls>=4096)break;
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
            bool prepared=false,hit=false;
            if(p.cache.enabled) {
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
                if(!p.cache.key(source_descriptor,sheet_key,sheet_proof)) {
                    prepare_sheet();prepared=true;
                    const auto bytes=3ULL*sheet.columns*sheet.rows*sizeof(float);
                    sheet_key=p.cache.fingerprint(binding.input,bytes,descriptor,p.stream);
                }
                if(cancelled())return result;
                hit=p.cache.detector.get(sheet_key,sheet_payload);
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
            if(p.cache.enabled && eligible<=gpu::detection_capacity) {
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
                q.ribbon={};q.internalEdges=0;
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
                    const auto b=bounds(c.quad.xy);return intersection(b,box)>.3F*area(b);}))continue;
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
    std::vector<gpu::Quad> crops;std::vector<unsigned> parent;
    for(size_t i=0;i<candidates.size();++i)for(const auto& part:windows(candidates[i].quad)) {
        if(crops.size()>=maximum_words)throw std::length_error("Recognition windows exceed the finite prototype bound.");
        crops.push_back(part);parent.push_back(static_cast<unsigned>(i));
    }
    if(!crops.empty())check(cudaMemcpyAsync(p.crops.reserve(crops.size()),crops.data(),crops.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upload_recognition_geometry");
    Index word_index;size_t text_bytes=0;
    std::vector<std::vector<Word>> staged_words(seam_choices.empty()?0:crops.size());
    const auto consume=[&](size_t index,std::vector<Word>& words,bool fallback) {
            for(auto& word:words) {
                text_bytes+=word.text.size();if(text_bytes>maximum_text_bytes)throw std::length_error("Recognized text exceeds its memory bound.");
                if(overlaps_privacy(word,masks))continue;
                if(fallback) {
                    // Recognition alone recovers reading. A separate complete
                    // source-ink fit below may qualify the original rectangle.
                    word.reading_fallback=true;word.geometry_valid=false;
                }
                if(observe)observe(word,crops[index],fallback);
                if(word.confidence<.8F)++result.low_confidence;
                collect_word(result.words,word_index,std::move(word),fallback);
            }
    };
    size_t staged_bytes{};
    const auto publish=[&](size_t index,std::vector<Word>& words,bool fallback) {
        if(fallback || staged_words.empty()){consume(index,words,fallback);return;}
        for(const auto& word:words) {
            staged_bytes+=word.text.size();
            if(staged_bytes>maximum_text_bytes)throw std::length_error("Recognized text exceeds its memory bound.");
        }
        staged_words[index]=std::move(words);
    };
    const auto recognize=[&](size_t begin,bool fallback) {
    const bool routed=bool(p.small_recognizer);
    const bool buckets=p.cache.testing && verified::flag(L"OKUREAD_TEST_RECOGNIZER_BUCKETS");
    if(buckets && (p.cache.enabled || ahead))throw std::runtime_error("Bucket experiment requires fresh serial inference.");
    const bool ordered=buckets || routed;
    std::vector<size_t> order(ordered?crops.size():0);std::iota(order.begin(),order.end(),0);
    const auto small_for=[&](size_t i){return routed && height(crops[i])<=48;};
    if(routed)std::stable_sort(order.begin()+begin,order.end(),[&](size_t a,size_t b){return small_for(a)>small_for(b);});
    const auto width_for=[&](size_t i){return crops[i].validWidth<=256?256:crops[i].validWidth<=512?512:1024;};
    if(buckets)std::stable_sort(order.begin()+begin,order.end(),[&](size_t a,size_t b){return width_for(a)<width_for(b);});
    std::vector<gpu::Quad> sorted;if(ordered)sorted.reserve(crops.size());if(ordered)for(auto i:order)sorted.push_back(crops[i]);
    if(ordered && !sorted.empty())check(cudaMemcpyAsync(p.crops.reserve(sorted.size()),sorted.data(),sorted.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"bucket_geometry");
    std::vector<std::vector<Word>> decoded(ordered?crops.size():0);
    const auto retry_policy=retry_batch_policy();
    const bool retry_batched=retry_policy>1;
    const int retry_batch_limit=retry_batched?static_cast<int>(retry_policy):8;
    const bool retry_parity=verified::flag(L"OKUREAD_TEST_RETRY_PARITY");
    const bool retry_diagnose=retry_parity && verified::flag(L"OKUREAD_TEST_RETRY_DIAGNOSE");
    unsigned diagnosis_limit=20;
    if(retry_diagnose){
        wchar_t value[16]{};const auto n=GetEnvironmentVariableW(L"OKUREAD_TEST_RETRY_DIAG_LIMIT",value,16);
        if(n){
            if(n>=16)throw std::invalid_argument("Private diagnosis limit is invalid.");
            const std::wstring text(value,n);size_t used{};const auto limit=std::stoul(text,&used);
            if(used!=text.size() || text.find_first_not_of(L"0123456789")!=text.npos || limit<1 || limit>20)throw std::invalid_argument("Private diagnosis limit is invalid.");
            diagnosis_limit=static_cast<unsigned>(limit);
        }
    }
    std::vector<std::pair<size_t,float>> audited_blanks;
    std::vector<size_t> retry_order;std::map<size_t,std::vector<gpu::Token>> retry_reference;
    struct RecSlot {size_t first{};bool ready{};Impl::RecognizerPacket* packet{};};
    std::array<RecSlot,4> rec_slots;
    if(ahead)for(size_t i=0;i<rec_slots.size();++i)rec_slots[i].packet=p.ahead_host_recognition[i].get();

    // Packing places several Small crops side by side in each W1024 row of
    // the unchanged N1..8 profile; Medium crops keep one crop per row unless a
    // private sweep knob packs them; the private switch restores one per row.
    const auto pack_policy=recognizer_pack_policy();const int pack_gap=pack_policy.gap;
    const bool packed=pack_gap>=0 && !buckets && !ahead;
    // Bind the canonical full recognition batch (N=8, W=1024) for partial
    // trailing groups so both recognizers keep one steady CUDA graph without
    // extra contexts or VRAM. Unused rows are zeroed on GPU before inference
    // and never decoded. Private switch OKUREAD_TEST_REC_UNPADDED=1 restores
    // exact-row binding for same-binary A/B comparison.
    const bool fixed_batch=!verified::flag(L"OKUREAD_TEST_REC_UNPADDED") && !buckets && !ahead;
    const auto position_index=[&](size_t position){return ordered?order[position]:position;};
    std::vector<int> valid_widths(crops.size());
    for(size_t position=begin;position<crops.size();++position)valid_widths[position]=crops[position_index(position)].validWidth;
    std::vector<RecognizerCall> calls;
    for(size_t run=begin;run<crops.size();) {
        size_t end=run+1;
        while(end<crops.size() && (!routed || small_for(order[end])==small_for(order[run])) && (!buckets || width_for(order[end])==width_for(order[run])))++end;
        const bool dense_run=pack_policy.dense_crops && end-run>=static_cast<size_t>(pack_policy.dense_crops);
        const bool pack_run=packed && (pack_policy.medium || (routed && small_for(order[run]) && (dense_run || pack_policy.small_runs)));
        const int row_columns=dense_run?gpu::pack_width:pack_policy.row_columns;
        auto part=plan_recognizer_calls(valid_widths,run,end,pack_run,std::max(0,pack_gap),buckets?32:gpu::recognition_batch,buckets?width_for(order[run]):gpu::pack_width,pack_policy.row_crops,row_columns);
        calls.insert(calls.end(),part.begin(),part.end());run=end;
    }
    if(diagnostic_trace)for(size_t position=begin;position<crops.size();++position)
        std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_crop\",\"small\":%s,\"fallback\":%s,\"valid_width\":%d}\n",routed && small_for(order[position])?"true":"false",fallback?"true":"false",valid_widths[position]);
    for(size_t call_index=0;call_index<calls.size();++call_index) {
        const auto& call=calls[call_index];
        if(cancelled())return;
        const size_t first=call.first;const int samples=static_cast<int>(call.count),width=call.width,rows=call.rows();
        progress(std::format("Recognizing text: group {}",result.recognizer_calls+1));
        auto& recognizer=routed && small_for(order[first])?*p.small_recognizer:p.recognizer;
        const bool pad_batch=fixed_batch && rows<=gpu::recognition_batch;
        const int bind_rows=pad_batch?gpu::recognition_batch:rows;
        const std::array<std::int64_t,4> shape{bind_rows,3,48,width};const auto binding=recognizer.bind(shape);
        bool recognizer_prepared=false;const auto prepare_recognizer=[&]{
            if(call.packed)gpu::RectifyPacked(image,p.crops.get(),call.layout,binding.input,p.stream.get());
            else gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(first),samples,binding.input,width,p.stream.get());
            if(bind_rows>rows)check(cudaMemsetAsync(binding.input+static_cast<size_t>(rows)*3*48*width,0,static_cast<size_t>(bind_rows-rows)*3*48*width*sizeof(float),p.stream.get()),"recognizer_pad_rows");
            check(cudaGetLastError(),"recognizer_preprocess");recognizer_prepared=true;};
        const int steps=static_cast<int>(binding.output_shape[1]),classes=static_cast<int>(binding.output_shape[2]);
        if(call.packed && steps*8!=gpu::pack_width)throw std::runtime_error("Packed recognition requires one timestep per eight input columns.");
        const auto token_slots=static_cast<size_t>(rows)*steps;
        // Packed counts carry each slot's token count, then its gap-token count.
        const size_t count_ints=call.packed?2*static_cast<size_t>(call.layout.slots):static_cast<size_t>(samples);
        verified::Digest recognizer_key{};verified::Bytes recognizer_payload,recognizer_proof;bool recognizer_hit=false,profiled_call=false;
        if(p.cache.enabled){
            auto descriptor=authority;verified::string(descriptor,call.packed?"recognizer-packed-CTC-v1":"recognizer-whole-batch-CTC-v1");
            for(auto d:shape)verified::u64(descriptor,d);verified::u64(descriptor,rows);verified::u64(descriptor,steps);verified::u64(descriptor,classes);
            if(call.packed){
                // The layout binds which columns and timesteps each crop owns.
                verified::u64(descriptor,static_cast<std::uint64_t>(pack_gap));verified::u64(descriptor,call.layout.slots);
                for(int k=0;k<call.layout.slots;++k){const auto& s=call.layout.slot[k];verified::u64(descriptor,s.crop-first);verified::u64(descriptor,s.row);verified::u64(descriptor,s.offset);verified::u64(descriptor,s.width);}
            }
            // Input identity preserves N and slot order. Width and window descriptors
            // bind the decoder; geometry is still rebuilt from current crops below.
            // Bind each slot's own crop: uploaded geometry is in routed order.
            for(int i=0;i<samples;++i){const auto& q=crops[position_index(first+i)];verified::u64(descriptor,q.validWidth);verified::u64(descriptor,q.internalEdges);verified::append(descriptor,q.xy,sizeof(q.xy));const auto& r=q.ribbon;const double values[]{r.ox,r.oy,r.ux,r.uy,r.vx,r.vy,r.a,r.b,r.c,r.h0,r.h1,r.start,r.end,r.protectLeft,r.protectTop,r.protectRight,r.protectBottom};verified::append(descriptor,values,sizeof(values));verified::u64(descriptor,r.valid);verified::u64(descriptor,r.unsupported);}
            // Exact whole-source matches bypass regional-root construction.
            // On a changed frame, bind every possible source sampler address;
            // unproved geometry keeps the normalized-tensor proof fallback.
            if(!p.cache.key(descriptor,recognizer_key,recognizer_proof)){
                std::vector<gpu::Region> source_regions(static_cast<size_t>(samples));bool bounded=true;
                for(int i=0;i<samples && bounded;++i)bounded=regionalproof::recognizer(crops[position_index(first+i)],image.width,image.height,source_regions[i]);
                const bool regional=bounded && p.cache.regional(descriptor,std::span(source_regions.data(),source_regions.size()),recognizer_key);
                if(!regional){
                    prepare_recognizer();recognizer_key=p.cache.fingerprint(binding.input,static_cast<size_t>(rows)*3*48*width*sizeof(float),descriptor,p.stream);
                }
            }
            if(cancelled())return;
            recognizer_hit=p.cache.recognizer.get(recognizer_key,recognizer_payload);
        }
        if(ahead) {
            auto found=std::find_if(rec_slots.begin(),rec_slots.end(),[&](const RecSlot& slot){return slot.ready && slot.first==first;});
            if(found==rec_slots.end()) {
                unsigned submitted{};
                for(size_t next=first;next<crops.size() && submitted<rec_slots.size();next+=gpu::recognition_batch) {
                    if(cancel())break;
                    const int n=static_cast<int>(std::min<size_t>(gpu::recognition_batch,crops.size()-next));if(n!=samples)break;
                    auto& slot=rec_slots[submitted];slot.first=next;auto* output=p.ahead_recognition.get()+submitted;
                    gpu::RectifyBatch(image,p.crops.get(),static_cast<int>(next),samples,binding.input,width,p.stream.get());check(cudaGetLastError(),"ahead_rectify");
                    recognizer.enqueue(p.stream.get(),2);
                    check(cudaMemsetAsync(output->tokens,0,token_slots*sizeof(gpu::Token),p.stream.get()),"ahead_initialize_tokens");
                    // Pass the tensor width actually bound (always 1024 here:
                    // buckets refuse this path), as the primary decode does.
                    gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(next),width,p.ids.get(),p.scores.get(),output->tokens,output->counts,p.stream.get());check(cudaGetLastError(),"ahead_decode");
                    check(cudaMemcpyAsync(slot.packet,output,offsetof(Impl::RecognizerPacket,tokens)+token_slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"ahead_recognition_packet");
                    slot.ready=true;++submitted;++result.recognizer_calls;
        if(routed)if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"routed_call\",\"small\":%s,\"samples\":%d,\"width\":%d,\"context_tensor_bytes\":%zu}\n",small_for(order[first])?"true":"false",samples,width,p.small_recognizer->memory_bytes()+p.recognizer.memory_bytes());
                }
                p.stream.wait();if(cancelled())return;found=rec_slots.begin();
            }
            verified::append(recognizer_payload,found->packet->counts,size_t(samples)*sizeof(int));
            verified::append(recognizer_payload,found->packet->tokens,token_slots*sizeof(gpu::Token));
            found->ready=false;recognizer_hit=true;
        }
        if(!recognizer_hit && !recognizer_prepared)prepare_recognizer();
        if(recognizer_hit && !recognizer_prepared && !ahead)++p.cache.rec_preprocess_skipped;
        if(recognizer_hit && verified::flag(L"OKUREAD_TEST_CACHE_BAD_COUNT")){int bad=-1;std::memcpy(recognizer_payload.data(),&bad,sizeof(bad));}
        if(recognizer_hit){
            const size_t count_bytes=count_ints*sizeof(int),token_bytes=token_slots*sizeof(gpu::Token);
            if(recognizer_payload.size()!=count_bytes+token_bytes)throw std::runtime_error("Truncated cached token batch.");
            std::memcpy(p.host_counts.reserve(count_ints),recognizer_payload.data(),count_bytes);std::memcpy(p.host_tokens.reserve(token_slots),recognizer_payload.data()+count_bytes,token_bytes);if(!ahead)++p.cache.rec_hits;
        }else{
        const auto replay_before=recognizer.replay_stats();
        const auto enqueue_begin=timing?std::chrono::steady_clock::now():started;
        size_t upcoming=samples==gpu::recognition_batch?(crops.size()-first-gpu::recognition_batch)/gpu::recognition_batch:0;
        if(buckets) {
            upcoming=0;
            for(size_t next=first+samples;next+samples<=crops.size() && upcoming<2;next+=samples) {
                if(width_for(order[next])!=width || width_for(order[next+samples-1])!=width)break;
                ++upcoming;
            }
        }
        if(call.packed) {
            // Graph capture pays off only for repeated identical shapes on this engine.
            upcoming=0;
            for(size_t next=call_index+1;next<calls.size() && upcoming<2 && (pad_batch || calls[next].rows()==rows) && (!routed || small_for(order[calls[next].first])==small_for(order[first]));++next)++upcoming;
        }
        if(pad_batch)upcoming=2;
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[3],p.stream.get()),"profile_recognizer_begin");
        recognizer.enqueue(p.stream.get(),static_cast<unsigned>(std::min<size_t>(upcoming,2)));
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[4],p.stream.get()),"profile_recognizer_inference");
        if(timing)timing->recognizer_enqueue_ms+=elapsed_ms(enqueue_begin);
        if(buckets && verified::flag(L"OKUREAD_TEST_BUCKET_TRACE")){const auto replay_after=recognizer.replay_stats();std::printf("{\"event\":\"bucket_replay\",\"width\":%d,\"batch\":%d,\"hits\":%llu,\"captures\":%llu,\"memory_bytes\":%zu}\n",width,samples,static_cast<unsigned long long>(replay_after.replays-replay_before.replays),static_cast<unsigned long long>(replay_after.captures-replay_before.captures),recognizer.memory_bytes());}
        if(p.cache.enabled || !fast_detector_post)check(cudaMemsetAsync(p.tokens.reserve(token_slots),0,token_slots*sizeof(gpu::Token),p.stream.get()),"initialize_bounded_token_output");
        else (void)p.tokens.reserve(token_slots);
        if(call.packed)gpu::DecodePacked(binding.output,steps,classes,call.layout,p.ids.reserve(token_slots),p.scores.reserve(token_slots),
            p.tokens.reserve(token_slots),p.counts.reserve(count_ints),p.stream.get());
        else gpu::DecodeBatch(binding.output,samples,steps,classes,p.crops.get(),static_cast<int>(first),width,p.ids.reserve(token_slots),p.scores.reserve(token_slots),
            p.tokens.reserve(token_slots),p.counts.reserve(samples),p.stream.get());
        check(cudaGetLastError(),"recognizer_decode");
        if(diagnostic_trace){check(cudaEventRecord(gpu_timing.events[5],p.stream.get()),"profile_recognizer_decode");profiled_call=true;}
        check(cudaMemcpyAsync(p.host_counts.reserve(count_ints),p.counts.get(),count_ints*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"token_counts_metadata");
        check(cudaMemcpyAsync(p.host_tokens.reserve(token_slots),p.tokens.get(),token_slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_token_metadata");p.stream.wait();++result.recognizer_calls;
        if(routed)if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"routed_call\",\"small\":%s,\"samples\":%d,\"width\":%d,\"context_tensor_bytes\":%zu}\n",small_for(order[first])?"true":"false",samples,width,p.small_recognizer->memory_bytes()+p.recognizer.memory_bytes());
        ++p.cache.rec_new;
        }
        if(diagnostic_trace && profiled_call){
            float inference{},decode{};check(cudaEventElapsedTime(&inference,gpu_timing.events[3],gpu_timing.events[4]),"profile_recognizer_inference_elapsed");
            check(cudaEventElapsedTime(&decode,gpu_timing.events[4],gpu_timing.events[5]),"profile_recognizer_decode_elapsed");
            std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_call_profile\",\"packed\":%s,\"small\":%s,\"rows\":%d,\"inference_ms\":%.6f,\"decode_ms\":%.6f}\n",call.packed?"true":"false",routed && small_for(order[first])?"true":"false",rows,inference,decode);
        }
        if(call.packed && diagnostic_trace){
            int gap_tokens{},columns{};for(int k=0;k<call.layout.slots;++k){gap_tokens+=std::max(0,p.host_counts.get()[call.layout.slots+k]);columns+=call.layout.slot[k].width;}
            std::fprintf(diagnostic_output(),"{\"event\":\"packed_call\",\"small\":%s,\"retry\":false,\"fallback\":%s,\"rows\":%d,\"crops\":%d,\"crop_columns\":%d,\"gap\":%d,\"gap_tokens\":%d}\n",routed && small_for(order[first])?"true":"false",fallback?"true":"false",rows,samples,columns,pack_gap,gap_tokens);
        }
        for(int sample=0;sample<samples;++sample) {
            const int slot=call.packed?call.slot_of[static_cast<size_t>(sample)]:sample;
            const auto n=p.host_counts.get()[slot];if(n<0 || n>steps)throw std::runtime_error("OCR produced an invalid probability tensor.");
            const auto index=ordered?order[first+static_cast<size_t>(sample)]:first+static_cast<size_t>(sample);
            const auto* tokens=call_tokens(call,sample,p.host_tokens.get(),steps);
            // CTC indices cover the valid crop prefix, not the padded bucket
            // canvas. Match the pinned caller's denominator before projection.
            const auto valid_steps=std::min(steps,static_cast<int>(std::ceil(steps*std::min(width,crops[index].validWidth)/double(width))));
            auto words=decode_recognition_words(crops[index],std::span(tokens,static_cast<size_t>(n)),valid_steps,p.dictionary,parent[index]);
            if(routed && small_for(index) && true){
                float minimum=1,mean=0;for(int j=0;j<n;++j){minimum=std::min(minimum,tokens[j].confidence);mean+=tokens[j].confidence;}if(n)mean/=n;
                const bool low_word=std::any_of(words.begin(),words.end(),[](const Word& w){return w.confidence<.8F;});
                // Numeric signals from fresh Small output, without truth or page identity.
                const bool confidently_blank=n==0 && valid_steps>0 &&
                    crops[index].validWidth>=blank_veto_min_width && tokens[0].confidence>=blank_veto_threshold;
                if(audit_blanks && n==0)audited_blanks.emplace_back(index,tokens[0].confidence);
                const bool doubt=n==0 ? !(blank_veto && confidently_blank) :
                    low_word || minimum<.5F || mean<.95F || n*48.F/std::max(1,crops[index].validWidth)<.12F;
                if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"recognizer_doubt\",\"rerun\":%s,\"minimum\":%.6f,\"mean\":%.6f,\"tokens\":%d,\"valid_width\":%d,\"height\":%.4f}\n",doubt?"true":"false",minimum,mean,n,crops[index].validWidth,double(height(crops[index])));
                if(doubt){
                    if(retry_batched || retry_parity)retry_order.push_back(index);
                    if(!retry_batched || retry_parity){
                    if(cancelled())return;
                    const auto retry_started=std::chrono::steady_clock::now();
                    const std::array<std::int64_t,4> retry_shape{1,3,48,1024};const auto retry=p.recognizer.bind(retry_shape);
                    gpu::RectifyBatch(image,p.crops.get(),int(first+sample),1,retry.input,1024,p.stream.get());
                    p.recognizer.enqueue(p.stream.get(),2);++result.recognizer_calls;
                    const int rs=int(retry.output_shape[1]),rc=int(retry.output_shape[2]);
                    // Separate host packet: preserve the remaining Small samples and audit identity.
                    std::vector<gpu::Token> retry_tokens(rs);int retry_count{};
                    gpu::DecodeBatch(retry.output,1,rs,rc,p.crops.get(),int(first+sample),1024,p.ids.reserve(rs),p.scores.reserve(rs),p.tokens.reserve(rs),p.counts.reserve(1),p.stream.get());
                    check(cudaMemcpyAsync(&retry_count,p.counts.get(),sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_count");
                    check(cudaMemcpyAsync(retry_tokens.data(),p.tokens.get(),rs*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"doubt_tokens");p.stream.wait();
                    if(retry_count<0 || retry_count>rs)throw std::runtime_error("Invalid doubt retry tensor.");
                    words=decode_recognition_words(crops[index],std::span(retry_tokens.data(),size_t(retry_count)),std::min(rs,int(std::ceil(rs*std::min(1024,crops[index].validWidth)/1024.))),p.dictionary,parent[index]);
                    if(retry_parity)retry_reference[index]=std::vector<gpu::Token>(retry_tokens.begin(),retry_tokens.begin()+retry_count);
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"doubt_retry\",\"ms\":%.6f}\n",elapsed_ms(retry_started));
                }
                    }
            }
            if(ordered)decoded[index]=std::move(words);else publish(index,words,fallback);
        }
        if(p.cache.testing){
        // Test-only rolling identity of every qualified token in ordered batches;
        // both enabled and disabled controls execute the same CPU instrumentation.
        verified::Bytes token_identity;verified::append(token_identity,"OKUTOK01",8);verified::append(token_identity,p.cache.token_identity.data(),32);
        verified::u64(token_identity,samples);verified::u64(token_identity,steps);
        for(int sample=0;sample<samples;++sample){const int n=p.host_counts.get()[call.packed?call.slot_of[static_cast<size_t>(sample)]:sample];verified::u64(token_identity,n);verified::append(token_identity,call_tokens(call,sample,p.host_tokens.get(),steps),size_t(n)*sizeof(gpu::Token));}
        p.cache.token_identity=verified::sha(token_identity);
        }
        if(p.cache.enabled && !recognizer_hit){
            if(cancelled())return;
            verified::Bytes payload;verified::append(payload,p.host_counts.get(),count_ints*sizeof(int));verified::append(payload,p.host_tokens.get(),token_slots*sizeof(gpu::Token));
            p.cache.recognizer.put(recognizer_key,payload);
        }
        if(p.cache.enabled)p.cache.remember(recognizer_proof,recognizer_key);
    }
    if(!retry_order.empty()) {
        size_t text_differences{},confidence_failures{};double maximum_confidence_delta{},maximum_word_delta{},maximum_token_delta{};
        const auto quoted=[](const std::vector<Word>& words){
            std::string text(1,char(34));bool first=true;
            for(const auto& word:words){if(!first)text+=' ';first=false;for(unsigned char c:word.text){if(c==34 || c==92)text+=char(92);if(c<32)text+=std::format("{}u{:04x}",char(92),unsigned(c));else text+=char(c);}}
            return text+char(34);
        };
        // Compare a batched retry with its batch-one reference (private parity only).
        const auto compare_parity=[&](size_t index,const std::vector<Word>& words,std::span<const gpu::Token> span){
            const auto& one=decoded[index];bool same=one.size()==words.size();double delta{};
            for(size_t j=0;j<std::min(one.size(),words.size());++j){same=same && one[j].text==words[j].text;delta=std::max(delta,std::abs(double(one[j].confidence)-words[j].confidence));}
            const auto word_delta=delta;double token_delta{};
            const auto& reference=retry_reference.at(index);bool aligned=reference.size()==span.size();
            for(size_t j=0;j<std::min(reference.size(),span.size());++j){aligned=aligned && reference[j].id==span[j].id;if(aligned)token_delta=std::max(token_delta,std::abs(double(reference[j].confidence)-span[j].confidence));}
            maximum_word_delta=std::max(maximum_word_delta,word_delta);maximum_token_delta=std::max(maximum_token_delta,token_delta);delta=std::max(word_delta,token_delta);
            maximum_confidence_delta=std::max(maximum_confidence_delta,delta);text_differences+=!same;confidence_failures+=delta>1e-3;
            if(!same || delta>1e-3){
                std::fprintf(diagnostic_output(),"{\"event\":\"retry_parity_difference\",\"crop\":%zu,\"fallback\":%s,\"text_equal\":%s,\"confidence_delta\":%.9f,\"word_confidence_delta\":%.9f,\"token_confidence_delta\":%.9f,\"tokens_aligned\":%s,\"box\":[",index,fallback?"true":"false",same?"true":"false",delta,word_delta,token_delta,aligned?"true":"false");
                for(unsigned k=0;k<8;++k)std::fprintf(diagnostic_output(),"%s%.6f",k?",":"",double(crops[index].xy[k]));
                if(!same)std::fprintf(diagnostic_output(),"],\"batch_one_text\":%s,\"batched_text\":%s}\n",quoted(one).c_str(),quoted(words).c_str());
                else std::fprintf(diagnostic_output(),"]}\n");
            }
        };
        // Packed Medium retries: the same per-crop R8 retry set, several crops
        // per W1024 row, at most retry_batch_limit rows per call.
        const bool packed_retries=packed && pack_policy.medium && retry_batched && !retry_diagnose;
        if(packed_retries) {
            std::vector<gpu::Quad> retry_quads(retry_order.size());std::vector<int> retry_widths(retry_order.size());
            for(size_t i=0;i<retry_order.size();++i){retry_quads[i]=crops[retry_order[i]];retry_widths[i]=retry_quads[i].validWidth;}
            check(cudaMemcpyAsync(p.crops.get(),retry_quads.data(),retry_quads.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_packed_geometry");
            const auto retry_calls=plan_recognizer_calls(retry_widths,0,retry_widths.size(),true,pack_gap,retry_batch_limit,gpu::pack_width,pack_policy.row_crops,
                pack_policy.dense_crops && retry_widths.size()>=static_cast<size_t>(pack_policy.dense_crops)?gpu::pack_width:pack_policy.row_columns);
            for(size_t call_index=0;call_index<retry_calls.size();++call_index) {
                if(cancelled())return;
                const auto& call=retry_calls[call_index];const int count=static_cast<int>(call.count),rows=call.rows();
                const bool pad_retry=fixed_batch && retry_batch_limit==gpu::recognition_batch && rows<=gpu::recognition_batch;
                const int bind_rows=pad_retry?gpu::recognition_batch:rows;
                const std::array<std::int64_t,4> retry_shape{bind_rows,3,48,1024};const auto binding=p.recognizer.bind(retry_shape);
                gpu::RectifyPacked(image,p.crops.get(),call.layout,binding.input,p.stream.get());
                if(bind_rows>rows)check(cudaMemsetAsync(binding.input+static_cast<size_t>(rows)*3*48*1024,0,static_cast<size_t>(bind_rows-rows)*3*48*1024*sizeof(float),p.stream.get()),"retry_packed_pad_rows");
                check(cudaGetLastError(),"retry_packed_rectify");
                unsigned upcoming=pad_retry?2:0;
                if(!pad_retry)for(size_t next=call_index+1;next<retry_calls.size() && upcoming<2 && retry_calls[next].rows()==rows;++next)++upcoming;
                p.recognizer.enqueue(p.stream.get(),upcoming);++result.recognizer_calls;
                const int steps=int(binding.output_shape[1]),classes=int(binding.output_shape[2]);
                if(steps*8!=gpu::pack_width)throw std::runtime_error("Packed recognition requires one timestep per eight input columns.");
                const auto slots=size_t(rows)*steps;const auto count_ints=2*static_cast<size_t>(call.layout.slots);
                gpu::DecodePacked(binding.output,steps,classes,call.layout,p.ids.reserve(slots),p.scores.reserve(slots),p.tokens.reserve(slots),p.counts.reserve(count_ints),p.stream.get());
                check(cudaGetLastError(),"retry_packed_decode");
                auto* host_retry_counts=p.host_counts.reserve(count_ints);
                auto* host_retry_tokens=p.host_tokens.reserve(slots);
                check(cudaMemcpyAsync(host_retry_counts,p.counts.get(),count_ints*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"retry_packed_counts");
                check(cudaMemcpyAsync(host_retry_tokens,p.tokens.get(),slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"retry_packed_tokens");p.stream.wait();
                if(diagnostic_trace){
                    int gap_tokens{},columns{};for(int k=0;k<call.layout.slots;++k){gap_tokens+=std::max(0,host_retry_counts[call.layout.slots+k]);columns+=call.layout.slot[k].width;}
                    std::fprintf(diagnostic_output(),"{\"event\":\"packed_call\",\"small\":false,\"retry\":true,\"fallback\":%s,\"rows\":%d,\"crops\":%d,\"crop_columns\":%d,\"gap\":%d,\"gap_tokens\":%d}\n",fallback?"true":"false",rows,count,columns,pack_gap,gap_tokens);
                }
                for(int i=0;i<count;++i){
                    const auto index=retry_order[call.first+i];const int n=host_retry_counts[call.slot_of[static_cast<size_t>(i)]];if(n<0 || n>steps)throw std::runtime_error("Invalid batched retry tensor.");
                    const auto span=std::span(call_tokens(call,i,host_retry_tokens,steps),size_t(n));
                    auto words=decode_recognition_words(crops[index],span,std::min(steps,int(std::ceil(steps*std::min(1024,crops[index].validWidth)/1024.))),p.dictionary,parent[index]);
                    if(retry_parity)compare_parity(index,words,span);
                    decoded[index]=std::move(words);
                }
            }
        }
        else
        for(size_t first=0;first<retry_order.size();first+=retry_batch_limit) {
            if(cancelled())return;
            const int count=static_cast<int>(std::min<size_t>(retry_batch_limit,retry_order.size()-first));
            std::array<gpu::Quad,8> retry_quads{};for(int i=0;i<count;++i)retry_quads[i]=crops[retry_order[first+i]];
            check(cudaMemcpyAsync(p.crops.get(),retry_quads.data(),count*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_batch_geometry");
            const bool pad_retry=fixed_batch && !retry_diagnose && retry_batch_limit==gpu::recognition_batch && count<=gpu::recognition_batch;
            const int bind_rows=pad_retry?gpu::recognition_batch:count;
            const std::array<std::int64_t,4> retry_shape{bind_rows,3,48,1024};const auto binding=p.recognizer.bind(retry_shape);
            // Valid slots use main's unchanged rectifier and 1024-pixel canvas.
            // When fixed_batch is active, pad partial retry groups to N=8 with
            // zeroed trailing rows so the recognizer keeps its captured graph.
            gpu::RectifyBatch(image,p.crops.get(),0,count,binding.input,1024,p.stream.get());
            if(bind_rows>count)check(cudaMemsetAsync(binding.input+static_cast<size_t>(count)*3*48*1024,0,static_cast<size_t>(bind_rows-count)*3*48*1024*sizeof(float),p.stream.get()),"retry_pad_rows");
            check(cudaGetLastError(),"retry_batch_rectify");
            DeviceBuffer<float> diagnostic_inputs;
            constexpr size_t sample_elements=3ULL*48*1024;
            if(retry_diagnose)check(cudaMemcpyAsync(diagnostic_inputs.reserve(count*sample_elements),binding.input,count*sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_save_crop_tensors");
            p.recognizer.enqueue(p.stream.get(),(pad_retry || first+retry_batch_limit<retry_order.size())?2:0);++result.recognizer_calls;
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_call\",\"samples\":%d,\"width\":1024}\n",count);
            const int steps=int(binding.output_shape[1]),classes=int(binding.output_shape[2]);const auto slots=size_t(count)*steps;
            gpu::DecodeBatch(binding.output,count,steps,classes,p.crops.get(),0,1024,p.ids.reserve(slots),p.scores.reserve(slots),p.tokens.reserve(slots),p.counts.reserve(count),p.stream.get());
            check(cudaGetLastError(),"retry_batch_decode");
            auto* host_retry_counts=p.host_counts.reserve(static_cast<size_t>(count));
            auto* host_retry_tokens=p.host_tokens.reserve(slots);
            check(cudaMemcpyAsync(host_retry_counts,p.counts.get(),count*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_counts");
            check(cudaMemcpyAsync(host_retry_tokens,p.tokens.get(),slots*sizeof(gpu::Token),cudaMemcpyDeviceToHost,p.stream.get()),"retry_batch_tokens");p.stream.wait();
            for(int i=0;i<count;++i){
                const auto index=retry_order[first+i];const int n=host_retry_counts[i];if(n<0 || n>steps)throw std::runtime_error("Invalid batched retry tensor.");
                const auto span=std::span(host_retry_tokens+size_t(i)*steps,size_t(n));
                auto words=decode_recognition_words(crops[index],span,std::min(steps,int(std::ceil(steps*std::min(1024,crops[index].validWidth)/1024.))),p.dictionary,parent[index]);
                if(retry_parity)compare_parity(index,words,span);
                if(retry_diagnose && crops.size()>=8) {
                    const auto& one=decoded[index];bool differs=one.size()!=words.size();
                    for(size_t j=0;j<std::min(one.size(),words.size());++j)differs=differs || one[j].text!=words[j].text || std::abs(one[j].confidence-words[j].confidence)>1e-3F;
                    static unsigned diagnosed{};
                    if(differs && diagnosed<diagnosis_limit){
                        ++diagnosed;
                        DeviceBuffer<gpu::Quad> diagnostic_quads;DeviceBuffer<float> real_tensors;
                        std::array<gpu::Quad,8> q{};for(size_t j=0;j<8;++j)q[j]=crops[(index+j)%crops.size()];
                        check(cudaMemcpyAsync(diagnostic_quads.reserve(8),q.data(),sizeof(q),cudaMemcpyHostToDevice,p.stream.get()),"diagnostic_real_geometry");
                        gpu::RectifyBatch(image,diagnostic_quads.get(),0,8,real_tensors.reserve(8*sample_elements),1024,p.stream.get());
                        // Preserve the exact original crop tensor; never read image tensors to CPU.
                        check(cudaMemcpyAsync(real_tensors.get(),diagnostic_inputs.get()+size_t(i)*sample_elements,sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_identical_sample");
                        const auto infer=[&](int samples,bool duplicate){
                            const std::array<std::int64_t,4> shape{samples,3,48,1024};const auto b=p.recognizer.bind(shape);
                            for(int j=0;j<samples;++j)check(cudaMemcpyAsync(b.input+size_t(j)*sample_elements,real_tensors.get()+(duplicate?0:size_t(j)*sample_elements),sample_elements*sizeof(float),cudaMemcpyDeviceToDevice,p.stream.get()),"diagnostic_tensor_copy");
                            p.recognizer.enqueue(p.stream.get());std::vector<float> probabilities(size_t(b.output_shape[1])*size_t(b.output_shape[2]));
                            check(cudaMemcpyAsync(probabilities.data(),b.output,probabilities.size()*sizeof(float),cudaMemcpyDeviceToHost,p.stream.get()),"diagnostic_output_probabilities");p.stream.wait();return probabilities;
                        };
                        const auto alone=infer(1,false),copies=infer(8,true),mixed=infer(8,false);
                        if(alone.size()!=copies.size() || alone.size()!=mixed.size())throw std::runtime_error("Diagnostic output shapes differ.");
                        double duplicate_delta{},mixed_delta{};
                        for(size_t j=0;j<alone.size();++j){if(!std::isfinite(alone[j]) || !std::isfinite(copies[j]) || !std::isfinite(mixed[j]))throw std::runtime_error("Nonfinite diagnostic output.");duplicate_delta=std::max(duplicate_delta,std::abs(double(alone[j])-copies[j]));mixed_delta=std::max(mixed_delta,std::abs(double(alone[j])-mixed[j]));}
                        std::fprintf(diagnostic_output(),"{\"event\":\"retry_tensor_diagnosis\",\"crop\":%zu,\"fallback\":%s,\"duplicate_max_abs\":%.9g,\"mixed_max_abs\":%.9g,\"identical_tensor\":true,\"other_real_crops\":7,\"output_kind\":\"post_softmax_probability\"}\n",index,fallback?"true":"false",duplicate_delta,mixed_delta);
                        if(diagnosed==1)std::fprintf(diagnostic_output(),"{\"event\":\"retry_engine_inspector\",\"medium_plan_sha256\":\"%s\",\"bf16_recipe\":%s,\"inspector\":%s}\n",p.recognizer.plan_digest().c_str(),p.recognizer.bf16()?"true":"false",p.recognizer.test_layer_information().c_str());
                    }
                }
                if(retry_batched)decoded[index]=std::move(words);
            }
        }
        if(retry_parity)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_parity\",\"crops\":%zu,\"retried\":%zu,\"text_differences\":%zu,\"confidence_failures\":%zu,\"maximum_confidence_delta\":%.9f,\"maximum_word_delta\":%.9f,\"maximum_token_delta\":%.9f,\"batch\":%d,\"width\":1024}\n",crops.size()-begin,retry_order.size(),text_differences,confidence_failures,maximum_confidence_delta,maximum_word_delta,maximum_token_delta,retry_batch_limit);
        if(ordered)check(cudaMemcpyAsync(p.crops.get(),sorted.data(),sorted.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_restore_geometry");
    }
    else if(retry_parity)std::fprintf(diagnostic_output(),"{\"event\":\"retry_batch_parity\",\"crops\":%zu,\"retried\":0,\"text_differences\":0,\"confidence_failures\":0,\"maximum_confidence_delta\":0,\"maximum_word_delta\":0,\"maximum_token_delta\":0,\"batch\":%d,\"width\":1024}\n",crops.size()-begin,retry_batch_limit);
    for(const auto& [index,score]:audited_blanks) {
        const auto& crop=crops[index];
        const auto box=bounds(crop.xy);
        std::fprintf(diagnostic_output(),"{\"event\":\"blank_retry_audit\",\"score\":%.9g,\"words\":%zu,\"width\":%d,\"height\":%.9g,\"box\":[%.9g,%.9g,%.9g,%.9g]}\n",
            score,decoded[index].size(),crop.validWidth,double(height(crop)),box.left,box.top,box.right,box.bottom);
    }
    if(ordered)for(size_t index=begin;index<crops.size();++index) {
        auto& words=decoded[index];
        publish(index,words,fallback);
    }
    };
    mark(&PipelineTiming::detection_ms);
    recognize(0,false);
    mark(&PipelineTiming::primary_ms);
    if(cancelled())return result;
    std::vector<bool> use_window(seam_choices.size(),true);
    if(!seam_choices.empty()) {
        struct ReadingPair {std::vector<const Word*> tile,window;};
        std::vector<ReadingPair> readings(seam_choices.size());
        for(size_t index=0;index<staged_words.size();++index) {
            const auto& candidate=candidates[parent[index]];
            if(!candidate.seam_group)continue;
            auto& group=readings[candidate.seam_group-1];
            auto& arm=candidate.seam_window?group.window:group.tile;
            for(const auto& word:staged_words[index])
                if(!overlaps_privacy(word,masks))arm.push_back(&word);
        }
        for(size_t group=0;group<readings.size();++group) {
            use_window[group]=seam_window_keeps_reading(readings[group].tile,readings[group].window);
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"seam_reading_choice\",\"window\":%s,\"tile_words\":%zu,\"window_words\":%zu}\n",
                use_window[group]?"true":"false",readings[group].tile.size(),readings[group].window.size());
        }
    }
    const auto seam_candidate_active=[&](const Candidate& candidate) {
        return !candidate.seam_group || candidate.seam_window==use_window[candidate.seam_group-1];
    };
    if(!seam_choices.empty()) {
        for(size_t index=0;index<staged_words.size();++index)
            if(seam_candidate_active(candidates[parent[index]]))consume(index,staged_words[index],false);
        staged_words.clear();
        for(size_t group=0;group<seam_choices.size();++group) {
            if(!use_window[group])continue;
            const auto& frames=seam_choices[group];
            std::erase_if(flat_fallbacks,[&](const Candidate& c) {
                return seam_window_replaced(c.quad,c.clipped?c.cut:0,frames);
            });
            // A curve refused on a cut piece does not veto a verified whole line.
            std::erase_if(unsupported,[&](Box block) {
                if(area(block)<=0 || std::none_of(cut_unsupported.begin(),cut_unsupported.end(),[&](Box cut){
                    return cut.left==block.left && cut.top==block.top && cut.right==block.right && cut.bottom==block.bottom;
                }))return false;
                return std::any_of(frames.begin(),frames.end(),[&](const gpu::Quad& frame){
                    return intersection(block,bounds(frame.xy))>=.8F*area(block);
                });
            });
        }
        fallback_index=Index{};
        for(size_t i=0;i<flat_fallbacks.size();++i)fallback_index.add(bounds(flat_fallbacks[i].quad.xy),i);
    }
    Index adjacent;
    for(size_t i=0;i<candidates.size();++i) {
        if(cancelled())return result;
        if(!seam_candidate_active(candidates[i]))continue;
        if(detect)detect(candidates[i].quad,true,candidates[i].edge);
        const auto box=bounds(candidates[i].quad.xy);const auto margin=(box.bottom-box.top)*.1F;
        for(const auto j:adjacent.nearby({box.left-margin,box.top,box.right+margin,box.bottom}))if(split_stylized_line(candidates[i],candidates[j])) {
            const auto& anchor=width(candidates[i].quad)>=width(candidates[j].quad)?candidates[i]:candidates[j];
            const auto& other=(&anchor==&candidates[i])?candidates[j]:candidates[i];
            collect(flat_fallbacks,fallback_index,{union_frame(anchor.quad,other.quad),false,true,true});
        }
        adjacent.add(box,i);
    }
    for(auto& word:result.words)
        if(std::any_of(unsupported.begin(),unsupported.end(),[&](Box block) { return intersection(bounds(word.quad.data()),block)>0; }))
            word.geometry_valid=false;
    const auto primary_crops=crops.size();
    for(const auto& flat:flat_fallbacks) {
        if(!flat.recognition_retry)continue;
        const auto box=bounds(flat.quad.xy);double covered{};
        const auto band_height=height(flat.quad);
        for(const auto& word:result.words) {
            if(word.needs_verification || !(word.confidence>=.8F) || !word.geometry_valid)continue;
            const auto word_box=bounds(word.quad.data());
            // A large title extending into a small label's band does not
            // establish that the small label was read.
            if(band_height<=48.F && word_box.bottom-word_box.top>2*band_height)continue;
            covered+=intersection(box,word_box);
        }
        // A same-line fragment retry may already be mostly covered by partial
        // readings; its purpose is to recognize their missing whole-word span.
        // Tall curved crops can report mostly confident text while omitting a
        // whole word. Give their independently qualified flat crop more room
        // to retry. Measure the line quad so tilt does not inflate its height.
        const double coverage_needed=band_height>=64 ? .85 : .55;
        if(covered>=area(box)*coverage_needed && !flat.fragment_retry) {
            // A fallback line merges the flat copies of every tile's piece. Its
            // other pieces can be read while the one that asked for this retry
            // is not: a straight piece cut by a tile seam can have its curve fit
            // refused, which removes it from the primary candidates. Retry the
            // line when such a piece has almost no confident reading of its own.
            const bool unread=std::any_of(retry_sources.begin(),retry_sources.end(),[&](Box piece) {
                if(area(piece)<=0 || intersection(piece,box)<.8F*area(piece))return false;
                double read{};
                for(const auto& word:result.words)
                    if(!word.needs_verification && word.confidence>=.8F)
                        read+=intersection(piece,bounds(word.quad.data()));
                return read<area(piece)*.25;
            });
            if(!unread)continue;
        }
        const auto line=static_cast<unsigned>(candidates.size());
        if(candidates.size()>=maximum_candidates)throw std::length_error("Flat recognition fallback exceeds its region bound.");
        candidates.push_back(flat);++result.flat_fallback_regions;
        for(const auto& part:windows(flat.quad)) {
            if(crops.size()>=maximum_words)throw std::length_error("Flat recognition fallback exceeds its crop bound.");
            crops.push_back(part);parent.push_back(line);++result.flat_fallback_crops;
        }
    }
    if(crops.size()!=primary_crops) {
        check(cudaMemcpyAsync(p.crops.get(),crops.data(),crops.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upload_flat_recognition_fallback_geometry");
        recognize(primary_crops,true);
    }
    if(cancelled())return result;
    // Resolve clipped detector duplicates before source fitting/export can
    // let the fragment claim the complete word's screen position. Use fresh
    // metadata only; no retained text, image readback or confidence promotion.
    for(auto& fragment:result.words) {
        if(fragment.text.empty() || fragment.text.size()>2 || fragment.line>=candidates.size() || !candidates[fragment.line].clipped)continue;
        const auto& crop=candidates[fragment.line];
        for(const auto i:word_index.nearby(bounds(crop.quad.xy))) {
            const auto& whole=result.words[i];
            if(whole.line>=candidates.size() || candidates[whole.line].edge)continue;
            if(clipped_fragment_of_word(fragment,crop.quad,true,whole,candidates[whole.line].quad,false)) {
                fragment.text.clear();break;
            }
        }
    }
    // The selected tile arm may contain both a fused word from one half of
    // the line and the same text with its gap from the other half.
    constexpr unsigned horizontal_cuts=seam_cut_top | seam_cut_bottom;
    for(auto& joined:result.words) {
        if(joined.text.size()<4 || joined.line>=candidates.size())continue;
        const auto& crop=candidates[joined.line];
        const unsigned cut=crop.cut & horizontal_cuts;
        if(!crop.seam_group || crop.seam_window || !crop.clipped ||
           (cut!=seam_cut_top && cut!=seam_cut_bottom))continue;
        const auto nearby=word_index.nearby(bounds(joined.quad.data()));
        for(const auto first_index:nearby) {
            const auto& first=result.words[first_index];
            if(first.line==joined.line || first.line>=candidates.size() || first.text.size()<2 ||
               first.text.size()+2>joined.text.size() || !joined.text.starts_with(first.text))continue;
            const auto& split=candidates[first.line];
            if(split.seam_group!=crop.seam_group || !split.clipped ||
               (split.cut & horizontal_cuts)!=(cut ^ horizontal_cuts))continue;
            if(std::any_of(nearby.begin(),nearby.end(),[&](size_t second_index) {
                const auto& second=result.words[second_index];
                return second.line==first.line && joined_seam_duplicate(joined,first,second);
            })) {
                joined.text.clear();
                break;
            }
        }
    }
    result.words.erase(std::remove_if(result.words.begin(),result.words.end(),[](const Word& word){return word.text.empty();}),result.words.end());
    // Refused curves protect source ink, including overlapping observations.
    // Only an independently qualified flat retry can recover drawing below.
    for(auto& word:result.words)if(std::any_of(unsupported.begin(),unsupported.end(),[&](Box block) { return intersection(bounds(word.quad.data()),block)>0; })) {
        // The unsupported warp vetoes aligned painting, not independently
        // confident recognition from the original rectangular crop.
        word.geometry_valid=false;
    }
    mark(&PipelineTiming::fallback_ms);
    for(auto& word:result.words)std::copy(word.quad.begin(),word.quad.begin()+4,word.order_edge.begin());
    if(!result.words.empty()) {
        enum InkPass { primary, foreground_retry, peripheral_retry, palette_retry, polarity_retry, upright_refit, ink_passes };
        std::array<int,ink_passes> ink_words{};
        // Ink searches have no detector component or recognition tensor width.
        // Reuse those two private quad slots for a deterministic, disjoint
        // device arena slice. All variants remain live until selection ends.
        size_t mask_cursor=0;
        std::vector<gpu::Quad> overflow_searches;
        const auto upload_searches=[&](std::vector<gpu::Quad>& searches,const char* operation) {
            for(auto& q:searches){
                const auto* xy=q.xy;
                const double w=std::hypot(double(xy[2])-xy[0],double(xy[3])-xy[1]);
                const double h=std::hypot(double(xy[6])-xy[0],double(xy[7])-xy[1]);
                q.componentRoot=-1;q.validWidth=0;
                if(!(w>=1 && h>=1 && std::isfinite(w) && std::isfinite(h)))continue;
                const auto cells=static_cast<size_t>(std::min(32768.0,(std::ceil(w)+1)*(std::ceil(h)+1)));
                const size_t words=sizeof(gpu::SavedInkTile)/sizeof(unsigned)+2*((cells+31)/32);
                if(words>gpu::fit_mask_pool_bytes/sizeof(unsigned)-mask_cursor){
                    q.componentRoot=-2-static_cast<int>(overflow_searches.size());
                    overflow_searches.push_back(q);
                    continue;
                }
                q.componentRoot=static_cast<int>(mask_cursor);q.validWidth=static_cast<int>(words);
                mask_cursor+=words; // header and both bit planes are eight-byte aligned.
            }
            check(cudaMemcpyAsync(p.searches.get(),searches.data(),searches.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),operation);
        };
        const auto fit_ink=[&](InkPass pass,int count,const char* launch_check) {
            if(profile_oriented_ink) {
                ink_words[pass]=count;
                check(cudaEventRecord(ink_timing.events[2*pass],p.stream.get()),"oriented_ink_begin");
            }
            gpu::InkFits(image,p.searches.get(),p.crops.get(),count,p.colors.get(),p.fits.get(),p.stream.get(),p.fit_mask_pool.get());
            check(cudaGetLastError(),launch_check);
            if(profile_oriented_ink)
                check(cudaEventRecord(ink_timing.events[2*pass+1],p.stream.get()),"oriented_ink_end");
        };
        progress("Measuring source colors and fitting source ink");std::vector<gpu::Quad> original(result.words.size()),search(result.words.size());
        const bool skip_outline_palette=on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_NO_OUTLINE_PALETTE");
        for(size_t i=0;i<result.words.size();++i) {
            std::copy(result.words[i].quad.begin(),result.words[i].quad.end(),original[i].xy);
            std::copy(result.words[i].search_quad.begin(),result.words[i].search_quad.end(),search[i].xy);
            if(result.words[i].reading_fallback)search[i].internalEdges=gpu::strict_foreground_fit;
            if(!source_detached_marks(result.words[i].text))search[i].internalEdges|=gpu::no_detached_ink_fit;
            const auto& text=result.words[i].text;
            if(simple_letter_run(text)) {
                search[i].internalEdges |= static_cast<int>(text.size()) << 8;
                const auto quote=text.find(char(0x27));
                if (quote!=std::string::npos) search[i].internalEdges |= static_cast<int>(quote+1) << 16;
                if (text.back()=='!') search[i].internalEdges |= 1 << 21;
            }
            if(skip_outline_palette)search[i].internalEdges|=gpu::test_skip_outline_palette;
        }
        // The foreground-band retry and the peripheral retry depend on the
        // primary fit only through host decisions; their GPU inputs (search
        // flags, original pixels, measured palette) are known up front. Fit
        // both variants speculatively in the primary launch for words with
        // the word-only retry authority, then apply the unchanged decisions
        // to those precomputed fits. A private switch keeps the sequential
        // passes; a large speculative set also falls back to them.
        const auto ink_started=std::chrono::steady_clock::now();
        const auto n=static_cast<int>(result.words.size());
        std::vector<size_t> speculative;std::vector<int> speculative_slot(result.words.size(),-1);
        if(!(on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_SEQUENTIAL_INK")))
            for(size_t i=0;i<result.words.size();++i)if(unwarped_ink_retry_word(result.words[i]))speculative.push_back(i);
        if(speculative.size()>speculative_ink_limit || result.words.size()+2*speculative.size()>maximum_words)speculative.clear();
        for(size_t j=0;j<speculative.size();++j) {
            const auto i=speculative[j];speculative_slot[i]=static_cast<int>(j);
            search.push_back(search[i]);search.back().internalEdges|=gpu::foreground_band_fit|gpu::strict_foreground_fit;original.push_back(original[i]);
        }
        for(const auto i:speculative) {
            search.push_back(search[i]);search.back().internalEdges|=gpu::strict_foreground_fit|gpu::foreground_band_fit|gpu::peripheral_scene_fit;original.push_back(original[i]);
        }
        const auto total=static_cast<int>(search.size()),band_base=n,peripheral_base=n+static_cast<int>(speculative.size());
        check(cudaMemcpyAsync(p.crops.get(),original.data(),original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upload_word_geometry");
        upload_searches(search,"upload_source_search_geometry");
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[0],p.stream.get()),"profile_colors_begin");
        // Speculative entries measure their own (identical) quads: the colour
        // kernel reads only geometry and the private outline-test bit, which
        // every variant inherits from the primary search flags.
        gpu::LineColors(image,p.searches.get(),total,p.colors.get(),p.stream.get());
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[1],p.stream.get()),"profile_ink_begin");
        fit_ink(primary,total,"source_color_ink_kernels");
        if(diagnostic_trace)check(cudaEventRecord(gpu_timing.events[2],p.stream.get()),"profile_ink_end");
        check(cudaMemcpyAsync(p.host_colors.get(),p.colors.get(),result.words.size()*sizeof(gpu::Colors),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_word_colors");
        check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),static_cast<size_t>(total)*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"bounded_source_ink_metadata");p.stream.wait();
        if(cancelled())return result;
        const std::vector<gpu::OrientedFit> speculative_fits(p.host_fits.get()+n,p.host_fits.get()+total);
        search.resize(result.words.size());original.resize(result.words.size());
        const double primary_ink_ms=elapsed_ms(ink_started);
        if(diagnostic_trace){float colors{},ink{};
            check(cudaEventElapsedTime(&colors,gpu_timing.events[0],gpu_timing.events[1]),"profile_colors_elapsed");
            check(cudaEventElapsedTime(&ink,gpu_timing.events[1],gpu_timing.events[2]),"profile_ink_elapsed");
            std::fprintf(diagnostic_output(),"{\"event\":\"ink_kernel_profile\",\"colors_ms\":%.6f,\"ink_ms\":%.6f,\"words\":%d,\"speculative_words\":%zu}\n",colors,ink,n,speculative.size());
        }
        // A complete fit may be refused by unrelated crop-edge scene color.
        // Retry only that diagnosed condition, with original authority/colours
        // and explicit foreground sampling. Incomplete/curved/uncertain words
        // retain their original result; a failed retry changes nothing.
        std::vector<gpu::OrientedFit> final_fits(p.host_fits.get(),p.host_fits.get()+n);
        std::vector<bool> recovered_fit(result.words.size());
        std::vector<size_t> retry_indices;std::vector<gpu::Quad> retry_search,retry_original;std::vector<gpu::Colors> retry_colors;
        for(size_t i=0;i<result.words.size();++i) {
            const auto& word=result.words[i];const auto& fit=p.host_fits.get()[i];
            if(fit.reason!=gpu::OrientedFitReason::UnanchoredInk || !fit.propagationComplete || fit.fitted ||
               !unwarped_ink_retry_authority(word,p.host_colors.get()[i]))continue;
            retry_indices.push_back(i);retry_search.push_back(search[i]);retry_search.back().internalEdges|=gpu::foreground_band_fit|gpu::strict_foreground_fit;
            retry_original.push_back(original[i]);retry_colors.push_back(p.host_colors.get()[i]);
        }
        // Every retry candidate holds the word-only authority, so it is either
        // speculated or the whole set ran without speculation.
        const bool speculated=!speculative.empty();const size_t retry_indices_count=retry_indices.size();
        const auto pass_started=std::chrono::steady_clock::now();
        std::vector<size_t> peripheral_indices;
        if(!retry_indices.empty()) {
            final_fits.assign(p.host_fits.get(),p.host_fits.get()+n);
            std::vector<gpu::OrientedFit> retry_fits(retry_indices.size());
            if(speculated) {
                for(size_t j=0;j<retry_indices.size();++j){const auto slot=speculative_slot[retry_indices[j]];if(slot<0)throw std::logic_error("Ink retry lacks its speculative fit.");retry_fits[j]=speculative_fits[static_cast<size_t>(slot+band_base-n)];}
            } else {
            const auto m=static_cast<int>(retry_indices.size());
            upload_searches(retry_search,"retry_search_metadata");
            check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"retry_original_metadata");
            check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"retry_color_metadata");
            fit_ink(foreground_retry,m,"retry_source_ink_kernel");
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),retry_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"retry_fit_metadata");p.stream.wait();
            if(cancelled())return result;
            std::copy(p.host_fits.get(),p.host_fits.get()+m,retry_fits.begin());
            }
            for(size_t j=0;j<retry_indices.size();++j) {
                const auto& fit=retry_fits[j];const auto index=retry_indices[j];
                if(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted){final_fits[index]=fit;recovered_fit[index]=true;}
                else if(can_retry_peripheral_ink(result.words[index],p.host_colors.get()[index],final_fits[index],fit))peripheral_indices.push_back(index);
            }
        }
        const double retry_ink_ms=elapsed_ms(pass_started);const auto peripheral_started=std::chrono::steady_clock::now();
        if(!peripheral_indices.empty()) {
            std::vector<gpu::OrientedFit> peripheral_fits(peripheral_indices.size());
            if(speculated) {
                for(size_t j=0;j<peripheral_indices.size();++j){const auto slot=speculative_slot[peripheral_indices[j]];if(slot<0)throw std::logic_error("Peripheral ink retry lacks its speculative fit.");peripheral_fits[j]=speculative_fits[static_cast<size_t>(slot+peripheral_base-n)];}
            } else {
            retry_search.clear();retry_original.clear();retry_colors.clear();
            for(const auto index:peripheral_indices) {
                retry_search.push_back(search[index]);
                retry_search.back().internalEdges|=gpu::strict_foreground_fit|gpu::foreground_band_fit|gpu::peripheral_scene_fit;
                retry_original.push_back(original[index]);retry_colors.push_back(p.host_colors.get()[index]);
            }
            const auto m=static_cast<int>(peripheral_indices.size());
            upload_searches(retry_search,"peripheral_search_metadata");
            check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"peripheral_original_metadata");
            check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"peripheral_color_metadata");
            fit_ink(peripheral_retry,m,"peripheral_ink_kernel");
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),peripheral_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"peripheral_fit_metadata");p.stream.wait();
            if(cancelled())return result;
            std::copy(p.host_fits.get(),p.host_fits.get()+m,peripheral_fits.begin());
            }
            for(size_t j=0;j<peripheral_indices.size();++j) {
                const auto& fit=peripheral_fits[j];
                if(fit.fitted && fit.propagationComplete && fit.reason==gpu::OrientedFitReason::Fitted){final_fits[peripheral_indices[j]]=fit;recovered_fit[peripheral_indices[j]]=true;}
            }
        }
        const double peripheral_ink_ms=elapsed_ms(peripheral_started);const auto palette_started=std::chrono::steady_clock::now();
        // Recovered words can support their line's appearance, too. This
        // measurement never changes recognition or supplies geometry authority.
        std::vector<bool> palette_confirmation_required(result.words.size());
        const bool refuse_palette_measurement=verified::flag(L"OKUREAD_TEST_PALETTE_MEASUREMENT_REFUSAL") && on_isolated_test_desktop();
        const bool refuse_palette_fit=verified::flag(L"OKUREAD_TEST_PALETTE_FIT_REFUSAL") && on_isolated_test_desktop();
        unsigned refused_measurements{},refused_fits{};
        const auto palette_windows=line_palette_windows(result.words,{p.host_colors.get(),result.words.size()},final_fits);
        if(!palette_windows.empty()) {
            std::vector<gpu::Quad> windows;for(const auto& item:palette_windows)windows.push_back(item.quad);
            std::vector<gpu::Colors> measured(palette_windows.size());
            check(cudaMemcpyAsync(p.searches.get(),windows.data(),windows.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"line_palette_window_metadata");
            gpu::LineColors(image,p.searches.get(),static_cast<int>(windows.size()),p.colors.get(),p.stream.get());
            check(cudaMemcpyAsync(measured.data(),p.colors.get(),measured.size()*sizeof(gpu::Colors),cudaMemcpyDeviceToHost,p.stream.get()),"line_palette_color_metadata");p.stream.wait();
            if(cancelled())return result;
            retry_indices.clear();retry_search.clear();retry_original.clear();retry_colors.clear();
            for(size_t j=0;j<palette_windows.size();++j) {
                const auto index=palette_windows[j].index;const auto& word=result.words[index];
                if(!word.geometry_valid)palette_confirmation_required[index]=true;
                if(refuse_palette_measurement && !word.geometry_valid && word.independently_qualified_rectangle){++refused_measurements;continue;}
                if(!measured_line_palette(measured[j],palette_windows[j]) || word.reading_fallback)continue;
                retry_indices.push_back(j);retry_search.push_back(palette_windows[j].quad);retry_search.back().internalEdges|=search[index].internalEdges|gpu::foreground_band_fit|gpu::strict_foreground_fit;
                retry_original.push_back(original[index]);retry_colors.push_back(measured[j]);
            }
            if(!retry_indices.empty()) {
                const auto m=static_cast<int>(retry_indices.size());
                upload_searches(retry_search,"line_palette_search_metadata");
                check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"line_palette_original_metadata");
                check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"line_palette_measured_metadata");
                fit_ink(palette_retry,m,"line_palette_ink_kernel");
                check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),retry_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"line_palette_fit_metadata");p.stream.wait();
                if(cancelled())return result;
                for(size_t k=0;k<retry_indices.size();++k) {
                    const auto j=retry_indices[k],index=palette_windows[j].index;const auto& fit=p.host_fits.get()[k];
                    auto measured_word=result.words[index];std::copy(std::begin(palette_windows[j].quad.xy),std::end(palette_windows[j].quad.xy),measured_word.search_quad.begin());
                    if(!complete_line_palette_fit(measured_word,fit,palette_windows[j]))continue;
                    if(refuse_palette_fit && !result.words[index].geometry_valid && result.words[index].independently_qualified_rectangle){++refused_fits;continue;}
                    result.words[index].search_quad=measured_word.search_quad;
                    final_fits[index]=fit;p.host_colors.get()[index]=measured[j];recovered_fit[index]=true;
                    palette_confirmation_required[index]=false;
                }
            }
        }
        // Outlined display text (white letters in a black outline, as on meme
        // captions) over a bright picture: the colour pass can measure the
        // letters' white fill as the paper and their outline as the ink, and
        // the outline-rescue pass cannot tell that fill from paper this bright.
        // The dark fit then either shrinks to about half the line or spans the
        // outline (owner screenshots 2026-12-03), and the text is drawn thin
        // and dark. Refit such large words once with the two colours swapped,
        // and count the tall light regions their dark ink encloses (each
        // outlined letter has its own fill; plain dark text has only its
        // counters). Adopt a complete swapped fit that shows enough fills for
        // its text, or one that is clearly taller and no narrower than a
        // shrunken dark fit.
        unsigned polarity_tried{},polarity_adopted{};
        if(!(on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_NO_POLARITY_RETRY"))) {
            retry_indices.clear();retry_search.clear();retry_original.clear();retry_colors.clear();
            std::vector<double> retry_band;std::vector<int> retry_tall;
            std::vector<bool> expanded_retry;
            std::vector<unsigned> words_in_line(candidates.size());
            for(const auto& word:result.words)++words_in_line[word.line];
            const auto luma=[](const int rgb[3]){return (77*rgb[0]+150*rgb[1]+29*rgb[2])/256;};
            for(size_t i=0;i<result.words.size() && retry_indices.size()<maximum_ink_masks;++i) {
                const auto& word=result.words[i];const auto& fit=final_fits[i];const auto& c=p.host_colors.get()[i];
                if(recovered_fit[i] || word.from_curve || c.valid!=1 || c.has_outline==1 || luma(c.foreground)>80 || luma(c.background)<224)continue;
                if(!fit.fitted || !fit.propagationComplete || fit.reason!=gpu::OrientedFitReason::Fitted)continue;
                const auto& s=word.search_quad;
                const double band=std::hypot(double(s[6])-s[0],double(s[7])-s[1]);
                if(!std::isfinite(band) || band<32)continue;
                gpu::Colors swapped=c;
                for(int k=0;k<3;++k){swapped.foreground[k]=c.background[k];swapped.background[k]=c.foreground[k];swapped.outline[k]=0;}
                swapped.outline_width=0;
                // The swapped ink is the letters' fill: bound it by fill-
                // coloured cells in its dominant band, and let no picture
                // patch touching the outline veto it (outline_fill_fit).
                retry_indices.push_back(i);retry_search.push_back(search[i]);retry_search.back().internalEdges|=gpu::foreground_band_fit|gpu::strict_foreground_fit|gpu::outline_fill_fit;
                retry_original.push_back(original[i]);retry_colors.push_back(swapped);retry_band.push_back(band);
                // A fill spans most of its letter: at least 62% of the dark fit's height.
                retry_tall.push_back(static_cast<int>(std::ceil(.62*(fit.v1-fit.v0))));
                expanded_retry.push_back(false);
                if(retry_indices.size()<maximum_ink_masks && words_in_line[word.line]==1 && !word.needs_verification)
                    if(const auto wide=outline_edge_search(word,candidates[word.line].quad)) {
                        auto extended=retry_search.back();
                        std::copy(wide->begin(),wide->end(),extended.xy);
                        const auto tall=retry_tall.back();
                        retry_indices.push_back(i);retry_search.push_back(extended);
                        retry_original.push_back(original[i]);retry_colors.push_back(swapped);
                        retry_band.push_back(band);retry_tall.push_back(tall);expanded_retry.push_back(true);
                    }
            }
            if(!retry_indices.empty()) {
                const auto m=static_cast<int>(retry_indices.size());polarity_tried=static_cast<unsigned>(m);
                upload_searches(retry_search,"polarity_search_metadata");
                check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),retry_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"polarity_original_metadata");
                check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),retry_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"polarity_color_metadata");
                check(cudaMemcpyAsync(p.ink_fill_offsets.get(),retry_tall.data(),retry_tall.size()*sizeof(int),cudaMemcpyHostToDevice,p.stream.get()),"polarity_fill_heights");
                fit_ink(polarity_retry,m,"polarity_ink_kernel");
                gpu::OutlineFills(image,p.searches.get(),p.colors.get(),m,p.ink_fill_offsets.get(),p.stream.get());
                check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),retry_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"polarity_fit_metadata");
                check(cudaMemcpyAsync(p.host_ink_fill_offsets.get(),p.ink_fill_offsets.get(),retry_indices.size()*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"polarity_fill_counts");p.stream.wait();
                if(cancelled())return result;
                for(size_t k=0;k<retry_indices.size();++k) {
                    const auto i=retry_indices[k];const auto& fit=p.host_fits.get()[k];const auto& old=final_fits[i];
                    const int fills=p.host_ink_fill_offsets.get()[k],required=outline_fills_required(result.words[i].text);
                    if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"polarity_word\",\"band\":%.3f,\"old\":[%.3f,%.3f,%.3f,%.3f],\"new\":[%.3f,%.3f,%.3f,%.3f],\"fitted\":%d,\"complete\":%d,\"reason\":%d,\"tall\":%d,\"fills\":%d,\"required\":%d}\n",
                        retry_band[k],old.u0,old.u1,old.v0,old.v1,fit.u0,fit.u1,fit.v0,fit.v1,fit.fitted,fit.propagationComplete,int(fit.reason),retry_tall[k],fills,required);
                    if(!fit.fitted || !fit.propagationComplete || fit.reason!=gpu::OrientedFitReason::Fitted || fit.v1-fit.v0<.5*retry_band[k])continue;
                    const bool shrunk=old.v1-old.v0<=.7*retry_band[k] && fit.v1-fit.v0>=1.25*(old.v1-old.v0) && fit.u1-fit.u0>=.9*(old.u1-old.u0);
                    const bool outlined=fills>=required && fit.u1-fit.u0>=.8*(old.u1-old.u0);
                    if(expanded_retry[k]) {
                        // The first fit must already have verified the light
                        // text. Expand only at a clipped edge, with a new
                        // source proof and a materially wider foreground.
                        const double old_width=width(search[i]);
                        if(!recovered_fit[i] || !outlined || (old.u0>1 && old.u1<old_width-1) ||
                           fit.u1-fit.u0<old.u1-old.u0+2)continue;
                        std::copy(std::begin(retry_search[k].xy),std::end(retry_search[k].xy),result.words[i].search_quad.begin());
                    }else {
                        if(!shrunk && !outlined)continue;
                        ++polarity_adopted;
                    }
                    final_fits[i]=fit;p.host_colors.get()[i]=retry_colors[k];recovered_fit[i]=true;
                }
            }
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"polarity_retry\",\"tried\":%u,\"adopted\":%u}\n",polarity_tried,polarity_adopted);
        }
        // Upright refit of near-flat tilted fits (see upright_refit_candidate).
        // One batched launch; only geometry for drawing can change. Recognition,
        // colours and every gate below see an ordinary complete fit.
        const auto upright_started=std::chrono::steady_clock::now();
        std::vector<size_t> upright_indices;std::vector<gpu::Quad> upright_search,upright_original;std::vector<gpu::Colors> upright_colors;
        std::vector<std::array<double,8>> upright_tilted;
        // Off by default: on busy pages its extra launch and stream wait cost
        // about 9 ms of ink stage for no measured placement gain (council
        // placement review). Private research switch only.
        if(verified::flag(L"OKUREAD_TEST_UPRIGHT_REFIT"))for(size_t i=0;i<result.words.size();++i) {
            const auto& word=result.words[i];const auto& fit=final_fits.empty()?p.host_fits.get()[i]:final_fits[i];
            // Retry, peripheral and palette fits carry stricter flags and gates of
            // their own; they keep their fit.
            if(recovered_fit[i] || word.from_curve || word.reading_fallback || !fit.fitted || !fit.propagationComplete || fit.reason!=gpu::OrientedFitReason::Fitted)continue;
            const auto tilted=fitted_quad(word.search_quad,fit);
            if(!upright_refit_candidate(tilted))continue;
            {
                // Never let a smaller upright box escape a mask its tilted fit touches.
                auto probe=word;for(int k=0;k<8;++k)probe.quad[k]=static_cast<float>(tilted[k]);
                if(overlaps_privacy(probe,masks))continue;
            }
            const auto upright=[&](const float* q){
                const double cx=(q[0]+q[2]+q[4]+q[6])*.25,cy=(q[1]+q[3]+q[5]+q[7])*.25;
                const double w=std::hypot(q[2]-double(q[0]),q[3]-double(q[1])),h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
                const double l=std::max(0.0,cx-w*.5),r=std::min(double(image.width),cx+w*.5),t=std::max(0.0,cy-h*.5),b=std::min(double(image.height),cy+h*.5);
                gpu::Quad out{};const float xy[8]{float(l),float(t),float(r),float(t),float(r),float(b),float(l),float(b)};std::copy(std::begin(xy),std::end(xy),out.xy);
                return out;
            };
            auto s=upright(word.search_quad.data());s.internalEdges=search[i].internalEdges;
            const auto o=original[i];
            if(s.xy[2]-s.xy[0]<1 || s.xy[5]-s.xy[1]<1)continue;
            upright_indices.push_back(i);upright_search.push_back(s);upright_original.push_back(o);upright_colors.push_back(p.host_colors.get()[i]);upright_tilted.push_back(tilted);
        }
        unsigned upright_adopted{};
        if(!upright_indices.empty()) {
            if(final_fits.empty())final_fits.assign(p.host_fits.get(),p.host_fits.get()+result.words.size());
            const auto m=static_cast<int>(upright_indices.size());
            upload_searches(upright_search,"upright_search_metadata");
            check(cudaMemcpyAsync(p.crops.get(),upright_original.data(),upright_original.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"upright_original_metadata");
            check(cudaMemcpyAsync(p.colors.get(),upright_colors.data(),upright_colors.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"upright_color_metadata");
            fit_ink(upright_refit,m,"upright_ink_kernel");
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),upright_indices.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"upright_fit_metadata");p.stream.wait();
            if(cancelled())return result;
            for(size_t k=0;k<upright_indices.size();++k) {
                const auto i=upright_indices[k];const auto fit=p.host_fits.get()[k];
                std::array<float,8> q{};std::copy(std::begin(upright_search[k].xy),std::end(upright_search[k].xy),q.begin());
                if(!prefer_upright_fit(final_fits[i],upright_tilted[k],fit,fitted_quad(q,fit),upright_search[k].xy[5]-upright_search[k].xy[1]))continue;
                result.words[i].search_quad=q;final_fits[i]=fit;++upright_adopted;
            }
        }
        // When trial evidence fills the fixed arena, replay geometry only for
        // selected overflow fits, preserving all measurements with one growth
        // per word and keeping rejected variants out of that work.
        if(!overflow_searches.empty()){
            std::vector<size_t> selected;
            retry_search.clear();retry_original.clear();retry_colors.clear();
            for(size_t i=0;i<final_fits.size();++i){
                const int slot=final_fits[i].maskOffset;
                if(slot>=-1)continue;
                selected.push_back(i);retry_search.push_back(overflow_searches.at(static_cast<size_t>(-2-slot)));
                retry_original.push_back(original[i]);retry_colors.push_back(p.host_colors.get()[i]);
            }
            if(!selected.empty()){
                const auto count=selected.size();
                check(cudaMemcpyAsync(p.searches.get(),retry_search.data(),count*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"overflow_selected_searches");
                check(cudaMemcpyAsync(p.crops.get(),retry_original.data(),count*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"overflow_selected_geometry");
                check(cudaMemcpyAsync(p.colors.get(),retry_colors.data(),count*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"overflow_selected_colors");
                gpu::InkFits(image,p.searches.get(),p.crops.get(),static_cast<int>(count),p.colors.get(),p.fits.get(),p.stream.get());
                check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),count*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"overflow_selected_measurements");
                p.stream.wait();if(cancelled())return result;
                for(size_t j=0;j<count;++j)final_fits[selected[j]]=p.host_fits.get()[j];
            }
        }
        if(profile_oriented_ink) {
            // Each pass already waited for its bounded metadata readback.
            std::array<float,ink_passes> ms{};
            for(unsigned pass=0;pass<ink_passes;++pass)
                if(ink_words[pass])
                    check(cudaEventElapsedTime(&ms[pass],ink_timing.events[2*pass],ink_timing.events[2*pass+1]),
                          "oriented_ink_elapsed");
            const double total_ms=std::accumulate(ms.begin(),ms.end(),0.0);
            std::fprintf(diagnostic_output(),
                "{\"event\":\"oriented_ink_timing\",\"words\":%d,\"speculative_words\":%zu,\"total_ms\":%.6f,"
                "\"primary\":[%d,%.6f],\"foreground_retry\":[%d,%.6f],\"peripheral_retry\":[%d,%.6f],"
                "\"palette_retry\":[%d,%.6f],\"polarity_retry\":[%d,%.6f],\"upright_refit\":[%d,%.6f]}\n",n,speculative.size(),total_ms,
                ink_words[primary],ms[primary],ink_words[foreground_retry],ms[foreground_retry],
                ink_words[peripheral_retry],ms[peripheral_retry],ink_words[palette_retry],ms[palette_retry],
                ink_words[polarity_retry],ms[polarity_retry],ink_words[upright_refit],ms[upright_refit]);
        }
        if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"upright_refit_profile\",\"candidates\":%zu,\"adopted\":%u,\"ms\":%.6f}\n",upright_indices.size(),upright_adopted,elapsed_ms(upright_started));
        if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"ink_pass_profile\",\"speculated\":%s,\"primary_ms\":%.6f,\"retry_words\":%zu,\"retry_ms\":%.6f,\"peripheral_words\":%zu,\"peripheral_ms\":%.6f,\"palette_windows\":%zu,\"palette_ms\":%.6f}\n",speculated?"true":"false",primary_ink_ms,retry_indices_count,retry_ink_ms,peripheral_indices.size(),peripheral_ink_ms,palette_windows.size(),elapsed_ms(palette_started));
        for(size_t i=0;i<result.words.size();++i) {
            auto& word=result.words[i];word.colors=p.host_colors.get()[i];const auto fit=final_fits.empty()?p.host_fits.get()[i]:final_fits[i];
            if(word.colors.valid<0 || word.colors.valid>1 || word.colors.has_outline<0 || word.colors.has_outline>1 ||
               word.colors.outline_width<0 || word.colors.outline_width>4 || static_cast<unsigned>(fit.reason)>6)
                throw std::runtime_error("Source color/geometry metadata is invalid.");
            for(int c=0;c<3;++c)if(word.colors.foreground[c]<0 || word.colors.foreground[c]>255 || word.colors.background[c]<0 || word.colors.background[c]>255 ||
                                   word.colors.outline[c]<0 || word.colors.outline[c]>255)
                throw std::runtime_error("Source color metadata is outside its range.");
            ++result.ink_fit_reasons[static_cast<unsigned>(fit.reason)];if(fit.fitted)++result.ink_gpu_fitted;
            word.fit_reason=static_cast<std::uint8_t>(fit.reason);
            if(fit.fitted && fit.propagationComplete && (word.geometry_valid || !word.from_curve)) {
                const auto& q=word.search_quad;const auto w=std::hypot(q[2]-double(q[0]),q[3]-double(q[1])),h=std::hypot(q[6]-double(q[0]),q[7]-double(q[1]));
                // CPU/GPU hypot may differ by a final double ULP. Accept only
                // a sub-micro-pixel numeric excess, then constrain to the exact
                // local frame; this never clamps or invents a curved mapping.
                constexpr double epsilon=1e-6;
                if(w>0 && h>0 && fit.u0>=-epsilon && fit.u1<=w+epsilon && fit.v0>=-epsilon && fit.v1<=h+epsilon && fit.u1>fit.u0 && fit.v1>fit.v0) {
                    for(int k=0;k<4;++k) { const double u=std::clamp(k==0||k==3?fit.u0:fit.u1,0.0,w)/w,v=std::clamp(k<2?fit.v0:fit.v1,0.0,h)/h;
                        word.quad[k*2]=static_cast<float>(q[0]*(1-u)*(1-v)+q[2]*u*(1-v)+q[4]*u*v+q[6]*(1-u)*v);
                        word.quad[k*2+1]=static_cast<float>(q[1]*(1-u)*(1-v)+q[3]*u*(1-v)+q[5]*u*v+q[7]*(1-u)*v); }
                    word.ink_fitted=true;++result.ink_fitted;
                }
            }
            if(!word.ink_fitted)word.geometry_valid=false;
            if(word.reading_fallback)word.geometry_valid=qualified_flat_fallback(word,fit,image.width,image.height);
            else if(!word.geometry_valid && word.independently_qualified_rectangle && !word.from_curve && !palette_confirmation_required[i])
                // An unrelated refused ribbon must not permanently veto a
                // separately recognized rectangle with a complete qualified
                // fit in the original pixels. Never promote a warped word.
                word.geometry_valid=qualified_unwarped_ink(word,fit,image.width,image.height);
            if(word.from_curve)++result.curved_words;if(!word.geometry_valid)++result.geometry_refusals;
        }
        // Decision 0026: how flat the paper is around each word's exported box, and
        // (round 8) the seeded ink mask inside that box. One bounded launch each over
        // the final boxes, into buffers that are free again here, and one wait.
        // Round 9: the mask's rectangle is the box padded by a few pixels; the ring
        // runs first so the mask knows flat paper; the per-pixel fills of the words
        // on paper that is not flat come back with the records, in the same wait.
        const bool ink_masks=!(on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_INK_MASK_OFF"));
        // Private A/B of the round 9 cover parts: no padding, no per-pixel fill.
        const bool cover_pad_off=on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_COVER_PAD_OFF");
        const bool cover_fill_off=on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_COVER_FILL_OFF");
        if(!result.words.empty()) {
            const auto ring_started=std::chrono::steady_clock::now();
            std::vector<gpu::Quad> boxes(result.words.size());std::vector<gpu::Colors> papers(result.words.size());
            std::vector<gpu::InkMaskRequest> mask_requests;std::size_t mask_state{},mask_output{},fill_copy{};
            for(size_t i=0;i<result.words.size();++i) {
                const auto& word=result.words[i];papers[i]=word.colors;
                boxes[i].validWidth=word.geometry_valid && word.ink_fitted;
                const auto geometry=bounded_reading_geometry(word.quad,image.width,image.height);
                if(!geometry){papers[i].valid=0;continue;}
                const auto& q=geometry->quad;float left=q[0],top=q[1],right=left,bottom=top;
                for(int k=1;k<4;++k){left=std::min(left,q[2*k]);top=std::min(top,q[2*k+1]);right=std::max(right,q[2*k]);bottom=std::max(bottom,q[2*k+1]);}
                // The native export's own pixel box (snapshot_native.hpp).
                const float box[4]{static_cast<float>(std::ceil(double(left)-.5)),static_cast<float>(std::ceil(double(top)-.5)),
                                   static_cast<float>(std::ceil(double(right)-.5)),static_cast<float>(std::ceil(double(bottom)-.5))};
                std::copy(std::begin(box),std::end(box),boxes[i].xy);
                // Masks for words with measured colours only, inside fixed bounds; a
                // word past them keeps no mask and the cover falls back to round 7's.
                const int bx=static_cast<int>(box[0]),by=static_cast<int>(box[1]),bw=static_cast<int>(box[2])-bx,bh=static_cast<int>(box[3])-by;
                const auto& measured=final_fits[i];
                // The fixed arena can fill on dense pages. The immediate fit still
                // supplies all numeric measurements; it cannot export a mask.
                if((measured.maskOffset<0 && measured.sampleStep>0) || !ink_masks || word.colors.valid!=1 || bw<2 || bh<2 || mask_requests.size()>=maximum_ink_masks)continue;
                // Round 9: anti-aliasing and an outline can reach past a tight box,
                // and a detector box that was not fitted to the ink can cut a letter;
                // the rectangle is the box plus a tenth of its height (2 to 6 pixels;
                // a fifth plus 2, at most 16, when not fitted) and the outline width,
                // inside the image.
                const int outline=word.colors.has_outline==1?std::clamp(word.colors.outline_width,0,4):0;
                const bool fitted=word.ink_fitted && word.geometry_valid;
                const int pad=cover_pad_off?0:(fitted?std::clamp(bh/10+1,2,6):std::clamp(bh/5+2,3,16))+outline;
                const int rx=std::max(0,bx-pad),ry=std::max(0,by-pad);
                const int rw=std::min(static_cast<int>(image.width),bx+bw+pad)-rx,rh=std::min(static_cast<int>(image.height),by+bh+pad)-ry;
                if(rw<bw || rh<bh || rw>static_cast<int>(InkCover::maximum_side) || rh>static_cast<int>(InkCover::maximum_side) ||
                   static_cast<std::size_t>(rw)*rh>InkCover::maximum_area)continue;
                int cell=std::clamp((bh+2)/4,3,12);
                const auto cells=[&]{return ((rw+cell-1)/cell)*((rh+cell-1)/cell);};
                while(cells()>gpu::ink_mask_max_cells)++cell;
                const std::size_t area=static_cast<std::size_t>(rw)*rh,record=InkCover::header_bytes+static_cast<std::size_t>((rw+7)/8)*rh+static_cast<std::size_t>(cells())*3;
                if(cell>static_cast<int>(InkCover::maximum_cell) || mask_state+area>ink_mask_state_bytes || mask_output+record>ink_mask_output_bytes)continue;
                mask_requests.push_back({rx,ry,rw,rh,cell,static_cast<int>(mask_state),static_cast<int>(mask_output),static_cast<int>(i),measured.maskOffset,
                                         bx-rx,by-ry,bw,bh,static_cast<int>(flat_paper_limit)});
                mask_state+=area;mask_output+=(record+3)&~std::size_t{3};
            }
            check(cudaMemcpyAsync(p.searches.get(),boxes.data(),boxes.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,p.stream.get()),"paper_ring_boxes");
            check(cudaMemcpyAsync(p.colors.get(),papers.data(),papers.size()*sizeof(gpu::Colors),cudaMemcpyHostToDevice,p.stream.get()),"paper_ring_colors");
            check(cudaMemcpyAsync(p.fits.get(),final_fits.data(),final_fits.size()*sizeof(gpu::OrientedFit),cudaMemcpyHostToDevice,p.stream.get()),"selected_fit_geometry");
            gpu::FinishInkFits(image,p.searches.get(),static_cast<int>(final_fits.size()),p.colors.get(),p.fits.get(),p.fit_mask_pool.get(),p.stream.get());
            check(cudaMemcpyAsync(p.host_fits.get(),p.fits.get(),final_fits.size()*sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,p.stream.get()),"selected_fit_measurements");
            // The ring writes `valid` (the paper spread); round 9: it runs first, so
            // the ink mask, which reads the palette and outline, also reads the spread.
            gpu::PaperRings(image,p.searches.get(),static_cast<int>(boxes.size()),p.colors.get(),p.stream.get());
            if(!mask_requests.empty()) {
                check(cudaMemcpyAsync(p.ink_mask_requests.get(),mask_requests.data(),mask_requests.size()*sizeof(gpu::InkMaskRequest),cudaMemcpyHostToDevice,p.stream.get()),"ink_mask_requests");
                gpu::InkMasks(image,p.ink_mask_requests.get(),static_cast<int>(mask_requests.size()),p.colors.get(),p.ink_mask_state.get(),p.ink_mask_output.get(),p.stream.get(),p.fit_mask_pool.get());
                check(cudaMemcpyAsync(p.host_ink_mask_output.get(),p.ink_mask_output.get(),mask_output,cudaMemcpyDeviceToHost,p.stream.get()),"ink_mask_records");
                if(!cover_fill_off) {
                    // A masked pixel count never passes its rectangle, so this bounds the copy.
                    std::size_t bound{};int tallest{};
                    for(const auto& request:mask_requests){bound+=3ULL*request.width*request.height;tallest=std::max(tallest,request.height);}
                    fill_copy=std::min(bound,ink_fill_packed_bytes);
                    gpu::InkFills(image,p.ink_mask_requests.get(),static_cast<int>(mask_requests.size()),(tallest+3)/4,p.colors.get(),p.ink_mask_output.get(),
                                  p.ink_fill_offsets.get(),p.ink_fill_packed.get(),static_cast<int>(ink_fill_packed_bytes),p.stream.get());
                    check(cudaMemcpyAsync(p.host_ink_fill_offsets.get(),p.ink_fill_offsets.get(),mask_requests.size()*sizeof(int),cudaMemcpyDeviceToHost,p.stream.get()),"ink_fill_offsets");
                    check(cudaMemcpyAsync(p.host_ink_fill_packed.get(),p.ink_fill_packed.get(),fill_copy,cudaMemcpyDeviceToHost,p.stream.get()),"ink_fill_records");
                }
            }
            check(cudaMemcpyAsync(papers.data(),p.colors.get(),papers.size()*sizeof(gpu::Colors),cudaMemcpyDeviceToHost,p.stream.get()),"paper_ring_metadata");
            p.stream.wait();
            const double masks_ms=elapsed_ms(ring_started);
            if(cancelled())return result;
            std::copy_n(p.host_fits.get(),final_fits.size(),final_fits.begin());
            for(size_t i=0;i<result.words.size();++i){
                auto& word=result.words[i];const auto& fit=final_fits[i];
                if(word.geometry_valid && word.ink_fitted && !word.from_curve && fit.letters.count==word.text.size())
                    word.letters=fit.letters;
                if(word.geometry_valid && word.ink_fitted && fit.coreRgb) {
                    word.seeded_core=true;
                    for(int ch=0;ch<3;++ch) {
                        const int shift=(2-ch)*8;
                        word.colors.foreground[ch]=(fit.coreRgb>>shift)&255;
                        if(fit.rimRgb)word.colors.outline[ch]=(fit.rimRgb>>shift)&255;
                    }
                }
                if(ink_observe)ink_observe(word,fit);
            }
            for(size_t i=0;i<result.words.size();++i) {
                if(papers[i].valid<0 || papers[i].valid>255)throw std::runtime_error("Paper metadata is outside its range.");
                result.words[i].paper_spread=static_cast<std::uint8_t>(papers[i].valid);
            }
            unsigned masked_words{},filled_words{};std::size_t mask_bytes{},fill_bytes{};
            for(std::size_t r=0;r<mask_requests.size();++r) {
                const auto& request=mask_requests[r];
                const auto* record=p.host_ink_mask_output.get()+request.output;
                if(record[5]!=InkCover::grown && record[5]!=InkCover::two_class && record[5]!=InkCover::thinned)continue;
                auto& word=result.words[static_cast<size_t>(request.colors)];
                InkCover cover;cover.width=static_cast<std::uint16_t>(request.width);cover.height=static_cast<std::uint16_t>(request.height);
                cover.cell=static_cast<std::uint8_t>(request.cell);cover.kind=record[5];
                cover.paper_insets=record[7];
                cover.dx=static_cast<std::int16_t>(-request.innerX);cover.dy=static_cast<std::int16_t>(-request.innerY);
                cover.box_width=static_cast<std::uint16_t>(request.innerWidth);cover.box_height=static_cast<std::uint16_t>(request.innerHeight);
                const auto u16=[&](int at){return record[at]|(record[at+1]<<8);};
                if(u16(0)!=request.width || u16(2)!=request.height || record[4]!=request.cell || record[6]>1 ||
                   static_cast<std::int16_t>(u16(8))!=cover.dx || static_cast<std::int16_t>(u16(10))!=cover.dy ||
                   u16(12)!=request.innerWidth || u16(14)!=request.innerHeight)
                    throw std::runtime_error("Ink mask metadata is invalid.");
                const auto bit_bytes=static_cast<std::size_t>(cover.stride())*cover.height,grid_bytes=static_cast<std::size_t>(cover.columns())*cover.rows()*3;
                cover.bits.assign(record+InkCover::header_bytes,record+InkCover::header_bytes+bit_bytes);
                cover.grid.assign(record+InkCover::header_bytes+bit_bytes,record+InkCover::header_bytes+bit_bytes+grid_bytes);
                const auto masked=cover.masked_pixels();
                if(!masked)continue;
                // Flat paper (decision 0026) or a background grid without visible
                // steps travels as one colour.
                std::array<int,3> low{255,255,255},high{},sum{};
                for(size_t k=0;k<cover.grid.size();k+=3)for(int c=0;c<3;++c){low[c]=std::min<int>(low[c],cover.grid[k+c]);high[c]=std::max<int>(high[c],cover.grid[k+c]);sum[c]+=cover.grid[k+c];}
                const bool uniform=high[0]-low[0]<=4 && high[1]-low[1]<=4 && high[2]-low[2]<=4;
                const bool flat=word.paper_spread<=flat_paper_limit || uniform;
                if(flat) {
                    const auto cells=static_cast<int>(cover.grid.size()/3);
                    std::array<std::uint8_t,3> one{};
                    for(int c=0;c<3;++c)one[c]=static_cast<std::uint8_t>(word.paper_spread<=flat_paper_limit?word.colors.background[c]:(sum[c]+cells/2)/cells);
                    cover.cell=0;cover.grid.assign(one.begin(),one.end());
                }
                // Round 9: the per-pixel fill on paper that is not flat, planned on the
                // GPU in request order while the packed buffer lasts; a word past it
                // keeps the grid.
                const auto counted=static_cast<std::uint32_t>(record[16])|(static_cast<std::uint32_t>(record[17])<<8)|
                                   (static_cast<std::uint32_t>(record[18])<<16)|(static_cast<std::uint32_t>(record[19])<<24);
                const int offset=cover_fill_off?-1:p.host_ink_fill_offsets.get()[r];
                if(offset>=0 && record[6]==1 && !flat && counted==masked && static_cast<std::size_t>(offset)+3ULL*masked<=fill_copy) {
                    const auto* from=p.host_ink_fill_packed.get()+offset;
                    cover.fill.assign(from,from+3ULL*masked);
                    fill_bytes+=cover.fill.size();++filled_words;
                }
                cover.validate();mask_bytes+=cover.encoded_bytes();++masked_words;
                word.ink_cover=std::make_shared<const InkCover>(std::move(cover));
            }
            if(diagnostic_trace)std::fprintf(diagnostic_output(),"{\"event\":\"paper_ring_profile\",\"words\":%zu,\"mask_requests\":%zu,\"masked_words\":%u,\"filled_words\":%u,\"mask_bytes\":%zu,\"fill_bytes\":%zu,\"fill_copy\":%zu,\"state_bytes\":%zu,\"wait_ms\":%.6f,\"ms\":%.6f}\n",
                result.words.size(),mask_requests.size(),masked_words,filled_words,mask_bytes,fill_bytes,fill_copy,mask_state,masks_ms,elapsed_ms(ring_started));
            // Private: one numeric row per mask request (box, kind, masked pixels); no text.
            if(diagnostic_trace && on_isolated_test_desktop() && verified::flag(L"OKUREAD_TEST_MASK_ROWS"))
                for(const auto& request:mask_requests) {
                    const auto* record=p.host_ink_mask_output.get()+request.output;
                    const auto& cover=result.words[static_cast<size_t>(request.colors)].ink_cover;
                    std::fprintf(diagnostic_output(),"{\"event\":\"ink_mask_request\",\"box\":[%d,%d,%d,%d],\"rectangle\":[%d,%d,%d,%d],\"kind\":%u,\"masked\":%u,\"fill\":%s,\"spread\":%u}\n",
                        request.x+request.innerX,request.y+request.innerY,request.innerWidth,request.innerHeight,request.x,request.y,request.width,request.height,
                        static_cast<unsigned>(record[5]),cover?cover->masked_pixels():0U,cover && !cover->fill.empty()?"true":"false",
                        static_cast<unsigned>(result.words[static_cast<size_t>(request.colors)].paper_spread));
                }
        }
        if(refuse_palette_measurement || refuse_palette_fit)
            std::fprintf(stderr,"{\"event\":\"private_palette_refusal\",\"measurements\":%u,\"fits\":%u,\"recognized_text_saved\":false}\n",refused_measurements,refused_fits);
        {
            std::vector<Word> kept_words;kept_words.reserve(result.words.size());
            std::vector<gpu::OrientedFit> kept_fits;kept_fits.reserve(result.words.size());
            for(size_t i=0;i<result.words.size();++i)if(!overlaps_privacy(result.words[i],masks)){
                kept_words.push_back(std::move(result.words[i]));
                kept_fits.push_back(final_fits.empty()?p.host_fits.get()[i]:final_fits[i]);
            }
            result.words=std::move(kept_words);
            // Council round 8: an outlined word measured inside out takes its row's colours.
            const auto recoloured=vote_row_colours<Word>(result.words);
            result.row_colour_votes=static_cast<unsigned>(recoloured.size());
            propagate_line_outlines<Word>(result.words);
            std::vector<StrokeVote> kept_votes(result.words.size());
            for(size_t i=0;i<result.words.size();++i)
                if(result.words[i].ink_fitted && std::find(recoloured.begin(),recoloured.end(),i)==recoloured.end())
                    kept_votes[i]=measure_word_stroke_vote(result.words[i].text,kept_fits[i],result.words[i].colors);
            smooth_line_weights<Word>(result.words,kept_votes);
        }
    }
    mark(&PipelineTiming::ink_ms);
    std::stable_sort(result.words.begin(),result.words.end(),[&](const Word& a,const Word& b) {
        if(a.line!=b.line)return a.line<b.line;
        const auto& q=candidates[a.line].quad;const float ux=q.xy[2]-q.xy[0],uy=q.xy[3]-q.xy[1];
        const auto& ea=a.order_edge;const auto& eb=b.order_edge;
        return (ea[0]+ea[2])*ux+(ea[1]+ea[3])*uy < (eb[0]+eb[2])*ux+(eb[1]+eb[3])*uy;
    });
    mark(&PipelineTiming::post_ms);
    if(probability_evidence){
        std::array<int,8> found{};check(cudaMemcpyAsync(found.data(),p.probability_counts.get(),sizeof(found),cudaMemcpyDeviceToHost,p.stream.get()),"probability_gate_counts");p.stream.wait();
        for(unsigned g=0;g<found.size();++g){
            std::vector<gpu::Region> regions(found[g]<=8192?found[g]:0);
            if(!regions.empty()){check(cudaMemcpyAsync(regions.data(),p.probability_regions[g].get(),regions.size()*sizeof(gpu::Region),cudaMemcpyDeviceToHost,p.stream.get()),"probability_gate_worklist");p.stream.wait();}
            std::sort(regions.begin(),regions.end(),[](const auto& a,const auto& b){return std::tie(a.y,a.x,a.width,a.height)<std::tie(b.y,b.x,b.width,b.height);});
            if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"{\"event\":\"probability_gate\",\"threshold\":%.7g,\"count\":%d,\"overflow\":%s,\"metadata_bytes\":%zu,\"regions\":[",probability_thresholds[g],found[g],found[g]>8192?"true":"false",sizeof(int)+regions.size()*sizeof(gpu::Region));
            for(size_t k=0;k<regions.size();++k){const auto r=regions[k];if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"%s[%d,%d,%d,%d]",k?",":"",r.x,r.y,r.x+r.width,r.y+r.height);}if(on_isolated_test_desktop())std::fprintf(diagnostic_output(),"]}\n");std::fflush(stdout);
        }
    }
    if(cancelled())return result;transaction.committed=true;p.cache.previous_work=p.cache.det_new+p.cache.det_hits+p.cache.rec_new+p.cache.rec_hits;p.cache.report();
    if(verified::flag(L"OKUREAD_TEST_GRAPH_TRACE")) {
        const auto a=p.detector.replay_stats(),b=p.recognizer.replay_stats();
        std::fprintf(stderr,"{\"event\":\"graph_replay_stats\",\"captures\":%llu,\"replays\":%llu,\"plain\":%llu,\"releases\":%llu,\"refused\":%llu,\"reservation_bytes\":%zu,\"peak_observed_bytes\":%llu,\"binds\":%llu,\"shortcuts\":%llu}\n",
            static_cast<unsigned long long>(a.captures+b.captures),static_cast<unsigned long long>(a.replays+b.replays),
            static_cast<unsigned long long>(a.plain+b.plain),static_cast<unsigned long long>(a.releases+b.releases),
            static_cast<unsigned long long>(a.refused+b.refused),replay_reservation_bytes(),
            static_cast<unsigned long long>(a.peak_observed_bytes+b.peak_observed_bytes),
            static_cast<unsigned long long>(a.binds+b.binds),static_cast<unsigned long long>(a.shortcuts+b.shortcuts));
    }
    if(verified::flag(L"OKUREAD_TEST_REQUEST_WARMUP_AFTER_IDLE"))p.warmup_last_request=std::chrono::steady_clock::now();
    if(result_cache){
        // Eight per-call bounded results. Eviction changes performance only;
        // every miss runs fresh. This host metadata is separate from VRAM.
        if(p.recent_results.size()==8)p.recent_results.pop_back();
        p.recent_results.insert(p.recent_results.begin(),{p.cache.source_identity,p.cache.token_identity,result});
    }
    if(result.detector_calls)p.analyzed.store(true,std::memory_order_relaxed);
    result.elapsed_ms=elapsed_ms(started);result.context_tensor_bytes=p.detector.memory_bytes()+p.recognizer.memory_bytes()+(p.proposal?p.proposal->memory_bytes():0)+(p.small_recognizer?p.small_recognizer->memory_bytes():0);return result;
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
            if(!name.starts_with(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\") || name.find(L"..")!=name.npos)throw std::invalid_argument("Private clock trace path invalid.");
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
okuread::prototype::ClockRequestState okuread::prototype::Pipeline::test_device_clock_request(int device) noexcept {try{return device_clocks().of(device).state();}catch(...){return {};}}

unsigned okuread::prototype::Pipeline::accelerator_count() const noexcept{return unsigned(bool(impl_->proposal))+unsigned(bool(impl_->small_recognizer));}

std::array<size_t,4> okuread::prototype::Pipeline::model_memory_bytes() const noexcept {const auto& p=*impl_;return {p.detector.memory_bytes(),p.recognizer.memory_bytes(),p.proposal?p.proposal->memory_bytes():0,p.small_recognizer?p.small_recognizer->memory_bytes():0};}
