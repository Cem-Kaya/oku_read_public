#pragma once
#include "source_line.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <optional>

namespace okuread::reading_fixture {
inline bool source_boxes_overlap(SourceBox a,SourceBox b) {
    return a.x<b.right() && b.x<a.right() && a.y<b.bottom() && b.y<a.bottom();
}
// A tiny, unfitted duplicate letter must not occupy the target of a fitted
// whole word. This only removes its positioned target; document text is built
// independently. Deliberate fitted text, other literals and large fragments
// retain the established overlap policy.
inline bool fitted_word_covers_reading_fragment(const SourceWord& fragment,const SourceWord& whole) {
    if(fragment.drawing!=SourceWord::Drawing::unfitted_ink || fragment.can_draw() ||
       fragment.text.empty() || fragment.text.size()>2 || whole.text.size()<fragment.text.size()+3 ||
       !whole.has_quad || !whole.can_draw() || whole.drawing==SourceWord::Drawing::curved ||
       whole.box.width<3LL*fragment.box.width || whole.box.height<2LL*fragment.box.height)return false;
    const auto fold=[](text_unit c){return c>=OKUREAD_TEXT('A') && c<=OKUREAD_TEXT('Z')?text_unit(c+(OKUREAD_TEXT('a')-OKUREAD_TEXT('A'))):c;};
    for(const auto c:fragment.text)if(fold(c)<OKUREAD_TEXT('a') || fold(c)>OKUREAD_TEXT('z'))return false;
    bool agrees=false;
    for(size_t i=0;i+fragment.text.size()<=whole.text.size();++i) {
        bool equal=true;for(size_t j=0;j<fragment.text.size();++j)equal=equal && fold(fragment.text[j])==fold(whole.text[i+j]);
        agrees=agrees || equal;
    }
    if(!agrees)return false;
    const auto width=std::max<std::int64_t>(0,std::min(fragment.box.right(),whole.box.right())-std::max(fragment.box.x,whole.box.x));
    const auto height=std::max<std::int64_t>(0,std::min(fragment.box.bottom(),whole.box.bottom())-std::max(fragment.box.y,whole.box.y));
    return width*height*5>=std::int64_t(fragment.box.width)*fragment.box.height*4;
}
inline bool fitted_word_covers_partial_reading(const SourceWord& part,const SourceWord& whole);
inline bool isolated_fitted_word_covers_reading_fragment(const SourceWord& fragment,std::span<const SourceWord* const> neighbours) {
    for(const auto* whole:neighbours) {
        if(!fitted_word_covers_reading_fragment(fragment,*whole))continue;
        unsigned covered{};bool clear=true;
        for(const auto* other:neighbours) {
            if(other==whole || !source_boxes_overlap(whole->box,other->box))continue;
            if(fitted_word_covers_reading_fragment(*other,*whole))++covered;
            else if(!fitted_word_covers_partial_reading(*other,*whole)){clear=false;break;}
        }
        // A one-for-one replacement with no unrelated blocker preserves
        // positioned coverage. Multiple fragments need a separate policy.
        if(clear && covered==1)return true;
    }
    return false;
}
// A fitted partial reading of a word (a prefix, suffix or inner run of its
// letters, case-folded) lying inside a fitted whole word must not take the
// whole word's positioned target first and squeeze it into a strip. Measured
// on the generated placement corpus, such same-line partial readings were the
// largest cause of fitted words drawn approximately. Only the shorter
// reading's drawing target is removed; document text is independent.
// Geometry first: at least 80% of the part's box inside the whole's box, its
// centre inside the whole's quad (not merely its axis-aligned box, which a
// tilted word inflates over the next line) and a comparable height.
inline bool fitted_word_covers_partial_reading(const SourceWord& part,const SourceWord& whole) {
    if(&part==&whole || !part.can_draw() || !whole.can_draw() || !whole.has_quad || whole.drawing==SourceWord::Drawing::curved ||
       part.text.empty() || whole.text.size()<part.text.size()+1)return false;
    const auto width=std::max<std::int64_t>(0,std::min(part.box.right(),whole.box.right())-std::max(part.box.x,whole.box.x));
    const auto height=std::max<std::int64_t>(0,std::min(part.box.bottom(),whole.box.bottom())-std::max(part.box.y,whole.box.y));
    if(width*height*5<std::int64_t(part.box.width)*part.box.height*4)return false;
    const auto& q=whole.quad;
    const double cx=part.box.x+part.box.width*.5-whole.box.x,cy=part.box.y+part.box.height*.5-whole.box.y;
    int sign=0;
    for(int k=0;k<4;++k) {
        const double ax=q[2*k],ay=q[2*k+1],bx=q[(2*k+2)%8],by=q[(2*k+3)%8];
        const double cross=(bx-ax)*(cy-ay)-(by-ay)*(cx-ax);
        const int s=cross>0?1:cross<0?-1:0;
        if(s && sign && s!=sign)return false;
        if(s)sign=s;
    }
    const double whole_height=(std::hypot(q[6]-q[0],q[7]-q[1])+std::hypot(q[4]-q[2],q[5]-q[3]))*.5;
    if(part.box.height<.6*whole_height || part.box.height>1.4*whole_height)return false;
    const auto fold=[](text_unit c){return c>=OKUREAD_TEXT('A') && c<=OKUREAD_TEXT('Z')?text_unit(c+(OKUREAD_TEXT('a')-OKUREAD_TEXT('A'))):c;};
    for(size_t i=0;i+part.text.size()<=whole.text.size();++i) {
        bool equal=true;for(size_t j=0;equal && j<part.text.size();++j)equal=fold(part.text[j])==fold(whole.text[i+j]);
        if(equal)return true;
    }
    return false;
}
// Yield only to a whole word that will keep its target: every other word
// overlapping it must itself be a partial or fragment of it. Two disjoint
// partials spanning one reading suggest a merged reading of separate words
// (a missed space), so neither yields and ordinary arbitration applies.
inline bool fitted_partial_reading(const SourceWord& part,std::span<const SourceWord* const> neighbours) {
    for(const auto* whole:neighbours) {
        if(!fitted_word_covers_partial_reading(part,*whole))continue;
        bool clear=true;
        for(const auto* other:neighbours) {
            if(other==whole || other==&part || !source_boxes_overlap(whole->box,other->box))continue;
            if(fitted_word_covers_partial_reading(*other,*whole)) {
                if(!source_boxes_overlap(other->box,part.box)){clear=false;break;}
            }
            else if(!fitted_word_covers_reading_fragment(*other,*whole)){clear=false;break;}
        }
        if(clear)return true;
    }
    return false;
}
// Preserve an already qualified drawing across a single horizontal rounding
// seam. Keep the original global frame and clip its one-column fringe; never
// rescale/refit its glyphs or grant drawing to an unfitted word. Vertical or
// later neighbour trims stay reading only. Disjoint AABBs remain mandatory.
inline bool preserve_horizontal_fringe_drawing(const SourceWord& original,SourceWord& trimmed) {
    const auto& a=original.box;const auto& b=trimmed.box;
    if(!original.has_quad || !original.can_draw() || original.drawing==SourceWord::Drawing::curved ||
       a.height<8 || a.width<2LL*a.height || a.width-b.width!=1 || a.height!=b.height || a.y!=b.y ||
       (b.x!=a.x && b.x!=a.x+1))return false;
    const auto before=source_projection(original.quad,a.width,a.height);
    if(!before || before->height<8 || before->width<2*before->height)return false;
    for(unsigned i=0;i<4;++i)
        if(original.quad[2*i]<-.5001 || original.quad[2*i]>a.width+.5001)return false;
    // Restrict this prototype rescue to ordinary horizontal text baselines.
    for(const auto& edge:{std::pair{0U,1U},std::pair{3U,2U}}) {
        const auto dx=original.quad[edge.second*2]-original.quad[edge.first*2];
        const auto dy=original.quad[edge.second*2+1]-original.quad[edge.first*2+1];
        if(dx<=0 || std::abs(dy)*4>dx)return false;
    }
    auto quad=original.quad;
    for(unsigned i=0;i<4;++i)quad[2*i]=original.quad[2*i]+static_cast<float>(a.x-b.x);
    if(!source_projection(quad,b.width,b.height))return false;
    trimmed.quad=quad;trimmed.has_quad=true;trimmed.drawing=original.drawing;
    return true;
}
// Projected words sharing an oblique edge can acquire a one-pixel overlap
// when their axis-aligned hit boxes are rounded. Preserve a centre-containing
// reading target by trimming that fringe; only the bounded horizontal helper
// above may retain existing replacement-ink authority.
// Substantial overlap, duplicate/contained words and unusably small targets
// remain refused. This never moves or enlarges another word's target.
// The caller carries this common vertical band across the whole candidate
// line, including words not selected yet. Trimming one word must not turn a
// valid four-pixel common band into a snapshot-wide validation failure.
inline std::optional<SourceWord> reading_overlap_fallback(
    const SourceWord& original,std::span<const SourceBox> accepted,
    std::int64_t common_top=std::numeric_limits<std::int32_t>::min(),
    std::int64_t common_bottom=std::numeric_limits<std::int32_t>::max(),
    std::span<const SourceBox> neighbours={}) {
    auto word=original;bool trimmed=false;
    const auto center_x=std::int64_t(original.box.x)+original.box.width/2,
               center_y=std::int64_t(original.box.y)+original.box.height/2;
    for(const auto other:accepted) {
        if(!source_boxes_overlap(word.box,other))continue;
        const auto box=word.box;
        std::optional<SourceBox> best;
        const auto consider=[&](SourceBox candidate) {
            const auto removed_x=box.width-candidate.width,removed_y=box.height-candidate.height;
            if(candidate.width<4 || candidate.height<4 || removed_x<0 || removed_y<0 || removed_x+removed_y!=1 ||
               std::min(common_bottom,candidate.bottom())-std::max(common_top,std::int64_t(candidate.y))<4 ||
               candidate.x>center_x || center_x>=candidate.right() || candidate.y>center_y || center_y>=candidate.bottom() ||
               source_boxes_overlap(candidate,other))return;
            if(!best || std::int64_t(candidate.width)*candidate.height>std::int64_t(best->width)*best->height)best=candidate;
        };
        if(other.right()==std::int64_t(box.x)+1)consider({box.x+1,box.y,box.width-1,box.height});
        if(other.x==box.right()-1)consider({box.x,box.y,box.width-1,box.height});
        if(other.bottom()==std::int64_t(box.y)+1)consider({box.x,box.y+1,box.width,box.height-1});
        if(other.y==box.bottom()-1)consider({box.x,box.y,box.width,box.height-1});
        if(!best)return {};
        word.box=*best;trimmed=true;
    }
    if(trimmed) {
        // A rescued, reading-only box must not displace a later original
        // target. Its sloping descender can extend into the next row even
        // though the initial conflict was only a one-pixel horizontal seam.
        // Clip that reading-only fringe before publication; never move its
        // centre, trim more than a quarter of either dimension, or let the
        // adjusted target acquire new drawing authority. Only a final single
        // horizontal trim can retain an already qualified original mapping.
        for(const auto other:neighbours) {
            if((other.x==original.box.x && other.y==original.box.y && other.width==original.box.width && other.height==original.box.height) ||
               !source_boxes_overlap(word.box,other))continue;
            const auto box=word.box;std::optional<SourceBox> best;
            const auto consider=[&](SourceBox candidate) {
                if(candidate.width<4 || candidate.height<4 ||
                   original.box.width-candidate.width>std::max(1,original.box.width/4) ||
                   original.box.height-candidate.height>std::max(1,original.box.height/4) ||
                   candidate.x>center_x || center_x>=candidate.right() || candidate.y>center_y || center_y>=candidate.bottom() ||
                   std::min(common_bottom,candidate.bottom())-std::max(common_top,std::int64_t(candidate.y))<4 ||
                   source_boxes_overlap(candidate,other))return;
                if(!best || std::int64_t(candidate.width)*candidate.height>std::int64_t(best->width)*best->height)best=candidate;
            };
            if(other.right()>box.x && other.right()<box.right())
                consider({static_cast<int>(other.right()),box.y,static_cast<int>(box.right()-other.right()),box.height});
            if(other.x>box.x && other.x<box.right())consider({box.x,box.y,other.x-box.x,box.height});
            if(other.bottom()>box.y && other.bottom()<box.bottom())
                consider({box.x,static_cast<int>(other.bottom()),box.width,static_cast<int>(box.bottom()-other.bottom())});
            if(other.y>box.y && other.y<box.bottom())consider({box.x,box.y,box.width,other.y-box.y});
            if(!best)return {};
            word.box=*best;
        }
        if(!preserve_horizontal_fringe_drawing(original,word)) {
            word.drawing=SourceWord::Drawing::unfitted_ink;word.has_quad=false;word.quad={};word.letters={};word.seeded_bands=false;
        }
        // Round 9: a trimmed box keeps the whole cover measured on the original.
        word.ink_cover=rebase_ink_cover(original.ink_cover,word.box.x-original.box.x,word.box.y-original.box.y,word.box.width,word.box.height);
        if(!cover_near_word(word))word.ink_cover.reset();
    }
    return word;
}
}
