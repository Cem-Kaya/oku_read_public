#pragma once
#include "source_line.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <span>
#include <utility>
#include <vector>

namespace okuread::reading_fixture::detail {
// Order already formed rows and mark short cells that should remain
// independent. Keep text, source coordinates and hit targets intact.
// Positions use the median ink height
// and centre computed for paragraph grouping.
struct ReadingRow {
    SourceBox monitor,box;
    unsigned words{};
    static constexpr std::uint32_t unknown=0xffffffffU;
    std::uint32_t paper{unknown};
    bool cell{};
    std::int64_t centre() const { return 2LL*box.y+box.height; }
};

class PageOrder {
    using Indices=std::span<std::size_t>;
    const std::span<ReadingRow> rows;

    struct Column {
        Indices ids;
        std::int64_t top{},bottom{};
        int height{};
        std::uint32_t paper{ReadingRow::unknown};
        bool prose{},mixed_sizes{};
    };
    Column column(Indices ids) const {
        Column c{ids,rows[ids.front()].box.y,rows[ids.front()].box.bottom()};
        std::vector<int> heights;
        std::map<std::uint32_t,std::size_t> colours;
        std::size_t votes{},phrases{};
        for(const auto i:ids) {
            const auto& row=rows[i];
            c.top=std::min<std::int64_t>(c.top,row.box.y);
            c.bottom=std::max(c.bottom,row.box.bottom());
            heights.push_back(row.box.height);
            phrases+=row.words>=3 && row.box.width>=6LL*row.box.height;
            if(row.paper!=ReadingRow::unknown) {
                const auto count=++colours[row.paper];
                if(count>votes) { votes=count;c.paper=row.paper; }
            }
        }
        // Alternating row stripes can split a column evenly. Then neither
        // colour is the paper of the column.
        if(votes*2<=ids.size())c.paper=ReadingRow::unknown;
        c.prose=phrases*2>=ids.size();
        std::sort(heights.begin(),heights.end());
        c.height=heights[heights.size()/2];
        c.mixed_sizes=2LL*heights[heights.size()*3/4]>=3LL*heights[heights.size()/4];
        std::sort(ids.begin(),ids.end(),[&](auto a,auto b){return rows[a].centre()<rows[b].centre();});
        return c;
    }

    static bool distinct_paper(std::uint32_t a,std::uint32_t b) {
        if(a==ReadingRow::unknown || b==ReadingRow::unknown)return false;
        for(const auto shift:{0,8,16})
            if(std::abs(int((a>>shift)&255)-int((b>>shift)&255))>=12)return true;
        return false;
    }

    // Visit the cells of two columns that share a row. Each row can support
    // only one match in its neighbour.
    template<class Visit>
    void shared_rows(const Column& a,const Column& b,Visit visit) const {
        std::size_t i{},j{};
        while(i<a.ids.size() && j<b.ids.size()) {
            const auto& l=rows[a.ids[i]];
            const auto& r=rows[b.ids[j]];
            const auto delta=l.centre()-r.centre();
            if(std::abs(delta)<=std::min(l.box.height,r.box.height)) { visit(l,r);++i;++j; }
            else if(delta<0)++i;
            else ++j;
        }
    }

    // A common row rhythm across a gutter usually means cells in a table.
    bool separate(const Column& a,const Column& b,std::int64_t gap) const {
        const auto h=std::max(a.height,b.height);
        if(gap<std::min(a.height,b.height) ||
           std::min(a.bottom,b.bottom)-std::max(a.top,b.top)<3LL*h)return false;
        if(a.prose && b.prose && gap>=3LL*h)return true;
        if(std::min(a.ids.size(),b.ids.size())<4)return false;
        std::size_t aligned{};
        shared_rows(a,b,[&](const auto&,const auto&){++aligned;});
        const auto count=std::min(a.ids.size(),b.ids.size());
        if(aligned*2>count && aligned*2>=std::max(a.ids.size(),b.ids.size()))return false;
        // When one label crosses a column gap, the projection can merge
        // several columns. Repeated baselines still identify a single table.
        if(aligned*3>=2*count && count>=6) {
            const auto levels=[&](const Column& column) {
                auto anchor=column.ids.front();
                std::size_t n=1;
                for(auto i:column.ids) {
                    if(rows[i].centre()-rows[anchor].centre()<=std::min(rows[i].box.height,rows[anchor].box.height))continue;
                    anchor=i;
                    ++n;
                }
                return n;
            };
            if(2*aligned>=std::max(levels(a),levels(b)))return false;
        }
        // Two independent signals for a pane boundary. A repeated change in
        // measured paper can support a narrow gutter. Without a reliable
        // colour, require more whitespace and almost no shared baselines.
        if(a.paper==ReadingRow::unknown || b.paper==ReadingRow::unknown)
            return gap>=2LL*h && aligned*5<=count;
        return distinct_paper(a.paper,b.paper);
    }

