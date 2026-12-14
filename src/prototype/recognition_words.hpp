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
// CTC centres can start inside the first glyph and end inside the last.
// A tile edge through that glyph may therefore leave a duplicate just
// outside the decoded span. Require the same letter at the cut-facing
// end, strong coverage in the original detector region and ink overlap
// in both decoded boxes. A real shortcut alongside a label must survive.
inline bool clipped_end_glyph(const Word& fragment,const gpu::Quad& piece,unsigned cut,
                              const Word& whole,const gpu::Quad& source) noexcept {
    if(fragment.text.size()!=1 || whole.text.size()<3 || fragment.reading_fallback || whole.reading_fallback ||
       (cut!=seam_cut_right && cut!=seam_cut_left))return false;
    const bool prefix=cut==seam_cut_right;
    if(fragment.text.front()!=(prefix?whole.text.front():whole.text.back()))return false;
    const auto w=source.xy[2]-source.xy[0],h=std::hypot(source.xy[6]-source.xy[0],source.xy[7]-source.xy[1]);
    if(!(w>=h && h>=2 && std::abs(source.xy[3]-source.xy[1])<=.25F*w))return false;
    gpu::Quad span{},glyph{};
    std::copy(whole.quad.begin(),whole.quad.end(),span.xy);
    std::copy(fragment.quad.begin(),fragment.quad.end(),glyph.xy);
    // The projected extent uses two edges as a local basis. Check all
    // four turns first so a folded or non-finite fourth corner cannot
    // provide the additional evidence needed for a boundary glyph.
    const auto convex=[](const gpu::Quad& q) {
        for(unsigned i=0;i<8;i+=2) {
            const auto j=(i+2)%8,k=(i+4)%8;
            const double ax=q.xy[i],ay=q.xy[i+1],bx=q.xy[j],by=q.xy[j+1];
            const double turn=(bx-ax)*(q.xy[k+1]-by)-(by-ay)*(q.xy[k]-bx);
            if(!std::isfinite(turn) || turn<=1e-6)return false;
        }
        return true;
    };
    if(!convex(source) || !convex(span) || !convex(piece) || !convex(glyph))return false;
    const auto within=[&](const gpu::Quad& q) {
        const auto e=seam_extent(source,q);
        if(!e.valid || e.a1-e.a0>.5F*e.length || e.a1-e.a0>e.thickness ||
           e.c0>.5F*e.thickness || e.c1<.5F*e.thickness)return false;
        const auto distance=prefix?e.a1:e.length-e.a0;
        return distance>0 && distance<=e.length*.5F && seam_window_cover(source,q,0)>=.85F &&
               seam_window_cover(span,q,0)>=.20F;
    };
    return within(piece) && within(glyph);
}

// A one/two-character reading from an ACTUALLY clipped internal detector tile
// can overlap its independently recognized whole word at a very different
// moment angle. Deduplicate only agreeing literals, never an arbitrary small
// number or a weaker whole-word guess. The caller supplies tile provenance;
// ordinary nearby/rotated text and outer-screen edges cannot enter this path.
inline bool clipped_fragment_of_word(const Word& fragment,const gpu::Quad& fragment_crop,bool clipped,
                                    const Word& whole,const gpu::Quad& whole_crop,bool whole_edge,
                                    unsigned cut=0) noexcept {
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
       fw>2*wh || fh>2*wh)return false;
    if(cut && clipped_end_glyph(fragment,fragment_crop,cut,whole,whole_crop))return true;
    if(wh>2*fh)return false;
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
    size_t first{},count{};int width{gpu::pack_width},gap{};bool packed{};
    gpu::PackLayout layout{};std::array<int,gpu::pack_capacity> slot_of{};
    [[nodiscard]] int rows() const noexcept { return packed?layout.rows:static_cast<int>(count); }
};
// A fallback can use one otherwise padded row. Never extend the last
// occupied row or change its column offsets. Only append to the final
// packed call of a run, before its geometry is uploaded to the device.
inline bool append_independent_row(RecognizerCall& call,int width) noexcept {
    auto& layout=call.layout;
    if(!call.packed || call.width!=gpu::pack_width || width<1 || width>gpu::pack_width ||
       layout.rows<1 || layout.rows>=gpu::recognition_batch ||
       layout.slots<1 || layout.slots>=gpu::pack_capacity || call.count!=size_t(layout.slots))return false;
    const int slot=layout.slots++,row=layout.rows++;
    layout.slot[slot]={static_cast<int>(call.first+call.count),row,0,width};
    layout.rowFirst[row+1]=slot+1;
    call.slot_of[call.count++]=slot;
    return true;
}

// A speculative reading is local to a single frame. An empty reading can
// be conclusive. A doubtful Small result is incomplete until Medium ran.
struct FlatReading {
    gpu::Quad source;
    std::vector<Word> words;
    bool ready{};

