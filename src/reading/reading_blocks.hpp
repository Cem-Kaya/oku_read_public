#pragma once
#include "source_lines.hpp"
#include "reading_order.hpp"
#include <okuread/prototype/orientation.hpp>
#include <array>
#include <bit>
#include <numeric>
#include <limits>
#include <string_view>
#include <cwctype>

namespace okuread::reading_fixture {
struct ReadingBlock {
    std::vector<std::size_t> lines;SourceBox bounds;text_string text;
    // The last `silent` entries of `lines` are second recognitions of ink
    // this block already reads: hit targets and drawing, not text.
    std::size_t silent{};
    // Round 10: each word's target, in `lines` order, word by word: the box a
    // screen reader and the pointer get (reading_targets). Empty for drawing
    // allocations, which have no reading provider.
    std::vector<SourceBox> targets;
};
inline bool same_monitor(SourceBox a,SourceBox b) {
    return a.x==b.x && a.y==b.y && a.width==b.width && a.height==b.height;
}
inline SourceBox united(SourceBox a,SourceBox b) {
    const auto x=std::min(a.x,b.x),y=std::min(a.y,b.y);
    return {x,y,static_cast<int>(std::max(a.right(),b.right())-x),static_cast<int>(std::max(a.bottom(),b.bottom())-y)};
}
// Where a word takes part in reading. A displaced best-effort drawing keeps
// its drawing box but groups at the source box it was recognized at.
inline bool has_reading_box(const SourceWord& word) {
    return word.drawing==SourceWord::Drawing::approximate_separate && word.reading_box.width>0 && word.reading_box.height>0;
}
inline SourceBox reading_box(const SourceWord& word) { return has_reading_box(word)?word.reading_box:word.box; }
// Where an added best-effort word was recognized, when its drawing was moved
// or clipped into a free strip of that box.
inline bool has_source_box(const SourceWord& word) {
    return word.is_approximate() && word.reading_box.width>0 && word.reading_box.height>0;
}
inline SourceBox source_box(const SourceWord& word) { return has_source_box(word)?word.reading_box:word.box; }
// The direction and height of a word's text: from its measured quad, or from
// the detector on a page that no pass measured (reading_axis).
struct TextFrame { double dx{},dy{},length{},height{};bool known{}; };
inline TextFrame text_frame(const SourceWord& word) {
    double dx=word.reading_axis[0],dy=word.reading_axis[1],height=word.reading_axis[2];
    if(word.has_quad) {
        const auto& q=word.quad;
        dx=q[2]-q[0];dy=q[3]-q[1];height=std::hypot(q[6]-q[0],q[7]-q[1]);
    } else if(height<=0)return {};
    return {dx,dy,std::hypot(dx,dy),height,true};
}
// A clipped one-letter reread can land beside the measured word even when
// its mask is part of that word's last letter. Require the same suffix,
// an exact shared right edge and independently measured ink on both sides.
inline bool clipped_suffix_alias(const SourceWord& word,const SourceWord& peer) {
    if(word.drawing!=SourceWord::Drawing::approximate || !has_source_box(word) ||
       word.text.size()!=1 || !text_is_alnum(word.text.front()) || peer.text.size()<3 ||
       !peer.has_quad || !peer.can_draw() || !word.ink_cover || !peer.ink_cover ||
       text_lower(word.text.front())!=text_lower(peer.text.back()))return false;
    const auto source=word.reading_box;
    const auto edge=peer.box.right();
    if(word.box.x!=edge || word.box.right()!=source.right() || source.x>=edge ||
       word.box.y!=source.y || word.box.height!=source.height)return false;
    const auto top=std::max(source.y,peer.box.y);
    const auto bottom=std::min(source.bottom(),peer.box.bottom());
    if(bottom-top<source.height/2)return false;

    const auto mask=cover_rectangle(word),peer_mask=cover_rectangle(peer);
    const auto boundary=edge-mask.x;
    if(boundary<=0 || boundary>=mask.width)return false;
    const auto first=std::max<std::int64_t>(top,mask.y),last=std::min(bottom,mask.bottom());
    int bridged{};
    for(auto y=first;y<last;++y){
        const auto row=static_cast<unsigned>(y-mask.y);
        bridged+=word.ink_cover->masked(static_cast<unsigned>(boundary-1),row) &&
                 word.ink_cover->masked(static_cast<unsigned>(boundary),row);
    }
    if(bridged*2<source.height)return false;
    unsigned shared{};
    word.ink_cover->each_masked([&](unsigned x,unsigned y,std::uint32_t){
        const auto px=mask.x+static_cast<int>(x),py=mask.y+static_cast<int>(y);
        if(px>=peer_mask.x && px<peer_mask.right() && py>=peer_mask.y && py<peer_mask.bottom())
            shared+=peer.ink_cover->masked(static_cast<unsigned>(px-peer_mask.x),static_cast<unsigned>(py-peer_mask.y));
    });
    return shared>0 && shared*10>=word.ink_cover->masked_pixels();
}
inline SourceBox reading_bounds(const SourceLine& line) {
    auto result=reading_box(line.words.front());
    for(const auto& word:line.words)result=united(result,reading_box(word));
    return result;
}
// Council round 10: the box a screen reader and the pointer get for a word,
// per line and word. An unsure (approximate) word drawn in place keeps the
// detector's box for its drawing, about twice its letters' height on ordinary
// pages (r9-neon item 3); its drawing already takes its row's size inside
// that box. Its target is the box clipped to the band of the fitted words
// beside it on its row, one pixel outside, when:
// - two or more fitted words (a measured quad; replaced, curved or tilted)
//   have their centre inside the box, are 0.3 to 1.1 times its height and lie
//   within six of their heights beside it;
// - their band is at least 0.4 of the box and centred in its middle half, and
//   the word's own letters are not wider type (advance at most 1.6 times
//   theirs), so a larger heading beside smaller text keeps its box.
// Other words, and words moved or clipped from where they were recognized
// (they keep that place as their reading box), keep their own box.
inline std::vector<std::vector<SourceBox>> reading_targets(const SourceLines& source) {
    std::vector<std::vector<SourceBox>> targets(source.lines.size());
    struct Peer {std::int64_t centre;SourceBox box,monitor;std::int64_t advance;};
    std::vector<Peer> peers;bool any{};
    for(std::size_t i=0;i<source.lines.size();++i){
        const auto& line=source.lines[i];
        targets[i].reserve(line.words.size());
        for(const auto& word:line.words){
            targets[i].push_back(word.box);
            any=any || (word.drawing==SourceWord::Drawing::approximate && word.reading_box.width<=0);
            if(word.has_quad && (word.drawing==SourceWord::Drawing::replace || word.drawing==SourceWord::Drawing::curved ||
               word.drawing==SourceWord::Drawing::tilted))
                peers.push_back({2LL*word.box.y+word.box.height,word.box,line.monitor,
                                 std::int64_t(word.box.width)*1024/std::max<std::int64_t>(1,static_cast<std::int64_t>(word.text.size()))});
        }
    }
    if(!any || peers.size()<2)return targets;
    std::sort(peers.begin(),peers.end(),[](const Peer& a,const Peer& b){return a.centre<b.centre;});
    std::vector<std::int64_t> advances;
    for(std::size_t i=0;i<source.lines.size();++i)for(std::size_t w=0;w<source.lines[i].words.size();++w){
        const auto& word=source.lines[i].words[w];
        const auto b=word.box;
        if(word.drawing!=SourceWord::Drawing::approximate || word.reading_box.width>0 || b.height<6)continue;
        std::int64_t top=std::numeric_limits<std::int64_t>::max(),bottom=std::numeric_limits<std::int64_t>::min();
        unsigned count{};advances.clear();
        const auto first=std::lower_bound(peers.begin(),peers.end(),2LL*b.y,[](const Peer& p,std::int64_t c){return p.centre<c;});
        for(auto p=first;p!=peers.end() && p->centre<=2*b.bottom();++p){
            const auto o=p->box;
            if(!same_monitor(p->monitor,source.lines[i].monitor) || o.height*10LL>b.height*11LL || o.height*10LL<b.height*3LL)continue;
            const auto gap=std::max<std::int64_t>(0,std::max(std::int64_t(b.x)-o.right(),std::int64_t(o.x)-b.right()));
            if(gap>6LL*o.height)continue;
            top=std::min<std::int64_t>(top,o.y);bottom=std::max(bottom,o.bottom());++count;advances.push_back(p->advance);
        }
        if(count<2 || (bottom-top)*10<b.height*4LL || std::abs(top+bottom-2LL*b.y-b.height)*2>b.height)continue;
        std::nth_element(advances.begin(),advances.begin()+advances.size()/2,advances.end());
        const auto own=std::int64_t(b.width)*1024/std::max<std::int64_t>(1,static_cast<std::int64_t>(word.text.size()));
        if(own*10>advances[advances.size()/2]*16)continue;
        const auto y0=std::max<std::int64_t>(b.y,top-1),y1=std::min(b.bottom(),bottom+1);
        if(y1-y0>=b.height || y1<=y0)continue;
        targets[i][w]={b.x,static_cast<std::int32_t>(y0),b.width,static_cast<std::int32_t>(y1-y0)};
    }
    return targets;
}
// A leading or trailing mark that can reach far outside the letters' band
// ("GRAVE!", a quote, a bracket). Such a box may share a row with words of
// a much smaller height when it covers their band.
inline bool tall_mark(text_unit c) { return text_view(OKUREAD_TEXT("!?¡¿\"'“”’()[]{}«»*")).find(c)!=text_view::npos; }
namespace detail {
// A rotated title can occupy several non-overlapping source boxes. Find
// neighbours along the lettering, before horizontal row and column grouping
// turns an upward label into a series of words read from the top down.
struct LabelAxis {
    double x{},y{},height{};
    double along(SourceBox b) const { return x*(b.x+.5*b.width)+y*(b.y+.5*b.height); }
    double across(SourceBox b) const { return x*(b.y+.5*b.height)-y*(b.x+.5*b.width); }
};
inline LabelAxis label_axis(const SourceWord& word) {
    const auto [dx,dy,length,height,known]=text_frame(word);
    if(!known)return {};
    const bool measured=word.has_quad && word.drawing!=SourceWord::Drawing::unfitted_ink;
    // A locally straight part of a curved detection can have the same
    // upright or downward axis as the rest of a vertical label.
    if(dx>=0 && measured && word.drawing!=SourceWord::Drawing::tilted &&
       !(word.drawing==SourceWord::Drawing::curved && orientation::near_vertical(dx,dy)))return {};
    const double min_length=measured?.5*height:2.0;
    if(height<4 || length<min_length || (dx>=0 && std::abs(dy)<.25*length))return {};
    return {dx/length,dy/length,height};
}

// The same word with a letter misread: at most one edit per four letters
// (both at least 3 letters).
inline bool near_identical(text_view a,text_view b) {
    if(std::min(a.size(),b.size())<3 || std::max(a.size(),b.size())>64)return false;
    std::array<std::size_t,65> row{};
    for(std::size_t j=0;j<=b.size();++j)row[j]=j;
    for(std::size_t i=1;i<=a.size();++i){
        auto diagonal=row[0];row[0]=i;
        for(std::size_t j=1;j<=b.size();++j){
            const auto up=row[j];
            row[j]=std::min({row[j]+1,row[j-1]+1,diagonal+(a[i-1]!=b[j-1]?1U:0U)});diagonal=up;
        }
    }
    return row[b.size()]*4<=std::max(a.size(),b.size());
}

// The upright box of a tilted word reaches into the lines above and below it.
// A second reading made at `box` can be a word of such a line, not of this
// word's ink. `text` and `peer` are the letters and digits of both. Level
// words, whose boxes stay inside their line, never qualify, nor does a word
// that rises by less than half its height.
inline bool beside_tilted_line(SourceBox box,text_view text,const SourceWord& word,text_view peer) {
    const auto [dx,dy,length,height,known]=text_frame(word);
    if(!known || word.drawing==SourceWord::Drawing::curved || text.empty() || peer.empty())return false;
    if(height<4 || std::abs(dy)<.5*height || std::abs(dx)<.5*height)return false;
    const LabelAxis axis{dx/length,dy/length,height};
    // Neighbouring lines measured at least .99 of the height apart. A loose
    // box around the word itself can be centred off its line too, as on the
    // last word of an arc, but only by .61 to .83.
    if(std::abs(axis.across(box)-axis.across(word.box))<=.9*height)return false;
    // A larger box around the whole word can be centred further off. It holds
    // the same letters, or no more of them.
    const bool alike=near_identical(text,peer);
    const auto w=std::max<std::int64_t>(0,std::min(box.right(),word.box.right())-std::max(box.x,word.box.x));
    const auto h=std::max<std::int64_t>(0,std::min(box.bottom(),word.box.bottom())-std::max(box.y,word.box.y));
    if((alike || text.size()<=peer.size()) && w*h*10>=std::int64_t(word.box.width)*word.box.height*9)return false;
    // Such a box is also larger than its letters need in this line's type.
    // Boxes of neighbouring lines measured within 5% of that size for the same
    // letters and within 47% for others, whose widths differ. A sliver at the
    // edge of the word's box is less than half that size.
    const bool shared=alike || text.find(peer)!=text_view::npos || peer.find(text)!=text_view::npos;
    const double run=length*double(text.size())/double(peer.size()),limit=shared?1.15:1.5;
    const double u=std::abs(axis.x),v=std::abs(axis.y);
    const double across=run*u+height*v,down=run*v+height*u;
    return box.width<=limit*across && box.height<=limit*down && 2*box.width>=across && 2*box.height>=down;
}

// A clipped best-effort box can belong to the label, but never supplies
// its direction. Check its original footprint and require compatible type
// size, baseline, spacing and direction for every word in the run.
inline std::vector<std::size_t> label_run(const SourceLines& source,std::size_t anchor,
                                          LabelAxis axis,const std::vector<bool>& taken) {
    const auto& start=source.lines[anchor];
    const auto origin=source_box(start.words.front());
    struct Span { double first,last;std::size_t index; };
    std::vector<Span> spans;
    for(std::size_t i=0;i<source.lines.size();++i) {
        const auto& line=source.lines[i];
        if(taken[i] || !same_monitor(start.monitor,line.monitor))continue;
        double first=std::numeric_limits<double>::max(),last=-first;
        for(const auto& word:line.words) {
            const auto box=source_box(word);
            const auto other=label_axis(word);
            const double h=axis.height;
            const auto u=std::abs(axis.x),v=std::abs(axis.y);
            const double width=u>v?(box.width-v*h)/u:(box.height-u*h)/v;
            if(std::abs(axis.across(box)-axis.across(origin))>.48*h || width<=0 ||
               (other.height ? (axis.x*other.x+axis.y*other.y<.98 || other.height<h*.55 || other.height>h*1.8)
                             : (!word.is_approximate() || std::abs(u*width+v*h-box.width)>h ||
                                std::abs(v*width+u*h-box.height)>h))) {
                first=std::numeric_limits<double>::max();
                break;
            }
            const auto centre=axis.along(box);
            first=std::min(first,centre-width*.5);
            last=std::max(last,centre+width*.5);
        }
        if(first<last)spans.push_back({first,last,i});
    }
    std::sort(spans.begin(),spans.end(),[](auto a,auto b){return a.first<b.first;});
    const auto at=std::find_if(spans.begin(),spans.end(),[&](auto s){return s.index==anchor;});
    if(at==spans.end())return {};
    const auto adjacent=[&](auto a,auto b) {
        const auto gap=b.first-a.last;
        return gap>=-.3*axis.height && gap<=1.2*axis.height;
    };
    auto begin=at,end=at+1;
    while(begin!=spans.begin() && adjacent(*(begin-1),*begin))--begin;
    while(end!=spans.end() && adjacent(*(end-1),*end))++end;
    std::vector<std::size_t> result;
    if((end-begin>=2 || ((axis.x<0 || orientation::near_vertical(axis.x,axis.y)) && start.words.size()>1)) && end-begin<=32)
        for(;begin!=end;++begin)result.push_back(begin->index);
    return result;
}

// The centre of a tilted row across its lines, and its two ends along them.
// `apart`: a line that is not part of the block lies between this row and the
// one before it, so the page order decides which of them comes first.
struct TiltedRow {
    std::vector<std::size_t> lines;
    double across{},first{},last{};
    bool apart{};
};
struct TiltedBlock {
    LabelAxis axis;
    std::vector<TiltedRow> rows;
};

// Use a component of nearby fragments on one monitor. A fallback can
// fill a hole (even an entire row), but never votes on the orientation.
// Unlike a single label, a small tilt has to explain the rise or fall of
// multiple independent rows. Short noisy quads alone are not evidence.
inline TiltedBlock tilted_block(const SourceLines& source,const std::vector<std::size_t>& ids) {
    std::vector<double> slopes,heights;
    for(const auto i:ids)for(const auto& word:source.lines[i].words) {
        const auto text=text_frame(word);
        if(!text.known)continue;
        if(text.length>=1.5*text.height)slopes.push_back(text.dy/text.dx);
        heights.push_back(text.height);
    }
    if(slopes.size()<3)return {};
    const auto median=[](auto& values) {
        std::sort(values.begin(),values.end());
        return values[values.size()/2];
    };
    const double slope=median(slopes),x=1/std::hypot(1.,slope),h=median(heights);
    const LabelAxis axis{x,x*slope,h};
    TiltedBlock result{axis,{}};
    struct Word {std::size_t line;double along,across,half;bool measured;};
    std::vector<Word> words;
    for(const auto i:ids)for(const auto& word:source.lines[i].words) {
        const auto b=source_box(word);
        const auto [dx,dy,length,tall,known]=text_frame(word);
        if(known) {
            const double turn=std::abs(dx*axis.y-dy*axis.x);
            // Bound angular disagreement independently of the length of the
            // word. The angle of a short word is noise, so only bound how far
            // its end leaves the row.
            if(length<1.5*tall ? turn>.2*tall : dy*axis.y<=0 || turn>.035*length)return {};
        }
        // The upright box, turned back to the axis, is longer than the word, by
        // up to its height at 45 degrees. A reported card in a script face
        // needs that extra room: its words stand further apart than 1.2h.
        words.push_back({i,axis.along(b),axis.across(b),
                         .5*(x*b.width+std::abs(axis.y)*b.height),known});
    }
    std::sort(words.begin(),words.end(),[](auto a,auto b){return a.across<b.across;});
    std::vector<std::size_t> assigned(source.lines.size());
    unsigned confirmed{};
    double previous{},left{},right{};
    for(auto first=words.begin();first!=words.end();) {
        // Anchor the band at its first centre to prevent transitive
        // staircase joins. Reject gutters and unrelated rows.
        auto last=first+1;
        while(last!=words.end() && last->across-first->across<=.6*h)++last;
        const double centre=.5*(first->across+(last-1)->across);
        std::sort(first,last,[](auto a,auto b){return a.along<b.along;});
        const auto& tail=*(last-1);
        const double start=first->along-first->half,stop=tail.along+tail.half;
        if(!result.rows.empty() && (centre-previous<.85*h || centre-previous>3*h ||
                                    start>=right || stop<=left))return {};
        previous=centre;left=start;right=stop;
        result.rows.push_back({{},centre,start,stop});
        auto& row=result.rows.back().lines;
        bool measured{};
        for(auto at=first;at!=last;++at) {
            if(at!=first && at->along-(at-1)->along>at->half+(at-1)->half+1.2*h)return {};
            measured|=at->measured;
            // Native targets and text of a source line are indivisible.
            auto& owner=assigned[at->line];
            if(!owner)row.push_back(at->line);
            else if(owner!=result.rows.size())return {};
            owner=result.rows.size();
        }
        // Require visible vertical drift in desktop coordinates, with
        // most of it explained by the measured axis. Flat rows with
        // uniformly skewed quads fail even when their words are long.
        const double rise=(tail.along-first->along)*axis.y;
        const double residual=(tail.across-first->across)*x;
        if(measured && std::abs(rise+residual)>=.5*h && std::abs(residual)<.6*std::abs(rise))
            ++confirmed;
        first=last;
    }
    if(confirmed<2)return {};
    return result;
}

inline std::vector<TiltedBlock> tilted_blocks(const SourceLines& source,const std::vector<bool>& isolated,
                                              const std::vector<bool>& duplicate) {
    const auto size=source.lines.size();
    std::vector<SourceBox> bounds(size);
    // The height of a line's letters. The upright box of a long tilted word is
    // much taller and would reach across to the next card.
    std::vector<double> type(size,std::numeric_limits<double>::max());
    // The angle of a short word is noise, so a level one can still stand in a
    // tilted row. It is no evidence of such a row.
    std::vector<bool> seen(size),measured(size),brief(size);
    for(std::size_t i=0;i<size;++i) {
        // A displaced, still-readable word can overlap the upright box
        // of another row. Silent rereads stay attached to their host.
        if(isolated[i] && !duplicate[i]) { seen[i]=true;continue; }
        for(const auto& word:source.lines[i].words) {
            const auto b=source_box(word);
            bounds[i]=bounds[i].width?united(bounds[i],b):b;
            const auto [dx,dy,length,height,known]=text_frame(word);
            if(word.is_approximate() && !known)continue;
            const bool level=std::abs(dy)<.01*length;
            if(!known || word.drawing==SourceWord::Drawing::curved ||
               dx<=.25*length || height<4 || (level && length>=1.5*height)) {
                seen[i]=true;
                break;
            }
            (level?brief:measured)[i]=true;
            type[i]=std::min(type[i],height);
        }
        type[i]=std::min(type[i],double(bounds[i].height));
        brief[i]=brief[i] && !measured[i] && !seen[i];
        if(brief[i])seen[i]=true;
    }
    const auto adjoins=[&](std::size_t i,std::size_t k) {
        const auto a=bounds[i],b=bounds[k];
        return same_monitor(source.lines[i].monitor,source.lines[k].monitor) &&
            std::max({a.x-b.right(),b.x-a.right(),a.y-b.bottom(),b.y-a.bottom()})<=1.5*std::min(type[i],type[k]);
    };
    std::vector<TiltedBlock> blocks;
    for(std::size_t i=0;i<size;++i) {
        if(seen[i] || !measured[i])continue;
        std::vector<std::size_t> ids{i};
        seen[i]=true;
        for(std::size_t j=0;j<ids.size();++j)for(std::size_t k=0;k<size;++k) {
            if(seen[k] || !adjoins(ids[j],k))continue;
            seen[k]=true;
            ids.push_back(k);
        }
        if(ids.size()<2)continue;
        // Short level words nearby belong to the rows, or are badges that would
        // break them. Leave them out if the block does not hold with them.
        auto all=ids;
        for(std::size_t k=0;k<size;++k)
            if(brief[k] && std::any_of(ids.begin(),ids.end(),[&](auto id){return adjoins(id,k);}))all.push_back(k);
        auto block=tilted_block(source,all);
        if(block.rows.empty() && all.size()>ids.size())block=tilted_block(source,ids);
        else ids=std::move(all);
        if(block.rows.empty())continue;
        std::vector<bool> member(size);
        for(const auto id:ids)member[id]=true;
        bool complete=true;
        for(std::size_t k=0;k<size && complete;++k) {
            if(member[k] || isolated[k] || duplicate[k] || !same_monitor(source.lines[i].monitor,source.lines[k].monitor))continue;
            for(const auto& word:source.lines[k].words) {
                const auto b=source_box(word);
                const auto& axis=block.axis;
                // The search can stop just before a word in smaller type. A
                // row without its end reads worse than the page order.
                const double half=.5*(axis.x*b.width+std::abs(axis.y)*b.height)+1.2*axis.height;
                if(measured[k] || brief[k])for(const auto& row:block.rows)
                    if(std::abs(axis.across(b)-row.across)<=.6*axis.height &&
                       axis.along(b)-half<row.last && axis.along(b)+half>row.first)complete=false;
                const double middle=b.y+.5*b.height;
                for(std::size_t r=1;r<block.rows.size();++r) {
                    const auto& above=block.rows[r-1];
                    auto& below=block.rows[r];
                    // Only the part of a level line that faces the rows counts.
                    const auto at=[&](double along){return (along-axis.y*middle)/axis.x;};
                    const double from=std::max(double(b.x),at(std::min(above.first,below.first)));
                    const double to=std::min(double(b.right()),at(std::max(above.last,below.last)));
                    const double across=axis.x*middle-axis.y*.5*(from+to);
                    if(from<to && across>above.across && across<below.across)below.apart=true;
                }
            }
        }
        if(!complete)continue;
        for(const auto id:ids)brief[id]=false;
        blocks.push_back(std::move(block));
    }
    return blocks;
}

// Keep a bounded set of candidate lines in original index order. Equal
// distances use the first index, independent of the order of the sweep.
struct LineCandidates {
    std::array<std::uint64_t,(maximum_source_lines+63)/64> bits{};
    void add(std::size_t index) { bits[index/64]|=std::uint64_t{1}<<(index%64); }
    template<class F> void each(F&& visit) const {
        for(std::size_t i=0;i<bits.size();++i)
            for(auto word=bits[i];word;word&=word-1)
                visit(i*64+std::countr_zero(word));
    }
};
} // namespace detail

// Join nearby fragments along a row before finding the next row. The source
// indices/word boxes are retained: only the stock Text element's Name changes.
// Geometry remains a continuation hint, not semantic paragraph recognition.
inline std::vector<ReadingBlock> reading_blocks(const SourceLines& source) {
    source.validate();
    const auto size=source.lines.size(),none=size;
    const auto infinity=std::numeric_limits<std::int64_t>::max();
    std::vector<SourceBox> boxes(size),extents(size);
    std::vector<bool> isolated(size),marked(size);
    // Round 10: what a group's native target covers is its words' targets
    // (reading_targets); a word read at its source box is still drawn at its
    // own box, and the target covers both. Grouping keeps the word boxes: the
    // tighter boxes of unsure words regrouped generated pages both ways
    // (r10-opus/README.md), so they change only what is focused and hit.
    const auto targets=reading_targets(source);
    for(std::size_t i=0;i<size;++i){
        const auto& words=source.lines[i].words;
        boxes[i]=reading_bounds(source.lines[i]);
        for(std::size_t w=0;w<words.size();++w){
            const auto drawn=has_reading_box(words[w])?united(words[w].box,words[w].reading_box):targets[i][w];
            extents[i]=w?united(extents[i],drawn):drawn;
        }
    }
    // A displaced drawing without a reading box (older producers) keeps the
    // established isolation: its drawing location is not paragraph evidence.
    for(std::size_t i=0;i<size;++i)isolated[i]=std::any_of(source.lines[i].words.begin(),source.lines[i].words.end(),
        [](const auto& word){return word.drawing==SourceWord::Drawing::approximate_separate && !has_reading_box(word);});
    // An added best-effort word (moved, or clipped into a free strip of its
    // own box) whose source box another word already reads is a second
    // recognition of the same ink:
    // - Its text repeats, contains or is contained in an accepted word that
    //   overlaps that box (for one or two letters: that covers 30% of it),
    //   or is that word with a letter misread while the word covers 30% of
    //   the box: it is SILENT. It joins that word's group as a hit target
    //   and drawing, without its text, so the phrase stays whole and the
    //   ink is read once (council round 8).
    // - A moved word that is only covered (30% of its box) by an unrelated
    //   reading keeps its own target with its text, as in round 7.
    // Only a moved word over otherwise unread ink groups at its source box.
    const auto folded=[](text_view text){
        text_string result;for(const auto c:text)if(text_is_alnum(c))result+=static_cast<text_unit>(text_lower(c));return result;
    };
    std::vector<bool> duplicate(size);
    std::vector<std::size_t> host(size,none);
    for(std::size_t i=0;i<size;++i){
        const auto& words=source.lines[i].words;
        if(!std::any_of(words.begin(),words.end(),[](const auto& w){return has_source_box(w);}))continue;
        bool covered{},repeated{},read{true};std::int64_t best=-1;std::size_t chosen=none;
        for(const auto& word:words){
            if(!has_source_box(word))continue;
            const auto t=folded(word.text);
            const auto own=word.reading_box;const int m=std::max(2,own.height/4);
            const SourceBox r{own.x-m,own.y-m,own.width+2*m,own.height+2*m};
            // Round 9: how much of this box the accepted words in its band
            // already read (their columns inside it, and their letters there).
            std::vector<std::pair<std::int64_t,std::int64_t>> spans;double letters{};bool repeat{};
            for(std::size_t j=0;j<size;++j){
                if(j==i || !same_monitor(source.lines[i].monitor,source.lines[j].monitor))continue;
                for(const auto& other:source.lines[j].words){
                    const auto o=other.box;
                    if(o.x>=r.right() || r.x>=o.right() || o.y>=r.bottom() || r.y>=o.bottom())continue;
                    const auto w=std::max<std::int64_t>(0,std::min(o.right(),own.right())-std::max(o.x,own.x));
                    const auto h=std::max<std::int64_t>(0,std::min(o.bottom(),own.bottom())-std::max(o.y,own.y));
                    const auto u=folded(other.text);
                    if(detail::beside_tilted_line(own,t,other,u))continue;
                    const bool cover=w*h*10>=std::int64_t(own.width)*own.height*3;
                    // A reading of one or two letters is inside many words;
                    // it must also lie on the word (30% of its box).
                    const bool contained=u.find(t)!=text_string::npos || t.find(u)!=text_string::npos;
                    const bool same=!t.empty() && !u.empty() &&
                        ((contained && (cover || std::min(t.size(),u.size())>=3)) || (cover && detail::near_identical(t,u)));
                    covered=covered || cover;
                    repeated=repeated || same || (!t.empty() && !u.empty() && contained); // round 7 test
                    // The host reads this ink itself: an accepted word, not
                    // another added drawing.
                    const bool suffix=cover && clipped_suffix_alias(word,other);
                    if((same || suffix) && !has_source_box(other) && w*h>best){best=w*h;chosen=j;}
                    repeat=repeat || suffix;
                    if(!has_source_box(other) && w>0 && h*2>=std::min(o.height,own.height)){
                        spans.push_back({std::max<std::int64_t>(o.x,own.x),std::min(o.right(),own.right())});
                        letters+=double(u.size())*double(w)/std::max(1,o.width);
                        repeat=repeat || (cover && t==u);
                    }
                }
            }
            // Silent only when its ink is read by others: the same text over a
            // third of its box, or accepted words across 85% of its width
            // holding at least half as many letters. A longer reading over a
            // fragment ("journal" over an accepted "jou") or a run-together
            // reading over words nobody else reads is not silent (round 9).
            std::sort(spans.begin(),spans.end());
            std::int64_t width{},end=std::numeric_limits<std::int64_t>::min();
            for(const auto& [from,to]:spans){const auto start=std::max(from,end);if(to>start)width+=to-start;end=std::max(end,to);}
            read=read && (repeat || (width*20>=std::int64_t(own.width)*17 && letters*2>=double(t.size())));
        }
        if(chosen!=none && words.size()==1 && read)host[i]=chosen;
        else if(std::any_of(words.begin(),words.end(),[](const auto& w){return has_reading_box(w);}) && (covered || repeated))duplicate[i]=true;
        if(duplicate[i] || host[i]!=none)isolated[i]=true;
    }
    for(std::size_t i=0;i<size;++i){
        const auto& words=source.lines[i].words;
        marked[i]=(!words.front().text.empty() && tall_mark(words.front().text.front())) ||
                  (!words.back().text.empty() && tall_mark(words.back().text.back()));
    }
    struct Row {std::vector<std::size_t> lines;SourceBox bounds,layout;detail::LabelAxis axis{};};
    std::vector<Row> rows;
    std::vector<bool> used(size);
    for(std::size_t i=0;i<size;++i)used[i]=host[i]!=none;
    const auto add_run=[&](std::vector<std::size_t> run,detail::LabelAxis axis) {
        auto bounds=boxes[run.front()];
        for(const auto id:run) {
            isolated[id]=used[id]=true;
            bounds=united(bounds,boxes[id]);
        }
        rows.push_back({std::move(run),bounds,{},axis});
    };
    // Keep each projected row independent for native targets and drawing.
    // Its desktop bounding box can overlap every other row of the block.
    std::vector<std::size_t> tilted_heads;
    for(auto& block:detail::tilted_blocks(source,isolated,duplicate)) {
        auto head=rows.size();
        for(auto& row:block.rows) {
            if(row.apart)head=rows.size();
            add_run(std::move(row.lines),block.axis);
            tilted_heads.push_back(head);
        }
    }
    for(std::size_t i=0;i<size;++i) {
        if(isolated[i])continue;
        const auto axis=detail::label_axis(source.lines[i].words.front());
        if(!axis.height)continue;
        auto run=detail::label_run(source,i,axis,isolated);
        if(!run.empty())add_run(std::move(run),axis);
    }
    // A vertical label without a compatible neighbour must not rejoin
    // the same boxes as a top-to-bottom paragraph in the horizontal pass.
    for(std::size_t i=0;i<size;++i) {
        if(isolated[i])continue;
        const auto axis=detail::label_axis(source.lines[i].words.front());
        if(axis.height && orientation::near_vertical(axis.x,axis.y))isolated[i]=true;
    }
    std::vector<std::size_t> right(size,none),left(size,none),order(size);
    std::vector<std::int64_t> right_score(size,infinity),left_score(size,infinity);
    const auto same_row=[](SourceBox a,SourceBox b) {
        const auto h=std::max(a.height,b.height),shorter=std::min(a.height,b.height);
        const auto overlap=std::min(a.bottom(),b.bottom())-std::max(a.y,b.y);
        // Ascenders, descenders and approximate outlined ink need not have
        // the same centre. The shared ink band already bounds alignment;
        // adding a quarter-height centre gate makes one rounded pixel split
        // an otherwise overlapping visual row.
        return shorter*10LL>=h*6LL && overlap*10>=shorter*7LL;
    };
    const auto common_band=[](SourceBox a,SourceBox b){
        const auto shorter=std::min(a.height,b.height),h=std::max(a.height,b.height);
        const auto overlap=std::min(a.bottom(),b.bottom())-std::max(a.y,b.y);
        return shorter*3LL>=h && overlap*10>=shorter*7LL;
    };
    // A correctly fitted x-height-only word at a row endpoint ("cuz")
    // can be shorter than words with ascenders/descenders. Require two
    // independent words at the larger side and comparable horizontal text
    // scale; a smaller-font label beside one heading gets no exception.
    struct InkScale {bool xheight{true};std::int64_t advance{};unsigned words{};};
    std::vector<InkScale> ink_scale(size);
    for(std::size_t i=0;i<size;++i){
        std::vector<std::int64_t> advances;
        for(const auto& word:source.lines[i].words){
            for(const auto c:word.text)if(text_view(OKUREAD_TEXT("acemnorsuvwxz")).find(c)==text_view::npos)ink_scale[i].xheight=false;
            if(word.text.size()>=3 && word.text.size()<=64)advances.push_back(std::int64_t(reading_box(word).width)*1024/static_cast<std::int64_t>(word.text.size()));
        }
        ink_scale[i].words=static_cast<unsigned>(advances.size());
        if(!advances.empty()){std::sort(advances.begin(),advances.end());ink_scale[i].advance=(advances[(advances.size()-1)/2]+advances[advances.size()/2])/2;}
    }
    const auto xheight_peer=[&](std::size_t a,std::size_t b){
        const auto shorter=boxes[a].height<boxes[b].height?a:b,taller=shorter==a?b:a;
        const auto& x=ink_scale[shorter];const auto& y=ink_scale[taller];
        return x.xheight && x.words && y.words>=2 && boxes[shorter].height*20LL>=boxes[taller].height*9LL &&
            std::min(x.advance,y.advance)*5>=std::max(x.advance,y.advance)*4;
    };
    std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){
        return boxes[a].y!=boxes[b].y?boxes[a].y<boxes[b].y:boxes[a].x<boxes[b].x;
    });
    // Both fragment tests need vertical overlap and a short horizontal
    // gap. Sweep once, keeping both directions for shorter middle words.
    std::vector<detail::LineCandidates> neighbours(size);
    for(std::size_t i=0;i<size;++i) {
        const auto a=order[i];if(isolated[a])continue;
        const auto x=boxes[a];
        for(std::size_t j=i+1;j<size;++j) {
            const auto b=order[j];const auto y=boxes[b];
            if(y.y>=x.bottom())break;
            const auto gap=std::max(std::int64_t(y.x)-x.right(),std::int64_t(x.x)-y.right());
            if(gap<0 || gap*2>std::max(x.height,y.height)*5LL || isolated[b] ||
               !same_monitor(source.lines[a].monitor,source.lines[b].monitor))continue;
            neighbours[a].add(b);neighbours[b].add(a);
        }
    }
    // A cropped x-height word can be shorter than both neighbouring words.
    // Admit that height only with independent aligned peers on BOTH sides;
    // an isolated small label or a two-font heading gets no such authority.
    std::vector<bool> short_fragment(size);
    for(std::size_t b=0;b<size;++b){
        if(isolated[b])continue;
        std::size_t prior=none,following=none;std::int64_t prior_gap=infinity,following_gap=infinity;
        neighbours[b].each([&](std::size_t a){
            const auto x=boxes[a],y=boxes[b];
            const auto overlap=std::min(x.bottom(),y.bottom())-std::max(x.y,y.y);
            if(x.height*2LL<y.height*3LL || overlap*10<y.height*7LL)return;
            const auto before=std::int64_t(y.x)-x.right(),after=std::int64_t(x.x)-y.right();
            if(before>=0 && before*2<=x.height*5LL && before<prior_gap){prior=a;prior_gap=before;}
            if(after>=0 && after*2<=x.height*5LL && after<following_gap){following=a;following_gap=after;}
        });
        short_fragment[b]=prior!=none && following!=none && same_row(boxes[prior],boxes[following]);
    }
    // Ink style of a set of source lines: the measured foreground covering
    // the most width, and the median character advance.
    // trusted: the row's measured ink is evidence of its style (round 9):
    // most of its words lie on flat paper, or two or more words measure the
    // same ink (each channel within 48). Over a photo or a game scene a
    // caption row's words measure their backgrounds and disagree, and one
    // word alone ("ability" under a caption row, read as yellow) proves
    // nothing.
    struct RowStyle {bool approximate{},coloured{},trusted{};unsigned words{};std::int64_t advance{};std::uint32_t colour{};};
    const auto measure_style=[&](const auto& lines){
        RowStyle style;std::vector<std::int64_t> advances;
        std::vector<std::pair<std::uint32_t,std::int64_t>> colours;
        unsigned measured{},flat{};int low[3]{255,255,255},high[3]{0,0,0};
        for(const auto line:lines)for(const auto& word:source.lines[line].words)if(word.has_colors){
            ++measured;flat+=word.flat_paper;
            for(unsigned c=0;c<3;++c){const int v=int((word.foreground>>(16-8*c))&255U);low[c]=std::min(low[c],v);high[c]=std::max(high[c],v);}
            const auto at=std::find_if(colours.begin(),colours.end(),[&](const auto& c){return c.first==word.foreground;});
            if(at==colours.end())colours.push_back({word.foreground,reading_box(word).width});else at->second+=reading_box(word).width;
        }
        if(!colours.empty()){
            style.coloured=true;
            style.colour=std::max_element(colours.begin(),colours.end(),[](const auto& a,const auto& b){return a.second<b.second;})->first;
        }
        style.trusted=flat*2>measured ||
            (measured>=2 && std::max({high[0]-low[0],high[1]-low[1],high[2]-low[2]})<48);
        for(const auto line:lines)for(const auto& word:source.lines[line].words){
            style.approximate=style.approximate || word.is_approximate();
            unsigned scalars{};
            for(const auto unit:word.text)if(unit<0xdc00 || unit>0xdfff)++scalars;
            if(scalars>=2 && scalars<=64)advances.push_back(std::int64_t(reading_box(word).width)*1024/scalars);
        }
        style.words=static_cast<unsigned>(advances.size());
        if(!advances.empty()){std::sort(advances.begin(),advances.end());style.advance=advances[advances.size()/2];}
        return style;
    };
    // Clearly different measured ink colours (any channel by 48 and luma by 24).
    const auto different_ink=[](const RowStyle& sa,const RowStyle& sb){
        if(!sa.coloured || !sb.coloured)return false;
        const auto channel=[](std::uint32_t v,unsigned shift){return int((v>>shift)&255U);};
        int channel_gap{},luma_a{},luma_b{};
        for(const auto& [shift,weight]:{std::pair{16U,299},std::pair{8U,587},std::pair{0U,114}}){
            channel_gap=std::max(channel_gap,std::abs(channel(sa.colour,shift)-channel(sb.colour,shift)));
            luma_a+=channel(sa.colour,shift)*weight;luma_b+=channel(sb.colour,shift)*weight;
        }
        return channel_gap>=48 && std::abs(luma_a-luma_b)>=24000;
    };
    // Wider type: median advance below 0.88 of the other's.
    const auto wider_type=[](const RowStyle& sa,const RowStyle& sb){
        return sa.words && sb.words && std::min(sa.advance,sb.advance)*100<std::max(sa.advance,sb.advance)*88;
    };
    std::vector<RowStyle> fragment_style(size);
    for(std::size_t i=0;i<size;++i)fragment_style[i]=measure_style(std::array{i});
    for(std::size_t a=0;a<size;++a)neighbours[a].each([&](std::size_t b){
        const auto x=boxes[a],y=boxes[b];const auto gap=std::int64_t(y.x)-x.right();
        const auto h=std::max(x.height,y.height),shorter=std::min(x.height,y.height);
        // About a few character widths at the current text scale. A large
        // column gutter is never turned into an invisible connecting target.
        // A box inflated by its own tall mark ("GRAVE!" with a raised "!" and a
        // bubble tail) may join a shorter row whose band it covers.
        const bool inflated=(marked[a] && x.height>y.height) || (marked[b] && y.height>x.height);
        if(gap<0 || !(same_row(x,y) || ((short_fragment[a] || short_fragment[b] || xheight_peer(a,b) || inflated) && common_band(x,y))))return;
        // Display type in another colour beside smaller text (a thumbnail
        // title beside a recommendation title) is another item once the gap
        // is wider than the smaller text is tall: different measured ink AND
        // taller type (council round 8). Advances alone are too noisy on a
        // short word ("All" on a selected chip) to split a row.
        if(gap>shorter && shorter*10LL<h*8LL && different_ink(fragment_style[a],fragment_style[b]))return;
        // An inflated glyph box can make a gap look small beside a taller
        // neighbour. Do not bridge a wide gap across two contrasting panels.
        if(gap>shorter*2LL) {
            const auto& first=source.lines[a].words.front();
            const auto& next=source.lines[b].words.front();
            if(first.has_colors && next.has_colors)for(const auto shift:{0U,8U,16U}) {
                const auto channel=[shift](std::uint32_t paper){return int((paper>>shift)&255U);};
                if(std::abs(channel(first.background)-channel(next.background))>=64)return;
            }
        }
        const auto score=gap*65536+std::abs(2LL*x.y+x.height-2LL*y.y-y.height);
        if(score<right_score[a]){right_score[a]=score;right[a]=b;}
        if(score<left_score[b]){left_score[b]=score;left[b]=a;}
    });
    // A matching empty gutter on another nearby row is evidence of columns
    // or a HUD/table grid. Resolve those barriers from the unmodified graph;
    // otherwise iteration order could erase the evidence for its neighbour.
    std::vector<bool> gutter(size);
    for(std::size_t a=0;a<size;++a) {
        const auto b=right[a];if(b==none || left[b]!=a)continue;
        const auto x=boxes[a],y=boxes[b];const auto gap=std::int64_t(y.x)-x.right();
        const auto h=std::max(x.height,y.height);
        if(gap*4<h)continue;
        for(std::size_t c=0;c<size;++c) {
            const auto d=right[c];if(c==a || d==none || left[d]!=c || !same_monitor(source.lines[a].monitor,source.lines[c].monitor))continue;
            const auto u=boxes[c],v=boxes[d];
            const auto dy=std::abs(std::int64_t(u.y)-x.y);
            if(dy*4<h*3LL || dy>h*4LL || std::abs(std::int64_t(u.x)-x.x)>h/2 ||
               std::abs(std::int64_t(v.x)-y.x)>h/2 || u.right()>x.right()+gap/4 || v.x<y.x-gap/4 ||
               !same_row(x,{u.x,x.y,u.width,u.height}) || !same_row(y,{v.x,y.y,v.width,v.height}))continue;
            // Real column evidence only: a fragment between the two rows that
            // runs across the gap (a sentence row between a post's header and
            // its second row, around an emoji or badge) shows there is no
            // column there, so the matching gap is a coincidence.
            const auto top=std::min(std::int64_t(x.y),std::int64_t(u.y)),bottom=std::max(x.bottom(),u.bottom());
            const auto upper=x.y<u.y?x:u,lower=x.y<u.y?u:x;
            bool bridged=false;
            for(std::size_t e=0;e<size && !bridged;++e){
                if(e==a || e==b || e==c || e==d || isolated[e] || !same_monitor(source.lines[a].monitor,source.lines[e].monitor))continue;
                const auto z=boxes[e];
                bridged=z.y>=upper.bottom()-upper.height/4 && z.bottom()<=lower.y+lower.height/4 && z.y>=top && z.bottom()<=bottom &&
                        z.x<=x.right() && z.right()>=y.x;
            }
            if(bridged)continue;
            gutter[a]=true;break;
        }
    }
    for(std::size_t a=0;a<size;++a)if(gutter[a]){left[right[a]]=none;right[a]=none;}
    const auto append_chain=[&](std::size_t first) {
        Row row;
        for(auto at=first;at!=none && !used[at];) {
            const auto bounds=boxes[at];
            // Pairwise alignment alone can drift into a diagonal staircase.
            // Anchor every fragment to the row's first fragment as well.
            if(!row.lines.empty() && !common_band(boxes[row.lines.front()],bounds)) {
                rows.push_back(std::move(row));row={};
            }
            row.bounds=row.lines.empty()?bounds:united(row.bounds,bounds);
            row.lines.push_back(at);used[at]=true;
            const auto candidate=right[at];at=candidate!=none && left[candidate]==at?candidate:none;
        }
        if(!row.lines.empty())rows.push_back(std::move(row));
    };
    for(const auto first:order)if(!used[first] && (left[first]==none || right[left[first]]!=first))append_chain(first);
    // Also covers any unmatched tail without discarding a readable fragment.
    for(const auto first:order)if(!used[first])append_chain(first);

    // A source line may already span several words while a separately
    // recovered word fills one of its interior gaps. Its interval overlaps
    // that line, so a left/right chain alone can never insert it. Join those
    // same-row intervals before looking below; source word boxes themselves
    // remain disjoint and unchanged. Require a common anchor to prevent a
    // transitive diagonal staircase from becoming one row.
    for(std::size_t a=0;a<rows.size();++a)for(std::size_t b=a+1;b<rows.size();){
        const auto& x=rows[a];const auto& y=rows[b];
        if(x.bounds.y>=y.bounds.bottom() || y.bounds.y>=x.bounds.bottom() ||
           x.bounds.x>=y.bounds.right() || y.bounds.x>=x.bounds.right()){++b;continue;}
        const auto anchor=boxes[x.lines.front()];
        // A moved word read at its source box belongs to the row whose band
        // holds its centre, whatever its (often clipped) box height.
        const auto moved=[&](const Row& row){
            const auto& words=source.lines[row.lines.front()].words;
            return row.lines.size()==1 && !duplicate[row.lines.front()] &&
                   std::all_of(words.begin(),words.end(),[](const auto& word){return has_reading_box(word);});
        };
        const auto holds=[](SourceBox band,SourceBox box){const auto c=2LL*box.y+box.height;return c>=2LL*band.y && c<=2LL*band.bottom();};
        const bool join=!isolated[x.lines.front()] && !isolated[y.lines.front()] &&
            same_monitor(source.lines[x.lines.front()].monitor,source.lines[y.lines.front()].monitor) &&
            (std::all_of(y.lines.begin(),y.lines.end(),[&](auto line){return common_band(anchor,boxes[line]);}) ||
             (holds(anchor,y.bounds) && moved(y)) || (holds(boxes[y.lines.front()],x.bounds) && moved(x)));
        if(join){
            rows[a].bounds=united(x.bounds,y.bounds);
            rows[a].lines.insert(rows[a].lines.end(),y.lines.begin(),y.lines.end());
            rows.erase(rows.begin()+b);b=a+1;
        }else ++b;
    }
    // Text order is word order, independent of which detector/fallback line
    // owned a word. Merely ordering line rectangles still reads "asks you a
    // are robot" when "are" sits inside a sparse line's bounding interval.
    std::vector<text_string> row_text(rows.size());
    std::vector<detail::ReadingRow> positions;
    positions.reserve(rows.size());
    for(std::size_t r=0;r<rows.size();++r){
        auto& row=rows[r];
        if(!row.axis.height)std::stable_sort(row.lines.begin(),row.lines.end(),[&](auto a,auto b){return boxes[a].x<boxes[b].x;});
        std::vector<const SourceWord*> words;
        for(const auto line:row.lines)for(const auto& word:source.lines[line].words)words.push_back(&word);
        std::stable_sort(words.begin(),words.end(),[&](const auto* a,const auto* b){
            if(row.axis.height)return row.axis.along(source_box(*a))<row.axis.along(source_box(*b));
            return reading_box(*a).x<reading_box(*b).x;
        });
        for(const auto* word:words){if(!row_text[r].empty())row_text[r]+=OKUREAD_TEXT(' ');row_text[r]+=word->text;}
        // A single exaggerated/descender box must not determine the text
        // size or vertical order of the whole row. Layout uses robust word
        // centres/heights; native hit regions and drawing keep exact boxes.
        std::vector<int> heights,centres;
        for(const auto* word:words){const auto box=reading_box(*word);heights.push_back(box.height);centres.push_back(2*box.y+box.height);}
        const auto median=[](std::vector<int>& values){std::sort(values.begin(),values.end());return (values[(values.size()-1)/2]+values[values.size()/2])/2;};
        const auto height=median(heights),centre=median(centres);
        const auto difference=centre-height;
        row.layout={row.bounds.x,(difference-(difference<0 && difference%2 ? 1:0))/2,row.bounds.width,height};
        const auto& first=*words.front();
        positions.push_back({source.lines[row.lines.front()].monitor,row.layout,static_cast<unsigned>(words.size()),
            first.has_colors?first.background:detail::ReadingRow::unknown});
    }

    const auto row_count=rows.size();
    std::vector<RowStyle> styles(row_count);
    for(std::size_t r=0;r<row_count;++r)styles[r]=measure_style(rows[r].lines);
    const auto aligned_rows=[&](std::size_t a,std::size_t b){
        const auto x=rows[a].layout,y=rows[b].layout;
        if(x.x>=y.right() || y.x>=x.right())return false;
        if(a==b || isolated[rows[a].lines.front()] || isolated[rows[b].lines.front()] ||
           !same_monitor(source.lines[rows[a].lines.front()].monitor,source.lines[rows[b].lines.front()].monitor))return false;
        const auto overlap=std::min(x.right(),y.right())-std::max(x.x,y.x);
        const auto indent=std::min<std::int64_t>({std::abs(std::int64_t(x.x)-y.x),std::abs(x.right()-y.right()),
            std::abs(2LL*x.x+x.width-2LL*y.x-y.width)/2});
        return overlap*10>=std::min(x.width,y.width)*6LL && indent<=std::max(x.height,y.height)*2LL;
    };
    const auto ordinary_rows=[&](std::size_t a,std::size_t b){
        if(!aligned_rows(a,b))return false;
        const auto x=rows[a].layout,y=rows[b].layout;
        const auto h=std::max(x.height,y.height),shorter=std::min(x.height,y.height);
        const auto gap=std::int64_t(y.y)-x.bottom();
        return y.y>x.y && gap>= -shorter/4 && gap*10<=h*9LL && shorter*10LL>=h*6LL;
    };
    std::vector<std::int64_t> before_pitch(row_count),after_pitch(row_count);
    std::vector<std::size_t> pitch_next(row_count,row_count),pitch_previous(row_count,row_count),pitch_order(row_count);
    std::vector<std::int64_t> forward_distance(row_count,infinity),backward_distance(row_count,infinity);
    // Keep the alignment test shared with the final continuation search.
    // Pitch still considers distant rows. No continuation rule accepts a
    // gap larger than the taller row.
    std::vector<detail::LineCandidates> below(row_count);
    for(std::size_t a=0;a<row_count;++a)for(std::size_t b=0;b<row_count;++b)if(rows[b].layout.y>rows[a].layout.y && aligned_rows(a,b)){
        if(rows[b].layout.y-rows[a].layout.bottom()<=std::max(rows[a].layout.height,rows[b].layout.height))below[a].add(b);
        const auto distance=2LL*rows[b].layout.y+rows[b].layout.height-2LL*rows[a].layout.y-rows[a].layout.height;
        if(distance>0){
            if(distance<forward_distance[a]){forward_distance[a]=distance;pitch_next[a]=b;}
            else if(distance==forward_distance[a])pitch_next[a]=row_count;
            if(distance<backward_distance[b]){backward_distance[b]=distance;pitch_previous[b]=a;}
            else if(distance==backward_distance[b])pitch_previous[b]=row_count;
        }
    }
    for(std::size_t a=0;a<row_count;++a){const auto b=pitch_next[a];if(b!=row_count && pitch_previous[b]==a && ordinary_rows(a,b)){
        before_pitch[b]=after_pitch[a]=forward_distance[a];
    }}
    const auto continued_pitch=[&](std::size_t a,std::size_t b){
        const auto x=rows[a].layout,y=rows[b].layout;
        const auto h=std::max(x.height,y.height),shorter=std::min(x.height,y.height);
        const auto gap=std::int64_t(y.y)-x.bottom();
        const auto distance=2LL*y.y+y.height-2LL*x.y-x.height;
        const auto& sa=styles[a];const auto& sb=styles[b];
        // Approximate ink extents can grow into the next row. A third
        // ordinary continuation and comparable character advances supply
        // independent layout evidence; a two-line heading gets no override.
        if(!(sa.approximate || sb.approximate) || sa.words<2 || sb.words<2 ||
           std::min(sa.advance,sb.advance)*10<std::max(sa.advance,sb.advance)*6 ||
           y.y<=x.y || gap< -shorter/2 || gap*10>h*9LL || shorter*20LL<h*9LL || distance*10<h*9LL)return false;
        for(const auto other:{before_pitch[a],after_pitch[b]}){
            if(other>0 && std::abs(other-distance)*3<=std::max<std::int64_t>(other,distance))return true;
        }
        return false;
    };
    // A regular line pitch carries a paragraph across a gap that is wider
    // than usual for the row height (large leading in hand-lettered or game
    // dialogue): the next row must keep the established pitch within an
    // eighth, one text size (round 10: heights within 0.9; round 9 had the
    // size class 0.8, and rows that grow a step at a time at one pitch are
    // not one paragraph), a gap of at most one row height (round 10; it was
    // 1.5) and comparable advances. A first pair never gets this; it needs an
    // ordinary continuation to set the pitch. Round 10: on the generated word
    // grids of the OCR corpus (every row in another typeface, about a row
    // height apart) 9 places stay merged against 68d211c instead of 22; the
    // speech bubble's last row (gap 0.91 heights, sizes 0.98) still joins.
    // Round 9 (corpus pages): a regular pitch carries running text, not a
    // grid. A row of one word, or a row with other text beside it in its band
    // (the next column of a table or menu), gets no pitch continuation; its
    // rows still join as ordinary rows do.
    // Evaluated only for rows that reach the pitch test (a whole-page scan per
    // row costs about 2 ms on a dense page of 512 rows).
    std::vector<signed char> running_state(row_count,-1);
    const auto running_text=[&](std::size_t r){
        auto& state=running_state[r];
        if(state>=0)return state==1;
        std::size_t words{};
        for(const auto line:rows[r].lines)words+=source.lines[line].words.size();
        bool beside=words<2 || isolated[rows[r].lines.front()];
        const auto x=rows[r].layout;
        for(std::size_t c=0;c<row_count && !beside;++c){
            if(c==r || isolated[rows[c].lines.front()] ||
               !same_monitor(source.lines[rows[r].lines.front()].monitor,source.lines[rows[c].lines.front()].monitor))continue;
            // Another column holds type of the same size class; a display
            // word beside the last row of a bubble is not a column.
            const auto z=rows[c].layout;
            const auto overlap=std::min(x.bottom(),z.bottom())-std::max(x.y,z.y);
            if(overlap*2<std::min(x.height,z.height) || std::min(x.height,z.height)*10LL<std::max(x.height,z.height)*6LL)continue;
            const auto gap=std::max(std::int64_t(z.x)-x.right(),std::int64_t(x.x)-z.right());
            beside=gap>=0 && gap<=6LL*std::max(x.height,z.height);
        }
        state=beside?0:1;
        return !beside;
    };
    const auto regular_pitch=[&](std::size_t a,std::size_t b){
        const auto x=rows[a].layout,y=rows[b].layout;
        const auto h=std::max(x.height,y.height),shorter=std::min(x.height,y.height);
        const auto gap=std::int64_t(y.y)-x.bottom();
        const auto distance=2LL*y.y+y.height-2LL*x.y-x.height;
        const auto& sa=styles[a];const auto& sb=styles[b];
        if(y.y<=x.y || gap< -shorter/4 || gap>h || shorter*10LL<h*9LL || distance<=0 ||
           (sa.words && sb.words && std::min(sa.advance,sb.advance)*10<std::max(sa.advance,sb.advance)*6))return false;
        for(const auto other:{before_pitch[a],after_pitch[b]})
            if(other>0 && std::abs(other-distance)*8<=std::max<std::int64_t>(other,distance))return running_text(a) && running_text(b);
        return false;
    };
    // A header row in another style (a post's name and handle above its
    // text, a card title above its channel line) does not join the body:
    // its measured ink colour differs AND its type is wider or taller. Both
    // rows' ink must be trusted (round 9, see RowStyle::trusted).
    const auto style_break=[&](std::size_t a,std::size_t b){
        if(!styles[a].trusted || !styles[b].trusted || !different_ink(styles[a],styles[b]))return false;
        const auto x=rows[a].layout,y=rows[b].layout;
        return wider_type(styles[a],styles[b]) || std::min(x.height,y.height)*10<std::max(x.height,y.height)*8;
    };
    // Carry an established pitch through consecutive noisy rows, in both
    // directions. Only mutual nearest rows can pass it on, so an unrelated
    // column or an intervening smaller row cannot manufacture support.
    std::iota(pitch_order.begin(),pitch_order.end(),0);
    std::stable_sort(pitch_order.begin(),pitch_order.end(),[&](auto a,auto b){
        return rows[a].layout.y!=rows[b].layout.y?rows[a].layout.y<rows[b].layout.y:rows[a].layout.x<rows[b].layout.x;
    });
    const auto confirm_pitch=[&](std::size_t a){
        const auto b=pitch_next[a];
        if(b!=row_count && pitch_previous[b]==a && !style_break(a,b) && (ordinary_rows(a,b) || continued_pitch(a,b) || regular_pitch(a,b)))
            before_pitch[b]=after_pitch[a]=forward_distance[a];
    };
    for(const auto a:pitch_order)confirm_pitch(a);
    for(auto at=pitch_order.rbegin();at!=pitch_order.rend();++at)confirm_pitch(*at);
    std::vector<std::size_t> next(row_count,row_count),previous(row_count,row_count);
    std::vector<std::int64_t> next_score(row_count,infinity),previous_score(row_count,infinity);
    for(std::size_t a=0;a<row_count;++a)below[a].each([&](std::size_t b){
        const auto x=rows[a].layout,y=rows[b].layout;
        const auto shorter=std::min(x.height,y.height);
        const auto gap=std::int64_t(y.y)-x.bottom();
        const auto indent=std::min<std::int64_t>({std::abs(std::int64_t(x.x)-y.x),std::abs(x.right()-y.right()),
            std::abs(2LL*x.x+x.width-2LL*y.x-y.width)/2});
        if((!ordinary_rows(a,b) && !continued_pitch(a,b) && !regular_pitch(a,b)) || style_break(a,b))return;
        const auto score=(gap+shorter)*65536+indent;
        if(score<next_score[a]){next_score[a]=score;next[a]=b;}
        if(score<previous_score[b]){previous_score[b]=score;previous[b]=a;}
    });
    auto row_order=std::move(pitch_order);
    detail::PageOrder(positions).arrange(row_order);
    // PageOrder locates the block among its neighbours. Within it, use
    // the projected normal, even when the shorter row starts higher.
    if(!tilted_heads.empty()) {
        std::vector<std::size_t> ordered;
        std::vector<bool> emitted(tilted_heads.size());
        for(auto r:row_order) {
            if(r>=tilted_heads.size())ordered.push_back(r);
            else if(!emitted[tilted_heads[r]]) {
                const auto head=tilted_heads[r];
                emitted[head]=true;
                for(auto j=head;j<tilted_heads.size() && tilted_heads[j]==head;++j)ordered.push_back(j);
            }
        }
        row_order=std::move(ordered);
    }
    // A scan fed in backwards has a common leftward axis on every row.
    // Invert the line order only for one unambiguous column. A stamp,
    // rotated chart label or second monitor must not turn the whole page.
    if(row_count>=3 && std::all_of(rows.begin(),rows.end(),[&](const Row& row) {
        const auto& first=source.lines[row.lines.front()];
        const auto axis=detail::label_axis(first.words.front());
        return axis.x<-.98 && same_monitor(first.monitor,source.lines[rows[0].lines.front()].monitor) &&
               (row.axis.x<-.98 || (row.lines.size()==1 && first.words.size()==1));
    })) {
        bool column=true;
        for(std::size_t i=1;i<row_count;++i) {
            const auto a=rows[row_order[i-1]].bounds,b=rows[row_order[i]].bounds;
            if(a.bottom()>b.y || a.x>=b.right() || b.x>=a.right())column=false;
        }
        if(column) {
            std::reverse(row_order.begin(),row_order.end());
            std::fill(next.begin(),next.end(),row_count);
            std::fill(previous.begin(),previous.end(),row_count);
        }
    }
    // Do not jump over a real intervening row merely because its smaller
    // type or indentation failed the continuation test. Check only selected
    // edges, keeping this bounded by the existing quadratic row search.
    for(std::size_t a=0;a<row_count;++a){
        const auto b=next[a];if(b==row_count || previous[b]!=a)continue;
        // Two aligned cells should read across their rows. Linking them
        // as a paragraph would read the column first, skipping its peers.
        if(positions[a].cell && positions[b].cell) {
            next[a]=row_count;previous[b]=row_count;
            continue;
        }
        const auto x=rows[a].layout,y=rows[b].layout;
        const auto left_edge=std::max(x.x,y.x);
        const auto right_edge=std::min(x.right(),y.right());
        for(std::size_t c=0;c<row_count;++c){
            if(c==a || c==b || isolated[rows[c].lines.front()] ||
               !same_monitor(source.lines[rows[a].lines.front()].monitor,source.lines[rows[c].lines.front()].monitor))continue;
            const auto z=rows[c].layout;
            if(z.y<x.bottom()-x.height/4 || z.y>=y.y)continue;
            const auto overlap=std::min(right_edge,z.right())-std::max<std::int64_t>(left_edge,z.x);
            if(overlap>0 && overlap*10>=std::min<std::int64_t>(right_edge-left_edge,z.width)*6){
                next[a]=row_count;previous[b]=row_count;break;
            }
        }
    }
    std::vector<bool> row_used(row_count);
    std::vector<ReadingBlock> result;std::uint64_t mask_pixels{};
    const auto finish=[&](ReadingBlock& block) {
        if(block.lines.empty())return;
        // A word read at its source box is still drawn at its own box; the
        // block (native target bounds) covers both, and each word's target.
        block.bounds=extents[block.lines.front()];
        for(const auto line:block.lines)block.bounds=united(block.bounds,extents[line]);
        mask_pixels+=std::uint64_t(block.bounds.width)*block.bounds.height;
        result.push_back(std::move(block));block={};
    };
    for(const auto first:row_order) {
        // Only a paragraph head starts a group. Reading order never cuts an
        // already established continuation into independent paragraphs.
        if(row_used[first] || (previous[first]!=row_count && next[previous[first]]==first))continue;
        ReadingBlock block;
        for(auto at=first;at!=row_count && !row_used[at];) {
            const auto& row=rows[at];
            // Keep a complete visual row together whenever it fits. This
            // also keeps recovered interior words at their literal position.
            if(row.lines.size()<=32 && row_text[at].size()<=8192 && row.bounds.width<=8192 &&
               row.bounds.height<=2048 && std::uint64_t(row.bounds.width)*row.bounds.height<=1048576){
                auto bounds=block.lines.empty()?row.bounds:united(block.bounds,row.bounds);
                const auto pixels=std::uint64_t(bounds.width)*bounds.height;
                if(!block.lines.empty() && (block.lines.size()+row.lines.size()>32 || block.text.size()+1+row_text[at].size()>8192 ||
                                           bounds.width>8192 || bounds.height>2048 || pixels>1048576)) {
                    finish(block);bounds=row.bounds;
                }
                if(!block.text.empty())block.text+=OKUREAD_TEXT('\n');
                block.text+=row_text[at];block.lines.insert(block.lines.end(),row.lines.begin(),row.lines.end());block.bounds=bounds;
            }else{
                // Oversized rows retain the existing bounded source chunks.
                finish(block);
                for(const auto index:row.lines){
                    auto text=source.lines[index].text();std::replace(text.begin(),text.end(),OKUREAD_TEXT('\t'),OKUREAD_TEXT(' '));
                    block={{index},boxes[index],std::move(text)};finish(block);
                }
            }
            row_used[at]=true;const auto candidate=next[at];
            at=candidate!=row_count && previous[candidate]==at?candidate:row_count;
        }
        finish(block);
    }
    // A silent second recognition joins the block that reads its host word,
    // within the same block limits; otherwise it keeps its own target and
    // text, as before round 8.
    for(std::size_t i=0;i<size;++i){
        if(host[i]==none)continue;
        const auto at=std::find_if(result.begin(),result.end(),[&](const auto& b){
            return std::find(b.lines.begin(),b.lines.end(),host[i])!=b.lines.end();});
        const auto bounds=at==result.end()?extents[i]:united(at->bounds,extents[i]);
        if(at!=result.end() && at->lines.size()<32 && bounds.width<=8192 && bounds.height<=2048 &&
           std::uint64_t(bounds.width)*bounds.height<=1048576){
            mask_pixels+=std::uint64_t(bounds.width)*bounds.height-std::uint64_t(at->bounds.width)*at->bounds.height;
            at->lines.push_back(i);at->bounds=bounds;++at->silent;
        }else{
            auto text=source.lines[i].text();std::replace(text.begin(),text.end(),OKUREAD_TEXT('\t'),OKUREAD_TEXT(' '));
            ReadingBlock own{{i},extents[i],std::move(text)};finish(own);
        }
    }
    if(mask_pixels>maximum_source_batch_pixels*2) {
        result.clear();
        for(std::size_t i=0;i<size;++i) {
            auto text=source.lines[i].text();std::replace(text.begin(),text.end(),OKUREAD_TEXT('\t'),OKUREAD_TEXT(' '));
            result.push_back({{i},extents[i],std::move(text)});
        }
    }
    for(auto& block:result){
        block.targets.clear();
        for(const auto line:block.lines)block.targets.insert(block.targets.end(),targets[line].begin(),targets[line].end());
    }
    return result;
}
}