    // Project the reading rows onto x. A heading that spans panes joins
    // them. A single short label grazing another column may overhang its
    // pane, but it stays intact and the usual alignment tests still apply.
    std::vector<std::int64_t> gutters(Indices ids) const {
        std::vector<std::int64_t> cuts;
        if(ids.size()<6)return cuts;
        std::vector<std::size_t> by_x(ids.begin(),ids.end());
        std::sort(by_x.begin(),by_x.end(),[&](auto a,auto b){return rows[a].box.x<rows[b].box.x;});
        // Side-by-side lists sometimes share every baseline. Look for
        // repeated groups of label/value columns on distinct backgrounds.
        // Alternating colours on individual table columns are insufficient.
        std::vector<std::int64_t> list_cuts;
        std::uint32_t paper=ReadingRow::unknown;
        unsigned columns{},mixed_columns{},total_columns{};
        std::size_t shared{},unequal{};
        bool lists=true;
        Column prior{};
        std::int64_t widest{},cut{},right{};
        for(std::size_t start=0;start<by_x.size();) {
            const auto box=rows[by_x[start]].box;
            const auto gap=box.x-right;
            if(gap>widest) { widest=gap;cut=right+gap/2; }
            right=box.right();
            auto second_right=std::int64_t(box.x);
            auto outer=by_x[start];
            auto end=start+1;
            while(end<by_x.size() && rows[by_x[end]].box.x<=right) {
                const auto next=rows[by_x[end]].box;
                const auto& last=rows[outer];
                // Without the outlier there must be a real gap. Do not
                // excuse two overlapping labels or a displaced heading.
                if(end-start>=4 && last.words<=2 && last.box.width<8LL*last.box.height &&
                   last.box.x<second_right && next.x-second_right>=last.box.height &&
                   2*(right-next.x)<=last.box.height) {
                    right=second_right;
                    break;
                }
                if(next.right()>right) {
                    second_right=right;right=next.right();outer=by_x[end];
                } else second_right=std::max(second_right,next.right());
                ++end;
            }
            if(end-start>=3) {
                const auto current=column(Indices(by_x).subspan(start,end-start));
                // Three isolated marks cannot establish a column edge.
                // They still consume space in the gap between larger panes.
                if(current.prose || current.ids.size()>=4) {
                    ++total_columns;
                    mixed_columns+=current.mixed_sizes;
                    if(!prior.ids.empty() && separate(prior,current,widest))cuts.push_back(cut);
                    if(current.paper==ReadingRow::unknown || current.ids.size()<6)lists=false;
                    if(lists && columns && distinct_paper(paper,current.paper)){
                        if(columns<2 || widest<2LL*std::max(prior.height,current.height))lists=false;
                        else list_cuts.push_back(cut);
                        columns=0;
                    }
                    // Neighbours within one pane.
                    if(columns)shared_rows(prior,current,[&](const auto& l,const auto& r){
                        ++shared;
                        unequal+=2LL*std::max(l.box.height,r.box.height)>=3LL*std::min(l.box.height,r.box.height);
                    });
                    if(!columns)paper=current.paper;
                    ++columns;
                    prior=current;widest=0;
                }
            }
            start=end;
        }
        // A grid of badges can use a different background for each group
        // of columns. Its text sizes vary down the columns and also between
        // neighbours on a row. Then rely on the baseline evidence above.
        // A list with titles and captions varies only from row to row.
        const bool badges=mixed_columns*2>total_columns && unequal*4>=shared;
        if(lists && columns>=2 && list_cuts.size()>=2 && !badges)return list_cuts;
        return cuts;
    }

