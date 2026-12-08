#pragma once
#include "reading_blocks.hpp"
#include <cstdlib>
#include <unordered_map>

namespace okuread::reading_fixture {
// Comparisons concern the current accepted result, never cached OCR evidence.
// Origin is export-local and is intentionally absent from rendered identity.
// covers: the opt-in cover is on, so a changed ink mask or background redraws.
inline bool same_word_style(const SourceWord& a,const SourceWord& b,bool covers=false) {
    return (!covers || same_ink_cover(a.ink_cover,b.ink_cover)) && a.text==b.text && a.has_colors==b.has_colors &&
           (!a.has_colors || (a.foreground==b.foreground && a.background==b.background)) && a.flat_paper==b.flat_paper &&
           a.weight_tier==b.weight_tier && a.has_outline==b.has_outline &&
           (!a.has_outline || (a.outline==b.outline && a.outline_width==b.outline_width)) &&
           a.drawing==b.drawing && a.has_quad==b.has_quad && a.quad==b.quad &&
           a.seeded_bands==b.seeded_bands && a.letters.count==b.letters.count && std::memcmp(a.letters.values,b.letters.values,a.letters.count*sizeof(LetterBand))==0 &&
           a.approximate==b.approximate && a.displaced==b.displaced;
}
inline bool same_line(const SourceLine& a,const SourceLine& b,bool drawing=true,int tolerance=0,bool covers=false) {
    if(!same_monitor(a.monitor,b.monitor) || a.words.size()!=b.words.size())return false;
    for(std::size_t i=0;i<a.words.size();++i) {
        const auto& x=a.words[i];const auto& y=b.words[i];
        if(drawing?!same_word_style(x,y,covers):x.text!=y.text)return false;
        if(std::abs(std::int64_t(x.box.x)-y.box.x)>tolerance ||
           std::abs(std::int64_t(x.box.y)-y.box.y)>tolerance ||
           std::abs(x.box.right()-y.box.right())>tolerance ||
           std::abs(x.box.bottom()-y.box.bottom())>tolerance)return false;
    }
    return true;
}
inline bool same_block(const SourceLines& a,const ReadingBlock& x,
                       const SourceLines& b,const ReadingBlock& y,bool drawing=true,bool covers=false) {
    if(!same_monitor(x.bounds,y.bounds) || x.lines.size()!=y.lines.size() || (!drawing && x.text!=y.text))return false;
    // Round 10: a reading target's shape follows its words' targets.
    if(!drawing && (x.targets.size()!=y.targets.size() ||
       !std::equal(x.targets.begin(),x.targets.end(),y.targets.begin(),[](SourceBox p,SourceBox q){return same_monitor(p,q);})))return false;
    for(std::size_t i=0;i<x.lines.size();++i)
        if(!same_line(a.lines[x.lines[i]],b.lines[y.lines[i]],drawing,0,covers))return false;
    return true;
}
inline bool same_reading_content(const SourceLines& a,const ReadingBlock& x,const SourceLines& b,const ReadingBlock& y) {
    // Detector/fallback segmentation is not accessible content. The same
    // literal paragraph keeps its provider while its fresh layout is staged
    // separately. Occurrence identity still requires mutual spatial matching.
    return x.text==y.text && !x.lines.empty() && !y.lines.empty() &&
        same_monitor(a.lines[x.lines.front()].monitor,b.lines[y.lines.front()].monitor);
}
struct OverlayStability {
    unsigned words{},projected_words{},motion_words{},reverted_words{},abandoned{},consensus_words{};
    unsigned candidate_checks{},ambiguous_words{},shape_rejections{},position_rejections{},colour_changes{};
};
inline constexpr int overlay_anchor_pixels=64;
// Only placement participates in this dead band. A fresh colour remains fresh;
// it must not make an unchanged neighbour jump. Projected words compare their
// actual desktop corners, rather than requiring bit-identical local floats.
// The owner requested a 50–100 pixel POSITION dead band. Shape/size noise is
// still limited to one pixel, so this never masks a real font-size change.
inline bool near_word_anchor(const SourceWord& anchor,const SourceWord& fresh,OverlayStability* measured=nullptr) {
    if(anchor.text!=fresh.text || anchor.drawing!=fresh.drawing || anchor.has_quad!=fresh.has_quad ||
       anchor.approximate!=fresh.approximate || anchor.displaced!=fresh.displaced)return false;
    if(std::abs(std::int64_t(anchor.box.x)-fresh.box.x)>overlay_anchor_pixels ||
       std::abs(std::int64_t(anchor.box.y)-fresh.box.y)>overlay_anchor_pixels ||
       std::abs(anchor.box.right()-fresh.box.right())>overlay_anchor_pixels ||
       std::abs(anchor.box.bottom()-fresh.box.bottom())>overlay_anchor_pixels){
        if(measured)++measured->position_rejections;return false;
    }
    const auto size_noise=anchor.has_quad?2:1;
    if(std::abs(std::int64_t(anchor.box.width)-fresh.box.width)>size_noise ||
       std::abs(std::int64_t(anchor.box.height)-fresh.box.height)>size_noise){
        if(measured)++measured->shape_rejections;return false;
    }
    // Export rounds the box origin separately from its fractional corners.
    // Remove a COMMON DESKTOP translation, not the rounded-box translation:
    // crossing a half-pixel boundary must not invent a shape change.
    const double dx=double(fresh.box.x)+fresh.quad[0]-anchor.box.x-anchor.quad[0];
    const double dy=double(fresh.box.y)+fresh.quad[1]-anchor.box.y-anchor.quad[1];
    if(anchor.has_quad)for(std::size_t i=0;i<anchor.quad.size();++i) {
        const auto old_origin=i%2?anchor.box.y:anchor.box.x;
        const auto new_origin=i%2?fresh.box.y:fresh.box.x;
        const auto delta=(double(new_origin)+fresh.quad[i])-(double(old_origin)+anchor.quad[i]);
        if(std::abs(delta)>overlay_anchor_pixels){if(measured)++measured->position_rejections;return false;}
        if(std::abs(delta-(i%2?dy:dx))>1){if(measured)++measured->shape_rejections;return false;}
    }
    return true;
}
// Pair fresh WORDS one-to-one across line segmentation. An edited neighbour,
// new line id or harmless colour variation cannot disable their anchoring.
// Every box edge and projected corner stays within 64 physical pixels of the
// displayed anchor. Always compare to that anchor, never a running average:
// repeated jitter cannot drift. Text edits, omissions, ambiguity, changed
// drawing eligibility and movement beyond the bound win immediately.
inline unsigned stabilize_overlay(const SourceLines& displayed,SourceLines& fresh,OverlayStability* measured=nullptr) {
    if(measured)*measured={};
    if(displayed.lines.empty() || fresh.lines.empty())return 0;
    struct WordRef {std::size_t line,word;};
    const auto refs=[](const SourceLines& batch){
        std::vector<WordRef> result;
        for(std::size_t line=0;line<batch.lines.size();++line)
            for(std::size_t word=0;word<batch.lines[line].words.size();++word)result.push_back({line,word});
        return result;
    };
    const auto old=refs(displayed),next=refs(fresh);
    std::vector<std::size_t> line_start(fresh.lines.size()+1);
    for(std::size_t l=0;l<fresh.lines.size();++l)line_start[l+1]=line_start[l]+fresh.lines[l].words.size();
    OverlayStability counts;
    // A larger radius can contain repeated labels. Require a mutual nearest
    // occurrence, with a four-pixel gap to either runner-up. If another copy
    // lies in range, only a tiny (at most four-pixel) offset is trusted. Never
    // infer a large relocation of repeated text from nearest distance alone.
    // A tie is not resolved by source order; no old word serves two fresh ones.
    struct Match {
        std::size_t index{SIZE_MAX};std::int64_t best{INT64_MAX},second{INT64_MAX};
        void consider(std::size_t at,std::int64_t distance) {
            if(distance<best){second=best;best=distance;index=at;}
            else second=std::min(second,distance);
        }
        bool clear() const {return index!=SIZE_MAX && (second==INT64_MAX || (best<=4 && second-best>=4));}
    };
    // Index current text only for this publication. Unique labels no longer
    // compare strings against all 2048 old words on the UI thread.
    std::unordered_map<std::wstring_view,std::vector<std::size_t>> old_text;
    for(std::size_t o=0;o<old.size();++o)old_text[displayed.lines[old[o].line].words[old[o].word].text].push_back(o);
    const auto old_y=[&](std::size_t o){return displayed.lines[old[o].line].words[old[o].word].box.y;};
    for(auto& [text,indices]:old_text){(void)text;std::sort(indices.begin(),indices.end(),[&](auto a,auto b){return old_y(a)<old_y(b);});}
    std::vector<Match> from_new(next.size()),from_old(old.size());
    for(std::size_t n=0;n<next.size();++n) {
        const auto [line,word]=next[n];
        const auto found=old_text.find(fresh.lines[line].words[word].text);
        if(found==old_text.end())continue;
        const auto y=fresh.lines[line].words[word].box.y;
        const auto first=std::lower_bound(found->second.begin(),found->second.end(),std::int64_t(y)-overlay_anchor_pixels,
            [&](auto o,auto minimum){return old_y(o)<minimum;});
        for(auto at=first;at!=found->second.end() && old_y(*at)<=std::int64_t(y)+overlay_anchor_pixels;++at) {
            const auto o=*at;
            const auto& anchor=displayed.lines[old[o].line].words[old[o].word];
            const auto& observed=fresh.lines[line].words[word];
            ++counts.candidate_checks;
            if(same_monitor(displayed.lines[old[o].line].monitor,fresh.lines[line].monitor) &&
               near_word_anchor(anchor,observed,&counts)) {
                const auto distance=std::max(std::abs(std::int64_t(anchor.box.x)-observed.box.x),
                                             std::abs(std::int64_t(anchor.box.y)-observed.box.y));
                from_new[n].consider(o,distance);from_old[o].consider(n,distance);
            }
        }
    }
    std::vector<std::size_t> candidate(next.size(),SIZE_MAX);
    for(std::size_t n=0;n<next.size();++n)if(from_new[n].clear()) {
        const auto o=from_new[n].index;
        if(from_old[o].clear() && from_old[o].index==n)candidate[n]=o;
    }
    const auto displacement=[&](std::size_t n,std::size_t o){
        const auto& a=displayed.lines[old[o].line].words[old[o].word].box;
        const auto& b=fresh.lines[next[n].line].words[next[n].word].box;
        return std::pair{std::int64_t(b.x)-a.x,std::int64_t(b.y)-a.y};
    };
    // Two independently unambiguous line-mates can identify an occurrence of
    // "the" or "0". A repeated word alone still cannot authorize a large
    // match. Require one old row, agreeing shifts, a unique residual and a
    // one-to-one claim; never settle ties by source order.
    struct Consensus {std::size_t old_line{SIZE_MAX};std::int64_t x{},y{};unsigned votes{};bool conflicted{};};
    std::vector<Consensus> rows(fresh.lines.size());
    std::vector<bool> independent(next.size()),claimed(old.size());
    for(std::size_t n=0;n<next.size();++n)if(candidate[n]!=SIZE_MAX && from_new[n].second==INT64_MAX && from_old[candidate[n]].second==INT64_MAX){
        independent[n]=true;claimed[candidate[n]]=true;
        auto& row=rows[next[n].line];const auto o=candidate[n];const auto [dx,dy]=displacement(n,o);
        if(!row.votes){row.old_line=old[o].line;row.x=dx;row.y=dy;}
        else if(row.old_line!=old[o].line || std::abs(row.x-dx)>2 || std::abs(row.y-dy)>2)row.conflicted=true;
        ++row.votes;
    }
    // Keep the existing mutual four-pixel match when it agrees with this
    // row. Consensus extends that policy; it must not narrow its dead band.
    for(std::size_t n=0;n<next.size();++n)if(!independent[n]){
        const auto& row=rows[next[n].line];
        if(row.votes<2 || row.conflicted)continue;
        if(candidate[n]!=SIZE_MAX && old[candidate[n]].line==row.old_line){
            const auto [dx,dy]=displacement(n,candidate[n]);
            if(std::max(std::abs(dx-row.x),std::abs(dy-row.y))<=4)continue;
        }
        candidate[n]=SIZE_MAX;
    }
    // Claim ALL surviving mutual matches before proposing extensions, even
    // on rows with no consensus. No old occurrence can serve two new words.
    for(const auto o:candidate)if(o!=SIZE_MAX)claimed[o]=true;
    std::vector<std::size_t> proposed(next.size(),SIZE_MAX);
    std::vector<unsigned> claims(old.size());
    for(std::size_t n=0;n<next.size();++n)if(candidate[n]==SIZE_MAX){
        const auto& row=rows[next[n].line];
        if(row.votes<2 || row.conflicted)continue;
        const auto& observed=fresh.lines[next[n].line].words[next[n].word];
        const auto found=old_text.find(observed.text);if(found==old_text.end())continue;
        Match residual;
        for(const auto o:found->second)if(old[o].line==row.old_line && !claimed[o]){
            const auto& anchor=displayed.lines[old[o].line].words[old[o].word];
            if(!near_word_anchor(anchor,observed))continue;
            const auto [dx,dy]=displacement(n,o);
            const auto distance=std::max(std::abs(dx-row.x),std::abs(dy-row.y));
            if(distance<=2)residual.consider(o,distance);
        }
        if(residual.index!=SIZE_MAX && residual.second==INT64_MAX){proposed[n]=residual.index;++claims[residual.index];}
    }
    for(std::size_t n=0;n<next.size();++n)if(proposed[n]!=SIZE_MAX && claims[proposed[n]]==1){
        candidate[n]=proposed[n];++counts.consensus_words;
    }
    // Follow coherent movement instead of pinning a scrolled/moved block.
    // Four matching words on at least two old AND fresh rows, moving together
    // by more than eight pixels, are independent evidence of a layout move.
    // Only those moving words bypass the dead band; stationary words retain
    // their own anchors. This observes OCR geometry, never input or app state.
    std::vector<bool> moving(next.size());
    for(std::size_t n=0;n<next.size();++n)if(candidate[n]!=SIZE_MAX && !moving[n]) {
        const auto [dx,dy]=displacement(n,candidate[n]);
        if(std::max(std::abs(dx),std::abs(dy))<=8)continue;
        std::vector<std::size_t> peers;
        bool old_rows{},new_rows{};
        for(std::size_t p=0;p<next.size();++p)if(candidate[p]!=SIZE_MAX &&
            same_monitor(fresh.lines[next[n].line].monitor,fresh.lines[next[p].line].monitor)) {
            const auto [px,py]=displacement(p,candidate[p]);
            if(std::abs(dx-px)>2 || std::abs(dy-py)>2)continue;
            peers.push_back(p);
            old_rows=old_rows || old[candidate[n]].line!=old[candidate[p]].line;
            new_rows=new_rows || next[n].line!=next[p].line;
        }
        if(peers.size()>=4 && old_rows && new_rows)for(const auto p:peers)moving[p]=true;
    }
    auto adjusted=fresh;std::vector<bool> snapped_word(next.size());
    for(std::size_t n=0;n<candidate.size();++n) {
        const auto o=candidate[n];
        if(o==SIZE_MAX){if(from_new[n].index!=SIZE_MAX)++counts.ambiguous_words;continue;}
        if(moving[n]){++counts.motion_words;continue;}
        const auto& anchor=displayed.lines[old[o].line].words[old[o].word];
        auto& word=adjusted.lines[next[n].line].words[next[n].word];
        if(anchor.has_colors!=word.has_colors || anchor.foreground!=word.foreground || anchor.background!=word.background)++counts.colour_changes;
        if(same_monitor(anchor.box,word.box) && anchor.quad==word.quad)continue;
        word.box=anchor.box;word.quad=anchor.quad;
        // Round 8: the fresh mask was measured on the fresh box; the anchor's on its own.
        word.ink_cover=anchor.ink_cover;
        snapped_word[n]=true;
    }
    // Reflow beside an edited counter must release only the conflicting
    // anchors, not every stable word on every monitor. Reverts are monotonic
    // and bounded; the original fresh result remains the final authority.
    const auto revert=[&](std::size_t n){
        if(!snapped_word[n])return false;
        const auto [l,w]=next[n];adjusted.lines[l].words[w]=fresh.lines[l].words[w];
        snapped_word[n]=false;++counts.reverted_words;return true;
    };
    const auto revert_line=[&](std::size_t l){
        bool reverted{};
        for(auto n=line_start[l];n<line_start[l+1];++n)reverted=revert(n) || reverted;
        return reverted;
    };
    for(unsigned round=0;round<8;++round){
        bool reverted{};
        std::vector<bool> conflicts(next.size());
        for(std::size_t n=0;n<next.size();++n)for(std::size_t p=0;p<n;++p){
            const auto a=next[n],b=next[p];
            const auto& x=adjusted.lines[a.line].words[a.word].box;
            const auto& y=adjusted.lines[b.line].words[b.word].box;
            const bool invalid=a.line==b.line ? x.x<y.right() :
                x.x<y.right() && y.x<x.right() && x.y<y.bottom() && y.y<x.bottom();
            if(invalid){conflicts[n]=snapped_word[n];conflicts[p]=conflicts[p] || snapped_word[p];}
        }
        for(std::size_t n=0;n<next.size();++n)if(conflicts[n])reverted=revert(n) || reverted;
        // Propagate a fresh edge through a whole reflowed row in ONE pass.
        // Releasing one word per round makes a long sentence hit the cap.
        for(std::size_t l=0;l<adjusted.lines.size();++l){
            const auto& words=adjusted.lines[l].words;
            for(std::size_t w=1;w<words.size();++w)
                if(words[w].box.x<words[w-1].box.right())reverted=revert(line_start[l]+w) || reverted;
        }
        // Vertical alignment, projection and per-line resource bounds can
        // also fail. A bad line may release its anchors without other rows.
        for(std::size_t l=0;l<adjusted.lines.size();++l){
            const auto& words=adjusted.lines[l].words;
            bool reflow_pending{};
            for(std::size_t w=1;w<words.size();++w)reflow_pending=reflow_pending || words[w].box.x<words[w-1].box.right();
            if(reflow_pending && round+1<8)continue;
            try{adjusted.lines[l].validate();}catch(...){
                reverted=revert_line(l) || reverted;
            }
        }
        // Anchoring only part of a row can enlarge its bounding surface.
        // Respect the aggregate pixel cap locally rather than abandoning
        // unrelated monitors. Restoring positive-growth rows must converge
        // because the original fresh batch already fitted the same budget.
        std::uint64_t pixels{};
        std::vector<std::pair<std::uint64_t,std::size_t>> growth;
        for(std::size_t l=0;l<adjusted.lines.size();++l){
            const auto a=adjusted.lines[l].bounds(),f=fresh.lines[l].bounds();
            const auto after=std::uint64_t(a.width)*a.height,before=std::uint64_t(f.width)*f.height;
            pixels+=after;
            if(after>before)growth.emplace_back(after-before,l);
        }
        std::sort(growth.begin(),growth.end(),[](const auto& a,const auto& b){
            return a.first!=b.first?a.first>b.first:a.second<b.second;
        });
        for(const auto& [extra,l]:growth){
            if(pixels<=maximum_source_batch_pixels)break;
            reverted=revert_line(l) || reverted;pixels-=extra;
        }
        if(!reverted)break;
    }
    std::vector<bool> changed(fresh.lines.size());
    for(std::size_t n=0;n<next.size();++n)if(snapped_word[n]){
        changed[next[n].line]=true;++counts.words;
        if(adjusted.lines[next[n].line].words[next[n].word].has_quad)++counts.projected_words;
    }
    const auto snapped=static_cast<unsigned>(std::count(changed.begin(),changed.end(),true));
    if(snapped)try{adjusted.validate();}catch(...){
        counts.abandoned=1;counts.reverted_words+=counts.words;counts.words=counts.projected_words=0;
        if(measured)*measured=counts;return 0;
    }
    if(snapped)fresh=std::move(adjusted);
    if(measured)*measured=counts;
    return snapped;
}
// A retained native object owns ONLY its chunk. This bounds retained text to
// the current chunks instead of pinning a complete historical batch per HWND.
// It also makes source/block references independent of Presentation lifetimes.
struct OwnedReadingBlock {
    SourceLines source;
    ReadingBlock block;
    std::vector<std::size_t> source_indices;
    OwnedReadingBlock(const SourceLines& value,const ReadingBlock& part):block(part),source_indices(part.lines) {
        source.lines.reserve(part.lines.size());
        for(std::size_t i=0;i<part.lines.size();++i) {
            source.lines.push_back(value.lines[part.lines[i]]);block.lines[i]=i;
        }
    }
};
}
