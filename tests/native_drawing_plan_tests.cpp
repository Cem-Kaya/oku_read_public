#include "drawing_blocks.hpp"
#include <cstdio>
#include <random>

using namespace okuread::reading_fixture;
namespace {
void check(bool value){if(!value)throw std::runtime_error("Drawing plan oracle mismatch.");}
std::uint64_t area(SourceBox box){return std::uint64_t(box.width)*box.height;}
SourceBox extent(SourceBox a,SourceBox b){
    const auto left=std::min(a.x,b.x),top=std::min(a.y,b.y);
    return {left,top,static_cast<int>(std::max(a.right(),b.right())-left),static_cast<int>(std::max(a.bottom(),b.bottom())-top)};
}
bool equal(const std::vector<ReadingBlock>& a,const std::vector<ReadingBlock>& b){
    if(a.size()!=b.size())return false;
    for(std::size_t i=0;i<a.size();++i)
        if(a[i].lines!=b[i].lines || !same_monitor(a[i].bounds,b[i].bounds) || a[i].text!=b[i].text)return false;
    return true;
}
// Independent slow oracle: scan every live pair afresh after each merge.
// There is no heap, generation counter, pending-pair cache or rebuild policy.
std::vector<ReadingBlock> exhaustive(const SourceLines& source,const std::vector<ReadingBlock>& paragraphs,bool reverse_ties=false){
    struct Node{ReadingBlock block;bool live{true};};
    std::vector<Node> nodes;std::uint64_t pixels{};
    for(const auto& paragraph:paragraphs){
        ReadingBlock block;
        for(const auto index:paragraph.lines){
            std::optional<SourceBox> ink;
            for(const auto& word:source.lines[index].words)if(word.can_draw())ink=ink?extent(*ink,word.box):word.box;
            if(ink){block.bounds=block.lines.empty()?*ink:extent(block.bounds,*ink);block.lines.push_back(index);}
        }
        if(!block.lines.empty()){pixels+=area(block.bounds);nodes.push_back({std::move(block)});}
    }
    // Fixtures isolate packing; the unchanged earlier whitespace-split phase
    // is covered by the pixel/extent tests instead of copied into this oracle.
    check(pixels<=maximum_source_batch_pixels);
    for(;;){
        std::optional<std::tuple<std::int64_t,std::size_t,std::size_t>> best;
        for(std::size_t a=0;a<nodes.size();++a)if(nodes[a].live)
            for(std::size_t b=a+1;b<nodes.size();++b)if(nodes[b].live){
                const auto& x=nodes[a].block;const auto& y=nodes[b].block;
                if(!same_monitor(source.lines[x.lines.front()].monitor,source.lines[y.lines.front()].monitor))continue;
                const auto joined=extent(x.bounds,y.bounds);
                if(joined.width>8192 || joined.height>8192 || area(joined)>1048576)continue;
                const auto cost=static_cast<std::int64_t>(area(joined))-static_cast<std::int64_t>(area(x.bounds)+area(y.bounds));
                const auto key=std::tuple(cost,a,b);
                if(!best || cost<std::get<0>(*best) ||
                    (cost==std::get<0>(*best) && (reverse_ties?std::tie(a,b)>std::tie(std::get<1>(*best),std::get<2>(*best)):key<*best)))best=key;
            }
        if(!best)break;
        const auto [cost,a,b]=*best;
        if(static_cast<std::int64_t>(pixels)+cost>static_cast<std::int64_t>(maximum_source_batch_pixels))break;
        pixels=static_cast<std::uint64_t>(static_cast<std::int64_t>(pixels)+cost);
        auto& x=nodes[a].block;auto& y=nodes[b].block;
        x.bounds=extent(x.bounds,y.bounds);x.lines.insert(x.lines.end(),y.lines.begin(),y.lines.end());nodes[b].live=false;
    }
    std::vector<ReadingBlock> result;
    for(auto& node:nodes)if(node.live)result.push_back(std::move(node.block));
    return result;
}
std::vector<ReadingBlock> individual(const SourceLines& source){
    std::vector<ReadingBlock> result;
    for(std::size_t i=0;i<source.lines.size();++i)result.push_back({{i},source.lines[i].bounds(),source.lines[i].text()});
    return result;
}
SourceLines fixture(unsigned count,unsigned seed){
    SourceLines source;std::mt19937 random(seed);
    for(unsigned i=0;i<count;++i){
        const SourceBox monitor=seed%3==0 && i%2?SourceBox{1200,2000,4096,4096}:SourceBox{-3000,-1000,4096,4096};
        const auto slot=seed%3==0?i/2:i;
        const int x=monitor.x+10+int(slot%32)*120+int(random()%5),y=monitor.y+10+int(slot/32)*80+int(random()%5);
        SourceWord word{{x,y,30+int(random()%55),10+int(random()%12)},OKUREAD_TEXT("Generated")};
        if(seed%7==0 && i%3==0)word.drawing=SourceWord::Drawing::unfitted_ink;
        source.lines.push_back({monitor,{word}});
    }
    if(seed%2)std::shuffle(source.lines.begin(),source.lines.end(),random);
    source.validate();return source;
}
}
int main(){try{
    unsigned scenarios{};
    for(unsigned seed=0;seed<500;++seed){
        const auto source=fixture(seed%71==0?512:1+seed%64,seed);
        const auto paragraphs=seed%5==0?reading_blocks(source):individual(source);
        check(equal(drawing_blocks(source,paragraphs),exhaustive(source,paragraphs)));++scenarios;
    }
    SourceLines ties;
    for(const int x:{10,250,130})ties.lines.push_back({{0,0,500,100},{{{x,10,60,16},OKUREAD_TEXT("Tie")}}});
    ties.validate();const auto paragraphs=individual(ties);
    const auto expected=exhaustive(ties,paragraphs);
    check(equal(drawing_blocks(ties,paragraphs),expected));
    check(!equal(expected,exhaustive(ties,paragraphs,true))); // Negative tie-order control.
    auto missing=expected;missing.front().lines.pop_back();check(!equal(expected,missing));
    std::printf("{\"event\":\"native_drawing_plan\",\"passed\":true,\"scenarios\":%u,\"negative_controls\":2,\"windows_created\":false,\"capture_used\":false}\n",scenarios+1);
    return 0;
}catch(...){std::puts("{\"event\":\"native_drawing_plan\",\"passed\":false}");return 1;}}
