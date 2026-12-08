#include "reading_blocks.hpp"
#include "reading_caption_geometry.hpp"
#include <algorithm>
#include <cstdio>
#include <random>
#include <set>
using namespace okuread::reading_fixture;
namespace {
unsigned checks{};
void check(bool value,const char* what){++checks;if(!value)throw std::runtime_error(what);}
const SourceBox monitor{-2000,-1500,10000,10000};
SourceLine line(int x,int y,int w,int h,const wchar_t* text){return {monitor,{{{x,y,w,h},text}}};}
void accounted(const SourceLines& input,const std::vector<ReadingBlock>& blocks) {
    std::vector<unsigned> count(input.lines.size());
    for(const auto& block:blocks) {
        check(block.lines.size()<=32 && block.text.size()<=8192,"Paragraph cap lost");
        for(const auto i:block.lines) {
            ++count.at(i);const auto b=input.lines[i].bounds();
            check(b.x>=block.bounds.x && b.y>=block.bounds.y && b.right()<=block.bounds.right() && b.bottom()<=block.bounds.bottom(),"Fragment left its original bounds");
        }
    }
    check(std::all_of(count.begin(),count.end(),[](auto n){return n==1;}),"Lost or duplicated fragment");
}
}
int main(){try {
    SourceLines split{{line(-1000,-500,160,20,L"First"),line(-805,-499,120,20,L"continuation"),line(-1000,-470,310,20,L"Next")}};
    auto blocks=reading_blocks(split);
    check(blocks.size()==1 && blocks[0].text==L"First continuation\nNext","Same row must precede the row below");
    check(blocks[0].lines==std::vector<std::size_t>{0,1,2},"Wrong reading order");accounted(split,blocks);
    SourceLines ragged{{line(10,10,100,20,L"One"),line(145,11,90,20,L"two"),line(270,9,80,20,L"three"),line(10,40,340,20,L"Four")}};
    check(reading_blocks(ragged)[0].text==L"One two three\nFour","Baseline noise split a row");
    SourceLines reversed{{ragged.lines[3],ragged.lines[2],ragged.lines[0],ragged.lines[1]}};
    check(reading_blocks(reversed)[0].text==L"One two three\nFour","Input order changed reading order");
    SourceLines columns{{line(10,10,180,20,L"Left"),line(270,10,180,20,L"Right"),line(10,40,180,20,L"column"),line(270,40,180,20,L"separate")}};
    blocks=reading_blocks(columns);check(blocks.size()==2 && blocks[0].text==L"Left\ncolumn" && blocks[1].text==L"Right\nseparate","Column gutter was joined");
    columns.lines[1]=line(215,10,180,20,L"Right");columns.lines[3]=line(215,40,180,20,L"separate");
    blocks=reading_blocks(columns);check(blocks.size()==2 && blocks[0].text==L"Left\ncolumn" && blocks[1].text==L"Right\nseparate","Repeated narrow column gutter was joined");
    SourceLines paragraphs{{line(10,10,120,20,L"Same"),line(160,10,120,20,L"sentence"),line(10,62,270,20,L"NewParagraph")}};
    blocks=reading_blocks(paragraphs);check(blocks.size()==2 && blocks[0].text==L"Same sentence","Paragraph whitespace was bridged");
    SourceLines different{{line(10,10,100,20,L"One"),line(145,10,100,20,L"Monitor")}};
    different.lines[1].monitor={0,0,8000,8000};check(reading_blocks(different).size()==2,"Distinct monitors joined");
    SourceLines tall{{line(10,10,100,20,L"Normal"),line(145,10,100,40,L"Heading")}};
    check(reading_blocks(tall).size()==2,"Heading and body joined horizontally");
    SourceLines diagonal;
    for(int i=0;i<8;++i)diagonal.lines.push_back(line(10+140*i,10+4*i,110,20,L"Step"));
    blocks=reading_blocks(diagonal);check(blocks.size()>1,"Diagonal alignment drift formed one row");accounted(diagonal,blocks);
    SourceLines many;
    for(int y=0;y<16;++y)for(int x=0;x<32;++x)many.lines.push_back(line(10+23*y+28*x,10+30*y,20,20,L"x"));
    blocks=reading_blocks(many);accounted(many,blocks);
    for(const auto& block:blocks)check(block.lines.size()==32 && block.text.find(L'\n')==std::wstring::npos,"Horizontal row was split vertically at the cap");
    std::mt19937 random(411);
    unsigned augmented{};
    for(const auto* original:{&split,&ragged,&columns,&paragraphs}) {
        const auto expected_blocks=reading_blocks(*original);
        for(double scale:{.5,.75,1.,1.25,1.5,2.,3.})for(int offset:{-5000,0,4096})for(double phase:{0.,.25,.5,.75}) {
            auto transformed=*original;
            const auto coordinate=[&](std::int64_t v){return static_cast<int>(std::lround(v*scale+phase))+offset;};
            for(auto& row:transformed.lines) {
                const auto old_monitor=row.monitor;
                row.monitor={coordinate(old_monitor.x),coordinate(old_monitor.y),
                    coordinate(old_monitor.right())-coordinate(old_monitor.x),coordinate(old_monitor.bottom())-coordinate(old_monitor.y)};
                for(auto& word:row.words) {
                    const auto old=word.box;
                    word.box={coordinate(old.x),coordinate(old.y),coordinate(old.right())-coordinate(old.x),coordinate(old.bottom())-coordinate(old.y)};
                }
            }
            const auto actual=reading_blocks(transformed);
            check(actual.size()==expected_blocks.size(),"Zoom or placement changed paragraph separation");
            for(std::size_t i=0;i<actual.size();++i)check(actual[i].text==expected_blocks[i].text,"Zoom or placement changed continuation reading order");
            accounted(transformed,actual);++augmented;
        }
    }
    std::printf("{\"event\":\"horizontal_reading_augmentation\",\"passed\":true,\"cases\":%u,\"windows_created\":false}\n",augmented);
    const auto expected=reading_blocks(ragged);
    for(unsigned i=0;i<128;++i){auto shuffled=ragged;std::shuffle(shuffled.lines.begin(),shuffled.lines.end(),random);const auto result=reading_blocks(shuffled);check(result.size()==expected.size() && result[0].text==expected[0].text,"Permutation instability");accounted(shuffled,result);}
    // A readable fallback fills an interior gap of an existing multi-word
    // source line. Whole-line sorting alone produces "asks you a are robot".
    SourceLine sparse{monitor,{{{756,378,68,26},L"asks"},{{901,384,56,26},L"you"},{{965,384,19,21},L"a"}}};
    SourceLines caption{{SourceLine{monitor,{{{751,344,134,34},L"Realizing"},{{891,344,51,27},L"the"},{{950,346,143,32},L"computer"}}},sparse,
        SourceLine{monitor,{{{806,416,52,22},L"cuz"},{{898,422,63,11},L"maybe"},{{968,410,69,32},L"he's"}}},
        SourceLine{monitor,{{{756,446,141,29},L"searching"},{{908,440,39,29},L"for"},{{956,444,44,28},L"his"}}},
        line(831,378,66,27,L"are"),line(992,378,94,27,L"robot"),line(1009,442,81,36,L"family")}};
    caption.validate();const auto literal=L"Realizing the computer\nasks are you a robot\ncuz maybe he's\nsearching for his family";
    for(unsigned iteration=0;iteration<128;++iteration){
        auto shuffled=caption;std::shuffle(shuffled.lines.begin(),shuffled.lines.end(),random);
        const auto result=reading_blocks(shuffled);check(result.size()==1 && result[0].text==literal,"Interior fallback skipped or reordered words");accounted(shuffled,result);
    }
    // A centered short line remains between its longer neighbours; source
    // scale and physical placement never imply a different paragraph.
    SourceLines centered{{line(10,10,500,20,L"LongTop"),line(210,40,100,20,L"ShortMiddle"),line(10,70,500,20,L"LongBottom")}};
    check(reading_blocks(centered).size()==1 && reading_blocks(centered)[0].text==L"LongTop\nShortMiddle\nLongBottom","Centered caption skipped its short row");
    SourceLines smaller{{line(10,10,300,20,L"First"),line(10,32,250,8,L"SmallMiddle"),line(10,42,300,20,L"Last")}};
    blocks=reading_blocks(smaller);check(blocks.size()==3 && blocks[0].text==L"First" && blocks[1].text==L"SmallMiddle" && blocks[2].text==L"Last","Continuation jumped past an intervening row");accounted(smaller,blocks);
    auto displaced=caption;displaced.lines.back().words[0].drawing=SourceWord::Drawing::approximate_separate;
    blocks=reading_blocks(displaced);check(blocks.size()>1,"A displaced drawing location joined a paragraph");accounted(displaced,blocks);
    const wchar_t* references[]{L"Realizing",L"the",L"computer",L"asks",L"are",L"you",L"a",L"robot",L"cuz",L"maybe",L"he's",L"searching",L"for",L"his",L"family"};
    unsigned measured_cases{};
    for(const auto& fixture:caption_geometry::cases){
        std::vector<SourceLine> indexed(16);
        for(const auto& value:fixture){
            auto& row=indexed.at(value.line);row.monitor=monitor;
            SourceWord word{{value.x,value.y,value.width,value.height},references[value.reference]};
            word.drawing=static_cast<SourceWord::Drawing>(value.drawing);row.words.push_back(std::move(word));
        }
        SourceLines sample;
        for(auto& row:indexed)if(!row.words.empty()){
            std::sort(row.words.begin(),row.words.end(),[](const auto& a,const auto& b){return a.box.x<b.box.x;});
            sample.lines.push_back(std::move(row));
        }
        for(unsigned iteration=0;iteration<32;++iteration){
            auto shuffled=sample;std::shuffle(shuffled.lines.begin(),shuffled.lines.end(),random);
            const auto before=encode_source_lines(shuffled);const auto result=reading_blocks(shuffled);
            check(result.size()==1 && result[0].text==literal,"Measured caption split, skipped or reordered words");
            check(encode_source_lines(shuffled)==before,"Grouping changed source text or placement");accounted(shuffled,result);++measured_cases;
        }
    }
    SourceLines xheight{{line(10,18,78,24,L"cuz"),SourceLine{monitor,{{{108,10,140,42},L"maybe"},{{268,10,104,42},L"he's"}}}}};
    blocks=reading_blocks(xheight);check(blocks.size()==1 && blocks[0].text==L"cuz maybe he's","Same-scale endpoint x-height word split from its row");accounted(xheight,blocks);
    for(unsigned mode=0;mode<4;++mode){
        auto incompatible=xheight;
        if(mode==0){incompatible.lines[1].words.resize(1);}
        if(mode==1){incompatible.lines[0].words[0].box.width=39;}
        if(mode==2){incompatible.lines[0].words[0].text=L"Ask";}
        if(mode==3){incompatible.lines[0].words[0].box.y=23;incompatible.lines[0].words[0].box.height=10;}
        blocks=reading_blocks(incompatible);check(blocks.size()==2,"Endpoint x-height exception merged incompatible typography");accounted(incompatible,blocks);
    }
    // Comparable line pitch alone must not join a genuine size change. The
    // larger type has larger horizontal advances as well as taller ink.
    SourceLines heading{{SourceLine{monitor,{{{10,10,40,20},L"aa"},{{60,10,40,20},L"bb"}}},
        SourceLine{monitor,{{{10,40,40,20},L"cc"},{{60,40,40,20},L"dd"}}},
        SourceLine{monitor,{{{10,70,80,40},L"EE"},{{100,70,80,40},L"FF"}}}}};
    for(auto& row:heading.lines)for(auto& word:row.words)word.drawing=SourceWord::Drawing::approximate;
    blocks=reading_blocks(heading);check(blocks.size()==2 && blocks[0].text==L"aa bb\ncc dd" && blocks[1].text==L"EE FF","Pitch merged a genuine font-size change");accounted(heading,blocks);
    std::printf("{\"event\":\"measured_caption_grouping\",\"passed\":true,\"cases\":%u,\"source_boxes_unchanged\":true,\"windows_created\":false}\n",measured_cases);
    std::printf("{\"event\":\"horizontal_reading_contract\",\"passed\":true,\"checks\":%u,\"windows_created\":false,\"capture_used\":false}\n",checks);return 0;
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
