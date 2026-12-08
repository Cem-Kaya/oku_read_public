#pragma once
// CPU CTC word decoding, shared by the worker and its window-free tests.
// Whitespace boundaries normalize to document word spacing; literal letters
// and punctuation are never removed or split to rescue confidence.
#include "pipeline.hpp"
#include "detection_merge.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>
#include <string_view>

namespace okuread::prototype {
// A one/two-character reading from an ACTUALLY clipped internal detector tile
// can overlap its independently recognized whole word at a very different
// moment angle. Deduplicate only agreeing literals, never an arbitrary small
// number or a weaker whole-word guess. The caller supplies tile provenance;
// ordinary nearby/rotated text and outer-screen edges cannot enter this path.
inline bool clipped_fragment_of_word(const Word& fragment,const gpu::Quad& fragment_crop,bool clipped,
                                    const Word& whole,const gpu::Quad& whole_crop,bool whole_edge) noexcept {
    if(!clipped || whole_edge || fragment.text.empty() || fragment.text.size()>2 ||
       whole.text.size()<=fragment.text.size() || whole.text.find(fragment.text)==std::string::npos ||
       fragment.needs_verification || whole.needs_verification || !fragment.geometry_valid || !whole.geometry_valid ||
       fragment.from_curve || whole.from_curve || fragment.confidence<.8F || whole.confidence<fragment.confidence ||
       !std::isfinite(fragment.confidence) || !std::isfinite(whole.confidence) ||
       fragment_crop.ribbon.valid || fragment_crop.ribbon.unsupported || whole_crop.ribbon.valid || whole_crop.ribbon.unsupported)
        return false;
    for(const unsigned char c:fragment.text)
        if(!((c>='0' && c<='9') || (c>='a' && c<='z') || (c>='A' && c<='Z')))return false;
    // Pipeline words have not yet passed the separate export text policy.
    // Keep this rescue within its unconditionally readable ASCII literals:
    // a confident pipe/control/unsupported token must not erase a readable
    // fragment and then itself be rejected at export. Non-ASCII and file-path
    // exceptions retain the pre-existing collection policy.
    constexpr std::string_view punctuation=".,;:!?'\"()[]-/&%$+=*#@_";
    for(const unsigned char c:whole.text)
        if(!((c>='0' && c<='9') || (c>='a' && c<='z') || (c>='A' && c<='Z')) &&
           punctuation.find(static_cast<char>(c))==std::string_view::npos)return false;
    const auto fw=std::hypot(fragment_crop.xy[2]-fragment_crop.xy[0],fragment_crop.xy[3]-fragment_crop.xy[1]);
    const auto fh=std::hypot(fragment_crop.xy[6]-fragment_crop.xy[0],fragment_crop.xy[7]-fragment_crop.xy[1]);
    const auto wh=std::hypot(whole_crop.xy[6]-whole_crop.xy[0],whole_crop.xy[7]-whole_crop.xy[1]);
    if(!std::isfinite(fw) || !std::isfinite(fh) || !std::isfinite(wh) || fw<2 || fh<2 || wh<2 ||
       fw>2*wh || fh>2*wh || wh>2*fh)return false;
    // Both the detector fragment's centre and its decoded word centre must
    // lie inside the complete word's own recognition span. No AABB-padding
    // allowance: an adjacent real digit must not be swallowed by its row.
    const auto inside=[&](const auto& points) {
        double x{},y{};for(unsigned k=0;k<4;++k){x+=points[2*k]*.25;y+=points[2*k+1]*.25;}
        for(unsigned k=0;k<4;++k) {
            const auto j=(k+1)%4,n=(k+2)%4;
            const double ax=whole.quad[2*k],ay=whole.quad[2*k+1],bx=whole.quad[2*j],by=whole.quad[2*j+1];
            const auto cross=(bx-ax)*(y-ay)-(by-ay)*(x-ax);
            const auto turn=(bx-ax)*(whole.quad[2*n+1]-by)-(by-ay)*(whole.quad[2*n]-bx);
            if(!std::isfinite(cross) || cross<0 || !std::isfinite(turn) || turn<=1e-6)return false;
        }
        return true;
    };
    return inside(fragment_crop.xy) && inside(fragment.quad);
}
// A different detector frame can make CTC join two already separated
// words. Use distinct positions spanning the replacement's band as
// evidence, even if the replacement dropped a letter as well as the gap.
// A single clipped prefix or suffix is free to grow.
inline bool seam_window_keeps_reading(std::span<const Word* const> tile,std::span<const Word* const> window) {
    const auto credible=[](const Word& word) {
        return !word.text.empty() && std::isfinite(word.confidence) && word.confidence>=.8F && !word.needs_verification;
    };
    if(std::none_of(window.begin(),window.end(),[&](const Word* word){return credible(*word);}))
        return std::none_of(tile.begin(),tile.end(),[&](const Word* word){return credible(*word);});
    for(const auto* word:window) {
        if(!credible(*word))continue;
        const std::string_view joined=word->text;
        gpu::Quad frame{};std::copy(word->quad.begin(),word->quad.end(),frame.xy);
        float prefix_end=std::numeric_limits<float>::infinity();
        float suffix_start=-std::numeric_limits<float>::infinity();
        float first_end=std::numeric_limits<float>::infinity();
        float last_start=-std::numeric_limits<float>::infinity();
        for(const auto* old:tile) {
            if(!credible(*old))continue;
            const bool prefix=old->text.size()<joined.size() && joined.starts_with(old->text);
            const bool suffix=old->text.size()<joined.size() && joined.ends_with(old->text);
            gpu::Quad piece{};std::copy(old->quad.begin(),old->quad.end(),piece.xy);
            const auto extent=seam_extent(frame,piece);
            if(!extent.valid || !seam_window_supports(frame,piece))continue;
            const auto along=extent.a1-extent.a0,across=extent.c1-extent.c0;
            // CTC can put either observation's ends slightly inside its ink.
            if(along<2 || across<2 || extent.a0<-.25F*extent.thickness || extent.a1>extent.length+.25F*extent.thickness ||
               extent.c0> .4F*extent.thickness || extent.c1< .6F*extent.thickness)continue;
            if(prefix)prefix_end=std::min(prefix_end,extent.a1);
            if(suffix)suffix_start=std::max(suffix_start,extent.a0);
            if(suffix_start-prefix_end>=std::max(2.F,.06F*extent.thickness))return false;
            // A substantial complete word, rather than a sliver of the
            // neighboring letter or the upper half of the whole caption.
            const float in_band=std::min(extent.thickness,extent.c1)-std::max(0.F,extent.c0);
            // Essentially the same word span offers no new source coverage.
            // Preserve a well-read tile word through small confidence shifts.
            const float along_overlap=std::min(extent.length,extent.a1)-std::max(0.F,extent.a0);
            if(old->geometry_valid && word->geometry_valid && old->confidence>=.9F &&
               word->confidence<old->confidence+.05F && old->text!=joined &&
               along_overlap>=.9F*std::max(along,extent.length) &&
               in_band>=.85F*std::max(across,extent.thickness))return false;
            if(in_band>=.65F*extent.thickness && along>=.4F*extent.thickness) {
                first_end=std::min(first_end,extent.a1);
                last_start=std::max(last_start,extent.a0);
                if(last_start-first_end>=std::max(2.F,.1F*extent.thickness))return false;
            }
        }
    }
    return true;
}
// One side of a horizontal tile overlap can lose a word gap while the
// opposing crop reads both words. The caller checks the common window and
// opposing cut sides. Require literal agreement and matching ink spans.
inline bool joined_seam_duplicate(const Word& joined,const Word& first,const Word& second) noexcept {
    const auto readable=[](const Word& word) {
        return word.text.size()>=2 && std::isfinite(word.confidence) && word.confidence>=.9F &&
            !word.needs_verification && word.geometry_valid && !word.from_curve && !word.reading_fallback;
    };
    if(!readable(joined) || !readable(first) || !readable(second) ||
       first.confidence<joined.confidence || second.confidence<joined.confidence ||
       joined.text.size()!=first.text.size()+second.text.size() ||
       !joined.text.starts_with(first.text) || !joined.text.ends_with(second.text))return false;
    if(!std::all_of(joined.text.begin(),joined.text.end(),[](unsigned char c) {
        return (c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9');
    }))return false;
    gpu::Quad frame{},prefix{},suffix{};
    std::copy(joined.quad.begin(),joined.quad.end(),frame.xy);
    std::copy(first.quad.begin(),first.quad.end(),prefix.xy);
    std::copy(second.quad.begin(),second.quad.end(),suffix.xy);
    const auto left=seam_extent(frame,prefix),right=seam_extent(frame,suffix);
    if(!left.valid || !right.valid || std::abs(left.dy)<.9F)return false;
    const auto overlaps_band=[](const SeamExtent& extent) {
        const float overlap=std::min(extent.thickness,extent.c1)-std::max(0.F,extent.c0);
        return overlap>=.35F*std::min(extent.thickness,extent.c1-extent.c0);
    };
    const auto slack=.25F*left.thickness;
    return overlaps_band(left) && overlaps_band(right) && std::abs(left.a0)<=slack &&
        std::abs(right.a1-left.length)<=slack && right.a0-left.a1>=2.F;
}

inline float recognition_width(const gpu::Quad& q) {
    return q.ribbon.valid ? static_cast<float>(q.ribbon.Width()) : std::hypot(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]);
}
inline float recognition_height(const gpu::Quad& q) {
    return q.ribbon.valid ? static_cast<float>(q.ribbon.Height()) : std::hypot(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);
}
inline std::array<float,2> recognition_at(const gpu::Quad& q,double u,double v) {
    if(q.ribbon.valid) { const auto p=q.ribbon.At(u,v);return {static_cast<float>(p.x),static_cast<float>(p.y)}; }
    return {static_cast<float>(q.xy[0]*(1-u)*(1-v)+q.xy[2]*u*(1-v)+q.xy[4]*u*v+q.xy[6]*(1-u)*v),
        static_cast<float>(q.xy[1]*(1-u)*(1-v)+q.xy[3]*u*(1-v)+q.xy[5]*u*v+q.xy[7]*(1-u)*v)};
}
// One recognizer inference over crops [first,first+count) of the uploaded
// geometry. Unpacked calls keep one crop per row at offset 0 (the previous
// layout). Packed calls place several crops side by side in W1024 rows.
struct RecognizerCall {
    size_t first{},count{};int width{gpu::pack_width};bool packed{};
    gpu::PackLayout layout{};std::array<int,gpu::pack_capacity> slot_of{};
    [[nodiscard]] int rows() const noexcept { return packed?layout.rows:static_cast<int>(count); }
};
inline int packed_crop_width(int valid_width) noexcept { return std::clamp(valid_width,1,gpu::pack_width); }
// Order-preserving first-fit packing of one homogeneous crop run. Each crop
// keeps its unchanged min(1024,validWidth) columns at an 8-pixel-aligned
// offset (one CTC timestep); consecutive crops in a row are separated by at
// least `gap` blank columns. A call holds at most `max_rows` rows and
// pack_capacity crops and consumes a contiguous crop range, so the caller's
// crop order and per-crop decoding are unchanged. A row accepts another crop
// only while it holds fewer than `row_crops` crops (0: unbounded) and its crop
// columns stay within `row_columns`; its first crop is always accepted.
inline std::vector<RecognizerCall> plan_recognizer_calls(std::span<const int> valid_widths,size_t first,size_t last,
        bool packed,int gap,int max_rows=gpu::recognition_batch,int width=gpu::pack_width,int row_crops=0,int row_columns=gpu::pack_width) {
    if(last<first || last>valid_widths.size() || max_rows<1 || (packed && (max_rows>gpu::recognition_batch || width!=gpu::pack_width || gap<0 || gap%8 || gap>gpu::pack_width ||
       row_crops<0 || row_columns<1 || row_columns>gpu::pack_width)))
        throw std::invalid_argument("Recognizer call plan is invalid.");
    std::vector<RecognizerCall> calls;
    for(size_t next=first;next<last;) {
        RecognizerCall call;call.first=next;call.width=width;call.packed=packed;
        if(!packed) {
            call.count=std::min<size_t>(static_cast<size_t>(max_rows),last-next);next+=call.count;
            for(size_t i=0;i<call.count;++i)call.slot_of[i%gpu::pack_capacity]=static_cast<int>(i);
            calls.push_back(call);continue;
        }
        std::array<int,gpu::recognition_batch> end{},crops{},columns{};int rows=0;std::vector<gpu::PackSlot> slots;
        while(next<last && slots.size()<static_cast<size_t>(gpu::pack_capacity)) {
            const int w=packed_crop_width(valid_widths[next]);int row=-1;
            for(int r=0;r<rows && row<0;++r)
                if(end[r]+w<=gpu::pack_width && (!row_crops || crops[r]<row_crops) && columns[r]+w<=row_columns)row=r;
            if(row<0) { if(rows==max_rows)break;row=rows++; }
            const int offset=end[row];
            slots.push_back({static_cast<int>(next),row,offset,w});
            end[row]=offset+(w+7)/8*8+gap;++crops[row];columns[row]+=w;++next;
        }
        std::stable_sort(slots.begin(),slots.end(),[](const gpu::PackSlot& a,const gpu::PackSlot& b){return a.row<b.row;});
        call.count=slots.size();call.layout.rows=rows;call.layout.slots=static_cast<int>(slots.size());
        for(int k=0;k<call.layout.slots;++k) {
            call.layout.slot[k]=slots[k];++call.layout.rowFirst[slots[k].row+1];
            call.slot_of[static_cast<size_t>(slots[k].crop)-call.first]=k;
        }
        for(int r=0;r<rows;++r)call.layout.rowFirst[r+1]+=call.layout.rowFirst[r];
        calls.push_back(call);
    }
    return calls;
}
// Offset of a slot's first timestep in its row, and its decoded token prefix.
inline const gpu::Token* call_tokens(const RecognizerCall& call,int sample,const gpu::Token* tokens,int steps) noexcept {
    if(!call.packed)return tokens+static_cast<size_t>(sample)*steps;
    const auto& slot=call.layout.slot[call.slot_of[static_cast<size_t>(sample)]];
    return tokens+static_cast<size_t>(slot.row)*steps+static_cast<size_t>(slot.offset)*steps/gpu::pack_width;
}
// Supply extra context for a source-verified outline retry. The caller
// checks that this is the only reading in the line before using the frame.
inline std::optional<std::array<float,8>> outline_edge_search(const Word& word,const gpu::Quad& line) {
    const double w=recognition_width(line),h=recognition_height(line);
    if(word.from_curve || line.ribbon.valid || line.ribbon.unsupported || h<64 || w<3*h ||
       w>20*h || !std::isfinite(w) || !std::isfinite(h))return {};
    const double ux=(line.xy[2]-line.xy[0])/w,uy=(line.xy[3]-line.xy[1])/w;
    const auto at=[&](const std::array<float,8>& q,int i){
        return ((q[i]-line.xy[0])*ux+(q[i+1]-line.xy[1])*uy)/w;
    };
    const double left=std::clamp(std::min(at(word.search_quad,0),at(word.quad,0)-.35*h/w),0.,1.);
    const double right=std::clamp(std::max(at(word.search_quad,2),at(word.quad,2)+.35*h/w),0.,1.);
    if((right-left)*w<4 || (at(word.search_quad,0)-left)*w+(right-at(word.search_quad,2))*w<2)return {};
    const auto a=recognition_at(line,left,0),b=recognition_at(line,right,0);
    const auto c=recognition_at(line,right,1),d=recognition_at(line,left,1);
    return std::array<float,8>{a[0],a[1],b[0],b[1],c[0],c[1],d[0],d[1]};
}
inline std::vector<Word> decode_recognition_words(const gpu::Quad& quad,std::span<const gpu::Token> tokens,int steps,const std::vector<std::string>& dictionary,unsigned line) {
    if (steps < 1) throw std::runtime_error("OCR token metadata is invalid.");
    std::vector<Word> words;std::string text;int first{},last{},count{};double confidence{};
    struct Span { double x0,x1,search0,search1; };std::vector<Span> spans;
    const auto flush=[&] {
        if(!text.empty() && count) {
            const double x0=std::max(0.0,(first-.5)/steps),x1=std::min(1.0,(last+1.5)/steps);
            const double context=2*recognition_height(quad)/std::max(1.0F,recognition_width(quad));
            if(!((quad.internalEdges&1 && x0<context) || (quad.internalEdges&2 && x1>1-context))) {
                Word word;word.text=text;word.confidence=std::clamp(static_cast<float>(confidence/count),0.0F,1.0F);word.line=line;
                const auto a=recognition_at(quad,x0,0),b=recognition_at(quad,x1,0),c=recognition_at(quad,x1,1),d=recognition_at(quad,x0,1);
                word.quad={a[0],a[1],b[0],b[1],c[0],c[1],d[0],d[1]};
                word.needs_verification=word.confidence<.8F;
                words.push_back(std::move(word));
                spans.push_back({x0,x1,std::max(0.0,x0-1.0/steps),std::min(1.0,x1+1.0/steps)});
            }
        }
        text.clear();count=0;confidence=0;
    };
    for(const auto& token:tokens) {
        if(token.id<=0 || static_cast<size_t>(token.id)>=dictionary.size() || token.first<0 || token.last<token.first || token.last>=steps ||
            !std::isfinite(token.confidence) || token.confidence<0 || token.confidence>1.0001F)throw std::runtime_error("OCR token metadata is invalid.");
        if(dictionary[token.id]==" " || dictionary[token.id]=="\xE3\x80\x80")flush();
        else { if(text.empty())first=token.first;last=token.last;text+=dictionary[token.id];confidence+=token.confidence;++count; }
    }
    flush();
    for(size_t i=0;i<words.size();++i) {
        auto& word=words[i];const auto span=spans[i];
        const auto s0=i?std::max(span.search0,(spans[i-1].x1+span.x0)*.5):span.search0;
        const auto s1=i+1<words.size()?std::min(span.search1,(span.x1+spans[i+1].x0)*.5):span.search1;
        const auto a=recognition_at(quad,s0,0),b=recognition_at(quad,s1,0),c=recognition_at(quad,s1,1),d=recognition_at(quad,s0,1);
        word.search_quad={a[0],a[1],b[0],b[1],c[0],c[1],d[0],d[1]};
        word.from_curve=quad.ribbon.valid || quad.ribbon.unsupported;
        word.curve_error=quad.ribbon.valid?static_cast<float>(quad.ribbon.Error(span.x0,span.x1)):quad.ribbon.unsupported?-1.0F:0;
        const auto own_height=std::hypot(word.quad[6]-word.quad[0],word.quad[7]-word.quad[1]);
        word.geometry_valid=!quad.ribbon.unsupported && (!quad.ribbon.valid || quad.ribbon.Error(s0,s1)<=std::min(ribbon::kMaximumWordErrorPx,ribbon::kMaximumWordErrorHeight*own_height));
        word.independently_qualified_rectangle=!word.from_curve && word.geometry_valid;
        // A valid recognition crop can have a word too curved for an aligned
        // visual replacement. Preserve its readable OCR; an unsupported crop
        // hypothesis still requires manual verification.
        if(quad.ribbon.unsupported)word.needs_verification=true;
    }
    return words;
}
}