    [[nodiscard]] bool matches(const gpu::Quad& part) const noexcept {
        return ready && !part.internalEdges && !part.ribbon.valid && !part.ribbon.unsupported &&
               part.validWidth==source.validWidth &&
               std::equal(std::begin(part.xy),std::end(part.xy),std::begin(source.xy));
    }
};

// The routed order places all direct Medium crops after Small. Only its
// final, partially occupied W1024 call may share rows with Medium retries.
// Keep absolute crop indices so decoding restores the original reading order.
inline std::span<const size_t> medium_tail(const RecognizerCall& call,std::span<const size_t> order) noexcept {
    if(call.packed || call.width!=gpu::pack_width || call.count>=gpu::recognition_batch ||
       call.first>=order.size() || call.count!=order.size()-call.first)return {};
    return order.subspan(call.first);
}

inline int packed_crop_width(int valid_width) noexcept { return std::clamp(valid_width,1,gpu::pack_width); }
// Very short labels often include large top and bottom detector margins.
// Enlarge their ink in the 48-pixel model input only. Coordinates used for
// reading, masking and rendering always come from the original window.
inline void sample_short_label(gpu::Quad& input) noexcept {
    if(input.validWidth<=0 || input.validWidth>96 || input.internalEdges ||
       input.ribbon.valid || input.ribbon.unsupported)return;
    const auto height=recognition_height(input);
    if(!(height>0 && height<=48))return;
    // The smallest crops need all their vertical pixels. A lighter
    // horizontal stretch preserves tightly spaced menu and caption text.
    if(height<10) {
        if(input.validWidth<=80)input.validWidth=(input.validWidth*120+50)/100;
        return;
    }
    input.validWidth=(input.validWidth*135+50)/100;
    for(int j=0;j<2;++j)for(int axis=0;axis<2;++axis) {
        auto& top=input.xy[2*j+axis];
        auto& bottom=input.xy[6-2*j+axis];
        const auto inset=(bottom-top)*.10F;
        top+=inset;bottom-=inset;
    }
}

// Repeated square controls often leave only a few ink pixels in the
// centre of each detected box. Restrict the tighter field of view to
// groups with enough weak, isolated detections. Dates in a calendar and
// ordinary labels can have the same aspect ratio.
inline bool square_label(const gpu::Quad& q) noexcept {
    if(q.validWidth<44 || q.validWidth>60 || q.internalEdges || q.ribbon.valid || q.ribbon.unsupported)
        return false;
    const auto h=recognition_height(q);
    return h>=14 && h<=48;
}

inline bool square_label_group(std::span<const gpu::Quad> run) noexcept {
    if(run.size()<16)return false;
    size_t weak{};
    for(const auto& q:run)if(q.score<.8F && square_label(q))++weak;
    return weak>=16 && 4*weak>=run.size();
}

// Always resample the original window. Medium gets more context when
// Small is uncertain. Leave source coordinates and line identity alone.
inline gpu::Quad sample_square_label(const gpu::Quad& source,bool retry) noexcept {
    auto view=source;
    view.validWidth=(source.validWidth*(retry?115:125)+50)/100;
    const float dx=retry?.20F:.24F,dy=retry?.20F:.23F;
    for(int j=0;j<4;++j) {
        const auto p=recognition_at(source,j==0 || j==3?dx:1.F-dx,j<2?dy:1.F-dy);
        view.xy[2*j]=p[0];view.xy[2*j+1]=p[1];
    }
    return view;
}

inline bool conflicting_glyph(char first,std::span<const Word> retry) noexcept {
    return first && retry.size()==1 && retry[0].text.size()==1 && retry[0].text[0]!=first &&
           retry[0].confidence>=.8F && retry[0].confidence<.9F;
}

// The existing dense path handles 256+ crops. Below that threshold, packing
// many short labels is useful, but long phrases can lose letters to nearby
// slots. Check the entire Small run in rectified model columns. This does
// not depend on monitor size, language, screen position or a previous read.
inline constexpr int dense_run_minimum=256;
struct LabelPacking {
    int columns{},gap{};
};
inline LabelPacking label_packing(std::span<const int> widths) noexcept {
    const auto count=widths.size();
    if(count<64 || count>=dense_run_minimum)return {};
    constexpr int quarter=gpu::pack_width/4,gap=48;
    size_t columns{},compact{};
    int widest{};
    for(const auto width:widths) {
        const auto w=packed_crop_width(width);
        columns+=w;
        compact+=w>=96 && w<=quarter;
        widest=std::max(widest,w);
    }
    // Very short labels benefit from a two-timestep separator. Keep a
    // larger gap for mixed runs and require more evidence before packing.
    if(count>=96 && columns<=count*64)return {gpu::pack_width,16};
    // A small grid of codes can expand past 64 columns after resampling.
    // Leave five blank CTC steps when every code fits in an eighth of a row.
    if(count<128 && widest<=gpu::pack_width/8 && columns<=count*96)return {gpu::pack_width,40};
    if(count<192) {
        // Allow eight steps for mixed runs that can average four per row.
        constexpr int separator=64;
        if(count>=128 && columns>=count*96 && columns<=count*(quarter-separator))
            return {gpu::pack_width,separator};
        // A smaller grid can include a few headings or status fields.
        // Only share rows when nine in ten labels are themselves compact.
        if(compact*10>=count*9)return {gpu::pack_width,gap};
        return {};
    }
    // Keep wider labels on the reduced row budget. A full 768-column
    // row can contain two 288-column labels with space for their gap.
    if(columns>count*288)return {};
    // When an average label plus its gap occupies more than a quarter of
    // the row, limit total occupied columns. A single crop always fits.
    return {columns<=count*(quarter-gap)?gpu::pack_width:3*quarter,gap};
}

