#include "retained_overlay.hpp"
#include "reading_hosts.hpp"
#include <cstdio>
#include <source_location>
#include <random>
using namespace okuread::reading_fixture;
namespace {
void check(bool value,const std::source_location where=std::source_location::current()){
    if(!value)throw std::runtime_error("Retained overlay contract failed at line "+std::to_string(where.line())+".");
}
SourceLine line(std::wstring text,int x=30,int y=30) {
    return {{-100,-100,1600,1000},{{{x,y,80,18},std::move(text),0,0xffffff,true}}};
}
void shift(SourceLines& batch,int x,int y){for(auto& row:batch.lines)for(auto& w:row.words){w.box.x+=x;w.box.y+=y;}}
}
int main()try {
    SourceLines shown{{line(L"Balance"),line(L"100",160)}};
    const auto original=shown;
    for(unsigned n=0;n<100;++n) {
        auto fresh=original;shift(fresh,n%2?1:-1,n%2?-1:1);
        check(stabilize_overlay(shown,fresh)==2);check(same_line(fresh.lines[0],original.lines[0]));shown=std::move(fresh);
    }
    auto moved=original;shift(moved,64,0);check(stabilize_overlay(shown,moved)==2);check(moved.lines[0].words[0].box.x==30);
    moved=original;shift(moved,65,0);check(stabilize_overlay(shown,moved)==0);check(moved.lines[0].words[0].box.x==95);
    auto edited=original;edited.lines[1].words[0].text=L"101";shift(edited,1,0);
    check(stabilize_overlay(shown,edited)==1);check(edited.lines[1].words[0].text==L"101" && edited.lines[1].words[0].box.x==161);
    auto omitted=original;omitted.lines.pop_back();check(stabilize_overlay(shown,omitted)==0);check(omitted.lines.size()==1);
    SourceLines empty;check(stabilize_overlay(shown,empty)==0 && empty.lines.empty());
    auto style=original;style.lines[0].words[0].foreground=0x005555;shift(style,1,0);
    check(stabilize_overlay(shown,style)==2 && style.lines[0].words[0].box.x==30 && style.lines[0].words[0].foreground==0x005555);
    auto kind=original;kind.lines[0].words[0].drawing=SourceWord::Drawing::unfitted_ink;shift(kind,1,0);
    check(stabilize_overlay(shown,kind)==1 && kind.lines[0].words[0].drawing==SourceWord::Drawing::unfitted_ink);
    auto monitor=original;monitor.lines[0].monitor.x=-101;shift(monitor,1,0);check(stabilize_overlay(shown,monitor)==1);
    // Identical labels are separate spatial occurrences, even after reordering.
    SourceLines copies{{line(L"Same"),line(L"Same",300)}};auto fresh=copies;
    std::reverse(fresh.lines.begin(),fresh.lines.end());shift(fresh,1,0);
    check(stabilize_overlay(copies,fresh)==2 && fresh.lines[0].words[0].box.x==300);
    SourceLines ambiguous{{line(L"A",30),line(L"A",31)}};fresh={{line(L"A",30)}};
    check(stabilize_overlay(ambiguous,fresh)==0); // Reject ambiguous prior matches, even for invalid test-only prior boxes.
    SourceLines collision{{line(L"A",31),line(L"B",111)}};fresh=collision;
    fresh.lines[0].words[0].box.x=30;fresh.lines[1].words[0].text=L"new";fresh.lines[1].words[0].box.x=110;
    // A conflicting anchor releases itself, without invalidating other rows.
    check(stabilize_overlay(collision,fresh)==0 && fresh.lines[0].words[0].box.x==30);
    const auto parts=reading_blocks(original);check(parts.size()==2);
    OwnedReadingBlock owned(original,parts[0]);
    auto disposed=original;disposed.lines.clear();
    check(owned.source.lines.size()==1 && owned.block.lines==std::vector<std::size_t>{0});
    check(same_block(owned.source,owned.block,original,parts[0]));
    auto provenance=original;provenance.lines[0].words[0].origin=999;
    check(same_block(owned.source,owned.block,provenance,parts[0]));
    auto recolored=original;recolored.lines[0].words[0].background=0x111111;
    check(!same_block(owned.source,owned.block,recolored,parts[0]));
    check(same_block(owned.source,owned.block,recolored,parts[0],false));
    auto bolded=original;bolded.lines[0].words[0].weight_tier=2;
    check(!same_block(owned.source,owned.block,bolded,parts[0]));
    check(same_block(owned.source,owned.block,bolded,parts[0],false));
    auto rimmed=original;rimmed.lines[0].words[0].has_outline=true;rimmed.lines[0].words[0].outline=0x101010;rimmed.lines[0].words[0].outline_width=2;
    check(!same_block(owned.source,owned.block,rimmed,parts[0]));
    check(same_block(owned.source,owned.block,rimmed,parts[0],false));
    // A single changing counter must not move the other words on its row.
    SourceLines row{{{{-100,-100,1600,1000},{line(L"Stable").words[0],line(L"100",160).words[0]}}}};
    fresh=row;fresh.lines[0].words[1].text=L"101";shift(fresh,1,0);
    OverlayStability measured;
    check(stabilize_overlay(row,fresh,&measured)==1 && measured.words==1);
    check(fresh.lines[0].words[0].box.x==30 && fresh.lines[0].words[1].box.x==161 && fresh.lines[0].words[1].text==L"101");
    // The export always retains fractional corners for fitted source words.
    // Exact floating-point equality used to disable anchoring on those words.
    auto projected=row;
    for(auto& word:projected.lines[0].words){word.has_quad=true;word.quad={0,0,80,0,80,18,0,18};}
    shown=projected;
    for(unsigned n=0;n<100;++n){
        fresh=projected;
        const auto delta=n%2?.25F:-.25F;
        for(auto& word:fresh.lines[0].words)for(auto& corner:word.quad)corner+=delta;
        check(stabilize_overlay(shown,fresh,&measured)==1 && measured.words==2 && measured.projected_words==2);
        check(same_line(fresh.lines[0],projected.lines[0]));shown=std::move(fresh);
    }
    // Corners are compared in DESKTOP space, not relative to a rounded box.
    fresh=projected;shift(fresh,1,0);
    for(auto& word:fresh.lines[0].words)for(std::size_t k=0;k<word.quad.size();k+=2)word.quad[k]-=.25F;
    check(stabilize_overlay(projected,fresh)==1 && same_line(fresh.lines[0],projected.lines[0]));
    fresh=projected;
    for(auto& word:fresh.lines[0].words)word.quad[0]+=1.25F;
    check(stabilize_overlay(projected,fresh)==0 && fresh.lines[0].words[0].quad[0]==1.25F);
    // Different OCR line ids/segmentation are not a change of spatial identity.
    fresh={{SourceLine{row.lines[0].monitor,{row.lines[0].words[1]}},SourceLine{row.lines[0].monitor,{row.lines[0].words[0]}}}};
    shift(fresh,1,0);check(stabilize_overlay(row,fresh)==2);
    check(fresh.lines[0].words[0].box.x==160 && fresh.lines[1].words[0].box.x==30);
    fresh=row;fresh.lines[0].words.pop_back();shift(fresh,1,0);
    check(stabilize_overlay(row,fresh)==1 && fresh.lines[0].words.size()==1 && fresh.lines[0].words[0].box.x==30);
    // Fresh colours/flags are not overwritten by a placement-only decision.
    fresh=projected;fresh.lines[0].words[0].foreground=0xff3300;fresh.lines[0].words[0].background=0x111111;
    fresh.lines[0].words[0].has_colors=false;fresh.lines[0].words[0].origin=17;
    fresh.lines[0].words[0].quad[0]+=.125F;
    check(stabilize_overlay(projected,fresh)==1 && fresh.lines[0].words[0].quad==projected.lines[0].words[0].quad);
    check(fresh.lines[0].words[0].foreground==0xff3300 && fresh.lines[0].words[0].background==0x111111 && !fresh.lines[0].words[0].has_colors && fresh.lines[0].words[0].origin==17);
    fresh=projected;fresh.lines[0].words[0].drawing=SourceWord::Drawing::unfitted_ink;fresh.lines[0].words[0].box.x++;
    check(stabilize_overlay(projected,fresh)==0 && fresh.lines[0].words[0].box.x==31);
    // Owner's larger position range does not permit resizing the word.
    fresh=row;fresh.lines[0].words[0].box.width+=2;
    check(stabilize_overlay(row,fresh)==0 && fresh.lines[0].words[0].box.width==82);
    // A repeated label uses a clear MUTUAL nearest occurrence, not source order.
    copies={{line(L"Same",30,30),line(L"Same",30,80)}};fresh=copies;shift(fresh,1,1);
    check(stabilize_overlay(copies,fresh)==2 && same_line(copies.lines[0],fresh.lines[0]));
    SourceLines tied{{line(L"Same",30),line(L"Same",70)}};
    for(auto& entry:tied.lines)entry.words[0].box.width=18;
    fresh={{line(L"Same",50)}};fresh.lines[0].words[0].box.width=18;
    check(stabilize_overlay(tied,fresh)==0 && fresh.lines[0].words[0].box.x==50);
    fresh={{line(L"Same",62)}};fresh.lines[0].words[0].box.width=18;
    check(stabilize_overlay(tied,fresh)==0 && fresh.lines[0].words[0].box.x==62);
    SourceLines one{{line(L"Same",50)}};one.lines[0].words[0].box.width=8;
    fresh={{line(L"Same",40),line(L"Same",60)}};for(auto& entry:fresh.lines)entry.words[0].box.width=8;
    check(stabilize_overlay(one,fresh)==0 && fresh.lines[0].words[0].box.x==40 && fresh.lines[1].words[0].box.x==60);
    // Several lines moving together are fresh scrolling/layout evidence.
    SourceLines scrolling;
    for(int row_index=0;row_index<3;++row_index)scrolling.lines.push_back({row.lines[0].monitor,
        {line(L"Left"+std::to_wstring(row_index),30,30+row_index*40).words[0],
         line(L"Right"+std::to_wstring(row_index),160,30+row_index*40).words[0]}});
    fresh=scrolling;shift(fresh,40,12);
    check(stabilize_overlay(scrolling,fresh,&measured)==0 && measured.motion_words==6 && fresh.lines[0].words[0].box.x==70);
    // Independent large jitter remains anchored, without accumulating drift.
    shown=row;
    for(unsigned n=0;n<100;++n){
        fresh=row;fresh.lines[0].words[0].box.x+=n%2?48:-48;
        check(stabilize_overlay(shown,fresh)==1 && same_line(fresh.lines[0],row.lines[0]));shown=std::move(fresh);
    }
    // A counter gaining a digit pushes its two neighbours right. Keep all
    // unrelated anchors (including other rows), releasing only those two.
    SourceLines reflow;
    const SourceBox large{0,0,2200,1800};
    const auto word=[](std::wstring text,int x,int y,int width){return SourceWord{{x,y,width,18},std::move(text)};};
    reflow.lines.push_back({large,{word(L"HP",100,20,20),word(L"99",128,20,16),word(L"MP",152,20,20),word(L"50",180,20,16)}});
    for(unsigned l=0;l<40;++l){
        SourceLine entry{large,{}};
        for(unsigned w=0;w<4;++w)entry.words.push_back(word(L"Stable"+std::to_wstring(l)+L"x"+std::to_wstring(w),100+int(w)*150,60+int(l)*36,100));
        reflow.lines.push_back(std::move(entry));
    }
    reflow.validate();fresh=reflow;shift(fresh,1,1);
    fresh.lines[0].words[1].text=L"100";fresh.lines[0].words[1].box.width=28;
    fresh.lines[0].words[2].box.x+=12;fresh.lines[0].words[3].box.x+=12;fresh.validate();
    const auto reflow_rows=stabilize_overlay(reflow,fresh,&measured);
    std::printf("{\"event\":\"local_reflow\",\"rows\":%u,\"words\":%u,\"reverted\":%u,\"abandoned\":%u}\n",reflow_rows,measured.words,measured.reverted_words,measured.abandoned);
    check(reflow_rows==41 && measured.words==161 && measured.reverted_words==2 && !measured.abandoned);
    check(fresh.lines[0].words[2].box.x==165 && fresh.lines[0].words[3].box.x==193);
    for(unsigned l=1;l<41;++l)check(same_line(reflow.lines[l],fresh.lines[l]));
    fresh.validate();
    // A counter gains a digit before a long sentence. Every changed edge
    // propagates through the row without exhausting the eight-round bound.
    for(const unsigned following:{2U,8U,9U,24U,31U})for(const int gap:{8,14}){
        SourceLines chain=reflow;
        chain.lines[0].words={word(L"9",100,20,16)};
        for(unsigned w=0;w<following;++w)
            chain.lines[0].words.push_back(word(L"Chain"+std::to_wstring(w),116+gap+int(w)*(30+gap),20,30));
        chain.validate();fresh=chain;shift(fresh,1,1);
        fresh.lines[0].words[0].text=L"10";fresh.lines[0].words[0].box.width+=12;
        for(unsigned w=1;w<=following;++w)fresh.lines[0].words[w].box.x+=12;
        fresh.validate();stabilize_overlay(chain,fresh,&measured);
        check(!measured.abandoned && measured.words>=160);
        check(measured.reverted_words==(gap==8?following:0));
        for(unsigned l=1;l<41;++l)check(same_line(chain.lines[l],fresh.lines[l]));
        fresh.validate();
    }
    // The exporter can fill the aggregate surface budget almost exactly.
    // A changed cell and a pinned row at y-1 must release only growing rows.
    const SourceBox big_monitor{0,0,7680,4320};
    for(const unsigned changing:{0U,1U,139U}){
        SourceLines budget;
        for(unsigned l=0;l<139;++l){
            SourceLine budget_row{big_monitor,{}};
            for(unsigned w=0;w<4;++w)budget_row.words.push_back(word(L"Budget"+std::to_wstring(l)+L"x"+std::to_wstring(w),100+int(w)*400,20+int(l)*30,300));
            for(auto& cell:budget_row.words)cell.box.height=20;
            budget.lines.push_back(std::move(budget_row));
        }
        auto filler=word(L"Filler",100,4190,1200);filler.box.height=20;
        budget.lines.push_back({big_monitor,{filler}});budget.validate();fresh=budget;shift(fresh,0,1);
        for(unsigned l=0;l<changing;++l)fresh.lines[l].words.back().text=L"Changed"+std::to_wstring(l);
        fresh.validate();stabilize_overlay(budget,fresh,&measured);
        check(!measured.abandoned && measured.words>0);
        if(changing==1)check(measured.reverted_words==3 && measured.words==553);
        if(!changing)check(!measured.reverted_words);
        fresh.validate();
    }
    // Export-realistic independent edge noise crossing half-pixel rounding
    // boundaries must pass. Real growth and shear must still follow fresh.
    const auto projected_box=[](float left,float top,float right,float bottom){
        const int x=int(std::ceil(left-.5F)),y=int(std::ceil(top-.5F));
        SourceWord result{{100+x,100+y,int(std::ceil(right-.5F))-x,int(std::ceil(bottom-.5F))-y},L"Fractional"};
        result.has_quad=true;result.quad={left-x,top-y,right-x,top-y,right-x,bottom-y,left-x,bottom-y};return result;
    };
    SourceLines fractions{{{large,{projected_box(.25F,.25F,80.75F,20.75F)}}}};
    for(unsigned mask=0;mask<16;++mask){
        const auto edge=[&](unsigned i){return .5F+(mask&(1U<<i)?.25F:-.25F);};
        fresh={{{large,{projected_box(edge(0),edge(1),80+edge(2),20+edge(3))}}}};
        fresh.validate();stabilize_overlay(fractions,fresh,&measured);
        check(same_line(fractions.lines[0],fresh.lines[0]));
    }
    for(const auto size:std::array<std::pair<float,float>,2>{{{83.75F,20.75F},{80.75F,23.75F}}}){
        fresh={{{large,{projected_box(.25F,.25F,size.first,size.second)}}}};
        check(stabilize_overlay(fractions,fresh,&measured)==0 && measured.shape_rejections);
    }
    fresh=fractions;fresh.lines[0].words[0].quad[2]+=2;fresh.lines[0].words[0].quad[4]+=2;
    check(stabilize_overlay(fractions,fresh)==0);
    // Repeated prose gets an occurrence from two unique line-mates, never
    // merely from the nearest duplicate. Match order is independent of rows.
    SourceLines prose;
    for(unsigned l=0;l<6;++l)prose.lines.push_back({large,{
        word(L"Lead"+std::to_wstring(l),100,100+int(l)*35,60),word(L"the",170,100+int(l)*35,25),
        word(L"Detail"+std::to_wstring(l),210,100+int(l)*35,65),word(L"of",285,100+int(l)*35,20),
        word(L"the",320,100+int(l)*35,25)}});
    prose.validate();
    for(const int offset:{3,4})for(const bool horizontal:{false,true}){
        fresh=prose;
        for(auto& prose_row:fresh.lines)for(auto& cell:prose_row.words)if(cell.text==L"the" || cell.text==L"of"){
            cell.box.x+=horizontal?offset:0;cell.box.y+=horizontal?0:offset;
        }
        stabilize_overlay(prose,fresh,&measured);
        for(unsigned l=0;l<6;++l)check(same_line(prose.lines[l],fresh.lines[l]));
        check(!measured.abandoned);
    }
    std::mt19937 jitter(20261107);std::uniform_int_distribution<int> delta(-2,2);
    for(unsigned trial=0;trial<200;++trial){
        fresh=prose;for(auto& prose_row:fresh.lines)for(auto& cell:prose_row.words){cell.box.x+=delta(jitter);cell.box.y+=delta(jitter);}
        fresh.validate();stabilize_overlay(prose,fresh,&measured);
        for(unsigned l=0;l<6;++l)check(same_line(prose.lines[l],fresh.lines[l]));
    }
    for(int offset=5;offset<=8;++offset)for(const bool horizontal:{false,true}){
        fresh=prose;shift(fresh,horizontal?offset:0,horizontal?0:offset);
        check(stabilize_overlay(prose,fresh,&measured)==6 && measured.words==30 && measured.consensus_words==18 && !measured.abandoned);
        for(unsigned l=0;l<6;++l)check(same_line(prose.lines[l],fresh.lines[l]));
    }
    fresh=prose;shift(fresh,0,35);stabilize_overlay(prose,fresh,&measured);
    check(measured.motion_words==30 && !measured.words);
    // No unique line evidence, or disagreeing evidence: no large duplicate
    // correspondence may be invented to force a visually stable result.
    SourceLines repeated{{{large,{word(L"the",100,100,20),word(L"the",160,100,20),word(L"the",220,100,20)}}}};
    fresh=repeated;shift(fresh,6,0);check(stabilize_overlay(repeated,fresh)==0);
    fresh=prose;shift(fresh,6,0);fresh.lines[0].words[2].box.x+=4;
    stabilize_overlay(prose,fresh,&measured);check(fresh.lines[0].words[1].box.x==176);
    // Layout retention does not turn changed text into an old provider.
    const auto paragraphs=reading_blocks(prose);fresh=prose;shift(fresh,20,0);
    const auto new_paragraphs=reading_blocks(fresh);
    check(same_reading_content(prose,paragraphs[0],fresh,new_paragraphs[0]));
    fresh.lines[0].words[0].text=L"Edited";
    const auto edited_paragraphs=reading_blocks(fresh);
    check(!same_reading_content(prose,paragraphs[0],fresh,edited_paragraphs[0]));
    SourceLines single{{{{0,0,1000,1000},{{{100,100,80,20},L"First"},{{200,100,80,20},L"Second"}}}}};
    SourceLines fragmented{{{{0,0,1000,1000},{{{100,100,80,20},L"First"}}},{{0,0,1000,1000},{{{200,100,80,20},L"Second"}}}}};
    const auto combined=reading_blocks(single),pieces=reading_blocks(fragmented);
    check(combined.size()==1 && pieces.size()==1);
    check(same_reading_content(single,combined[0],fragmented,pieces[0]));
    check(!same_block(single,combined[0],fragmented,pieces[0],false)); // Fresh layout, same provider.
    fragmented.lines[1].words[0].text=L"Changed";
    check(!same_reading_content(single,combined[0],fragmented,reading_blocks(fragmented)[0]));
    for(const auto display:std::array<SourceBox,3>{{{0,0,1920,1080},{-1920,-1080,1920,1080},{0,0,8000,8000}}}){
        const SourceBox tight{display.x+10,display.y+10,100,30};
        const auto padded=padded_host_bounds(display,tight);
        check(host_extent_fits(padded) && padded.x>=display.x && padded.y>=display.y && padded.right()<=display.right() && padded.bottom()<=display.bottom());
    }
    check(!host_extent_fits({0,0,8192,8192}));
    std::puts("{\"event\":\"retained_overlay_policy\",\"passed\":true,\"anchored_jitter_cycles\":300,\"position_tolerance\":64,\"shape_tolerance\":1,\"per_word_anchors\":true,\"fractional_corners_anchored\":true,\"coherent_motion_follows\":true,\"fresh_edits_and_colours_win\":true,\"missing_text_retained\":false}");
    return 0;
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