    // A strip of centred headings over several small grids (for example
    // months in a calendar) can have the same pitch all the way across.
    // Keep each heading with its cells only if every group has repeated
    // rows spanning both sides of it and every boundary is clear.
    void titled_grids(Indices ids,std::span<const std::size_t> starts) const {
        const auto header=[&](std::size_t band) {
            const auto line=ids.subspan(starts[band],starts[band+1]-starts[band]);
            return line.size()>=2 && std::all_of(line.begin(),line.end(),[&](auto i){
                return rows[i].box.width>=4LL*rows[i].box.height;
            });
        };
        for(std::size_t first=0;first+4<starts.size();++first) {
            if(!header(first))continue;
            const auto heads=ids.subspan(starts[first],starts[first+1]-starts[first]);
            if(starts[first+2]-starts[first+1]<3*heads.size())continue;
            auto end=first+1;
            while(end+1<starts.size() && !header(end))++end;
            if(end-first<4)continue;
            std::vector<std::int64_t> cuts;
            const auto middle=[](SourceBox b){return 2LL*b.x+b.width;};
            for(std::size_t i=1;i<heads.size();++i) {
                const auto l=rows[heads[i-1]].box,r=rows[heads[i]].box;
                const auto cut=(middle(l)+middle(r))/2;
                if(2*l.right()>=cut || cut>=2LL*r.x)break;
                cuts.push_back(cut);
            }
            if(cuts.size()+1!=heads.size())continue;
            const auto group=[&](auto index) {
                return std::size_t(std::upper_bound(cuts.begin(),cuts.end(),2LL*rows[index].box.x)-cuts.begin());
            };
            std::vector<unsigned> supported(heads.size());
            bool clear=true;
            for(auto band=first;band<end && clear;++band) {
                for(auto a=starts[band];a<starts[band+1];) {
                    const auto col=group(ids[a]);
                    auto b=a+1;
                    while(b<starts[band+1] && group(ids[b])==col)++b;
                    const auto title=rows[heads[col]].box;
                    const auto l=rows[ids[a]].box,r=rows[ids[b-1]].box;
                    if(col<cuts.size())for(auto k=a;k<b;++k)
                        if(rows[ids[k]].box.right()*2>cuts[col])clear=false;
                    if(b-a>=3 && l.right()<title.x && r.x>title.right() &&
                       std::abs(l.x+r.right()-middle(title))<=title.width)++supported[col];
                    a=b;
                }
            }
            if(clear && std::all_of(supported.begin(),supported.end(),[](auto count){return count>=3;}))
                std::stable_sort(ids.begin()+starts[first],ids.begin()+starts[end],
                    [&](auto a,auto b){return group(a)<group(b);});
            first=end-1;
        }
    }

    // A grid may have a short badge inside only some icons. When several
    // bands have the same geometry, read each badge with the caption centred
    // below it. A sparse table row or an isolated heading is insufficient.
    bool icon_captions(Indices ids,std::span<const std::size_t> starts) const {
        if(starts.size()<5)return false;
        std::vector<std::pair<std::size_t,std::vector<std::size_t>>> groups;
        for(std::size_t band=0;band+2<starts.size();++band) {
            const auto begin=starts[band],mid=starts[band+1],end=starts[band+2];
            if(end-mid<4 || 2*(mid-begin)>end-mid)continue;
            std::vector<std::size_t> sequence;
            auto i=begin;
            for(auto j=mid;j<end;++j) {
                const auto& label=rows[ids[j]];
                if(i<mid) {
                    const auto& badge=rows[ids[i]];
                    const auto h=badge.box.height;
                    const auto dx=2LL*(std::int64_t(badge.box.x)-label.box.x)+badge.box.width-label.box.width;
                    if(std::abs(dx)<=label.box.height && badge.words==1 && badge.box.width<=3LL*h &&
                       h>label.box.height && h<=3LL*label.box.height &&
                       label.box.y>=badge.box.bottom() && label.box.y<=badge.box.bottom()+3LL*h &&
                       distinct_paper(badge.paper,label.paper))sequence.push_back(ids[i++]);
                }
                sequence.push_back(ids[j]);
            }
            if(i==mid) {
                groups.emplace_back(begin,std::move(sequence));
                ++band;
            }
        }
        if(groups.size()<2)return false;
        for(const auto& [begin,sequence]:groups)
            std::copy(sequence.begin(),sequence.end(),ids.begin()+begin);
        return true;
    }