// Order-preserving first-fit packing of one homogeneous crop run. Each crop
// keeps its unchanged min(1024,validWidth) columns at an 8-pixel-aligned
// offset (one CTC timestep); consecutive crops in a row are separated by at
// least `gap` blank columns. A call holds at most `max_rows` rows and
// pack_capacity crops and consumes a contiguous crop range, so the caller's
// crop order and per-crop decoding are unchanged. A row accepts another crop
// only while it holds fewer than `row_crops` crops (0: unbounded) and its crop
// columns stay within `row_columns`; its first crop is always accepted.
// From single_start onward, every sample gets a row of its own even
// when its call also contains rows shared by several earlier samples.
inline std::vector<RecognizerCall> plan_recognizer_calls(std::span<const int> valid_widths,size_t first,size_t last,
        bool packed,int gap,int max_rows=gpu::recognition_batch,int width=gpu::pack_width,int row_crops=0,
        int row_columns=gpu::pack_width,size_t single_start=std::dynamic_extent) {
    if(last<first || last>valid_widths.size() || max_rows<1 || (packed && (max_rows>gpu::recognition_batch || width!=gpu::pack_width || gap<0 || gap%8 || gap>gpu::pack_width ||
       row_crops<0 || row_columns<1 || row_columns>gpu::pack_width)))
        throw std::invalid_argument("Recognizer call plan is invalid.");
    std::vector<RecognizerCall> calls;
    for(size_t next=first;next<last;) {
        RecognizerCall call;call.first=next;call.width=width;call.packed=packed;call.gap=packed?gap:0;
        if(!packed) {
            call.count=std::min<size_t>(static_cast<size_t>(max_rows),last-next);next+=call.count;
            for(size_t i=0;i<call.count;++i)call.slot_of[i%gpu::pack_capacity]=static_cast<int>(i);
            calls.push_back(call);continue;
        }
        std::array<int,gpu::recognition_batch> end{},crops{},columns{};int rows=0;std::vector<gpu::PackSlot> slots;
        while(next<last && slots.size()<static_cast<size_t>(gpu::pack_capacity)) {
            const int w=packed_crop_width(valid_widths[next]);int row=-1;
            for(int r=0;next<single_start && r<rows && row<0;++r)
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

struct RetryPlan {
    std::vector<size_t> order;
    std::vector<RecognizerCall> calls;
};

// Keep the W1024 binding and all original retry decisions. Narrow crops
// can share a row with crops of similar width. Long, curved and split
// crops and the last direct Medium samples each retain a full row. They
// can fill unused rows in the same batch as the shorter labels.
inline RetryPlan plan_label_retries(std::span<const size_t> retries,std::span<const size_t> direct,
                                    std::span<const gpu::Quad> crops) {
    constexpr size_t batch=gpu::recognition_batch;
    const auto count=retries.size()+direct.size();
    if(count<=batch || retries.size()<2)return {};
    const auto share=[&](size_t i) {
        const auto& q=crops[i];
        return q.validWidth>0 && q.validWidth<=320 && !q.ribbon.valid && !q.ribbon.unsupported && !q.internalEdges;
    };
    RetryPlan plan;
    plan.order.reserve(count);
    for(const auto i:retries)if(share(i))plan.order.push_back(i);
    const size_t shared=plan.order.size();
    if(shared<2)return {};
    std::stable_sort(plan.order.begin(),plan.order.end(),[&](size_t a,size_t b){
        return crops[a].validWidth<crops[b].validWidth;
    });
    for(const auto i:retries)if(!share(i))plan.order.push_back(i);
    plan.order.insert(plan.order.end(),direct.begin(),direct.end());
    std::vector<int> widths;
    widths.reserve(count);
    for(const auto i:plan.order)widths.push_back(crops[i].validWidth);
    plan.calls=plan_recognizer_calls(widths,0,count,true,48,gpu::recognition_batch,gpu::pack_width,0,
                                     gpu::pack_width,shared);
    // Changing the neighbouring pixels is only useful if a launch goes away.
    if(plan.calls.size()>=(count+batch-1)/batch)return {};
    return plan;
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
