#pragma once
#include "source_lines.hpp"
#include "reading_order.hpp"
#include <array>
#include <bit>
#include <numeric>
#include <limits>
#include <string_view>
#include <cwctype>

namespace okuread::reading_fixture {
struct ReadingBlock {
    std::vector<std::size_t> lines;SourceBox bounds;std::wstring text;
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
// A clipped one-letter reread can land beside the measured word even when
// its mask is part of that word's last letter. Require the same suffix,
// an exact shared right edge and independently measured ink on both sides.
inline bool clipped_suffix_alias(const SourceWord& word,const SourceWord& peer) {
    if(word.drawing!=SourceWord::Drawing::approximate || !has_source_box(word) ||
       word.text.size()!=1 || !std::iswalnum(word.text.front()) || peer.text.size()<3 ||
       !peer.has_quad || !peer.can_draw() || !word.ink_cover || !peer.ink_cover ||
       std::towlower(word.text.front())!=std::towlower(peer.text.back()))return false;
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
inline bool tall_mark(wchar_t c) { return std::wstring_view(L"!?¡¿\"'“”’()[]{}«»*").find(c)!=std::wstring_view::npos; }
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
    if(!word.has_quad)return {};
    const auto& q=word.quad;
    const double dx=q[2]-q[0],dy=q[3]-q[1],length=std::hypot(dx,dy);
    // A locally straight part of a curved detection can have the same
    // upright or downward axis as the rest of a vertical label.
    if(dx>=0 && word.drawing!=SourceWord::Drawing::tilted &&
       !(word.drawing==SourceWord::Drawing::curved && std::abs(dy)>=8*std::abs(dx)))return {};
    const double height=std::hypot(q[6]-q[0],q[7]-q[1]);
    if(height<4 || length<.5*height || (dx>=0 && std::abs(dy)<.25*length))return {};
    return {dx/length,dy/length,height};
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
    if((end-begin>=2 || (axis.x<0 && start.words.size()>1)) && end-begin<=32)
        for(;begin!=end;++begin)result.push_back(begin->index);
    return result;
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
    const auto folded=[](std::wstring_view text){
        std::wstring result;for(const auto c:text)if(std::iswalnum(c))result+=static_cast<wchar_t>(std::towlower(c));return result;
    };
    // The same word with a letter misread: at most one edit per four letters
    // (both at least 3 letters). Used only for a box the word covers by 30%.
    const auto near_identical=[](const std::wstring& a,const std::wstring& b){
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
                    const bool cover=w*h*10>=std::int64_t(own.width)*own.height*3;
                    // A reading of one or two letters is inside many words;
                    // it must also lie on the word (30% of its box).
                    const bool contained=u.find(t)!=std::wstring::npos || t.find(u)!=std::wstring::npos;
                    const bool same=!t.empty() && !u.empty() &&
                        ((contained && (cover || std::min(t.size(),u.size())>=3)) || (cover && near_identical(t,u)));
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
    for(std::size_t i=0;i<size;++i) {
        if(isolated[i])continue;
        const auto axis=detail::label_axis(source.lines[i].words.front());
        if(!axis.height)continue;
        auto run=detail::label_run(source,i,axis,isolated);
        if(run.empty())continue;
        auto bounds=boxes[i];
        for(const auto id:run) {
            isolated[id]=used[id]=true;
            bounds=united(bounds,boxes[id]);
        }
        rows.push_back({std::move(run),bounds,{},axis});
    }
    // A vertical label without a compatible neighbour must not rejoin
    // the same boxes as a top-to-bottom paragraph in the horizontal pass.
    for(std::size_t i=0;i<size;++i) {
        if(isolated[i])continue;
        const auto axis=detail::label_axis(source.lines[i].words.front());
        if(axis.height && std::abs(axis.y)>=8*std::abs(axis.x))isolated[i]=true;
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
            for(const auto c:word.text)if(std::wstring_view(L"acemnorsuvwxz").find(c)==std::wstring_view::npos)ink_scale[i].xheight=false;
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
        for(const auto [shift,weight]:{std::pair{16U,299},std::pair{8U,587},std::pair{0U,114}}){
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
    std::vector<std::wstring> row_text(rows.size());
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
        for(const auto* word:words){if(!row_text[r].empty())row_text[r]+=L' ';row_text[r]+=word->text;}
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
        const auto indent=std::min({std::abs(std::int64_t(x.x)-y.x),std::abs(x.right()-y.right()),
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
            if(other>0 && std::abs(other-distance)*3<=std::max(other,distance))return true;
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
            if(other>0 && std::abs(other-distance)*8<=std::max(other,distance))return running_text(a) && running_text(b);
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
        const auto indent=std::min({std::abs(std::int64_t(x.x)-y.x),std::abs(x.right()-y.right()),
            std::abs(2LL*x.x+x.width-2LL*y.x-y.width)/2});
        if((!ordinary_rows(a,b) && !continued_pitch(a,b) && !regular_pitch(a,b)) || style_break(a,b))return;
        const auto score=(gap+shorter)*65536+indent;
        if(score<next_score[a]){next_score[a]=score;next[a]=b;}
        if(score<previous_score[b]){previous_score[b]=score;previous[b]=a;}
    });
    auto row_order=std::move(pitch_order);
    detail::PageOrder(positions).arrange(row_order);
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
                if(!block.text.empty())block.text+=L'\n';
                block.text+=row_text[at];block.lines.insert(block.lines.end(),row.lines.begin(),row.lines.end());block.bounds=bounds;
            }else{
                // Oversized rows retain the existing bounded source chunks.
                finish(block);
                for(const auto index:row.lines){
                    auto text=source.lines[index].text();std::replace(text.begin(),text.end(),L'\t',L' ');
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
            auto text=source.lines[i].text();std::replace(text.begin(),text.end(),L'\t',L' ');
            ReadingBlock own{{i},extents[i],std::move(text)};finish(own);
        }
    }
    if(mask_pixels>maximum_source_batch_pixels*2) {
        result.clear();
        for(std::size_t i=0;i<size;++i) {
            auto text=source.lines[i].text();std::replace(text.begin(),text.end(),L'\t',L' ');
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
