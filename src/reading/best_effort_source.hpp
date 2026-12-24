#pragma once
#include "source_lines.hpp"
#include <climits>
#include <optional>
#include <unordered_set>

namespace okuread::reading_fixture {
struct ApproximateCandidate {
    SourceWord word;
    SourceBox monitor;
    bool invalid_original{};
    unsigned line{};
    bool precise_palette{};
    std::array<float,8> letter_quad{};
    bool from_curve{};
    float confidence{1.0F};
};
inline constexpr std::size_t maximum_approximate_candidates=maximum_source_batch_words*2;
inline SourceWord approximate_drawing(SourceWord word) {
    // Draw the whole literal using independent natural-ink X/Y scales.
    // This never changes the OCR result's precise-fit or confidence flags.
    word.drawing=SourceWord::Drawing::approximate;word.has_quad=false;word.quad={};word.letters={};word.seeded_bands=false;word.approximate=true;
    bool distinguishable=false;
    for(unsigned channel=0;channel<3;++channel)distinguishable=distinguishable ||
        std::abs(int((word.foreground>>(8*channel))&255)-int((word.background>>(8*channel))&255))>32;
    if(!distinguishable){word.has_colors=false;word.has_outline=false;word.outline=0;word.outline_width=0;}
    if(!word.has_colors){word.flat_paper=false;word.ink_cover.reset();}
    return word;
}
inline std::optional<ApproximateCandidate> approximate_candidate(const SourceWord& original,SourceBox monitor,unsigned line=0,
        bool from_curve=false,float confidence=1.0F) {
    const auto left=std::max<std::int64_t>(original.box.x,monitor.x),top=std::max<std::int64_t>(original.box.y,monitor.y);
    const auto right=std::min(original.box.right(),monitor.right()),bottom=std::min(original.box.bottom(),monitor.bottom());
    if(right<=left || bottom<=top)return {};
    auto word=approximate_drawing(original);
    auto width=static_cast<int>(right-left),height=static_cast<int>(bottom-top);
    const auto scale=std::min({1.,8192./width,8192./height,std::sqrt(1048576./(double(width)*height))});
    width=std::max(1,static_cast<int>(std::floor(width*scale)));height=std::max(1,static_cast<int>(std::floor(height*scale)));
    word.box={static_cast<int>(left+(right-left-width)/2),static_cast<int>(top+(bottom-top-height)/2),width,height};
    // The paper was measured around the original box only (decision 0026).
    if(word.box.x!=original.box.x || word.box.y!=original.box.y || word.box.width!=original.box.width || word.box.height!=original.box.height){
        word.flat_paper=false;
        // Round 9: the cover stays on the measured letters around the new box.
        word.ink_cover=rebase_ink_cover(word.ink_cover,word.box.x-original.box.x,word.box.y-original.box.y,word.box.width,word.box.height);
    }
    if(!cover_within_reach(word,monitor))word.ink_cover.reset();
    try{SourceLineView{monitor,{&word,1}}.validate();}catch(const std::exception&){return {};}
    const bool precise_palette=original.can_draw() && original.has_colors && word.has_colors;
    if (original.has_quad && word.box.x==original.box.x && word.box.y==original.box.y &&
        word.box.width==original.box.width && word.box.height==original.box.height) {
        word.letters=original.letters;
        word.seeded_bands=word.letters.count && original.seeded_bands;
    }
    return ApproximateCandidate{std::move(word),monitor,false,line,precise_palette,original.quad,from_curve,confidence};
}
inline bool approximate_similar_color(std::uint32_t a,std::uint32_t b,int tolerance) {
    for(unsigned c=0;c<3;++c)if(std::abs(int((a>>(8*c))&255)-int((b>>(8*c))&255))>tolerance)return false;return true;
}
inline int approximate_luma(std::uint32_t c){return (77*int((c>>16)&255)+150*int((c>>8)&255)+29*int(c&255))/256;}
inline int approximate_channel_diff(std::uint32_t a,std::uint32_t b) noexcept {
    int diff{};
    for(unsigned c=0;c<3;++c)diff=std::max(diff,std::abs(int((a>>(8*c))&255U)-int((b>>(8*c))&255U)));
    return diff;
}
// Unfitted false words over pictures (a stray forehead/artwork mark, a dim
// background sign, a low-contrast speck) stay in the reading tree as
// reading-only unfitted_ink instead of being promoted to drawn approximate
// text. Real words with nearby height-compatible fitted peers, or multi-char
// ordinary text, are never suppressed.
inline bool isolated_picture_artifact(const SourceWord& promoted,const SourceWord& original,SourceBox monitor,
        const SourceLines& source,bool from_curve,float confidence) {
    if(original.drawing!=SourceWord::Drawing::unfitted_ink)return false;
    const auto b=promoted.box;
    const double bcy=b.y+b.height*.5;
    for(const auto& line:source.lines){
        if(line.monitor.x!=monitor.x || line.monitor.y!=monitor.y ||
           line.monitor.width!=monitor.width || line.monitor.height!=monitor.height)continue;
        for(const auto& other:line.words){
            if(other.origin==original.origin || !other.has_quad ||
               (other.drawing!=SourceWord::Drawing::replace && other.drawing!=SourceWord::Drawing::tilted))continue;
            const auto o=other.box;
            const int min_h=std::min(b.height,o.height),max_h=std::max(b.height,o.height);
            if(min_h*20<max_h*9)continue;
            const int gap_x=std::max(0,std::max(b.x-static_cast<int>(o.right()),o.x-static_cast<int>(b.right())));
            const int ov_y=std::min(static_cast<int>(b.bottom()),static_cast<int>(o.bottom()))-std::max(b.y,o.y);
            if(ov_y>0 && ov_y*20>=min_h*7 && gap_x<=std::max(36,max_h*3))return false;
            if(promoted.text.size()>=2 && std::abs((o.y+o.height*.5)-bcy)<=std::max(60.,max_h*3.) &&
               gap_x<=std::max(60,max_h*3))return false;
        }
    }
    if(!promoted.has_colors)return true;
    if(promoted.text.size()==1 && !original.flat_paper)return true;
    if(!original.flat_paper && b.height>=48 &&
       (from_curve || confidence<0.88F || approximate_channel_diff(promoted.foreground,promoted.background)<64))
        return true;
    return false;
}
inline void approximate_weight(SourceWord& word,const SourceLines& source,SourceBox monitor) {
    if(!word.is_approximate() || word.weight_tier!=0)return;
    std::vector<std::uint8_t> tiers;
    std::uint8_t single_tier{};
    int single_gap=INT_MAX;
    for(const auto& line:source.lines){
        if(line.monitor.x!=monitor.x || line.monitor.y!=monitor.y ||
           line.monitor.width!=monitor.width || line.monitor.height!=monitor.height)continue;
        for(const auto& other:line.words){
            if(other.origin==word.origin || !other.has_quad ||
               (other.drawing!=SourceWord::Drawing::replace && other.drawing!=SourceWord::Drawing::tilted))continue;
            const int ov=std::min(static_cast<int>(word.box.bottom()),static_cast<int>(other.box.bottom()))-
                         std::max(word.box.y,other.box.y);
            const int min_h=std::min(word.box.height,other.box.height),max_h=std::max(word.box.height,other.box.height);
            if(ov<=0 || ov*5<min_h*2 || min_h*20<max_h*7)continue;
            const int gap=std::max(0,std::max(word.box.x-static_cast<int>(other.box.right()),
                                              other.box.x-static_cast<int>(word.box.right())));
            if(gap>std::max(180,min_h*10))continue;
            if(word.has_colors && other.has_colors &&
               std::abs(approximate_luma(word.foreground)-approximate_luma(other.foreground))>56)continue;
            tiers.push_back(other.weight_tier);
            if(other.text.size()>=2 && gap<=std::max(40,max_h*2) && gap<single_gap){
                single_gap=gap;
                single_tier=other.weight_tier;
            }
        }
    }
    if(tiers.size()>=2){
        std::sort(tiers.begin(),tiers.end());
        word.weight_tier=tiers[tiers.size()/2];
    }else if(tiers.size()==1 && single_gap!=INT_MAX){
        word.weight_tier=single_tier;
    }
}
inline void approximate_palette(SourceWord& word,std::span<const ApproximateCandidate> candidates) {
    const auto own=std::find_if(candidates.begin(),candidates.end(),[&](const auto& c){return c.word.origin==word.origin;});
    if(own==candidates.end())return;
    struct Cluster {const ApproximateCandidate* first{};unsigned count{};};
    std::array<Cluster,16> clusters{};std::size_t cluster_count{};unsigned donors{};
    for(const auto& donor:candidates){
        if(donor.line!=own->line || donor.monitor.x!=own->monitor.x || donor.monitor.y!=own->monitor.y ||
           donor.monitor.width!=own->monitor.width || donor.monitor.height!=own->monitor.height || !donor.precise_palette)continue;
        ++donors;auto found=std::find_if(clusters.begin(),clusters.begin()+cluster_count,[&](const auto& c){
            return approximate_similar_color(donor.word.foreground,c.first->word.foreground,24) && approximate_similar_color(donor.word.background,c.first->word.background,32);
        });
        if(found!=clusters.begin()+cluster_count)++found->count;
        else if(cluster_count<clusters.size())clusters[cluster_count++]={&donor,1};
        if(donors==64)break;
    }
    if(!cluster_count)return;
    const auto best=std::max_element(clusters.begin(),clusters.begin()+cluster_count,[](const auto& a,const auto& b){return a.count<b.count;});
    if(best->count<2 || best->count*5<donors*3)return;
    const auto& reference=best->first->word;
    const bool inverse=(approximate_luma(word.foreground)-approximate_luma(word.background))*(approximate_luma(reference.foreground)-approximate_luma(reference.background))<0;
    if(!word.has_colors || (inverse && approximate_similar_color(word.foreground,reference.background,32))){
        // Drawing-only approximation for an unfitted/inverted label. A
        // precisely fitted word is never recolored by this fallback policy.
        word.foreground=reference.foreground;word.background=reference.background;word.has_colors=true;
        word.has_outline=reference.has_outline;word.outline=reference.outline;word.outline_width=reference.outline_width;
        word.flat_paper=false; // Measured against another paper colour.
        word.ink_cover.reset();
    }
}
inline bool approximate_overlap(SourceBox a,SourceBox b) {
    return a.x<b.right() && b.x<a.right() && a.y<b.bottom() && b.y<a.bottom();
}
inline bool same_source_box(SourceBox a,SourceBox b) {
    return a.x==b.x && a.y==b.y && a.width==b.width && a.height==b.height;
}
// An exact compressed-grid fallback closes holes lost by the fast 32-choice
// search. Prefix sums and a histogram sweep have bounded memory/work, independent
// of physical monitor pixels. No accepted box is ever moved or covered.
inline std::optional<SourceBox> approximate_free_rectangle(SourceBox search,SourceBox original,
        std::span<const SourceBox> occupied,int minimum_width,int minimum_height,std::size_t& work,bool nearby) {
    constexpr std::size_t maximum_work=2000000;
    std::vector<int> xs{search.x,static_cast<int>(search.right())},ys{search.y,static_cast<int>(search.bottom())};
    std::vector<SourceBox> clips;
    for(const auto box:occupied){
        if(++work>maximum_work)return {};
        const auto l=std::max(box.x,search.x),t=std::max(box.y,search.y);
        const auto r=std::min(box.right(),search.right()),b=std::min(box.bottom(),search.bottom());
        if(r<=l || b<=t)continue;
        clips.push_back({l,t,static_cast<int>(r-l),static_cast<int>(b-t)});
        xs.push_back(l);xs.push_back(static_cast<int>(r));ys.push_back(t);ys.push_back(static_cast<int>(b));
    }
    const auto unique=[](auto& a){std::sort(a.begin(),a.end());a.erase(std::unique(a.begin(),a.end()),a.end());};
    unique(xs);unique(ys);
    if(xs.size()<2 || ys.size()<2)return {}; // No positive-area grid cell.
    const auto nx=xs.size(),ny=ys.size(),cost=nx*ny*6+clips.size()*4;
    if(work>maximum_work || cost>maximum_work-work)return {};
    work+=cost;
    std::vector<int> grid(nx*ny);
    for(const auto box:clips){
        const auto l=std::lower_bound(xs.begin(),xs.end(),box.x)-xs.begin(),r=std::lower_bound(xs.begin(),xs.end(),box.right())-xs.begin();
        const auto t=std::lower_bound(ys.begin(),ys.end(),box.y)-ys.begin(),b=std::lower_bound(ys.begin(),ys.end(),box.bottom())-ys.begin();
        ++grid[t*nx+l];--grid[t*nx+r];--grid[b*nx+l];++grid[b*nx+r];
    }
    for(std::size_t y=0;y<ny;++y)for(std::size_t x=0;x<nx;++x){
        auto& value=grid[y*nx+x];if(x)value+=grid[y*nx+x-1];if(y)value+=grid[(y-1)*nx+x];if(x && y)value-=grid[(y-1)*nx+x-1];
    }
    std::vector<int> heights(nx-1);std::vector<std::size_t> stack;stack.reserve(nx);
    std::optional<SourceBox> best;double best_score=-1;std::int64_t best_distance=INT64_MAX;
    const auto consider=[&](SourceBox free){
        const int w=std::min(original.width,free.width),h=std::min(original.height,free.height);
        if(w<minimum_width || h<minimum_height)return;
        std::int64_t min_x=free.x,max_x=free.right()-w,min_y=free.y,max_y=free.bottom()-h;
        if(nearby){
            min_x=std::max(min_x,std::int64_t(original.x)-original.height);max_x=std::min(max_x,std::int64_t(original.x)+original.height);
            min_y=std::max(min_y,std::int64_t(original.y)-original.height);max_y=std::min(max_y,std::int64_t(original.y)+original.height);
        }
        if(min_x>max_x || min_y>max_y)return;
        const auto x=std::clamp(std::int64_t(original.x),min_x,max_x),y=std::clamp(std::int64_t(original.y),min_y,max_y);
        const auto score=std::min(double(w)/original.width,double(h)/original.height);
        const auto distance=std::abs(x-original.x)+std::abs(y-original.y);
        if(score>best_score || (score==best_score && distance<best_distance)){
            best=SourceBox{static_cast<int>(x),static_cast<int>(y),w,h};best_score=score;best_distance=distance;
        }
    };
    for(std::size_t y=0;y+1<ny;++y){
        for(std::size_t x=0;x+1<nx;++x)heights[x]=grid[y*nx+x]?0:heights[x]+ys[y+1]-ys[y];
        stack.clear();
        for(std::size_t x=0;x<nx;++x){
            const auto current=x+1<nx?heights[x]:0;
            while(!stack.empty() && heights[stack.back()]>current){
                const auto height=heights[stack.back()];stack.pop_back();const auto left=stack.empty()?0:stack.back()+1;
                consider({xs[left],ys[y+1]-height,xs[x]-xs[left],height});
            }
            if(x+1<nx)stack.push_back(x);
        }
    }
    return best;
}
// Choose one maximal free rectangle; overlapping alternatives are intentional.
// Partitioning into four disjoint pieces would unnecessarily discard a useful
// full-height side strip. Never alter any previously accepted reading target.
inline std::optional<SourceBox> approximate_position(const ApproximateCandidate& candidate,
        std::span<const SourceBox> occupied,std::size_t& work) {
    constexpr std::size_t maximum_work=2000000;
    if(work>maximum_work)return {};
    const auto original=candidate.word.box;
    const int minimum_width=std::min(original.width,std::max(4,static_cast<int>(std::min<std::size_t>(64,candidate.word.text.size()*2))));
    const int minimum_height=std::min(6,original.height);
    const auto score=[&](SourceBox b){return std::min(double(b.width)/original.width,double(b.height)/original.height);};
    const auto usable=[&](SourceBox b){return b.width>=minimum_width && b.height>=minimum_height;};
    // Equal retention ties go to the strip whose centre is nearest the source
    // centre (doubled coordinates stay integral), then to the earliest strip.
    const auto centre_cost=[&](SourceBox b){
        return std::abs(2*std::int64_t(b.x)+b.width-2*std::int64_t(original.x)-original.width)+
               std::abs(2*std::int64_t(b.y)+b.height-2*std::int64_t(original.y)-original.height);
    };
    std::vector<SourceBox> choices{original};
    for(const auto other:occupied){
        std::vector<SourceBox> next;next.reserve(choices.size()*2);
        const auto add=[&](SourceBox b){if(usable(b) && std::none_of(next.begin(),next.end(),[&](auto old){return same_source_box(old,b);}))next.push_back(b);};
        for(const auto box:choices){
            if(++work>maximum_work)return {};
            if(!approximate_overlap(box,other)){add(box);continue;}
            if(other.x>box.x && other.x<box.right())add({box.x,box.y,other.x-box.x,box.height});
            if(other.right()>box.x && other.right()<box.right())add({static_cast<int>(other.right()),box.y,static_cast<int>(box.right()-other.right()),box.height});
            if(other.y>box.y && other.y<box.bottom())add({box.x,box.y,box.width,other.y-box.y});
            if(other.bottom()>box.y && other.bottom()<box.bottom())add({box.x,static_cast<int>(other.bottom()),box.width,static_cast<int>(box.bottom()-other.bottom())});
        }
        std::stable_sort(next.begin(),next.end(),[&](auto a,auto b){
            const auto sa=score(a),sb=score(b);return sa!=sb?sa>sb:centre_cost(a)<centre_cost(b);
        });
        if(next.size()>32)next.resize(32);choices=std::move(next);if(choices.empty())break;
    }
    if(!choices.empty())return *std::min_element(choices.begin(),choices.end(),[&](auto a,auto b){
        const auto sa=score(a),sb=score(b);return sa!=sb?sa>sb:centre_cost(a)<centre_cost(b);
    });
    if(const auto free=approximate_free_rectangle(original,original,occupied,minimum_width,minimum_height,work,false))return free;
    // A fully occupied OCR box has no source-positioned solution. Try a nearby
    // complete rectangle, at most one word-height away on either axis, on the
    // SAME monitor. This is explicitly approximate placement, not an ink fit.
    const auto monitor=candidate.monitor;
    const int distance=original.height;
    std::vector<SourceBox> nearby;
    const auto propose=[&](std::int64_t x,std::int64_t y){
        x=std::clamp(x,std::int64_t(monitor.x),monitor.right()-original.width);
        y=std::clamp(y,std::int64_t(monitor.y),monitor.bottom()-original.height);
        if(std::abs(x-original.x)>distance || std::abs(y-original.y)>distance)return;
        nearby.push_back({static_cast<int>(x),static_cast<int>(y),original.width,original.height});
    };
    propose(original.x-distance,original.y);propose(original.x+distance,original.y);
    propose(original.x,original.y-distance);propose(original.x,original.y+distance);
    for(const int dx:{-distance,distance})for(const int dy:{-distance,distance})propose(original.x+dx,original.y+dy);
    for(const auto other:occupied){
        if(!approximate_overlap(original,other))continue;
        propose(std::int64_t(other.x)-original.width,original.y);propose(other.right(),original.y);
        propose(original.x,std::int64_t(other.y)-original.height);propose(original.x,other.bottom());
        if(nearby.size()>=128)break;
    }
    std::stable_sort(nearby.begin(),nearby.end(),[&](auto a,auto b){
        const auto cost=[&](auto c){return std::abs(std::int64_t(c.x)-original.x)+std::abs(std::int64_t(c.y)-original.y);};return cost(a)<cost(b);
    });
    for(const auto box:nearby){
        bool clear=true;for(const auto other:occupied){if(++work>maximum_work)return {};if(approximate_overlap(box,other)){clear=false;break;}}
        if(clear && usable(box))return box;
    }
    const auto l=std::max<std::int64_t>(monitor.x,std::int64_t(original.x)-distance),t=std::max<std::int64_t>(monitor.y,std::int64_t(original.y)-distance);
    const auto r=std::min(monitor.right(),original.right()+distance),b=std::min(monitor.bottom(),original.bottom()+distance);
    return approximate_free_rectangle({static_cast<int>(l),static_cast<int>(t),static_cast<int>(r-l),static_cast<int>(b-t)},
        original,occupied,minimum_width,minimum_height,work,true);
}
struct ApproximateCompletion {
    std::vector<SourceWord> promoted;
    std::vector<std::size_t> added;
    std::size_t placement_work{};
};
// A near-full in-place fallback can still use the fitted letter landmarks.
// Convert from the original quad to its actual drawing box. A displaced or
// severely clipped word has no claim to those coordinates.
inline LetterBands approximate_letter_bands(const ApproximateCandidate& candidate, SourceBox box) {
    const auto& w=candidate.word;
    if (w.letters.count<3 || box.x<w.box.x || box.y<w.box.y ||
        box.right()>w.box.right() || box.bottom()>w.box.bottom() ||
        box.width<.90*w.box.width || box.height<.90*w.box.height) return {};
    const auto& initial=w.letters.values[0];
    const auto& tail=w.letters.values[w.letters.count-1];
    if (tail.bottom-tail.top>.77*(initial.bottom-initial.top)) return {};
    // Axis-aligned glyphs can approximate a shallow tilt. A steeper or skewed
    // source needs its original projection to retain meaningful letter bands.
    const auto& q=candidate.letter_quad;
    if (std::max(std::abs(q[3]-q[1]),std::abs(q[5]-q[7]))>.1*w.box.width ||
        std::max(std::abs(q[6]-q[0]),std::abs(q[4]-q[2]))>.15*w.box.height) return {};
    auto frame=source_projection(q,w.box.width,w.box.height);
    if (!frame) return {};
    LetterBands result{};
    const auto unit=[](double v){return static_cast<std::uint8_t>(std::clamp(std::lround(v*255),0L,255L));};
    for(unsigned i=0;i<w.letters.count;++i) {
        auto band=w.letters.values[i];
        const auto lo=SourceProjection::map(frame->forward,band.left/255.,band.top/255.);
        const auto hi=SourceProjection::map(frame->forward,band.right/255.,band.bottom/255.);
        if (!lo || !hi) return {};
        const double x0=w.box.x-box.x+lo->x,x1=w.box.x-box.x+hi->x;
        const double y0=w.box.y-box.y+lo->y,y1=w.box.y-box.y+hi->y;
        if (std::min(x1,double(box.width))-std::max(0.,x0)<.45*(x1-x0) ||
            y0 < -1 || y1 > box.height+1) return {};
        band={unit(x0/box.width),unit(x1/box.width),unit(y0/box.height),unit(y1/box.height)};
        if(band.right<=band.left || band.bottom<=band.top || (i && band.left<=result.values[i-1].right)) return {};
        result.values[result.count++]=band;
    }
    return result;
}
inline ApproximateCompletion complete_approximate_drawing(SourceLines& source,
        std::span<const ApproximateCandidate> candidates,bool add_missing=true) {
    ApproximateCompletion result;std::unordered_set<std::uint32_t> present;
    std::vector<SourceBox> occupied;std::uint64_t pixels{},characters{},words{},bytes=8;
    bool any_styled{};
    for(const auto& line:source.lines)for(const auto& word:line.words)any_styled=any_styled || word.has_style();
    for(const auto& item:candidates)any_styled=any_styled || item.word.has_style();
    const std::uint64_t word_overhead=any_styled?76:72;
    for(auto& line:source.lines){
        const auto b=line.bounds();pixels+=std::uint64_t(b.width)*b.height;characters+=line.text().size();bytes+=28;
        for(auto& word:line.words){
            present.insert(word.origin);occupied.push_back(word.box);++words;bytes+=word_overhead+2*word.text.size()+4*word.letters.count;
        }
    }
    for(auto& line:source.lines) {
        for(auto& word:line.words) {
            if(!word.can_draw()) {
                const auto original=std::find_if(candidates.begin(),candidates.end(),[&](const auto& item){
                    return item.word.origin==word.origin;
                });
                bool from_curve{};float confidence{1.0F};
                if(original!=candidates.end()){from_curve=original->from_curve;confidence=original->confidence;}
                auto promoted=approximate_drawing(word);
                approximate_palette(promoted,candidates);
                // An isolated picture mark stays reading-only (Neon, round 8).
                if(!isolated_picture_artifact(promoted,word,line.monitor,source,from_curve,confidence)){
                    result.promoted.push_back(word);
                    word=std::move(promoted);
                    if(original!=candidates.end()) {
                        const auto bands=approximate_letter_bands(*original,word.box);
                        if(bytes+4*bands.count<=maximum_source_batch_bytes) {
                            word.letters=bands;
                            word.seeded_bands=bands.count && original->word.seeded_bands;
                            bytes+=4*bands.count;
                        }
                    }
                    approximate_weight(word,source,line.monitor);
                }
            }
        }
    }
    if(!add_missing)return result;
    for(std::size_t i=0;i<candidates.size();++i){
        const auto& item=candidates[i];if(present.contains(item.word.origin))continue;
        if(source.lines.size()==maximum_source_lines || words==maximum_source_batch_words)break;
        const auto position=approximate_position(item,occupied,result.placement_work);if(!position)continue;
        const auto letters=approximate_letter_bands(item,*position);
        const auto next_pixels=pixels+std::uint64_t(position->width)*position->height;
        const auto next_characters=characters+item.word.text.size(),next_bytes=bytes+28+word_overhead+2*item.word.text.size()+4*letters.count;
        if(next_pixels>maximum_source_batch_pixels || next_characters>maximum_source_batch_characters || next_bytes>maximum_source_batch_bytes)continue;
        auto word=item.word;
        word.letters=letters;
        word.seeded_bands=letters.count && item.word.seeded_bands;
        if(position->x!=word.box.x || position->y!=word.box.y || position->width!=word.box.width || position->height!=word.box.height){
            word.flat_paper=false;
            // Round 9: a strip of the measured box or a moved drawing keeps the
            // whole cover where the letters were measured (drawn with its block).
            word.ink_cover=rebase_ink_cover(word.ink_cover,position->x-word.box.x,position->y-word.box.y,position->width,position->height);
        }
        word.box=*position;
        word.displaced=word.box.x<item.word.box.x || word.box.y<item.word.box.y ||
            word.box.right()>item.word.box.right() || word.box.bottom()>item.word.box.bottom();
        // A word fitted within its own source box participates in reading
        // exactly like its neighbours. Isolate only displaced fallbacks:
        // their convenient drawing location is not paragraph evidence.
        word.drawing=word.displaced?SourceWord::Drawing::approximate_separate:SourceWord::Drawing::approximate;
        // The words around its source box are its paragraph evidence; the
        // moved drawing location is not (decision 0017, council round 7).
        // A word clipped into a free strip of its own box also keeps that
        // box: grouping compares it with the words that took the rest of it
        // (a second recognition of their ink, council round 8).
        if(word.displaced || !same_source_box(word.box,item.word.box))word.reading_box=item.word.box;
        if(!cover_within_reach(word,item.monitor))word.ink_cover.reset();
        approximate_palette(word,candidates);
        approximate_weight(word,source,item.monitor);
        SourceLine line{item.monitor,{std::move(word)}};line.validate();
        source.lines.push_back(std::move(line));occupied.push_back(*position);present.insert(item.word.origin);
        pixels=next_pixels;characters=next_characters;bytes=next_bytes;++words;result.added.push_back(i);
    }
    if(!source.lines.empty())source.validate();return result;
}
}