    void pane(Indices ids) const {
        std::vector<std::size_t> starts;
        // An anchored band tolerates differences between letter tops and
        // descenders. Comparing each pair with a tolerance in the sort
        // comparator would be non-transitive and could drift into the next row.
        for(std::size_t first=0;first<ids.size();) {
            starts.push_back(first);
            const auto& anchor=rows[ids[first]];
            auto end=first+1;
            auto strict=ids.size();
            const auto short_cell=[](const ReadingRow& r){
                return r.words==1 && r.box.width<=4LL*r.box.height;
            };
            bool cells=short_cell(anchor);
            auto bottom=anchor.box.bottom();
            auto shortest=anchor.box.height,tallest=shortest;
            while(end<ids.size()) {
                const auto& next=rows[ids[end]];
                const auto h=std::min(anchor.box.height,next.box.height);
                const auto tall=std::max(anchor.box.height,next.box.height);
                bottom=std::min(bottom,next.box.bottom());
                shortest=std::min(shortest,next.box.height);
                tallest=std::max(tallest,next.box.height);
                // A row of four or more cells can mix badges and captions.
                // Require a shared vertical strip across the whole band so
                // pairwise overlaps cannot walk down a staircase.
                const bool centred=std::abs(next.centre()-anchor.centre())<=h;
                // An icon can be much taller than the digit next to it.
                // Keep this tolerance local to isolated one-word cells.
                cells=cells && short_cell(next);
                const bool shared=4LL*(bottom-next.box.y)>=shortest && tallest<=(cells?8LL:4LL)*shortest;
                if(!shared && (!centred || 4LL*tall>9LL*h))break;
                if(!centred || 4LL*tall>7LL*h)strict=std::min(strict,end);
                ++end;
            }
            if(end-first<4)end=std::min(end,strict);
            // In a run of short labels, vertically aligned single words
            // are often separate table cells. Remember the band before
            // the calendar or icon order changes their relative positions.
            if(end-first>=4 && std::all_of(ids.begin()+first,ids.begin()+end,[&](auto i){return rows[i].words<=2;})) {
                for(auto k=first;k<end;++k)if(rows[ids[k]].words==1)rows[ids[k]].cell=true;
            }
            if(end-first>1)
                std::stable_sort(ids.begin()+first,ids.begin()+end,[&](auto a,auto b){return rows[a].box.x<rows[b].box.x;});
            first=end;
        }
        starts.push_back(ids.size());
        if(!icon_captions(ids,starts))titled_grids(ids,starts);
    }
    void page(Indices ids) const {
        const auto cuts=gutters(ids);
        if(cuts.empty())return pane(ids);
        // Bucket in the original top-to-bottom order, then handle rows
        // independently inside each pane.
        std::vector<std::vector<std::size_t>> panes(cuts.size()+1);
        for(auto i:ids) {
            const auto it=std::upper_bound(cuts.begin(),cuts.end(),rows[i].box.x);
            panes[it-cuts.begin()].push_back(i);
        }
        auto next=ids.begin();
        for(auto& group:panes) {
            pane(group);
            next=std::copy(group.begin(),group.end(),next);
        }
    }
public:
    explicit PageOrder(std::span<ReadingRow> layout):rows(layout) {}
    // Start with the existing top/left order. Preserve the positions of
    // other displays even for overlapping or negative monitor coordinates.
    void arrange(Indices order) const {
        for(const auto i:order)rows[i].cell=false;
        if(order.size()<2)return;
        std::map<std::array<int,4>,std::vector<std::size_t>> monitors;
        for(std::size_t i=0;i<order.size();++i) {
            const auto& m=rows[order[i]].monitor;
            monitors[{m.x,m.y,m.width,m.height}].push_back(i);
        }
        if(monitors.size()==1) { page(order);return; }
        for(const auto& [monitor,positions]:monitors) {
            std::vector<std::size_t> ids;
            for(auto p:positions)ids.push_back(order[p]);
            page(ids);
            for(std::size_t i=0;i<positions.size();++i)order[positions[i]]=ids[i];
        }
    }
};
} // namespace okuread::reading_fixture::detail
